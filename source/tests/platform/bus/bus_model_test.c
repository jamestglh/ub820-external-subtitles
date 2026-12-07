/* The bus runtime model (pull API, write health beside the phase), one deterministic test per
 * invariant, on the host with ASan, UBSan and the alignment sanitizer.
 *   M-1..M-8  the model's invariants: evidence first under wr_dead, events before the work they
 *             can invalidate, the bounded event ring, commit on acceptance, close from inside
 *             an event, the wr_dead bound, pure serializers and POLLOUT liveness, DUMP restarts
 *             and one reconciliation lookup per number;
 *   M-9..M-11 the two choke points: one retire path (evidence first), one close path (a deadline
 *             reads before it closes), and deadline() showing work an owner left undone;
 *   S-n, C-n  server and client transitions kept from the earlier model (DRAINING's successor
 *             is wr_dead; nested readiness is gone with the callbacks);
 *   T-n       engage ctl's page and cursor rules; B-n the blob lane's failure paths; I-n the
 *             identity parser.
 * The endpoints are driven by hand (dispatch, tick, next) wherever an interleaving matters; a
 * stand-in server is a listening socket this test answers frame by frame. */
#include "tests/platform/bus/bus_fixture.h"
#include "platform/bus/blob.h"
#include "platform/bus/keys.h"
#include <sys/resource.h>

static struct ub_bus_ref ref_a;
static void srv_up(void) { fx_reset(); fx_servers[0] = &fx_srv; CHECK(fx_open_as(&fx_srv, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_ENGAGE) == 0); }
static void srv_down(void) { ub_bus_server_close(&fx_srv); fx_servers[0] = 0; }
static void h_done(struct ub_bus_call *c) {
 if (ub_bus_call_op(c)->kind == UB_BUS_K_QUERY) { ub_bus_answer(c, 0, 0, "q", 1); return; }
 if (ub_bus_call_op(c)->family) { ub_bus_defer(c, 500, &ref_a); return; }
 ub_bus_done(c, 0, 0, 0);
}
static char dump_buf[8192];
static const char *dump(void) {
 struct ub_bus_json j;
 ub_bus_json_init(&j, (uint8_t *)dump_buf, 0, sizeof dump_buf - 1);
 ub_bus_test_dump(&fx_srv, &j);
 dump_buf[j.pos < sizeof dump_buf - 1 ? j.pos : sizeof dump_buf - 1] = 0;
 return dump_buf;
}
static int conn_fd(unsigned k) {   /* the server's end of its k-th connection (after the listener) */
 struct ub_bus_watch w[UB_BUS_WATCH_MAX]; unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
 return n > k + 1u ? w[k + 1u].fd : -1;
}
static short conn_events(unsigned k) {
 struct ub_bus_watch w[UB_BUS_WATCH_MAX]; unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
 return n > k + 1u ? w[k + 1u].events : 0;
}
static int client_fd(struct fx_client *f) { struct ub_bus_watch w[2]; return ub_bus_client_watch(&f->c, w, 2) ? w[0].fd : -1; }
static short client_events(struct fx_client *f) { struct ub_bus_watch w[2]; return ub_bus_client_watch(&f->c, w, 2) ? w[0].events : 0; }

/* a send hook: counts the frames an endpoint tries to send on one descriptor (or any, fd -1) of
 * one kind (or any, 0), and passes them, holds them (EAGAIN) or fails them (EPIPE) */
enum { H_PASS, H_EAGAIN, H_EPIPE };
static int hk_fd = -1, hk_mode; static uint8_t hk_kind; static unsigned hk_sends;
static ssize_t hook(int fd, const uint8_t *f, size_t n) {
 (void)n;
 if ((hk_fd >= 0 && fd != hk_fd) || (hk_kind && f[6] != hk_kind)) return -2;
 hk_sends++;
 if (hk_mode == H_EAGAIN) { errno = EAGAIN; return -1; }
 if (hk_mode == H_EPIPE) { errno = EPIPE; return -1; }
 return -2;
}
static void hook_on(int fd, uint8_t kind, int mode) { hk_fd = fd; hk_kind = kind; hk_mode = mode; hk_sends = 0; ub_bus_test.send = hook; }
static void hook_off(void) { ub_bus_test.send = 0; hk_fd = -1; hk_kind = 0; hk_mode = H_PASS; }

/* the events of a hand-driven client, kept by kind */
struct evs { unsigned n; struct { uint8_t kind, state, resumed, restarted; uint32_t ticket; int32_t result, detail; uint32_t aux; } e[80]; };
static int take(struct ub_bus_client *c, struct evs *l) {   /* one event into l: 1, or 0 none */
 struct ub_bus_client_event ev;
 if (!ub_bus_client_next(c, &ev)) return 0;
 if (l->n < 80) {
  l->e[l->n].kind = ev.kind; l->e[l->n].state = 0; l->e[l->n].resumed = 0; l->e[l->n].restarted = 0;
  l->e[l->n].ticket = 0; l->e[l->n].result = 0; l->e[l->n].detail = 0; l->e[l->n].aux = 0;
  if (ev.kind == UB_BUS_CEV_LINK) { l->e[l->n].state = ev.u.link.state; l->e[l->n].resumed = ev.u.link.resumed; }
  if (ev.kind == UB_BUS_CEV_MUTATION) {
   l->e[l->n].state = ev.u.mut.state; l->e[l->n].ticket = ev.u.mut.ticket; l->e[l->n].result = ev.u.mut.result;
   l->e[l->n].detail = ev.u.mut.detail; l->e[l->n].aux = ev.u.mut.deadline_ms;
  }
  if (ev.kind == UB_BUS_CEV_QUERY) { l->e[l->n].ticket = ev.u.query.ticket; l->e[l->n].result = ev.u.query.result; l->e[l->n].restarted = ev.u.query.restarted; }
 }
 l->n++;
 return 1;
}
static unsigned take_all(struct ub_bus_client *c, struct evs *l) { unsigned n = 0; while (take(c, l)) n++; return n; }

/* ---- the stand-in server ------------------------------------------------------------------ */
static int st_l = -1, st_c = -1;
static void stand_open(void) {
 struct sockaddr_un a = {.sun_family = AF_UNIX};
 snprintf(a.sun_path, sizeof a.sun_path, "%s/%s.sock", UB_BUS_RUN_DIR, UB_BUS_SVC_ENGAGE);
 unlink(a.sun_path);
 st_l = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK, 0);
 CHECK(st_l >= 0 && !bind(st_l, (struct sockaddr *)&a, sizeof a) && !listen(st_l, 8));
}
static void stand_close(void) { if (st_c >= 0) close(st_c); if (st_l >= 0) close(st_l); st_c = st_l = -1; }
static void stand_raw(uint8_t kind, uint8_t disp, uint16_t op, uint32_t seq, int32_t result, uint32_t aux, const void *b, uint16_t len) {
 uint8_t f[UB_BUS_FRAME_MAX]; uint16_t n = ub_bus_frame_put(f, kind, disp, op, seq, result, aux, b, len);
 CHECK(send(st_c, f, n, MSG_NOSIGNAL) == n);
}
static int stand_recv(struct ub_bus_hdr *h, uint8_t *body) {
 uint8_t f[UB_BUS_FRAME_MAX];
 pump();
 if (st_c < 0) st_c = accept4(st_l, 0, 0, SOCK_NONBLOCK);
 if (st_c < 0) return -1;
 ssize_t n = recv(st_c, f, sizeof f, MSG_DONTWAIT);
 if (n <= 0) return (int)n;
 if (ub_bus_frame_decode(f, (size_t)n, h)) return -2;
 if (body) memcpy(body, f + 24, h->body_len);
 return (int)n;
}
static void stand_ack_raw(uint32_t last_seq, uint16_t state, uint8_t header_minor) {
 uint8_t b[16], f[64];
 struct ub_bus_hello_ack a = {ub_bus_build_id(), 0, state, last_seq, 1};
 ub_bus_hello_ack_put(b, &a);
 uint16_t n = ub_bus_frame_put(f, UB_BUS_K_HELLO_ACK, UB_BUS_D_DONE, 0, 0, 0, 0, b, 16);
 f[5] = header_minor;
 CHECK(send(st_c, f, n, MSG_NOSIGNAL) == n);
}
static void stand_ack(uint32_t last_seq, uint16_t state, uint8_t header_minor) {
 struct ub_bus_hdr h; uint8_t b[64];
 CHECK(stand_recv(&h, b) > 0 && h.kind == UB_BUS_K_HELLO);
 stand_ack_raw(last_seq, state, header_minor);
 pump();
}
static void stand_receipt(uint32_t seq, int32_t detail) {
 uint8_t b[20]; struct ub_bus_receipt r = {seq, 1, UB_BUS_O_APPLIED, 0, 0, detail, 0};
 ub_bus_receipt_put(b, &r);
 stand_raw(UB_BUS_K_EVENT, 0, UB_BUS_TOPIC_RECEIPT, 0, 0, 1, b, 20);
}
/* the stand-in's next connection, already waiting (the client connected in a tick) */
static int stand_accept_hello(void) {
 struct ub_bus_hdr h; uint8_t f[UB_BUS_FRAME_MAX];
 if (st_c >= 0) close(st_c);
 st_c = accept4(st_l, 0, 0, SOCK_NONBLOCK);
 ssize_t n = st_c >= 0 ? recv(st_c, f, sizeof f, MSG_DONTWAIT) : -1;
 return n > 0 && !ub_bus_frame_decode(f, (size_t)n, &h) && h.kind == UB_BUS_K_HELLO ? 0 : -1;
}
static int stand_quiet(void) { uint8_t f[64]; return st_c >= 0 && recv(st_c, f, sizeof f, MSG_DONTWAIT) < 0 && errno == EAGAIN; }

/* ---- server children (replacement incarnations) -------------------------------------------- */
static int pup[2], pdown[2];
static void h_inc1(struct ub_bus_call *c) {
 uint16_t op = ub_bus_call_op(c)->op;
 if (op == OP_SELECT || op == OP_LINE) { ub_bus_defer(c, 500, &ref_a); return; }
 if (op == OP_OFF) { ub_bus_busy(c, 60000); return; }
 if (ub_bus_call_op(c)->kind == UB_BUS_K_QUERY) { ub_bus_answer(c, 0, 0, "q", 1); return; }
 ub_bus_done(c, 0, 0, 0);   /* answered first: the request is borrowed only until the next server call */
 bus_signal(pup[1]);
 bus_await(pdown[0]);       /* then the process stops serving: killed here, its answer unsent */
}
static void h_inc2(struct ub_bus_call *c) {
 if (ub_bus_call_op(c)->kind == UB_BUS_K_QUERY) { ub_bus_answer(c, 0, 0, "n", 1); return; }
 ub_bus_done(c, 0, 0, 0);
}
static int server_child(void *arg) {
 bus_child_fds(pup[1], pdown[0]);
 for (unsigned i = 0; i < FX_CLIENTS; i++) fx_clients[i] = 0;
 fx_servers[0] = 0;
 fx_reset(); handler = arg ? h_inc2 : h_inc1;
 bus_write_engage_lock(getpid());
 if (fx_open_as(&fx_srv, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_ENGAGE)) return 1;
 bus_signal(pup[1]);
 for (;;) {
  struct ub_bus_watch w[UB_BUS_WATCH_MAX]; struct pollfd p[UB_BUS_WATCH_MAX]; unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
  for (unsigned k = 0; k < n; k++) { p[k].fd = w[k].fd; p[k].events = w[k].events; p[k].revents = 0; }
  uint64_t d = ub_bus_server_deadline(&fx_srv);
  if (poll(p, n, d ? -1 : 0) > 0) for (unsigned k = 0; k < n; k++) if (p[k].revents) ub_bus_server_dispatch(&fx_srv, p[k].fd, p[k].revents);
  fx_sdrain(&fx_srv);
 }
}
/* drives an unregistered client against a real server process until cond holds (64 readiness
 * turns, each waiting at most 10 s: a failure, never a wait for success) */
