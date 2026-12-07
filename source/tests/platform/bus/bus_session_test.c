/* The bus server (platform/bus/server.c): sessions, admission, deferred ops and receipts,
 * events, reports, identity and re-entrancy. Tests A1, A3-A6, S2-S10, SS1-SS6, M1-M14, D1-D13,
 * E1-E3, R1-R5, X1-X3 of the bus test plan, on the host with ASan, UBSan and the alignment
 * sanitizer. Clients in this process are one incarnation, so they share one session; a test
 * that needs several incarnations forks them. */
#include "tests/platform/bus/bus_fixture.h"
#include <pthread.h>

static struct ub_bus_ref ref_a, ref_b;
static unsigned seen_sessions(void);
static const char *seen_dump(void);
static int edit_open;
static void srv_up(void) { fx_reset(); CHECK(fx_open_as(&fx_srv, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_ENGAGE) == 0); }
static void srv_down(void) { ub_bus_server_close(&fx_srv); }

/* ---- handlers ------------------------------------------------------------------------------ */
static void h_done(struct ub_bus_call *c) {
 if (ub_bus_call_op(c)->kind == UB_BUS_K_QUERY) { ub_bus_answer(c, 0, 0, "q", 1); return; }
 uint16_t len; const uint8_t *b = ub_bus_call_body(c, &len);
 ub_bus_done(c, 5, b, len > 8 ? 8 : len);
}
static uint32_t defer_ms = 500;
static void h_defer(struct ub_bus_call *c) {
 if (!ub_bus_call_op(c)->family) { ub_bus_done(c, 0, 0, 0); return; }
 CHECK(ub_bus_defer(c, defer_ms, &ref_a) == 0);
}
static int32_t refuse_with = 7;
static void h_refuse(struct ub_bus_call *c) { ub_bus_refuse(c, refuse_with); }
static void h_busy(struct ub_bus_call *c) { ub_bus_busy(c, 100); }
static void h_none(struct ub_bus_call *c) { (void)c; }
static void h_busy_once(struct ub_bus_call *c) { ub_bus_busy(c, 100); handler = h_done; }   /* then the capacity is back */

static void a_s4_s5_m(void) {
 struct ub_bus_hello_ack ack; struct ub_bus_hdr h; uint8_t body[64];
 srv_up(); handler = h_done;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CASE("S4 first HELLO");
 CHECK(fd >= 0 && raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && ack.session_state == UB_BUS_SESSION_NEW && ack.last_seq == 0);
 CASE("M1 hw+1 DONE");
 CHECK(raw_mutate(fd, OP_DONE, 1, "x", 1, &h) > 0 && h.disp == UB_BUS_D_DONE && h.result == 5 && h.seq == 1);
 CHECK(raw_mutate(fd, OP_DONE, 2, "y", 1, &h) > 0 && h.disp == UB_BUS_D_DONE);
 CASE("M3 unknown op, role-masked op, wrong length; audio family refused");
 unsigned calls = fx_calls;
 CHECK(raw_mutate(fd, 0x01ff, 3, 0, 0, &h) > 0 && h.disp == UB_BUS_D_REFUSED && h.result == UB_BUS_E_OP);
 CHECK(raw_mutate(fd, OP_SETTING_ONLY, 4, 0, 0, &h) > 0 && h.result == UB_BUS_E_ROLE);
 CHECK(raw_mutate(fd, OP_SIZED, 5, "ab", 2, &h) > 0 && h.result == UB_BUS_E_LENGTH);
 CHECK(raw_mutate(fd, OP_AUDIO, 6, 0, 0, &h) > 0 && h.result == UB_BUS_E_OP);
 CHECK(fx_calls == calls);
 CASE("M8 hw+2 and hw-1");
 CHECK(raw_mutate(fd, OP_DONE, 8, 0, 0, &h) > 0 && h.disp == UB_BUS_D_REFUSED && h.result == UB_BUS_E_SEQ && h.aux == 6);
 CHECK(raw_mutate(fd, OP_DONE, 5, 0, 0, &h) > 0 && h.result == UB_BUS_E_SEQ && h.aux == 6);
 CASE("M6 byte-identical retry of hw replays the stored answer");
 handler = h_done; calls = fx_calls;
 uint8_t f1[64], f2[64];
 raw_send(fd, UB_BUS_K_MUTATE, 0, OP_DONE, 7, 0, 0, "abc", 3);
 pump(); ssize_t n1 = recv(fd, f1, sizeof f1, MSG_DONTWAIT);
 raw_send(fd, UB_BUS_K_MUTATE, 0, OP_DONE, 7, 0, 0, "abc", 3);
 pump(); ssize_t n2 = recv(fd, f2, sizeof f2, MSG_DONTWAIT);
 CHECK(n1 > 0 && n1 == n2 && !memcmp(f1, f2, (size_t)n1) && fx_calls == calls + 1);
 CASE("M7 seq hw with one body byte changed");
 CHECK(raw_mutate(fd, OP_DONE, 7, "abd", 3, &h) > 0 && h.result == UB_BUS_E_SEQ && h.aux == 7 && fx_calls == calls + 1);
 /* the stored request is still the original: its retry still replays */
 CHECK(raw_mutate(fd, OP_DONE, 7, "abc", 3, &h) > 0 && h.disp == UB_BUS_D_DONE && h.result == 5 && fx_calls == calls + 1);
 CASE("M4 handler refuse");
 handler = h_refuse;
 CHECK(raw_mutate(fd, OP_DONE, 8, 0, 0, &h) > 0 && h.disp == UB_BUS_D_REFUSED && h.result == 7 && h.aux == 0);
 CASE("M5 handler busy: nothing stored, hw unchanged");
 handler = h_busy; calls = fx_calls;
 CHECK(raw_mutate(fd, OP_DONE, 9, 0, 0, &h) > 0 && h.disp == UB_BUS_D_BUSY && h.result == UB_BUS_E_BUSY && h.aux == 100);
 CHECK(raw_mutate(fd, OP_DONE, 10, 0, 0, &h) > 0 && h.result == UB_BUS_E_SEQ && h.aux == 8);   /* M9: 42 after BUSY(41) */
 CHECK(fx_calls == calls + 1);
 CASE("M10 41 and 42 back to back, capacity freed before 42 is read: 41 BUSY, 42 E_SEQ, hw unchanged");
 handler = h_busy_once; calls = fx_calls;
 raw_send(fd, UB_BUS_K_MUTATE, 0, OP_DONE, 9, 0, 0, 0, 0);
 raw_send(fd, UB_BUS_K_MUTATE, 0, OP_DONE, 10, 0, 0, 0, 0);
 CHECK(raw_answer(fd, &h, 0) > 0 && h.seq == 9 && h.disp == UB_BUS_D_BUSY);
 CHECK(raw_answer(fd, &h, 0) > 0 && h.seq == 10 && h.result == UB_BUS_E_SEQ && h.aux == 8 && fx_calls == calls + 1);
 CASE("M14 a handler that does not answer");
 handler = h_none; bus_defects = 0; calls = fx_calls;
 CHECK(raw_mutate(fd, OP_DONE, 9, "z", 1, &h) > 0 && h.disp == UB_BUS_D_DONE && h.result == UB_BUS_E_UNKNOWN && h.body_len == 0);
 CHECK(bus_defects == 1);
 CHECK(raw_mutate(fd, OP_DONE, 9, "z", 1, &h) > 0 && h.result == UB_BUS_E_UNKNOWN && fx_calls == calls + 1);
 CASE("M2 defer");
 handler = h_defer; defer_ms = 500;
 CHECK(raw_mutate(fd, OP_SELECT, 10, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED && h.aux == 500);
 CASE("D5 RECEIPT_GET pending, overdue, terminal, unknown");
 uint8_t q[4]; ub_bus_put32(q, 10);
 bus_clock += 200;
 raw_send(fd, UB_BUS_K_QUERY, 0, UB_BUS_OP_RECEIPT_GET, 1, 0, 0, q, 4);
 CHECK(raw_answer(fd, &h, body) > 0 && h.kind == UB_BUS_K_QUERY_ANSWER && h.disp == UB_BUS_D_DONE && h.result == UB_BUS_E_PENDING && h.aux == 300);
 bus_clock += 1000;
 raw_send(fd, UB_BUS_K_QUERY, 0, UB_BUS_OP_RECEIPT_GET, 2, 0, 0, q, 4);
 CHECK(raw_answer(fd, &h, body) > 0 && h.result == UB_BUS_E_PENDING && h.aux == 0);
 CASE("D1 settle -> one receipt event");
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 1, 2) == 1);
 struct ub_bus_receipt r;
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_EVENT && h.op == UB_BUS_TOPIC_RECEIPT && !ub_bus_receipt_get(body, &r) &&
       r.seq == 10 && r.outcome == UB_BUS_O_APPLIED && r.detail == 1 && r.value == 2);
 CHECK(raw_recv(fd, &h, body) == -1);
 raw_send(fd, UB_BUS_K_QUERY, 0, UB_BUS_OP_RECEIPT_GET, 3, 0, 0, q, 4);
 CHECK(raw_answer(fd, &h, body) > 0 && h.result == 0 && h.body_len == 20 && !ub_bus_receipt_get(body, &r) && r.seq == 10 && r.detail == 1);
 ub_bus_put32(q, 99);
 raw_send(fd, UB_BUS_K_QUERY, 0, UB_BUS_OP_RECEIPT_GET, 4, 0, 0, q, 4);
 CHECK(raw_answer(fd, &h, body) > 0 && h.result == UB_BUS_E_UNKNOWN);
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 0, 0) == 0);   /* a late settle */
 CASE("S5 reconnect: RESUMED with last_seq");
 close(fd); pump();
 CHECK(fx_detached == 1);
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && ack.session_state == UB_BUS_SESSION_RESUMED && ack.last_seq == 10);
 CHECK(fx_detached == 1);
 close(fd); pump();
 srv_down();
}

