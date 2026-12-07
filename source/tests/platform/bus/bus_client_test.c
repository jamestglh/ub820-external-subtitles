/* The bus client (platform/bus/client.c): the mutation lifecycle, the link and paged queries.
 * Tests CM1-CM16, L1-L4, P1-P3 and the client halves of M9, M11, M12, M15 of the bus test plan,
 * on the host with ASan, UBSan and the alignment sanitizer. A raw server stand-in (a listening
 * socket the test answers by hand) plays the server that misbehaves or is held; CM11 runs real
 * server processes. */
#include "tests/platform/bus/bus_fixture.h"

static void srv_up(void) { fx_reset(); fx_servers[0] = &fx_srv; CHECK(fx_open_as(&fx_srv, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_ENGAGE) == 0); }
static void srv_down(void) { ub_bus_server_close(&fx_srv); fx_servers[0] = 0; }
static struct ub_bus_ref ref_a;
static void h_done(struct ub_bus_call *c) { ub_bus_done(c, 0, 0, 0); }
static uint32_t busy_ms = 100;
static void h_busy(struct ub_bus_call *c) { ub_bus_busy(c, busy_ms); }
static void h_defer(struct ub_bus_call *c) {
 if (!ub_bus_call_op(c)->family) { ub_bus_done(c, 0, 0, 0); return; }
 ub_bus_defer(c, 500, &ref_a);
}
static uint8_t seen_body[16][8]; static uint16_t seen_op[16]; static uint32_t seen_seq[16]; static unsigned seen;
static void h_record(struct ub_bus_call *c) {
 uint16_t len; const uint8_t *b = ub_bus_call_body(c, &len);
 if (seen < 16) { seen_op[seen] = ub_bus_call_op(c)->op; seen_seq[seen] = ub_bus_call_seq(c); memcpy(seen_body[seen], b, len < 8 ? len : 8); seen++; }
 ub_bus_done(c, 0, 0, 0);
}
static int client_fd(struct fx_client *f) { struct ub_bus_watch w[2]; return ub_bus_client_watch(&f->c, w, 2) ? w[0].fd : -1; }
/* the client's connection dies under it: its descriptor now reads EOF */
static void cut(struct fx_client *f) {
 int sv[2], fd = client_fd(f);
 if (fd < 0 || socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv)) { CHECK(0); return; }
 close(sv[1]); dup2(sv[0], fd); close(sv[0]);
}
static int server_conn_fd(void) {
 struct ub_bus_watch w[UB_BUS_WATCH_MAX]; unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
 return n > 1 ? w[1].fd : -1;
}

/* ---- the raw server stand-in ------------------------------------------------------------- */
static int st_l = -1, st_c = -1;
static void stand_open(void) {
 struct sockaddr_un a = {.sun_family = AF_UNIX};
 snprintf(a.sun_path, sizeof a.sun_path, "%s/%s.sock", UB_BUS_RUN_DIR, UB_BUS_SVC_ENGAGE);
 unlink(a.sun_path);
 st_l = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK, 0);
 CHECK(st_l >= 0 && !bind(st_l, (struct sockaddr *)&a, sizeof a) && !listen(st_l, 8));
}
static void stand_close(void) { if (st_c >= 0) close(st_c); if (st_l >= 0) close(st_l); st_c = st_l = -1; }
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
static void stand_send(uint8_t kind, uint8_t disp, uint16_t op, uint32_t seq, int32_t result, uint32_t aux, const void *b, uint16_t len) {
 uint8_t f[UB_BUS_FRAME_MAX]; uint16_t n = ub_bus_frame_put(f, kind, disp, op, seq, result, aux, b, len);
 CHECK(send(st_c, f, n, MSG_NOSIGNAL) == n);
 pump();
}
static void stand_ack(uint32_t last_seq, uint16_t state) {
 struct ub_bus_hdr h; uint8_t b[64];
 CHECK(stand_recv(&h, b) > 0 && h.kind == UB_BUS_K_HELLO);
 struct ub_bus_hello_ack a = {ub_bus_build_id(), 0, state, last_seq, 1};
 ub_bus_hello_ack_put(b, &a);
 stand_send(UB_BUS_K_HELLO_ACK, UB_BUS_D_DONE, 0, 0, 0, 0, b, 16);
}
static void stand_drop_conn(void) { if (st_c >= 0) close(st_c); st_c = -1; pump(); }

