/* The bus: one transport between Helper's processes.
 *
 * Endpoints are owned by exactly one thread, the process's transport handling
 * point: engage's poll() loop, bdplay's controller thread, the GTK main thread
 * of apl_dispsrv / apl_setting. The bus never starts a thread, never blocks,
 * never takes a lock and never allocates: every endpoint lives in storage the
 * owner provides (static in payloads). It does not own the loop either: the
 * owner asks which descriptors to watch and until when, then hands readiness
 * back (ub_bus_*_watch / _deadline / _dispatch / _tick), and takes what came
 * of it one event at a time (ub_bus_*_next) until there is none. The bus never
 * calls the owner's business code: dispatch and tick emit no event and run no
 * owner code (they arm work for next; the server's also finish the previous
 * request and DETACHED, accept connections, re-create a failed listener and
 * close a refused connection on hang-up), and the only owner functions the
 * bus calls are render, dump, the clock and the log sink,
 * which must be pure: read state, never call any bus endpoint. (The server
 * refuses its own next, dispatch, tick, publish, settle and close from inside
 * render and dump; nothing else is checked.)
 *
 * The same code is linked into engage (static glibc 2.39, 64-bit time) and into
 * -nostdlib PIC payloads that bind the player's glibc 2.20 at injection. The
 * implementation binds getsockopt/setsockopt/recvmsg by their 2.20 names (the
 * cross headers redirect them to __*64 wrappers glibc 2.20 lacks) and uses no
 * integer division, no TLS, no constructors.
 */
#ifndef UB_BUS_H
#define UB_BUS_H
#include <stddef.h>
#include <stdint.h>
#include "platform/bus/wire.h"

/* ---- places -------------------------------------------------------------- */
#ifndef UB_BUS_ROOT
#define UB_BUS_ROOT "/tmp/.ub820"            /* 0700, created by engage before any install */
#endif
#define UB_BUS_RUN_DIR   UB_BUS_ROOT "/run"  /* 0700: <service>.sock, <service>.bind.lock, keys.sock */
#define UB_BUS_SVC_ENGAGE "engage"
#define UB_BUS_SVC_BDPLAY "bdplay"
/* The engage singleton lock; its content is engage's PID (platform/supervisor). */
#define UB_BUS_ENGAGE_LOCK "/tmp/ub820_submenu.supervisor.lock"

/* ---- roles and identity -------------------------------------------------- */
enum ub_bus_role {
 UB_BUS_ROLE_NONE    = 0,
 UB_BUS_ROLE_ENGAGE  = 1,  /* PID recorded in UB_BUS_ENGAGE_LOCK */
 UB_BUS_ROLE_BDPLAY  = 2,  /* /proc/<pid>/exe is the inode of /usr/dtvrec/bin/apl_meda_bdplay */
 UB_BUS_ROLE_DISPSRV = 3,  /*   ... apl_dispsrv */
 UB_BUS_ROLE_SETTING = 4,  /*   ... apl_setting */
 UB_BUS_ROLE_MGR     = 5,  /*   ... apl_mgr */
 UB_BUS_ROLE_CTL     = 6   /* /proc/<pid>/exe is the inode of engage's own executable, pid != engage */
};
#define UB_BUS_ROLE_BIT(r) (1u << (r))
/* An authenticated process incarnation: SO_PEERCRED pid and uid, the role from
 * the rules above, birth = /proc/<pid>/stat field 22 read before and after the
 * exe check (equal, not a zombie). */
struct ub_bus_peer { uint32_t role, pid; uint64_t birth; };
/* 0 and *birth set: the process lives. 1: confirmed gone (no /proc entry, zombie).
 * -1: inconclusive (read error): a reaper keeps the session and tries again. A
 * different birth than the session's is "gone" for that session. */
int ub_bus_proc_birth(uint32_t pid, uint64_t *birth);
/* The Helper build every peer must share: HELLO, REPORT aux, key lease CL0/CL1.
 * UB_BUS_BUILD_ID is stamped by the full build into generated/bus_build_id.h and
 * compiled into engage and every payload from there. */
uint32_t ub_bus_build_id(void);

