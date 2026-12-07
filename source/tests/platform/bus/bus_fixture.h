/* A test server, raw peers and the pump of the bus service tests (bus_session_test.c,
 * bus_client_test.c, bus_ctl_test.c, bus_blob_test.c).
 *
 * The test server is a stand-in for engage (service "engage", role ENGAGE) with a small op
 * table: DONE-style ops of family 0, deferred families PICK (1), EDIT (2) and SAVE (3), a
 * role-masked op, a sized op, a query and a report; topics RECEIPT, STATE (any role) and
 * SETTINGS (apl_setting only). What a handler does is the test's: `handler` is called for
 * every request after the fixture counted it.
 *
 * The endpoints are pulled as an owner pulls them: fx_sdrain / fx_cdrain take every event
 * (ub_bus_*_next until 0) and hand it to the test's handlers and records; fx_sdispatch,
 * fx_stick, fx_cdispatch and fx_ctick are dispatch or tick followed by that drain.
 * pump() drains every endpoint, then hands every ready descriptor to its owner, until a
 * drained round finds nothing ready (poll with a zero timeout: no waiting, and every frame
 * sent in this process is readable at once). Time moves only through bus_clock.
 */
#ifndef UB_BUS_FIXTURE_H
#define UB_BUS_FIXTURE_H
#include "tests/platform/bus/bus_test.h"
#include "platform/bus/frame.h"

enum {
 OP_DONE = 0x0101, OP_SELECT = 0x0102, OP_OFF = 0x0103, OP_LINE = 0x0104, OP_CANCEL = 0x0105, OP_COMMIT = 0x0106,
 OP_PREVIEW = 0x0107, OP_SETTING_ONLY = 0x0110, OP_SIZED = 0x0111, OP_QUERY = 0x0120, OP_PAGED = 0x0121, OP_PAGED2 = 0x0122, OP_REPORT = 0x0130,
 OP_AUDIO = 0x0501,
 F_PICK = 1, F_EDIT = 2, F_SAVE = 3,
 TOPIC_STATE = 0x0101, TOPIC_SETTINGS = 0x0102
};
#define R_ALL (UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_SETTING))
static const struct ub_bus_op fx_ops[] = {
 {OP_DONE, UB_BUS_K_MUTATE, 0, 0, 1024, R_ALL, 0},
 {OP_SELECT, UB_BUS_K_MUTATE, F_PICK, 0, 64, R_ALL, 10000},
 {OP_OFF, UB_BUS_K_MUTATE, 0, 0, 64, R_ALL, 0},
 {OP_LINE, UB_BUS_K_MUTATE, F_EDIT, 0, 64, R_ALL, 10000},
 {OP_CANCEL, UB_BUS_K_MUTATE, F_EDIT, 0, 64, R_ALL, 10000},
 {OP_PREVIEW, UB_BUS_K_MUTATE, F_EDIT, 0, 64, R_ALL, 10000},
 {OP_COMMIT, UB_BUS_K_MUTATE, F_SAVE, 0, 64, R_ALL, 20000},
 {OP_SETTING_ONLY, UB_BUS_K_MUTATE, 0, 0, 64, UB_BUS_ROLE_BIT(UB_BUS_ROLE_SETTING), 0},
 {OP_SIZED, UB_BUS_K_MUTATE, 0, 4, 8, R_ALL, 0},
 {OP_QUERY, UB_BUS_K_QUERY, 0, 0, 256, R_ALL | UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL), 0},
 {OP_PAGED, UB_BUS_K_QUERY, 0, 8, 8, R_ALL, 0},
 {OP_PAGED2, UB_BUS_K_QUERY, 0, 8, 8, R_ALL, 0},
 {OP_REPORT, UB_BUS_K_REPORT, 0, 0, 256, UB_BUS_ROLE_BIT(UB_BUS_ROLE_MGR), 0},
};
static uint32_t fx_topic_rev[2];
static uint16_t fx_render(void *u, uint16_t topic, uint32_t *rev, uint8_t *b, uint16_t cap) {
 (void)u; (void)cap;
 uint32_t r = fx_topic_rev[topic == TOPIC_SETTINGS];
 *rev = r; ub_bus_put32(b, r);
 return 4;
}
static const struct ub_bus_topic fx_topics[] = {
 {UB_BUS_TOPIC_RECEIPT, 0, 0xffffffffu, 0},
 {TOPIC_STATE, 0, 0xffffffffu, fx_render},
 {TOPIC_SETTINGS, 0, UB_BUS_ROLE_BIT(UB_BUS_ROLE_SETTING), fx_render},
};