/* ---- CM1-CM8, M9 ------------------------------------------------------------------------- */
static void cm_queue(void) {
 struct fx_client f; uint32_t t[10];
 CASE("CM1 eight queued while the link is down; the ninth refused");
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0 && f.link == UB_BUS_LINK_DOWN);
 for (int i = 0; i < 8; i++) CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t[i]) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t[8]) == UB_BUS_E_CAPACITY);
 for (int i = 0; i < 8; i++) CHECK(ub_bus_abandon(&f.c, t[i]) == 0 && fx_cdrain(&f.c) == 1 && fx_last(&f, t[i])->state == UB_BUS_M_ABANDONED);
 CASE("CM2 the same op and key at the tail: coalesced, never sent");
 CHECK(ub_bus_mutate(&f.c, OP_PREVIEW, "\x0a", 1, 7, 0, &t[0]) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_PREVIEW, "\x14", 1, 7, 0, &t[1]) == 0);
 CHECK(fx_cdrain(&f.c) == 1 && fx_last(&f, t[0]) && fx_last(&f, t[0])->state == UB_BUS_M_COALESCED);
 CASE("CM3 key 0 and an ordered edge: nothing merged across COMMIT");
 CHECK(ub_bus_mutate(&f.c, OP_COMMIT, 0, 0, 0, 0, &t[2]) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_PREVIEW, "\x1e", 1, 7, 0, &t[3]) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "a", 1, 0, 0, &t[4]) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "b", 1, 0, 0, &t[5]) == 0);
 srv_up(); handler = h_record; seen = 0;
 advance(250);   /* the back-off: connect, READY, send in order */
 for (int i = 0; i < 10 && seen < 5; i++) advance(0);
 CHECK(seen == 5 && seen_op[0] == OP_PREVIEW && seen_body[0][0] == 0x14 && seen_op[1] == OP_COMMIT && seen_op[2] == OP_PREVIEW &&
       seen_body[2][0] == 0x1e && seen_body[3][0] == 'a' && seen_body[4][0] == 'b');
 CHECK(seen_seq[0] == 1 && seen_seq[4] == 5);
 CASE("CM4 DONE reported, next = seq + 1");
 CHECK(fx_last(&f, t[5]) && fx_last(&f, t[5])->state == UB_BUS_M_DONE && fx_last(&f, t[5])->seq == 5);
 CASE("CM5 REFUSED reported, next = seq + 1");
 CHECK(ub_bus_mutate(&f.c, OP_SETTING_ONLY, 0, 0, 0, 0, &t[6]) == 0); pump();
 CHECK(fx_last(&f, t[6])->state == UB_BUS_M_REFUSED && fx_last(&f, t[6])->result == UB_BUS_E_ROLE && fx_last(&f, t[6])->seq == 6);
 CASE("CM6 BUSY: back to the head, sent again first after aux with the same seq");
 handler = h_busy; busy_ms = 100;
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "1", 1, 0, 0, &t[0]) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "2", 1, 0, 0, &t[1]) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "3", 1, 0, 0, &t[2]) == 0);
 pump();
 CHECK(fx_last(&f, t[0])->state == UB_BUS_M_QUEUED && fx_last(&f, t[0])->result == UB_BUS_E_BUSY && fx_last(&f, t[0])->seq == 7);
 unsigned calls = fx_calls;
 advance(99); CHECK(fx_calls == calls);
 handler = h_record; seen = 0;
 advance(1);
 CHECK(seen == 3 && seen_seq[0] == 7 && seen_body[0][0] == '1' && seen_body[2][0] == '3');
 CASE("CM7 BUSY past give_up: ABANDONED; the next ticket takes the same seq (M9)");
 handler = h_busy; busy_ms = 100;
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "x", 1, 0, 250, &t[3]) == 0);
 pump(); advance(100); advance(100);
 CHECK(fx_last(&f, t[3])->state == UB_BUS_M_QUEUED);
 advance(50);
 CHECK(fx_last(&f, t[3])->state == UB_BUS_M_ABANDONED);
 handler = h_record; seen = 0;
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "y", 1, 0, 0, &t[4]) == 0); pump();
 CHECK(seen == 1 && seen_seq[0] == 10 && fx_last(&f, t[4])->state == UB_BUS_M_DONE);
 CASE("CM8 abandon of an admitted ticket");
 handler = h_defer;
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t[5]) == 0); pump();
 CHECK(fx_last(&f, t[5])->state == UB_BUS_M_DEFERRED && ub_bus_abandon(&f.c, t[5]) == -1 && fx_last(&f, t[5])->state == UB_BUS_M_DEFERRED);
 fx_client_close(&f);
 srv_down();
}

/* the owner queues again while it handles the COALESCED event */
static uint32_t cb_ticket; static int cb_once;
static void requeue(struct fx_client *f, const struct ub_bus_outcome *o) {
 if (o->state == UB_BUS_M_COALESCED && !cb_once++) ub_bus_mutate(&f->c, OP_PREVIEW, "C", 1, 7, 0, &cb_ticket);
}
static void cm_coalesce_reentrant(void) {
 struct fx_client f; uint32_t a, b;
 CASE("CM2 an owner that queues the same key again while handling COALESCED: the newest value is the one sent");
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0 && f.link == UB_BUS_LINK_DOWN);
 fx_mutation_hook = requeue; cb_once = 0;
 CHECK(ub_bus_mutate(&f.c, OP_PREVIEW, "A", 1, 7, 0, &a) == 0 && ub_bus_mutate(&f.c, OP_PREVIEW, "B", 1, 7, 0, &b) == 0);
 CHECK(fx_cdrain(&f.c) == 2);
 fx_mutation_hook = 0;
 CHECK(fx_last(&f, a)->state == UB_BUS_M_COALESCED && fx_last(&f, b) && fx_last(&f, b)->state == UB_BUS_M_COALESCED);
 srv_up(); handler = h_record; seen = 0;
 advance(250);
 CHECK(seen == 1 && seen_body[0][0] == 'C' && fx_last(&f, cb_ticket) && fx_last(&f, cb_ticket)->state == UB_BUS_M_DONE);
 fx_client_close(&f);
 srv_down();
 CASE("CM10 a SENT ticket while the link is down: the deadline is the reconnect, never a past admission timer");
 uint32_t t; struct ub_bus_hdr h; uint8_t body[64];
 stand_open();
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t) == 0 && stand_recv(&h, body) > 0 && h.seq == 1);
 stand_close(); pump();       /* the server is gone with the ticket SENT */
 advance(0); advance(2100);   /* reconnects fail: back-off */
 CHECK(f.link == UB_BUS_LINK_DOWN && ub_bus_client_deadline(&f.c) > bus_clock && fx_count(&f, t, UB_BUS_M_UNKNOWN) == 0);
 fx_client_close(&f);
}

