/* The stick store: the one owner of USB stick transfers, and the model of its jobs, media and
 * domains.
 *
 * Lives in engage only and is driven by engage's single-threaded poll() loop exactly like the
 * bus (platform/bus/bus.h): the loop asks which descriptor to watch and until when, hands
 * readiness back (ub_store_watch / _deadline / _dispatch / _tick) and then takes what came of it
 * one event at a time (ub_store_next) until there is none. The store never blocks (its only
 * descriptor is a child's record pipe; it reads sysfs and never opens /dev/sdX), never sleeps,
 * never starts a thread and allocates once, at open. It never calls the owner's business code:
 * dispatch, tick, submit, changed, continue, on_request and on_session emit no event and start no
 * job (they arm work for next). The only owner functions it calls are the domain's pure hooks
 * (freeze, compose, lookup, admit_check, admit_apply, covered) and the clock: they read or change the
 * owner's own data and never call a ub_store_* or ub_bus_* function.
 *
 * One job at a time. A job is 1 or 2 runs; a run is one ufs child process
 * (platform/store/ufs_abi.h) holding the inherited usb_owner.lock. Between the two runs the owner
 * decides run 2 (JOB_BETWEEN, answered with ub_store_continue); both runs are bound to the same
 * attachment and to the same lock hold. The slot is freed only after the last child was reaped,
 * its outcome classified and its JOB_DONE taken; a child past its deadline keeps the slot
 * (OVERDUE) until it exits. Children are never killed.
 *
 * Explicit jobs (start-up reads, SSH host key, log rotation and snapshots, bundled fonts, the
 * menu's save-log action) are copied by value into the store's own pool at submit: the caller's
 * spec and strings may go away at once. A job is bound at submit to the
 * attachment generation then current, or to none, and runs, retries and continues only on it; queued
 * work whose generation is gone, a write on a stick that cannot be verified, or work not started
 * within UB_STORE_ADMIT_MS ends at once with its receipt. A dependent write (one whose content or
 * decision comes from a stick read) is run 2 of the job whose run 1 made that read. Domains (CONFIG, SUBMEM, ENCODINGS, STYLE_LOOK,
 * STYLE_YOURS) register their merge rule; the store builds their read and flush jobs and reports
 * their views and settlements as events.
 */
#ifndef UB_STORE_H
#define UB_STORE_H
#include <stddef.h>
#include <stdint.h>
#include "platform/bus/bus.h"
#include "platform/store/store_wire.h"
#include "platform/store/ufs_abi.h"

/* ---- places (created by engage at start, 0700, before any payload) ------- */
#define UB_STORE_DIR      "/tmp/.ub820/store"
#define UB_STORE_LOCK     UB_STORE_DIR "/usb_owner.lock"  /* flock; the one USB transfer owner */
#define UB_STORE_JOB_DIR  UB_STORE_DIR "/job"              /* = UB_UFS_RAM_PREFIX; changed only under the lock */
#define UB_STORE_TOOL     UB_STORE_DIR "/ufs"              /* the embedded tool, written once per engage */

/* ---- outcomes ------------------------------------------------------------ */
enum ub_store_class {
 UB_STORE_C_DURABLE = 0,  /* reads: complete on a checked attachment (mode r or v). writes: every target rename
                           * returned 0 and the check after the last one passed */
 UB_STORE_C_FAILED  = 1,  /* FAILED_BEFORE_REPLACE: no target was renamed (records or exit prove it);
                           * staging may remain; a later flush may run */
 UB_STORE_C_UNKNOWN = 2,  /* a target rename may have run unverified, or a write changed a target and another
                           * write of the job (or its run 2) did not complete: never replay blind; read the
                           * per-op classes */
 UB_STORE_C_NOT_RUN = 3,  /* never started, or run 2 refused at BETWEEN (media state, write gate, lock
                           * held elsewhere, tie unverifiable): reason says */
 UB_STORE_C_RESTORED = 4  /* a replacement began (its first rename) and was rolled back and verified: target unchanged;
                           * a fresh flush may run (scheduled like FAILED, reported apart) */
};
/* Where the bytes a flush composes from came from (a saved-destination shortcut needs TARGET). */
enum ub_store_source { UB_STORE_SRC_ABSENT = 0, UB_STORE_SRC_TARGET = 1, UB_STORE_SRC_OLD = 2, UB_STORE_SRC_LEGACY = 3 };
enum ub_store_job_kind { UB_STORE_J_READ = 1, UB_STORE_J_FLUSH = 2, UB_STORE_J_COMPOSED = 3 };
enum ub_store_domain_kind {
 UB_STORE_K_OVERLAY  = 1,  /* this run's absolute changes laid on a fresh read of the stick file */
 UB_STORE_K_DOCUMENT = 2   /* whole document; a differing stick copy is kept as "before" first */
};
#define UB_STORE_OP_STOP_ON_FAIL 1u    /* ub_store_op.flags (argv "<op>!"): the run stops unless this op ends DONE */

