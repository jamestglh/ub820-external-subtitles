/* The bus server (bus.h): one listening SOCK_SEQPACKET socket, its connections, and the
 * sessions of authenticated client incarnations, all in the caller's struct ub_bus_server.
 *
 * Connection: accept4 -> authenticate (SO_PEERCRED, the role rules, two starttime reads)
 * before reading a byte -> FIRST (1000 ms for a HELLO or a one-shot REPORT) -> READY.
 * Session (keyed by the client's (pid, starttime)): LIVE with one READY connection;
 * DETACHED when that connection ends while the session still holds a mutation number, a
 * pending deferred op or an unacknowledged receipt; GONE once the reaper confirms the
 * incarnation dead; deleted when GONE has no pending op left (or at once when a LIVE
 * session ends with nothing to keep).
 *
 * Admission is stop-and-wait: a MUTATE is admissible only as hw + 1, or as a byte-identical
 * retry of hw (its stored answer is replayed). BUSY never consumes the number. A deferred op
 * is named by its seq; one is pending per (session, family); each family keeps two terminal
 * receipts, and one is replaced only after the client provably read it: a receipt sent on a
 * connection before that connection's answer k is acknowledged by a MUTATE read on the same
 * connection after answer k was sent (the client sends a mutation only after reading the
 * latest answer, and SEQPACKET keeps order).
 *
 * Outbound: per connection one unsent answer at most; while it is unsent the connection is
 * not read. When writable: the HELLO_ACK first, then the session's dirty receipts in the order
 * they were settled, its dirty topics rendered now (a topic's bit is consumed before its
 * render and restored on EAGAIN), then the pending answer.
 *
 * Phases: FIRST, READY, CLOSING (a refused HELLO: never read; closed when its answer is sent,
 * on hang-up or a failed send, or at 1000 ms), REPORT (one more readiness or 1000 ms) or free.
 * Write health is a separate bit (wr_dead): a failed send or POLLHUP/POLLERR on FIRST or READY
 * sets it; the connection then writes nothing (answers are still decided and stored, never
 * staged), and is read until EOF, a read error or 1000 ms without a record. A connection is
 * closed only on evidence (EOF, read error, POLLNVAL, protocol error), by its phase's deadline,
 * by a superseding HELLO, or by ub_bus_server_close.
 *
 * One close path: conn_close() is the only place a connection's descriptor is closed. A
 * deadline of a readable phase (FIRST, REPORT, wr_dead) never closes directly: expire() gives
 * the connection a read turn through the ordinary receive path first, and only a turn that
 * finds nothing closes it; a record read defers the expiry. CLOSING never reads: its deadline,
 * a hang-up or a failed send close it at once.
 *
 * Events are pulled (ub_bus_server_next), one per call; dispatch and tick emit no event and run
 * no owner code: they finish the previous request and DETACHED, then arm work (dispatch also
 * accepts connections, re-creates a failed listener, enters wr_dead and closes CLOSING on
 * hang-up); publish and settle only mark work. A REQUEST
 * borrows the request and its call until the next next/dispatch/tick/close; one left
 * unanswered then is a defect, stored as DONE(E_UNKNOWN). A DETACHED event comes after the
 * descriptor is closed; the session moves to DETACHED (or goes) when the event's handling
 * ends. GONE events wait in a queue of 16 that next() empties first. render and dump are pure:
 * a bus call from inside them is a defect and does nothing.
 */
#include "platform/bus/sys.h"
#include "platform/bus/frame.h"

#define S_SESSIONS 16u
#define S_CONNS (S_SESSIONS + 2u)
#define S_FAMILIES 7u
#define S_LARGE 4u
#define S_TRACE 256u
#define S_RX_BUDGET 8u
#define S_FIRST_MS 1000u          /* FIRST, CLOSING and REPORT are bounded by it */
#define S_WR_DEAD_MS 1000u        /* a connection without write health and without a record */
#define S_REAP_MS 1000u
#define S_FAMILY_BUSY_MS 100u      /* retry hint while the family's op is still pending */
#define S_LARGE_BUSY_MS 20u        /* retry hint when every large answer buffer is in use */
#define S_SMALL (UB_BUS_HDR_BYTES + UB_BUS_MUTATE_ANSWER_MAX)
#define NONE 0xffu

enum { E_EMPTY, E_DIRTY, E_SENT, E_ACKED };
struct s_entry {
 struct ub_bus_receipt r;
 uint32_t rev, conn_gen, need;
 uint8_t state, conn;
};
struct s_family { uint32_t pending; uint64_t due; struct s_entry e[2]; };
enum { SS_FREE, SS_LIVE, SS_DETACHED, SS_GONE };
struct s_session {
 uint8_t state, conn, last_family, have_last;
 uint32_t gen, hw, topics, dirty;
 struct ub_bus_peer peer;
 uint16_t minor, last_op, last_len, answer_len;
 struct s_family fam[S_FAMILIES];
 uint8_t answer[S_SMALL];
 uint8_t last_body[UB_BUS_MUTATE_BODY_MAX];
};
enum { C_FREE, C_FIRST, C_READY, C_CLOSING, C_REPORT };
struct s_conn {
 int fd;
 uint8_t state, session, ack_first, blocked, wr_dead, nval, rx_budget;
 uint8_t expire;         /* a deadline passed: the read turn under way decides (empty: close) */
 int8_t large;
 uint16_t out_len;
 uint32_t gen, roles, answers_sent;
 struct ub_bus_peer peer;
 uint64_t due;           /* FIRST, CLOSING, REPORT: closed then */
 uint64_t wr_dead_due;   /* wr_dead: closed then unless a record is read */
 uint8_t out[S_SMALL];
};
struct ub_bus_call {
 struct s_server *s;
 struct s_conn *c;
 struct s_session *ss;
 const struct ub_bus_op *op;
 struct ub_bus_hdr h;
 const uint8_t *body;
 struct ub_bus_peer peer;
 uint8_t answered;
};
struct __attribute__((may_alias)) s_server {
 struct ub_bus_server_cfg cfg;
 UB_BUS_OWNER_T owner;
 int listen_fd, lock_fd;
 uint8_t tick_armed, call_active, in_serializer;
 uint8_t detach;   /* 1 + the session whose DETACHED event is being handled */
 uint32_t conn_gen, receipt_rev, watch_gen, watch_sig, trace_total, trace_max;
 unsigned rr;      /* where the next read scan starts */
 uint64_t next_reap, listen_retry;
 struct { uint32_t pid; uint64_t birth; } refused[4]; unsigned refused_next;
 unsigned gone_head, gone_count;
 struct { uint32_t session; struct ub_bus_peer peer; } gone[S_SESSIONS];
 struct ub_bus_call call;   /* the request of the last REQUEST event */
 char path[108];
 struct s_session s[S_SESSIONS];
 struct s_conn c[S_CONNS];
 uint8_t large_used[S_LARGE];
 uint8_t large[S_LARGE][UB_BUS_FRAME_MAX];
 uint8_t rx[UB_BUS_FRAME_MAX], tx[UB_BUS_FRAME_MAX];
 struct ub_bus_trace trace[S_TRACE];
};
_Static_assert(sizeof(struct s_server) <= sizeof(struct ub_bus_server), "server storage (96 KiB)");
_Static_assert(_Alignof(struct s_server) <= _Alignof(struct ub_bus_server), "server storage alignment");
_Static_assert((S_SESSIONS & (S_SESSIONS - 1u)) == 0, "the GONE queue index wraps by mask");

static struct s_server *S(struct ub_bus_server *p) { return (struct s_server *)(void *)p->opaque; }
static const struct s_server *CS(const struct ub_bus_server *p) { return (const struct s_server *)(const void *)p->opaque; }
static uint64_t now_ms(struct s_server *s) { return s->cfg.now ? s->cfg.now(s->cfg.now_ctx) : ub_bus_mono_ms(); }
static uint16_t min16(uint16_t a, uint16_t b) { return a < b ? a : b; }
static uint32_t sid(const struct s_server *s, const struct s_session *ss) { return (uint32_t)(ss - s->s) + 1u; }