/* ---- CM9, CM12, CM14, CM15: deferred tickets and reconciliation --------------------------- */
static int drop_receipts;
static ssize_t receipt_dropper(int fd, const uint8_t *f, size_t n) {
 (void)fd;
 if (drop_receipts && f[6] == UB_BUS_K_EVENT && ub_bus_get16(f + 8) == UB_BUS_TOPIC_RECEIPT) return (ssize_t)n;   /* "sent" */
 return -2;
}
static unsigned count_frames_kind; static uint8_t count_kind;
static ssize_t frame_counter(int fd, const uint8_t *f, size_t n) {
 (void)fd; (void)n;
 if (f[6] == count_kind) count_frames_kind++;
 return receipt_dropper(fd, f, n);
}
static void cm_deferred(void) {
 struct fx_client f; uint32_t t;
 srv_up(); handler = h_defer;
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0 && f.link == UB_BUS_LINK_READY);
 ub_bus_test.send = frame_counter; count_kind = UB_BUS_K_QUERY; drop_receipts = 1;
 CASE("CM9 receipt variant: deadline, UNKNOWN, one RECEIPT_GET, TERMINAL");
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t) == 0); pump();
 CHECK(fx_last(&f, t)->state == UB_BUS_M_DEFERRED && fx_last(&f, t)->deadline_ms == 500);
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 0, 0) == 1);   /* its event is dropped */
 unsigned calls = fx_calls; count_frames_kind = 0;
 advance(999); CHECK(fx_last(&f, t)->state == UB_BUS_M_DEFERRED);
 advance(1);
 CHECK(fx_count(&f, t, UB_BUS_M_UNKNOWN) == 1 && fx_last(&f, t)->state == UB_BUS_M_TERMINAL && count_frames_kind == 1 && fx_calls == calls);
 CASE("CM9 E_PENDING variant: DEFERRED (overdue), no further query until the event");
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t) == 0); pump();
 count_frames_kind = 0;
 advance(1000);
 CHECK(fx_count(&f, t, UB_BUS_M_UNKNOWN) == 1 && fx_last(&f, t)->state == UB_BUS_M_DEFERRED && fx_last(&f, t)->result == UB_BUS_E_PENDING);
 advance(5000); advance(5000);
 CHECK(count_frames_kind == 1 && fx_last(&f, t)->state == UB_BUS_M_DEFERRED);
 drop_receipts = 0;
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 3, 0) == 1); pump();
 CHECK(fx_last(&f, t)->state == UB_BUS_M_TERMINAL && fx_last(&f, t)->detail == 3 && fx_count(&f, t, UB_BUS_M_TERMINAL) == 1);
 CASE("CM14 a deferred ticket survives a RESUMED link with a later last_seq");
 handler = h_defer;
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t) == 0); pump();
 uint32_t t2, t3, t4;
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t2) == 0 && ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t3) == 0 &&
       ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t4) == 0);
 pump();
 CHECK(fx_last(&f, t4)->state == UB_BUS_M_DONE);
 cut(&f); pump(); advance(0);
 CHECK(f.link == UB_BUS_LINK_READY && f.resumed == 1 && fx_last(&f, t)->state == UB_BUS_M_DEFERRED && fx_count(&f, t, UB_BUS_M_LOST) == 0);
 CASE("CM15 an overdue ticket after a reconnect: RECEIPT_GET again; receipt and answer reported once");
 drop_receipts = 1;
 advance(1000);   /* UNKNOWN, RECEIPT_GET -> E_PENDING: overdue */
 CHECK(fx_last(&f, t)->state == UB_BUS_M_DEFERRED && fx_last(&f, t)->result == UB_BUS_E_PENDING);
 drop_receipts = 0;
 cut(&f); pump();                                   /* down, the server's session DETACHED */
 CHECK(ub_bus_settle(&fx_srv, &ref_a, UB_BUS_O_APPLIED, 0, 9, 0) == 1);
 count_frames_kind = 0;
 advance(0);   /* READY: the receipt sent again arrives in the HELLO_ACK's read turn and settles it,
                * before the client reconciles: no RECEIPT_GET is needed */
 CHECK(count_frames_kind == 0 && fx_count(&f, t, UB_BUS_M_TERMINAL) == 1 && fx_last(&f, t)->detail == 9);
 ub_bus_test.send = 0;
 fx_client_close(&f);
 srv_down();

 CASE("CM9 E_UNKNOWN variant, then CM12 the late receipt");
 stand_open();
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW);
 CHECK(f.link == UB_BUS_LINK_READY);
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t) == 0);
 struct ub_bus_hdr h; uint8_t b[64];
 CHECK(stand_recv(&h, b) > 0 && h.kind == UB_BUS_K_MUTATE && h.seq == 1);
 stand_send(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DEFERRED, OP_SELECT, 1, 0, 500, 0, 0);
 advance(1000);
 CHECK(stand_recv(&h, b) > 0 && h.kind == UB_BUS_K_QUERY && h.op == UB_BUS_OP_RECEIPT_GET && ub_bus_get32(b) == 1);
 CASE("CM9 a malformed reconciliation answer: E_PROTO and asked again, never a false LOST");
 {
  struct ub_bus_receipt other = {2, 1, UB_BUS_O_APPLIED, 0, 0, 0, 0}; uint8_t rb[20]; ub_bus_receipt_put(rb, &other);
  stand_send(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, UB_BUS_OP_RECEIPT_GET, h.seq, 0, 0, rb, 20);   /* another seq's receipt */
  CHECK(f.link == UB_BUS_LINK_DOWN && fx_last(&f, t)->state == UB_BUS_M_UNKNOWN);
  stand_drop_conn(); advance(0);
  stand_ack(1, UB_BUS_SESSION_RESUMED);
  CHECK(stand_recv(&h, b) > 0 && h.kind == UB_BUS_K_QUERY && ub_bus_get32(b) == 1);
  stand_send(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_REFUSED, UB_BUS_OP_RECEIPT_GET, h.seq, UB_BUS_E_PENDING, 0, 0, 0);
  CHECK(f.link == UB_BUS_LINK_DOWN && fx_last(&f, t)->state == UB_BUS_M_UNKNOWN);
  stand_drop_conn(); advance(0);
  stand_ack(1, UB_BUS_SESSION_RESUMED);
  CHECK(stand_recv(&h, b) > 0 && h.kind == UB_BUS_K_QUERY && ub_bus_get32(b) == 1);
 }
 CASE("CM9 E_UNKNOWN variant, then CM12 the late receipt (continued)");
 stand_send(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, UB_BUS_OP_RECEIPT_GET, h.seq, UB_BUS_E_UNKNOWN, 0, 0, 0);
 CHECK(fx_last(&f, t)->state == UB_BUS_M_LOST);
 CHECK(stand_recv(&h, b) == -1);   /* no MUTATE resent */
 struct ub_bus_receipt r = {1, 1, UB_BUS_O_APPLIED, 0, 0, 0, 0}; ub_bus_receipt_put(b, &r);
 stand_send(UB_BUS_K_EVENT, 0, UB_BUS_TOPIC_RECEIPT, 0, 0, 1, b, 20);
 CHECK(fx_last(&f, t)->state == UB_BUS_M_TERMINAL);
 fx_client_close(&f);
 stand_close();
}