static void s6_s8(void) {
 struct ub_bus_hdr h; struct ub_bus_hello_ack ack; uint8_t f[64];
 srv_up();
 CASE("S6 another build");
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 struct ub_bus_hello hb = {UB_BUS_ROLE_DISPSRV, ub_bus_build_id() + 1u, 0, 0, 0}; uint8_t b[16];
 ub_bus_hello_put(b, &hb);
 raw_send(fd, UB_BUS_K_HELLO, 0, 0, 0, 0, 0, b, 16);
 CHECK(raw_recv(fd, &h, 0) > 0 && h.kind == UB_BUS_K_HELLO_ACK && h.disp == UB_BUS_D_REFUSED && h.result == UB_BUS_E_BUILD);
 CHECK(raw_recv(fd, &h, 0) == 0);   /* closed */
 close(fd);
 struct fx_client c;
 ub_bus_test.client_build_id = ub_bus_build_id() + 1u;
 CHECK(fx_client_open(&c, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 ub_bus_test.client_build_id = 0;
 uint32_t t;
 CHECK(c.link == UB_BUS_LINK_REFUSED && ub_bus_mutate(&c.c, OP_DONE, 0, 0, 0, 0, &t) == UB_BUS_E_ROLE);
 fx_client_close(&c);
 CASE("S7 major 2: a v1 REFUSED(E_VERSION), then close");
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 uint16_t n = ub_bus_frame_put(f, UB_BUS_K_HELLO, 0, 0, 0, 0, 0, b, 16); f[4] = 2;
 CHECK(send(fd, f, n, 0) == n);
 CHECK(raw_recv(fd, &h, 0) > 0 && h.major == 1 && h.kind == UB_BUS_K_HELLO_ACK && h.result == UB_BUS_E_VERSION);
 CHECK(raw_recv(fd, &h, 0) == 0);
 close(fd);
 CASE("S8 a claimed role the peer does not meet");
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_CTL, 0, 0) == UB_BUS_E_ROLE);
 close(fd);
 CASE("S6-S8 created no session");
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && ack.session_state == UB_BUS_SESSION_NEW);
 close(fd); pump();
 srv_down();
}

/* S9 and SS2: a live edit the domain reverts on DETACHED, never on a supersede */
static void revert_edit(uint32_t session, int end) { (void)session; if (end == UB_BUS_END_DETACHED) edit_open = 0; }
static void h_edit(struct ub_bus_call *c) { if (ub_bus_call_op(c)->op == OP_PREVIEW) edit_open = 1; ub_bus_done(c, 0, 0, 0); }
static void s9_ss1_ss2(void) {
 struct ub_bus_hello_ack ack; struct ub_bus_hdr h; uint32_t t;
 srv_up(); handler = h_edit; session_end = revert_edit; edit_open = 0;
 struct fx_client c;
 CHECK(fx_client_open(&c, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0 && c.link == UB_BUS_LINK_READY);
 CHECK(ub_bus_mutate(&c.c, OP_PREVIEW, "p", 1, 0, 0, &t) == 0); pump();
 CHECK(edit_open == 1 && fx_last(&c, t) && fx_last(&c, t)->state == UB_BUS_M_DONE);
 CASE("S9 a second HELLO of the same incarnation supersedes, without a SESSION event");
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && ack.session_state == UB_BUS_SESSION_RESUMED && ack.last_seq == 1);
 pump();
 CHECK(fx_detached == 0 && edit_open == 1 && c.link == UB_BUS_LINK_DOWN);
 fx_client_close(&c);   /* the library client would reconnect and supersede in turn */
 CASE("SS2 EOF with hw > 0: one DETACHED, then RESUMED without another");
 CHECK(raw_mutate(fd, OP_DONE, 2, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DONE);
 close(fd); pump();
 CHECK(fx_detached == 1 && edit_open == 0);
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && ack.session_state == UB_BUS_SESSION_RESUMED && ack.last_seq == 2);
 CHECK(fx_detached == 1);
 close(fd); pump();
 srv_down();
 CASE("SS1 a query-only client: one DETACHED, then deleted");
 srv_up(); handler = h_done;
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && ack.session_state == UB_BUS_SESSION_NEW);
 raw_send(fd, UB_BUS_K_QUERY, 0, OP_QUERY, 1, 0, 0, 0, 0);
 CHECK(raw_answer(fd, &h, 0) > 0 && h.kind == UB_BUS_K_QUERY_ANSWER && h.result == 0);
 close(fd); pump();
 CHECK(fx_detached == 1);
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && ack.session_state == UB_BUS_SESSION_NEW);
 close(fd); pump();
 srv_down();
}

static void s2_s3_s10(void) {
 struct ub_bus_hdr h; struct ub_bus_hello_ack ack; int fds[18];
 srv_up(); handler = h_done;
 CASE("S3 no first frame in 1000 ms");
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 advance(999); CHECK(raw_recv(fd, &h, 0) == -1);
 advance(1); CHECK(raw_recv(fd, &h, 0) == 0);
 close(fd);
 CASE("S2 connections at the limit");
 for (int i = 0; i < 18; i++) { fds[i] = raw_connect(UB_BUS_SVC_ENGAGE); CHECK(fds[i] >= 0); }
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(fd >= 0 && raw_recv(fd, &h, 0) == 0);   /* accepted and closed at once */
 close(fd);
 struct fx_client c;
 uint64_t t0 = bus_clock;
 CHECK(fx_client_open(&c, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 CHECK(c.link != UB_BUS_LINK_READY && ub_bus_client_deadline(&c.c) == t0 + 250);
 fx_client_close(&c);
 for (int i = 0; i < 18; i++) close(fds[i]);
 pump();
 CASE("S10 the listening socket fails: recreated, sessions kept");
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0);
 CHECK(raw_mutate(fd, OP_DONE, 1, 0, 0, &h) > 0 && raw_mutate(fd, OP_DONE, 2, 0, 0, &h) > 0);
 close(fd); pump();
 struct ub_bus_watch w[UB_BUS_WATCH_MAX];
 CHECK(ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX) >= 1);
 int lfd = w[0].fd;
 close(lfd);                                   /* behind the server's back */
 fx_sdispatch(&fx_srv, lfd, POLLNVAL);
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(fd >= 0 && raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && ack.session_state == UB_BUS_SESSION_RESUMED && ack.last_seq == 2);
 close(fd); pump();
 srv_down();
}

