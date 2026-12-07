/* The bus client (bus.h): one link to one server, the feature's mutation tickets and queries,
 * all in the caller's struct ub_bus_client.
 *
 * Link phases: DOWN -> (connect, authenticate the server, HELLO) HELLO -> READY. A HELLO_ACK
 * that refuses the build, version or role is final for this incarnation (REFUSED); capacity,
 * EOF, a read error or no ACK within 1000 ms end the connection with back-off 250, 500,
 * 1000, 2000 ms.
 *
 * Write health is a separate bit (wr_dead), never a phase. A fatal send, POLLHUP or POLLERR
 * set it: nothing is written any more, the staged frame is dropped, and every record the
 * server wrote is still read and processed under the phase's own rules (a HELLO_ACK still
 * commits the incarnation, a receipt still finishes its ticket) until EOF, a read error, or
 * 1000 ms without a record read (wr_dead_due, never past hello_due).
 *
 * Two choke points keep evidence from being lost at teardown:
 *  - one close path: conn_drop() is the only place a connection's descriptor is closed
 *    (ub_bus_client_close aside). A deadline (hello_due, wr_dead_due) never closes directly:
 *    expire() gives the connection a read turn through the ordinary receive path first, and
 *    only a turn that finds nothing closes it; a record read defers the expiry.
 *  - one retire path: every ticket or watched op that ends without a fresh answer of its own
 *    (a server replacement, a terminal refusal, a sequence gap, give-up, abandon, coalescing)
 *    ends in retire(), which consults the evidence held for it first: a buffered receipt of
 *    its number makes it TERMINAL (without a DEFERRED event when its admission answer never
 *    came); only without evidence does it end LOST, ABANDONED or COALESCED.
 *
 * Transmit: one staged frame (tx_kind). A frame is committed only when the kernel takes it:
 * a new MUTATE becomes SENT and starts its 2000 ms timer then, a replay clears its unsent
 * mark then, a query becomes SENT then. EAGAIN keeps the frame staged for POLLOUT; a staged
 * new MUTATE whose ticket is abandoned, coalesced, given up or loses its connection is simply
 * dropped (SOCK_SEQPACKET sends a record whole or not at all) and stays QUEUED.
 *
 * Mutations, stop-and-wait: at most one unresolved admission (SENT, or UNKNOWN after 2000 ms
 * on a READY link without an answer); later intents wait QUEUED (8 at most), and a newer
 * value for the same nonzero (op, key) replaces the queue's tail only. The number of the next
 * MUTATE is the session's: an answer advances it (BUSY does not; E_SEQ resynchronises it to
 * the server's hw + 1). After a reconnect to the same server incarnation, the unresolved
 * frame is sent again byte for byte only when the server's last_seq says it is the next or
 * the last admitted number; any other gap makes it LOST. A new server incarnation makes every
 * unfinished ticket LOST and clears everything that belonged to the old one. Nothing admitted
 * is ever sent again as a new op: a deferred op past its deadline is reconciled by
 * RECEIPT_GET (one lookup per watched number at most), never retried.
 *
 * Events are pulled (ub_bus_client_next), one per call. dispatch and tick only arm work (dispatch
 * also enters wr_dead on a hang-up). A
 * transition commits its state first and leaves its events without a body in a ring that
 * next() empties before it reads, ticks or sends anything else; an event with a body (DONE, a
 * query answer, a topic event) is returned straight from the frame just read, its body
 * borrowed until the next client call. The ring holds 64; an API call that adds an event
 * needs fewer than 32 waiting (else UB_BUS_E_CAPACITY, nothing changed), and a transition
 * runs only on an empty ring and adds at most 27 (a terminal refusal: 8 tickets, 16 watched,
 * 2 queries, the link).
 *
 * State scopes: the descriptor, write health, the staged frame, the session minor and the
 * sent marks of queries belong to a connection; the server identity, next_seq, the unresolved
 * ticket's number, the watch table, the early receipt, internal queries, BUSY retry hints and
 * walk budgets to a server incarnation; queued intents, query requests, ticket ids and the walk
 * slots (one per paged op, kept) to the client.
 */
#include "platform/bus/sys.h"
#include "platform/bus/frame.h"

#define C_QUEUE UB_BUS_CLIENT_QUEUE
#define C_WATCH 16u
#define C_RING 64u
#define C_RING_API 32u            /* an API call that adds an event needs fewer waiting */
#define C_RX_BUDGET 8u
#define C_HELLO_MS 1000u
#define C_WR_DEAD_MS 1000u
#define C_UNKNOWN_MS 2000u
#define C_RECONCILE_MS 500u
#define C_WALK_RESTARTS 3u
#define C_WALKS 8u                /* paged ops with a restart budget (a slot each, kept) */