/* ---- CM10, CM13, CM16, M15, L2, L3 against the stand-in -------------------------------- */
static void cm_stand(void) {
 struct fx_client f; uint32_t t, t2; struct ub_bus_hdr h; uint8_t b[64];
 stand_open();
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 stand_ack(0, UB_BUS_SESSION_NEW);
 CASE("CM10 no answer for 2000 ms: UNKNOWN(admission) once, nothing else sent; the late answer resolves it");
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "a", 1, 0, 0, &t) == 0 && ub_bus_mutate(&f.c, OP_DONE, "b", 1, 0, 0, &t2) == 0);
 CHECK(stand_recv(&h, b) > 0 && h.seq == 1 && b[0] == 'a');
 advance(1999); CHECK(fx_count(&f, t, UB_BUS_M_UNKNOWN) == 0);
 advance(1); advance(5000);
 CHECK(fx_count(&f, t, UB_BUS_M_UNKNOWN) == 1 && stand_recv(&h, b) == -1);
 stand_send(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, OP_DONE, 1, 0, 0, 0, 0);
 CHECK(fx_last(&f, t)->state == UB_BUS_M_DONE);
 CHECK(stand_recv(&h, b) > 0 && h.seq == 2 && b[0] == 'b');
 CASE("CM10 a link lost while UNKNOWN(admission): the identical frame again");
 advance(2000);
 CHECK(fx_last(&f, t2)->state == UB_BUS_M_UNKNOWN);
 stand_drop_conn(); advance(0);
 stand_ack(1, UB_BUS_SESSION_RESUMED);
 CHECK(stand_recv(&h, b) > 0 && h.seq == 2 && b[0] == 'b');
 advance(2500);   /* the replay unanswered past 2000 ms: the owner was told UNKNOWN once, across both links */
 CHECK(fx_count(&f, t2, UB_BUS_M_UNKNOWN) == 1 && fx_last(&f, t2)->state == UB_BUS_M_UNKNOWN);
 CASE("CM13 the receipt before its own DEFERRED answer: DEFERRED, then TERMINAL, once each");
 stand_send(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, OP_DONE, 2, 0, 0, 0, 0);
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t) == 0);
 CHECK(stand_recv(&h, b) > 0 && h.seq == 3);
 struct ub_bus_receipt r = {3, 1, UB_BUS_O_APPLIED, 0, 0, 5, 0}; ub_bus_receipt_put(b, &r);
 stand_send(UB_BUS_K_EVENT, 0, UB_BUS_TOPIC_RECEIPT, 0, 0, 1, b, 20);
 CHECK(fx_count(&f, t, UB_BUS_M_TERMINAL) == 0);
 stand_send(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DEFERRED, OP_SELECT, 3, 0, 500, 0, 0);
 CHECK(fx_count(&f, t, UB_BUS_M_DEFERRED) == 1 && fx_count(&f, t, UB_BUS_M_TERMINAL) == 1 && fx_last(&f, t)->detail == 5);
 stand_send(UB_BUS_K_EVENT, 0, UB_BUS_TOPIC_RECEIPT, 0, 0, 1, b, 20);   /* again: de-duplicated */
 CHECK(fx_count(&f, t, UB_BUS_M_TERMINAL) == 1);
 CASE("CM16 an answer with another op: E_PROTO, reconnect, the ticket sent again identically");
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "c", 1, 0, 0, &t) == 0);
 CHECK(stand_recv(&h, b) > 0 && h.seq == 4);
 stand_send(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, OP_OFF, 4, 0, 0, 0, 0);
 CHECK(f.link == UB_BUS_LINK_DOWN);
 stand_drop_conn(); advance(0);
 stand_ack(3, UB_BUS_SESSION_RESUMED);
 CHECK(stand_recv(&h, b) > 0 && h.seq == 4 && h.op == OP_DONE && b[0] == 'c');
 CASE("CM16 an answer for no outstanding seq");
 stand_send(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, OP_DONE, 99, 0, 0, 0, 0);
 CHECK(f.link == UB_BUS_LINK_DOWN);
 stand_drop_conn(); advance(0);
 stand_ack(4, UB_BUS_SESSION_RESUMED);   /* 4 was admitted: its stored answer comes back */
 CHECK(stand_recv(&h, b) > 0 && h.seq == 4);
 stand_send(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, OP_DONE, 4, 0, 0, 0, 0);
 CHECK(fx_last(&f, t)->state == UB_BUS_M_DONE);
 CASE("CM16 a query answer with another op: E_PROTO");
 {
  uint32_t tq;
  CHECK(ub_bus_query(&f.c, OP_QUERY, 0, 0, &tq) == 0);
  CHECK(stand_recv(&h, b) > 0 && h.kind == UB_BUS_K_QUERY);
  stand_send(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, OP_PAGED, h.seq, 0, 0, 0, 0);
  CHECK(f.link == UB_BUS_LINK_DOWN);
  stand_drop_conn(); advance(0);
  stand_ack(4, UB_BUS_SESSION_RESUMED);
  CHECK(stand_recv(&h, b) > 0 && h.kind == UB_BUS_K_QUERY && h.seq);   /* asked again */
  stand_send(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, OP_QUERY, h.seq, 0, 0, 0, 0);
 }
 CASE("CM15 an overdue ticket after a reconnect is asked again; the answer and the receipt event make one TERMINAL");
 {
  uint32_t td;
  stand_drop_conn(); advance(0); stand_ack(4, UB_BUS_SESSION_RESUMED);
  CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &td) == 0 && stand_recv(&h, b) > 0 && h.seq == 5);
  stand_send(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DEFERRED, OP_SELECT, 5, 0, 500, 0, 0);
  advance(1000);   /* UNKNOWN: RECEIPT_GET */
  CHECK(stand_recv(&h, b) > 0 && h.kind == UB_BUS_K_QUERY && ub_bus_get32(b) == 5);
  stand_send(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, UB_BUS_OP_RECEIPT_GET, h.seq, UB_BUS_E_PENDING, 0, 0, 0);
  CHECK(fx_last(&f, td)->state == UB_BUS_M_DEFERRED && fx_last(&f, td)->result == UB_BUS_E_PENDING);
  stand_drop_conn(); advance(0); stand_ack(5, UB_BUS_SESSION_RESUMED);
  CHECK(stand_recv(&h, b) > 0 && h.kind == UB_BUS_K_QUERY && ub_bus_get32(b) == 5);   /* asked again */
  struct ub_bus_receipt rr = {5, 1, UB_BUS_O_APPLIED, 0, 0, 6, 0}; uint8_t rb[20]; ub_bus_receipt_put(rb, &rr);
  stand_send(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, UB_BUS_OP_RECEIPT_GET, h.seq, 0, 0, rb, 20);
  stand_send(UB_BUS_K_EVENT, 0, UB_BUS_TOPIC_RECEIPT, 0, 0, 1, rb, 20);
  CHECK(fx_count(&f, td, UB_BUS_M_TERMINAL) == 1 && fx_last(&f, td)->detail == 6);
 }
 CASE("M15 E_SEQ with the server's hw: LOST, the next ticket at hw + 1, one log line");
 stand_drop_conn(); advance(0);
 stand_ack(59, UB_BUS_SESSION_RESUMED);
 unsigned logs = bus_log_count;
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t) == 0);
 CHECK(stand_recv(&h, b) > 0 && h.seq == 60);
 stand_send(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_REFUSED, OP_DONE, 60, UB_BUS_E_SEQ, 57, 0, 0);
 CHECK(fx_last(&f, t)->state == UB_BUS_M_LOST && bus_log_count == logs + 1);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t) == 0);
 CHECK(stand_recv(&h, b) > 0 && h.seq == 58);
 CASE("L2 E_CAPACITY: down, back off");
 stand_drop_conn(); advance(0);
 CHECK(stand_recv(&h, b) > 0 && h.kind == UB_BUS_K_HELLO);
 stand_send(UB_BUS_K_HELLO_ACK, UB_BUS_D_REFUSED, 0, 0, UB_BUS_E_CAPACITY, 0, 0, 0);
 CHECK(f.link == UB_BUS_LINK_DOWN && ub_bus_client_deadline(&f.c) == bus_clock + 250);
 stand_drop_conn();
 CASE("L3 E_BUILD: REFUSED, no further connect");
 advance(250);
 CHECK(stand_recv(&h, b) > 0 && h.kind == UB_BUS_K_HELLO);
 stand_send(UB_BUS_K_HELLO_ACK, UB_BUS_D_REFUSED, 0, 0, UB_BUS_E_BUILD, 0, 0, 0);
 CHECK(f.link == UB_BUS_LINK_REFUSED && fx_last(&f, t)->state == UB_BUS_M_LOST);
 stand_drop_conn();
 advance(10000);
 CHECK(accept4(st_l, 0, 0, SOCK_NONBLOCK) < 0 && ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t) == UB_BUS_E_ROLE);
 fx_client_close(&f);
 stand_close();
}