static int wait_on(struct fx_client *f, int (*cond)(struct fx_client *)) {
 for (int i = 0; i < 64; i++) {
  fx_cdrain(&f->c);
  if (cond(f)) return 0;
  struct ub_bus_watch w[2]; struct pollfd p;
  if (!ub_bus_client_watch(&f->c, w, 2)) { fx_ctick(&f->c); continue; }
  p.fd = w[0].fd; p.events = w[0].events; p.revents = 0;
  if (poll(&p, 1, 10000) <= 0) return -1;
  ub_bus_client_dispatch(&f->c, p.fd, p.revents);
 }
 return -1;
}
static uint32_t wt;
static int is_ready(struct fx_client *f) { return f->link == UB_BUS_LINK_READY; }
static int is_down(struct fx_client *f) { return f->link == UB_BUS_LINK_DOWN; }
static int is_deferred(struct fx_client *f) { return fx_last(f, wt) && fx_last(f, wt)->state == UB_BUS_M_DEFERRED; }
static int is_done(struct fx_client *f) { return fx_last(f, wt) && fx_last(f, wt)->state == UB_BUS_M_DONE; }
static int is_queued(struct fx_client *f) { return fx_last(f, wt) && fx_last(f, wt)->state == UB_BUS_M_QUEUED; }
static int has_query(struct fx_client *f) { return f->nquery > 0; }
static void child_start(void *arg, pid_t *p) {
 *p = bus_fork(server_child, arg);
 CHECK(bus_await(pup[0]) == 0);
}
static void child_end(pid_t p) { kill(p, SIGKILL); bus_wait(p); bus_write_engage_lock(getpid()); }

/* ==== M-1: a resumed HELLO_ACK, a retained receipt and the hang-up in one readiness ======== */
static void m1(void) {
 struct fx_client f; uint32_t t; struct ub_bus_hdr h; uint8_t b[64]; struct evs l = {0};
 CASE("M-1 resumed HELLO_ACK + retained RECEIPT + HUP: READY(resumed), TERMINAL, DOWN, nothing written");
 stand_open();
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t) == 0 && stand_recv(&h, b) > 0 && h.seq == 1);
 stand_raw(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DEFERRED, OP_SELECT, 1, 0, 60000, 0, 0);
 pump();
 CHECK(fx_last(&f, t) && fx_last(&f, t)->state == UB_BUS_M_DEFERRED);
 close(st_c); st_c = -1; pump();
 CHECK(f.link == UB_BUS_LINK_DOWN);
 fx_unregister(&f.c);
 ub_bus_client_tick(&f.c); CHECK(take_all(&f.c, &l) == 0);   /* reconnected, HELLO sent */
 CHECK(stand_accept_hello() == 0);
 stand_ack_raw(1, UB_BUS_SESSION_RESUMED, 0);   /* the same server, which settled it meanwhile */
 stand_receipt(1, 4);
 close(st_c); st_c = -1;
 hook_on(client_fd(&f), 0, H_PASS);
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN | POLLHUP);
 CHECK(take_all(&f.c, &l) == 3);
 CHECK(l.e[0].kind == UB_BUS_CEV_LINK && l.e[0].state == UB_BUS_LINK_READY && l.e[0].resumed == 1);
 CHECK(l.e[1].kind == UB_BUS_CEV_MUTATION && l.e[1].ticket == t && l.e[1].state == UB_BUS_M_TERMINAL && l.e[1].detail == 4);
 CHECK(l.e[2].kind == UB_BUS_CEV_LINK && l.e[2].state == UB_BUS_LINK_DOWN);
 CHECK(hk_sends == 0);
 hook_off();
 ub_bus_client_close(&f.c);
 stand_close();
}

/* ==== M-2: an event is taken before the work it can invalidate ============================ */
static void m2(void) {
 struct fx_client f; uint32_t t; struct ub_bus_hdr h; uint8_t b[64]; struct evs l = {0};
 CASE("M-2 BUSY(aux 0): QUEUED(E_BUSY) is taken before any retry; abandoning it sends nothing");
 stand_open();
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "x", 1, 0, 0, &t) == 0 && stand_recv(&h, b) > 0 && h.seq == 1);
 fx_unregister(&f.c);
 stand_raw(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_BUSY, OP_DONE, 1, UB_BUS_E_BUSY, 0, 0, 0);
 hook_on(client_fd(&f), UB_BUS_K_MUTATE, H_PASS);
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN);
 CHECK(take(&f.c, &l) == 1 && l.e[0].kind == UB_BUS_CEV_MUTATION && l.e[0].ticket == t && l.e[0].state == UB_BUS_M_QUEUED &&
       l.e[0].result == UB_BUS_E_BUSY && l.e[0].aux == 0);
 CHECK(hk_sends == 0);
 CHECK(ub_bus_abandon(&f.c, t) == 0);
 CHECK(take_all(&f.c, &l) == 1 && l.e[1].state == UB_BUS_M_ABANDONED && l.e[1].ticket == t);
 CHECK(hk_sends == 0 && stand_quiet());
 hook_off();
 ub_bus_client_close(&f.c);
 CASE("M-2 HELLO_ACK then EOF in one readiness: READY is taken while the link is up, then DOWN");
 l.n = 0;
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 fx_unregister(&f.c);
 CHECK(stand_accept_hello() == 0);
 stand_ack_raw(0, UB_BUS_SESSION_NEW, 0);
 close(st_c); st_c = -1;
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN | POLLHUP);
 CHECK(take(&f.c, &l) == 1 && l.e[0].kind == UB_BUS_CEV_LINK && l.e[0].state == UB_BUS_LINK_READY && client_fd(&f) >= 0);
 CHECK(take(&f.c, &l) == 1 && l.e[1].kind == UB_BUS_CEV_LINK && l.e[1].state == UB_BUS_LINK_DOWN && client_fd(&f) < 0);
 CHECK(take(&f.c, &l) == 0);
 ub_bus_client_close(&f.c);
 stand_close();
}

/* ==== M-3: the event ring ==================================================================== */
static void m3(void) {
 struct fx_client f; uint32_t head, tail, x, t[8], q1, q2; struct ub_bus_hdr h; uint8_t b[64]; struct evs l = {0};
 CASE("M-3 the tail coalesced 100 times while draining: 100 COALESCED, in order, none lost");
 stand_open();
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 fx_unregister(&f.c);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "h", 1, 0, 0, &head) == 0 && take_all(&f.c, &l) == 0);   /* sent: the head waits */
 CHECK(stand_recv(&h, b) > 0 && h.seq == 1);
 uint8_t v = 0;
 CHECK(ub_bus_mutate(&f.c, OP_PREVIEW, &v, 1, 7, 0, &tail) == 0);
 unsigned ok = 0;
 for (unsigned i = 1; i <= 100; i++) {
  uint32_t prev = tail; v = (uint8_t)i;
  if (ub_bus_mutate(&f.c, OP_PREVIEW, &v, 1, 7, 0, &tail)) break;
  l.n = 0;
  ok += take_all(&f.c, &l) == 1 && l.e[0].ticket == prev && l.e[0].state == UB_BUS_M_COALESCED;
 }
 CHECK(ok == 100);
 CASE("M-3 40 coalesced without draining: 32 taken, then E_CAPACITY with the tail intact");
 unsigned accepted = 0, refused = 0;
 for (unsigned i = 1; i <= 40; i++) {
  v = (uint8_t)(100 + i);
  int rc = ub_bus_mutate(&f.c, OP_PREVIEW, &v, 1, 7, 0, &x);
  if (!rc) accepted++; else if (rc == UB_BUS_E_CAPACITY) refused++;
 }
 CHECK(accepted == 32 && refused == 8);
 CHECK(ub_bus_abandon(&f.c, x) == UB_BUS_E_CAPACITY);   /* its event would need room too */
 l.n = 0;
 CHECK(take_all(&f.c, &l) == 32 && bus_defects == 0);
 stand_raw(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, OP_DONE, 1, 0, 0, 0, 0);
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN);
 l.n = 0; take_all(&f.c, &l);
 CHECK(stand_recv(&h, b) > 0 && h.seq == 2 && b[0] == 132);   /* the 32nd value */
 ub_bus_client_close(&f.c);
 CASE("M-3 a terminal refusal with 7 queued, 1 unresolved, 16 watched, 2 queries: 27 events, in order");
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 fx_unregister(&f.c);
 CHECK(stand_accept_hello() == 0);
 stand_ack_raw(0, UB_BUS_SESSION_NEW, 0);
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN);
 l.n = 0; take_all(&f.c, &l);
 for (uint32_t s = 1; s <= 16; s++) {
  uint32_t d;
  CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &d) == 0 && take_all(&f.c, &l) == 0);
  CHECK(recv(st_c, b, sizeof b, MSG_DONTWAIT) > 0);
  stand_raw(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DEFERRED, OP_SELECT, s, 0, 60000, 0, 0);
  ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN);
  take_all(&f.c, &l);
 }
 for (int i = 0; i < 8; i++) CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t[i]) == 0);
 CHECK(ub_bus_query(&f.c, OP_QUERY, "1", 1, &q1) == 0 && ub_bus_query(&f.c, OP_QUERY, "2", 1, &q2) == 0);
 take_all(&f.c, &l);   /* both queries and the head (seq 17) sent */
 close(st_c); st_c = -1;
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN | POLLHUP);
 l.n = 0;
 CHECK(take_all(&f.c, &l) == 1 && l.e[0].kind == UB_BUS_CEV_LINK && l.e[0].state == UB_BUS_LINK_DOWN);
 ub_bus_client_tick(&f.c); take_all(&f.c, &l);
 CHECK(stand_accept_hello() == 0);
 stand_raw(UB_BUS_K_HELLO_ACK, UB_BUS_D_REFUSED, 0, 0, UB_BUS_E_BUILD, 0, 0, 0);
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN);
 l.n = 0;
 CHECK(take_all(&f.c, &l) == 27 && bus_defects == 0);
 unsigned order = 0;
 for (unsigned i = 0; i < 7; i++) order += l.e[i].kind == UB_BUS_CEV_MUTATION && l.e[i].state == UB_BUS_M_ABANDONED && l.e[i].ticket == t[i + 1] && l.e[i].result == UB_BUS_E_BUILD;
 order += l.e[7].state == UB_BUS_M_LOST && l.e[7].ticket == t[0];
 for (unsigned i = 8; i < 24; i++) order += l.e[i].kind == UB_BUS_CEV_MUTATION && l.e[i].state == UB_BUS_M_LOST;
 order += l.e[24].kind == UB_BUS_CEV_QUERY && l.e[24].result == UB_BUS_E_BUILD && l.e[25].kind == UB_BUS_CEV_QUERY;
 order += l.e[26].kind == UB_BUS_CEV_LINK && l.e[26].state == UB_BUS_LINK_REFUSED;
 CHECK(order == 26);
 ub_bus_client_close(&f.c);
 stand_close();
}