/* render and dump are pure: a bus call from inside them is refused */
static int in_serializer(struct s_server *s, const char *what) {
 if (!s->in_serializer) return 0;
#ifdef UB_HOST_TEST
 if (ub_bus_test.defect) ub_bus_test.defect(what);
#endif
 ub_bus_log("a render or dump called the bus: refused", 0, 0, 0);
 (void)what;
 return 1;
}

/* ---- trace ------------------------------------------------------------------------------ */
static void trace(struct s_server *s, const struct s_conn *c, const uint8_t *frame, uint8_t dir) {
 struct ub_bus_hdr h; struct ub_bus_trace *t;
 uint8_t role = c->session != NONE ? (uint8_t)s->s[c->session].peer.role : (uint8_t)ub_bus_role_first(c->roles);
 if (role == UB_BUS_ROLE_CTL) return;   /* the tracer's own queries would fill the ring */
 ub_bus_hdr_get(frame, &h);
 t = &s->trace[s->trace_total & (s->trace_max - 1u)];
 t->t_ms = (uint32_t)now_ms(s); t->op = h.op; t->kind = h.kind; t->disp = h.disp; t->seq = h.seq;
 t->result = h.result; t->aux = h.aux; t->role = role; t->dir = dir;
 t->session = (uint16_t)(c->session != NONE ? c->session + 1u : 0u);
 s->trace_total++;
}

/* ---- the op table ----------------------------------------------------------------------- */
static const struct ub_bus_op *find_op(const struct s_server *s, uint16_t op, uint8_t kind) {
 unsigned fam = (unsigned)op >> 8;
 if (fam == 5u || fam == 6u || fam > 6u) return 0;   /* audio and the apl_bdv plane: refused in v1 */
 for (unsigned i = 0; i < s->cfg.op_count; i++)
  if (s->cfg.ops[i].op == op && s->cfg.ops[i].kind == kind) return &s->cfg.ops[i];
 return 0;
}

/* ---- connections -------------------------------------------------------------------------- */
static uint8_t *out_buf(struct s_server *s, struct s_conn *c) { return c->large >= 0 ? s->large[c->large] : c->out; }
static void out_free(struct s_server *s, struct s_conn *c) {
 if (c->large >= 0) s->large_used[c->large] = 0;
 c->large = -1; c->out_len = 0;
}
/* the connection's one pending answer; a body above the small buffer takes a large one */
static uint8_t *out_take(struct s_server *s, struct s_conn *c, uint16_t len) {
 out_free(s, c);
 if (len <= S_SMALL) return c->out;
 for (unsigned i = 0; i < S_LARGE; i++)
  if (!s->large_used[i]) { s->large_used[i] = 1; c->large = (int8_t)i; return s->large[i]; }
 return 0;
}
/* an answer staged for sending; nothing is staged on a connection that cannot write */
static void set_out(struct s_server *s, struct s_conn *c, uint8_t kind, uint8_t disp, uint16_t op, uint32_t seq,
                    int32_t result, uint32_t aux, const void *body, uint16_t len) {
 if (c->wr_dead) return;
 uint8_t *o = out_take(s, c, (uint16_t)(UB_BUS_HDR_BYTES + len));
 if (!o) {   /* every large buffer is waiting on a slow peer: nothing happened, ask again */
  o = c->out; len = 0; disp = UB_BUS_D_BUSY; result = UB_BUS_E_BUSY; aux = S_LARGE_BUSY_MS;
 }
 c->out_len = ub_bus_frame_put(o, kind, disp, op, seq, result, aux, body, len);
}
static struct s_session *session_of(struct s_server *s, struct s_conn *c) { return c->session != NONE ? &s->s[c->session] : 0; }

static int fam_pending_any(const struct s_session *ss) {
 for (unsigned f = 0; f < S_FAMILIES; f++) if (ss->fam[f].pending) return 1;
 return 0;
}
static unsigned fam_unacked(const struct s_family *f) {
 unsigned n = 0;
 for (unsigned i = 0; i < 2u; i++) n += f->e[i].state == E_DIRTY || f->e[i].state == E_SENT;
 return n;
}
static int unacked_any(const struct s_session *ss) {
 for (unsigned f = 0; f < S_FAMILIES; f++) if (fam_unacked(&ss->fam[f])) return 1;
 return 0;
}
static int dirty_receipt(const struct s_session *ss) {
 for (unsigned f = 0; f < S_FAMILIES; f++)
  for (unsigned i = 0; i < 2u; i++) if (ss->fam[f].e[i].state == E_DIRTY) return 1;
 return 0;
}
static void session_delete(struct s_session *ss) {
 uint32_t gen = ss->gen;
 memset(ss, 0, sizeof *ss);
 ss->gen = gen + 1u;   /* every ref into the old session is now stale */
 ss->state = SS_FREE; ss->conn = NONE;
}
/* receipts this connection carried and the client had not acknowledged: sent again after
 * the next HELLO_ACK */
static void unsend(struct s_session *ss, const struct s_conn *c, uint8_t conn_index) {
 for (unsigned f = 0; f < S_FAMILIES; f++)
  for (unsigned i = 0; i < 2u; i++) {
   struct s_entry *e = &ss->fam[f].e[i];
   if (e->state == E_SENT && e->conn == conn_index && e->conn_gen == c->gen) e->state = E_DIRTY;
  }
}
/* -> free. With ev, the end of a READY connection is a DETACHED event (1 returned); the
 * session changes when its handling ends (finish_detach). Without ev (a superseded
 * connection, ub_bus_server_close) the session is left as it is. */
static int conn_close(struct s_server *s, struct s_conn *c, struct ub_bus_server_event *ev) {
 uint8_t idx = (uint8_t)(c - s->c);
 struct s_session *ss = session_of(s, c);
 struct s_conn was = *c;
 if (c->fd >= 0) close(c->fd);
 out_free(s, c);
 memset(c, 0, sizeof *c);
 c->fd = -1; c->state = C_FREE; c->session = NONE; c->large = -1;
 if (!ss || ss->conn != idx || was.state != C_READY) return 0;
 unsend(ss, &was, idx);
 ss->conn = NONE;
 if (!ev) return 0;
 memset(ev, 0, sizeof *ev);
 ev->kind = UB_BUS_SEV_SESSION; ev->end = UB_BUS_END_DETACHED; ev->session = sid(s, ss); ev->peer = ss->peer;
 s->detach = (uint8_t)(ss - s->s + 1);
 return 1;
}
/* the DETACHED event was handled: the session keeps what it must, or goes */
static void finish_detach(struct s_server *s) {
 struct s_session *ss;
 if (!s->detach) return;
 ss = &s->s[s->detach - 1u];
 s->detach = 0;
 if (ss->state != SS_LIVE || ss->conn != NONE) return;
 if (!ss->hw && !fam_pending_any(ss) && !unacked_any(ss)) session_delete(ss);
 else {
  ss->state = SS_DETACHED;
  if (!s->next_reap) s->next_reap = now_ms(s) + S_REAP_MS;
 }
}
/* a deadline passed on a readable connection: a read turn first (next() closes it only when
 * the turn finds nothing) */
static void expire(struct s_conn *c) { c->expire = 1; c->rx_budget = S_RX_BUDGET; }
/* nothing is written any more; what the peer wrote is still read */
static void wr_dead_enter(struct s_server *s, struct s_conn *c) {
 out_free(s, c);
 c->wr_dead = 1; c->ack_first = 0; c->blocked = 0;
 c->wr_dead_due = now_ms(s) + S_WR_DEAD_MS;
}

