/* engage ctl (platform/bus/ctl.c) against a test engage: tests T1-T5 and K19's ctl half of the bus
 * test plan, on the host with ASan, UBSan and the alignment sanitizer. ctl runs as in the
 * player: in a process of engage's executable under another pid (a fork of this test), so the
 * server derives the role CTL; T5 runs a copy of this binary, which is not engage's executable.
 *   bus_ctl_test                       the tests
 *   <copy> ctl ...                     ctl itself, in a copy of this binary (T5) */
#include "tests/platform/bus/bus_fixture.h"
#include "platform/bus/keys.h"

/* a small JSON validator: 1 when the whole text is one value */
static const char *jv(const char *p);
static const char *jws(const char *p) { while (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r') p++; return p; }
static const char *jstr(const char *p) {
 if (*p++ != '"') return 0;
 while (*p && *p != '"') { if (*p == '\\') { if (!*++p) return 0; } p++; }
 return *p == '"' ? p + 1 : 0;
}
static const char *jv(const char *p) {
 p = jws(p);
 if (*p == '{' || *p == '[') {
  char close = *p == '{' ? '}' : ']'; int obj = *p == '{';
  p = jws(p + 1);
  if (*p == close) return p + 1;
  for (;;) {
   if (obj) { if (!(p = jstr(jws(p)))) return 0; p = jws(p); if (*p++ != ':') return 0; }
   if (!(p = jv(p))) return 0;
   p = jws(p);
   if (*p == ',') { p++; continue; }
   return *p == close ? p + 1 : 0;
  }
 }
 if (*p == '"') return jstr(p);
 if (!strncmp(p, "true", 4)) return p + 4;
 if (!strncmp(p, "false", 5)) return p + 5;
 if (!strncmp(p, "null", 4)) return p + 4;
 const char *s = p; if (*p == '-') p++;
 while (*p >= '0' && *p <= '9') p++;
 return p > s ? p : 0;
}
static int json_ok(const char *t) { const char *e = jv(t); return e && !*jws(e); }

/* runs `ctl args...` in a forked child (or exec'd path), serving the test engage meanwhile */
static char out[200000];
static int run_ctl(const char *exe, char *const argv[]) {
 int p[2]; size_t got = 0;
 if (pipe(p)) return -1;
 fflush(stdout);
 pid_t pid = fork();
 if (!pid) {
  dup2(p[1], 1); close(p[0]); close(p[1]);
  bus_child_fds(-1, -1);
  if (exe) { execv(exe, argv); _exit(127); }
  int argc = 0; while (argv[argc]) argc++;
  _exit(ub_bus_ctl_main(argc, (char **)argv));
 }
 close(p[1]);
 fcntl(p[0], F_SETFL, O_NONBLOCK);
 for (;;) {
  struct ub_bus_watch w[UB_BUS_WATCH_MAX]; struct pollfd pf[UB_BUS_WATCH_MAX + 1];
  unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
  for (unsigned k = 0; k < n; k++) { pf[k].fd = w[k].fd; pf[k].events = w[k].events; pf[k].revents = 0; }
  pf[n].fd = p[0]; pf[n].events = POLLIN; pf[n].revents = 0;
  if (poll(pf, n + 1, 10000) <= 0) break;
  for (unsigned k = 0; k < n; k++) if (pf[k].revents) fx_sdispatch(&fx_srv, pf[k].fd, pf[k].revents);
  if (pf[n].revents) {
   ssize_t r = read(p[0], out + got, sizeof out - 1 - got);
   if (r <= 0) break;
   got += (size_t)r;
  }
 }
 out[got] = 0;
 close(p[0]);
 int st; waitpid(pid, &st, 0);
 return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* serves the test engage while a forked child runs fn; its exit status */
static int serve_fn(int (*fn)(void *)) {
 fflush(stdout);
 pid_t pid = fork();
 if (!pid) { bus_child_fds(-1, -1); _exit(fn(0)); }
 for (int i = 0; i < 100000; i++) {
  int st; if (waitpid(pid, &st, WNOHANG) == pid) return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  struct ub_bus_watch w[UB_BUS_WATCH_MAX]; struct pollfd pf[UB_BUS_WATCH_MAX]; unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
  for (unsigned k = 0; k < n; k++) { pf[k].fd = w[k].fd; pf[k].events = w[k].events; pf[k].revents = 0; }
  if (poll(pf, n, 20) > 0) for (unsigned k = 0; k < n; k++) if (pf[k].revents) fx_sdispatch(&fx_srv, pf[k].fd, pf[k].revents);
 }
 return -1;
}
#define STARTS(t, lit) (!strncmp((t), (lit), sizeof(lit) - 1))
static void feature_dump(void *u, struct ub_bus_json *j) { (void)u; ub_bus_json_u32(j, "answer", 42); ub_bus_json_str(j, "quote", "a\"b"); }
static void h_done(struct ub_bus_call *c) { ub_bus_done(c, 0, 0, 0); }

static void t_tests(void) {
 struct ub_bus_hello_ack ack; struct ub_bus_hdr h;
 fx_reset(); fx_dump = feature_dump; fx_servers[0] = &fx_srv;
 CHECK(fx_open_as(&fx_srv, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_ENGAGE) == 0);
 handler = h_done;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0);   /* no topic: no event in the trace */
 /* 149 mutations: with the HELLO and its answer, 300 trace records in a ring of 256 */
 for (uint32_t s = 1; s <= 149; s++) CHECK(raw_mutate(fd, OP_DONE, s, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DONE);
 CASE("T1 dump all: the shape and the key names");
 struct ub_key_channel d; struct ub_key_cl0 s0 = {0};
 CHECK(ub_key_channel_open(&d, UB_KEY_MODE_DISPSRV) == 0 && ub_key_cl0_restart(&d) == 0);
 s0.lease_gen = 19; s0.state = UB_KEY_PAGE; s0.button_policy = 9; s0.page_until_ms = (uint32_t)ub_bus_mono_ms() + 2000;
 CHECK(ub_key_cl0_publish(&d, &s0) == 0);
 char *dump_all[] = {"engage", "ctl", "dump", "all", 0};
 int rc = run_ctl(0, dump_all);
 CHECK(rc == 0 && json_ok(out));
 CHECK(STARTS(out, "{\"format\":\"ub820-ctl\",\"version\":1,\"command\":\"dump\",\"build_id\":\"0x"));
 CHECK(strstr(out, "\"engage\":{\"version\":1,\"role\":\"engage\",\"pid\":") != 0);
 CHECK(strstr(out, "\"role\":\"dispsrv\"") && strstr(out, "\"state\":\"live\",\"last_seq\":149,\"families\":[],\"topics\":[\"0x0001\"]"));
 CHECK(strstr(out, "\"connections\":") && strstr(out, "\"features\":{\"answer\":42,\"quote\":\"a\\\"b\"}"));
 CHECK(strstr(out, "\"keys\":{\"version\":1,\"cl0\":{\"stable\":true,\"writer_pid\":") != 0);
 /* the *_live values depend on real time passing in the subprocess; their keys do not */
 CHECK(strstr(out, "\"lease_gen\":19,\"modal\":false,\"page\":true,\"tail\":false,\"modal_kind\":0,\"button_policy\":9,"
                   "\"overlay_live\":false,\"page_live\":") != 0 && strstr(out, "\"tail_live\":false}") != 0);
 CHECK(strstr(out, "\"cl1\":{\"stable\":false}") && strstr(out, "\"build_mismatch\":false}"));
 CASE("T2 no bdplay server: an error section, exit 0");
 CHECK(strstr(out, "\"bdplay\":{\"error\":\"unavailable\"}") != 0);
 CASE("K19 build_mismatch in dump keys");
 ub_bus_test.build_id = ub_bus_build_id() ^ 0x0f0f0f0fu;
 CHECK(ub_key_cl0_publish(&d, &s0) == 0);
 ub_bus_test.build_id = 0;
 char *dump_keys[] = {"engage", "ctl", "dump", "keys", 0};
 CHECK(run_ctl(0, dump_keys) == 0 && json_ok(out) && strstr(out, "\"build_mismatch\":true") && !strstr(out, "\"engage\":"));
 ub_key_channel_close(&d);
 CASE("T3 trace --count 300 from a ring of 256: dropped 44, ordered");
 char *trace[] = {"engage", "ctl", "trace", "engage", "--count", "300", 0};
 CHECK(run_ctl(0, trace) == 0);
 CHECK(strstr(out, "\"dir\":\"out\",\"role\":\"dispsrv\",\"session\":1,\"kind\":\"mutate_answer\",\"op\":\"0x0101\",\"seq\":149,\"disp\":\"done\"") != 0);
 unsigned lines = 0, ordered = 1; uint32_t prev_seq = 0; int first_dropped = -1;
 for (char *l = out; *l; ) {
  char *e = strchr(l, '\n'); if (!e) break; *e = 0;
  if (!json_ok(l) || !STARTS(l, "{\"format\":\"ub820-ctl-trace\",\"version\":1,\"server\":\"engage\"")) ordered = 0;
  char *dr = strstr(l, "\"dropped\":"); if (!lines) first_dropped = dr ? atoi(dr + 10) : 0; else if (dr) ordered = 0;
  char *sq = strstr(l, "\"seq\":"); uint32_t seq = sq ? (uint32_t)atoi(sq + 6) : 0;
  if (seq && seq < prev_seq) ordered = 0;
  if (seq) prev_seq = seq;
  lines++; l = e + 1;
 }
 CHECK(lines == 256 && first_dropped == 44 && ordered);
 CASE("T4 a public build: CTL's MUTATE refused E_ROLE");
 int child_ctl_mutate(void *);
 CHECK(serve_fn(child_ctl_mutate) == 0);
 close(fd); pump();
 CASE("T5 an executable that is not engage's runs ctl: HELLO refused E_ROLE");
 char copy[300]; snprintf(copy, sizeof copy, "%s.ctlcopy", UB_BUS_ROOT);
 int in = open("/proc/self/exe", O_RDONLY), o = open(copy, O_CREAT | O_TRUNC | O_WRONLY, 0755); char buf[65536]; ssize_t r;
 while ((r = read(in, buf, sizeof buf)) > 0) CHECK(write(o, buf, (size_t)r) == r);
 close(in); close(o);
 bus_stock_link("apl_dispsrv", copy);   /* the copy meets DISPSRV, never CTL */
 char *t5[] = {copy, "ctl", "dump", "engage", 0};
 rc = run_ctl(copy, t5);
 CHECK(rc == 1 && json_ok(out) && strstr(out, "\"engage\":{\"error\":\"refused\"}"));
 bus_stock_link("apl_dispsrv", 0);
 unlink(copy);
 ub_bus_server_close(&fx_srv); fx_servers[0] = 0;
}
/* T4 in a CTL process: a raw MUTATE */
int child_ctl_mutate(void *arg) {
 (void)arg;
 bus_child_fds(-1, -1);
 struct sockaddr_un a = {.sun_family = AF_UNIX};
 int fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
 snprintf(a.sun_path, sizeof a.sun_path, "%s/%s.sock", UB_BUS_RUN_DIR, UB_BUS_SVC_ENGAGE);
 if (connect(fd, (struct sockaddr *)&a, sizeof a)) return 1;
 struct ub_bus_hello h = {UB_BUS_ROLE_CTL, ub_bus_build_id(), 0, 0, 0}; uint8_t b[64], f[64]; struct ub_bus_hdr hd; ssize_t r;
 ub_bus_hello_put(b, &h);
 uint16_t n = ub_bus_frame_put(f, UB_BUS_K_HELLO, 0, 0, 0, 0, 0, b, 16);
 if (send(fd, f, n, 0) != n || (r = recv(fd, f, sizeof f, 0)) <= 0 || ub_bus_frame_decode(f, (size_t)r, &hd) || hd.disp != UB_BUS_D_DONE) return 2;
 n = ub_bus_frame_put(f, UB_BUS_K_MUTATE, 0, OP_DONE, 1, 0, 0, 0, 0);
 if (send(fd, f, n, 0) != n || (r = recv(fd, f, sizeof f, 0)) <= 0 || ub_bus_frame_decode(f, (size_t)r, &hd)) return 3;
 return hd.kind == UB_BUS_K_MUTATE_ANSWER && hd.disp == UB_BUS_D_REFUSED && hd.result == UB_BUS_E_ROLE ? 0 : 4;
}

/* a stand-in engage answering TRACE pages that lie about their size: ctl refuses them */
static int ctl_trace_child(void *arg) {
 (void)arg;
 char *argv[] = {"engage", "ctl", "trace", "engage", "--count", "5", 0};
 int fdn = open("/dev/null", O_WRONLY); dup2(fdn, 1); close(fdn);
 return ub_bus_ctl_main(6, argv);
}
static void t_malformed(void) {
 CASE("T3 a TRACE page whose count exceeds its body: refused, nothing read past it");
 struct sockaddr_un a = {.sun_family = AF_UNIX};
 snprintf(a.sun_path, sizeof a.sun_path, "%s/%s.sock", UB_BUS_RUN_DIR, UB_BUS_SVC_ENGAGE);
 unlink(a.sun_path);
 int l = socket(AF_UNIX, SOCK_SEQPACKET, 0);
 CHECK(l >= 0 && !bind(l, (struct sockaddr *)&a, sizeof a) && !listen(l, 4));
 fflush(stdout);
 pid_t pid = fork();
 if (!pid) { bus_child_fds(-1, -1); _exit(ctl_trace_child(0)); }
 int c = accept(l, 0, 0); uint8_t f[UB_BUS_FRAME_MAX]; struct ub_bus_hdr h; ssize_t n;
 CHECK(c >= 0 && (n = recv(c, f, sizeof f, 0)) > 0 && !ub_bus_frame_decode(f, (size_t)n, &h) && h.kind == UB_BUS_K_HELLO);
 struct ub_bus_hello_ack ack = {ub_bus_build_id(), 0, UB_BUS_SESSION_NEW, 0, 1}; uint8_t b[16];
 ub_bus_hello_ack_put(b, &ack);
 uint16_t m = ub_bus_frame_put(f, UB_BUS_K_HELLO_ACK, UB_BUS_D_DONE, 0, 0, 0, 0, b, 16);
 CHECK(send(c, f, m, 0) == m);
 CHECK((n = recv(c, f, sizeof f, 0)) > 0 && !ub_bus_frame_decode(f, (size_t)n, &h) && h.kind == UB_BUS_K_QUERY && h.op == UB_BUS_OP_TRACE);
 struct ub_bus_page pg = {0, 100, 100, 24}; uint8_t pb[12]; ub_bus_page_put(pb, &pg);   /* 100 records claimed, none sent */
 m = ub_bus_frame_put(f, UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, UB_BUS_OP_TRACE, h.seq, 0, 0, pb, 12);
 CHECK(send(c, f, m, 0) == m);
 int st; waitpid(pid, &st, 0);
 CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 1);
 close(c); close(l); unlink(a.sun_path);
}

int main(int argc, char **argv) {
 if (argc > 1 && !strcmp(argv[1], "ctl")) {   /* the T5 copy: ctl with the test's paths */
  static char stock[256], lock[256];
  snprintf(stock, sizeof stock, "%s.stock", UB_BUS_ROOT); snprintf(lock, sizeof lock, "%s.engage.lock", UB_BUS_ROOT);
  ub_bus_stock_dir = stock; ub_bus_engage_lock = lock;
  return ub_bus_ctl_main(argc, argv);
 }
 bus_test_setup();
 fx_servers[0] = 0;
 t_tests();
 t_malformed();
 return bus_test_end("bus_ctl_test", "T1-T5, K19: dump JSON shape and keys, unavailable sections, trace ring with dropped records, "
                     "CTL mutations refused in a public build, a non-engage executable refused");
}