enum { L_DOWN = 0, L_READY = 1, L_REFUSED = 2, L_HELLO = 3 };
enum { T_FREE, T_QUEUED, T_SENT, T_UNKNOWN };
struct c_ticket {
 uint32_t id, seq, key;
 uint16_t op, len;
 uint8_t state, unsent;   /* unsent: the frame of this seq must go (again) when READY */
 uint64_t give_up_at, retry_at, sent_at;
 uint8_t body[UB_BUS_MUTATE_BODY_MAX];
};
enum { W_FREE, W_DEFERRED, W_UNKNOWN, W_OVERDUE, W_LOST, W_TERMINAL };
struct c_watch { uint32_t ticket, seq, age; uint16_t op; uint8_t state, need_query; uint64_t due; };
enum { Q_FREE, Q_WAIT, Q_SENT };
struct c_query {
 uint64_t retry_at;   /* after a BUSY answer: not asked again before */
 uint32_t ticket, qid, watch_seq;
 uint16_t op, len;
 uint8_t state, internal, restarted;
 uint8_t body[UB_BUS_QUERY_BODY_MAX];
};
enum { TX_NONE, TX_HELLO, TX_QUERY, TX_MUTATE_NEW, TX_MUTATE_REPLAY };
enum { N_MUT = 1, N_QUERY = 2, N_LINK = 3 };
struct c_note {
 uint32_t ticket, seq, deadline;
 int32_t result, detail, value;
 uint16_t op;
 uint8_t kind, state, outcome, link, resumed;
 struct ub_bus_peer server;
};
struct __attribute__((may_alias)) c_client {
 struct ub_bus_client_cfg cfg;
 UB_BUS_OWNER_T owner;
 int fd;
 uint8_t link, wr_dead, backoff, have_server, early_valid;
 uint8_t nval, tick_armed, tx_armed, rx_budget, tx_kind;
 uint8_t expire;   /* a deadline passed: the read turn under way decides (empty: close) */
 uint16_t minor;   /* the session's minor: no frame may carry a higher one */
 uint16_t tx_len;
 uint32_t tx_id;   /* the ticket id (MUTATE) or query id (QUERY) of the staged frame */
 uint32_t next_seq, next_ticket, next_qid, watch_gen, watch_sig, age;
 uint64_t next_connect, hello_due, wr_dead_due;
 struct ub_bus_peer server, connecting;   /* the last READY server; the one authenticated now */
 struct ub_bus_receipt early;
 unsigned nq;                      /* tickets in q[], q[0] the head */
 struct c_ticket q[C_QUEUE];
 struct c_watch w[C_WATCH];
 struct c_query qs[UB_BUS_QUERIES_MAX];
 struct { uint16_t op; uint8_t restarts; } walk[C_WALKS];   /* a stable slot per paged op */
 unsigned ring_head, ring_count;
 struct c_note ring[C_RING];
 uint8_t tx[UB_BUS_HDR_BYTES + UB_BUS_MUTATE_BODY_MAX];
 uint8_t rx[UB_BUS_FRAME_MAX];
};
_Static_assert(sizeof(struct c_client) <= sizeof(struct ub_bus_client), "client storage (24 KiB)");
_Static_assert(_Alignof(struct c_client) <= _Alignof(struct ub_bus_client), "client storage alignment");
_Static_assert((C_RING & (C_RING - 1u)) == 0, "the ring index wraps by mask");

static struct c_client *C(struct ub_bus_client *p) { return (struct c_client *)(void *)p->opaque; }
static const struct c_client *CC(const struct ub_bus_client *p) { return (const struct c_client *)(const void *)p->opaque; }
static uint64_t now_ms(struct c_client *c) { return c->cfg.now ? c->cfg.now(c->cfg.now_ctx) : ub_bus_mono_ms(); }

/* ---- the event ring ------------------------------------------------------------------------ */
static struct c_note *note_add(struct c_client *c, uint8_t kind) {
 struct c_note *n;
 if (c->ring_count >= C_RING) {   /* cannot happen: see the bound in the header comment */
#ifdef UB_HOST_TEST
  if (ub_bus_test.defect) ub_bus_test.defect("client event ring full");
#endif
  return 0;
 }
 n = &c->ring[(c->ring_head + c->ring_count++) & (C_RING - 1u)];
 memset(n, 0, sizeof *n);
 n->kind = kind;
 return n;
}
static void note_mut(struct c_client *c, uint32_t ticket, uint32_t seq, uint16_t op, uint8_t state, uint8_t outcome,
                     int32_t result, int32_t detail, int32_t value, uint32_t deadline) {
 struct c_note *n = note_add(c, N_MUT);
 if (!n) return;
 n->ticket = ticket; n->seq = seq; n->op = op; n->state = state; n->outcome = outcome;
 n->result = result; n->detail = detail; n->value = value; n->deadline = deadline;
}
static void note_t(struct c_client *c, const struct c_ticket *t, uint8_t state, int32_t result, uint32_t deadline) {
 note_mut(c, t->id, t->seq, t->op, state, 0, result, 0, 0, deadline);
}
static void note_receipt(struct c_client *c, const struct c_watch *w, const struct ub_bus_receipt *r) {
 note_mut(c, w->ticket, w->seq, w->op, UB_BUS_M_TERMINAL, r->outcome, r->result, r->detail, r->value, 0);
}
/* The one retire path (see the header): a ticket or watched op ends without a fresh answer of
 * its own. Evidence first: the buffered receipt of its number makes it TERMINAL; only without
 * evidence does it end as `state` (LOST, ABANDONED or COALESCED) with `result`. */
static void retire(struct c_client *c, uint32_t ticket, uint32_t seq, uint16_t op, uint8_t state, int32_t result) {
 if (seq && c->early_valid && c->early.seq == seq) {
  c->early_valid = 0;
  note_mut(c, ticket, seq, op, UB_BUS_M_TERMINAL, c->early.outcome, c->early.result, c->early.detail, c->early.value, 0);
  return;
 }
 note_mut(c, ticket, seq, op, state, 0, result, 0, 0, 0);
}
static void retire_t(struct c_client *c, const struct c_ticket *t, uint8_t state, int32_t result) {
 retire(c, t->id, t->state == T_SENT || t->state == T_UNKNOWN ? t->seq : 0u, t->op, state, result);
}
static void note_query(struct c_client *c, uint32_t ticket, int32_t result) {
 struct c_note *n = note_add(c, N_QUERY);
 if (n) { n->ticket = ticket; n->result = result; }
}
static void note_link(struct c_client *c, uint8_t link, int resumed) {
 struct c_note *n = note_add(c, N_LINK);
 if (n) { n->link = link; n->resumed = (uint8_t)resumed; if (link == UB_BUS_LINK_READY) n->server = c->server; }
}
static void note_pop(struct c_client *c, struct ub_bus_client_event *ev) {
 struct c_note n = c->ring[c->ring_head];
 c->ring_head = (c->ring_head + 1u) & (C_RING - 1u);
 c->ring_count--;
 memset(ev, 0, sizeof *ev);
 if (n.kind == N_MUT) {
  ev->kind = UB_BUS_CEV_MUTATION;
  ev->u.mut.ticket = n.ticket; ev->u.mut.seq = n.seq; ev->u.mut.op = n.op; ev->u.mut.state = n.state;
  ev->u.mut.outcome = n.outcome; ev->u.mut.result = n.result; ev->u.mut.detail = n.detail; ev->u.mut.value = n.value;
  ev->u.mut.deadline_ms = n.deadline; ev->u.mut.body = (const uint8_t *)""; ev->u.mut.body_len = 0;
 } else if (n.kind == N_QUERY) {
  ev->kind = UB_BUS_CEV_QUERY;
  ev->u.query.ticket = n.ticket; ev->u.query.result = n.result; ev->u.query.body = (const uint8_t *)"";
 } else {
  ev->kind = UB_BUS_CEV_LINK;
  ev->u.link.state = n.link; ev->u.link.resumed = n.resumed; ev->u.link.server = n.server;
 }
}