/* one line per refused incarnation (the last four remembered) */
static void log_refused(struct s_server *s, const struct ub_bus_peer *p) {
 for (unsigned i = 0; i < 4u; i++) if (s->refused[i].pid == p->pid && s->refused[i].birth == p->birth) return;
 s->refused[s->refused_next & 3u].pid = p->pid; s->refused[s->refused_next & 3u].birth = p->birth; s->refused_next++;
 ub_bus_log("service refused a peer that meets no role rule (pid %u)", p->pid, 0, 0);
}
static void accept_all(struct s_server *s) {
 for (unsigned n = 0; n < S_CONNS + 2u; n++) {
  struct ub_bus_peer peer; uint32_t roles; struct s_conn *c = 0;
  int fd = accept4(s->listen_fd, 0, 0, SOCK_NONBLOCK | SOCK_CLOEXEC);
  if (fd < 0) { if (errno == EINTR) continue; return; }
  for (unsigned i = 0; i < s->cfg.sessions_max + 2u && i < S_CONNS; i++) if (s->c[i].state == C_FREE) { c = &s->c[i]; break; }
  if (!c) { close(fd); continue; }               /* at the limit: accepted and closed, the backlog drains */
  roles = ub_bus_peer_roles(fd, &peer);
  if (!roles) { log_refused(s, &peer); close(fd); continue; }   /* closed before any read */
  memset(c, 0, sizeof *c);
  c->fd = fd; c->state = C_FIRST; c->session = NONE; c->large = -1; c->roles = roles; c->peer = peer;
  c->gen = ++s->conn_gen; c->due = now_ms(s) + S_FIRST_MS;
 }
}

/* ---- sessions that end: GONE -------------------------------------------------------------- */
static void reap(struct s_server *s) {
 int any = 0;
 for (unsigned i = 0; i < S_SESSIONS; i++) {
  struct s_session *ss = &s->s[i];
  uint64_t birth;
  if (ss->state != SS_DETACHED) continue;
  int r = ub_bus_proc_birth(ss->peer.pid, &birth);
  if (r < 0 || (r == 0 && birth == ss->peer.birth)) { any = 1; continue; }   /* alive, or not known: kept */
  if (s->gone_count >= S_SESSIONS) { any = 1; continue; }   /* cannot happen: one entry per session */
  ss->state = SS_GONE;
  unsigned k = (s->gone_head + s->gone_count++) & (S_SESSIONS - 1u);
  s->gone[k].session = sid(s, ss); s->gone[k].peer = ss->peer;
  if (!fam_pending_any(ss)) session_delete(ss);   /* the event carries its peer by value */
 }
 s->next_reap = any ? now_ms(s) + S_REAP_MS : 0;
}

/* ---- HELLO -------------------------------------------------------------------------------- */
static void refuse_hello(struct s_server *s, struct s_conn *c, int32_t err) {
 set_out(s, c, UB_BUS_K_HELLO_ACK, UB_BUS_D_REFUSED, 0, 0, err, 0, 0, 0);
 c->state = C_CLOSING; c->due = now_ms(s) + S_FIRST_MS;
}
static struct s_session *session_find(struct s_server *s, const struct ub_bus_peer *p) {
 for (unsigned i = 0; i < S_SESSIONS; i++) {
  struct s_session *ss = &s->s[i];
  if ((ss->state == SS_LIVE || ss->state == SS_DETACHED) && ss->peer.pid == p->pid && ss->peer.birth == p->birth) return ss;
 }
 return 0;
}
static unsigned used_sessions(const struct s_server *s) {
 unsigned n = 0;
 for (unsigned i = 0; i < S_SESSIONS; i++) n += s->s[i].state != SS_FREE;
 return n;
}
/* a free slot within sessions_max, after a synchronous reap scan when the table is full */
static struct s_session *session_new(struct s_server *s) {
 if (used_sessions(s) >= s->cfg.sessions_max) reap(s);
 if (used_sessions(s) >= s->cfg.sessions_max) return 0;
 for (unsigned i = 0; i < S_SESSIONS; i++) {
  struct s_session *ss = &s->s[i];
  if (ss->state != SS_FREE) continue;
  uint32_t gen = ss->gen;
  memset(ss, 0, sizeof *ss);
  ss->gen = gen + 1u; ss->conn = NONE;
  return ss;
 }
 return 0;
}
static void hello(struct s_server *s, struct s_conn *c, const uint8_t *body) {
 struct ub_bus_hello in; struct ub_bus_hello_ack ack; struct s_session *ss; uint8_t b[16]; int resumed = 0;
 if (ub_bus_hello_get(body, &in)) { conn_close(s, c, 0); return; }
 if (in.build_id != ub_bus_build_id()) {
  ub_bus_log("peer pid %u is another Helper build (%x): clean player reboot required", c->peer.pid, in.build_id, 0);
  refuse_hello(s, c, UB_BUS_E_BUILD); return;
 }
 if (in.role > UB_BUS_ROLE_CTL || !(c->roles & UB_BUS_ROLE_BIT(in.role))) { refuse_hello(s, c, UB_BUS_E_ROLE); return; }
 ss = session_find(s, &c->peer);
 if (ss) {
  resumed = 1;
  /* the same incarnation again on a new socket: the old connection goes, its unsent answer
   * with it (queries are idempotent), without an event: the client is alive, and an open
   * live edit must survive its own reconnect */
  if (ss->conn != NONE) conn_close(s, &s->c[ss->conn], 0);
 } else if (!(ss = session_new(s))) { refuse_hello(s, c, UB_BUS_E_CAPACITY); return; }
 ss->state = SS_LIVE;
 ss->peer = c->peer; ss->peer.role = in.role;
 ss->conn = (uint8_t)(c - s->c);
 ss->minor = min16(in.minor_max, UB_BUS_MINOR);   /* the session's minor: the lower of both */
 uint32_t granted = 1u;   /* topic 0, RECEIPT: every session */
 for (unsigned i = 1; i < s->cfg.topic_count && i < 32u; i++)
  if ((in.topics & (1u << i)) && (s->cfg.topics[i].roles & UB_BUS_ROLE_BIT(in.role))) granted |= 1u << i;
 ss->topics = granted;
 ss->dirty = granted & ~1u;   /* every subscribed topic once after READY */
 for (unsigned f = 0; f < S_FAMILIES; f++)
  for (unsigned i = 0; i < 2u; i++) if (ss->fam[f].e[i].state == E_SENT) ss->fam[f].e[i].state = E_DIRTY;
 c->state = C_READY; c->session = (uint8_t)(ss - s->s); c->answers_sent = 0;
 c->ack_first = !c->wr_dead;
 ack.build_id = ub_bus_build_id(); ack.session_minor = ss->minor;
 ack.session_state = resumed ? UB_BUS_SESSION_RESUMED : UB_BUS_SESSION_NEW;
 ack.last_seq = ss->hw; ack.topics = granted;
 ub_bus_hello_ack_put(b, &ack);
 set_out(s, c, UB_BUS_K_HELLO_ACK, UB_BUS_D_DONE, 0, 0, 0, 0, b, 16);
}

/* ---- REPORT ------------------------------------------------------------------------------- */
/* 1: a REQUEST event for it */
static int report(struct s_server *s, struct s_conn *c, const struct ub_bus_hdr *h, const uint8_t *body, struct ub_bus_server_event *ev) {
 const struct ub_bus_op *op = find_op(s, h->op, UB_BUS_K_REPORT);
 c->state = C_REPORT;   /* no answer, no session; anything but EOF now closes it, and so does 1000 ms */
 c->due = now_ms(s) + S_FIRST_MS;
 if (h->aux != ub_bus_build_id()) { ub_bus_log("report %x dropped: another Helper build (%x)", h->op, h->aux, 0); return 0; }
 if (!op || !(op->roles & c->roles & UB_BUS_ROLE_BIT(UB_BUS_ROLE_MGR)) || h->body_len < op->body_min || h->body_len > op->body_max) {
  ub_bus_log("report %x dropped: unknown, not permitted or of a wrong length", h->op, 0, 0); return 0;
 }
 struct ub_bus_call *k = &s->call;
 memset(k, 0, sizeof *k);
 k->s = s; k->c = c; k->op = op; k->h = *h; k->body = body; k->peer = c->peer;
 k->peer.role = UB_BUS_ROLE_MGR;   /* the only role a REPORT is taken from */
 k->answered = 1;
 memset(ev, 0, sizeof *ev);
 ev->kind = UB_BUS_SEV_REQUEST; ev->call = k;
 s->call_active = 1;
 return 1;
}