static struct ub_bus_server fx_srv;
static struct ub_bus_server *fx_servers[2] = {&fx_srv, 0};   /* the servers pump() serves */
static unsigned fx_calls, fx_detached, fx_gone;
static uint16_t fx_last_op;
static uint32_t fx_last_session;
static void (*handler)(struct ub_bus_call *c);
static void (*session_end)(uint32_t session, int end);
static const struct ub_bus_peer *fx_peer;   /* the peer of the SESSION event being handled */
/* the second server's requests, when a test runs two (not counted in fx_calls) */
static void (*fx_handler1)(struct ub_bus_call *c);
static void fx_server_event(struct ub_bus_server *s, const struct ub_bus_server_event *ev) {
 if (ev->kind == UB_BUS_SEV_REQUEST && fx_handler1 && s == fx_servers[1]) { fx_handler1(ev->call); return; }
 if (ev->kind == UB_BUS_SEV_REQUEST) {
  fx_calls++; fx_last_op = ub_bus_call_op(ev->call)->op; fx_last_session = ub_bus_call_session(ev->call);
  if (handler) handler(ev->call);
  return;
 }
 fx_peer = &ev->peer;
 if (ev->end == UB_BUS_END_DETACHED) fx_detached++; else fx_gone++;
 if (session_end) session_end(ev->session, ev->end);
}
/* every event of a server, to the test's handlers; the number taken */
static unsigned fx_sdrain(struct ub_bus_server *s) {
 struct ub_bus_server_event ev; unsigned n = 0;
 while (ub_bus_server_next(s, &ev)) { fx_server_event(s, &ev); n++; }
 return n;
}
static void fx_sdispatch(struct ub_bus_server *s, int fd, short revents) { ub_bus_server_dispatch(s, fd, revents); fx_sdrain(s); }
static void fx_stick(struct ub_bus_server *s) { ub_bus_server_tick(s); fx_sdrain(s); }
static void (*fx_dump)(void *user, struct ub_bus_json *j);
static int fx_open_as(struct ub_bus_server *s, const char *service, uint32_t role) {
 struct ub_bus_server_cfg cfg;
 memset(&cfg, 0, sizeof cfg);
 cfg.service = service; cfg.role = role; cfg.sessions_max = 16;
 cfg.ops = fx_ops; cfg.op_count = sizeof fx_ops / sizeof fx_ops[0];
 cfg.topics = fx_topics; cfg.topic_count = 3;
 cfg.dump = fx_dump;
 cfg.now = bus_now;
 return ub_bus_server_open(s, &cfg);
}
static void fx_reset(void) {
 fx_calls = fx_detached = fx_gone = 0; handler = 0; session_end = 0;
}

/* ---- registered library clients ---------------------------------------------------- */
#define FX_CLIENTS 4
static struct ub_bus_client *fx_clients[FX_CLIENTS];
static void fx_register(struct ub_bus_client *c) {
 for (unsigned i = 0; i < FX_CLIENTS; i++) if (!fx_clients[i]) { fx_clients[i] = c; return; }
}
static void fx_unregister(struct ub_bus_client *c) {
 for (unsigned i = 0; i < FX_CLIENTS; i++) if (fx_clients[i] == c) fx_clients[i] = 0;
}
static unsigned fx_cdrain(struct ub_bus_client *c);
/* drains and hands readiness to the owners until nothing is ready; returns the rounds that
 * had readiness */