/* ---- the queue and the watch table ------------------------------------------------------- */
static void q_remove(struct c_client *c, unsigned i) {
 if (i >= c->nq) return;
 memmove(&c->q[i], &c->q[i + 1u], (c->nq - i - 1u) * sizeof c->q[0]);
 c->nq--;
 c->q[c->nq].state = T_FREE;
}
static struct c_ticket *unresolved(struct c_client *c) {   /* always the head */
 return c->nq && (c->q[0].state == T_SENT || c->q[0].state == T_UNKNOWN) ? &c->q[0] : 0;
}
static struct c_watch *w_find(struct c_client *c, uint32_t seq) {
 for (unsigned i = 0; i < C_WATCH; i++) if (c->w[i].state != W_FREE && c->w[i].seq == seq) return &c->w[i];
 return 0;
}
static struct c_watch *w_add(struct c_client *c) {
 struct c_watch *best = 0;
 for (unsigned i = 0; i < C_WATCH; i++) if (c->w[i].state == W_FREE) { best = &c->w[i]; break; }
 /* full: the oldest finished entry (TERMINAL, then LOST) gives way; a live one never does */
 for (unsigned pass = 0; !best && pass < 2u; pass++)
  for (unsigned i = 0; i < C_WATCH; i++) {
   uint8_t want = pass ? W_LOST : W_TERMINAL;
   if (c->w[i].state == want && (!best || c->w[i].age < best->age)) best = &c->w[i];
  }
 if (best) { memset(best, 0, sizeof *best); best->age = ++c->age; }
 return best;
}
static int w_open(const struct c_watch *w) { return w->state == W_DEFERRED || w->state == W_UNKNOWN || w->state == W_OVERDUE; }

/* the staged frame, dropped: nothing of it reached the server */
static void tx_drop(struct c_client *c) { c->tx_kind = TX_NONE; c->tx_len = 0; }
static void tx_drop_ticket(struct c_client *c, uint32_t id) {
 if ((c->tx_kind == TX_MUTATE_NEW || c->tx_kind == TX_MUTATE_REPLAY) && c->tx_id == id) tx_drop(c);
}
/* the internal lookup of a watched number, no longer needed: an unsent one goes; one already
 * sent keeps its slot until its answer or the connection's end (the answer is then ignored) */
static void lookup_cancel(struct c_client *c, uint32_t seq) {
 for (unsigned i = 0; i < UB_BUS_QUERIES_MAX; i++) {
  struct c_query *q = &c->qs[i];
  if (!q->internal || q->state != Q_WAIT || q->watch_seq != seq) continue;
  if (c->tx_kind == TX_QUERY && c->tx_id == q->qid) tx_drop(c);
  q->state = Q_FREE;
 }
}
/* an internal lookup whose watched op is still open; any other is finished */
static int lookup_needed(struct c_client *c, const struct c_query *q) {
 struct c_watch *w = w_find(c, q->watch_seq);
 return w && (w->state == W_UNKNOWN || w->state == W_OVERDUE);
}
/* a sent query whose connection ended: asked again, unless it is a finished lookup */
static void query_unsent(struct c_client *c, struct c_query *q) {
 q->state = q->internal && !lookup_needed(c, q) ? Q_FREE : Q_WAIT;
}
/* everything that belonged to a server incarnation: its unfinished ops retired first (with
 * the evidence held for them), then the state goes */
static void incarnation_end(struct c_client *c) {
 struct c_ticket *u = unresolved(c);
 if (u) { struct c_ticket t = *u; q_remove(c, 0); retire_t(c, &t, UB_BUS_M_LOST, 0); }
 for (unsigned i = 0; i < C_WATCH; i++)
  if (w_open(&c->w[i])) retire(c, c->w[i].ticket, c->w[i].seq, c->w[i].op, UB_BUS_M_LOST, 0);
 memset(c->w, 0, sizeof c->w);
 c->early_valid = 0;
 for (unsigned i = 0; i < UB_BUS_QUERIES_MAX; i++) {
  if (c->qs[i].internal) c->qs[i].state = Q_FREE;
  c->qs[i].retry_at = 0;
  if (c->qs[i].state == Q_SENT) c->qs[i].state = Q_WAIT;
 }
 for (unsigned i = 0; i < c->nq; i++) c->q[i].retry_at = 0;
 for (unsigned i = 0; i < C_WALKS; i++) c->walk[i].restarts = 0;   /* the slots stay */
}

/* ---- the connection ------------------------------------------------------------------------ */
static const uint32_t backoff_ms[4] = {250, 500, 1000, 2000};
/* the one close path: the descriptor and everything of its connection */
static void conn_drop(struct c_client *c) {
 if (c->fd >= 0) close(c->fd);
 c->fd = -1;
 c->wr_dead = 0; c->nval = 0; c->rx_budget = 0; c->tx_armed = 0; c->expire = 0;
 tx_drop(c);
}
/* a deadline passed on a readable connection: a read turn first (next() closes it only when
 * the turn finds nothing) */
static void expire(struct c_client *c) { c->expire = 1; c->rx_budget = C_RX_BUDGET; }
/* -> DOWN: a READY link reconnects at once (one DOWN event), any other backs off */
static void conn_closed(struct c_client *c) {
 int was_ready = c->link == L_READY;
 struct c_ticket *u = unresolved(c);
 conn_drop(c);
 c->link = L_DOWN;
 for (unsigned i = 0; i < UB_BUS_QUERIES_MAX; i++) if (c->qs[i].state == Q_SENT) query_unsent(c, &c->qs[i]);
 if (u) u->unsent = 0;   /* decided by the next HELLO_ACK */
 if (was_ready) { c->next_connect = now_ms(c); note_link(c, UB_BUS_LINK_DOWN, 0); }
 else { c->next_connect = now_ms(c) + backoff_ms[c->backoff]; if (c->backoff < 3u) c->backoff++; }
}
/* nothing is written any more; what the server wrote is still read, for at most 1000 ms
 * without a record (and never past the HELLO deadline) */