/* One op of a run. The strings are read at submit / continue and copied; stick under
 * UB_UFS_STICK_PREFIX, ram under UB_UFS_RAM_PREFIX (names "d0." .. "d7." are the store's own). */
struct ub_store_op {
 uint8_t op;          /* enum ub_ufs_op */
 uint8_t stage;       /* composed jobs: stage number this op belongs to (1-based), else 0 */
 uint8_t flags;       /* UB_STORE_OP_* */
 uint8_t reserved;
 const char *stick;
 const char *ram;
};
/* What a job (or its first run, for JOB_BETWEEN) did. Pointer-free, fixed layout. */
struct ub_store_result {
 uint8_t cls;                           /* enum ub_store_class */
 uint8_t reason;                        /* enum ub_store_reason */
 uint8_t runs;                          /* runs started (0..2) */
 uint8_t late;                          /* 1: ended after its deadline (OVERDUE was published) */
 uint32_t media_gen;                    /* the generation the job was admitted to and ran on; 0: no run forked */
 uint32_t job_id;
 uint8_t op_class[2][UB_UFS_OPS_MAX];   /* enum ub_ufs_class per op; 0xff = not reached */
 uint8_t op_phase[2][UB_UFS_OPS_MAX];   /* last enum ub_ufs_phase recorded per op; 0 none */
};
_Static_assert(sizeof(struct ub_store_result) == 28, "store result 28 B");

/* An explicit job, copied by value at submit (the spec and its strings may go away at once). */
struct ub_store_job_spec {
 uint8_t kind;                          /* enum ub_store_job_kind (dump and log only) */
 uint8_t startup;                       /* 1: served before every other explicit job */
 uint8_t run_count;                     /* 1 or 2 (2: JOB_BETWEEN after run 1, answered by continue) */
 uint8_t op_count;                      /* run 1: 1..UB_UFS_OPS_MAX */
 struct ub_store_op ops[UB_UFS_OPS_MAX];
 void *user;                            /* handed back in this job's events */
};

/* What one admitted STAGE or COMMIT staged: the domain owner's own unit and revision
 * numbers, opaque to the store. */
#define UB_STORE_COVER_MAX 4u
struct ub_store_cover { uint32_t unit, revision; };

/* A domain's merge rule (caller-owned, registered once before the first tick). Its hooks are
 * pure: they work on the owner's own data and never call any ub_store_* or ub_bus_* function. */
struct ub_store_domain {
 uint8_t id;                            /* enum ub_store_domain_id */
 uint8_t kind;                          /* enum ub_store_domain_kind */
 uint16_t reserved;
 const char *target;                    /* the stick file read first and written (ub_ufs_owned) */
 const char *legacy;                    /* read only when target is verified absent (layout migration), or 0 */
 const char *before;                    /* DOCUMENT: where a differing stick copy is kept (ub_ufs_owned), or 0 */
 uint32_t max_bytes;                    /* <= UB_STORE_DOMAIN_MAX */
 uint32_t debounce_ms;                  /* LATER changes become eligible this long after the last one */
 void *user;
 /* Mark this run's overlay entries as covered by a job; returns a nonzero, increasing mark. */
 uint32_t (*freeze)(void *user);
 /* Compose the file to write from the bytes run 1 read in this job (source: enum ub_store_source)
  * and the overlay up to mark. 0 write out; 1 the target already holds exactly this (only allowed
  * with source TARGET: nothing written, DURABLE); 2 DOCUMENT: keep the read bytes as `before` first
  * (stop-on-fail), then write out; < 0 cannot compose. */
 int (*compose)(void *user, uint32_t mark, const uint8_t *base, uint32_t n, int source,
                uint8_t *out, uint32_t cap, uint32_t *used);
 /* STORE_GET: the value for key from the view (current = 1) or defaults (0), overlay on top.
  * Returns the value length (<= cap), or -1 for an invalid key. */
 int (*lookup)(void *user, const uint8_t *key, uint16_t key_len, int current, uint8_t *out, uint16_t cap);
 /* STORE_STAGE_* and STORE_COMMIT_* delta (bdplay's domains only; 0 elsewhere; the three hooks are all
  * set or all 0). check: validate and keep the decoded delta, no effect; 0 valid, else enum
  * ub_store_refuse. apply: called only after the bus admitted the change (ub_bus_done or ub_bus_defer
  * returned 0), in the same ub_store_on_request; infallible. It stages every unit of the delta (bumping
  * each unit's revision) and writes the units it staged with their new revisions into cover; returns
  * their number, 1..UB_STORE_COVER_MAX (anything else is a hook defect: a COMMIT's ref then never
  * settles SAVED). origin is advisory (logged): this run's changes go onto whatever stick is verified
  * next. covered: called by the freeze, right after freeze(), once per pending COMMIT: 1 when
  * every unit still has the given revision (the freeze copied exactly this commit's values), 0 when a
  * newer stage or commit replaced one (the commit settles NOT_SAVED, W_SUPERSEDED at once); any other
  * answer settles it NOT_SAVED, W_COMPOSE. */
 int      (*admit_check)(void *user, const uint8_t *delta, uint16_t len, const struct ub_bus_media_ref *origin);
 unsigned (*admit_apply)(void *user, struct ub_store_cover cover[UB_STORE_COVER_MAX]);
 int      (*covered)(void *user, const struct ub_store_cover *cover, unsigned n);
};

