/* K14 (invariant I8): a GONE producer with a deferred COMMIT, on the
 * REAL bus server (platform/bus/server.c and client.c over AF_UNIX, one session slot) and the real store
 * (store.c with the scripted tool store_fake_ufs), the player with Helper as a host model:
 *   1. a library client of role BDPLAY sends STORE_COMMIT_SUBMEM; the store defers it (a ref) and starts
 *      the domain's flush, which freezes it; the flush's first run is held (plan "hold");
 *   2. the client closes: the server reports DETACHED, then GONE; the store retires the seq slot and
 *      keeps the ref; the bus keeps the session (one entry in its dump) while the ref is pending;
 *   3. the flush is released: the store settles the ref through the bus (the delivery has no recipient),
 *      the target holds the value, and the bus deletes the session;
 *   4. the one slot is free: a new client connects and its STAGE seq 1 is admitted (DONE).
 * The exact counts of settlements are store_core_test's (fake bus, K1-K19). Built by store_jobs.py with the
 * bus test flags (UB_BUS_ROOT per binary). Runs in a private /tmp (bwrap). */
#define _GNU_SOURCE
#include "tests/platform/bus/bus_fixture.h"
#include "platform/store/store.h"
#include "platform/store/store_wire.h"
#include <poll.h>
#include <time.h>

#define W "/tmp/w"
extern const char *ub_store_root;
static struct ub_store S;

/* ---- the world: sysfs and the fake stick (store_core_test's, reduced) --------------------------------- */
static int sh(const char *fmt, ...) { char c[600]; va_list ap; va_start(ap, fmt); vsnprintf(c, sizeof c, fmt, ap); va_end(ap); return system(c); }
static void disk(void) {
 sh("mkdir -p " W "/sys/block/sda " W "/dev");
 if (symlink("../../../0:0:0:0", W "/sys/block/sda/device")) perror("symlink");
 sh("echo 75000 > " W "/sys/block/sda/size");
 if (mkfifo(W "/dev/sda", 0600)) perror("mkfifo");
}
static int stick_is(const char *rel, const char *text) {
 char p[300], b[256] = {0}; FILE *f;
 snprintf(p, sizeof p, "/tmp/fake/stick/%s", rel);
 f = fopen(p, "r"); if (!f) return 0;
 if (fread(b, 1, sizeof b - 1, f)) {} fclose(f);
 return !strcmp(b, text);
}
static uint64_t real_ms(void *ctx) { struct timespec t; (void)ctx; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u; }

/* ---- a one-key domain with a revision and a frozen copy (M1-M4) ---------------------- */
static struct { char v[32], fv[32], staged[32]; uint32_t rev, frev, mark, marks; int dirty, settled, covered, viewed; } dom;
static uint32_t d_freeze(void *u) { (void)u; dom.marks++; memcpy(dom.fv, dom.v, sizeof dom.fv); dom.frev = dom.rev; dom.mark = dom.marks; return dom.marks; }
static int d_compose(void *u, uint32_t mark, const uint8_t *base, uint32_t n, int source, uint8_t *out, uint32_t cap, uint32_t *used) {
 (void)u; (void)mark; (void)source;
 *used = (uint32_t)snprintf((char *)out, cap, "x=%s\n", dom.fv);
 return n == *used && !memcmp(base, out, n) ? 1 : 0;
}
static int d_lookup(void *u, const uint8_t *k, uint16_t l, int cur, uint8_t *out, uint16_t cap) { (void)u; (void)k; (void)l; (void)cur; (void)cap; out[0] = 0; return 0; }
static int d_check(void *u, const uint8_t *d, uint16_t len, const struct ub_bus_media_ref *o) {
 (void)u; (void)o;
 if (len < 3 || len > 30 || memcmp(d, "x=", 2)) return UB_STORE_R_DELTA;
 snprintf(dom.staged, sizeof dom.staged, "%.*s", (int)len - 2, (const char *)d + 2);
 return 0;
}
static unsigned d_apply(void *u, struct ub_store_cover cover[UB_STORE_COVER_MAX]) {
 (void)u;
 memcpy(dom.v, dom.staged, sizeof dom.v); dom.rev++; dom.dirty = 1;
 cover[0].unit = 0; cover[0].revision = dom.rev;
 return 1;
}
static int d_covered(void *u, const struct ub_store_cover *c, unsigned n) { (void)u; dom.covered++; return n == 1 && c[0].revision == dom.rev; }
static const struct ub_store_domain submem = {
 UB_STORE_D_SUBMEM, UB_STORE_K_OVERLAY, 0, "/mnt/usb/sub/ub820_subtitles.cfg", 0, 0, 4096, 5000, 0,
 d_freeze, d_compose, d_lookup, d_check, d_apply, d_covered
};