/* ==== M-4: a MUTATE is SENT only when the kernel takes it ================================== */
static void m4(void) {
 struct fx_client f; uint32_t t1, t2, t3; struct ub_bus_hdr h; uint8_t b[64]; struct evs l = {0};
 stand_open();
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 fx_unregister(&f.c);
 CASE("M-4 EAGAIN on a new MUTATE: no UNKNOWN past 2000 ms; abandon drops the staged frame");
 hook_on(client_fd(&f), UB_BUS_K_MUTATE, H_EAGAIN);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "a", 1, 0, 0, &t1) == 0 && take_all(&f.c, &l) == 0 && hk_sends == 1);
 CHECK(client_events(&f) & POLLOUT);
 bus_clock += 2500; ub_bus_client_tick(&f.c);
 CHECK(take_all(&f.c, &l) == 0);
 CHECK(ub_bus_abandon(&f.c, t1) == 0 && take_all(&f.c, &l) == 1 && l.e[0].state == UB_BUS_M_ABANDONED);
 CHECK(!(client_events(&f) & POLLOUT));
 hook_off();
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLOUT); take_all(&f.c, &l);
 CHECK(stand_quiet());   /* nothing of it left */
 CASE("M-4 POLLOUT sends the staged frame; the 2000 ms timer starts at acceptance");
 hook_on(client_fd(&f), UB_BUS_K_MUTATE, H_EAGAIN);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "c", 1, 0, 0, &t3) == 0 && take_all(&f.c, &l) == 0);
 bus_clock += 5000; ub_bus_client_tick(&f.c); l.n = 0;
 CHECK(take_all(&f.c, &l) == 0);
 hook_off();
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLOUT);
 CHECK(take_all(&f.c, &l) == 0);
 CHECK(recv(st_c, b, sizeof b, MSG_DONTWAIT) > 0 && !ub_bus_frame_decode(b, 25, &h) && h.seq == 1 && b[24] == 'c');
 bus_clock += 1999; ub_bus_client_tick(&f.c);
 CHECK(take_all(&f.c, &l) == 0);
 bus_clock += 1; ub_bus_client_tick(&f.c);
 CHECK(take_all(&f.c, &l) == 1 && l.e[0].state == UB_BUS_M_UNKNOWN && l.e[0].ticket == t3);
 stand_raw(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, OP_DONE, 1, 0, 0, 0, 0);
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN); take_all(&f.c, &l);
 CASE("M-4 a staged MUTATE when the link drops and a new server incarnation takes over: QUEUED, then DONE, never LOST");
 hook_on(client_fd(&f), UB_BUS_K_MUTATE, H_EAGAIN);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "b", 1, 0, 0, &t2) == 0 && take_all(&f.c, &l) == 0);
 close(st_c); st_c = -1;
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN | POLLHUP);
 l.n = 0;
 CHECK(take_all(&f.c, &l) == 1 && l.e[0].state == UB_BUS_LINK_DOWN);
 hook_off();
 stand_close();
 CHECK(pipe(pup) == 0 && pipe(pdown) == 0);
 pid_t s; child_start((void *)1, &s);
 f.nout = 0; ub_bus_client_tick(&f.c);
 CHECK(wait_on(&f, is_ready) == 0 && f.resumed == 0);
 wt = t2; CHECK(wait_on(&f, is_done) == 0 && fx_last(&f, t2)->seq == 1 && fx_count(&f, t2, UB_BUS_M_LOST) == 0);
 ub_bus_client_close(&f.c);
 child_end(s);
 close(pup[0]); close(pup[1]); close(pdown[0]); close(pdown[1]);
}

/* ==== M-5: closing endpoints while an event is handled ===================================== */
static void m5(void) {
 struct fx_client f; uint32_t t; struct ub_bus_server_event se; struct ub_bus_client_event ce;
 int fds = bus_fd_count(); unsigned defects = bus_defects;
 CASE("M-5 while a server REQUEST is handled: the client runs, then the server is closed");
 fx_reset(); fx_servers[0] = 0;
 CHECK(fx_open_as(&fx_srv, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_ENGAGE) == 0);
 struct ub_bus_watch w[UB_BUS_WATCH_MAX];
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 fx_unregister(&f.c);
 for (int i = 0; i < 4; i++) {   /* the HELLO and its ACK by hand */
  unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
  for (unsigned k = 0; k < n; k++) ub_bus_server_dispatch(&fx_srv, w[k].fd, POLLIN);
  while (ub_bus_server_next(&fx_srv, &se)) {}
  ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN);
  fx_cdrain(&f.c);
 }
 CHECK(f.link == UB_BUS_LINK_READY);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t) == 0 && fx_cdrain(&f.c) == 0);
 ub_bus_server_dispatch(&fx_srv, conn_fd(0), POLLIN);
 int closed = 0;
 while (!closed && ub_bus_server_next(&fx_srv, &se)) {
  if (se.kind != UB_BUS_SEV_REQUEST) continue;
  ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN);
  while (ub_bus_client_next(&f.c, &ce)) {}
  ub_bus_server_close(&fx_srv);   /* the call is not used after this */
  closed = 1;
 }
 CHECK(closed);
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN);
 fx_cdrain(&f.c);
 CHECK(f.link == UB_BUS_LINK_DOWN);
 ub_bus_client_close(&f.c);
 CASE("M-5 while a client MUTATION is handled: the client and the server are both closed");
 srv_up(); handler = h_done;
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0 && f.link == UB_BUS_LINK_READY);
 fx_unregister(&f.c);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t) == 0 && fx_cdrain(&f.c) == 0);
 pump();   /* the server answers */
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN);
 closed = 0;
 while (!closed && ub_bus_client_next(&f.c, &ce)) {
  if (ce.kind != UB_BUS_CEV_MUTATION || ce.u.mut.state != UB_BUS_M_DONE) continue;
  ub_bus_client_close(&f.c);       /* the event's body is not used after this */
  ub_bus_server_close(&fx_srv); fx_servers[0] = 0;
  closed = 1;
 }
 CHECK(closed && bus_fd_count() == fds && bus_defects == defects);
}

/* ==== M-6: a write that fails while the peer stays open and silent ========================== */
static void m6(void) {
 struct fx_client f; uint32_t t; struct evs l = {0}; struct ub_bus_hello_ack ack;
 CASE("M-6 the client's HELLO fails (EPIPE), the server silent: retired at 1000 ms");
 stand_open();
 hook_on(-1, UB_BUS_K_HELLO, H_EPIPE);
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 fx_unregister(&f.c);
 hook_off();
 st_c = accept4(st_l, 0, 0, SOCK_NONBLOCK);   /* the server holds it open and writes nothing */
 CHECK(hk_sends == 1 && client_fd(&f) >= 0 && ub_bus_client_deadline(&f.c) == bus_clock + 1000);
 bus_clock += 999; ub_bus_client_tick(&f.c); take_all(&f.c, &l);
 CHECK(client_fd(&f) >= 0);
 bus_clock += 1; ub_bus_client_tick(&f.c); take_all(&f.c, &l);
 CHECK(client_fd(&f) < 0 && l.n == 0);   /* closed, backing off: it never was READY */
 ub_bus_client_close(&f.c); close(st_c); st_c = -1;
 CASE("M-6 the client's MUTATE fails on a READY link: retired at 1000 ms without a record, later with each record read");
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 fx_unregister(&f.c);
 hook_on(client_fd(&f), UB_BUS_K_MUTATE, H_EPIPE);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t) == 0 && take_all(&f.c, &l) == 0 && hk_sends == 1);
 hook_off();
 uint64_t t0 = bus_clock;
 CHECK(ub_bus_client_deadline(&f.c) == t0 + 1000 && !(client_events(&f) & POLLOUT));
 for (int i = 0; i < 20; i++) stand_raw(UB_BUS_K_EVENT, 0, TOPIC_STATE, 0, 0, (uint32_t)i + 1u, "e", 1);
 unsigned events = 0;
 for (int turn = 0; turn < 3; turn++) {   /* 900 ms apart: each turn's records move the bound */
  bus_clock += 900; ub_bus_client_tick(&f.c);
  ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN);
  l.n = 0; take_all(&f.c, &l);
  for (unsigned i = 0; i < l.n; i++) events += l.e[i].kind == UB_BUS_CEV_EVENT;
  CHECK(client_fd(&f) >= 0);
 }
 CHECK(events == 20 && ub_bus_client_deadline(&f.c) == t0 + 3700);   /* the last record read at t0 + 2700 */
 bus_clock += 999; ub_bus_client_tick(&f.c); l.n = 0; take_all(&f.c, &l);
 CHECK(client_fd(&f) >= 0 && l.n == 0);
 bus_clock += 1; ub_bus_client_tick(&f.c);
 CHECK(take_all(&f.c, &l) == 1 && l.e[0].kind == UB_BUS_CEV_LINK && l.e[0].state == UB_BUS_LINK_DOWN);
 CHECK(fx_count(&f, t, UB_BUS_M_LOST) == 0);   /* never sent: still QUEUED */
 ub_bus_client_close(&f.c);
 stand_close();
 CASE("M-6 the server's send fails on a READY connection: the peer's records are read, one DETACHED at the bound");
 srv_up(); handler = h_done;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 2, &ack) == 0);
 struct ub_bus_hdr h; CHECK(raw_recv(fd, &h, 0) > 0);   /* the topic once */
 hook_on(conn_fd(0), 0, H_EPIPE);
 ub_bus_publish(&fx_srv, TOPIC_STATE);
 fx_sdrain(&fx_srv);   /* its send fails */
 hook_off();
 t0 = bus_clock;
 CHECK(hk_sends == 1 && ub_bus_server_deadline(&fx_srv) == t0 + 1000 && !(conn_events(0) & POLLOUT) && (conn_events(0) & POLLIN));
 for (uint32_t s = 1; s <= 20; s++) raw_send(fd, UB_BUS_K_MUTATE, 0, OP_DONE, s, 0, 0, 0, 0);
 for (int turn = 0; turn < 3; turn++) {
  bus_clock += 900; fx_stick(&fx_srv);
  fx_sdispatch(&fx_srv, conn_fd(0), POLLIN);
 }
 CHECK(fx_calls == 20 && fx_detached == 0 && strstr(dump(), "\"last_seq\":20"));
 bus_clock += 999; fx_stick(&fx_srv);
 CHECK(fx_detached == 0);
 bus_clock += 1; fx_stick(&fx_srv);
 CHECK(fx_detached == 1 && strstr(dump(), "\"connections\":0"));
 close(fd);
 srv_down();
}

/* a raw connection of another client incarnation: a child connects the socket (SO_PEERCRED
 * names it) and lives until the server has authenticated it; the parent then speaks on it */
static int raw_connect_other(void) {
 struct sockaddr_un a = {.sun_family = AF_UNIX};
 int up[2], down[2], fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
 snprintf(a.sun_path, sizeof a.sun_path, "%s/%s.sock", UB_BUS_RUN_DIR, UB_BUS_SVC_ENGAGE);
 if (fd < 0 || pipe(up) || pipe(down)) return -1;
 fflush(stdout);
 pid_t p = fork();
 if (!p) { int r = connect(fd, (struct sockaddr *)&a, sizeof a); bus_signal(up[1]); bus_await(down[0]); _exit(r ? 1 : 0); }
 CHECK(bus_await(up[0]) == 0);
 pump();   /* accepted and authenticated while the child lives */
 bus_signal(down[1]);
 CHECK(bus_wait(p) == 0);
 close(up[0]); close(up[1]); close(down[0]); close(down[1]);
 return fd;
}