/* ---- the store object ---------------------------------------------------- */
#define UB_STORE_STORAGE   32768u
#define UB_STORE_QUEUE     8u          /* explicit jobs waiting (the pool holds one more: the active one) */
#define UB_STORE_RUN_MS    10000u      /* deadline per run (<= 1 MiB through the tool) */
#define UB_STORE_DOMAIN_MAX (96u * 1024u)   /* the largest domain file: SUBMEM 96 KiB, the others 64 KiB */
#define UB_STORE_ADMIT_MS  10000u      /* latency policy: an explicit job not started within it ends, W_LATE with late 0 */
struct ub_store { uint64_t opaque[UB_STORE_STORAGE / 8u]; };
_Static_assert(sizeof(struct ub_store) == UB_STORE_STORAGE, "store storage");

struct ub_store_cfg {
 uint32_t firmware;                     /* the player's storage set (storage_set.h), 0 none; the
                                         * field keeps its frozen name, the gates are not per firmware */
 const uint32_t *write_firmwares;       /* the write gate: storage sets whose scenario passed (write_gate.h) */
 unsigned write_firmware_count;         /* 0 = reads and RAM only everywhere */
 const uint32_t *raw_firmwares;         /* the raw gate (write_gate.h): raw /dev/sdX reads allowed; empty = none.
                                         * Without it: no probe, mode-r reads only, no write (write => raw) */
 unsigned raw_firmware_count;
 const uint8_t *tool; uint32_t tool_size;
 struct ub_bus_server *bus;             /* engage.sock (settle, publish STATE); 0 in unit tests */
 ub_bus_now_fn now; void *now_ctx;      /* pure */
};
/* Once per engage incarnation. 0 ready; -1 places not 0700/ours or scratch unavailable (store
 * unavailable: reads and writes refused, logged once). Creates UB_STORE_LOCK if missing (one inode per
 * boot: nobody unlinks or replaces it), takes no lock and starts no job. */
int  ub_store_open(struct ub_store *s, const struct ub_store_cfg *cfg);
/* Closes its descriptors, releases the scratch and wipes the object; no event; children are never
 * killed (a running one keeps usb_owner.lock until it exits). */
void ub_store_close(struct ub_store *s);
int  ub_store_domain_add(struct ub_store *s, const struct ub_store_domain *d);   /* 0 / -1 */

/* Loop integration: at most one descriptor (the running child's record pipe). */
unsigned ub_store_watch(const struct ub_store *s, struct ub_bus_watch *w, unsigned cap);
/* The next ub_store_tick, ms; 0 while work for ub_store_next remains (an event, readiness, an armed
 * tick, a job that may start now). */
uint64_t ub_store_deadline(const struct ub_store *s);
/* Both only arm work for ub_store_next. tick also runs ub_bus_blob_reap() at open and once per
 * second, unconditionally (never gated on usb_owner.lock, also in LOCKED_OUT and OVERDUE). */
void ub_store_dispatch(struct ub_store *s, int fd, short revents);
void ub_store_tick(struct ub_store *s);