/* ---- MUTATE ------------------------------------------------------------------------------- */
/* engage ctl is read-only in public builds, whatever an op table says */
static int ctl_may_mutate(uint32_t role) {
#ifdef UB_CTL_MUTATIONS
 (void)role; return 1;
#else
 return role != UB_BUS_ROLE_CTL;
#endif
}
static void ack_receipts(struct s_session *ss, const struct s_conn *c, uint8_t idx) {
 for (unsigned f = 0; f < S_FAMILIES; f++)
  for (unsigned i = 0; i < 2u; i++) {
   struct s_entry *e = &ss->fam[f].e[i];
   if (e->state == E_SENT && e->conn == idx && e->conn_gen == c->gen && c->answers_sent >= e->need) e->state = E_ACKED;
  }
}
/* the admission decided now is stored for a byte-exact retry (and staged, if it can be sent) */
static void store(struct s_server *s, struct ub_bus_call *k, uint8_t disp, int32_t result, uint32_t aux, const void *body, uint16_t len) {
 struct s_session *ss = k->ss;
 ss->hw = k->h.seq;
 ss->have_last = 1; ss->last_op = k->h.op; ss->last_len = k->h.body_len;
 ss->last_family = k->op ? k->op->family : 0;
 memcpy(ss->last_body, k->body, k->h.body_len);
 ss->answer_len = ub_bus_frame_put(ss->answer, UB_BUS_K_MUTATE_ANSWER, disp, k->h.op, k->h.seq, result, aux, body, len);
 k->answered = 1;
 if (k->c->wr_dead) return;
 out_free(s, k->c);
 memcpy(k->c->out, ss->answer, ss->answer_len);
 k->c->out_len = ss->answer_len;
}
static int call_event(struct s_server *s, struct ub_bus_server_event *ev) {
 memset(ev, 0, sizeof *ev);
 ev->kind = UB_BUS_SEV_REQUEST; ev->call = &s->call;
 s->call_active = 1;
 return 1;
}
static int mutate(struct s_server *s, struct s_conn *c, const struct ub_bus_hdr *h, const uint8_t *body, struct ub_bus_server_event *ev) {
 struct s_session *ss = session_of(s, c);
 uint8_t idx = (uint8_t)(c - s->c);
 struct ub_bus_call *k = &s->call;
 ack_receipts(ss, c, idx);
 if (ss->have_last && h->seq == ss->hw && h->op == ss->last_op && h->body_len == ss->last_len &&
     !memcmp(body, ss->last_body, h->body_len)) {
  if (!c->wr_dead) {
   out_free(s, c);
   memcpy(c->out, ss->answer, ss->answer_len); c->out_len = ss->answer_len;
  }
  if (ss->last_family)   /* the retry may have lost its receipts with the connection */
   for (unsigned i = 0; i < 2u; i++) if (ss->fam[ss->last_family - 1u].e[i].state == E_SENT) ss->fam[ss->last_family - 1u].e[i].state = E_DIRTY;
  return 0;
 }
 if (h->seq != ss->hw + 1u) { set_out(s, c, UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_REFUSED, h->op, h->seq, UB_BUS_E_SEQ, ss->hw, 0, 0); return 0; }
 memset(k, 0, sizeof *k);
 k->s = s; k->c = c; k->ss = ss; k->h = *h; k->body = body; k->peer = ss->peer;
 k->op = find_op(s, h->op, UB_BUS_K_MUTATE);
 if (!k->op) { store(s, k, UB_BUS_D_REFUSED, UB_BUS_E_OP, 0, 0, 0); return 0; }
 if (!(k->op->roles & UB_BUS_ROLE_BIT(ss->peer.role)) || !ctl_may_mutate(ss->peer.role)) { store(s, k, UB_BUS_D_REFUSED, UB_BUS_E_ROLE, 0, 0, 0); return 0; }
 if (h->body_len < k->op->body_min || h->body_len > k->op->body_max) { store(s, k, UB_BUS_D_REFUSED, UB_BUS_E_LENGTH, 0, 0, 0); return 0; }
 if (k->op->family && fam_unacked(&ss->fam[k->op->family - 1u]) + (ss->fam[k->op->family - 1u].pending != 0) >= 2u) {
  /* no room for its future receipt (nor for the receipt of a pending op its owner may settle first): only right after a reconnect, until the client's next
   * mutation acknowledges the receipts sent again after HELLO_ACK; retry at once */
  set_out(s, c, UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_BUSY, h->op, h->seq, UB_BUS_E_BUSY, 0, 0, 0);
  return 0;
 }
 return call_event(s, ev);
}

/* ---- QUERY -------------------------------------------------------------------------------- */
static void dump_text(struct s_server *s, struct ub_bus_json *j);
static void query_core(struct s_server *s, struct s_conn *c, const struct ub_bus_hdr *h, const uint8_t *body) {
 struct s_session *ss = session_of(s, c);
 uint8_t *o = s->tx + UB_BUS_HDR_BYTES;
 if (h->op == UB_BUS_OP_RECEIPT_GET) {
  uint32_t seq;
  if (h->body_len != 4u) { set_out(s, c, UB_BUS_K_QUERY_ANSWER, UB_BUS_D_REFUSED, h->op, h->seq, UB_BUS_E_LENGTH, 0, 0, 0); return; }
  seq = ub_bus_get32(body);
  for (unsigned f = 0; seq && f < S_FAMILIES; f++) {
   if (ss->fam[f].pending == seq) {
    uint64_t now = now_ms(s), due = ss->fam[f].due, left = due > now ? due - now : 0;
    set_out(s, c, UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, h->op, h->seq, UB_BUS_E_PENDING, left > 0xffffffffu ? 0xffffffffu : (uint32_t)left, 0, 0);
    return;
   }
   for (unsigned i = 0; i < 2u; i++)
    if (ss->fam[f].e[i].state != E_EMPTY && ss->fam[f].e[i].r.seq == seq) {
     uint8_t r[20]; ub_bus_receipt_put(r, &ss->fam[f].e[i].r);
     set_out(s, c, UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, h->op, h->seq, 0, 0, r, 20);
     return;
    }
  }
  set_out(s, c, UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, h->op, h->seq, UB_BUS_E_UNKNOWN, 0, 0, 0);
  return;
 }
 /* DUMP and TRACE: engage ctl only */
 if (ss->peer.role != UB_BUS_ROLE_CTL) { set_out(s, c, UB_BUS_K_QUERY_ANSWER, UB_BUS_D_REFUSED, h->op, h->seq, UB_BUS_E_ROLE, 0, 0, 0); return; }
 if (h->body_len < 8u) { set_out(s, c, UB_BUS_K_QUERY_ANSWER, UB_BUS_D_REFUSED, h->op, h->seq, UB_BUS_E_LENGTH, 0, 0, 0); return; }
 uint32_t cursor = ub_bus_get32(body), rev = ub_bus_get32(body + 4);
 struct ub_bus_page p;
 if (h->op == UB_BUS_OP_DUMP) {
  struct ub_bus_json j;
  ub_bus_json_init(&j, o + 12, cursor, UB_BUS_PAGE_ITEMS_MAX);
  dump_text(s, &j);
  p.rev = j.hash ? j.hash : 1u;
  if (cursor && rev != p.rev) { set_out(s, c, UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, h->op, h->seq, UB_BUS_E_CHANGED, 0, 0, 0); return; }
  uint32_t n = j.pos > cursor ? j.pos - cursor : 0;
  if (n > UB_BUS_PAGE_ITEMS_MAX) n = UB_BUS_PAGE_ITEMS_MAX;
  p.count = (uint16_t)n; p.item_bytes = 0;
  p.next_cursor = cursor + n < j.pos ? cursor + n : 0;
  ub_bus_page_put(o, &p);
  set_out(s, c, UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, h->op, h->seq, 0, 0, o, (uint16_t)(12u + n));
  return;
 }
 /* TRACE: the cursor is an absolute record number; the answer starts at the oldest record
  * still held when the cursor's own was overwritten, and next_cursor names the record after
  * the last one returned (first = next_cursor - count: a gap is the records dropped) */
 uint32_t oldest = s->trace_total > s->trace_max ? s->trace_total - s->trace_max : 0, start = cursor < oldest ? oldest : cursor, n = 0;
 if (start > s->trace_total) start = s->trace_total;
 for (; start + n < s->trace_total && n < UB_BUS_TRACE_PER_PAGE; n++)
  ub_bus_trace_put(o + 12u + 24u * n, &s->trace[(start + n) & (s->trace_max - 1u)]);
 p.rev = 0; p.next_cursor = start + n; p.count = (uint16_t)n; p.item_bytes = 24;
 ub_bus_page_put(o, &p);
 set_out(s, c, UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, h->op, h->seq, 0, 0, o, (uint16_t)(12u + 24u * n));
}
static int query(struct s_server *s, struct s_conn *c, const struct ub_bus_hdr *h, const uint8_t *body, struct ub_bus_server_event *ev) {
 struct s_session *ss = session_of(s, c);
 struct ub_bus_call *k = &s->call;
 if (h->op == UB_BUS_OP_RECEIPT_GET || h->op == UB_BUS_OP_DUMP || h->op == UB_BUS_OP_TRACE) { query_core(s, c, h, body); return 0; }
 const struct ub_bus_op *op = find_op(s, h->op, UB_BUS_K_QUERY);
 int32_t err = !op ? UB_BUS_E_OP : !(op->roles & UB_BUS_ROLE_BIT(ss->peer.role)) ? UB_BUS_E_ROLE :
               h->body_len < op->body_min || h->body_len > op->body_max ? UB_BUS_E_LENGTH : 0;
 if (err) { set_out(s, c, UB_BUS_K_QUERY_ANSWER, UB_BUS_D_REFUSED, h->op, h->seq, err, 0, 0, 0); return 0; }
 memset(k, 0, sizeof *k);
 k->s = s; k->c = c; k->ss = ss; k->h = *h; k->body = body; k->peer = ss->peer; k->op = op;
 return call_event(s, ev);
}
/* the request of the last REQUEST event, if its handling left it unanswered: a defect */
static void finish_call(struct s_server *s) {
 struct ub_bus_call *k = &s->call;
 if (!s->call_active) return;
 s->call_active = 0;
 if (k->answered) return;
#ifdef UB_HOST_TEST
 if (ub_bus_test.defect) ub_bus_test.defect(k->h.kind == UB_BUS_K_MUTATE ? "handler returned without answering a mutation"
                                                                         : "handler returned without answering a query");
#endif
 if (k->h.kind == UB_BUS_K_MUTATE) {
  ub_bus_log("op %x returned without an answer: admitted, outcome unknown", k->h.op, 0, 0);
  store(s, k, UB_BUS_D_DONE, UB_BUS_E_UNKNOWN, 0, 0, 0);
 } else {
  set_out(s, k->c, UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, k->h.op, k->h.seq, UB_BUS_E_UNKNOWN, 0, 0, 0);
  k->answered = 1;
 }
}