/* ---- deferred ops ------------------------------------------------------------------------ */
static int stale_first;
static void h_family(struct ub_bus_call *c) {
 const struct ub_bus_op *op = ub_bus_call_op(c);
 struct ub_bus_ref p = ub_bus_call_pending(c);
 switch (op->op) {
 case OP_OFF: ub_bus_done(c, 0, 0, 0); return;   /* ON/OFF: admitted at once, SELECT untouched */
 case OP_CANCEL:   /* CANCEL settles WAIT_LINE: the pending LINE never took effect */
  if (p.seq) CHECK(ub_bus_settle(&fx_srv, &p, UB_BUS_O_STALE, 0, 0, 0) == 1);
  ub_bus_done(c, 0, 0, 0); return;
 default:
  if (p.seq && stale_first) CHECK(ub_bus_settle(&fx_srv, &p, UB_BUS_O_STALE, 0, 0, 0) == 1);
  ref_b = ref_a;
  ub_bus_defer(c, defer_ms, &ref_a);
 }
}
static int d2b_ret;
static void h_d4(struct ub_bus_call *c) {
 fx_topic_rev[0] = 42;
 ub_bus_publish(&fx_srv, TOPIC_STATE);
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 0, 0) == 1);
 ub_bus_done(c, 0, 0, 0);
}
static void h_admit_anyway(struct ub_bus_call *c) { d2b_ret = ub_bus_done(c, 0, 0, 0); }
static void d_tests(void) {
 struct ub_bus_hdr h; struct ub_bus_hello_ack ack; uint8_t body[64]; struct ub_bus_receipt r;
 srv_up(); handler = h_family; defer_ms = 10000; stale_first = 1;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0);
 CASE("D7 SELECT deferred, then OFF admitted at once");
 CHECK(raw_mutate(fd, OP_SELECT, 1, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);
 CHECK(raw_mutate(fd, OP_OFF, 2, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DONE);   /* no receipt before it: SELECT still pending */
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 0, 0) == 1);
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_EVENT && !ub_bus_receipt_get(body, &r) && r.seq == 1 && r.outcome == UB_BUS_O_APPLIED);
 CASE("D2 same family: the handler settles the pending op STALE, then admits");
 CHECK(raw_mutate(fd, OP_SELECT, 3, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);
 struct ub_bus_ref a = ref_a;
 raw_send(fd, UB_BUS_K_MUTATE, 0, OP_SELECT, 4, 0, 0, 0, 0);
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_EVENT && !ub_bus_receipt_get(body, &r) && r.seq == 3 && r.outcome == UB_BUS_O_STALE);
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_MUTATE_ANSWER && h.seq == 4 && h.disp == UB_BUS_D_DEFERRED);
 CHECK(ub_bus_settle(&fx_srv, &a, UB_BUS_O_APPLIED, 0, 0, 0) == 0);
 CASE("D2b admitted while the family's op is pending: BUSY, hw unchanged");
 handler = h_admit_anyway;
 CHECK(raw_mutate(fd, OP_SELECT, 5, 0, 0, &h) > 0 && h.disp == UB_BUS_D_BUSY && d2b_ret == 1);
 CHECK(raw_mutate(fd, OP_SELECT, 6, 0, 0, &h) > 0 && h.result == UB_BUS_E_SEQ && h.aux == 4);
 CASE("D3 REFUSED and BUSY admissions leave the pending op");
 handler = h_refuse;
 CHECK(raw_mutate(fd, OP_SELECT, 5, 0, 0, &h) > 0 && h.disp == UB_BUS_D_REFUSED);
 handler = h_busy;
 CHECK(raw_mutate(fd, OP_SELECT, 6, 0, 0, &h) > 0 && h.disp == UB_BUS_D_BUSY);
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 0, 0) == 1);   /* 4 was still pending */
 CHECK(raw_recv(fd, &h, body) > 0 && !ub_bus_receipt_get(body, &r) && r.seq == 4);
 CASE("D8 LINE deferred, then CANCEL settles it STALE before CANCEL's answer");
 handler = h_family;
 CHECK(raw_mutate(fd, OP_LINE, 6, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);
 struct ub_bus_ref line = ref_a;
 raw_send(fd, UB_BUS_K_MUTATE, 0, OP_CANCEL, 7, 0, 0, 0, 0);
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_EVENT && !ub_bus_receipt_get(body, &r) && r.seq == 6 && r.outcome == UB_BUS_O_STALE);
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_MUTATE_ANSWER && h.seq == 7 && h.disp == UB_BUS_D_DONE);
 CHECK(ub_bus_settle(&fx_srv, &line, UB_BUS_O_APPLIED, 0, 0, 0) == 0);
 close(fd); pump();
 srv_down();
 CASE("D4 the handler publishes and settles, then answers: receipt, topic, answer on the wire");
 srv_up(); handler = h_family; defer_ms = 10000; stale_first = 0; fx_topic_rev[0] = 41;
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 2, &ack) == 0 && ack.topics == 3);
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_EVENT && h.op == TOPIC_STATE && h.aux == 41);   /* E2 */
 CHECK(raw_mutate(fd, OP_COMMIT, 1, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);
 handler = h_d4;
 raw_send(fd, UB_BUS_K_MUTATE, 0, OP_DONE, 2, 0, 0, 0, 0);
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_EVENT && h.op == UB_BUS_TOPIC_RECEIPT);
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_EVENT && h.op == TOPIC_STATE && h.aux == 42);
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_MUTATE_ANSWER && h.seq == 2);
 close(fd); pump();
 srv_down();
}