enum ub_store_ev_kind {
 UB_STORE_EV_JOB_BETWEEN    = 1, /* u.job: job_id, user, res (run 1); answer with ub_store_continue before the
                                  * next ub_store_next (else the job ends FAILED, W_COMPOSE); run 1's RAM
                                  * outputs stay under the lock until then */
 UB_STORE_EV_JOB_DONE       = 2, /* u.job: job_id, user, res; the job's RAM outputs stay under the lock until the
                                  * next ub_store_next, then they are deleted and the slot is free. A read op's
                                  * DONE/ABSENT holds only if the store's sample at this event still shows the
                                  * job's generation; else the op is CONTINUITY (13), W_CONTINUITY, output gone */
 UB_STORE_EV_DOMAIN_VIEWED  = 3, /* domain, source, verified; u.view: media_gen (0: not current any more),
                                  * bytes (borrowed until the next ub_store_* call), n (0 with source ABSENT: an
                                  * absent file); checked against its own generation at this event */
 UB_STORE_EV_DOMAIN_SETTLED = 4  /* domain; u.settled: mark (0: no job ran; every entry kept), saved (enum
                                  * ub_store_saved; SAVED drops entries <= mark), reason, media_gen */
};
struct ub_store_event {
 uint8_t kind, domain, source, verified;
 union {
  struct { uint32_t job_id; void *user; struct ub_store_result res; } job;
  struct { uint32_t media_gen, n; const uint8_t *bytes; } view;
  struct { uint32_t mark, media_gen; int32_t saved, reason; } settled;
 } u;
};
/* Returns 1 with one event in *ev; 0 when there is none left. The owner calls it until 0 after
 * every dispatch, tick, submit, changed, continue and on_request. It first retires what the
 * previous event lent (a JOB_DONE's files and slot, an unanswered JOB_BETWEEN, a view's bytes),
 * then reports, then advances the store (records, reaping, deadlines, the media machine, the fence,
 * scheduling, forking the next run). */
int ub_store_next(struct ub_store *s, struct ub_store_event *ev);

/* Explicit jobs. 0 admitted (*job_id set; exactly one JOB_DONE follows: with no readable attachment at
 * once, NOT_RUN with the state's reason; a job whose generation ends before it starts NOT_RUN
 * W_CONTINUITY; not started within UB_STORE_ADMIT_MS NOT_RUN W_LATE, late 0); -1 refused: pool full
 * (UB_STORE_QUEUE waiting), an invalid op or path (a WRITE or MKDIR not at an owned destination,
 * ub_ufs_owned), a RAM path another accepted job names or one of the store's own; -2 refused: run 1 contains a WRITE or MKDIR op while the write gate is closed.
 * The gate is derived from the opcodes (ub_ufs_op_writes) and enforced again for run 2 (a gated
 * run 2 ends the job NOT_RUN, W_GATE, after run 1's results are kept) and before every fork. */
int  ub_store_submit(struct ub_store *s, const struct ub_store_job_spec *spec, uint32_t *job_id);
enum ub_store_cont { UB_STORE_CONT_RUN = 0, UB_STORE_CONT_DONE = 1, UB_STORE_CONT_ABORT = 2 };
/* The answer to JOB_BETWEEN: RUN with ops2 (copied; the same path rules; run 2 forks only on run 1's
 * generation), DONE (nothing more to do), ABORT (W_COMPOSE). The class comes from the one reducer:
 * with no write in run 1, DONE ends DURABLE and ABORT FAILED. 0 taken; -1 no
 * such question or invalid ops2 (the question stays open). */
int  ub_store_continue(struct ub_store *s, uint32_t job_id, int decision,
                       const struct ub_store_op *ops2, uint8_t op_count2);
/* An in-process producer changed a domain's overlay (CONFIG, STYLE_*): LATER waits debounce_ms,
 * NOW is eligible at once. A flush trigger (playback end, reset) is changed(..., NOW). */
void ub_store_changed(struct ub_store *s, uint8_t domain, unsigned urgency);

/* engage.sock glue: STORE family requests (answered inside the call), session ends, the STATE topic. */
void     ub_store_on_request(struct ub_store *s, struct ub_bus_call *call);
void     ub_store_on_session(struct ub_store *s, uint32_t session, const struct ub_bus_peer *peer, int end);
uint16_t ub_store_render_state(void *store, uint16_t topic, uint32_t *rev, uint8_t *body, uint16_t cap);   /* pure */

/* Reads for engage's own owners (pure). */
void ub_store_status(const struct ub_store *s, struct ub_store_state_hdr *out);
void ub_store_media_ref(const struct ub_store *s, struct ub_bus_media_ref *out);   /* none unless READABLE or VERIFIED */
int  ub_store_write_enabled(const struct ub_store *s);   /* this storage set is in the write gate (and the raw gate) */
void ub_store_dump(const struct ub_store *s, struct ub_bus_json *j);
#endif