/* ---- engage: the store and the bus server in one loop ---------------------------------------------- */
#define R_BD UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY)
static const struct ub_bus_op ops[] = {
 {UB_STORE_OP_COMMIT_SUBMEM, UB_BUS_K_MUTATE, 1, UB_STORE_COMMIT_HDR, UB_BUS_MUTATE_BODY_MAX, R_BD, UB_STORE_COMMIT_DEFER_MAX_MS},
 {UB_STORE_OP_STAGE_SUBMEM, UB_BUS_K_MUTATE, 0, UB_STORE_COMMIT_HDR, UB_BUS_MUTATE_BODY_MAX, R_BD, 0},
};
static const struct ub_bus_topic topics[] = {
 {UB_BUS_TOPIC_RECEIPT, 0, 0xffffffffu, 0},
 {UB_STORE_TOPIC_STATE, 0, 0xffffffffu, ub_store_render_state},
};
static void route(struct ub_bus_call *c) { ub_store_on_request(&S, c); }
static void ends(uint32_t session, int end) { ub_store_on_session(&S, session, fx_peer, end); }
static void store_events(void) {
 struct ub_store_event ev;
 while (ub_store_next(&S, &ev))
  if (ev.kind == UB_STORE_EV_DOMAIN_VIEWED && ev.u.view.media_gen) dom.viewed++;
  else if (ev.kind == UB_STORE_EV_DOMAIN_SETTLED && ev.u.settled.mark && ev.u.settled.mark == dom.mark) {
   dom.settled++;
   if (ev.u.settled.saved == UB_STORE_SAVED && dom.frev == dom.rev) dom.dirty = 0;
  }
}
/* engage's loop, in real time for the store's children; the bus is pumped (and its clock moved) as well */
static void loop(int ms, int (*done)(void)) {
 uint64_t end = real_ms(0) + (uint64_t)ms;
 while (real_ms(0) < end && !(done && done())) {
  struct ub_bus_watch w[2]; struct pollfd p[2];
  unsigned n = ub_store_watch(&S, w, 2);
  for (unsigned i = 0; i < n; i++) { p[i].fd = w[i].fd; p[i].events = w[i].events; p[i].revents = 0; }
  if (n) poll(p, n, 10); else usleep(5000);
  for (unsigned i = 0; i < n; i++) if (p[i].revents) ub_store_dispatch(&S, p[i].fd, p[i].revents);
  ub_store_tick(&S);
  store_events();
  pump();
  store_events();
 }
}
static int verified(void) { struct ub_store_state_hdr h; ub_store_status(&S, &h); return h.media_state == UB_STORE_M_VERIFIED; }
static int frozen(void) { return dom.marks >= 1; }
static int viewed(void) { return dom.viewed >= 1; }
static int settled(void) { return dom.settled >= 1; }
static unsigned sessions(void) {
 static char text[16384];
 struct ub_bus_json j; unsigned n = 0;
 ub_bus_json_init(&j, (uint8_t *)text, 0, sizeof text - 1);
 ub_bus_test_dump(&fx_srv, &j);
 text[j.pos < sizeof text - 1 ? j.pos : sizeof text - 1] = 0;
 for (char *p = text; (p = strstr(p, "\"state\":")); p++) n++;
 return n;
}
static uint16_t body(uint8_t *b, uint32_t seq, const char *delta) {
 struct ub_store_commit_hdr h = {{UB_STORE_D_SUBMEM, seq}, {0, 0, 0, 0}, UB_STORE_NOW, (uint16_t)strlen(delta), 0};
 ub_store_commit_hdr_put(b, &h); memcpy(b + 32, delta, strlen(delta));
 return (uint16_t)(32 + strlen(delta));
}