/* ==== M-7: pure serializers, and POLLOUT for what was marked outside next() ================ */
static int render_mode;   /* 1 publish, 2 close */
static uint16_t render_bad(void *u, uint16_t topic, uint32_t *rev, uint8_t *b, uint16_t cap) {
 (void)u; (void)cap;
 if (render_mode == 1) ub_bus_publish(&fx_srv, topic);
 if (render_mode == 2) ub_bus_server_close(&fx_srv);
 *rev = 3; b[0] = 1; return 1;
}
static void m7(void) {
 struct ub_bus_hello_ack ack; struct ub_bus_hdr h; uint8_t b[64];
 static const struct ub_bus_topic topics[] = {{UB_BUS_TOPIC_RECEIPT, 0, 0xffffffffu, 0}, {TOPIC_STATE, 0, 0xffffffffu, render_bad}};
 struct ub_bus_server_cfg cfg;
 for (render_mode = 1; render_mode <= 2; render_mode++) {
  CASE(render_mode == 1 ? "M-7 a render that publishes: a defect, refused" : "M-7 a render that closes the server: a defect, refused");
  fx_reset(); fx_servers[0] = &fx_srv; handler = h_done;
  memset(&cfg, 0, sizeof cfg);
  cfg.service = UB_BUS_SVC_ENGAGE; cfg.role = UB_BUS_ROLE_ENGAGE; cfg.sessions_max = 16; cfg.ops = fx_ops; cfg.op_count = sizeof fx_ops / sizeof fx_ops[0];
  cfg.topics = topics; cfg.topic_count = 2; cfg.now = bus_now;
  CHECK(ub_bus_server_open(&fx_srv, &cfg) == 0);
  unsigned d0 = bus_defects;
  int fd = raw_connect(UB_BUS_SVC_ENGAGE);
  CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 2, &ack) == 0);
  CHECK(raw_recv(fd, &h, b) > 0 && h.op == TOPIC_STATE && h.aux == 3 && raw_recv(fd, &h, b) == -1);   /* once: the publish was refused */
  CHECK(bus_defects == d0 + 1 && strstr(bus_defect_last, "render or dump"));
  CHECK(raw_mutate(fd, OP_DONE, 1, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DONE);   /* the server still serves */
  close(fd); pump();
  srv_down();
 }
 bus_defects = 0;
 CASE("M-7 publish and settle outside next(): POLLOUT armed and the watch generation moved, both sessions served");
 srv_up(); handler = h_done;
 int a = raw_connect(UB_BUS_SVC_ENGAGE); CHECK(raw_hello(a, UB_BUS_ROLE_DISPSRV, 2, &ack) == 0 && raw_recv(a, &h, b) > 0);
 int c = raw_connect_other(); CHECK(raw_hello(c, UB_BUS_ROLE_SETTING, 2, &ack) == 0 && raw_recv(c, &h, b) > 0);
 CHECK(raw_mutate(a, OP_SELECT, 1, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);
 uint32_t g = ub_bus_server_watch_gen(&fx_srv);
 CHECK(!(conn_events(0) & POLLOUT) && !(conn_events(1) & POLLOUT));
 fx_topic_rev[0] = 41;
 ub_bus_publish(&fx_srv, TOPIC_STATE);
 CHECK(ub_bus_server_watch_gen(&fx_srv) != g && (conn_events(0) & POLLOUT) && (conn_events(1) & POLLOUT));
 CHECK(raw_recv(a, &h, b) > 0 && h.op == TOPIC_STATE && h.aux == 41 && raw_recv(c, &h, b) > 0 && h.op == TOPIC_STATE && h.aux == 41);
 g = ub_bus_server_watch_gen(&fx_srv);
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 0, 0) == 1);
 CHECK(ub_bus_server_watch_gen(&fx_srv) != g && (conn_events(0) & POLLOUT) && !(conn_events(1) & POLLOUT));
 CHECK(raw_recv(a, &h, b) > 0 && h.op == UB_BUS_TOPIC_RECEIPT && raw_recv(c, &h, b) == -1);
 close(a); close(c); pump();
 srv_down();
}

/* ==== M-8 and T-n: engage ctl ============================================================= */
static char out[100000];
/* runs ctl in a child with its stdout captured, serving a stand-in engage through fn meanwhile */
static int run_ctl(char *const argv[], void (*serve)(void)) {
 int p[2]; size_t got = 0;
 CHECK(pipe(p) == 0);
 fflush(stdout);
 pid_t pid = fork();
 if (!pid) {
  dup2(p[1], 1); close(p[0]); close(p[1]);
  int argc = 0; while (argv[argc]) argc++;
  _exit(ub_bus_ctl_main(argc, (char **)argv));
 }
 close(p[1]);
 if (serve) serve();
 for (;;) { ssize_t r = read(p[0], out + got, sizeof out - 1 - got); if (r <= 0) break; got += (size_t)r; }
 out[got] = 0; close(p[0]);
 int st; waitpid(pid, &st, 0);
 return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
static void serve_hello(void) {
 struct ub_bus_hdr h; uint8_t f[UB_BUS_FRAME_MAX]; ssize_t n;
 struct pollfd pl = {st_l, POLLIN, 0};
 CHECK(poll(&pl, 1, 10000) == 1);   /* the ctl child connects */
 st_c = accept(st_l, 0, 0);
 CHECK(st_c >= 0 && (n = recv(st_c, f, sizeof f, 0)) > 0 && !ub_bus_frame_decode(f, (size_t)n, &h) && h.kind == UB_BUS_K_HELLO);
 stand_ack_raw(0, UB_BUS_SESSION_NEW, 0);
}
static int query_in(struct ub_bus_hdr *h, uint8_t *body) {
 uint8_t f[UB_BUS_FRAME_MAX]; ssize_t n = recv(st_c, f, sizeof f, 0);
 if (n <= 0 || ub_bus_frame_decode(f, (size_t)n, h)) return -1;
 memcpy(body, f + 24, h->body_len);
 return 0;
}
static void page_out(uint32_t seq, uint16_t op, uint32_t rev, uint32_t next, uint16_t count, uint16_t item, uint16_t body_items) {
 uint8_t b[UB_BUS_FRAME_MAX]; struct ub_bus_page p = {rev, next, count, item};
 ub_bus_page_put(b, &p);
 uint16_t len = (uint16_t)(item ? body_items * item : body_items);
 for (uint16_t i = 0; i < len; i++) b[12 + i] = item ? 0 : (uint8_t)('a' + i % 26);
 stand_raw(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, op, seq, 0, 0, b, (uint16_t)(12 + len));
}
static int stand_queries;
static uint32_t restart_rev;   /* the revision of the restarted walk's first page */
static int restart_bad;        /* that page is no first page */
static void serve_dump_changed(void) {
 struct ub_bus_hdr h; uint8_t b[64];
 serve_hello();
 CHECK(query_in(&h, b) == 0 && h.op == UB_BUS_OP_DUMP && ub_bus_get32(b) == 0);
 page_out(h.seq, UB_BUS_OP_DUMP, 5, 10, 10, 0, 10);                /* "abcdefghij", 10 of 26 */
 CHECK(query_in(&h, b) == 0 && ub_bus_get32(b) == 10 && ub_bus_get32(b + 4) == 5);
 stand_raw(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, UB_BUS_OP_DUMP, h.seq, UB_BUS_E_CHANGED, 0, 0, 0);
 CHECK(query_in(&h, b) == 0 && ub_bus_get32(b) == 0 && ub_bus_get32(b + 4) == 0);   /* the library's restart */
 if (restart_bad) page_out(h.seq, UB_BUS_OP_DUMP, restart_rev, 30, 12, 0, 12);  /* claims to continue at 18 */
 else page_out(h.seq, UB_BUS_OP_DUMP, restart_rev, 0, 12, 0, 12);                /* the whole text: 12 bytes */
 stand_queries = 0;
 struct pollfd pl = {st_c, POLLIN, 0};
 if (poll(&pl, 1, 300) == 1 && query_in(&h, b) == 0) stand_queries = 1;
 close(st_c); st_c = -1;
}
static void serve_trace_malformed(void) {
 struct ub_bus_hdr h; uint8_t b[64];
 serve_hello();
 CHECK(query_in(&h, b) == 0 && h.op == UB_BUS_OP_TRACE && ub_bus_get32(b) == 0xffffffffu);
 page_out(h.seq, UB_BUS_OP_TRACE, 0, 100, 0, 24, 0);               /* a valid end probe */
 CHECK(query_in(&h, b) == 0 && h.op == UB_BUS_OP_TRACE && ub_bus_get32(b) == 95);
 page_out(h.seq, UB_BUS_OP_TRACE, 0, 100, 5, 24, 0);               /* claims 5 records, carries none */
 stand_queries = query_in(&h, b) == 0;                             /* any further query? */
 close(st_c); st_c = -1;
}
static void serve_probe_items(void) {
 struct ub_bus_hdr h; uint8_t b[64];
 serve_hello();
 CHECK(query_in(&h, b) == 0 && ub_bus_get32(b) == 0xffffffffu);
 page_out(h.seq, UB_BUS_OP_TRACE, 0, 100, 1, 24, 1);               /* a probe with a record */
 stand_queries = query_in(&h, b) == 0;
 close(st_c); st_c = -1;
}
static void serve_dump_stuck(void) {
 struct ub_bus_hdr h; uint8_t b[64];
 serve_hello();
 CHECK(query_in(&h, b) == 0 && h.op == UB_BUS_OP_DUMP && ub_bus_get32(b) == 0);
 page_out(h.seq, UB_BUS_OP_DUMP, 5, 10, 10, 0, 10);                /* a valid first page */
 CHECK(query_in(&h, b) == 0 && ub_bus_get32(b) == 10 && ub_bus_get32(b + 4) == 5);
 page_out(h.seq, UB_BUS_OP_DUMP, 5, 10, 0, 0, 0);                  /* no progress */
 stand_queries = query_in(&h, b) == 0;
 close(st_c); st_c = -1;
}
static void serve_dump_bad_restart(void) {
 struct ub_bus_hdr h; uint8_t b[64];
 serve_hello();
 CHECK(query_in(&h, b) == 0 && ub_bus_get32(b) == 0);
 page_out(h.seq, UB_BUS_OP_DUMP, 5, 10, 10, 0, 10);
 CHECK(query_in(&h, b) == 0 && ub_bus_get32(b) == 10);
 page_out(h.seq, UB_BUS_OP_DUMP, 6, 30, 10, 0, 10);                /* another revision, no restart */
 stand_queries = query_in(&h, b) == 0;
 close(st_c); st_c = -1;
}
static void m8_t_ctl(void) {
 char *dump_e[] = {"engage", "ctl", "dump", "engage", 0};
 stand_open();
 CASE("M-8 DUMP E_CHANGED after page 1, restarted at 0 in a new revision: the whole text");
 restart_rev = 6; restart_bad = 0;
 CHECK(run_ctl(dump_e, serve_dump_changed) == 0 && strstr(out, "\"engage\":abcdefghijkl}") && stand_queries == 0);
 CASE("M-8 DUMP E_CHANGED after page 1, restarted at 0 in the same revision: the whole text");
 restart_rev = 5;
 CHECK(run_ctl(dump_e, serve_dump_changed) == 0 && strstr(out, "\"engage\":abcdefghijkl}") && stand_queries == 0);
 CASE("M-8 a restarted page that is no first page: refused");
 restart_bad = 1;
 CHECK(run_ctl(dump_e, serve_dump_changed) == 1 && strstr(out, "\"engage\":{\"error\":\"refused\"}") && stand_queries == 0);
 char *trace5[] = {"engage", "ctl", "trace", "engage", "--count", "5", 0};
 CASE("T-1 a TRACE data page whose count exceeds its body: refused, no record printed, no further query");
 CHECK(run_ctl(trace5, serve_trace_malformed) == 1 && !strstr(out, "\"t_ms\"") && stand_queries == 0);
 CASE("T-1 an end probe that carries records: refused before any data query");
 CHECK(run_ctl(trace5, serve_probe_items) == 1 && !strstr(out, "\"t_ms\"") && stand_queries == 0);
 CASE("T-3 a DUMP continuation without progress: refused");
 CHECK(run_ctl(dump_e, serve_dump_stuck) == 1 && strstr(out, "\"engage\":{\"error\":\"refused\"}") && stand_queries == 0);
 CASE("T-3 a continuation in another revision without a restart: refused");
 CHECK(run_ctl(dump_e, serve_dump_bad_restart) == 1 && strstr(out, "\"engage\":{\"error\":\"refused\"}") && stand_queries == 0);
 stand_close();
}

/* ==== M-8: one reconciliation lookup per watched number ==================================== */
static void m8_lookup(void) {
 struct fx_client f; uint32_t t, q1, q2; struct ub_bus_hdr h; uint8_t b[64];
 CASE("M-8 an overdue ticket across two reconnects: one RECEIPT_GET, one query slot");
 stand_open();
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t) == 0 && stand_recv(&h, b) > 0 && h.seq == 1);
 stand_raw(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DEFERRED, OP_SELECT, 1, 0, 500, 0, 0);
 pump();
 advance(1000);   /* UNKNOWN: RECEIPT_GET */
 CHECK(stand_recv(&h, b) > 0 && h.op == UB_BUS_OP_RECEIPT_GET);
 stand_raw(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, UB_BUS_OP_RECEIPT_GET, h.seq, UB_BUS_E_PENDING, 0, 0, 0);
 pump();
 CHECK(fx_last(&f, t)->state == UB_BUS_M_DEFERRED && fx_last(&f, t)->result == UB_BUS_E_PENDING);   /* overdue */
 close(st_c); st_c = -1; pump(); advance(0);
 stand_ack(1, UB_BUS_SESSION_RESUMED, 0);
 CHECK(stand_recv(&h, b) > 0 && h.op == UB_BUS_OP_RECEIPT_GET);   /* asked again; no answer before the link drops */
 close(st_c); st_c = -1; pump(); advance(0);
 stand_ack(1, UB_BUS_SESSION_RESUMED, 0);
 CHECK(stand_recv(&h, b) > 0 && h.op == UB_BUS_OP_RECEIPT_GET && ub_bus_get32(b) == 1);
 CHECK(stand_recv(&h, b) == -1);   /* one lookup only */
 CHECK(ub_bus_query(&f.c, OP_QUERY, "p", 1, &q1) == 0);   /* the other slot is free */
 CHECK(stand_recv(&h, b) > 0 && h.op == OP_QUERY);
 stand_raw(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, OP_QUERY, h.seq, 0, 0, 0, 0);
 pump();
 CASE("M-8 the receipt arrives before an unsent lookup: the lookup is cancelled");
 close(st_c); st_c = -1; pump();
 fx_unregister(&f.c);
 ub_bus_client_tick(&f.c); fx_cdrain(&f.c);
 CHECK(stand_accept_hello() == 0);
 stand_ack_raw(1, UB_BUS_SESSION_RESUMED, 0);
 stand_receipt(1, 8);   /* with the ACK, before the client could send the lookup */
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN);
 fx_cdrain(&f.c);
 CHECK(fx_last(&f, t)->state == UB_BUS_M_TERMINAL && fx_last(&f, t)->detail == 8 && stand_quiet());
 CHECK(ub_bus_query(&f.c, OP_QUERY, "a", 1, &q1) == 0 && ub_bus_query(&f.c, OP_QUERY, "b", 1, &q2) == 0);   /* both slots */
 ub_bus_client_close(&f.c);
 stand_close();
}