/* ---- L1: back-off without a server ------------------------------------------------------- */
static void l1(void) {
 struct fx_client f; uint64_t t0 = bus_clock; unsigned attempts = 0; uint64_t at[6];
 CASE("L1 connect attempts at 0, 250, 750, 1750, 3750 ms");
 char path[108]; snprintf(path, sizeof path, "%s/%s.sock", UB_BUS_RUN_DIR, UB_BUS_SVC_ENGAGE); unlink(path);
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 at[attempts++] = bus_clock - t0;
 for (int i = 0; i < 5; i++) {
  uint64_t d = ub_bus_client_deadline(&f.c);
  at[attempts++] = d - t0;
  advance(d - bus_clock);
 }
 CHECK(at[0] == 0 && at[1] == 250 && at[2] == 750 && at[3] == 1750 && at[4] == 3750 && at[5] == 5750);
 fx_client_close(&f);
}

/* ---- M11, M12: the reconnect rule ------------------------------------------------------------ */
static int hold_fd = -1;
static ssize_t holder(int fd, const uint8_t *f, size_t n) { (void)f; (void)n; if (fd == hold_fd) { errno = EAGAIN; return -1; } return -2; }
static void h_none(struct ub_bus_call *c) { (void)c; }
static void m14_client(void) {
 struct fx_client f; uint32_t t;
 CASE("M14 a handler that does not answer: the client reports LOST");
 srv_up(); handler = h_none; bus_defects = 0;
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t) == 0); pump();
 CHECK(fx_last(&f, t)->state == UB_BUS_M_LOST && fx_last(&f, t)->result == UB_BUS_E_UNKNOWN && bus_defects == 1);
 handler = h_done;
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t) == 0); pump();
 CHECK(fx_last(&f, t)->state == UB_BUS_M_DONE && fx_last(&f, t)->seq == 2);
 fx_client_close(&f);
 srv_down();
}
static void m11_m12(void) {
 struct fx_client f; uint32_t t;
 srv_up(); handler = h_defer;
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 CASE("M11 admitted DEFERRED, the connection lost before the answer was read: resent, replayed, handled once");
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t) == 0 && fx_cdrain(&f.c) == 0);   /* sent */
 fx_sdispatch(&fx_srv, server_conn_fd(), POLLIN);      /* admitted and answered; the client reads nothing */
 unsigned calls = fx_calls;
 cut(&f); pump(); advance(0);
 CHECK(f.link == UB_BUS_LINK_READY && f.resumed == 1);
 CHECK(fx_last(&f, t)->state == UB_BUS_M_DEFERRED && fx_last(&f, t)->seq == 1 && fx_calls == calls);
 CASE("M12 held unsent in the library, the connection lost: still QUEUED, sent as last_seq + 1, admitted once");
 handler = h_done;
 hold_fd = client_fd(&f); ub_bus_test.send = holder;
 CHECK(ub_bus_mutate(&f.c, OP_DONE, "m", 1, 0, 0, &t) == 0 && fx_cdrain(&f.c) == 0);   /* staged; the socket is "full" */
 CHECK(fx_last(&f, t) == 0 && fx_calls == calls);
 cut(&f);
 ub_bus_test.send = 0; hold_fd = -1;
 pump(); advance(0);
 CHECK(fx_last(&f, t) && fx_last(&f, t)->state == UB_BUS_M_DONE && fx_last(&f, t)->seq == 2 && fx_calls == calls + 1);
 fx_client_close(&f);
 srv_down();
}