/* the producer: a child of this binary (role BDPLAY, bus_test.h), killed by the parent once deferred */
static int pipe_up[2], pipe_down[2], child_said;
static int child_commit(void *arg) {
 struct fx_client c; uint32_t t = 0; uint8_t b[64];
 struct ub_bus_client_cfg cfg;
 (void)arg;
 bus_child_fds(pipe_up[1], pipe_down[0]);
 for (unsigned i = 0; i < FX_CLIENTS; i++) fx_clients[i] = 0;
 memset(&c, 0, sizeof c); memset(&cfg, 0, sizeof cfg);
 cfg.service = UB_BUS_SVC_ENGAGE; cfg.role = UB_BUS_ROLE_BDPLAY; cfg.server_role = UB_BUS_ROLE_ENGAGE;
 if (ub_bus_client_open(&c.c, &cfg)) return 1;
 if (ub_bus_mutate(&c.c, UB_STORE_OP_COMMIT_SUBMEM, b, body(b, 1, "x=9"), 0, 0, &t)) return 2;
 for (int i = 0; i < 2000 && !(fx_last(&c, t) && fx_last(&c, t)->state == UB_BUS_M_DEFERRED); i++) {
  struct ub_bus_watch w[2]; struct pollfd p; unsigned n = ub_bus_client_watch(&c.c, w, 2);
  if (!n) return 3;
  p.fd = w[0].fd; p.events = w[0].events; p.revents = 0;
  if (poll(&p, 1, 5000) > 0) fx_cdispatch(&c.c, p.fd, p.revents);
  fx_ctick(&c.c);
 }
 if (!(fx_last(&c, t) && fx_last(&c, t)->state == UB_BUS_M_DEFERRED)) return 4;
 bus_signal(pipe_up[1]);
 bus_await(pipe_down[0]);                               /* killed here */
 return 0;
}
static int child_ready(void) {
 struct pollfd p = {pipe_up[0], POLLIN, 0};
 char ch;
 if (!child_said && poll(&p, 1, 0) > 0 && read(pipe_up[0], &ch, 1) == 1) child_said = 1;
 return child_said;
}