/* ==== S-n: server transitions ============================================================= */
static void s_kept(void) {
 struct ub_bus_hello_ack ack; struct ub_bus_hdr h;
 CASE("S-2 a failed send with 12 records queued behind it: wr_dead, all 12 handled, one DETACHED");
 srv_up(); handler = h_done;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 2, &ack) == 0 && raw_recv(fd, &h, 0) > 0);   /* the topic once */
 for (uint32_t s = 1; s <= 12; s++) raw_send(fd, UB_BUS_K_MUTATE, 0, OP_DONE, s, 0, 0, 0, 0);
 close(fd);
 unsigned reads = ub_bus_test.server_reads;
 ub_bus_publish(&fx_srv, TOPIC_STATE);   /* marked only: nothing sent, nothing read */
 CHECK(fx_calls == 0 && ub_bus_test.server_reads == reads && fx_detached == 0 && strstr(dump(), "\"connections\":1"));
 pump();
 CHECK(fx_calls == 12 && fx_detached == 1 && strstr(dump(), "\"last_seq\":12"));
 srv_down();

 CASE("S-4 CLOSING whose peer stays open: closed at 1000 ms; never read");
 srv_up();
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 struct ub_bus_hello hb = {UB_BUS_ROLE_DISPSRV, ub_bus_build_id() + 1u, 0, 0, 0}; uint8_t b[16];
 ub_bus_hello_put(b, &hb);
 hook_on(-1, 0, H_EAGAIN);
 raw_send(fd, UB_BUS_K_HELLO, 0, 0, 0, 0, 0, b, 16);
 raw_send(fd, UB_BUS_K_QUERY, 0, OP_QUERY, 1, 0, 0, 0, 0);   /* input a CLOSING connection must not read */
 fx_sdispatch(&fx_srv, conn_fd(0), POLLIN);
 reads = ub_bus_test.server_reads;
 bus_clock += 999; fx_stick(&fx_srv);
 CHECK(strstr(dump(), "\"connections\":1"));
 bus_clock += 1; fx_stick(&fx_srv);
 CHECK(strstr(dump(), "\"connections\":0") && ub_bus_test.server_reads == reads && fx_calls == 0);
 hook_off();
 close(fd);
 srv_down();

 CASE("S-5 REPORT whose sender stays open: closed at 1000 ms");
 srv_up();
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 uint8_t f[64]; uint16_t n = ub_bus_frame_put(f, UB_BUS_K_REPORT, 0, OP_REPORT, 0, 0, ub_bus_build_id(), "r", 1);
 CHECK(send(fd, f, n, 0) == n);
 pump();
 CHECK(fx_calls == 1 && strstr(dump(), "\"connections\":1"));
 advance(1000);
 CHECK(raw_recv(fd, &h, 0) == 0 && strstr(dump(), "\"connections\":0"));
 close(fd);
 srv_down();
}

/* ==== C-n: client transitions ============================================================= */
static void c_kept(void) {
 struct fx_client f; uint32_t t; struct ub_bus_hdr h; uint8_t b[64];
 CASE("C-1 a failed send with the final answer beyond the first 8 records: every record read, one DOWN");
 stand_open();
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 2) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 CHECK(f.link == UB_BUS_LINK_READY);
 int links = f.links;
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t) == 0 && stand_recv(&h, b) > 0 && h.seq == 1);
 for (int i = 0; i < 10; i++) stand_raw(UB_BUS_K_EVENT, 0, TOPIC_STATE, 0, 0, (uint32_t)i + 1u, "e", 1);
 stand_raw(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, OP_DONE, 1, 4, 0, "ok", 2);
 close(st_c); st_c = -1;                       /* the server is gone; nothing pumped yet */
 uint32_t tq; CHECK(ub_bus_query(&f.c, OP_QUERY, 0, 0, &tq) == 0);   /* its send will fail */
 CHECK(f.link == UB_BUS_LINK_READY && f.nevent == 0 && !fx_last(&f, t));
 pump();
 CHECK(f.nevent == 10 && fx_last(&f, t) && fx_last(&f, t)->state == UB_BUS_M_DONE && fx_last(&f, t)->result == 4);
 CHECK(f.link == UB_BUS_LINK_DOWN && f.links == links + 1);
 fx_client_close(&f);

 CASE("C-2 POLLHUP with a receipt readable: TERMINAL, then DOWN");
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t) == 0 && stand_recv(&h, b) > 0 && h.seq == 1);
 stand_raw(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DEFERRED, OP_SELECT, 1, 0, 500, 0, 0);
 pump();
 stand_receipt(1, 8);
 close(st_c); st_c = -1;
 pump();
 CHECK(fx_last(&f, t)->state == UB_BUS_M_TERMINAL && fx_last(&f, t)->detail == 8 && f.link == UB_BUS_LINK_DOWN);
 fx_client_close(&f);

 CASE("C-7 a HELLO_ACK whose header minor is above its session minor: E_PROTO, never READY");
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 1);
 CHECK(f.link == UB_BUS_LINK_DOWN && f.links == 0);
 fx_client_close(&f);
 if (st_c >= 0) { close(st_c); st_c = -1; }

 CASE("C-4 a terminal refusal completes each accepted query exactly once");
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 uint32_t q1, q2;
 CHECK(ub_bus_query(&f.c, OP_QUERY, "1", 1, &q1) == 0 && ub_bus_query(&f.c, OP_QUERY, "2", 1, &q2) == 0);
 CHECK(stand_recv(&h, b) > 0 && stand_recv(&h, b) > 0);   /* both sent */
 close(st_c); st_c = -1; pump(); advance(0);
 CHECK(stand_recv(&h, b) > 0 && h.kind == UB_BUS_K_HELLO);
 stand_raw(UB_BUS_K_HELLO_ACK, UB_BUS_D_REFUSED, 0, 0, UB_BUS_E_BUILD, 0, 0, 0);
 close(st_c); st_c = -1;
 pump(); advance(1000);
 unsigned a1 = 0, a2 = 0;
 for (unsigned i = 0; i < f.nquery; i++) { a1 += f.query[i].ticket == q1 && f.query[i].result == UB_BUS_E_BUILD; a2 += f.query[i].ticket == q2 && f.query[i].result == UB_BUS_E_BUILD; }
 CHECK(f.link == UB_BUS_LINK_REFUSED && a1 == 1 && a2 == 1 && f.nquery == 2);
 fx_client_close(&f);
 stand_close();
}
/* C-9: BUSY aux 0 after a reconnect is retried at once and admitted */
static void c_d12(void) {
 struct fx_client f; uint32_t t1, t2, t3;
 CASE("C-9 D12 through the library: BUSY aux 0, retried without a timer, admitted");
 srv_up(); handler = h_done;
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t1) == 0); pump();
 struct ub_bus_ref r1 = ref_a;
 CHECK(ub_bus_settle(&fx_srv, &r1, UB_BUS_O_APPLIED, 0, 0, 0) == 1); pump();   /* sent, not acknowledged */
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t2) == 0); pump();
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 0, 0) == 1); pump();   /* two unacknowledged */
 int sv[2]; CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) == 0); close(sv[1]); dup2(sv[0], client_fd(&f)); close(sv[0]);
 pump(); advance(0);   /* reconnected: both receipts sent again */
 unsigned calls = fx_calls; uint64_t t0 = bus_clock;
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t3) == 0); pump();
 CHECK(fx_count(&f, t3, UB_BUS_M_QUEUED) == 1 && fx_last(&f, t3)->state == UB_BUS_M_DEFERRED && fx_calls == calls + 1 && bus_clock == t0);
 fx_client_close(&f);
 srv_down();
}