/* D6, D10-D12: receipts and their acknowledgement */
/* the server's end of the one connection (the first watched descriptor after the listener) */
static int srv_conn_fd(void) {
 struct ub_bus_watch w[UB_BUS_WATCH_MAX]; unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
 return n > 1 ? w[1].fd : -1;
}
static ssize_t full_send(int fd, const uint8_t *f, size_t n) { (void)fd; (void)f; (void)n; errno = EAGAIN; return -1; }
static void d_receipts(void) {
 struct ub_bus_hdr h; struct ub_bus_hello_ack ack; uint8_t body[64]; struct ub_bus_receipt r;
 srv_up(); handler = h_family; defer_ms = 10000; stale_first = 0;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0);
 CASE("D6 settled while detached: the receipt after the next HELLO_ACK, before any answer");
 CHECK(raw_mutate(fd, OP_SELECT, 1, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);
 close(fd); pump();
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 0, 0) == 1);
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && ack.session_state == UB_BUS_SESSION_RESUMED);
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_EVENT && !ub_bus_receipt_get(body, &r) && r.seq == 1);
 CASE("D10 a full socket: X settles unsent, Y admitted and settled before its answer leaves");
 CHECK(raw_mutate(fd, OP_SELECT, 2, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);   /* X */
 struct ub_bus_ref x = ref_a;
 ub_bus_test.send = full_send;
 CHECK(ub_bus_settle(&fx_srv, &x, UB_BUS_O_APPLIED, 0, 0, 0) == 1);                  /* X's receipt stays unsent */
 raw_send(fd, UB_BUS_K_MUTATE, 0, OP_SELECT, 3, 0, 0, 0, 0);                          /* Y */
 fx_sdispatch(&fx_srv, srv_conn_fd(), POLLIN);   /* no pump: the socket "is full" */
 struct ub_bus_ref y = ref_a;
 CHECK(y.seq == 3 && ub_bus_settle(&fx_srv, &y, UB_BUS_O_REFUSED, 4, 0, 0) == 1);
 ub_bus_test.send = 0;
 struct ub_bus_watch w[UB_BUS_WATCH_MAX]; unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
 for (unsigned i = 0; i < n; i++) if (w[i].events & POLLOUT) fx_sdispatch(&fx_srv, w[i].fd, POLLOUT);
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_EVENT && !ub_bus_receipt_get(body, &r) && r.seq == 2);
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_EVENT && !ub_bus_receipt_get(body, &r) && r.seq == 3 && r.result == 4);
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_MUTATE_ANSWER && h.seq == 3 && h.disp == UB_BUS_D_DEFERRED);
 CASE("D10 Z acknowledges both and replaces only acknowledged entries");
 CHECK(raw_mutate(fd, OP_SELECT, 4, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 0, 0) == 1);
 CHECK(raw_recv(fd, &h, body) > 0 && !ub_bus_receipt_get(body, &r) && r.seq == 4);
 CASE("D11 X sent, the connection lost before it was read: sent again, never replaced unacknowledged");
 /* entries now: 3 (acknowledged by 4's MUTATE), 4 (sent on this connection, not acknowledged) */
 close(fd); pump();
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && ack.last_seq == 4);
 CHECK(raw_recv(fd, &h, body) > 0 && !ub_bus_receipt_get(body, &r) && r.seq == 4);   /* sent again */
 uint8_t q[4]; ub_bus_put32(q, 4);
 CHECK(raw_mutate(fd, OP_SELECT, 5, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);    /* Y: 4 still unacknowledged here */
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 0, 0) == 1);
 CHECK(raw_recv(fd, &h, body) > 0 && !ub_bus_receipt_get(body, &r) && r.seq == 5);
 raw_send(fd, UB_BUS_K_QUERY, 0, UB_BUS_OP_RECEIPT_GET, 1, 0, 0, q, 4);
 CHECK(raw_answer(fd, &h, body) > 0 && h.result == 0 && !ub_bus_receipt_get(body, &r) && r.seq == 4);
 CHECK(raw_mutate(fd, OP_SELECT, 6, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);    /* Z: acknowledges 4 and 5 */
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 0, 0) == 1);
 CHECK(raw_recv(fd, &h, body) > 0 && !ub_bus_receipt_get(body, &r) && r.seq == 6);
 raw_send(fd, UB_BUS_K_QUERY, 0, UB_BUS_OP_RECEIPT_GET, 2, 0, 0, q, 4);
 CHECK(raw_answer(fd, &h, body) > 0 && h.result == UB_BUS_E_UNKNOWN);   /* replaced only once acknowledged */
 CASE("D12 after a reconnect, two unacknowledged entries: BUSY aux 0, handler not called; the retry is admitted");
 close(fd); pump();
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0);
 CHECK(raw_recv(fd, &h, body) > 0 && raw_recv(fd, &h, body) > 0);   /* 5 and 6, sent again */
 unsigned calls = fx_calls;
 CHECK(raw_mutate(fd, OP_SELECT, 7, 0, 0, &h) > 0 && h.disp == UB_BUS_D_BUSY && h.aux == 0 && fx_calls == calls);
 CHECK(raw_mutate(fd, OP_SELECT, 7, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED && fx_calls == calls + 1);
 close(fd); pump();
 srv_down();
}

static void d11_unread(void) {
 struct ub_bus_hdr h; struct ub_bus_hello_ack ack; uint8_t body[64]; struct ub_bus_receipt r;
 CASE("D11 a receipt sent and never read: sent again after the reconnect");
 srv_up(); handler = h_family; defer_ms = 10000; stale_first = 0;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0);
 CHECK(raw_mutate(fd, OP_SELECT, 1, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 55, 0) == 1);   /* sent; the client reads nothing */
 close(fd); pump();
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && ack.last_seq == 1);
 CHECK(raw_recv(fd, &h, body) > 0 && h.kind == UB_BUS_K_EVENT && !ub_bus_receipt_get(body, &r) && r.seq == 1 && r.detail == 55);
 CASE("D11 ...then Y and Z: X replaced only after a MUTATE that follows a later answer");
 uint8_t q[4]; ub_bus_put32(q, 1);
 CHECK(raw_mutate(fd, OP_SELECT, 2, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);   /* Y: X not acknowledged yet */
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 0, 0) == 1);
 CHECK(raw_recv(fd, &h, body) > 0 && !ub_bus_receipt_get(body, &r) && r.seq == 2);
 raw_send(fd, UB_BUS_K_QUERY, 0, UB_BUS_OP_RECEIPT_GET, 1, 0, 0, q, 4);
 CHECK(raw_answer(fd, &h, body) > 0 && h.result == 0 && !ub_bus_receipt_get(body, &r) && r.seq == 1 && r.detail == 55);
 CHECK(raw_mutate(fd, OP_SELECT, 3, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);   /* Z: acknowledges X and Y */
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 0, 0) == 1);
 CHECK(raw_recv(fd, &h, body) > 0 && !ub_bus_receipt_get(body, &r) && r.seq == 3);
 raw_send(fd, UB_BUS_K_QUERY, 0, UB_BUS_OP_RECEIPT_GET, 2, 0, 0, q, 4);
 CHECK(raw_answer(fd, &h, body) > 0 && h.result == UB_BUS_E_UNKNOWN);   /* X replaced, now that it was acknowledged */
 close(fd); pump();
 srv_down();
}

/* M7 with a crafted FNV-1a collision pair: equality is byte-exact, not a hash */
static uint32_t fnv1a(const uint8_t *b, size_t n) { uint32_t h = 2166136261u; while (n--) h = (h ^ *b++) * 16777619u; return h; }
static void fnv_pair(uint8_t a[8], uint8_t b[8]) {
 static uint32_t hash[1u << 20]; static uint64_t key[1u << 20]; static uint8_t used[1u << 20];
 for (uint64_t i = 1;; i++) {
  uint64_t k = i * 0x9e3779b97f4a7c15ull; uint8_t x[8];
  for (int j = 0; j < 8; j++) x[j] = (uint8_t)(k >> (8 * j));
  uint32_t h = fnv1a(x, 8), slot = h & ((1u << 20) - 1u);
  while (used[slot] && hash[slot] != h) slot = (slot + 1u) & ((1u << 20) - 1u);
  if (used[slot] && key[slot] != k) {
   for (int j = 0; j < 8; j++) { a[j] = (uint8_t)(key[slot] >> (8 * j)); b[j] = x[j]; }
   return;
  }
  used[slot] = 1; hash[slot] = h; key[slot] = k;
 }
}
static void m7_collision(void) {
 struct ub_bus_hello_ack ack; struct ub_bus_hdr h; uint8_t a[8], b[8];
 CASE("M7 seq hw with a body of the same FNV-1a hash: E_SEQ");
 fnv_pair(a, b);
 CHECK(memcmp(a, b, 8) && fnv1a(a, 8) == fnv1a(b, 8));
 srv_up(); handler = h_done;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0);
 CHECK(raw_mutate(fd, OP_DONE, 1, a, 8, &h) > 0 && h.disp == UB_BUS_D_DONE && fx_calls == 1);
 CHECK(raw_mutate(fd, OP_DONE, 1, b, 8, &h) > 0 && h.disp == UB_BUS_D_REFUSED && h.result == UB_BUS_E_SEQ && h.aux == 1 && fx_calls == 1);
 CHECK(raw_mutate(fd, OP_DONE, 1, a, 8, &h) > 0 && h.disp == UB_BUS_D_DONE && fx_calls == 1);
 close(fd); pump();
 srv_down();
}