int main(int argc, char **argv) {
 static const uint32_t gate[] = {7};
 static struct fx_client g;
 struct ub_bus_server_cfg sc;
 struct ub_store_cfg cfg;
 char tool_path[512]; FILE *fp; long n; uint8_t *tool, b[64];
 uint32_t t2 = 0;
 pid_t child;
 (void)argc;
 snprintf(tool_path, sizeof tool_path, "%s", argv[0]);
 { char *s = strrchr(tool_path, '/'); snprintf(s ? s + 1 : tool_path, sizeof tool_path - (size_t)(s ? s + 1 - tool_path : 0), "store_fake_ufs"); }
 fp = fopen(tool_path, "rb"); if (!fp) { printf("no fake tool at %s\n", tool_path); return 1; }
 fseek(fp, 0, SEEK_END); n = ftell(fp); fseek(fp, 0, SEEK_SET);
 tool = malloc((size_t)n); if (fread(tool, 1, (size_t)n, fp) != (size_t)n) return 1; fclose(fp);
 signal(SIGPIPE, SIG_IGN);
 bus_test_setup();
 ub_store_root = W;
 sh("rm -rf " W " /tmp/fake /tmp/.ub820/store && mkdir -p /tmp/fake/stick/sub /tmp/.ub820 && chmod 700 /tmp/.ub820");
 disk();

 memset(&sc, 0, sizeof sc);
 sc.service = UB_BUS_SVC_ENGAGE; sc.role = UB_BUS_ROLE_ENGAGE; sc.sessions_max = 1;
 sc.ops = ops; sc.op_count = 2; sc.topics = topics; sc.topic_count = 2; sc.user = &S; sc.now = bus_now;
 CHECK(ub_bus_server_open(&fx_srv, &sc) == 0);
 handler = route; session_end = ends;
 memset(&cfg, 0, sizeof cfg);
 cfg.firmware = 7; cfg.write_firmwares = gate; cfg.write_firmware_count = 1; cfg.raw_firmwares = gate; cfg.raw_firmware_count = 1;
 cfg.tool = tool; cfg.tool_size = (uint32_t)n; cfg.bus = &fx_srv; cfg.now = real_ms;
 CHECK(ub_store_open(&S, &cfg) == 0);
 CHECK(ub_store_domain_add(&S, &submem) == 0);
 loop(5000, verified);
 CHECK(verified());
 loop(5000, viewed);                                    /* the domain's first read has landed */
 CHECK(viewed());
 { FILE *pl = fopen("/tmp/fake/plan", "w"); fputs("hold\n", pl); fclose(pl); unlink("/tmp/fake/count"); }   /* the flush's run 1 */

 /* 1. the producer (a child process: GONE needs a dead peer) commits; deferred, frozen, its flush held */
 CHECK(pipe(pipe_up) == 0 && pipe(pipe_down) == 0);
 child = bus_fork(child_commit, 0);
 loop(5000, child_ready);
 CHECK(child_said == 1 && fx_calls == 1);
 loop(3000, frozen);
 CHECK(frozen() && dom.covered == 1 && !dom.settled);
 /* 2. the producer dies: DETACHED, then GONE; the session is kept while its ref is pending */
 kill(child, SIGKILL); CHECK(bus_wait(child) == 128 + SIGKILL);
 pump();
 for (int i = 0; i < 5 && !fx_gone; i++) advance(1000);
 CHECK(fx_detached == 1 && fx_gone == 1 && sessions() == 1 && !dom.settled);
 /* 3. the flush ends: the ref settles through the bus, the value is on the stick, the session goes */
 sh("touch /tmp/fake/release");
 loop(5000, settled);
 loop(200, 0);
 CHECK(settled() && stick_is("sub/ub820_subtitles.cfg", "x=9\n") && !dom.dirty);
 for (int i = 0; i < 5 && sessions(); i++) advance(1000);
 CHECK(sessions() == 0);
 /* 4. the one slot is free again: a new incarnation, its STAGE seq 1 admitted at once */
 CHECK(fx_client_open(&g, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_BDPLAY, UB_BUS_ROLE_ENGAGE, 0) == 0 && g.link == UB_BUS_LINK_READY);
 CHECK(ub_bus_mutate(&g.c, UB_STORE_OP_STAGE_SUBMEM, b, body(b, 1, "x=4"), 0, 0, &t2) == 0);
 pump(); fx_cdrain(&g.c);
 CHECK(fx_last(&g, t2) && fx_last(&g, t2)->state == UB_BUS_M_DONE && fx_last(&g, t2)->result == UB_BUS_OK && !strcmp(dom.v, "4"));
 fx_client_close(&g);
 ub_store_close(&S);
 ub_bus_server_close(&fx_srv);
 free(tool);
 return bus_test_end("submem_cover_test", "K14 on the real bus: a deferred COMMIT frozen, its producer GONE, the session kept until the "
                     "store settles the ref, the value on the stick, the slot free for the next incarnation");
}