/* ---- CM11: the server process dies; a new incarnation ------------------------------------- */
static int pup[2], pdown[2];
static void h_hold(struct ub_bus_call *c) {
 if (ub_bus_call_op(c)->op == OP_SELECT) { ub_bus_defer(c, 10000, &ref_a); return; }
 bus_signal(pup[1]);
 bus_await(pdown[0]);   /* never answers: killed here */
}
/* the second incarnation: SELECT deferred; DONE settles the pending SELECT, then answers */
static struct ub_bus_ref second_ref;
static void h_second(struct ub_bus_call *c) {
 if (ub_bus_call_op(c)->op == OP_SELECT) { ub_bus_defer(c, 10000, &second_ref); return; }
 ub_bus_settle(&fx_srv, &second_ref, UB_BUS_O_APPLIED, 0, 77, 0);
 ub_bus_done(c, 0, 0, 0);
}
static int server_child(void *arg) {
 bus_child_fds(pup[1], pdown[0]);
 for (unsigned i = 0; i < FX_CLIENTS; i++) fx_clients[i] = 0;
 fx_reset(); handler = arg ? h_second : h_hold;
 if (fx_open_as(&fx_srv, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_ENGAGE)) return 1;
 bus_signal(pup[1]);
 for (;;) {
  struct ub_bus_watch w[UB_BUS_WATCH_MAX]; struct pollfd p[UB_BUS_WATCH_MAX]; unsigned n = ub_bus_server_watch(&fx_srv, w, UB_BUS_WATCH_MAX);
  for (unsigned k = 0; k < n; k++) { p[k].fd = w[k].fd; p[k].events = w[k].events; p[k].revents = 0; }
  if (poll(p, n, -1) > 0) for (unsigned k = 0; k < n; k++) if (p[k].revents) fx_sdispatch(&fx_srv, p[k].fd, p[k].revents);
 }
}
/* blocks on the client until cond holds (10 s: a failure, never a wait for success) */
static int client_wait(struct fx_client *f, int (*cond)(struct fx_client *), uint32_t t) {
 static uint32_t ticket; ticket = t;
 for (int i = 0; i < 64; i++) {
  fx_cdrain(&f->c);   /* what the owner asked for is sent here */
  if (cond(f)) return 0;
  struct pollfd p; struct ub_bus_watch w[2];
  if (!ub_bus_client_watch(&f->c, w, 2)) return -1;
  p.fd = w[0].fd; p.events = w[0].events; p.revents = 0;
  if (poll(&p, 1, 10000) <= 0) return -1;
  fx_cdispatch(&f->c, p.fd, p.revents);
 }
 (void)ticket;
 return -1;
}
static uint32_t wt;
static int is_deferred(struct fx_client *f) { return fx_last(f, wt) && fx_last(f, wt)->state == UB_BUS_M_DEFERRED; }
static int is_down(struct fx_client *f) { return f->link == UB_BUS_LINK_DOWN; }
static int is_done(struct fx_client *f) { return fx_last(f, wt) && fx_last(f, wt)->state == UB_BUS_M_DONE; }
static void cm11(void) {
 struct fx_client f; uint32_t t1, t2;
 CASE("CM11 the server killed with one ticket SENT and one DEFERRED; a new server incarnation");
 fx_servers[0] = 0;
 CHECK(pipe(pup) == 0 && pipe(pdown) == 0);
 pid_t s1 = bus_fork(server_child, 0);
 bus_write_engage_lock(s1);   /* the server child is engage now */
 CHECK(bus_await(pup[0]) == 0);
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 fx_unregister(&f.c);   /* driven by client_wait, which blocks */
 struct ub_bus_watch w[2]; struct pollfd p;
 ub_bus_client_watch(&f.c, w, 2); p.fd = w[0].fd; p.events = POLLIN; p.revents = 0;
 if (poll(&p, 1, 10000) > 0) fx_cdispatch(&f.c, p.fd, p.revents);
 CHECK(f.link == UB_BUS_LINK_READY);
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t1) == 0);
 wt = t1; CHECK(client_wait(&f, is_deferred, t1) == 0);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t2) == 0 && fx_cdrain(&f.c) == 0);   /* sent */
 CHECK(bus_await(pup[0]) == 0);   /* the server holds t2's answer */
 kill(s1, SIGKILL); CHECK(bus_wait(s1) == 128 + SIGKILL);
 CHECK(client_wait(&f, is_down, 0) == 0);
 pid_t s2 = bus_fork(server_child, (void *)1);
 bus_write_engage_lock(s2);
 CHECK(bus_await(pup[0]) == 0);
 fx_ctick(&f.c);
 ub_bus_client_watch(&f.c, w, 2); p.fd = w[0].fd; p.events = POLLIN; p.revents = 0;
 if (poll(&p, 1, 10000) > 0) fx_cdispatch(&f.c, p.fd, p.revents);
 CHECK(f.link == UB_BUS_LINK_READY && f.resumed == 0);
 CHECK(fx_last(&f, t1)->state == UB_BUS_M_LOST && fx_last(&f, t2)->state == UB_BUS_M_LOST);
 CASE("CM11 the new incarnation numbers from 1 again: its receipt never reaches an old ticket");
 uint32_t t3, t4;
 CHECK(ub_bus_mutate(&f.c, OP_SELECT, 0, 0, 0, 0, &t3) == 0);
 wt = t3; CHECK(client_wait(&f, is_deferred, t3) == 0 && fx_last(&f, t3)->seq == 1);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, 0, 0, 0, 0, &t4) == 0);
 wt = t4; CHECK(client_wait(&f, is_done, t4) == 0);
 CHECK(fx_last(&f, t3)->state == UB_BUS_M_TERMINAL && fx_last(&f, t3)->detail == 77 && fx_count(&f, t1, UB_BUS_M_TERMINAL) == 0);
 ub_bus_client_close(&f.c);
 kill(s2, SIGKILL); bus_wait(s2);
 bus_write_engage_lock(getpid());
 close(pup[0]); close(pup[1]); close(pdown[0]); close(pdown[1]);
}