/* D9 and SS3: a client incarnation that dies with pending ops */
static int pipe_up[2], pipe_down[2];
static int child_deferring(void *arg) {
 struct fx_client c; uint32_t t1, t2; (void)arg;
 bus_child_fds(pipe_up[1], pipe_down[0]);
 for (unsigned i = 0; i < FX_CLIENTS; i++) fx_clients[i] = 0;
 struct ub_bus_client_cfg cfg = {0};
 memset(&c, 0, sizeof c);
 cfg.service = UB_BUS_SVC_ENGAGE; cfg.role = UB_BUS_ROLE_DISPSRV; cfg.server_role = UB_BUS_ROLE_ENGAGE;

 if (ub_bus_client_open(&c.c, &cfg)) return 1;
 ub_bus_mutate(&c.c, OP_SELECT, 0, 0, 0, 0, &t1);
 for (int i = 0; i < 2000 && !(fx_last(&c, t1) && fx_last(&c, t1)->state == UB_BUS_M_DEFERRED); i++) {
  struct ub_bus_watch w[2]; struct pollfd p; unsigned n = ub_bus_client_watch(&c.c, w, 2);
  if (!n) return 2;
  p.fd = w[0].fd; p.events = w[0].events; p.revents = 0;
  if (poll(&p, 1, 5000) > 0) fx_cdispatch(&c.c, p.fd, p.revents);
  fx_ctick(&c.c);
 }
 ub_bus_mutate(&c.c, OP_LINE, 0, 0, 0, 0, &t2);
 for (int i = 0; i < 2000 && !(fx_last(&c, t2) && fx_last(&c, t2)->state == UB_BUS_M_DEFERRED); i++) {
  struct ub_bus_watch w[2]; struct pollfd p; unsigned n = ub_bus_client_watch(&c.c, w, 2);
  if (!n) return 3;
  p.fd = w[0].fd; p.events = w[0].events; p.revents = 0;
  if (poll(&p, 1, 5000) > 0) fx_cdispatch(&c.c, p.fd, p.revents);
  fx_ctick(&c.c);
 }
 bus_signal(pipe_up[1]);
 bus_await(pipe_down[0]);   /* killed here */
 return 0;
}
/* serves until the child signals on fd (or 10 s pass: a failure, never a wait for success) */
static int serve_until(int fd) {
 for (int i = 0; i < 100000; i++) {
  struct ub_bus_watch w[UB_BUS_WATCH_MAX]; struct pollfd p[UB_BUS_WATCH_MAX + 1]; unsigned n;
  n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
  for (unsigned k = 0; k < n; k++) { p[k].fd = w[k].fd; p[k].events = w[k].events; p[k].revents = 0; }
  p[n].fd = fd; p[n].events = POLLIN; p[n].revents = 0;
  if (poll(p, n + 1, 10000) <= 0) return -1;
  for (unsigned k = 0; k < n; k++) if (p[k].revents) fx_sdispatch(&fx_srv, p[k].fd, p[k].revents);
  if (p[n].revents) { char c; return read(fd, &c, 1) == 1 ? 0 : -1; }
 }
 return -1;
}
static struct ub_bus_ref gone_refs[2]; static unsigned gone_nrefs;
static void h_record(struct ub_bus_call *c) {
 struct ub_bus_ref r;
 if (ub_bus_defer(c, 10000, &r) == 0 && gone_nrefs < 2) gone_refs[gone_nrefs++] = r;
}
static int gone_settles, gone_peer_ok;
static void gone_settle_all(uint32_t session, int end) {
 (void)session;
 if (end != UB_BUS_END_GONE) return;
 uint32_t pid = fx_peer->pid;
 for (unsigned i = 0; i < gone_nrefs; i++) gone_settles += ub_bus_settle(&fx_srv, &gone_refs[i], UB_BUS_O_ABORTED, 0, 0, 0);
 gone_peer_ok = fx_peer->pid == pid && pid != 0;   /* the event carries the peer by value */
}
static void ss3_d9(void) {
 CASE("SS3/D9 a dead client: GONE once, deleted only after both families settled");
 srv_up(); handler = h_record; gone_nrefs = 0;
 CHECK(pipe(pipe_up) == 0 && pipe(pipe_down) == 0);
 pid_t child = bus_fork(child_deferring, 0);
 CHECK(serve_until(pipe_up[0]) == 0 && gone_nrefs == 2);
 kill(child, SIGKILL); CHECK(bus_wait(child) == 128 + SIGKILL);
 pump();
 CHECK(fx_detached == 1 && fx_gone == 0);
 advance(1000);
 CHECK(fx_gone == 1);
 advance(1000);
 CHECK(fx_gone == 1);
 CHECK(ub_bus_settle(&fx_srv, &gone_refs[0], UB_BUS_O_ABORTED, 0, 0, 0) == 1);
 CHECK(ub_bus_settle(&fx_srv, &gone_refs[1], UB_BUS_O_ABORTED, 0, 0, 0) == 1);   /* still there for the second */
 CHECK(ub_bus_settle(&fx_srv, &gone_refs[1], UB_BUS_O_ABORTED, 0, 0, 0) == 0);
 CASE("SS3 the domain settles while it takes GONE: the peer stays valid, then the session goes");
 gone_nrefs = 0; gone_settles = 0; gone_peer_ok = 0; session_end = gone_settle_all;
 child = bus_fork(child_deferring, 0);
 CHECK(serve_until(pipe_up[0]) == 0 && gone_nrefs == 2);
 kill(child, SIGKILL); CHECK(bus_wait(child) == 128 + SIGKILL);
 pump(); advance(1000);
 CHECK(gone_settles == 2 && gone_peer_ok && fx_gone == 2 && seen_sessions() == 0);
 session_end = 0;
 close(pipe_up[0]); close(pipe_up[1]); close(pipe_down[0]); close(pipe_down[1]);
 srv_down();
}

/* SS4, SS5: 16 live client incarnations, a 17th, rotation */
#define LIVE 16
static pid_t live[LIVE];
static int child_live(void *arg) {
 struct fx_client c; uint32_t t; (void)arg;
 bus_child_fds(pipe_up[1], pipe_down[0]);
 for (unsigned i = 0; i < FX_CLIENTS; i++) fx_clients[i] = 0;
 struct ub_bus_client_cfg cfg = {0};
 memset(&c, 0, sizeof c);
 cfg.service = UB_BUS_SVC_ENGAGE; cfg.role = UB_BUS_ROLE_DISPSRV; cfg.server_role = UB_BUS_ROLE_ENGAGE;

 if (ub_bus_client_open(&c.c, &cfg)) return 1;
 ub_bus_mutate(&c.c, OP_DONE, 0, 0, 0, 0, &t);
 for (int i = 0; i < 2000 && !(fx_last(&c, t) && fx_last(&c, t)->state == UB_BUS_M_DONE); i++) {
  struct ub_bus_watch w[2]; struct pollfd p; unsigned n = ub_bus_client_watch(&c.c, w, 2);
  if (!n) return 2;
  p.fd = w[0].fd; p.events = w[0].events; p.revents = 0;
  if (poll(&p, 1, 5000) > 0) fx_cdispatch(&c.c, p.fd, p.revents);
  fx_ctick(&c.c);
 }
 bus_signal(pipe_up[1]);
 bus_await(pipe_down[0]);
 return 0;
}
static ssize_t blocked_send(int fd, const uint8_t *f, size_t n) { (void)fd; (void)f; (void)n; errno = EAGAIN; return -1; }
static void ss4_ss5(void) {
 struct ub_bus_hello_ack ack;
 srv_up(); handler = h_done;
 CHECK(pipe(pipe_up) == 0 && pipe(pipe_down) == 0);
 for (int i = 0; i < LIVE; i++) { live[i] = bus_fork(child_live, 0); CHECK(serve_until(pipe_up[0]) == 0); }
 CASE("SS4 a 17th incarnation with 16 live: E_CAPACITY, nothing created");
 unsigned calls = fx_calls, det = fx_detached;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == UB_BUS_E_CAPACITY && fx_calls == calls && fx_detached == det && fx_gone == 0);
 close(fd); pump();
 CHECK(seen_sessions() == 16);
 CASE("SS5 17 rotating clients");
 int fds0 = bus_fd_count(); unsigned bad = 0, rnd = 7;
 for (int round = 0; round < 64; round++) {
  rnd = rnd * 1103515245u + 12345u;
  int k = (int)((rnd >> 16) & 15u);
  kill(live[k], SIGKILL); if (bus_wait(live[k]) != 128 + SIGKILL) bad++;
  pump();                                                 /* EOF: DETACHED (hw 1) */
  fd = raw_connect(UB_BUS_SVC_ENGAGE);
  if (raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) != 0) bad++;   /* the reap before refusing frees the dead one */
  close(fd); pump();                                      /* hw 0: deleted at once */
  if (seen_sessions() > 16) bad++;
  live[k] = bus_fork(child_live, 0);
  if (serve_until(pipe_up[0])) bad++;
  if (seen_sessions() != 16 || bus_fd_count() != fds0) bad++;
 }
 CHECK(bad == 0 && fx_gone == 64);
 for (int i = 0; i < LIVE; i++) { kill(live[i], SIGKILL); bus_wait(live[i]); }
 close(pipe_up[0]); close(pipe_up[1]); close(pipe_down[0]); close(pipe_down[1]);
 pump();
 srv_down();
}