static void wr_dead_enter(struct c_client *c) {
 c->wr_dead = 1; c->tx_armed = 0;
 tx_drop(c);
 c->wr_dead_due = now_ms(c) + C_WR_DEAD_MS;
 if (c->link == L_HELLO && c->wr_dead_due > c->hello_due) c->wr_dead_due = c->hello_due;
}
static void link_refused(struct c_client *c, int32_t why) {
 ub_bus_log("link to %u refused (%d): no retry in this incarnation", c->cfg.server_role, (uint32_t)why, 0);
 unsigned first = unresolved(c) ? 1u : 0u;
 for (unsigned i = first; i < c->nq; i++) { retire_t(c, &c->q[i], UB_BUS_M_ABANDONED, why); c->q[i].state = T_FREE; }
 c->nq = first;   /* never admitted: abandoned, in queue order */
 incarnation_end(c);
 for (unsigned i = 0; i < UB_BUS_QUERIES_MAX; i++)   /* every accepted query completes once */
  if (c->qs[i].state != Q_FREE) { note_query(c, c->qs[i].ticket, why); c->qs[i].state = Q_FREE; }
 conn_drop(c);
 c->link = L_REFUSED;
 note_link(c, UB_BUS_LINK_REFUSED, 0);
}

/* ---- transmit: commit only on the kernel's acceptance -------------------------------------- */
static struct c_query *query_by_qid(struct c_client *c, uint32_t qid) {
 for (unsigned i = 0; i < UB_BUS_QUERIES_MAX; i++) if (c->qs[i].state != Q_FREE && c->qs[i].qid == qid) return &c->qs[i];
 return 0;
}
/* 1 sent (or nothing staged), 0 kept for POLLOUT, -1 failed (write health is gone) */
static int tx_flush(struct c_client *c) {
 ssize_t r;
 if (!c->tx_len) return 1;
 r = ub_bus_send_frame(c->fd, c->tx, c->tx_len);
 if (!r) return 0;
 if (r < 0) { wr_dead_enter(c); return -1; }
 uint64_t now = now_ms(c);
 struct c_ticket *t = c->nq && c->q[0].id == c->tx_id ? &c->q[0] : 0;
 struct c_query *q;
 switch (c->tx_kind) {
 case TX_MUTATE_NEW:
  if (t && t->state == T_QUEUED) { t->seq = c->next_seq; t->state = T_SENT; t->sent_at = now; t->unsent = 0; }
  break;
 case TX_MUTATE_REPLAY:
  if (t) { t->unsent = 0; t->sent_at = now; }
  break;
 case TX_QUERY:
  if ((q = query_by_qid(c, c->tx_id)) && q->state == Q_WAIT) q->state = Q_SENT;
  break;
 default:
  break;
 }
 tx_drop(c);
 return 1;
}
static int tx_stage(struct c_client *c, uint8_t kind, uint32_t id, uint16_t n) {
 c->tx_kind = kind; c->tx_id = id; c->tx_len = n;
 return tx_flush(c);
}

static void try_connect(struct c_client *c) {
 struct sockaddr_un a; struct ub_bus_hello h; uint8_t b[16]; struct ub_bus_peer peer;
 memset(&a, 0, sizeof a); a.sun_family = AF_UNIX;
 c->link = L_HELLO;   /* a failure below is conn_closed's back-off */
 if (ub_bus_run_path(a.sun_path, c->cfg.service, ".sock")) { conn_closed(c); return; }
 c->fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
 if (c->fd < 0 || connect(c->fd, (const struct sockaddr *)&a, sizeof a)) { conn_closed(c); return; }
 /* authenticate the server before the first byte */
 if (!(ub_bus_peer_roles(c->fd, &peer) & UB_BUS_ROLE_BIT(c->cfg.server_role))) { conn_closed(c); return; }
 peer.role = c->cfg.server_role;
 h.role = c->cfg.role; h.build_id = ub_bus_build_id(); h.minor_max = UB_BUS_MINOR; h.flags = 0; h.topics = c->cfg.topics | 1u;
#ifdef UB_HOST_TEST
 if (ub_bus_test.client_build_id) h.build_id = ub_bus_test.client_build_id;
#endif
 ub_bus_hello_put(b, &h);
 c->hello_due = now_ms(c) + C_HELLO_MS;
 c->connecting = peer;
 tx_stage(c, TX_HELLO, 0, ub_bus_frame_put(c->tx, UB_BUS_K_HELLO, 0, 0, 0, 0, 0, b, 16));
}

/* ---- HELLO_ACK: the incarnation decision ------------------------------------------------- */
static void hello_ack(struct c_client *c, const struct ub_bus_hdr *h, const uint8_t *body) {
 struct ub_bus_hello_ack ack; struct c_ticket *u; int resumed;
 if (h->kind != UB_BUS_K_HELLO_ACK) { conn_closed(c); return; }
 if (h->disp == UB_BUS_D_REFUSED) {
  if (h->result == UB_BUS_E_BUILD || h->result == UB_BUS_E_VERSION || h->result == UB_BUS_E_ROLE) link_refused(c, h->result);
  else conn_closed(c);   /* E_CAPACITY: down, back off */
  return;
 }
 if (ub_bus_hello_ack_get(body, &ack) || ack.session_minor > UB_BUS_MINOR || h->minor > ack.session_minor) { conn_closed(c); return; }
 if (ack.build_id != ub_bus_build_id()) { link_refused(c, UB_BUS_E_BUILD); return; }
 resumed = c->have_server && c->server.pid == c->connecting.pid && c->server.birth == c->connecting.birth;
 if (!resumed) {
  incarnation_end(c);   /* LOST events queued; the old incarnation's state cleared */
  c->next_seq = ack.last_seq + 1u;
 } else if ((u = unresolved(c))) {
  if (ack.last_seq + 1u == u->seq || ack.last_seq == u->seq) {
   /* the same frame, byte for byte: admitted now, or the stored answer replayed; SENT or
    * UNKNOWN stays as the owner was told */
   u->unsent = 1;
   c->next_seq = u->seq;
  } else {
   struct c_ticket t = *u;
   q_remove(c, 0);
   c->next_seq = ack.last_seq + 1u;
   retire_t(c, &t, UB_BUS_M_LOST, UB_BUS_E_SEQ);
   c->early_valid = 0;   /* the admission it belonged to has ended */
  }
 } else c->next_seq = ack.last_seq + 1u;
 if (resumed) for (unsigned i = 0; i < C_WATCH; i++) if (c->w[i].state == W_OVERDUE) c->w[i].need_query = 1;
 /* commit the incarnation (write health stays as it is), then its event */
 c->server = c->connecting; c->have_server = 1; c->link = L_READY; c->backoff = 0; c->minor = ack.session_minor;
 note_link(c, UB_BUS_LINK_READY, resumed);
}