/* C-9b: after a reconnect, one receipt sent again and one op of the family pending: a newer op of the family is BUSY
 * before its owner sees it (the owner may settle the pending one, whose receipt needs the second slot), retried at once,
 * then admitted with the pending one settled by the owner */
static unsigned sup_calls; static int sup_rc;
static void h_supersede(struct ub_bus_call *c) {
 struct ub_bus_ref p;
 if (!ub_bus_call_op(c)->family) { h_done(c); return; }
 sup_calls++; p = ub_bus_call_pending(c);
 if (p.seq) (void)ub_bus_settle(&fx_srv, &p, UB_BUS_O_PREEMPTED, 0, 0, 0);
 sup_rc = ub_bus_defer(c, 500, &ref_a);
}
static void c_d12b(void) {
 struct fx_client f; uint32_t t1, t2, t3;
 CASE("C-9b a reconnect with one receipt sent again and one op pending: the newer op is BUSY before the owner sees it");
 srv_up(); handler = h_done;
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t1) == 0); pump();
 struct ub_bus_ref r1 = ref_a;
 CHECK(ub_bus_settle(&fx_srv, &r1, UB_BUS_O_APPLIED, 0, 0, 0) == 1); pump();   /* sent, not acknowledged */
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t2) == 0); pump();           /* pending */
 CHECK(fx_last(&f, t2)->state == UB_BUS_M_DEFERRED);
 int sv[2]; CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) == 0); close(sv[1]); dup2(sv[0], client_fd(&f)); close(sv[0]);
 pump(); advance(0);   /* reconnected: t1's receipt sent again */
 handler = h_supersede; sup_calls = 0; sup_rc = 99;
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t3) == 0); pump();
 CHECK(sup_calls == 1 && sup_rc == 0 && fx_last(&f, t3)->state == UB_BUS_M_DEFERRED);
 CHECK(fx_last(&f, t2)->state == UB_BUS_M_TERMINAL && fx_last(&f, t2)->outcome == UB_BUS_O_PREEMPTED);
 handler = h_done;
 fx_client_close(&f);
 srv_down();
}

/* C-3, C-6: replacement incarnations (real server processes) */
static int lost_query_rc = 99, lost_seen;
static void query_on_lost(struct fx_client *f, const struct ub_bus_outcome *o) {
 uint32_t tq;
 if (o->state == UB_BUS_M_LOST && !lost_seen++) lost_query_rc = ub_bus_query(&f->c, OP_QUERY, "L", 1, &tq);
}
static void c_incarnations(void) {
 struct fx_client f; uint32_t t1, t1b, t2, toff; pid_t s1, s2, s3, s4;
 CASE("C-3 a replacement with two internal queries in flight: the owner queries while it takes the first LOST");
 fx_servers[0] = 0;
 CHECK(pipe(pup) == 0 && pipe(pdown) == 0);
 child_start(0, &s1);
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 fx_unregister(&f.c);
 CHECK(wait_on(&f, is_ready) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t1) == 0); wt = t1; CHECK(wait_on(&f, is_deferred) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_LINE, 0, 0, 0, 0, &t1b) == 0); wt = t1b; CHECK(wait_on(&f, is_deferred) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t2) == 0 && fx_cdrain(&f.c) == 0);   /* sent */
 CHECK(bus_await(pup[0]) == 0);              /* the server stops serving */
 bus_clock += 1000; fx_ctick(&f.c);          /* both deferred overdue: two RECEIPT_GETs in flight */
 uint32_t tx; CHECK(ub_bus_query(&f.c, OP_QUERY, "x", 1, &tx) == UB_BUS_E_CAPACITY);   /* both slots taken */
 child_end(s1);
 CHECK(wait_on(&f, is_down) == 0);
 child_start((void *)1, &s2);
 fx_mutation_hook = query_on_lost; lost_seen = 0; lost_query_rc = 99;
 fx_ctick(&f.c);
 CHECK(wait_on(&f, is_ready) == 0);
 fx_mutation_hook = 0;
 CHECK(f.resumed == 0 && lost_seen == 3 && lost_query_rc == 0);
 CHECK(wait_on(&f, has_query) == 0 && f.query[0].result == 0);   /* that query reached the new server and was answered */
 CHECK(fx_last(&f, t1)->state == UB_BUS_M_LOST && fx_last(&f, t1b)->state == UB_BUS_M_LOST && fx_last(&f, t2)->state == UB_BUS_M_LOST);
 CASE("C-6 a BUSY hint of the old incarnation does not delay the new one");
 child_end(s2);
 CHECK(wait_on(&f, is_down) == 0);
 child_start(0, &s3);   /* answers OFF with BUSY 60 s */
 fx_ctick(&f.c); CHECK(wait_on(&f, is_ready) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_OFF, 0, 0, 0, 0, &toff) == 0); wt = toff; CHECK(wait_on(&f, is_queued) == 0);
 child_end(s3); CHECK(wait_on(&f, is_down) == 0);
 child_start((void *)1, &s4);
 uint64_t t0 = bus_clock;
 fx_ctick(&f.c); CHECK(wait_on(&f, is_ready) == 0);
 wt = toff; CHECK(wait_on(&f, is_done) == 0 && bus_clock == t0);   /* sent at once, not after 60 s */
 ub_bus_client_close(&f.c);
 child_end(s4);
 CASE("C-3 an early receipt buffered when the server goes: the old ticket TERMINAL (no DEFERRED), the replacement's seq 1 untouched");
 uint32_t ta, tb; struct ub_bus_hdr h; uint8_t b[64];
 stand_open();
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &ta) == 0 && stand_recv(&h, b) > 0 && h.seq == 1);
 fx_unregister(&f.c);
 stand_receipt(1, 9);   /* before its answer: kept as the early receipt of seq 1 */
 close(st_c); st_c = -1;
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN | POLLHUP);
 fx_cdrain(&f.c);
 CHECK(f.link == UB_BUS_LINK_DOWN);
 stand_close();
 pid_t s5; child_start(0, &s5);   /* a new incarnation that defers SELECT */
 fx_ctick(&f.c); CHECK(wait_on(&f, is_ready) == 0 && f.resumed == 0);
 CHECK(fx_count(&f, ta, UB_BUS_M_TERMINAL) == 1 && fx_last(&f, ta)->state == UB_BUS_M_TERMINAL && fx_last(&f, ta)->detail == 9 &&
       fx_count(&f, ta, UB_BUS_M_LOST) == 0 && fx_count(&f, ta, UB_BUS_M_DEFERRED) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &tb) == 0); wt = tb; CHECK(wait_on(&f, is_deferred) == 0);
 CHECK(fx_last(&f, tb)->seq == 1 && fx_count(&f, tb, UB_BUS_M_TERMINAL) == 0);
 ub_bus_client_close(&f.c);
 child_end(s5);
 close(pup[0]); close(pup[1]); close(pdown[0]); close(pdown[1]);
}

/* T-2: TRACE across a replacement server, a truly shorter and a longer ring */
static int ring_records;
static void make_traffic(int n) {
 int fd = raw_connect(UB_BUS_SVC_ENGAGE); struct ub_bus_hello_ack ack; struct ub_bus_hdr h;
 raw_hello(fd, UB_BUS_ROLE_SETTING, 0, &ack);
 for (int s = 1; s <= n; s++) raw_mutate(fd, OP_DONE, ack.last_seq + (uint32_t)s, 0, 0, &h);
 close(fd); pump();
}
/* a server child with 2 + 2 n trace records, which dies when ctl asks for data (a send hook
 * sees the TRACE answer of a nonzero count) */
static int die_on_data;
static ssize_t die_hook(int fd, const uint8_t *f, size_t n) {
 (void)fd; (void)n;
 if (die_on_data && f[6] == UB_BUS_K_QUERY_ANSWER && ub_bus_get16(f + 8) == UB_BUS_OP_TRACE && ub_bus_get16(f + 24 + 8) > 0) _exit(0);
 return -2;
}
static int trace_server(void *arg) {
 int dies = arg != 0;
 bus_child_fds(pup[1], pdown[0]);
 for (unsigned i = 0; i < FX_CLIENTS; i++) fx_clients[i] = 0;
 fx_reset(); handler = h_done; fx_servers[0] = &fx_srv;
 /* the bind lock of the previous incarnation first: this one starts as soon as it is gone */
 char lock[160]; snprintf(lock, sizeof lock, "%s/%s.bind.lock", UB_BUS_RUN_DIR, UB_BUS_SVC_ENGAGE);
 int lf = open(lock, O_CREAT | O_RDWR, 0600); if (lf < 0 || flock(lf, LOCK_EX)) return 2; close(lf);
 bus_write_engage_lock(getpid());
 if (fx_open_as(&fx_srv, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_ENGAGE)) return 1;
 make_traffic(ring_records);   /* 2 + 2 n records, from a SETTING session (CTL is never traced) */
 die_on_data = dies; ub_bus_test.send = die_hook;
 bus_signal(pup[1]);
 for (;;) {
  struct ub_bus_watch w[UB_BUS_WATCH_MAX]; struct pollfd p[UB_BUS_WATCH_MAX]; unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
  for (unsigned k = 0; k < n; k++) { p[k].fd = w[k].fd; p[k].events = w[k].events; p[k].revents = 0; }
  if (poll(p, n, -1) > 0) for (unsigned k = 0; k < n; k++) if (p[k].revents) ub_bus_server_dispatch(&fx_srv, p[k].fd, p[k].revents);
  fx_sdrain(&fx_srv);
 }
}
static void t_replace(int first_records, int second_records, const char *what) {
 CASE(what);
 CHECK(pipe(pup) == 0 && pipe(pdown) == 0);
 ring_records = first_records;
 pid_t s1 = bus_fork(trace_server, (void *)1);
 CHECK(bus_await(pup[0]) == 0);
 ring_records = second_records;
 pid_t s2 = bus_fork(trace_server, 0);   /* waits on the bind lock, then fills its own ring */
 /* ctl runs in this process (engage is a child: this is CTL) */
 int p[2]; CHECK(pipe(p) == 0);
 int saved = dup(1); fflush(stdout); dup2(p[1], 1); close(p[1]);
 char *argv[] = {"engage", "ctl", "trace", "engage", "--count", "5", 0};
 for (unsigned i = 0; i < FX_CLIENTS; i++) fx_clients[i] = 0;
 int rc = ub_bus_ctl_main(6, argv);
 fflush(stdout); dup2(saved, 1); close(saved);
 size_t got = 0; for (;;) { ssize_t r = read(p[0], out + got, sizeof out - 1 - got); if (r <= 0) break; got += (size_t)r; }
 out[got] = 0; close(p[0]);
 CHECK(bus_wait(s1) == 0);
 CHECK(bus_await(pup[0]) == 0);   /* s2 was up */
 /* the second ring from its oldest record: its first record is its HELLO (seq 0), then
  * mutation 1; no "dropped" across incarnations */
 unsigned lines = 0; for (char *q = out; (q = strchr(q, '\n')); q++) lines++;
 CHECK(rc == 0 && lines == 5 && !strstr(out, "\"dropped\"") && strstr(out, "\"kind\":\"hello\"") &&
       strstr(out, "\"kind\":\"mutate\",\"op\":\"0x0101\",\"seq\":1,"));
 kill(s2, SIGKILL); bus_wait(s2);
 bus_write_engage_lock(getpid());
 close(pup[0]); close(pup[1]); close(pdown[0]); close(pdown[1]);
}