/* SS6: /proc unreadable for a live DETACHED client */
static int eio_birth(uint32_t pid, uint64_t *b) { (void)b; return pid == (uint32_t)getpid() ? -1 : 2; }
static void ss6(void) {
 struct ub_bus_hello_ack ack; struct ub_bus_hdr h;
 CASE("SS6 an inconclusive /proc read keeps the session");
 srv_up(); handler = h_done;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && raw_mutate(fd, OP_DONE, 1, 0, 0, &h) > 0);
 close(fd); pump();
 ub_bus_test.proc_birth = eio_birth;
 advance(1000); advance(1000); advance(1000);
 ub_bus_test.proc_birth = 0;
 CHECK(fx_gone == 0);
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && ack.session_state == UB_BUS_SESSION_RESUMED && ack.last_seq == 1);
 close(fd); pump();
 srv_down();
}

/* ---- the dump's view of the sessions (and T-style checks of its text) ------------------ */
static char dump_buf[8192];
static unsigned seen_sessions(void) {
 /* a CTL-less count: the sessions array of the server's own dump text, through a query
  * from a forked CTL is bus_ctl_test's; here the fixture counts "state" members */
 struct ub_bus_json j;
 ub_bus_json_init(&j, (uint8_t *)dump_buf, 0, sizeof dump_buf - 1);
 ub_bus_test_dump(&fx_srv, &j);
 dump_buf[j.pos < sizeof dump_buf - 1 ? j.pos : sizeof dump_buf - 1] = 0;
 unsigned n = 0;
 for (char *p = dump_buf; (p = strstr(p, "\"state\":")); p++) n++;
 return n;
}

static const char *seen_dump(void) { seen_sessions(); return dump_buf; }

/* ---- events -------------------------------------------------------------------------------- */
static void e_tests(void) {
 struct ub_bus_hello_ack ack; struct ub_bus_hdr h; uint8_t body[64];
 srv_up(); fx_topic_rev[0] = 1;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CASE("E3 a topic the role may not have is not granted");
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 6, &ack) == 0 && ack.topics == 3);
 CASE("E2 one event per subscribed topic after READY");
 CHECK(raw_recv(fd, &h, body) > 0 && h.op == TOPIC_STATE && h.aux == 1);
 CHECK(raw_recv(fd, &h, body) == -1);
 CASE("E1 five publishes while the client does not read");
 ub_bus_test.send = full_send;
 for (uint32_t i = 2; i <= 6; i++) { fx_topic_rev[0] = i; ub_bus_publish(&fx_srv, TOPIC_STATE); }
 ub_bus_test.send = 0;
 struct ub_bus_watch w[UB_BUS_WATCH_MAX]; unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
 for (unsigned i = 0; i < n; i++) if (w[i].events & POLLOUT) fx_sdispatch(&fx_srv, w[i].fd, POLLOUT);
 CHECK(raw_recv(fd, &h, body) > 0 && h.op == TOPIC_STATE && h.aux == 6);
 CHECK(raw_recv(fd, &h, body) == -1);
 close(fd); pump();
 srv_down();
}

/* ---- reports ------------------------------------------------------------------------------- */
static unsigned reports; static uint8_t report_body[8];
static void h_report(struct ub_bus_call *c) {
 uint16_t len; const uint8_t *b = ub_bus_call_body(c, &len);
 reports++; memcpy(report_body, b, len < 8 ? len : 8);
 CHECK(ub_bus_call_peer(c)->role == UB_BUS_ROLE_MGR && ub_bus_call_session(c) == 0);
}
static int child_report(void *arg) {
 (void)arg; bus_child_fds(pipe_up[1], pipe_down[0]);
 int rc = ub_bus_report(UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_MGR, UB_BUS_ROLE_ENGAGE, OP_REPORT, "power!", 6) == 0 ? 0 : 1;
 bus_signal(pipe_up[1]);
 bus_await(pipe_down[0]);   /* alive until the server authenticated it */
 return rc;
}
static void r_tests(void) {
 struct ub_bus_hdr h; uint8_t f[64];
 srv_up(); handler = h_report; reports = 0;
 CASE("R1 a report to a live server, drained before its EOF");
 CHECK(pipe(pipe_up) == 0 && pipe(pipe_down) == 0);
 pid_t p = bus_fork(child_report, 0);
 CHECK(serve_until(pipe_up[0]) == 0);
 pump();
 CHECK(reports == 1 && !memcmp(report_body, "power!", 6) && fx_detached == 0);
 bus_signal(pipe_down[1]);
 CHECK(bus_wait(p) == 0);
 close(pipe_up[0]); close(pipe_up[1]); close(pipe_down[0]); close(pipe_down[1]);
 CASE("R4 a second frame on a report connection");
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 uint16_t n = ub_bus_frame_put(f, UB_BUS_K_REPORT, 0, OP_REPORT, 0, 0, ub_bus_build_id(), "a", 1);
 CHECK(send(fd, f, n, 0) == n && send(fd, f, n, 0) == n);
 CHECK(raw_recv(fd, &h, 0) == 0 && reports == 2);
 close(fd);
 CASE("R5 another build id in aux: dropped, logged");
 unsigned logs = bus_log_count;
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 n = ub_bus_frame_put(f, UB_BUS_K_REPORT, 0, OP_REPORT, 0, 0, ub_bus_build_id() + 1u, "a", 1);
 CHECK(send(fd, f, n, 0) == n);
 close(fd); pump();
 CHECK(reports == 2 && bus_log_count == logs + 1);
 srv_down();
 CASE("R2 no server: -1 at once");
 uint64_t t0 = bus_clock;
 CHECK(ub_bus_report(UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_MGR, UB_BUS_ROLE_ENGAGE, OP_REPORT, "x", 1) == -1 && bus_clock == t0);
 CASE("R3 a server that is not ENGAGE: -1, nothing sent");
 srv_up(); handler = h_report;
 bus_write_engage_lock(1);
 CHECK(ub_bus_report(UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_MGR, UB_BUS_ROLE_ENGAGE, OP_REPORT, "x", 1) == -1);
 bus_write_engage_lock(getpid());
 pump();
 CHECK(reports == 2);
 srv_down();
}