/* ---- frames -------------------------------------------------------------------------------- */
static void receipt(struct c_client *c, const struct ub_bus_receipt *r) {
 struct c_ticket *u = unresolved(c);
 struct c_watch *w;
 if (u && u->seq == r->seq) { c->early = *r; c->early_valid = 1; return; }   /* before its own answer */
 w = w_find(c, r->seq);
 if (!w || w->state == W_TERMINAL) return;   /* unknown here, or already reported */
 w->state = W_TERMINAL; w->need_query = 0;
 lookup_cancel(c, w->seq);
 note_receipt(c, w, r);
}
/* 1: *ev is DONE with the answer's body */
static int mutate_answer(struct c_client *c, const struct ub_bus_hdr *h, const uint8_t *body, struct ub_bus_client_event *ev) {
 struct c_ticket *u = unresolved(c), t;
 if (!u || u->unsent || h->seq != u->seq || h->op != u->op) { conn_closed(c); return 0; }   /* E_PROTO */
 t = *u;
 /* the admission ends here (BUSY: nothing was admitted); an early receipt was its own and is
  * consumed by this answer: retire() first where the answer says LOST, then it goes */
 int early = c->early_valid && c->early.seq == t.seq;
 struct ub_bus_receipt er = c->early;
 switch (h->disp) {
 case UB_BUS_D_BUSY:   /* nothing happened; the ticket keeps its place at the head */
  c->early_valid = 0;
  u->state = T_QUEUED; u->retry_at = now_ms(c) + h->aux;
  note_t(c, &t, UB_BUS_M_QUEUED, UB_BUS_E_BUSY, h->aux);
  return 0;
 case UB_BUS_D_DONE:
  q_remove(c, 0);
  c->next_seq = t.seq + 1u;
  if (h->result == UB_BUS_E_UNKNOWN) { retire_t(c, &t, UB_BUS_M_LOST, UB_BUS_E_UNKNOWN); c->early_valid = 0; return 0; }
  c->early_valid = 0;
  memset(ev, 0, sizeof *ev);
  ev->kind = UB_BUS_CEV_MUTATION;
  ev->u.mut.ticket = t.id; ev->u.mut.seq = t.seq; ev->u.mut.op = t.op; ev->u.mut.state = UB_BUS_M_DONE;
  ev->u.mut.result = h->result; ev->u.mut.body = body; ev->u.mut.body_len = h->body_len;
  return 1;
 case UB_BUS_D_REFUSED:
  q_remove(c, 0);
  if (h->result == UB_BUS_E_SEQ) {
   ub_bus_log("mutation %u desynchronised: the server's last is %u", t.seq, h->aux, 0);
   c->next_seq = h->aux + 1u;
   retire_t(c, &t, UB_BUS_M_LOST, UB_BUS_E_SEQ);
  } else {
   c->next_seq = t.seq + 1u;
   note_t(c, &t, UB_BUS_M_REFUSED, h->result, 0);
  }
  c->early_valid = 0;
  return 0;
 case UB_BUS_D_DEFERRED: {
  struct c_watch *w;
  c->early_valid = 0;
  q_remove(c, 0);
  c->next_seq = t.seq + 1u;
  w = w_add(c);
  if (w) { w->ticket = t.id; w->seq = t.seq; w->op = t.op; w->state = W_DEFERRED; w->due = now_ms(c) + h->aux + C_RECONCILE_MS; }
  note_t(c, &t, UB_BUS_M_DEFERRED, 0, h->aux);
  if (early && w) { w->state = W_TERMINAL; note_receipt(c, w, &er); }
  return 0;
 }
 }
 return 0;
}
/* The restarts of a paged walk, per op, one walk per op at a time (ub_bus_query): a page
 * asked at cursor 0 by the feature begins it; an E_CHANGED page restarts it at most
 * C_WALK_RESTARTS times. An op takes a slot at its first walk and keeps it for the client's
 * life, so no other op's walk can reset its budget; an op beyond C_WALKS has no slot (0): its
 * E_CHANGED goes to the owner, who restarts the walk itself. */