/* Monotonic milliseconds; tests inject a fake clock. Pure: never calls the bus. */
typedef uint64_t (*ub_bus_now_fn)(void *ctx);

/* ---- loop integration ---------------------------------------------------- */
struct ub_bus_watch { int fd; short events; short reserved; };  /* POLLIN / POLLOUT */
#define UB_BUS_WATCH_MAX 19u   /* listening socket + 16 connections + 2 spare */

/* ---- op and topic tables (one per server, owned by the server's host) ---- */
struct ub_bus_op {
 uint16_t op;
 uint8_t  kind;         /* UB_BUS_K_MUTATE, UB_BUS_K_QUERY or UB_BUS_K_REPORT */
 uint8_t  family;       /* MUTATE: 0 = never deferred; 1..7 = deferred family: one pending op per
                         * session; admitting another op of the family needs it settled first */
 uint16_t body_min, body_max;
 uint32_t roles;        /* UB_BUS_ROLE_BIT set allowed to send it */
 uint32_t defer_max_ms; /* upper bound of a DEFERRED deadline for this op; 0 for family 0 */
};
struct ub_bus_topic {
 uint16_t topic, reserved;
 uint32_t roles;        /* who may subscribe */
 /* Renders the current snapshot at send time (events are level-triggered:
  * the latest state is sent, never a queue). Returns the body length. Pure:
  * reads the owner's state and never calls the bus. */
 uint16_t (*render)(void *user, uint16_t topic, uint32_t *rev, uint8_t *body, uint16_t cap);
};

/* ---- server -------------------------------------------------------------- */
#define UB_BUS_SERVER_STORAGE 98304u   /* includes the byte-exact last request per session */
struct ub_bus_server { uint64_t opaque[UB_BUS_SERVER_STORAGE / 8u]; };
/* One request, with its body: valid until the next ub_bus_server_next, ub_bus_server_dispatch,
 * ub_bus_server_tick or ub_bus_server_close on its server (ub_bus_settle and ub_bus_publish do
 * not end it). Answer it before any of those, a nested main loop included. */
struct ub_bus_call;
struct ub_bus_json;            /* dump writer, below */
/* Names one deferred mutation; a stale ref (already settled, session gone) is harmless. */
struct ub_bus_ref { uint32_t session, gen, seq; uint16_t family, reserved; };

/* A SESSION event's end: DETACHED exactly once per EOF or error of a LIVE connection (the
 * owner reverts open live edits and previews); never for a connection superseded by a HELLO
 * from the same incarnation, nor for ub_bus_server_close. GONE exactly once when the reaper
 * confirms the incarnation dead. */
enum ub_bus_end { UB_BUS_END_DETACHED = 1, /* connection lost, client may live: deferred ops continue */
                  UB_BUS_END_GONE = 2      /* client incarnation dead: settle its deferred ops now */ };
struct ub_bus_server_cfg {
 const char *service;               /* UB_BUS_SVC_* */
 uint32_t role;                     /* this process's role */
 uint32_t sessions_max;             /* <= 16 (engage 16, bdplay 8) */
 const struct ub_bus_op *ops; unsigned op_count;
 const struct ub_bus_topic *topics; unsigned topic_count;
 void (*dump)(void *user, struct ub_bus_json *json);   /* this server's section of engage ctl dump; pure */
 void *user;                        /* for render and dump */
 ub_bus_now_fn now; void *now_ctx;
};
/* Once per process incarnation: the session table lives as long as the object; a
 * lost listening socket is re-created inside it, keeping every session.
 * 0 listening; -1 directory not 0700/ours, bind lock held by a live owner, or socket error. */
int  ub_bus_server_open(struct ub_bus_server *s, const struct ub_bus_server_cfg *cfg);
/* Closes every descriptor and wipes the object; no event (no DETACHED). Safe at any time, also
 * while an event of this or another endpoint is handled. It ends the endpoint: stop watching
 * and driving it until it is opened again. */
void ub_bus_server_close(struct ub_bus_server *s);
unsigned ub_bus_server_watch(const struct ub_bus_server *s, struct ub_bus_watch *w, unsigned cap);
uint32_t ub_bus_server_watch_gen(const struct ub_bus_server *s);  /* changes when the watch set changes */
/* The next ub_bus_server_tick, ms; 0 while work for ub_bus_server_next remains (an event, a
 * read budget, a request or a DETACHED not yet finished, an armed tick). */