/* ---- identity --------------------------------------------------------------------------------- */
static int hello_once(uint32_t role);
static int child_raw_hello(void *arg) {
 uint32_t role = *(uint32_t *)arg;
 bus_child_fds(-1, -1);
 if (role & 0x100u) {   /* twice; each attempt may fail at its send or at its read (both are a close before any read) */
  int r1 = hello_once(role & 0xffu), r2 = hello_once(role & 0xffu);
  return (r1 == 11 || r1 == 12) && (r2 == 11 || r2 == 12) ? 12 : 20;
 }
 return hello_once(role);
}
static int hello_once(uint32_t role) {
 struct ub_bus_hello_ack ack;
 struct sockaddr_un a = {.sun_family = AF_UNIX};
 int fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
 snprintf(a.sun_path, sizeof a.sun_path, "%s/%s.sock", UB_BUS_RUN_DIR, UB_BUS_SVC_ENGAGE);
 if (connect(fd, (struct sockaddr *)&a, sizeof a)) return 10;
 struct ub_bus_hello h = {role, ub_bus_build_id(), 0, 0, 0}; uint8_t b[64]; struct ub_bus_hdr hd;
 ub_bus_hello_put(b, &h);
 uint8_t f[64]; uint16_t n = ub_bus_frame_put(f, UB_BUS_K_HELLO, 0, 0, 0, 0, 0, b, 16);
 if (send(fd, f, n, MSG_NOSIGNAL) != n) return 11;   /* the server may already have closed */
 ssize_t r = recv(fd, f, sizeof f, 0);
 if (r <= 0) return 12;                                /* closed without an answer */
 if (ub_bus_frame_decode(f, (size_t)r, &hd)) return 13;
 if (hd.disp != UB_BUS_D_DONE) return hd.result == UB_BUS_E_ROLE ? 14 : 15;
 return ub_bus_hello_ack_get(f + 24, &ack) ? 16 : 0;
}
/* serve while a child runs and until the server holds no connection but its listening socket (the
 * child's hang-ups are read here: a case's server reads and log lines never land in the next case's
 * counts), then the child's exit status. The exit alone is no barrier: the child can be reaped before
 * the server has read its end of a connection. */
static int serve_child(pid_t p) {
 int status = -1;
 for (int i = 0; i < 100000; i++) {
  int st;
  if (status < 0 && waitpid(p, &st, WNOHANG) == p) status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
  struct ub_bus_watch w[UB_BUS_WATCH_MAX]; struct pollfd pf[UB_BUS_WATCH_MAX]; unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
  if (status >= 0 && n == 1) return status;   /* only the listening socket is left */
  for (unsigned k = 0; k < n; k++) { pf[k].fd = w[k].fd; pf[k].events = w[k].events; pf[k].revents = 0; }
  if (poll(pf, n, 20) > 0) for (unsigned k = 0; k < n; k++) if (pf[k].revents) fx_sdispatch(&fx_srv, pf[k].fd, pf[k].revents);
 }
 return -1;
}
static int birth_calls; static uint64_t birth_real;
static int birth_moves(uint32_t pid, uint64_t *b) {
 if (pid != (uint32_t)getpid()) return 2;
 *b = birth_real + (uint64_t)(birth_calls++ & 1);   /* differs between the two reads */
 return 0;
}
static int birth_zombie(uint32_t pid, uint64_t *b) {
 if (pid != (uint32_t)getpid()) return 2;
 if (birth_calls++ & 1) return 1;
 *b = birth_real; return 0;
}
static void a_tests(void) {
 struct ub_bus_hdr h; uint32_t role;
 srv_up(); handler = h_done;
 ub_bus_proc_birth((uint32_t)getpid(), &birth_real);
 CASE("A1 a dispsrv peer and the engage server");
 struct fx_client c;
 CHECK(fx_client_open(&c, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0 && c.link == UB_BUS_LINK_READY);
 fx_client_close(&c);
 CASE("A4 starttime changes between the two reads");
 ub_bus_test.proc_birth = birth_moves; birth_calls = 0;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 ub_bus_test.proc_birth = 0;
 CHECK(raw_recv(fd, &h, 0) == 0); close(fd);
 CASE("A5 a zombie at the second read");
 ub_bus_test.proc_birth = birth_zombie; birth_calls = 0;
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 ub_bus_test.proc_birth = 0;
 CHECK(raw_recv(fd, &h, 0) == 0); close(fd);
 CASE("A6 CTL: engage's executable under another pid");
 role = UB_BUS_ROLE_CTL;
 CHECK(serve_child(bus_fork(child_raw_hello, &role)) == 0);
 CASE("A3/S1 a peer that meets no rule: closed before any read, one line per incarnation");
 bus_stock_link("apl_dispsrv", "/proc/self/cwd"); bus_stock_link("apl_meda_bdplay", "/proc/self/cwd");
 bus_stock_link("apl_setting", "/proc/self/cwd"); bus_stock_link("apl_mgr", "/proc/self/cwd");
 unsigned calls = fx_calls, logs = bus_log_count, reads = ub_bus_test.server_reads;
 role = UB_BUS_ROLE_DISPSRV | 0x100u;   /* the same child twice: one incarnation */
 bus_write_engage_lock(1);   /* no CTL either: engage's executable is init's */
 int rc = serve_child(bus_fork(child_raw_hello, &role));
 CHECK(rc == 11 || rc == 12);
 CHECK(fx_calls == calls && bus_log_count == logs + 1 && ub_bus_test.server_reads == reads);   /* nothing read */
 CASE("A6 an executable that is not engage's claiming CTL: refused E_ROLE");
 bus_stock_link("apl_dispsrv", 0);   /* the child is DISPSRV; engage's executable is init's */
 role = UB_BUS_ROLE_CTL;
 CHECK(serve_child(bus_fork(child_raw_hello, &role)) == 14);
 bus_write_engage_lock(getpid());
 bus_stock_link("apl_meda_bdplay", 0); bus_stock_link("apl_setting", 0); bus_stock_link("apl_mgr", 0);
 srv_down();
}

/* ---- re-entrancy, owner thread, HUP drain ------------------------------------------------ */
static int nested;
/* an owner that runs a nested main loop while handling a request, after answering it (the
 * request is borrowed only until the owner's next server call) */
static void h_nested(struct ub_bus_call *c) {
 struct ub_bus_watch w[UB_BUS_WATCH_MAX]; unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
 nested++;
 ub_bus_done(c, 0, 0, 0);
 for (unsigned i = 0; i < n; i++) fx_sdispatch(&fx_srv, w[i].fd, POLLIN);   /* a nested main loop */
}
static void *other_thread(void *arg) { ub_bus_publish(arg, TOPIC_STATE); return 0; }
static void x_tests(void) {
 struct ub_bus_hello_ack ack; struct ub_bus_hdr h;
 srv_up(); handler = h_nested; nested = 0;
 int fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0);
 CASE("X1 a nested loop inside a handler: every request handled once, in order");
 CHECK(raw_mutate(fd, OP_DONE, 1, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DONE && nested == 1);
 CHECK(raw_mutate(fd, OP_DONE, 2, 0, 0, &h) > 0 && nested == 2 && fx_calls == 2);
 CASE("X2 the owner-thread assertion");
 pthread_t t; bus_defects = 0;
 CHECK(pthread_create(&t, 0, other_thread, &fx_srv) == 0 && pthread_join(t, 0) == 0);
 CHECK(bus_defects >= 1 && strstr(bus_defect_last, "second thread"));
 CASE("X2 a client used from a second thread");
 {
  struct fx_client c2; pthread_t t2;
  CHECK(fx_client_open(&c2, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_SETTING, UB_BUS_ROLE_ENGAGE, 0) == 0);
  bus_defects = 0;
  void *mutate_thread(void *); CHECK(pthread_create(&t2, 0, mutate_thread, &c2) == 0 && pthread_join(t2, 0) == 0);
  CHECK(bus_defects >= 1 && strstr(bus_defect_last, "second thread"));
  fx_client_close(&c2);
  fd = raw_connect(UB_BUS_SVC_ENGAGE);   /* the client superseded the raw connection */
  CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0);
 }
 CASE("X3 three frames and a close: all three handled before teardown");
 handler = h_done; unsigned calls = fx_calls, det0 = fx_detached; uint32_t base = ack.last_seq;
 raw_send(fd, UB_BUS_K_MUTATE, 0, OP_DONE, base + 1, 0, 0, 0, 0);
 raw_send(fd, UB_BUS_K_MUTATE, 0, OP_DONE, base + 2, 0, 0, 0, 0);
 raw_send(fd, UB_BUS_K_MUTATE, 0, OP_DONE, base + 3, 0, 0, 0, 0);
 close(fd); pump();
 CHECK(fx_calls == calls + 3 && fx_detached == det0 + 1);
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0 && ack.last_seq == base + 3);
 CASE("X3 a write that fails (a flush of another cause) still reads what the peer wrote first");
 close(fd); pump();
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 2, &ack) == 0 && raw_recv(fd, &h, 0) > 0);   /* the topic once */
 calls = fx_calls; unsigned det = fx_detached;
 raw_send(fd, UB_BUS_K_MUTATE, 0, OP_DONE, base + 4, 0, 0, 0, 0);
 close(fd);
 ub_bus_publish(&fx_srv, TOPIC_STATE);    /* its send fails before the readiness was seen */
 pump();
 CHECK(fx_calls == calls + 1 && fx_detached == det + 1);
 CASE("X3 a refused HELLO whose answer is blocked, then the peer goes: the slot is freed");
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 struct ub_bus_hello hb = {UB_BUS_ROLE_DISPSRV, ub_bus_build_id() + 1u, 0, 0, 0}; uint8_t b[16];
 ub_bus_hello_put(b, &hb);
 ub_bus_test.send = blocked_send;
 raw_send(fd, UB_BUS_K_HELLO, 0, 0, 0, 0, 0, b, 16);
 fx_sdispatch(&fx_srv, srv_conn_fd(), POLLIN);   /* refused; its answer blocked (no pump: it would spin) */
 ub_bus_test.send = 0;
 close(fd); pump();
 CHECK(strstr(seen_dump(), "\"connections\":0"));
 CASE("the server's close ends every connection without an event");
 fd = raw_connect(UB_BUS_SVC_ENGAGE);
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0);
 det = fx_detached;
 srv_down();
 CHECK(fx_detached == det && raw_recv(fd, &h, 0) == 0);
 close(fd);
}
void *mutate_thread(void *arg) { uint32_t t; ub_bus_mutate(&((struct fx_client *)arg)->c, OP_DONE, 0, 0, 0, 0, &t); return 0; }