static uint8_t *walk_slot(struct c_client *c, uint16_t op, int reset) {
 for (unsigned i = 0; i < C_WALKS; i++) {
  if (c->walk[i].op == op) { if (reset) c->walk[i].restarts = 0; return &c->walk[i].restarts; }
  if (!c->walk[i].op) { c->walk[i].op = op; c->walk[i].restarts = 0; return &c->walk[i].restarts; }
 }
 return 0;
}
/* 1: *ev is the answer of a feature's query, with its body */
static int query_answer(struct c_client *c, const struct ub_bus_hdr *h, const uint8_t *body, struct ub_bus_client_event *ev) {
 struct c_query *q = 0;
 for (unsigned i = 0; i < UB_BUS_QUERIES_MAX; i++) if (c->qs[i].state == Q_SENT && c->qs[i].qid == h->seq) q = &c->qs[i];
 if (!q || q->op != h->op) { conn_closed(c); return 0; }   /* E_PROTO: close and reconnect */
 if (h->disp == UB_BUS_D_BUSY) { query_unsent(c, q); q->retry_at = now_ms(c) + h->aux; return 0; }
 if (q->internal) {
  struct ub_bus_receipt r; uint32_t seq = q->watch_seq;
  /* only the three defined answers; anything else is E_PROTO, and the query is asked again
   * after the reconnect (the slot keeps it) */
  int receipt_ok = h->disp == UB_BUS_D_DONE && h->result >= 0 && h->body_len == 20 && !ub_bus_receipt_get(body, &r) && r.seq == seq;
  int pending = h->disp == UB_BUS_D_DONE && h->result == UB_BUS_E_PENDING;
  int unknown = h->disp == UB_BUS_D_DONE && h->result == UB_BUS_E_UNKNOWN;
  if (!receipt_ok && !pending && !unknown) { conn_closed(c); return 0; }
  q->state = Q_FREE;
  struct c_watch *w = w_find(c, seq);
  if (!w) return 0;
  if (receipt_ok) {
   if (w->state != W_TERMINAL) { w->state = W_TERMINAL; w->need_query = 0; note_receipt(c, w, &r); }
  } else if (pending) {
   if (w->state == W_UNKNOWN) { w->state = W_OVERDUE; note_mut(c, w->ticket, w->seq, w->op, UB_BUS_M_DEFERRED, 0, UB_BUS_E_PENDING, 0, 0, 0); }
  } else if (w->state == W_UNKNOWN || w->state == W_OVERDUE) {
   w->state = W_LOST; w->need_query = 0;
   retire(c, w->ticket, w->seq, w->op, UB_BUS_M_LOST, UB_BUS_E_UNKNOWN);
  }
  return 0;
 }
 if (h->disp == UB_BUS_D_DONE && h->result == UB_BUS_E_CHANGED && q->len >= 8u) {
  uint8_t *n = walk_slot(c, q->op, 0);
  if (n && *n < C_WALK_RESTARTS) {   /* the revision moved during a paged walk: start it again */
   (*n)++;
   ub_bus_page_req_put(q->body, 0, 0);
   q->state = Q_WAIT; q->restarted = 1;
   return 0;
  }
  if (n) *n = 0;
 }
 memset(ev, 0, sizeof *ev);
 ev->kind = UB_BUS_CEV_QUERY;
 ev->u.query.ticket = q->ticket; ev->u.query.result = h->result; ev->u.query.aux = h->aux;
 ev->u.query.restarted = q->restarted; ev->u.query.body = body; ev->u.query.body_len = h->body_len;
 q->state = Q_FREE;
 return 1;
}
/* one record read: 1 when *ev carries an event with a body */
static int frame_in(struct c_client *c, ssize_t n, struct ub_bus_client_event *ev) {
 struct ub_bus_hdr h;
 const uint8_t *body = c->rx + UB_BUS_HDR_BYTES;
 int rc = n > (ssize_t)UB_BUS_FRAME_MAX ? UB_BUS_E_PROTO : ub_bus_frame_decode(c->rx, (size_t)n, &h);
 if (c->link == L_HELLO) {
  if (rc && rc != UB_BUS_E_VERSION) conn_closed(c);
  else if (rc) link_refused(c, UB_BUS_E_VERSION);
  else hello_ack(c, &h, body);
  return 0;
 }
 if (rc || h.minor > c->minor) { conn_closed(c); return 0; }
 switch (h.kind) {
 case UB_BUS_K_MUTATE_ANSWER: return mutate_answer(c, &h, body, ev);
 case UB_BUS_K_QUERY_ANSWER: return query_answer(c, &h, body, ev);
 case UB_BUS_K_EVENT:
  if (h.op == UB_BUS_TOPIC_RECEIPT) {
   struct ub_bus_receipt r;
   if (h.body_len != 20 || ub_bus_receipt_get(body, &r)) { conn_closed(c); return 0; }
   receipt(c, &r);
   return 0;
  }
  memset(ev, 0, sizeof *ev);
  ev->kind = UB_BUS_CEV_EVENT;
  ev->u.event.topic = h.op; ev->u.event.rev = h.aux; ev->u.event.body = body; ev->u.event.body_len = h.body_len;
  return 1;
 default:
  conn_closed(c);
  return 0;
 }
}

/* ---- sending -------------------------------------------------------------------------------- */
static int query_slot(struct c_client *c) {
 for (unsigned i = 0; i < UB_BUS_QUERIES_MAX; i++) if (c->qs[i].state == Q_FREE) return (int)i;
 return -1;
}
/* RECEIPT_GET for the watched tickets that need one, one lookup per number, as slots free up */
static void reconcile(struct c_client *c) {
 for (unsigned i = 0; i < C_WATCH; i++) {
  struct c_watch *w = &c->w[i];
  int k, have = 0;
  if (!w->need_query) continue;
  for (unsigned j = 0; j < UB_BUS_QUERIES_MAX; j++)
   have |= c->qs[j].state != Q_FREE && c->qs[j].internal && c->qs[j].watch_seq == w->seq;
  if (have) { w->need_query = 0; continue; }   /* its lookup is still on its way */
  if ((k = query_slot(c)) < 0) continue;
  struct c_query *q = &c->qs[k];
  memset(q, 0, sizeof *q);
  q->state = Q_WAIT; q->internal = 1; q->watch_seq = w->seq; q->op = UB_BUS_OP_RECEIPT_GET; q->len = 4;
  q->qid = ++c->next_qid; if (!q->qid) q->qid = ++c->next_qid;
  ub_bus_put32(q->body, w->seq);
  w->need_query = 0;
 }
}
/* a frame ready to go now: 1 query, 2 replay, 3 new mutation, 0 none */
static int ready_item(struct c_client *c, uint64_t now, unsigned *qi) {
 for (unsigned i = 0; i < UB_BUS_QUERIES_MAX; i++)
  if (c->qs[i].state == Q_WAIT && now >= c->qs[i].retry_at) { *qi = i; return 1; }
 struct c_ticket *t = c->nq ? &c->q[0] : 0;
 if (t && (t->state == T_SENT || t->state == T_UNKNOWN) && t->unsent) return 2;
 if (t && t->state == T_QUEUED && now >= t->retry_at) return 3;
 return 0;
}
/* everything ready, until the socket is full or write health is gone */
static void pump(struct c_client *c) {
 uint64_t now = now_ms(c);
 unsigned qi = 0;
 for (;;) {
  int k;
  if (c->link != L_READY || c->wr_dead || c->tx_len || !(k = ready_item(c, now, &qi))) return;
  struct c_ticket *t = &c->q[0];
  struct c_query *q = &c->qs[qi];
  int r = k == 1 ? tx_stage(c, TX_QUERY, q->qid, ub_bus_frame_put(c->tx, UB_BUS_K_QUERY, 0, q->op, q->qid, 0, 0, q->body, q->len))
        : k == 2 ? tx_stage(c, TX_MUTATE_REPLAY, t->id, ub_bus_frame_put(c->tx, UB_BUS_K_MUTATE, 0, t->op, t->seq, 0, 0, t->body, t->len))
        : tx_stage(c, TX_MUTATE_NEW, t->id, ub_bus_frame_put(c->tx, UB_BUS_K_MUTATE, 0, t->op, c->next_seq, 0, 0, t->body, t->len));
  if (r <= 0) return;
  if (k != 1) return;   /* stop-and-wait: one mutation frame per answer */
 }
}
static void watch_update(struct c_client *c) {
 struct ub_bus_watch w[1];
 unsigned n = ub_bus_client_watch((const struct ub_bus_client *)(const void *)c, w, 1);
 uint32_t sig = n ? ((uint32_t)(w[0].fd + 1) * 2654435761u) ^ (uint32_t)(uint16_t)w[0].events : 0u;
 if (sig != c->watch_sig) { c->watch_sig = sig; c->watch_gen++; }
}
/* something the API call made sendable on a writable READY link: POLLOUT wakes the owner */
static void arm_tx(struct c_client *c) {
 unsigned qi;
 if (c->link == L_READY && !c->wr_dead && !c->tx_len && ready_item(c, now_ms(c), &qi)) c->tx_armed = 1;
 watch_update(c);
}