uint64_t ub_bus_server_deadline(const struct ub_bus_server *s);
/* Both finish the previous REQUEST (unanswered: the defect below) and the previous DETACHED,
 * then arm work for ub_bus_server_next: dispatch accepts and authenticates connections,
 * re-creates a failed listening socket, closes a refused (CLOSING) connection on hang-up, and
 * notes readiness; tick notes that deadlines and the reap scan are due. Neither emits an event
 * or runs owner code. */
void ub_bus_server_dispatch(struct ub_bus_server *s, int fd, short revents);
void ub_bus_server_tick(struct ub_bus_server *s);
enum ub_bus_server_ev_kind {
 UB_BUS_SEV_REQUEST = 1, /* call: see struct ub_bus_call for its lifetime; REPORT also arrives here */
 UB_BUS_SEV_SESSION = 2  /* session, peer (by value), end (UB_BUS_END_DETACHED or UB_BUS_END_GONE) */
};
struct ub_bus_server_event {
 uint8_t kind;
 uint8_t end;             /* UB_BUS_SEV_SESSION: UB_BUS_END_DETACHED / UB_BUS_END_GONE */
 uint16_t reserved;
 uint32_t session;        /* UB_BUS_SEV_SESSION: 1..sessions_max */
 struct ub_bus_peer peer; /* UB_BUS_SEV_SESSION: value copy, valid even after session deletion */
 struct ub_bus_call *call;/* UB_BUS_SEV_REQUEST: valid as struct ub_bus_call says */
};
/* Returns 1 with one committed event in *ev; returns 0 after flushing outbound work. The owner
 * calls it until 0 after every dispatch and tick. */
int ub_bus_server_next(struct ub_bus_server *s, struct ub_bus_server_event *ev);
/* A topic's state changed: every subscribed session gets its latest snapshot, rendered and sent
 * by ub_bus_server_next (POLLOUT is watched until then). ub_bus_settle sends the same way. */
void ub_bus_publish(struct ub_bus_server *s, uint16_t topic);

/* While a REQUEST event is handled. */
const struct ub_bus_op   *ub_bus_call_op(const struct ub_bus_call *c);
const struct ub_bus_peer *ub_bus_call_peer(const struct ub_bus_call *c);
uint32_t ub_bus_call_session(const struct ub_bus_call *c);
uint32_t ub_bus_call_seq(const struct ub_bus_call *c);
const uint8_t *ub_bus_call_body(const struct ub_bus_call *c, uint16_t *len);
/* The session's pending deferred op of this op's family (zero ref when none).
 * The handler either settles it first (STALE only if it was cancelled before any
 * effect; otherwise its real outcome) and then admits, or answers busy. done/defer
 * while it is still pending, or while the family has no free receipt entry, is
 * turned into BUSY by the bus (return 1). */
struct ub_bus_ref ub_bus_call_pending(const struct ub_bus_call *c);
/* Exactly one of these per MUTATE (each returns 0, 1 when the bus turned it into
 * BUSY, or -1 if already answered). A request still unanswered when the call ends
 * is a defect: the bus stores DONE(UB_BUS_E_UNKNOWN), so a retry never runs it again. */
int ub_bus_done(struct ub_bus_call *c, int32_t result, const void *body, uint16_t len);
int ub_bus_defer(struct ub_bus_call *c, uint32_t deadline_ms, struct ub_bus_ref *ref);
int ub_bus_busy(struct ub_bus_call *c, uint32_t retry_ms);
int ub_bus_refuse(struct ub_bus_call *c, int32_t result);
/* Exactly one per QUERY: ub_bus_answer (result, aux, body) or ub_bus_busy. REPORT: none. */
int ub_bus_answer(struct ub_bus_call *c, int32_t result, uint32_t aux, const void *body, uint16_t len);
/* The terminal receipt of a deferred op. 1 settled; 0 the ref was stale. */
int ub_bus_settle(struct ub_bus_server *s, const struct ub_bus_ref *ref, uint8_t outcome,
                  int32_t result, int32_t detail, int32_t value);