static unsigned pump(void) {
 unsigned rounds = 0;
 for (unsigned guard = 0; guard < 1000u; guard++) {
  struct pollfd p[64]; void *own[64]; int kind[64]; unsigned n = 0;
  for (unsigned k = 0; k < 2; k++) if (fx_servers[k]) fx_sdrain(fx_servers[k]);
  for (unsigned k = 0; k < FX_CLIENTS; k++) if (fx_clients[k]) fx_cdrain(fx_clients[k]);
  for (unsigned k = 0; k < 2; k++) {
   struct ub_bus_watch w[UB_BUS_WATCH_MAX]; unsigned m;
   if (!fx_servers[k]) continue;
   m = ub_bus_server_watch(fx_servers[k], w, UB_BUS_WATCH_MAX);
   for (unsigned i = 0; i < m; i++) { p[n].fd = w[i].fd; p[n].events = w[i].events; p[n].revents = 0; own[n] = fx_servers[k]; kind[n++] = 0; }
  }
  for (unsigned k = 0; k < FX_CLIENTS; k++) {
   struct ub_bus_watch w[2]; unsigned m;
   if (!fx_clients[k]) continue;
   m = ub_bus_client_watch(fx_clients[k], w, 2);
   for (unsigned i = 0; i < m; i++) { p[n].fd = w[i].fd; p[n].events = w[i].events; p[n].revents = 0; own[n] = fx_clients[k]; kind[n++] = 1; }
  }
  if (poll(p, n, 0) <= 0) return rounds;
  rounds++;
  for (unsigned i = 0; i < n; i++) {
   if (!p[i].revents) continue;
   if (kind[i]) ub_bus_client_dispatch(own[i], p[i].fd, p[i].revents);
   else ub_bus_server_dispatch(own[i], p[i].fd, p[i].revents);
  }
 }
 printf("FAIL pump: no quiescence after 1000 rounds\n"); bus_test_failures++;
 return rounds;
}
/* advance the fake clock, tick everything, pump (which drains) */
static void advance(uint64_t ms) {
 bus_clock += ms;
 for (unsigned k = 0; k < 2; k++) if (fx_servers[k]) ub_bus_server_tick(fx_servers[k]);
 for (unsigned k = 0; k < FX_CLIENTS; k++) if (fx_clients[k]) ub_bus_client_tick(fx_clients[k]);
 pump();
}

/* ---- the library client and what it reported --------------------------------------- */
#define FX_OUT 64
struct fx_out { struct ub_bus_outcome o; uint8_t body[128]; };
struct fx_client {
 struct ub_bus_client c;   /* first: a registered struct ub_bus_client is an fx_client */
 int link, resumed, links;
 unsigned nout, nevent, nquery;
 struct fx_out out[FX_OUT];
 struct { uint16_t topic; uint32_t rev; } event[FX_OUT];
 struct { uint32_t ticket; int32_t result; uint32_t aux; uint16_t len; uint8_t restarted; uint8_t body[UB_BUS_FRAME_MAX]; } query[8];
};
/* sees every MUTATION event before it is recorded (a test may call the bus from it) */
static void (*fx_mutation_hook)(struct fx_client *f, const struct ub_bus_outcome *o);
static void fx_client_event(struct fx_client *f, const struct ub_bus_client_event *ev) {
 switch (ev->kind) {
 case UB_BUS_CEV_LINK:
  f->link = ev->u.link.state; f->resumed = ev->u.link.resumed; f->links++;
  return;
 case UB_BUS_CEV_EVENT:
  if (f->nevent < FX_OUT) { f->event[f->nevent].topic = ev->u.event.topic; f->event[f->nevent].rev = ev->u.event.rev; f->nevent++; }
  return;
 case UB_BUS_CEV_MUTATION: {
  struct ub_bus_outcome o = ev->u.mut;
  if (fx_mutation_hook) fx_mutation_hook(f, &o);
  if (f->nout >= FX_OUT) return;
  f->out[f->nout].o = o;
  if (o.body_len && o.body_len <= 128) memcpy(f->out[f->nout].body, o.body, o.body_len);
  f->nout++;
  return;
 }
 case UB_BUS_CEV_QUERY:
  if (f->nquery >= 8) return;
  f->query[f->nquery].ticket = ev->u.query.ticket; f->query[f->nquery].result = ev->u.query.result;
  f->query[f->nquery].aux = ev->u.query.aux; f->query[f->nquery].len = ev->u.query.body_len;
  f->query[f->nquery].restarted = ev->u.query.restarted;
  if (ev->u.query.body_len) memcpy(f->query[f->nquery].body, ev->u.query.body, ev->u.query.body_len);
  f->nquery++;
  return;
 }
}
static unsigned fx_cdrain(struct ub_bus_client *c) {
 struct ub_bus_client_event ev; unsigned n = 0;
 while (ub_bus_client_next(c, &ev)) { fx_client_event((struct fx_client *)(void *)c, &ev); n++; }
 return n;
}
static void fx_cdispatch(struct ub_bus_client *c, int fd, short revents) { ub_bus_client_dispatch(c, fd, revents); fx_cdrain(c); }
static void fx_ctick(struct ub_bus_client *c) { ub_bus_client_tick(c); fx_cdrain(c); }
static int fx_client_open(struct fx_client *f, const char *service, uint32_t role, uint32_t server_role, uint32_t topics) {
 struct ub_bus_client_cfg cfg;
 memset(f, 0, sizeof *f);
 memset(&cfg, 0, sizeof cfg);
 cfg.service = service; cfg.role = role; cfg.server_role = server_role; cfg.topics = topics;
 cfg.now = bus_now;
 if (ub_bus_client_open(&f->c, &cfg)) return -1;
 fx_register(&f->c);
 pump();
 return 0;
}
static void fx_client_close(struct fx_client *f) { fx_unregister(&f->c); ub_bus_client_close(&f->c); pump(); }
/* the last outcome reported for a ticket (0 if none) */
static const struct ub_bus_outcome *fx_last(const struct fx_client *f, uint32_t ticket) {
 for (unsigned i = f->nout; i; i--) if (f->out[i - 1].o.ticket == ticket) return &f->out[i - 1].o;
 return 0;
}
static unsigned fx_count(const struct fx_client *f, uint32_t ticket, uint8_t state) {
 unsigned n = 0;
 for (unsigned i = 0; i < f->nout; i++) n += f->out[i].o.ticket == ticket && f->out[i].o.state == state;
 return n;
}