/* ---- deadlines ---------------------------------------------------------------------------- */
static void tick_work(struct c_client *c) {
 uint64_t now = now_ms(c);
 if (c->link == L_DOWN && now >= c->next_connect) try_connect(c);
 if (c->link == L_HELLO && now >= c->hello_due) expire(c);
 if (c->wr_dead && (c->link == L_HELLO || c->link == L_READY) && now >= c->wr_dead_due) expire(c);
 for (unsigned i = 0; i < c->nq;) {   /* unadmitted too long: given up */
  struct c_ticket *t = &c->q[i];
  if (t->state == T_QUEUED && t->give_up_at && now >= t->give_up_at) {
   struct c_ticket x = *t; tx_drop_ticket(c, x.id); q_remove(c, i); retire_t(c, &x, UB_BUS_M_ABANDONED, 0);
  } else i++;
 }
 struct c_ticket *u = unresolved(c);
 if (u && u->state == T_SENT && !u->unsent && c->link == L_READY && now >= u->sent_at + C_UNKNOWN_MS) {
  u->state = T_UNKNOWN;   /* keep waiting; nothing new is sent */
  note_t(c, u, UB_BUS_M_UNKNOWN, 0, 0);
 }
 for (unsigned i = 0; i < C_WATCH; i++) {
  struct c_watch *w = &c->w[i];
  if (w->state != W_DEFERRED || now < w->due) continue;
  w->state = W_UNKNOWN; w->need_query = 1;
  note_mut(c, w->ticket, w->seq, w->op, UB_BUS_M_UNKNOWN, 0, 0, 0, 0, 0);
 }
}