/* ---- D13: a save composed over two servers ------------------------------------------------- */
static struct ub_bus_server lower;
static struct fx_client upper_client;   /* the upper server's own client of the lower */
static struct ub_bus_ref upper_ref, lower_ref;
static uint32_t upper_ticket;
static void h_lower(struct ub_bus_call *c) { CHECK(ub_bus_defer(c, 20000, &lower_ref) == 0); }
static void h_upper(struct ub_bus_call *c) {
 struct ub_bus_ref p = ub_bus_call_pending(c);
 if (p.seq) { ub_bus_busy(c, 100); return; }   /* the pending save crossed its effect boundary */
 CHECK(ub_bus_defer(c, 1000, &upper_ref) == 0);
 CHECK(ub_bus_mutate(&upper_client.c, OP_COMMIT, "own", 3, 0, 0, &upper_ticket) == 0);
}
static void d13(void) {
 struct ub_bus_hello_ack ack; struct ub_bus_hdr h; uint8_t body[64]; struct ub_bus_receipt r; uint8_t q[4];
 CASE("D13 a composed save: A pending through both hops, B BUSY, then A saved and B not");
 fx_reset();
 struct ub_bus_server_cfg cfg;
 memset(&cfg, 0, sizeof cfg);
 cfg.service = "lower"; cfg.role = UB_BUS_ROLE_ENGAGE; cfg.sessions_max = 8; cfg.ops = fx_ops; cfg.op_count = sizeof fx_ops / sizeof fx_ops[0];
 cfg.topics = fx_topics; cfg.topic_count = 1; cfg.now = bus_now;
 CHECK(ub_bus_server_open(&lower, &cfg) == 0);
 fx_servers[1] = &lower; fx_handler1 = h_lower;
 CHECK(fx_open_as(&fx_srv, "upper", UB_BUS_ROLE_BDPLAY) == 0);
 handler = h_upper;
 CHECK(fx_client_open(&upper_client, "lower", UB_BUS_ROLE_BDPLAY, UB_BUS_ROLE_ENGAGE, 0) == 0 && upper_client.link == UB_BUS_LINK_READY);
 int fd = raw_connect("upper");
 CHECK(raw_hello(fd, UB_BUS_ROLE_DISPSRV, 0, &ack) == 0);
 CHECK(raw_mutate(fd, OP_COMMIT, 1, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);   /* A */
 pump();
 CHECK(lower_ref.seq == 1);   /* the upper server's own commit, held at the lower one */
 CHECK(raw_mutate(fd, OP_COMMIT, 2, 0, 0, &h) > 0 && h.disp == UB_BUS_D_BUSY);      /* B */
 advance(1500);   /* past A's deadline: A stays pending, the truth is not known */
 ub_bus_put32(q, 1);
 raw_send(fd, UB_BUS_K_QUERY, 0, UB_BUS_OP_RECEIPT_GET, 1, 0, 0, q, 4);
 CHECK(raw_answer(fd, &h, body) > 0 && h.result == UB_BUS_E_PENDING && h.aux == 0);
 /* the lower hop's result: success */
 CHECK(ub_bus_settle(&lower, &lower_ref, UB_BUS_O_APPLIED, 0, 1 /* SAVED */, 0) == 1);
 pump();
 CHECK(fx_last(&upper_client, upper_ticket) && fx_last(&upper_client, upper_ticket)->state == UB_BUS_M_TERMINAL);
 CHECK(ub_bus_settle(&fx_srv, &upper_ref, UB_BUS_O_APPLIED, 0, 1, 0) == 1);
 CHECK(raw_recv(fd, &h, body) > 0 && !ub_bus_receipt_get(body, &r) && r.seq == 1 && r.outcome == UB_BUS_O_APPLIED && r.detail == 1);
 CHECK(raw_mutate(fd, OP_COMMIT, 2, 0, 0, &h) > 0 && h.disp == UB_BUS_D_DEFERRED);  /* B admitted now */
 pump();
 CHECK(ub_bus_settle(&lower, &lower_ref, UB_BUS_O_REFUSED, 3, 2 /* NOT_SAVED */, 0) == 1);
 pump();
 CHECK(fx_last(&upper_client, upper_ticket)->state == UB_BUS_M_TERMINAL && fx_last(&upper_client, upper_ticket)->outcome == UB_BUS_O_REFUSED);
 CHECK(ub_bus_settle(&fx_srv, &upper_ref, UB_BUS_O_REFUSED, 3, 2, 0) == 1);
 CHECK(raw_recv(fd, &h, body) > 0 && !ub_bus_receipt_get(body, &r) && r.seq == 2 && r.outcome == UB_BUS_O_REFUSED && r.detail == 2);
 close(fd);
 fx_client_close(&upper_client);
 fx_servers[1] = 0; fx_handler1 = 0;
 ub_bus_server_close(&lower);
 ub_bus_server_close(&fx_srv);
}

int main(int argc, char **argv) {
 (void)argc; (void)argv;
 bus_test_setup();
 a_s4_s5_m();
 s6_s8();
 s9_ss1_ss2();
 s2_s3_s10();
 d_tests();
 d_receipts();
 d11_unread();
 m7_collision();
 ss3_d9();
 ss4_ss5();
 ss6();
 e_tests();
 r_tests();
 a_tests();
 x_tests();
 d13();
 return bus_test_end("bus_session_test", "A1 A3-A6, S2-S10, SS1-SS6 (16 live incarnations, 64 rotations), M1-M8 M14, D1-D13, E1-E3, R1-R5, X1-X3");
}