/* ---- reading ------------------------------------------------------------------------------ */
/* one record: 1 when *ev carries an event */
static int frame_in(struct s_server *s, struct s_conn *c, ssize_t n, struct ub_bus_server_event *ev) {
 struct ub_bus_hdr h;
 int rc = ub_bus_frame_decode(s->rx, (size_t)n, &h);
 const uint8_t *body = s->rx + UB_BUS_HDR_BYTES;
 if (c->state == C_FIRST) {
  if (rc == UB_BUS_E_VERSION && n >= (ssize_t)UB_BUS_HDR_BYTES && h.kind == UB_BUS_K_HELLO) {
   refuse_hello(s, c, UB_BUS_E_VERSION); return 0;   /* a v1 answer, then close */
  }
  if (rc) { conn_close(s, c, 0); return 0; }
  trace(s, c, s->rx, 0);
  if (h.kind == UB_BUS_K_HELLO) { hello(s, c, body); return 0; }
  if (h.kind == UB_BUS_K_REPORT) return report(s, c, &h, body, ev);
  conn_close(s, c, 0);
  return 0;
 }
 if (rc || h.minor > s->s[c->session].minor) return conn_close(s, c, ev);
 trace(s, c, s->rx, 0);
 if (h.kind == UB_BUS_K_MUTATE) return mutate(s, c, &h, body, ev);
 if (h.kind == UB_BUS_K_QUERY) return query(s, c, &h, body, ev);
 return conn_close(s, c, ev);
}

/* ---- writing ------------------------------------------------------------------------------ */
/* 1 sent, 0 blocked (kept), -1 failed: a READY connection lost write health, any other closed */
static int send_one(struct s_server *s, struct s_conn *c, const uint8_t *frame, uint16_t n) {
 ssize_t r = ub_bus_send_frame(c->fd, frame, n);
 if (r > 0) { trace(s, c, frame, 1); return 1; }
 if (!r) { c->blocked = 1; return 0; }
 if (c->state == C_READY) wr_dead_enter(s, c);
 else conn_close(s, c, 0);
 return -1;
}
static uint16_t render(struct s_server *s, unsigned i, uint32_t *rev) {
 uint16_t len = 0;
 if (!s->cfg.topics[i].render) return 0;
 s->in_serializer = 1;
 len = s->cfg.topics[i].render(s->cfg.user, s->cfg.topics[i].topic, rev, s->tx + UB_BUS_HDR_BYTES, UB_BUS_BODY_MAX);
 s->in_serializer = 0;
 return len > UB_BUS_BODY_MAX ? 0 : len;
}
static void conn_flush(struct s_server *s, struct s_conn *c) {
 struct s_session *ss;
 if (c->state == C_CLOSING) {   /* a refused HELLO: its answer, then close */
  if (c->out_len && send_one(s, c, out_buf(s, c), c->out_len) <= 0) return;
  if (c->state == C_CLOSING) conn_close(s, c, 0);
  return;
 }
 if (c->state != C_READY || c->wr_dead || c->blocked) return;
 ss = session_of(s, c);
 if (c->ack_first) {
  if (send_one(s, c, out_buf(s, c), c->out_len) <= 0) return;
  c->ack_first = 0; out_free(s, c);
 }
 for (;;) {   /* dirty receipts in the order they were settled */
  struct s_entry *e = 0;
  uint8_t r20[20];
  for (unsigned f = 0; f < S_FAMILIES; f++)
   for (unsigned i = 0; i < 2u; i++) {
    struct s_entry *x = &ss->fam[f].e[i];
    if (x->state == E_DIRTY && (!e || (int32_t)(x->rev - e->rev) < 0)) e = x;
   }
  if (!e) break;
  ub_bus_receipt_put(r20, &e->r);
  uint16_t n = ub_bus_frame_put(s->tx, UB_BUS_K_EVENT, 0, UB_BUS_TOPIC_RECEIPT, 0, 0, e->rev, r20, 20);
  if (send_one(s, c, s->tx, n) <= 0) return;
  e->state = E_SENT; e->conn = (uint8_t)(c - s->c); e->conn_gen = c->gen; e->need = c->answers_sent + 1u;
 }
 for (unsigned i = 1; i < s->cfg.topic_count && i < 32u; i++) {   /* topics: the snapshot now */
  uint32_t rev = 0, bit = 1u << i;
  if (!(ss->dirty & bit)) continue;
  ss->dirty &= ~bit;
  uint16_t len = render(s, i, &rev);
  uint16_t n = ub_bus_frame_put(s->tx, UB_BUS_K_EVENT, 0, s->cfg.topics[i].topic, 0, 0, rev, s->tx + UB_BUS_HDR_BYTES, len);
  int r = send_one(s, c, s->tx, n);
  if (r == 0) ss->dirty |= bit;
  if (r <= 0) return;
 }
 if (c->out_len) {
  const uint8_t *o = out_buf(s, c);
  uint8_t kind = o[6];
  if (send_one(s, c, o, c->out_len) <= 0) return;
  if (kind == UB_BUS_K_MUTATE_ANSWER) c->answers_sent++;
  out_free(s, c);
 }
}
static void flush_all(struct s_server *s) {
 for (unsigned i = 0; i < S_CONNS; i++) if (s->c[i].state == C_READY || s->c[i].state == C_CLOSING) conn_flush(s, &s->c[i]);
}
/* something to write on a READY connection that can write */
static int has_outbound(const struct s_server *s, const struct s_conn *c) {
 const struct s_session *ss;
 if (c->state != C_READY || c->wr_dead) return 0;
 if (c->ack_first || c->out_len) return 1;
 ss = &s->s[c->session];
 return (ss->dirty & ss->topics & ~1u) || dirty_receipt(ss);
}
static uint32_t watch_signature(const struct s_server *s) {
 struct ub_bus_watch w[UB_BUS_WATCH_MAX]; uint32_t h = 2166136261u;
 unsigned n = ub_bus_server_watch((const struct ub_bus_server *)(const void *)s, w, UB_BUS_WATCH_MAX);
 for (unsigned i = 0; i < n; i++) h = (h ^ (uint32_t)w[i].fd ^ ((uint32_t)(uint16_t)w[i].events << 20)) * 16777619u;
 return h ^ n;
}
static void watch_update(struct s_server *s) {
 uint32_t sig = watch_signature(s);
 if (sig != s->watch_sig) { s->watch_sig = sig; s->watch_gen++; }
}