/* ---- the API ---------------------------------------------------------------------------------- */
int ub_bus_client_open(struct ub_bus_client *p, const struct ub_bus_client_cfg *cfg) {
 struct c_client *c = C(p);
 memset(c, 0, sizeof *c);
 c->fd = -1;
 if (!cfg || !cfg->service || !cfg->role || cfg->role > UB_BUS_ROLE_CTL || !cfg->server_role || cfg->server_role > UB_BUS_ROLE_CTL) return -1;
 c->cfg = *cfg;
 c->owner = UB_BUS_OWNER_SELF();
 c->next_seq = 1; c->link = L_DOWN; c->next_connect = now_ms(c);
 try_connect(c);   /* no event can come of it */
 watch_update(c);
 return 0;
}
void ub_bus_client_close(struct ub_bus_client *p) {
 struct c_client *c = C(p);
 if (c->fd >= 0) close(c->fd);
 memset(c, 0, sizeof *c);
 c->fd = -1;
}
unsigned ub_bus_client_watch(const struct ub_bus_client *p, struct ub_bus_watch *w, unsigned cap) {
 const struct c_client *c = CC(p);
 if (c->fd < 0 || !cap) return 0;
 int live = (c->link == L_READY || c->link == L_HELLO) && !c->wr_dead;
 w[0].fd = c->fd;
 w[0].events = (short)(POLLIN | (live && (c->tx_len || c->tx_armed) ? POLLOUT : 0));
 w[0].reserved = 0;
 return 1;
}
uint32_t ub_bus_client_watch_gen(const struct ub_bus_client *p) { return CC(p)->watch_gen; }
uint64_t ub_bus_client_deadline(const struct ub_bus_client *p) {
 const struct c_client *c = CC(p);
 uint64_t d = UINT64_MAX;
 if (c->ring_count || c->nval || c->tick_armed || c->rx_budget) return 0;   /* work next() has not done */
#define AT(t) do { if ((t) < d) d = (t); } while (0)
 int sendable = c->link == L_READY && !c->wr_dead && !c->tx_len;
 if (c->link == L_DOWN) AT(c->next_connect);
 if (c->link == L_HELLO) AT(c->hello_due);
 if (c->wr_dead && (c->link == L_HELLO || c->link == L_READY)) AT(c->wr_dead_due);
 for (unsigned i = 0; i < c->nq; i++) {
  const struct c_ticket *t = &c->q[i];
  if (t->state == T_QUEUED && t->give_up_at) AT(t->give_up_at);
  if (i == 0 && t->state == T_QUEUED && sendable) AT(t->retry_at);
  if (i == 0 && t->state == T_SENT && !t->unsent && c->link == L_READY) AT(t->sent_at + C_UNKNOWN_MS);
 }
 for (unsigned i = 0; i < C_WATCH; i++) if (c->w[i].state == W_DEFERRED) AT(c->w[i].due);
 for (unsigned i = 0; i < UB_BUS_QUERIES_MAX; i++)
  if (c->qs[i].state == Q_WAIT && sendable && c->qs[i].retry_at) AT(c->qs[i].retry_at);
#undef AT
 return d;
}
void ub_bus_client_dispatch(struct ub_bus_client *p, int fd, short revents) {
 struct c_client *c = C(p);
 UB_BUS_OWNER_CHECK(c->owner, "bus client used from a second thread");
 if (fd != c->fd || fd < 0) return;
 if (revents & POLLNVAL) { c->nval = 1; return; }
 int live = c->link == L_READY || c->link == L_HELLO;
 if ((revents & (POLLHUP | POLLERR)) && live && !c->wr_dead) wr_dead_enter(c);
 if (revents & (POLLIN | POLLHUP | POLLERR)) c->rx_budget = C_RX_BUDGET;
 if ((revents & POLLOUT) && live && !c->wr_dead) c->tx_armed = 1;
 watch_update(c);
}
void ub_bus_client_tick(struct ub_bus_client *p) {
 struct c_client *c = C(p);
 UB_BUS_OWNER_CHECK(c->owner, "bus client used from a second thread");
 c->tick_armed = 1;
}
int ub_bus_client_next(struct ub_bus_client *p, struct ub_bus_client_event *ev) {
 struct c_client *c = C(p);
 UB_BUS_OWNER_CHECK(c->owner, "bus client used from a second thread");
 for (;;) {
  if (c->ring_count) { note_pop(c, ev); watch_update(c); return 1; }
  if (c->nval) { c->nval = 0; c->fd = -1; conn_closed(c); continue; }   /* the descriptor is not ours any more */
  if (c->rx_budget) {
   if (c->fd < 0 || (c->link != L_HELLO && c->link != L_READY)) { c->rx_budget = 0; c->expire = 0; continue; }
   c->rx_budget--;
   ssize_t n = ub_bus_recv_frame(c->fd, c->rx);
   if (n == -1) {   /* EAGAIN: the read watch stays; an expiry with nothing to read closes */
    c->rx_budget = 0;
    if (c->expire) conn_closed(c);
    continue;
   }
   if (n == 0 || n == -2) { c->rx_budget = 0; conn_closed(c); continue; }
   c->expire = 0;      /* progress defers the expiry: the next tick decides again */
   if (c->wr_dead) {   /* progress: the silent-peer bound starts again */
    c->wr_dead_due = now_ms(c) + C_WR_DEAD_MS;
    if (c->link == L_HELLO && c->wr_dead_due > c->hello_due) c->wr_dead_due = c->hello_due;
   }
   if (frame_in(c, n, ev)) { watch_update(c); return 1; }
   continue;
  }
  if (c->tick_armed) { c->tick_armed = 0; tick_work(c); continue; }
  /* transmit: the staged frame, then what is ready */
  if ((c->link == L_HELLO || c->link == L_READY) && !c->wr_dead && tx_flush(c) > 0 && c->link == L_READY) {
   reconcile(c);
   pump(c);
  }
  c->tx_armed = 0;   /* sent what was ready; anything left is staged (POLLOUT) or has a deadline */
  watch_update(c);
  return 0;
 }
}
int ub_bus_mutate(struct ub_bus_client *p, uint16_t op, const void *body, uint16_t len, uint32_t key, uint32_t give_up_ms, uint32_t *ticket) {
 struct c_client *c = C(p);
 struct c_ticket *t, old;
 int coalesced = 0;
 uint64_t now = now_ms(c);
 UB_BUS_OWNER_CHECK(c->owner, "bus client used from a second thread");
 if (c->link == L_REFUSED) return UB_BUS_E_ROLE;
 if (len > UB_BUS_MUTATE_BODY_MAX || !op) return UB_BUS_E_LENGTH;
 t = c->nq ? &c->q[c->nq - 1u] : 0;
 if (key && t && t->state == T_QUEUED && t->op == op && t->key == key) {
  if (c->ring_count >= C_RING_API) return UB_BUS_E_CAPACITY;   /* its COALESCED event needs room */
  old = *t; coalesced = 1;   /* a newer absolute value for the same target replaces the tail */
  tx_drop_ticket(c, old.id);
 } else if (c->nq >= C_QUEUE) return UB_BUS_E_CAPACITY;
 else {
  t = &c->q[c->nq++];
  memset(t, 0, sizeof *t);
  t->state = T_QUEUED; t->retry_at = now;
 }
 t->id = ++c->next_ticket; if (!t->id) t->id = ++c->next_ticket;
 t->op = op; t->len = len; t->key = key; t->seq = 0;
 t->give_up_at = give_up_ms ? now + give_up_ms : 0;
 if (len) memcpy(t->body, body, len);
 if (ticket) *ticket = t->id;
 if (coalesced) retire_t(c, &old, UB_BUS_M_COALESCED, 0);
 arm_tx(c);
 return 0;
}
int ub_bus_query(struct ub_bus_client *p, uint16_t op, const void *body, uint16_t len, uint32_t *ticket) {
 struct c_client *c = C(p);
 int k;
 UB_BUS_OWNER_CHECK(c->owner, "bus client used from a second thread");
 if (c->link == L_REFUSED) return UB_BUS_E_ROLE;
 if (len > UB_BUS_QUERY_BODY_MAX || !op) return UB_BUS_E_LENGTH;
 if ((k = query_slot(c)) < 0) return UB_BUS_E_CAPACITY;
 int paged = len >= 8u && body;
 if (paged)   /* one walk per paged op at a time, over all its pages: the restart budget is its own */
  for (unsigned i = 0; i < UB_BUS_QUERIES_MAX; i++)
   if (c->qs[i].state != Q_FREE && !c->qs[i].internal && c->qs[i].op == op && c->qs[i].len >= 8u) return UB_BUS_E_CAPACITY;
 struct c_query *q = &c->qs[k];
 memset(q, 0, sizeof *q);
 q->state = Q_WAIT; q->op = op; q->len = len;
 if (len) memcpy(q->body, body, len);
 q->ticket = ++c->next_ticket; if (!q->ticket) q->ticket = ++c->next_ticket;
 q->qid = ++c->next_qid; if (!q->qid) q->qid = ++c->next_qid;
 if (paged && !ub_bus_get32(body)) walk_slot(c, op, 1);   /* cursor 0: a walk begins */
 if (ticket) *ticket = q->ticket;
 arm_tx(c);
 return 0;
}
int ub_bus_abandon(struct ub_bus_client *p, uint32_t ticket) {
 struct c_client *c = C(p);
 UB_BUS_OWNER_CHECK(c->owner, "bus client used from a second thread");
 for (unsigned i = 0; i < c->nq; i++) {
  if (c->q[i].id != ticket) continue;
  if (c->q[i].state != T_QUEUED) return -1;
  if (c->ring_count >= C_RING_API) return UB_BUS_E_CAPACITY;   /* its ABANDONED event needs room */
  struct c_ticket t = c->q[i];
  tx_drop_ticket(c, t.id);
  q_remove(c, i);
  retire_t(c, &t, UB_BUS_M_ABANDONED, 0);
  watch_update(c);
  return 0;
 }
 return -1;
}