/* ---- raw peers: frames written and read by hand -------------------------------------- */
static int raw_connect(const char *service) {
 struct sockaddr_un a = {.sun_family = AF_UNIX};
 int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
 snprintf(a.sun_path, sizeof a.sun_path, "%s/%s.sock", UB_BUS_RUN_DIR, service);
 if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a)) { if (fd >= 0) close(fd); return -1; }
 pump();   /* the server accepts and authenticates */
 return fd;
}
static void raw_send(int fd, uint8_t kind, uint8_t disp, uint16_t op, uint32_t seq, int32_t result, uint32_t aux, const void *body, uint16_t len) {
 uint8_t f[UB_BUS_FRAME_MAX];
 uint16_t n = ub_bus_frame_put(f, kind, disp, op, seq, result, aux, body, len);
 if (send(fd, f, n, MSG_NOSIGNAL) != n) { printf("FAIL raw send\n"); bus_test_failures++; }
}
/* the next frame on a raw socket after pumping: its size, 0 EOF, -1 nothing */
static int raw_recv(int fd, struct ub_bus_hdr *h, uint8_t *body) {
 uint8_t f[UB_BUS_FRAME_MAX];
 pump();
 ssize_t n = recv(fd, f, sizeof f, MSG_DONTWAIT);
 if (n < 0) return -1;
 if (n == 0) return 0;
 if (ub_bus_frame_decode(f, (size_t)n, h)) { printf("FAIL raw recv: an invalid frame\n"); bus_test_failures++; return -1; }
 if (body) memcpy(body, f + UB_BUS_HDR_BYTES, h->body_len);
 return (int)n;
}
static int raw_hello(int fd, uint32_t role, uint32_t topics, struct ub_bus_hello_ack *ack) {
 struct ub_bus_hello h = {role, ub_bus_build_id(), 0, 0, topics}; uint8_t b[UB_BUS_FRAME_MAX]; struct ub_bus_hdr hd;
 ub_bus_hello_put(b, &h);
 raw_send(fd, UB_BUS_K_HELLO, 0, 0, 0, 0, 0, b, 16);
 if (raw_recv(fd, &hd, b) <= 0 || hd.kind != UB_BUS_K_HELLO_ACK) return -100;
 if (hd.disp != UB_BUS_D_DONE) return hd.result;
 return ack ? ub_bus_hello_ack_get(b, ack) : 0;
}
/* skips events until an answer arrives */
static int raw_answer(int fd, struct ub_bus_hdr *h, uint8_t *body) {
 for (int i = 0; i < 64; i++) {
  int n = raw_recv(fd, h, body);
  if (n <= 0) return n;
  if (h->kind != UB_BUS_K_EVENT) return n;
 }
 return -1;
}
static int raw_mutate(int fd, uint16_t op, uint32_t seq, const void *body, uint16_t len, struct ub_bus_hdr *h) {
 raw_send(fd, UB_BUS_K_MUTATE, 0, op, seq, 0, 0, body, len);
 return raw_answer(fd, h, 0);
}
/* closes every inherited descriptor in a forked child but the ones it keeps */
static void bus_child_fds(int keep1, int keep2) {
 for (int fd = 3; fd < 1024; fd++) if (fd != keep1 && fd != keep2) close(fd);
}
#endif