/* ---- listener ----------------------------------------------------------------------------- */
static int listen_open(struct s_server *s) {
 struct sockaddr_un a;
 memset(&a, 0, sizeof a); a.sun_family = AF_UNIX;
 memcpy(a.sun_path, s->path, strlen(s->path) + 1u);
 s->listen_fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
 if (s->listen_fd < 0) return -1;
 /* a stale name, removed only while this process holds the bind lock */
 if ((unlink(s->path) && errno != ENOENT) || bind(s->listen_fd, (const struct sockaddr *)&a, sizeof a) || listen(s->listen_fd, 8)) {
  close(s->listen_fd); s->listen_fd = -1; return -1;
 }
 return 0;
}
int ub_bus_server_open(struct ub_bus_server *p, const struct ub_bus_server_cfg *cfg) {
 struct s_server *s = S(p);
 char lock[108];
 memset(s, 0, sizeof *s);
 s->listen_fd = s->lock_fd = -1;
 for (unsigned i = 0; i < S_CONNS; i++) { s->c[i].fd = -1; s->c[i].session = NONE; s->c[i].large = -1; }
 for (unsigned i = 0; i < S_SESSIONS; i++) s->s[i].conn = NONE;
 if (!cfg || !cfg->service || !cfg->sessions_max || cfg->sessions_max > S_SESSIONS || cfg->topic_count > 32u ||
     (cfg->topic_count && cfg->topics[0].topic != UB_BUS_TOPIC_RECEIPT)) return -1;
 for (unsigned i = 0; i < cfg->op_count; i++) {
  const struct ub_bus_op *o = &cfg->ops[i];
  if (!o->op || o->family > S_FAMILIES || (o->kind != UB_BUS_K_MUTATE && o->kind != UB_BUS_K_QUERY && o->kind != UB_BUS_K_REPORT) ||
      (o->family && o->kind != UB_BUS_K_MUTATE) || o->body_min > o->body_max ||
      o->body_max > (o->kind == UB_BUS_K_MUTATE ? UB_BUS_MUTATE_BODY_MAX : UB_BUS_QUERY_BODY_MAX)) return -1;
 }
 s->cfg = *cfg;
 s->owner = UB_BUS_OWNER_SELF();
 s->trace_max = cfg->role == UB_BUS_ROLE_ENGAGE ? S_TRACE : S_TRACE >> 1;
 if (!ub_bus_dir_ok(UB_BUS_ROOT) || !ub_bus_dir_ok(UB_BUS_RUN_DIR) || ub_bus_run_path(lock, cfg->service, ".bind.lock") ||
     ub_bus_run_path(s->path, cfg->service, ".sock")) return -1;
 s->lock_fd = open(lock, O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
 if (s->lock_fd < 0) return -1;
 if (flock(s->lock_fd, LOCK_EX | LOCK_NB) || listen_open(s)) { close(s->lock_fd); s->lock_fd = -1; return -1; }
 s->watch_sig = watch_signature(s);
 return 0;
}
void ub_bus_server_close(struct ub_bus_server *p) {
 struct s_server *s = S(p);
 if (in_serializer(s, "ub_bus_server_close from a render or dump")) return;
 for (unsigned i = 0; i < S_CONNS; i++) if (s->c[i].state != C_FREE) conn_close(s, &s->c[i], 0);
 if (s->listen_fd >= 0) close(s->listen_fd);
 if (s->lock_fd >= 0) close(s->lock_fd);
 memset(s, 0, sizeof *s);
 s->listen_fd = s->lock_fd = -1;
}

unsigned ub_bus_server_watch(const struct ub_bus_server *p, struct ub_bus_watch *w, unsigned cap) {
 const struct s_server *s = CS(p);
 unsigned n = 0;
 if (s->listen_fd >= 0 && n < cap) { w[n].fd = s->listen_fd; w[n].events = POLLIN; w[n].reserved = 0; n++; }
 for (unsigned i = 0; i < S_CONNS && n < cap; i++) {
  const struct s_conn *c = &s->c[i];
  short ev = 0;
  if (c->state == C_FREE) continue;
  if (c->state == C_FIRST || c->state == C_REPORT || (c->state == C_READY && (c->wr_dead || !c->out_len))) ev |= POLLIN;
  if (has_outbound(s, c) || (c->state == C_CLOSING && c->out_len)) ev |= POLLOUT;   /* CLOSING reads nothing */
  w[n].fd = c->fd; w[n].events = ev; w[n].reserved = 0; n++;
 }
 return n;
}
uint32_t ub_bus_server_watch_gen(const struct ub_bus_server *p) { return CS(p)->watch_gen; }
uint64_t ub_bus_server_deadline(const struct ub_bus_server *p) {
 const struct s_server *s = CS(p);
 uint64_t d = UINT64_MAX;
 if (s->gone_count || s->tick_armed || s->call_active || s->detach) return 0;   /* work next() has not done */
 for (unsigned i = 0; i < S_CONNS; i++) {
  const struct s_conn *c = &s->c[i];
  if (c->state == C_FREE) continue;
  if (c->nval || c->rx_budget) return 0;
  if ((c->state == C_FIRST || c->state == C_CLOSING || c->state == C_REPORT) && c->due < d) d = c->due;
  if (c->wr_dead && c->wr_dead_due < d) d = c->wr_dead_due;
 }
 if (s->next_reap && s->next_reap < d) d = s->next_reap;
 if (s->listen_fd < 0 && s->listen_retry < d) d = s->listen_retry;
 return d;
}

/* ---- dispatch, tick: they arm work -------------------------------------------------------- */
void ub_bus_server_dispatch(struct ub_bus_server *p, int fd, short revents) {
 struct s_server *s = S(p);
 UB_BUS_OWNER_CHECK(s->owner, "bus server used from a second thread");
 if (in_serializer(s, "ub_bus_server_dispatch from a render or dump")) return;
 finish_call(s);
 finish_detach(s);
 if (fd == s->listen_fd && fd >= 0) {
  if (revents & (POLLERR | POLLHUP | POLLNVAL)) {
   /* the listening socket failed: a new one in the same object, under the lock it holds;
    * every session and its hw stay */
   if (!(revents & POLLNVAL)) close(s->listen_fd);
   s->listen_fd = -1;
   if (listen_open(s)) s->listen_retry = now_ms(s) + 1000u;
  } else if (revents & POLLIN) accept_all(s);
  watch_update(s);
  return;
 }
 for (unsigned i = 0; fd >= 0 && i < S_CONNS; i++) {
  struct s_conn *c = &s->c[i];
  if (c->state == C_FREE || c->fd != fd) continue;
  if (revents & POLLNVAL) { c->nval = 1; break; }
  if (revents & (POLLHUP | POLLERR)) {
   if (c->state == C_CLOSING) { conn_close(s, c, 0); break; }
   if ((c->state == C_FIRST || c->state == C_READY) && !c->wr_dead) wr_dead_enter(s, c);
  }
  if ((revents & POLLOUT) && !c->wr_dead) c->blocked = 0;
  if (revents & (POLLIN | POLLHUP | POLLERR)) c->rx_budget = S_RX_BUDGET;
  break;
 }
 watch_update(s);
}
void ub_bus_server_tick(struct ub_bus_server *p) {
 struct s_server *s = S(p);
 UB_BUS_OWNER_CHECK(s->owner, "bus server used from a second thread");
 if (in_serializer(s, "ub_bus_server_tick from a render or dump")) return;
 finish_call(s);
 finish_detach(s);
 s->tick_armed = 1;
}
/* the only deadline that closes: a refused HELLO's (CLOSING never reads, so nothing is lost) */
static int closing_due(struct s_server *s, struct s_conn *c, uint64_t now) {
 if (c->state != C_CLOSING || now < c->due) return 0;
 conn_close(s, c, 0);
 return 1;
}
/* the deadlines: CLOSING closes; a readable phase gets its read turn (expire) */
static void tick_work(struct s_server *s) {
 uint64_t now = now_ms(s);
 for (unsigned i = 0; i < S_CONNS; i++) {
  struct s_conn *c = &s->c[i];
  if (closing_due(s, c, now)) continue;
  if (((c->state == C_FIRST || c->state == C_REPORT) && now >= c->due) || (c->state != C_FREE && c->wr_dead && now >= c->wr_dead_due))
   expire(c);
 }
 if (s->listen_fd < 0 && now >= s->listen_retry && listen_open(s)) s->listen_retry = now + 1000u;
 if (s->next_reap && now >= s->next_reap) reap(s);
 s->tick_armed = 0;
}
int ub_bus_server_next(struct ub_bus_server *p, struct ub_bus_server_event *ev) {
 struct s_server *s = S(p);
 UB_BUS_OWNER_CHECK(s->owner, "bus server used from a second thread");
 if (in_serializer(s, "ub_bus_server_next from a render or dump")) return 0;
 finish_call(s);
 finish_detach(s);
 for (;;) {
  if (s->gone_count) {
   memset(ev, 0, sizeof *ev);
   ev->kind = UB_BUS_SEV_SESSION; ev->end = UB_BUS_END_GONE;
   ev->session = s->gone[s->gone_head].session; ev->peer = s->gone[s->gone_head].peer;
   s->gone_head = (s->gone_head + 1u) & (S_SESSIONS - 1u); s->gone_count--;
   watch_update(s);
   return 1;
  }
  struct s_conn *c = 0;
  for (unsigned i = 0; i < S_CONNS && !c; i++) if (s->c[i].state != C_FREE && s->c[i].nval) c = &s->c[i];
  if (c) {   /* the descriptor is not ours any more: never closed by number */
   c->nval = 0; c->fd = -1;
   if (conn_close(s, c, ev)) { watch_update(s); return 1; }
   continue;
  }
  for (unsigned k = 0; k < S_CONNS && !c; k++) {   /* round robin over connections with readiness */
   unsigned i = s->rr + k;
   if (i >= S_CONNS) i -= S_CONNS;
   struct s_conn *x = &s->c[i];
   if (!x->rx_budget) continue;
   if (x->state == C_FREE || x->state == C_CLOSING || (x->state == C_READY && !x->wr_dead && x->out_len)) { x->rx_budget = 0; x->expire = 0; continue; }
   c = x;
   s->rr = i + 1u < S_CONNS ? i + 1u : 0u;
  }
  if (c) {
   c->rx_budget--;
   ssize_t n = ub_bus_recv_frame(c->fd, s->rx);
#ifdef UB_HOST_TEST
   ub_bus_test.server_reads++;
#endif
   if (n == -1) {   /* EAGAIN: the read watch stays; an expiry with nothing to read closes */
    c->rx_budget = 0;
    if (c->expire && conn_close(s, c, ev)) { watch_update(s); return 1; }
    continue;
   }
   if (n == 0 || n == -2 || n > (ssize_t)UB_BUS_FRAME_MAX || c->state == C_REPORT) {
    c->rx_budget = 0;
    if (conn_close(s, c, ev)) { watch_update(s); return 1; }
    continue;
   }
   c->expire = 0;   /* progress defers the expiry: the next tick decides again */
   if (c->wr_dead) c->wr_dead_due = now_ms(s) + S_WR_DEAD_MS;
   if (frame_in(s, c, n, ev)) { watch_update(s); return 1; }
   continue;
  }
  if (s->tick_armed) { tick_work(s); continue; }
  flush_all(s);
  watch_update(s);
  return 0;
 }
}

/* ---- topics, receipts: marked here, sent by next() ------------------------------------------ */
void ub_bus_publish(struct ub_bus_server *p, uint16_t topic) {
 struct s_server *s = S(p);
 UB_BUS_OWNER_CHECK(s->owner, "bus server used from a second thread");
 if (in_serializer(s, "ub_bus_publish from a render or dump")) return;
 for (unsigned i = 1; i < s->cfg.topic_count && i < 32u; i++) {
  if (s->cfg.topics[i].topic != topic) continue;
  for (unsigned k = 0; k < S_SESSIONS; k++)
   if (s->s[k].state != SS_FREE && (s->s[k].topics & (1u << i))) s->s[k].dirty |= 1u << i;
 }
 watch_update(s);
}
static int settle_one(struct s_server *s, const struct ub_bus_ref *ref, uint8_t outcome, int32_t result, int32_t detail, int32_t value) {
 struct s_session *ss; struct s_family *f; struct s_entry *e = 0;
 if (!ref || !ref->session || ref->session > S_SESSIONS || !ref->family || ref->family > S_FAMILIES || !ref->seq ||
     !outcome || outcome > UB_BUS_O_ABORTED) return 0;
 ss = &s->s[ref->session - 1u];
 f = &ss->fam[ref->family - 1u];
 if (ss->state == SS_FREE || ss->gen != ref->gen || f->pending != ref->seq) return 0;
 for (unsigned i = 0; i < 2u && !e; i++) if (f->e[i].state == E_EMPTY) e = &f->e[i];
 for (unsigned i = 0; i < 2u && !e; i++) if (f->e[i].state == E_ACKED) e = &f->e[i];
 if (!e) {   /* cannot happen: admission keeps room for every pending op's receipt */
#ifdef UB_HOST_TEST
  if (ub_bus_test.defect) ub_bus_test.defect("settle found no replaceable receipt entry");
#endif
  e = f->e[0].r.seq < f->e[1].r.seq ? &f->e[0] : &f->e[1];
 }
 e->r.seq = ref->seq; e->r.family = (uint8_t)ref->family; e->r.outcome = outcome; e->r.reserved = 0;
 e->r.result = result; e->r.detail = detail; e->r.value = value;
 e->rev = ++s->receipt_rev; e->state = E_DIRTY;
 f->pending = 0;
 if (ss->state == SS_GONE && !fam_pending_any(ss)) session_delete(ss);
 return 1;
}
int ub_bus_settle(struct ub_bus_server *p, const struct ub_bus_ref *ref, uint8_t outcome, int32_t result, int32_t detail, int32_t value) {
 struct s_server *s = S(p);
 UB_BUS_OWNER_CHECK(s->owner, "bus server used from a second thread");
 if (in_serializer(s, "ub_bus_settle from a render or dump")) return 0;
 int r = settle_one(s, ref, outcome, result, detail, value);
 watch_update(s);
 return r;
}

/* ---- while a REQUEST is handled ------------------------------------------------------------ */
const struct ub_bus_op *ub_bus_call_op(const struct ub_bus_call *k) { return k->op; }
const struct ub_bus_peer *ub_bus_call_peer(const struct ub_bus_call *k) { return &k->peer; }
uint32_t ub_bus_call_session(const struct ub_bus_call *k) { return k->ss ? sid(k->s, k->ss) : 0; }
uint32_t ub_bus_call_seq(const struct ub_bus_call *k) { return k->h.seq; }
const uint8_t *ub_bus_call_body(const struct ub_bus_call *k, uint16_t *len) { if (len) *len = k->h.body_len; return k->body; }
struct ub_bus_ref ub_bus_call_pending(const struct ub_bus_call *k) {
 struct ub_bus_ref r;
 memset(&r, 0, sizeof r);
 if (k->ss && k->op && k->op->family && k->ss->fam[k->op->family - 1u].pending) {
  r.session = sid(k->s, k->ss); r.gen = k->ss->gen; r.seq = k->ss->fam[k->op->family - 1u].pending; r.family = k->op->family;
 }
 return r;
}
static int mutation_open(const struct ub_bus_call *k) { return k->h.kind == UB_BUS_K_MUTATE && !k->answered; }
/* done or defer while the family is not free: the bus answers BUSY (nothing stored, no number used) */
static int family_busy(struct ub_bus_call *k, int need_room) {
 const struct s_family *f;
 if (!k->op->family) return 0;
 f = &k->ss->fam[k->op->family - 1u];
 if (!f->pending && (!need_room || fam_unacked(f) < 2u)) return 0;
 set_out(k->s, k->c, UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_BUSY, k->h.op, k->h.seq, UB_BUS_E_BUSY, f->pending ? S_FAMILY_BUSY_MS : 0, 0, 0);
 k->answered = 1;
 return 1;
}
int ub_bus_done(struct ub_bus_call *k, int32_t result, const void *body, uint16_t len) {
 if (!mutation_open(k) || result < 0 || len > UB_BUS_MUTATE_ANSWER_MAX) return -1;
 if (family_busy(k, 0)) return 1;
 store(k->s, k, UB_BUS_D_DONE, result, 0, body, len);
 return 0;
}
int ub_bus_defer(struct ub_bus_call *k, uint32_t deadline_ms, struct ub_bus_ref *ref) {
 struct s_family *f;
 if (!mutation_open(k) || !k->op->family) return -1;
 if (family_busy(k, 1)) return 1;
 if (deadline_ms > k->op->defer_max_ms) deadline_ms = k->op->defer_max_ms;
 f = &k->ss->fam[k->op->family - 1u];
 f->pending = k->h.seq;
 f->due = now_ms(k->s) + deadline_ms;
 store(k->s, k, UB_BUS_D_DEFERRED, 0, deadline_ms, 0, 0);
 if (ref) { ref->session = sid(k->s, k->ss); ref->gen = k->ss->gen; ref->seq = k->h.seq; ref->family = k->op->family; ref->reserved = 0; }
 return 0;
}
int ub_bus_busy(struct ub_bus_call *k, uint32_t retry_ms) {
 if (k->answered || (k->h.kind != UB_BUS_K_MUTATE && k->h.kind != UB_BUS_K_QUERY)) return -1;
 set_out(k->s, k->c, k->h.kind == UB_BUS_K_MUTATE ? UB_BUS_K_MUTATE_ANSWER : UB_BUS_K_QUERY_ANSWER, UB_BUS_D_BUSY,
         k->h.op, k->h.seq, UB_BUS_E_BUSY, retry_ms, 0, 0);
 k->answered = 1;
 return 0;
}
int ub_bus_refuse(struct ub_bus_call *k, int32_t result) {
 if (!mutation_open(k) || !result || result == UB_BUS_E_SEQ || result == UB_BUS_E_BUSY) return -1;
 store(k->s, k, UB_BUS_D_REFUSED, result, 0, 0, 0);
 return 0;
}
int ub_bus_answer(struct ub_bus_call *k, int32_t result, uint32_t aux, const void *body, uint16_t len) {
 uint8_t disp = UB_BUS_D_DONE;
 if (k->answered || k->h.kind != UB_BUS_K_QUERY || len > UB_BUS_BODY_MAX) return -1;
 if (result >= 0) aux = 0;
 else if (result == UB_BUS_E_PENDING) len = 0;
 else if (result == UB_BUS_E_UNKNOWN || result == UB_BUS_E_CHANGED) { aux = 0; len = 0; }
 else if (result == UB_BUS_E_BUSY) return -1;
 else { disp = UB_BUS_D_REFUSED; aux = 0; len = 0; }
 set_out(k->s, k->c, UB_BUS_K_QUERY_ANSWER, disp, k->h.op, k->h.seq, result, aux, body, len);
 k->answered = 1;
 return 0;
}

/* ---- engage ctl dump: this server's section ----------------------------------------------- */
static const char *outcome_name(uint8_t o) {
 static const char *const n[] = {"none", "applied", "refused", "stale", "preempted", "expired", "aborted"};
 return o <= UB_BUS_O_ABORTED ? n[o] : "none";
}
static void dump_text(struct s_server *s, struct ub_bus_json *j) {
 static const char *const states[] = {"free", "live", "detached", "gone"};
 unsigned conns = 0;
 uint64_t birth = 0;
 ub_bus_proc_birth((uint32_t)getpid(), &birth);
 ub_bus_json_begin(j, 0);
 ub_bus_json_u32(j, "version", 1);
 ub_bus_json_str(j, "role", ub_bus_role_name(s->cfg.role));
 ub_bus_json_u32(j, "pid", (uint32_t)getpid());
 ub_bus_json_u64(j, "birth", birth);
 ub_bus_json_array(j, "sessions");
 for (unsigned i = 0; i < S_SESSIONS; i++) {
  struct s_session *ss = &s->s[i];
  char hex[8];
  if (ss->state == SS_FREE) continue;
  ub_bus_json_begin(j, 0);
  ub_bus_json_u32(j, "id", i + 1u);
  ub_bus_json_str(j, "role", ub_bus_role_name(ss->peer.role));
  ub_bus_json_u32(j, "pid", ss->peer.pid);
  ub_bus_json_u64(j, "birth", ss->peer.birth);
  ub_bus_json_str(j, "state", states[ss->state]);
  ub_bus_json_u32(j, "last_seq", ss->hw);
  ub_bus_json_array(j, "families");
  for (unsigned f = 0; f < S_FAMILIES; f++) {
   struct s_family *fa = &ss->fam[f];
   if (!fa->pending && fa->e[0].state == E_EMPTY && fa->e[1].state == E_EMPTY) continue;
   ub_bus_json_begin(j, 0);
   ub_bus_json_u32(j, "family", f + 1u);
   ub_bus_json_u32(j, "pending_seq", fa->pending);
   ub_bus_json_array(j, "terminal");
   for (unsigned k = 0; k < 2u; k++) {
    struct s_entry *e = &fa->e[k];
    if (e->state == E_EMPTY) continue;
    ub_bus_json_begin(j, 0);
    ub_bus_json_u32(j, "seq", e->r.seq);
    ub_bus_json_str(j, "outcome", outcome_name(e->r.outcome));
    ub_bus_json_i32(j, "result", e->r.result);
    ub_bus_json_i32(j, "detail", e->r.detail);
    ub_bus_json_i32(j, "value", e->r.value);
    ub_bus_json_bool(j, "sent", e->state == E_SENT || e->state == E_ACKED);
    ub_bus_json_bool(j, "acknowledged", e->state == E_ACKED);
    ub_bus_json_end(j);
   }
   ub_bus_json_end(j);
   ub_bus_json_end(j);
  }
  ub_bus_json_end(j);
  ub_bus_json_array(j, "topics");
  for (unsigned t = 0; t < s->cfg.topic_count && t < 32u; t++)
   if (ss->topics & (1u << t)) {
    hex[0] = '0'; hex[1] = 'x'; ub_bus_hex32(hex + 2, s->cfg.topics[t].topic, 4);
    ub_bus_json_str(j, 0, hex);
   }
  if (!s->cfg.topic_count) ub_bus_json_str(j, 0, "0x0001");
  ub_bus_json_end(j);
  ub_bus_json_end(j);
 }
 ub_bus_json_end(j);
 for (unsigned i = 0; i < S_CONNS; i++) conns += s->c[i].state != C_FREE;
 ub_bus_json_u32(j, "connections", conns);
 ub_bus_json_begin(j, "features");
 if (s->cfg.dump) { s->in_serializer = 1; s->cfg.dump(s->cfg.user, j); s->in_serializer = 0; }
 ub_bus_json_end(j);
 ub_bus_json_end(j);
}
#ifdef UB_HOST_TEST
/* the server's dump section without a CTL peer (host tests) */
void ub_bus_test_dump(struct ub_bus_server *p, struct ub_bus_json *j) { dump_text(S(p), j); }
#endif