/* ---- client -------------------------------------------------------------- */
#define UB_BUS_CLIENT_STORAGE 24576u
#define UB_BUS_CLIENT_QUEUE 8u          /* queued mutations per client */
#define UB_BUS_QUERIES_MAX 2u           /* outstanding queries per connection */
struct ub_bus_client { uint64_t opaque[UB_BUS_CLIENT_STORAGE / 8u]; };
enum ub_bus_link { UB_BUS_LINK_DOWN = 0, UB_BUS_LINK_READY = 1,
                   UB_BUS_LINK_REFUSED = 2 /* build, version or role refused: no retry in this incarnation */ };
/* Client-side mutation states (the client lifecycle). */
enum ub_bus_mstate {
 UB_BUS_M_QUEUED = 1, UB_BUS_M_SENT = 2,
 UB_BUS_M_DONE = 3,        /* admitted and complete: result, body */
 UB_BUS_M_DEFERRED = 4,    /* admitted; terminal receipt follows; deadline_ms */
 UB_BUS_M_REFUSED = 5,     /* final, nothing changed */
 UB_BUS_M_TERMINAL = 6,    /* deferred op's receipt: outcome, result, detail, value */
 UB_BUS_M_UNKNOWN = 7,     /* local deadline passed; reconciling (never replayed as a new op) */
 UB_BUS_M_LOST = 8,        /* outcome cannot be known: server incarnation changed, E_SEQ
                            * desynchronisation, DONE(E_UNKNOWN), or RECEIPT_GET E_UNKNOWN */
 UB_BUS_M_COALESCED = 9,   /* replaced in the queue by a newer value for the same key; never
                            * admitted (QUEUED, also back in the queue after BUSY); nothing changed */
 UB_BUS_M_ABANDONED = 10   /* never admitted (queued or BUSY) and given up; nothing changed */
};
struct ub_bus_outcome {
 uint32_t ticket, seq; uint16_t op; uint8_t state, outcome;
 int32_t result, detail, value; uint32_t deadline_ms;
 const uint8_t *body; uint16_t body_len;
};
struct ub_bus_client_cfg {
 const char *service;               /* UB_BUS_SVC_* */
 uint32_t role, server_role;        /* mine; the server's, authenticated before HELLO */
 uint32_t topics;                   /* subscription, bit i = topic table entry i of that server */
 ub_bus_now_fn now; void *now_ctx;
};
int  ub_bus_client_open(struct ub_bus_client *c, const struct ub_bus_client_cfg *cfg);
/* Closes the descriptor and wipes the object; no event. Safe at any time; it ends the endpoint:
 * stop watching, ticking and driving it until it is opened again. */
void ub_bus_client_close(struct ub_bus_client *c);
unsigned ub_bus_client_watch(const struct ub_bus_client *c, struct ub_bus_watch *w, unsigned cap);
uint32_t ub_bus_client_watch_gen(const struct ub_bus_client *c);
/* The next ub_bus_client_tick, ms; 0 while work for ub_bus_client_next remains (an event, a
 * read budget, an armed tick). */
uint64_t ub_bus_client_deadline(const struct ub_bus_client *c);
/* Both only arm work for ub_bus_client_next; neither emits an event. */
void ub_bus_client_dispatch(struct ub_bus_client *c, int fd, short revents);
void ub_bus_client_tick(struct ub_bus_client *c);
enum ub_bus_client_ev_kind {
 UB_BUS_CEV_LINK     = 1, /* u.link: state (DOWN/READY/REFUSED), resumed, server (on READY) */
 UB_BUS_CEV_EVENT    = 2, /* u.event: topic, rev, body, body_len (borrowed until next client call) */
 UB_BUS_CEV_MUTATION = 3, /* u.mut: struct ub_bus_outcome (body borrowed on DONE) */
 UB_BUS_CEV_QUERY    = 4  /* u.query: ticket, result, aux, restarted, body, body_len (borrowed) */
};
struct ub_bus_client_event {
 uint8_t kind;
 uint8_t reserved[3];
 union {
  struct { uint8_t state, resumed, pad[2]; struct ub_bus_peer server; } link;
  struct { uint16_t topic, body_len; uint32_t rev; const uint8_t *body; } event;
  struct ub_bus_outcome mut;
  struct { uint32_t ticket, aux; int32_t result; uint16_t body_len; uint8_t restarted, pad; const uint8_t *body; } query;
 } u;
};
/* Returns 1 with one committed event in *ev; returns 0 after reconciling and transmitting. The
 * owner calls it until 0 after every dispatch, tick and mutate/query/abandon. A body (EVENT,
 * QUERY, a DONE's) is borrowed from the client's receive buffer until the next call on that
 * client: copy what is needed across a nested iteration of it. A ticket that ends without its
 * own answer reports the evidence held for it: a receipt that came before its admission answer
 * makes it TERMINAL without a DEFERRED event. */