/* ---- L4, P1-P3: queries ---------------------------------------------------------------------- */
static uint32_t paged_rev = 1; static int rev_moves; static unsigned changed_answers, busy_queries;
static void h_query(struct ub_bus_call *c) {
 uint16_t len; const uint8_t *b = ub_bus_call_body(c, &len);
 if (ub_bus_call_op(c)->op != OP_PAGED) {   /* OP_QUERY, OP_PAGED2: the body back */
  if (busy_queries) { busy_queries--; ub_bus_busy(c, 300); return; }
  ub_bus_answer(c, 0, 0, b, len); return;
 }
 uint32_t cursor = ub_bus_get32(b), rev = ub_bus_get32(b + 4);
 if (cursor && rev != paged_rev) { changed_answers++; ub_bus_answer(c, UB_BUS_E_CHANGED, 0, 0, 0); return; }
 uint8_t out[12 + 4]; struct ub_bus_page p = {paged_rev, cursor < 2 ? cursor + 1 : 0, 1, 4};
 ub_bus_page_put(out, &p); ub_bus_put32(out + 12, cursor);
 ub_bus_answer(c, 0, 0, out, sizeof out);
 if (rev_moves) paged_rev++;
}
static int interleave;   /* 1: walks of two other paged ops begin between the pages; 2: of eight */
static int walk(struct fx_client *f, unsigned *pages) {
 uint8_t req[8]; uint32_t t; struct ub_bus_page p; uint32_t cursor = 0, rev = 0;
 *pages = 0; f->nquery = 0;
 for (int i = 0; i < 12; i++) {
  if (interleave == 1 && cursor) {
   static const uint8_t zero[8]; uint32_t x;
   if (ub_bus_query(&f->c, OP_QUERY, zero, 8, &x) || ub_bus_query(&f->c, OP_PAGED2, zero, 8, &x)) return -103;
   pump(); f->nquery = 0;
  }
  if (interleave == 2 && cursor) {   /* eight other ops (unknown to the server: E_OP answers) */
   static const uint8_t zero[8]; uint32_t x;
   for (uint16_t k = 0; k < 8; k++) { if (ub_bus_query(&f->c, (uint16_t)(0x0140 + k), zero, 8, &x)) return -104; pump(); }
   f->nquery = 0;
  }
  ub_bus_page_req_put(req, cursor, rev);
  if (ub_bus_query(&f->c, OP_PAGED, req, 8, &t)) return -100;
  pump();
  if (!f->nquery || f->query[f->nquery - 1].ticket != t) return -101;
  int32_t res = f->query[f->nquery - 1].result;
  if (res < 0) return res;
  ub_bus_page_get(f->query[f->nquery - 1].body, &p);
  if (p.rev != rev) *pages = 0;   /* a new walk (the library restarted it at 0) */
  (*pages)++;
  rev = p.rev;
  if (!p.next_cursor) return 0;
  cursor = p.next_cursor;
 }
 return -102;
}
static void queries(void) {
 struct fx_client f; uint32_t t1, t2; unsigned pages;
 srv_up(); handler = h_query;
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 CASE("P1 a three-page walk");
 rev_moves = 0;
 CHECK(walk(&f, &pages) == 0 && pages == 3);
 CASE("P2 the revision moves after page 1: restarted at 0, completed");
 rev_moves = 1; changed_answers = 0;
 int rc = walk(&f, &pages);
 rev_moves = 0;
 CHECK(rc == UB_BUS_E_CHANGED && changed_answers == 4);   /* P3: moving on every page, reported after 3 restarts */
 paged_rev = 10; rev_moves = 0;
 void h_query_once(struct ub_bus_call *c);
 handler = h_query_once;
 CHECK(walk(&f, &pages) == 0 && pages == 3);
 CASE("P3 walks of two other ops begun between the pages: the first walk keeps its restart budget");
 rev_moves = 1; changed_answers = 0; interleave = 1;
 rc = walk(&f, &pages);
 rev_moves = 0; interleave = 0;
 CHECK(rc == UB_BUS_E_CHANGED && changed_answers == 4);
 CASE("P3 walks of eight other ops begun between the pages: the first walk's slot is stable, its budget kept");
 rev_moves = 1; changed_answers = 0; interleave = 2;
 rc = walk(&f, &pages);
 rev_moves = 0; interleave = 0;
 CHECK(rc == UB_BUS_E_CHANGED && changed_answers == 4);
 CASE("query BUSY: asked again only after the hint");
 {
  uint32_t tq; unsigned calls = fx_calls; busy_queries = 1; f.nquery = 0;
  CHECK(ub_bus_query(&f.c, OP_QUERY, "b", 1, &tq) == 0); pump();
  CHECK(fx_calls == calls + 1 && f.nquery == 0);
  advance(299); CHECK(fx_calls == calls + 1);
  advance(1); CHECK(fx_calls == calls + 2 && f.nquery == 1 && f.query[0].ticket == tq);
 }
 CASE("L4 two queries outstanding across a lost link: both asked again, answered once each");
 handler = h_query;
 CHECK(ub_bus_query(&f.c, OP_QUERY, "one", 3, &t1) == 0 && ub_bus_query(&f.c, OP_QUERY, "two", 3, &t2) == 0);
 uint32_t t3; CHECK(ub_bus_query(&f.c, OP_QUERY, "x", 1, &t3) == UB_BUS_E_CAPACITY);
 f.nquery = 0;
 cut(&f);
 pump(); advance(0);
 unsigned a1 = 0, a2 = 0;
 for (unsigned i = 0; i < f.nquery; i++) { a1 += f.query[i].ticket == t1; a2 += f.query[i].ticket == t2; }
 CHECK(f.link == UB_BUS_LINK_READY && a1 == 1 && a2 == 1);
 fx_client_close(&f);
 srv_down();
}
static int p2_pages;
void h_query_once(struct ub_bus_call *c) {
 uint16_t len; const uint8_t *b = ub_bus_call_body(c, &len);
 /* the revision moves once, after the first page */
 h_query(c);
 if (ub_bus_get32(b) == 0 && !p2_pages++) paged_rev++;
}

int main(void) {
 bus_test_setup();
 fx_servers[0] = 0;
 cm_queue();
 cm_deferred();
 cm_stand();
 cm_coalesce_reentrant();
 m14_client();
 l1();
 m11_m12();
 cm11();
 queries();
 return bus_test_end("bus_client_test", "CM1-CM16, L1-L4, P1-P3, M9 M11 M12 M15: queue and coalescing, BUSY and give-up, receipts, reconciliation, "
                     "reconnect continuity, E_SEQ resync, protocol errors, back-off, refusal, paged walks");
}