/* T-4: ctl closes its client on every path */
static int ctl_fds_child(void *arg) {
 (void)arg;
 int null = open("/dev/null", O_WRONLY); dup2(null, 1); close(null);
 int n0 = bus_fd_count();
 char *ok[] = {"engage", "ctl", "trace", "engage", "--count", "1", 0};
 char *bad[] = {"engage", "ctl", "trace", "bdplay", "--count", "1", 0};
 ub_bus_ctl_main(6, ok);
 ub_bus_ctl_main(6, bad);
 return bus_fd_count() == n0 ? 0 : 1;
}
static void t_fds(void) {
 CASE("T-4 ctl leaves no descriptor behind, on success and on failure");
 srv_up(); handler = h_done;
 make_traffic(3);
 fflush(stdout);
 pid_t p = fork();
 if (!p) { bus_child_fds(-1, -1); _exit(ctl_fds_child(0)); }
 int st = -1;
 for (int i = 0; i < 100000; i++) {
  if (waitpid(p, &st, WNOHANG) == p) break;
  struct ub_bus_watch w[UB_BUS_WATCH_MAX]; struct pollfd pf[UB_BUS_WATCH_MAX]; unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
  for (unsigned k = 0; k < n; k++) { pf[k].fd = w[k].fd; pf[k].events = w[k].events; pf[k].revents = 0; }
  if (poll(pf, n, 20) > 0) for (unsigned k = 0; k < n; k++) if (pf[k].revents) ub_bus_server_dispatch(&fx_srv, pf[k].fd, pf[k].revents);
  fx_sdrain(&fx_srv);
 }
 CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
 srv_down();
}

/* ==== B-n: the blob lane's failure paths ===================================================== */
/* unlink of a blob temporary fails while set (the test's stand-in for a read-only directory) */
static int fail_tmp_unlink;
int unlink(const char *path) {
 if (fail_tmp_unlink && strstr(path, "/.tmp-")) { errno = EACCES; return -1; }
 return unlinkat(AT_FDCWD, path, 0);
}
static int blob_files(void) {
 DIR *d = opendir(UB_BUS_ROOT "/blob"); struct dirent *e; int n = 0;
 if (!d) return -1;
 while ((e = readdir(d))) n += e->d_name[0] != '.' || !strncmp(e->d_name, ".tmp-", 5);
 closedir(d);
 return n;
}
static uint8_t doc[70000];
static int blob_write_fails(void *arg) {
 (void)arg;
 struct rlimit lim, keep; struct ub_bus_blob_ref r[8];
 signal(SIGXFSZ, SIG_IGN);
 getrlimit(RLIMIT_FSIZE, &keep);
 lim = keep; lim.rlim_cur = 1000;
 int n0 = bus_fd_count();
 if (setrlimit(RLIMIT_FSIZE, &lim)) return 10;
 if (ub_bus_blob_put(doc, 5000, &r[0]) != -1) return 11;   /* a partial write, then EFBIG */
 if (bus_fd_count() != n0 || blob_files() != 0) return 12;    /* no descriptor, no temporary */
 if (setrlimit(RLIMIT_FSIZE, &keep)) return 13;
 for (int i = 0; i < 8; i++) { doc[0] = (uint8_t)i; if (ub_bus_blob_put(doc, 5000, &r[i])) return 14; }   /* every slot */
 for (int i = 0; i < 8; i++) ub_bus_blob_drop(&r[i]);
 return blob_files() == 0 ? 0 : 15;
}
static int blob_tmp_stays(void *arg) {
 (void)arg;
 struct rlimit lim, keep; struct ub_bus_blob_ref r;
 signal(SIGXFSZ, SIG_IGN);
 getrlimit(RLIMIT_FSIZE, &keep);
 lim = keep; lim.rlim_cur = 1000;
 if (setrlimit(RLIMIT_FSIZE, &lim)) return 10;
 fail_tmp_unlink = 1;
 if (ub_bus_blob_put(doc, 5000, &r) != -1) return 11;   /* the write fails, and so does its cleanup */
 if (blob_files() != 1) return 12;                       /* the temporary is still there */
 if (ub_bus_blob_put(doc, 5000, &r) != -1 || blob_files() != 1) return 13;   /* no second one while it stays */
 fail_tmp_unlink = 0;
 if (setrlimit(RLIMIT_FSIZE, &keep)) return 14;
 doc[0] = 'U';
 if (ub_bus_blob_put(doc, 3000, &r)) return 15;
 if (blob_files() != 1) return 16;                       /* the temporary went first */
 ub_bus_blob_drop(&r);
 return blob_files() == 0 ? 0 : 17;
}
static void b_failures(void) {
 CASE("B-1 a blob write that fails part-way: no descriptor, no temporary, the slot free");
 CHECK(bus_wait(bus_fork(blob_write_fails, 0)) == 0);
 CASE("B-3 a failed write whose temporary cannot be removed: one pending cleanup, retried before the next temporary");
 CHECK(bus_wait(bus_fork(blob_tmp_stays, 0)) == 0);
 CASE("B-2 a drop whose unlink fails: the publisher keeps the file's cleanup and retries");
 if (geteuid() == 0) { printf("  B-2 skipped as root (chmod does not stop root's unlink)\n"); return; }
 struct ub_bus_blob_ref a, b;
 doc[0] = 'S'; CHECK(ub_bus_blob_put(doc, 3000, &a) == 0 && blob_files() == 1);
 chmod(UB_BUS_ROOT "/blob", 0500);
 ub_bus_blob_drop(&a);
 chmod(UB_BUS_ROOT "/blob", 0700);
 CHECK(blob_files() == 1);                      /* still there: the unlink failed */
 doc[0] = 'T'; CHECK(ub_bus_blob_put(doc, 3000, &b) == 0);
 CHECK(blob_files() == 1);                      /* the stale file went before its slot was reused */
 ub_bus_blob_drop(&b);
 CHECK(blob_files() == 0);
}

/* ==== I-n: identity ============================================================================ */
static void i_identity(void) {
 uint64_t b = 0;
 CASE("I-1 /proc/<pid>/stat parsing");
 const char *good = "123 (a) b) S 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 1 0 777 999 0\n";
 CHECK(ub_bus_stat_parse(good, strlen(good), 1, &b) == 0 && b == 777);
 const char *cut = "123 (x) S 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 1 0 77";   /* field 22 cut by the buffer end */
 CHECK(ub_bus_stat_parse(cut, strlen(cut), 0, &b) == -1);
 CHECK(ub_bus_stat_parse(cut, strlen(cut), 1, &b) == 0 && b == 77);   /* the whole file: the field is complete */
 const char *big = "1 (x) S 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 1 0 99999999999999999999 0\n";
 CHECK(ub_bus_stat_parse(big, strlen(big), 1, &b) == -1);
 const char *zombie = "1 (x) Z 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 1 0 5 0\n";
 const char *zombie_threads = "1 (x) Z 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 3 0 5 0\n";
 CHECK(ub_bus_stat_parse(zombie, strlen(zombie), 1, &b) == 1);
 CHECK(ub_bus_stat_parse(zombie_threads, strlen(zombie_threads), 1, &b) == 0 && b == 5);
 CHECK(ub_bus_stat_parse("1 (x) X 0", 9, 1, &b) == 1 && ub_bus_stat_parse("1 (x", 4, 1, &b) == -1);
 /* the bound before the state: fewer than three bytes after ')' (heap copies: ASan sees past them) */
 static const char *const shorts[] = {"1 (x)", "1 (x) ", "1 (x) S"};
 for (unsigned i = 0; i < 3; i++) {
  size_t n = strlen(shorts[i]); char *h = malloc(n + 1); memcpy(h, shorts[i], n + 1);
  CHECK(ub_bus_stat_parse(h, n, 1, &b) == -1);
  free(h);
 }
 CASE("I-2 an engage lock file whose holder is gone names nobody");
 uint64_t birth;
 CHECK(ub_bus_pid_roles((uint32_t)getpid(), (uint32_t)geteuid(), &birth) & UB_BUS_ROLE_BIT(UB_BUS_ROLE_ENGAGE));
 bus_engage_lock_held(0);
 CHECK(!(ub_bus_pid_roles((uint32_t)getpid(), (uint32_t)geteuid(), &birth) & UB_BUS_ROLE_BIT(UB_BUS_ROLE_ENGAGE)));
 bus_engage_lock_held(1);
}

/* ==== M-8: a sent lookup whose op finished meanwhile ======================================== */
static void m8_sent_lookup(void) {
 struct fx_client f; uint32_t t, q1, q2; struct ub_bus_hdr h; uint8_t b[64];
 CASE("M-8 a sent lookup whose watched op a receipt finished, then the link drops: not asked again");
 stand_open();
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t) == 0 && stand_recv(&h, b) > 0 && h.seq == 1);
 stand_raw(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DEFERRED, OP_SELECT, 1, 0, 500, 0, 0);
 pump();
 advance(1000);
 CHECK(stand_recv(&h, b) > 0 && h.op == UB_BUS_OP_RECEIPT_GET);   /* sent, never answered */
 stand_receipt(1, 5);
 pump();
 CHECK(fx_last(&f, t)->state == UB_BUS_M_TERMINAL && fx_last(&f, t)->detail == 5);
 close(st_c); st_c = -1; pump(); advance(0);
 stand_ack(1, UB_BUS_SESSION_RESUMED, 0);
 CHECK(stand_recv(&h, b) == -1);   /* no lookup for a finished op */
 CHECK(ub_bus_query(&f.c, OP_QUERY, "a", 1, &q1) == 0 && ub_bus_query(&f.c, OP_QUERY, "b", 1, &q2) == 0);
 fx_client_close(&f);
 stand_close();
}