int ub_bus_client_next(struct ub_bus_client *c, struct ub_bus_client_event *ev);
/* Queue a mutation. coalesce_key != 0: replaces the queue's tail when it is a QUEUED one
 * (never admitted: never sent, or back in the queue after BUSY) with the same op and key
 * (absolute values only). give_up_ms: how long it may stay unadmitted
 * (queued or BUSY) before ABANDONED. 0 queued (*ticket set); UB_BUS_E_CAPACITY
 * queue full, or a coalescing whose COALESCED event has no room (32 events waiting:
 * take events, then try again); UB_BUS_E_LENGTH body too long; UB_BUS_E_ROLE link refused. */
int ub_bus_mutate(struct ub_bus_client *c, uint16_t op, const void *body, uint16_t len,
                  uint32_t coalesce_key, uint32_t give_up_ms, uint32_t *ticket);
/* 0 asked (*ticket set); UB_BUS_E_CAPACITY both query slots in use, or a page request (a body of
 * 8 bytes or more: cursor, revision) of an op that has one outstanding; UB_BUS_E_LENGTH;
 * UB_BUS_E_ROLE link refused. A paged walk belongs to one caller per op across all its pages; a
 * cursor-0 request begins the op's walk anew, with a new budget of 3 automatic restarts after
 * E_CHANGED (the answer then says restarted). */
int ub_bus_query(struct ub_bus_client *c, uint16_t op, const void *body, uint16_t len, uint32_t *ticket);
/* Only a ticket not yet admitted (QUEUED, or waiting after BUSY): ABANDONED. 0 abandoned;
 * -1 unknown or admitted; UB_BUS_E_CAPACITY its ABANDONED event has no room (32 events
 * waiting: take events, then try again).
 * Coalescing (coalesce_key != 0) replaces only the queue tail, and only a ticket of
 * the same op and key; the key names the target (e.g. edit id and parameter). */
int ub_bus_abandon(struct ub_bus_client *c, uint32_t ticket);

/* ---- one-shot report (apl_mgr power report) ------------------------------ */
/* Connect, authenticate the server, send one REPORT, close; never waits. 0 the
 * record is queued at the server's socket; -1 not delivered (the sender's owner
 * relies on its producer's retry; there is no answer). */
int ub_bus_report(const char *service, uint32_t role, uint32_t server_role,
                  uint16_t op, const void *body, uint16_t len);

/* ---- diagnostics --------------------------------------------------------- */
/* A bounded JSON writer for dump sections (keys in call order, no allocation). */
void ub_bus_json_begin(struct ub_bus_json *j, const char *key);      /* object; key 0 inside an array */
void ub_bus_json_array(struct ub_bus_json *j, const char *key);
void ub_bus_json_end(struct ub_bus_json *j);
void ub_bus_json_u32(struct ub_bus_json *j, const char *key, uint32_t v);
void ub_bus_json_i32(struct ub_bus_json *j, const char *key, int32_t v);
void ub_bus_json_u64(struct ub_bus_json *j, const char *key, uint64_t v);
void ub_bus_json_bool(struct ub_bus_json *j, const char *key, int v);
void ub_bus_json_str(struct ub_bus_json *j, const char *key, const char *v);
/* engage only: "engage ctl dump [engage|bdplay|keys|all]" and "engage ctl trace
 * [engage|bdplay] [--count N]". Returns the exit code, or -1 if argv is not ctl. */
int ub_bus_ctl_main(int argc, char **argv);
#endif