/* ==== M-9: the retire path consults the evidence held ====================================== */
static void m9(void) {
 struct fx_client f; uint32_t t, t3; struct ub_bus_hdr h; uint8_t b[64];
 CASE("M-9 an early receipt, the server goes, a terminal refusal on reconnect: TERMINAL (no DEFERRED), not LOST");
 stand_open();
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t) == 0 && stand_recv(&h, b) > 0 && h.seq == 1);
 stand_receipt(1, 6);
 close(st_c); st_c = -1; pump();
 CHECK(f.link == UB_BUS_LINK_DOWN && fx_count(&f, t, UB_BUS_M_TERMINAL) == 0);
 advance(0);
 CHECK(stand_recv(&h, b) > 0 && h.kind == UB_BUS_K_HELLO);
 stand_raw(UB_BUS_K_HELLO_ACK, UB_BUS_D_REFUSED, 0, 0, UB_BUS_E_BUILD, 0, 0, 0);
 pump();
 CHECK(f.link == UB_BUS_LINK_REFUSED && fx_count(&f, t, UB_BUS_M_TERMINAL) == 1 && fx_last(&f, t)->detail == 6 &&
       fx_count(&f, t, UB_BUS_M_LOST) == 0 && fx_count(&f, t, UB_BUS_M_DEFERRED) == 0);
 fx_client_close(&f);
 if (st_c >= 0) { close(st_c); st_c = -1; }
 CASE("M-9 an early receipt, the link drops, the same server resumes past the number: TERMINAL, not LOST(E_SEQ)");
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t) == 0 && stand_recv(&h, b) > 0 && h.seq == 1);
 stand_receipt(1, 7);
 close(st_c); st_c = -1; pump(); advance(0);
 stand_ack(5, UB_BUS_SESSION_RESUMED, 0);
 CHECK(fx_count(&f, t, UB_BUS_M_TERMINAL) == 1 && fx_last(&f, t)->detail == 7 && fx_count(&f, t, UB_BUS_M_LOST) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t3) == 0 && stand_recv(&h, b) > 0 && h.seq == 6);
 stand_raw(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, OP_DONE, 6, 0, 0, 0, 0); pump();
 CASE("M-9 an early receipt, then the answer DONE(E_UNKNOWN): TERMINAL, not LOST");
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t) == 0 && stand_recv(&h, b) > 0 && h.seq == 7);
 stand_receipt(7, 11);
 stand_raw(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, OP_SELECT, 7, UB_BUS_E_UNKNOWN, 0, 0, 0);
 pump();
 CHECK(fx_count(&f, t, UB_BUS_M_TERMINAL) == 1 && fx_last(&f, t)->detail == 11 && fx_count(&f, t, UB_BUS_M_LOST) == 0);
 CASE("M-9 an early receipt, then the answer REFUSED(E_SEQ): TERMINAL, not LOST, the next at the server's hw + 1");
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t) == 0 && stand_recv(&h, b) > 0 && h.seq == 8);
 stand_receipt(8, 12);
 stand_raw(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_REFUSED, OP_SELECT, 8, UB_BUS_E_SEQ, 20, 0, 0);
 pump();
 CHECK(fx_count(&f, t, UB_BUS_M_TERMINAL) == 1 && fx_last(&f, t)->detail == 12 && fx_count(&f, t, UB_BUS_M_LOST) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t3) == 0 && stand_recv(&h, b) > 0 && h.seq == 21);
 fx_client_close(&f);
 stand_close();
}

/* ==== M-10: a deadline reads before it closes ============================================== */
static void m10(void) {
 struct fx_client f; uint32_t t; struct evs l = {0}; struct ub_bus_hdr h; uint8_t b[UB_BUS_FRAME_MAX];
 CASE("M-10 client, wr_dead: a record queued at the deadline is taken by tick + next without a dispatch");
 stand_open();
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 fx_unregister(&f.c);
 hook_on(client_fd(&f), UB_BUS_K_MUTATE, H_EPIPE);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t) == 0 && take_all(&f.c, &l) == 0 && hk_sends == 1);
 hook_off();
 bus_clock += 1000;   /* wr_dead_due now */
 stand_raw(UB_BUS_K_EVENT, 0, TOPIC_STATE, 0, 0, 77, "e", 1);
 ub_bus_client_tick(&f.c);
 CHECK(take_all(&f.c, &l) == 1 && l.e[0].kind == UB_BUS_CEV_EVENT && client_fd(&f) >= 0 && ub_bus_client_deadline(&f.c) == bus_clock + 1000);
 bus_clock += 1000; ub_bus_client_tick(&f.c); l.n = 0;
 CHECK(take_all(&f.c, &l) == 1 && l.e[0].kind == UB_BUS_CEV_LINK && l.e[0].state == UB_BUS_LINK_DOWN);   /* an empty turn */
 ub_bus_client_close(&f.c); close(st_c); st_c = -1;
 CASE("M-10 client, HELLO due: the HELLO_ACK queued at the deadline is taken by tick + next: READY");
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 fx_unregister(&f.c);
 CHECK(stand_accept_hello() == 0);
 bus_clock += 1000;   /* hello_due now */
 stand_ack_raw(0, UB_BUS_SESSION_NEW, 0);
 ub_bus_client_tick(&f.c); l.n = 0;
 CHECK(take_all(&f.c, &l) == 1 && l.e[0].kind == UB_BUS_CEV_LINK && l.e[0].state == UB_BUS_LINK_READY);
 ub_bus_client_close(&f.c);
 stand_close();
 CASE("M-10 server, FIRST due: the HELLO queued at the deadline is read by tick + next, the session READY");
 srv_up(); handler = h_done;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);   /* accepted: FIRST */
 struct ub_bus_hello hb = {UB_BUS_ROLE_DISPSRV, ub_bus_build_id(), 0, 0, 2}; uint8_t hello[16];
 ub_bus_hello_put(hello, &hb);
 bus_clock += 1000;
 raw_send(fd, UB_BUS_K_HELLO, 0, 0, 0, 0, 0, hello, 16);
 ub_bus_server_tick(&fx_srv); fx_sdrain(&fx_srv);
 ssize_t n = recv(fd, b, sizeof b, MSG_DONTWAIT);
 CHECK(n > 0 && !ub_bus_frame_decode(b, (size_t)n, &h) && h.kind == UB_BUS_K_HELLO_ACK && h.disp == UB_BUS_D_DONE && strstr(dump(), "\"connections\":1"));
 CHECK(recv(fd, b, sizeof b, MSG_DONTWAIT) > 0);   /* the topic */
 CASE("M-10 server, wr_dead: a MUTATE queued at the deadline is handled; only an empty turn detaches");
 hook_on(conn_fd(0), 0, H_EPIPE);
 ub_bus_publish(&fx_srv, TOPIC_STATE); fx_sdrain(&fx_srv);
 hook_off();
 bus_clock += 1000;   /* wr_dead_due now */
 raw_send(fd, UB_BUS_K_MUTATE, 0, OP_DONE, 1, 0, 0, 0, 0);
 unsigned calls = fx_calls;
 ub_bus_server_tick(&fx_srv); fx_sdrain(&fx_srv);
 CHECK(fx_calls == calls + 1 && fx_detached == 0 && strstr(dump(), "\"last_seq\":1"));
 bus_clock += 1000; ub_bus_server_tick(&fx_srv); fx_sdrain(&fx_srv);
 CHECK(fx_detached == 1 && strstr(dump(), "\"connections\":0"));
 close(fd);
 srv_down();
}

/* ==== M-11: deadline() shows what an owner that stopped early left undone ================== */
static void m11(void) {
 struct fx_client f; struct evs l = {0}; struct ub_bus_hello_ack ack; struct ub_bus_hdr h;
 struct ub_bus_server_event ev;
 CASE("M-11 client: one event taken of two read: deadline 0 while the read budget remains");
 stand_open();
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW, 0);
 fx_unregister(&f.c);
 stand_raw(UB_BUS_K_EVENT, 0, TOPIC_STATE, 0, 0, 1, "e", 1);
 stand_raw(UB_BUS_K_EVENT, 0, TOPIC_STATE, 0, 0, 2, "e", 1);
 ub_bus_client_dispatch(&f.c, client_fd(&f), POLLIN);
 CHECK(take(&f.c, &l) == 1 && ub_bus_client_deadline(&f.c) == 0);
 CHECK(take_all(&f.c, &l) == 1 && ub_bus_client_deadline(&f.c) != 0);
 ub_bus_client_close(&f.c);
 stand_close();
 CASE("M-11 server: a DETACHED taken and nothing else done: deadline 0 until the session is finished");
 srv_up(); handler = h_done;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && raw_mutate(fd, OP_DONE, 1, 0, 0, &h) > 0);
 close(fd);
 ub_bus_server_dispatch(&fx_srv, conn_fd(0), POLLIN);
 CHECK(ub_bus_server_next(&fx_srv, &ev) == 1 && ev.kind == UB_BUS_SEV_SESSION && ev.end == UB_BUS_END_DETACHED);
 CHECK(ub_bus_server_deadline(&fx_srv) == 0);
 ub_bus_server_tick(&fx_srv); fx_sdrain(&fx_srv);
 CHECK(ub_bus_server_deadline(&fx_srv) == bus_clock + 1000 && strstr(dump(), "\"state\":\"detached\""));
 CASE("M-11 server: a REQUEST taken and not yet finished: deadline 0");
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && ack.last_seq == 1);
 raw_send(fd, UB_BUS_K_MUTATE, 0, OP_DONE, 2, 0, 0, 0, 0);
 ub_bus_server_dispatch(&fx_srv, conn_fd(0), POLLIN);
 CHECK(ub_bus_server_next(&fx_srv, &ev) == 1 && ev.kind == UB_BUS_SEV_REQUEST && ub_bus_server_deadline(&fx_srv) == 0);
 CHECK(ub_bus_done(ev.call, 0, 0, 0) == 0);
 CHECK(raw_answer(fd, &h, 0) > 0 && h.seq == 2 && h.disp == UB_BUS_D_DONE);
 close(fd); pump();
 srv_down();
}

/* ==== S-8: a nested loop before the answer ================================================== */
static void h_nested_unanswered(struct ub_bus_call *c) {
 (void)c;
 ub_bus_server_dispatch(&fx_srv, conn_fd(0), POLLIN);   /* ends the request: it was not answered */
}
static void s8(void) {
 struct ub_bus_hello_ack ack; struct ub_bus_hdr h;
 CASE("S-8 a nested dispatch before a MUTATE's answer: DONE(E_UNKNOWN) stored, a retry replays it without the handler");
 srv_up(); handler = h_nested_unanswered;
 unsigned d0 = bus_defects;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0);
 CHECK(raw_mutate(fd, OP_DONE, 1, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DONE && h.result == UB_BUS_E_UNKNOWN && fx_calls == 1 && bus_defects == d0 + 1);
 CHECK(raw_mutate(fd, OP_DONE, 1, 0, 0, &h) > 0 && h.result == UB_BUS_E_UNKNOWN && fx_calls == 1);
 CASE("S-8 a nested dispatch before a QUERY's answer: answered E_UNKNOWN");
 raw_send(fd, UB_BUS_K_QUERY, 0, OP_QUERY, 1, 0, 0, 0, 0);
 CHECK(raw_answer(fd, &h, 0) > 0 && h.kind == UB_BUS_K_QUERY_ANSWER && h.result == UB_BUS_E_UNKNOWN && bus_defects == d0 + 2);
 close(fd); pump();
 srv_down();
 bus_defects = d0;
}

int main(void) {
 bus_test_setup();
 fx_servers[0] = 0;
 m1();
 m2();
 m3();
 m4();
 m5();
 m6();
 m7();
 m8_t_ctl();
 m8_lookup();
 m8_sent_lookup();
 m9();
 m10();
 m11();
 s8();
 s_kept();
 c_kept();
 c_d12();
 c_d12b();
 c_incarnations();
 t_replace(40, 2, "T-2 TRACE across a replacement server whose ring ends before the old cursor: restarted at its oldest record");
 t_replace(3, 40, "T-2 TRACE across a replacement server with a longer ring: restarted at its oldest record, no prefix skipped");
 t_fds();
 b_failures();
 i_identity();
 return bus_test_end("bus_model_test", "M-1..M-11; S-2 S-4 S-5 S-8, C-1..C-4 C-6 C-7 C-9, T-1..T-4, B-1..B-3, I-1, I-2");
}
