/* The stick store (its interface and model: platform/store/store.h).
 *
 * Execution model. The store runs on engage's single thread, driven by engage's loop exactly like
 * the bus: nothing in the store calls owner code on its own stack. dispatch, tick, submit, changed,
 * continue, on_request and on_session only record readiness or change store state; every owner
 * notification (JOB_BETWEEN, JOB_DONE, DOMAIN_VIEWED, DOMAIN_SETTLED) is pulled by the owner through
 * ub_store_next, with no store frame on its stack. The only owner functions called from here are a
 * domain's pure hooks (freeze, compose, lookup, admit_check, admit_apply, covered) and the clock; a hook that
 * calls back into the store is refused and counted (hook_defects). engage only waits on pipes: the
 * store's one descriptor is a child's record pipe, its lock is taken LOCK_NB, it reads sysfs only and
 * never opens /dev/sdX (every raw disk read happens in the ufs child).
 *
 * Raw access is gated per storage set apart from writes (raw_firmwares; write
 * => raw): with raw off no probe is ever scheduled, reads run at once in mode r and nothing forks in
 * mode v. The lock file is created at open and never unlinked (one inode per boot, shared with
 * the bdplay picker and external tools). Writes and folders go only to owned destinations.
 *
 * One slot, one job, one or two runs; a run is one ufs child (tools/ufs/ufs3.c) holding the job's
 * usb_owner.lock description at fd 4 and the write end of the run's record pipe at fd 3. A child is
 * never killed; past its deadline it keeps the slot (OVERDUE) until it exits. Explicit jobs live in
 * a pool of UB_STORE_QUEUE + 1 slots, copied by value at submit, and stay in their slot until their
 * JOB_DONE was taken.
 *
 * One generation per job. An
 * internal epoch advances on every T1: any change of the sysfs identity (removal included) and every
 * live child's report of another identity (MM_BRACKET, MM_DISKS, MM_KERNEL). An explicit job is bound at
 * admission (submit) to the epoch then current, or to none, and never to another (G1). Every fork goes
 * through launch() (G2): under the lock, after a sample, on the job's own generation, while the run is
 * eligible and (leaving the queue) before its admission deadline. retire() ends queued work whose
 * generation is gone, a write on a permanent T4 stick, or work past UB_STORE_ADMIT_MS, on every pass (G3).
 * Only a first-run mode-r T6 attempt yields to the queue; exec retries stay in the runner (G4). Each pool
 * slot owns its receipt (G3), decided by one reducer (reduce). Evidence (T2-T6, views, a read's DONE or
 * ABSENT, BETWEEN) is used only after a fresh sample: at the reap and at the handover in emit() (G5). The
 * fence runs on every pass and a pass that creates an event reports progress (G8).
 *
 * Records are parsed and runs classified only through the record grammar the tool emits through
 * (platform/store/ufs_grammar.h): one linear state machine per op; out-of-order or contradictory
 * evidence is a gap, after which only ops that ended before it keep their class; a run verifies
 * its attachment (T2) only when it is complete and exited 0.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <dirent.h>
#include <stdlib.h>
#include <poll.h>
#include <unistd.h>
#include "platform/store/store.h"
#include "platform/store/ident.h"
#include "platform/store/ufs_grammar.h"
#include "platform/bus/blob.h"

#ifdef UB_HOST_TEST
const char *ub_store_root = "";                 /* sysfs root of the identity */
#define ST_ROOT ub_store_root
#else
#define ST_ROOT ""
#endif

enum { K_NONE = 0, K_EXPLICIT, K_PROBE, K_FLUSH, K_READ };
enum { JS_FREE = 0, JS_QUEUED, JS_ACTIVE, JS_DONE, JS_EMITTED };
enum { SRC_OWNER = 0, SRC_CHILD = 1, SRC_PROBE = 2 };   /* who saw a ring transition */
enum { SL_IDLE = 0, SL_RUNNING, SL_OVERDUE, SL_BETWEEN, SL_SETTLING, SL_LOCKED_OUT };
enum { ANS_NONE = 0, ANS_RUN, ANS_DONE, ANS_ABORT };
#define ST_REFS 16u
#define ST_SEQS 32u
#define ST_RING 64u
#define ST_POOL (UB_STORE_QUEUE + 1u)
#define PATHSZ (UB_UFS_PATH_MAX + 1u)
#define SCRATCH_HALF (UB_STORE_DOMAIN_MAX + 1u)

struct st_ops {                    /* one run's ops, strings copied */
 uint8_t count;
 struct { uint8_t op, flags; } o[UB_UFS_OPS_MAX];
 char stick[UB_UFS_OPS_MAX][PATHSZ], ram[UB_UFS_OPS_MAX][PATHSZ];
};
struct st_job {                    /* a pool slot: admission record (G1), attempts (G4), its receipt (G3) */
 uint8_t state, kind, startup, run_count;
 uint8_t attempts, admit_reason, handed1, inc, inc_cls, pad[3];
 uint32_t id, gen;                 /* gen: the generation admitted to, 0 none; written once at submit */
 uint64_t admitted_at;
 void *user;
 struct st_ops run1;
 struct ub_store_result res;       /* the last attempt's per-op result, then the receipt */
};
struct st_dom {
 const struct ub_store_domain *d;
 uint8_t dirty, urgency, unknown_held, current, verified, need_v_read, source, in_flight, backoff, notified, failed14, after;
 uint8_t ev_stale, ev_viewed, ev_settled, view_src, view_verified;
 uint32_t view_gen, view_rev, view_n, mark;
 uint32_t set_mark, set_gen; int32_t set_saved, set_reason;
 uint64_t last_change, retry_at;
};
/* A deferred COMMIT's receipt: one table for every domain (only COMMIT_SUBMEM defers), with
 * what its admission staged. cover_ok 0: the domain reported no valid coverage: never marked. */
struct st_ref {
 struct ub_bus_ref ref;
 uint32_t mark;
 uint8_t used, dom, cover_n, cover_ok;
 struct ub_store_cover cover[UB_STORE_COVER_MAX];
};
struct st {
 uint32_t magic;
 struct ub_store_cfg cfg;
 int usable, write_enabled, raw_enabled, write_dropped, tool_written;
 uint32_t hook_defects; int in_hook;
 /* media */
 uint8_t mstate, probe_out, first_probe_done, probe_step, t6_step, reason;
 uint8_t probe_slow;                       /* the armed probe retry is the 30 s one (past the fast schedule) */
 uint8_t gen_verified;                     /* this generation reached VERIFIED once (T2) */
 struct ub_ufs_media id;                    /* sysfs part; the volume only once pinned at T2 */
 uint32_t epoch;
 uint64_t boot, probe_at, t6_at;
 struct { uint64_t t, since; uint32_t gen; uint8_t from, to, mm, src; } ring[ST_RING];
 uint64_t ring_n, last_sample;              /* ring_n: every entry's seq is its index in it */
 uint64_t fork_cutoff;                      /* a job leaving the queue: its admission deadline, else 0 */
 uint8_t probe_boosted;                     /* one probe brought forward per UB_STORE_ADMIT_MS */
 uint64_t probe_boost_at;
 /* the active slot */
 uint8_t slot, kind, run, late, tool_retry, mode, answer, ev_between, emitted_between, r2_reaped, ans_done;
 int dom, ix;                               /* internal job's domain; explicit job's pool slot (-1) */
 int emitted_ix;                            /* the pool slot whose JOB_DONE was last emitted, -1 none */
 struct ub_store_result res;
 pid_t pid;
 int pipe, lockfd;
 uint32_t token, job_epoch, internal_seq;
 struct ub_ufs_media job_media;
 uint64_t deadline, reap_next;
 uint8_t rbuf[UB_UFS_RECORD_BYTES], rgot, verified;
 struct ub_ufs_gram g;                      /* the run, parsed by the tool's own grammar */
 uint64_t lock_retry_at;                    /* LOCKED_OUT: the next lock attempt */
 struct st_ops ij;                          /* an internal job's run 1 */
 struct st_ops run2;                        /* the active job's run 2 */
 uint32_t mark;
 /* readiness */
 uint8_t tick_armed, pipe_ready, kick;
 /* pool */
 struct st_job pool[ST_POOL];
 uint32_t next_id;
 /* domains */
 struct st_dom dom_t[UB_STORE_D_MAX];
 struct { uint32_t session, domain, seq; } seqs[ST_SEQS];
 struct st_ref refs[ST_REFS];
 uint32_t superseded, cover_defects;        /* refs settled at a freeze: W_SUPERSEDED; W_COMPOSE (dump) */
 uint32_t state_rev;
 uint64_t last_tick, last_reap;
 uint8_t *scratch;                          /* 2 x SCRATCH_HALF, mapped once at open */
};
_Static_assert(sizeof(struct st) <= sizeof(struct ub_store), "store state fits the caller's storage");
#define ST_MAGIC 0x55425354u
#define UB_STORE_LOCK_RETRY_MS 250u                 /* LOCKED_OUT: one lock attempt per this */

static struct st *S(struct ub_store *s) { return (struct st *)(void *)s->opaque; }
static const struct st *CS(const struct ub_store *s) { return (const struct st *)(const void *)s->opaque; }
static uint64_t now(const struct st *t) { return t->cfg.now(t->cfg.now_ctx); }
/* An entry point called from inside a pure hook: refused (a defect of that hook). */
static int reentered(struct st *t) { if (t->in_hook) { t->hook_defects++; return 1; } return 0; }
static void publish(struct st *t) { t->state_rev++; if (t->cfg.bus) ub_bus_publish(t->cfg.bus, UB_STORE_TOPIC_STATE); }

/* ---- places and paths --------------------------------------------------------------------------- */
static int dir_ok(const char *path) {
 struct stat st;
 int fd;
 mkdir(path, 0700);
 fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
 if (fd < 0) return 0;
 if (fstat(fd, &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0777) != 0700) { close(fd); return 0; }
 close(fd);
 return 1;
}
/* The tool's path grammar (tools/ufs/ufs3.c path_ok): prefix, components [A-Za-z0-9._-]{1,64}, not
 * "." or "..", room for a 4-byte suffix. */
static int path_ok(const char *p, const char *pre) {
 size_t n, comp = 0, k = strlen(pre);
 if (!p || strncmp(p, pre, k)) return 0;
 n = strlen(p);
 if (n + 4 > UB_UFS_PATH_MAX) return 0;
 for (const char *c = p + k;; c++) {
  if (*c == '/' || !*c) {
   if (!comp || (comp <= 2 && c[-1] == '.' && (comp == 1 || c[-2] == '.'))) return 0;
   comp = 0;
   if (!*c) return 1;
   continue;
  }
  if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '.' || *c == '_' || *c == '-')) return 0;
  if (++comp > 64) return 0;
 }
}
/* RAM names "d0." .. "d7." are the domains' own; a name ending ".ufs" is the tool's temporary of
 * another name (ram_store writes <path>.ufs and renames it), so no job may name one. */
static int reserved_ram(const char *p) {
 const char *b = p + sizeof UB_UFS_RAM_PREFIX - 1;
 size_t n = strlen(p);
 return (b[0] == 'd' && b[1] >= '0' && b[1] <= '7' && b[2] == '.') || (n >= 4 && !strcmp(p + n - 4, ".ufs"));
}
static int reads_into(const struct st_ops *o, const char *p) {
 for (unsigned i = 0; i < o->count; i++)
  if ((o->o[i].op == UB_UFS_OP_READ || o->o[i].op == UB_UFS_OP_LOAD) && !strcmp(o->ram[i], p)) return 1;
 return 0;
}
static int ops_name(const struct st_ops *o, const char *p) {
 for (unsigned i = 0; i < o->count; i++) if (o->ram[i][0] && !strcmp(o->ram[i], p)) return 1;
 return 0;
}
/* Is p a RAM path some accepted job other than pool slot `except` names? */
static int ram_taken(const struct st *t, const char *p, int except) {
 for (unsigned i = 0; i < ST_POOL; i++) {
  if ((int)i == except || t->pool[i].state == JS_FREE) continue;
  if (ops_name(&t->pool[i].run1, p)) return 1;
  if (t->kind == K_EXPLICIT && t->ix == (int)i && ops_name(&t->run2, p)) return 1;
 }
 return 0;
}
/* Validates and copies ops into o: known opcodes, the paths each needs, RAM paths not reserved and
 * not named by another accepted job; within the job (with `earlier`, run 1 when copying run 2) a
 * path is read into at most once, so no failed read can delete an earlier read's bytes, while a
 * read's output may be a later write's input. 0 / -1. */
static int ops_copy(const struct st *t, struct st_ops *o, const struct ub_store_op *ops, unsigned count, int self,
                    const struct st_ops *earlier) {
 struct st_ops tmp;
 if (!count || count > UB_UFS_OPS_MAX) return -1;
 memset(&tmp, 0, sizeof tmp);
 for (unsigned i = 0; i < count; i++) {
  const struct ub_store_op *x = &ops[i];
  int needs_ram = x->op == UB_UFS_OP_READ || x->op == UB_UFS_OP_LOAD || x->op == UB_UFS_OP_WRITE;
  if (x->op < UB_UFS_OP_PROBE || x->op > UB_UFS_OP_MKDIR || (x->flags & ~UB_STORE_OP_STOP_ON_FAIL)) return -1;
  if ((needs_ram || x->op == UB_UFS_OP_MKDIR) && !path_ok(x->stick, UB_UFS_STICK_PREFIX)) return -1;
  if (ub_ufs_op_writes(x->op) && !ub_ufs_owned(x->stick)) return -1;   /* owned destinations only */
  if (needs_ram && (!path_ok(x->ram, UB_UFS_RAM_PREFIX) || reserved_ram(x->ram) || ram_taken(t, x->ram, self))) return -1;
  if ((x->op == UB_UFS_OP_READ || x->op == UB_UFS_OP_LOAD) && (reads_into(&tmp, x->ram) || (earlier && reads_into(earlier, x->ram))))
   return -1;
  tmp.o[i].op = x->op; tmp.o[i].flags = x->flags;
  if (needs_ram || x->op == UB_UFS_OP_MKDIR) snprintf(tmp.stick[i], PATHSZ, "%s", x->stick);
  if (needs_ram) snprintf(tmp.ram[i], PATHSZ, "%s", x->ram);
  tmp.count = (uint8_t)(i + 1);
 }
 tmp.count = (uint8_t)count;
 *o = tmp;
 return 0;
}
static int ops_write(const struct st_ops *o) {
 for (unsigned i = 0; i < o->count; i++) if (ub_ufs_op_writes(o->o[i].op)) return 1;
 return 0;
}
static void unlink_ram(const char *p) {
 char q[PATHSZ + 8];
 if (!p[0] || strncmp(p, UB_UFS_RAM_PREFIX, sizeof UB_UFS_RAM_PREFIX - 1)) return;
 unlink(p);
 snprintf(q, sizeof q, "%s.ufs", p);
 unlink(q);
}
/* At a start, lock held (no child of any engage alive): every file in job/ that no accepted job
 * names goes (left by a dead engage, a failed run, a caller; the domains' own files included). */
static void sweep(const struct st *t) {
 DIR *d = opendir(UB_STORE_JOB_DIR);
 struct dirent *e;
 char p[PATHSZ + 64];
 if (!d) return;
 while ((e = readdir(d))) {
  int named = 0;
  size_t k;
  if (e->d_name[0] == '.' && (!e->d_name[1] || (e->d_name[1] == '.' && !e->d_name[2]))) continue;
  snprintf(p, sizeof p, "%s%s", UB_UFS_RAM_PREFIX, e->d_name);
  k = strlen(p);
  if (k > 4 && !strcmp(p + k - 4, ".ufs")) p[k - 4] = 0;     /* a tool's temp belongs to its file */
  named = ram_taken(t, p, -1);
  snprintf(p, sizeof p, "%s%s", UB_UFS_RAM_PREFIX, e->d_name);
  if (!named) unlink(p);
 }
 closedir(d);
}

/* ---- the media machine ------------------------------------------------------------------------- */
static const uint32_t backoff_ms[] = {250, 500, 1000, 2000, 5000, 30000};   /* T3 */
#define BACKOFF_LAST 5u
static void ring(struct st *t, uint8_t from, uint8_t to, uint8_t mm, uint8_t src, uint64_t since) {
 unsigned i = (unsigned)(t->ring_n % ST_RING);
 t->ring[i].t = now(t); t->ring[i].since = since; t->ring[i].gen = t->epoch;
 t->ring[i].from = from; t->ring[i].to = to; t->ring[i].mm = mm; t->ring[i].src = src;
 t->ring_n++;
 publish(t);
}
static uint8_t reason_of_state(const struct st *t) {
 switch (t->mstate) {
 case UB_STORE_M_NONE: return UB_STORE_W_NO_MEDIA;
 case UB_STORE_M_AMBIGUOUS: return UB_STORE_W_AMBIGUOUS;
 case UB_STORE_M_UNREADABLE: return UB_STORE_W_UNREADABLE;
 case UB_STORE_M_READABLE: return t->probe_out == UB_UFS_MM_UNVERIFIABLE ? UB_STORE_W_UNVERIFIABLE : UB_STORE_W_CONTINUITY;
 default: return UB_STORE_W_NONE;
 }
}
static int readable(const struct st *t) { return t->mstate == UB_STORE_M_READABLE || t->mstate == UB_STORE_M_VERIFIED; }
static int job_live(const struct st *t) { return readable(t) && t->job_epoch && t->job_epoch == t->epoch; }
/* The T6 read hold of this generation ends (a T1, a T2, a passing check): reads may run again. */
static void t6_release(struct st *t) { t->t6_at = 0; t->t6_step = 0; }
static void probe_arm(struct st *t, int reset) {
 if (reset) t->probe_step = 0;
 t->probe_slow = t->probe_step >= BACKOFF_LAST;
 t->probe_at = now(t) + backoff_ms[t->probe_step];
 if (t->probe_step < BACKOFF_LAST) t->probe_step++;
}
/* T1: a new epoch, whatever the states (removal and READABLE(A) -> READABLE(B) included). */
static void t1(struct st *t, const struct ub_ufs_media *k, uint8_t to, uint8_t src, uint64_t since) {
 uint8_t from = t->mstate;
 if (!++t->epoch) t->epoch = 1;
 memset(&t->id, 0, sizeof t->id);
 if (to == UB_STORE_M_READABLE) t->id = *k;                  /* sysfs part only: no volume until T2 */
 t->mstate = to;
 t->probe_out = 0; t->first_probe_done = 0; t->probe_step = 0; t->probe_slow = 0; t->gen_verified = 0; t->probe_at = now(t);
 t6_release(t);
 for (unsigned i = 0; i < UB_STORE_D_MAX; i++) {
  struct st_dom *d = &t->dom_t[i];
  if (!d->d) continue;
  d->ev_stale = 1; d->ev_viewed = 0;
  d->current = 0; d->verified = 0; d->need_v_read = 0; d->unknown_held = 0; d->failed14 = 0; d->notified = 0;
  d->retry_at = 0; d->backoff = 0;                          /* the old attachment's backoff is not this one's */
 }
 t->reason = reason_of_state(t);
 ring(t, from, to, 0, src, since);
}
/* The sysfs sample: T1 on any change. force: a live child reported another identity (G7), whatever this
 * sample shows. Every sample's time is kept: an owner-seen T1 records the last sample that still showed
 * the old state (`since`), so the kernel change lies in (since, t]. */
static void sample(struct st *t, int force) {
 struct ub_ufs_media k;
 uint64_t prev = t->last_sample;
 int st = ub_ident_sysfs(ST_ROOT, &k);
 uint8_t to = st == UB_IDENT_NONE ? UB_STORE_M_NONE : st == UB_IDENT_AMBIGUOUS ? UB_STORE_M_AMBIGUOUS :
              st == UB_IDENT_UNREADABLE ? UB_STORE_M_UNREADABLE : UB_STORE_M_READABLE;
 int changed = force || (to == UB_STORE_M_READABLE ? !readable(t) || !ub_ident_sysfs_same(&t->id, &k) : t->mstate != to);
 t->last_sample = now(t);
 if (changed) t1(t, &k, to, force ? SRC_CHILD : SRC_OWNER, force ? 0 : prev);
}
/* G5: evidence is used only right after an owner sample. */
static int live_now(struct st *t) { sample(t, 0); return job_live(t); }
/* G7: a live run recorded MM_BRACKET, MM_DISKS or MM_KERNEL: T1 even if this sample shows the old
 * identity; the probe keeps its step and is armed after it, never at once (no probe loop). */
static void child_t1(struct st *t) {
 uint8_t step = t->probe_step;
 sample(t, 1);
 t->probe_step = step;
 probe_arm(t, 0);
}
/* T2: a probe of this epoch passed with its volume: pinned for every later mode-v run. */
static void t2(struct st *t) {
 t->id.flags |= UB_UFS_ID_VOLUME;
 t->id.fs = t->g.probe_fs; t->id.vol_lba = t->g.vol_lba; t->id.vbr_digest = t->g.vol_digest;
 t->probe_out = 0; t->probe_step = 0;
 t6_release(t);
 for (unsigned i = 0; i < UB_STORE_D_MAX; i++) {
  struct st_dom *d = &t->dom_t[i];
  if (!d->d || (d->verified && !d->failed14)) continue;
  if (d->current) d->ev_stale = 1;
  d->ev_viewed = 0;
  d->need_v_read = 1; d->current = 0; d->failed14 = 0;      /* a verified read before this domain's flush */
 }
 t->mstate = UB_STORE_M_VERIFIED;
 t->reason = UB_STORE_W_NONE;
 t->gen_verified = 1;
 ring(t, UB_STORE_M_READABLE, UB_STORE_M_VERIFIED, 0, SRC_PROBE, 0);
}
/* A check of a live run failed with mm, the identity unchanged (MM_VENDOR, MM_ANCHOR, MM_RAW; T3-T6):
 * an identity change never comes here (G7, after_run). */
static void check_failed(struct st *t, uint8_t mm, int probe_job) {
 if (t->mstate == UB_STORE_M_VERIFIED) {                     /* T5: views stay current */
  t->probe_out = mm;
  probe_arm(t, 1);
  t->mstate = UB_STORE_M_READABLE;
  t->reason = UB_STORE_W_CONTINUITY;
  ring(t, UB_STORE_M_VERIFIED, UB_STORE_M_READABLE, mm, SRC_PROBE, 0);
  return;
 }
 if (!probe_job) return;
 t->probe_out = mm;
 if (mm == UB_UFS_MM_UNVERIFIABLE) t->probe_at = ~0ull;      /* T4: no retry until T1 */
 else probe_arm(t, 0);                                        /* T3 */
 t->reason = reason_of_state(t);
 publish(t);
}
/* The hold rule: may a read job run now? */
static int reads_allowed(const struct st *t) {
 if (t->t6_at && now(t) < t->t6_at) return 0;                /* T6: the mount is not there yet */
 if (t->mstate == UB_STORE_M_VERIFIED) return 1;
 if (t->mstate != UB_STORE_M_READABLE) return 0;
 if (!t->raw_enabled) return 1;                              /* no raw reads here: no probe to wait for */
 return t->probe_out == UB_UFS_MM_UNVERIFIABLE || t->probe_out == UB_UFS_MM_RAW;   /* T4, raw unusable */
}
static void t6_arm(struct st *t) {
 t->t6_at = now(t) + backoff_ms[t->t6_step];
 if (t->t6_step < BACKOFF_LAST) t->t6_step++;
}

/* ---- the runner ------------------------------------------------------------------------------------ */
static const char *op_name(uint8_t op) {
 switch (op) { case UB_UFS_OP_PROBE: return "probe"; case UB_UFS_OP_READ: return "read"; case UB_UFS_OP_LOAD: return "load";
 case UB_UFS_OP_WRITE: return "write"; default: return "mkdir"; }
}
static struct st_ops *run_ops(struct st *t) {
 if (t->run) return &t->run2;
 return t->kind == K_EXPLICIT ? &t->pool[t->ix].run1 : &t->ij;
}
static int tool_write(struct st *t) {
 char tmp[sizeof UB_STORE_TOOL + 8];
 int fd;
 uint32_t done = 0;
 snprintf(tmp, sizeof tmp, "%s.tmp", UB_STORE_TOOL);
 unlink(tmp);
 fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0700);
 if (fd < 0) return -1;
 while (done < t->cfg.tool_size) {
  ssize_t w = write(fd, t->cfg.tool + done, t->cfg.tool_size - done);
  if (w < 0 && errno == EINTR) continue;
  if (w <= 0) { close(fd); unlink(tmp); return -1; }
  done += (uint32_t)w;
 }
 if (close(fd) || rename(tmp, UB_STORE_TOOL)) { unlink(tmp); return -1; }
 t->tool_written = 1;
 return 0;
}
/* Child side: fd 3 the pipe, fd 4 the lock, every other descriptor above 2 closed (/proc/self/fd,
 * else the RLIMIT_NOFILE range when the listing failed), default signals, empty mask; _exit(127)
 * before execve if any of it fails. (A copy of platform/os/sys.c's ub_child_sanitize with a
 * keep-set, which that one does not have.) */
static void child(int wfd, int lockfd, char *const argv[]) {
 static char *const envp[] = {(char *)"LD_LIBRARY_PATH=/usr/X11R6/lib:/usr/dtvrec/lib:/lib:/usr/lib:/usr/local/lib", 0};
 struct sigaction sa;
 sigset_t none;
 int a = fcntl(wfd, F_DUPFD, 10), b = fcntl(lockfd, F_DUPFD, 10);
 if (a < 0 || b < 0 || dup2(a, UB_UFS_FD_RECORDS) < 0 || dup2(b, UB_UFS_FD_LOCK) < 0) _exit(127);
 if (fcntl(UB_UFS_FD_RECORDS, F_SETFD, 0) || fcntl(UB_UFS_FD_LOCK, F_SETFD, 0)) _exit(127);
 {
  DIR *d = opendir("/proc/self/fd");
  int incomplete = 1;
  if (d) {
   struct dirent *e;
   int dfd = dirfd(d);
   errno = 0;
   while ((e = readdir(d))) {
    int fd = e->d_name[0] >= '0' && e->d_name[0] <= '9' ? atoi(e->d_name) : -1;
    if (fd > 4 && fd != dfd) close(fd);
    errno = 0;
   }
   incomplete = errno != 0;
   closedir(d);
  }
  if (incomplete) {
   struct rlimit lim;
   if (getrlimit(RLIMIT_NOFILE, &lim) || lim.rlim_max == RLIM_INFINITY || lim.rlim_max > 1048576) _exit(127);
   for (rlim_t fd = 5; fd < lim.rlim_max; fd++) close((int)fd);
  }
 }
 memset(&sa, 0, sizeof sa);
 sa.sa_handler = SIG_DFL;
 for (int sig = 1; sig < NSIG; sig++) sigaction(sig, &sa, 0);
 sigemptyset(&none);
 if (sigprocmask(SIG_SETMASK, &none, 0)) _exit(127);
 execve(UB_STORE_TOOL, argv, envp);
 _exit(127);
}
#ifdef UB_HOST_TEST
void (*ub_store_test_at_fork)(void);          /* called in fork_run() right before its last check */
int ub_store_test_fork_fail;                  /* the next fork_run() fails once, as a fork error would */
#endif
/* Forks the current run. 0 forked; -2 a write op with the gate closed (the runner's invariant); -1 no tool;
 * -3 the admission deadline passed (fork_cutoff). */
static int fork_run(struct st *t) {
 struct st_ops *o = run_ops(t);
 unsigned c = 0;
 char *argv[6 + 3 * UB_UFS_OPS_MAX], tok[9], hex[UB_UFS_MEDIA_HEX + 1], mode[2], names[UB_UFS_OPS_MAX][8];
 uint8_t raw[UB_UFS_MEDIA_BYTES];
 int fds[2];
 if (ops_write(o) && !t->write_enabled) return -2;
 if (!t->tool_written && tool_write(t)) return -1;
 t->token = (uint32_t)(now(t) * 2654435761u) ^ (uint32_t)getpid() ^ (++t->internal_seq << 20);
 if (!t->token) t->token = 1;
 snprintf(tok, sizeof tok, "%08x", t->token);
 ub_ufs_media_put(raw, &t->job_media);                         /* the pinned attachment */
 ub_ufs_hex_put(hex, raw);
 hex[UB_UFS_MEDIA_HEX] = 0;
 /* mode v: writes, the probe, every flush, and reads once VERIFIED (the volume is pinned then) */
 t->mode = (ops_write(o) || t->kind == K_PROBE || t->kind == K_FLUSH ||
            (t->mstate == UB_STORE_M_VERIFIED && (t->job_media.flags & UB_UFS_ID_VOLUME))) ? UB_UFS_MODE_VERIFIED : UB_UFS_MODE_READABLE;
 if (t->mode == UB_UFS_MODE_VERIFIED && !t->raw_enabled) return -2;  /* the raw gate: no mode v (an invariant) */
 if (t->mode == UB_UFS_MODE_VERIFIED && !(t->job_media.flags & UB_UFS_ID_VOLUME) && o->o[0].op != UB_UFS_OP_PROBE) return -1;
 mode[0] = (char)t->mode; mode[1] = 0;
 argv[c++] = (char *)UB_STORE_TOOL; argv[c++] = (char *)"v3"; argv[c++] = mode; argv[c++] = tok; argv[c++] = hex;
 for (unsigned i = 0; i < o->count; i++) {
  snprintf(names[i], sizeof names[i], "%s%s", op_name(o->o[i].op), (o->o[i].flags & UB_STORE_OP_STOP_ON_FAIL) ? "!" : "");
  argv[c++] = names[i];
  if (o->o[i].op == UB_UFS_OP_READ || o->o[i].op == UB_UFS_OP_LOAD) { argv[c++] = o->stick[i]; argv[c++] = o->ram[i]; }
  else if (o->o[i].op == UB_UFS_OP_WRITE) { argv[c++] = o->ram[i]; argv[c++] = o->stick[i]; }
  else if (o->o[i].op == UB_UFS_OP_MKDIR) argv[c++] = o->stick[i];
 }
 argv[c] = 0;
 if (pipe2(fds, O_CLOEXEC | O_NONBLOCK)) return -1;
#ifdef UB_HOST_TEST
 if (ub_store_test_at_fork) ub_store_test_at_fork();
 if (ub_store_test_fork_fail) { ub_store_test_fork_fail = 0; close(fds[0]); close(fds[1]); return -1; }
#endif
 /* a job leaving the queue forks only before its admission deadline: checked last, after the sweep, the
  * tool's installation and the pipe (G2) */
 if (t->fork_cutoff && now(t) >= t->fork_cutoff) { close(fds[0]); close(fds[1]); return -3; }
 t->pid = fork();
 if (t->pid < 0) { t->pid = 0; close(fds[0]); close(fds[1]); return -1; }
 if (!t->pid) child(fds[1], t->lockfd, argv);
 close(fds[1]);
 t->pipe = fds[0]; t->pipe_ready = 0;
 t->rgot = 0; t->verified = 0;
 {
  struct ub_ufs_gram_ctx gc;
  memset(&gc, 0, sizeof gc);
  gc.mode = t->mode; gc.count = o->count;
  gc.known = (t->job_media.flags & UB_UFS_ID_VOLUME) != 0; gc.pinned_fs = t->job_media.fs;
  gc.pinned_lba = t->job_media.vol_lba; gc.pinned_digest = t->job_media.vbr_digest; gc.disk_sectors = t->job_media.disk_sectors;
  for (unsigned i = 0; i < o->count; i++) { gc.opc[i] = o->o[i].op; gc.stop[i] = (o->o[i].flags & UB_STORE_OP_STOP_ON_FAIL) != 0; }
  ub_ufs_gram_init(&t->g, &gc, t->token);
 }
 t->deadline = now(t) + UB_STORE_RUN_MS;
 t->slot = SL_RUNNING;
 return 0;
}

/* ---- records and classification: only through the grammar (platform/store/ufs_grammar.h) ------------ */
static uint8_t store_cls(uint8_t ufs) {
 switch (ufs) {
 case UB_UFS_DONE: case UB_UFS_ABSENT: return UB_STORE_C_DURABLE;
 case UB_UFS_RESTORED: return UB_STORE_C_RESTORED;
 case UB_UFS_UNKNOWN: return UB_STORE_C_UNKNOWN;
 default: return UB_STORE_C_FAILED;
 }
}
static int worse(uint8_t a, uint8_t b) {          /* DURABLE < FAILED < RESTORED < UNKNOWN */
 static const uint8_t rank[] = {0, 1, 3, 0, 2};
 return rank[a] > rank[b];
}
/* Classifies the reaped run (status < 0: no status, ECHILD) by ub_ufs_gram_classify; sets t->verified.
 * A read that is not DONE loses its RAM output before anyone sees it (its path is this job's alone,
 * and the job reads into it only once). */
static uint8_t classify(struct st *t, int status) {
 const struct st_ops *ro = run_ops(t);
 unsigned run = t->run;
 uint8_t job_cls = UB_STORE_C_DURABLE, cls[UB_UFS_OPS_MAX];
 int exited = status >= 0 && WIFEXITED(status), code = exited ? WEXITSTATUS(status) : -1;
 ub_ufs_gram_classify(&t->g, exited, code, cls, &t->verified);
 /* a complete exit 3 (UFS_Init failed when op k first needed it): op k is NO_LAYER, not a generic
  * FAILED; a status the records do not account for keeps the grammar's verdict */
 if (exited && code == UB_UFS_NO_LAYER && ub_ufs_gram_complete(&t->g, exited, code))
  for (unsigned i = 0; i < ro->count; i++) if (t->g.op[i].state == UB_GS_INIT) { cls[i] = UB_UFS_NO_LAYER; break; }
 for (unsigned i = 0; i < ro->count; i++) {
  uint8_t c = cls[i];
  t->res.op_phase[run][i] = t->g.op[i].last_phase;
  t->res.op_class[run][i] = c;
  if (c != UB_UFS_GRAM_SKIPPED && worse(store_cls(c), job_cls)) job_cls = store_cls(c);
  if ((ro->o[i].op == UB_UFS_OP_READ || ro->o[i].op == UB_UFS_OP_LOAD) && c != UB_UFS_DONE && c != UB_UFS_GRAM_SKIPPED)
   unlink_ram(ro->ram[i]);
 }
 return job_cls;
}

/* ---- settlement ---------------------------------------------------------------------------------- */
static int saved_of(uint8_t cls) {
 return cls == UB_STORE_C_DURABLE ? UB_STORE_SAVED : cls == UB_STORE_C_UNKNOWN ? UB_STORE_UNKNOWN : UB_STORE_NOT_SAVED;
}
static void dom_settle(struct st *t, struct st_dom *d, uint32_t mark, int saved, int reason, uint32_t gen) {
 unsigned dom = (unsigned)(d - t->dom_t);
 for (unsigned i = 0; i < ST_REFS; i++) {
  struct st_ref *r = &t->refs[i];
  if (!r->used || r->dom != dom || r->mark != mark) continue;
  if (t->cfg.bus) ub_bus_settle(t->cfg.bus, &r->ref, UB_BUS_O_APPLIED, saved, reason, saved == UB_STORE_SAVED ? (int32_t)gen : 0);
  r->used = 0;
 }
 d->ev_settled = 1; d->set_mark = mark; d->set_saved = saved; d->set_reason = reason; d->set_gen = saved == UB_STORE_SAVED ? gen : 0;
}
static void dom_backoff(struct st *t, struct st_dom *d) {
 static const uint32_t ms[] = {5000, 15000, 60000};
 d->retry_at = now(t) + ms[d->backoff < 2 ? d->backoff : 2];
 if (d->backoff < 3) d->backoff++;
}
/* A domain's required verified read (need_v_read: its flush waits for it) failed on the current VERIFIED
 * attachment: its unfrozen refs settle once, NOT_SAVED with the read's reason, as the fence would settle them;
 * the units stay dirty and the read stays required (otherwise a target the read can
 * never load, e.g. over max_bytes, holds a deferred COMMIT, and the producer's S1 slot, for ever). */
static void read_failed(struct st *t, struct st_dom *d, int reason) {
 if (!d->need_v_read || t->mstate != UB_STORE_M_VERIFIED || !d->dirty || d->notified || d->ev_settled) return;   /* the ending read is the in-flight job */
 dom_settle(t, d, 0, UB_STORE_NOT_SAVED, reason, 0);
 d->notified = 1;
}
static int file_load(const char *path, uint8_t *buf, uint32_t cap, uint32_t *n) {
 int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
 ssize_t r;
 *n = 0;
 if (fd < 0) return -1;
 while ((r = read(fd, buf + *n, cap + 1 - *n)) > 0) { *n += (uint32_t)r; if (*n > cap) { close(fd); return -1; } }
 close(fd);
 return r < 0 ? -1 : 0;
}
static int file_store(const char *path, const uint8_t *buf, uint32_t n) {
 int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
 uint32_t done = 0;
 if (fd < 0) return -1;
 while (done < n) { ssize_t w = write(fd, buf + done, n - done); if (w < 0 && errno == EINTR) continue; if (w <= 0) { close(fd); return -1; } done += (uint32_t)w; }
 return close(fd);
}
/* A view to report: the bytes are in the scratch's first half (one pending view at a time). */
static void dom_view(struct st *t, struct st_dom *d, uint32_t n, int source, int verified) {
 d->ev_stale = 0;
 d->ev_viewed = 1; d->view_n = n; d->view_src = (uint8_t)source; d->view_verified = (uint8_t)verified; d->view_gen = t->job_epoch;
 d->current = 1; d->verified = (uint8_t)verified; d->source = (uint8_t)source; d->view_rev++;
 if (verified) d->need_v_read = 0;
}
/* The record pipe's one close: its readiness goes with it (a stale one would make every deadline "now"). */
static void pipe_close(struct st *t) {
 if (t->pipe >= 0) close(t->pipe);
 t->pipe = -1; t->pipe_ready = 0;
}
static void release_slot(struct st *t) {
 pipe_close(t);
 if (t->lockfd >= 0) close(t->lockfd);
 t->lockfd = -1;
 if (t->kind == K_FLUSH || t->kind == K_READ) t->dom_t[t->dom].in_flight = 0;
 t->slot = SL_IDLE; t->kind = K_NONE; t->ix = -1; t->dom = -1; t->answer = ANS_NONE;
 memset(&t->run2, 0, sizeof t->run2);                    /* run 2 belongs to the job that ends here */
 publish(t);
}
/* ---- one receipt reducer (model 5.2): the only place an explicit job's class is decided ------------- */
/* r: per-op classes of both runs, runs = logical runs forked. inc: run 2 of a 2-run job did not complete
 * and was not answered DONE (rule 5 gives inc_cls). A forked run's 0xff op was skipped by the tool's
 * dispatcher (after a "!" ABSENT) and counts for nothing; an op of a run that never forked is unreached:
 * a write there is "not DONE". First match wins. */
static uint8_t reduce(const struct ub_store_result *r, const struct st_ops *r1, const struct st_ops *r2, int inc, uint8_t inc_cls) {
 int writes = 0, unk = 0, done = 0, rest = 0, not_done = 0, bad_read = 0;
 if (!r->runs) return UB_STORE_C_NOT_RUN;                                     /* 1 */
 for (unsigned run = 0; run < 2; run++) {
  const struct st_ops *o = run ? r2 : r1;
  int forked = run < r->runs;
  for (unsigned i = 0; o && i < o->count; i++) {
   uint8_t c = r->op_class[run][i];
   if (forked && c == UB_UFS_GRAM_SKIPPED) continue;
   if (ub_ufs_op_writes(o->o[i].op)) {
    writes = 1;
    if (c == UB_UFS_UNKNOWN) unk = 1;
    if (c == UB_UFS_DONE) done = 1; else not_done = 1;
    if (c == UB_UFS_RESTORED) rest = 1;
   } else if (forked && c != UB_UFS_DONE && c != UB_UFS_ABSENT) bad_read = 1;
  }
 }
 if (unk) return UB_STORE_C_UNKNOWN;                                          /* 2 */
 if (done && (not_done || inc)) return UB_STORE_C_UNKNOWN;                    /* 3: partial */
 if (rest) return UB_STORE_C_RESTORED;                                        /* 4 */
 if (inc) return inc_cls;                                                     /* 5 */
 if (writes) return not_done ? UB_STORE_C_FAILED : UB_STORE_C_DURABLE;        /* 6 (8) */
 return bad_read ? UB_STORE_C_FAILED : UB_STORE_C_DURABLE;                    /* 7, 8 */
}
/* Reason precedence: W_LATE > W_CONTINUITY > W_COMPOSE > W_GATE > the run's own. */
static int reason_rank(uint8_t r) {
 switch (r) {
 case UB_STORE_W_LATE: return 5;
 case UB_STORE_W_CONTINUITY: return 4;
 case UB_STORE_W_COMPOSE: return 3;
 case UB_STORE_W_GATE: return 2;
 case UB_STORE_W_NONE: return 0;
 default: return 1;
 }
}
static void reason_up(struct ub_store_result *r, uint8_t why) { if (reason_rank(why) > reason_rank(r->reason)) r->reason = why; }
#ifdef UB_HOST_TEST
/* model 5.2 table tests: ops1/ops2 are opcodes, classes in r */
uint8_t ub_store_test_reduce(const struct ub_store_result *r, const uint8_t *ops1, unsigned n1, const uint8_t *ops2, unsigned n2, int inc, uint8_t inc_cls);
uint8_t ub_store_test_reduce(const struct ub_store_result *r, const uint8_t *ops1, unsigned n1, const uint8_t *ops2, unsigned n2, int inc, uint8_t inc_cls) {
 struct st_ops a, b;
 memset(&a, 0, sizeof a); memset(&b, 0, sizeof b);
 a.count = (uint8_t)n1; b.count = (uint8_t)n2;
 for (unsigned i = 0; i < n1; i++) a.o[i].op = ops1[i];
 for (unsigned i = 0; i < n2; i++) b.o[i].op = ops2[i];
 return reduce(r, &a, &b, inc, inc_cls);
}
#endif
/* The runner's explicit job ends (ACTIVE -> DONE): its receipt through the reducer, into its own pool
 * slot. It keeps the runner slot and the lock until its JOB_DONE was taken (G3: its RAM outputs live
 * under the lock). inc_cls: rule 5's class when run 2 did not complete. */
static void end_explicit(struct st *t, uint8_t inc_cls, uint8_t why) {
 struct st_job *j = &t->pool[t->ix];
 pipe_close(t);
 if (why) reason_up(&t->res, why);
 j->inc = (uint8_t)(j->run_count == 2 && !t->r2_reaped && !t->ans_done);
 j->inc_cls = inc_cls ? inc_cls : UB_STORE_C_FAILED;
 t->res.job_id = j->id;
 t->res.media_gen = t->res.runs ? j->gen : 0;
 t->res.cls = reduce(&t->res, &j->run1, &t->run2, j->inc, j->inc_cls);
 j->res = t->res;
 j->state = JS_DONE;
 t->slot = SL_SETTLING; t->ev_between = 0;
 publish(t);
}
/* A flush's settlement follows its target write (model 5.3), the last op of run 2: a DONE `before`
 * copy is a side effect. */
static uint8_t flush_class(const struct st *t, uint8_t cls) {
 uint8_t tc;
 if (t->res.runs < 2 || !t->run2.count) return cls;
 tc = t->res.op_class[1][t->run2.count - 1];
 return tc == UB_UFS_DONE ? UB_STORE_C_DURABLE : tc == UB_UFS_UNKNOWN ? UB_STORE_C_UNKNOWN :
        tc == UB_UFS_RESTORED ? UB_STORE_C_RESTORED : UB_STORE_C_FAILED;
}
/* An internal job ended with cls: it applies what it learnt (only for its own epoch) and frees the
 * slot. An explicit job goes through end_explicit (the reducer). */
static void finish(struct st *t, uint8_t cls) {
 int live = job_live(t);
 if (t->kind == K_EXPLICIT) { end_explicit(t, UB_STORE_C_FAILED, 0); return; }
 if (t->kind == K_FLUSH) cls = flush_class(t, cls);
 t->res.cls = cls;
 t->res.media_gen = t->job_epoch;
 pipe_close(t);
 if (t->kind == K_FLUSH) {
  struct st_dom *d = &t->dom_t[t->dom];
  int saved = cls == UB_STORE_C_NOT_RUN ? UB_STORE_NOT_SAVED : saved_of(cls);
  if (cls == UB_STORE_C_DURABLE) {
   uint32_t n = 0;
   char out[PATHSZ];
   snprintf(out, sizeof out, "%sd%d.out", UB_UFS_RAM_PREFIX, t->dom);
   if (live && t->res.runs == 2 && !file_load(out, t->scratch, d->d->max_bytes, &n)) dom_view(t, d, n, UB_STORE_SRC_TARGET, 1);
   d->dirty = d->after;                                 /* a change after the freeze stays dirty */
   d->after = 0; d->backoff = 0;
  } else if (cls == UB_STORE_C_UNKNOWN) {
   d->unknown_held = !d->after && live;                 /* a change or a new epoch meanwhile is a trigger */
   if (d->current) d->ev_stale = 1;
   d->ev_viewed = 0; d->current = 0;
   d->after = 0;
  } else {
   if (cls == UB_STORE_C_RESTORED) { if (d->current) d->ev_stale = 1; d->ev_viewed = 0; d->current = 0; }
   if (live) dom_backoff(t, d);
   d->after = 0;
  }
  dom_settle(t, d, t->mark, saved, t->res.reason, t->job_epoch);
 } else if (t->kind == K_READ) {
  struct st_dom *d = &t->dom_t[t->dom];
  if (cls == UB_STORE_C_DURABLE && live) {
   uint8_t tc = t->res.op_class[0][0];
   int source = tc == UB_UFS_DONE ? (t->g.op[0].from_old ? UB_STORE_SRC_OLD : UB_STORE_SRC_TARGET) : UB_STORE_SRC_ABSENT;
   uint32_t n = 0;
   if (tc == UB_UFS_ABSENT || !file_load(t->ij.ram[0], t->scratch, d->d->max_bytes, &n))
    dom_view(t, d, n, source, t->mode == UB_UFS_MODE_VERIFIED);
   else { dom_backoff(t, d); read_failed(t, d, UB_STORE_W_UNREAD); }
  } else if (cls != UB_STORE_C_DURABLE && live) {
   if (t->res.op_class[0][0] == UB_UFS_FAILED) d->failed14 = 1;
   dom_backoff(t, d);
   read_failed(t, d, t->res.reason && t->res.reason != UB_STORE_W_NONE ? t->res.reason : UB_STORE_W_UNREAD);
  }
 }
 release_slot(t);
}
/* A QUEUED explicit job ends without the runner (G3): it holds neither the slot nor the lock (G3). With
 * no attempt it never forked: NOT_RUN, media_gen 0; after a T6 attempt its result goes through the
 * reducer with the new reason. */
static void done_queued(struct st_job *j, uint8_t why) {
 if (!j->attempts) {
  memset(&j->res, 0, sizeof j->res);
  memset(j->res.op_class, 0xff, sizeof j->res.op_class);
  j->res.reason = why;
 } else {
  if (why == UB_STORE_W_LATE) { j->res.late = 0; j->res.reason = UB_STORE_W_LATE; }   /* admission expiry, not a late result */
  else reason_up(&j->res, why);
 }
 j->inc = (uint8_t)(j->run_count == 2); j->inc_cls = UB_STORE_C_FAILED;
 j->res.cls = reduce(&j->res, &j->run1, 0, j->inc, j->inc_cls);     /* no run forked: rule 1, NOT_RUN */
 j->res.job_id = j->id;
 j->state = JS_DONE;
}
static int lock_take(struct st *t) {
 int fd = open(UB_STORE_LOCK, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
 if (fd < 0) return -1;
 if (flock(fd, LOCK_EX | LOCK_NB)) { close(fd); return 1; }
 t->lockfd = fd;
 return 0;
}

/* ---- scheduling ------------------------------------------------------------------------------------ */
static int write_wanted(const struct st *t) {          /* something a verified attachment would serve */
 for (unsigned i = 0; i < ST_POOL; i++) if (t->pool[i].state == JS_QUEUED) return 1;
 for (unsigned i = 0; i < UB_STORE_D_MAX; i++) if (t->dom_t[i].d && (t->dom_t[i].dirty || !t->dom_t[i].current)) return 1;
 return 0;
}
static int probe_wanted(const struct st *t) {
 if (!t->raw_enabled) return 0;                              /* the raw gate: never a probe */
 if (t->mstate != UB_STORE_M_READABLE || t->probe_out == UB_UFS_MM_UNVERIFIABLE) return 0;
 /* a generation not verified yet probes with nothing waiting: its first probe, and the fast retries (T3:
  * 0.25 to 5 s) while the vendor's mount is not this stick's yet (MM_VENDOR: nothing mounted; MM_ANCHOR:
  * the old mount still serves), since devc_usb mounts only after the disk appears. Later
  * retries (the 30 s ones, and after a T5 demotion) run only while something waits, so an idle store never
  * probes a stick the vendor does not mount forever. */
 if (!t->first_probe_done || write_wanted(t)) return 1;
 return !t->gen_verified && (t->probe_out == UB_UFS_MM_VENDOR || t->probe_out == UB_UFS_MM_ANCHOR) && !t->probe_slow;
}
static int flush_eligible(const struct st *t, const struct st_dom *d) {
 return t->mstate == UB_STORE_M_VERIFIED && t->write_enabled && d->dirty && !d->unknown_held && !d->need_v_read;
}
static int explicit_eligible(const struct st *t, const struct st_job *j) {
 return ops_write(&j->run1) ? t->mstate == UB_STORE_M_VERIFIED && t->write_enabled : reads_allowed(t);
}
static int eligible(const struct st *t, int kind, int ix, int dom) {
 switch (kind) {
 case K_PROBE: return probe_wanted(t);
 case K_FLUSH: return flush_eligible(t, &t->dom_t[dom]);
 case K_READ: return reads_allowed(t) && !t->dom_t[dom].current;
 default: return explicit_eligible(t, &t->pool[ix]);
 }
}
static void build_probe(struct st *t) {
 memset(&t->ij, 0, sizeof t->ij);
 t->ij.count = 1; t->ij.o[0].op = UB_UFS_OP_PROBE;
}
static void build_dom(struct st *t, unsigned i) {
 struct st_dom *d = &t->dom_t[i];
 memset(&t->ij, 0, sizeof t->ij);
 t->ij.count = 1;
 t->ij.o[0].op = UB_UFS_OP_LOAD;
 snprintf(t->ij.stick[0], PATHSZ, "%s", d->d->target);
 snprintf(t->ij.ram[0], PATHSZ, "%sd%u.base", UB_UFS_RAM_PREFIX, i);
 if (d->d->legacy) {
  t->ij.count = 2; t->ij.o[1].op = UB_UFS_OP_LOAD;
  snprintf(t->ij.stick[1], PATHSZ, "%s", d->d->legacy);
  snprintf(t->ij.ram[1], PATHSZ, "%sd%u.legacy", UB_UFS_RAM_PREFIX, i);
 }
}
/* Freezes a flush's batch on its pinned attachment, before its read.
 * Right after the owner's freeze, in the same call, each pending COMMIT of the domain is asked once
 * whether the freeze copied exactly its revisions. Only an exact 1, with valid coverage and no re-entry
 * during the call, gives it the job's mark; an exact 0 settles it at once NOT_SAVED W_SUPERSEDED, and
 * anything else NOT_SAVED W_COMPOSE (fail closed). Either settlement is the ref's own receipt: no
 * DOMAIN_SETTLED, the domain and the job unchanged. */
static void freeze(struct st *t, struct st_dom *d) {
 unsigned dom = (unsigned)(d - t->dom_t);
 t->in_hook++;
 t->mark = d->d->freeze(d->d->user);
 t->in_hook--;
 d->mark = t->mark;
 d->after = 0;
 for (unsigned k = 0; k < ST_REFS; k++) {
  struct st_ref *r = &t->refs[k];
  uint32_t defects = t->hook_defects;
  int answer = -1, reason;
  if (!r->used || r->dom != dom || r->mark) continue;
  if (r->cover_ok && d->d->covered) {
   t->in_hook++;
   answer = d->d->covered(d->d->user, r->cover, r->cover_n);
   t->in_hook--;
  }
  if (r->cover_ok && answer == 1 && t->hook_defects == defects) { r->mark = t->mark; continue; }
  if (r->cover_ok && answer == 0 && t->hook_defects == defects) { reason = UB_STORE_W_SUPERSEDED; t->superseded++; }
  else {
   reason = UB_STORE_W_COMPOSE; t->cover_defects++;
   if (r->cover_ok && t->hook_defects == defects) t->hook_defects++;   /* a return other than 0 or 1 */
  }
  if (t->cfg.bus) ub_bus_settle(t->cfg.bus, &r->ref, UB_BUS_O_APPLIED, UB_STORE_NOT_SAVED, reason, 0);
  r->used = 0;
 }
}
/* G2: the one fork path. A job leaving the queue (or an internal job starting) takes a
 * new lock; run 2 and an exec retry fork under the lock their job holds. Every launch samples first and
 * forks only on its own generation, while this run is eligible and, leaving the queue, before its
 * admission deadline (checked at the fork decision). sweep() runs only with a new lock: a held one may
 * cover a flush's staged dN.* files, which ram_taken() does not name. Nothing forks on a non-zero
 * return; L_GATE and L_NO_TOOL come after the job was set up (the caller ends it). */
enum { L_FORKED = 0, L_LOCKED, L_STALE, L_LATE, L_HOLD, L_GATE, L_NO_TOOL };
#ifdef UB_HOST_TEST
void (*ub_store_test_pre_fork)(void);        /* test hook: called in launch() after its sample, before its checks */
#endif
static int run2_eligible(const struct st *t, const struct st_ops *o) {
 if (ops_write(o)) return !t->write_enabled ? L_GATE : t->mstate == UB_STORE_M_VERIFIED ? 0 : L_HOLD;
 return reads_allowed(t) ? 0 : L_HOLD;
}
static int launch(struct st *t, int kind, int ix, int dom, unsigned run) {
 int fresh = t->lockfd < 0, rc = 0;
 if (fresh) {
  rc = lock_take(t);
  if (rc) {
   t->lock_retry_at = now(t) + UB_STORE_LOCK_RETRY_MS;  /* held elsewhere or not openable: nothing is due before it */
   if (rc == 1 && t->slot != SL_LOCKED_OUT) { t->slot = SL_LOCKED_OUT; t->reason = UB_STORE_W_LOCK; publish(t); }
   return L_LOCKED;
  }
  if (t->slot == SL_LOCKED_OUT) { t->slot = SL_IDLE; t->reason = reason_of_state(t); publish(t); }
 }
 sample(t, 0);
#ifdef UB_HOST_TEST
 if (ub_store_test_pre_fork) ub_store_test_pre_fork();
#endif
 if (fresh) {
  if (!readable(t) || (kind == K_EXPLICIT && t->pool[ix].gen != t->epoch)) rc = L_STALE;
  else if (!eligible(t, kind, ix, dom)) rc = L_HOLD;   /* the admission deadline: one check, last, in fork_run() */
  if (rc) { close(t->lockfd); t->lockfd = -1; return rc; }
  sweep(t);
  memset(&t->res, 0, sizeof t->res);
  memset(t->res.op_class, 0xff, sizeof t->res.op_class);
  t->kind = (uint8_t)kind; t->ix = ix; t->dom = dom; t->run = 0; t->late = 0; t->tool_retry = 0; t->answer = ANS_NONE;
  t->r2_reaped = 0; t->ans_done = 0;
  t->res.job_id = kind == K_EXPLICIT ? t->pool[ix].id : 0;
  t->job_epoch = kind == K_EXPLICIT ? t->pool[ix].gen : t->epoch;
  t->job_media = t->id;
  memset(&t->run2, 0, sizeof t->run2);
  t->fork_cutoff = kind == K_EXPLICIT ? t->pool[ix].admitted_at + UB_STORE_ADMIT_MS : 0;
  if (kind == K_FLUSH) freeze(t, &t->dom_t[dom]);
  if (kind == K_FLUSH || kind == K_READ) t->dom_t[dom].in_flight = 1;
 } else {
  if (!job_live(t)) return L_STALE;
  if (run == 1) { if ((rc = run2_eligible(t, &t->run2))) return rc; }
  else if (!eligible(t, t->kind, t->ix, t->dom)) return L_HOLD;   /* an exec retry of run 1 */
  if (run != t->run) { t->run = (uint8_t)run; t->tool_retry = 0; }
 }
 rc = fork_run(t);
 t->fork_cutoff = 0;
 if (rc) return rc == -3 ? L_LATE : rc == -2 ? L_GATE : L_NO_TOOL;
 if (fresh && kind == K_EXPLICIT) t->pool[ix].state = JS_ACTIVE;      /* QUEUED -> ACTIVE only with a child */
 t->res.runs = (uint8_t)(t->run + 1);
 publish(t);
 return L_FORKED;
}
/* A fresh launch that set the job up and did not fork. An explicit job is still QUEUED (it becomes ACTIVE
 * only with a child): the runner and the new lock go at once; at the deadline (L_LATE) it stays queued for
 * retire(), else it ends from its own slot, its last attempt's result kept (G4). An internal job ends. */
static void launch_failed(struct st *t, int rc) {
 if (t->kind == K_EXPLICIT) {
  struct st_job *j = &t->pool[t->ix];
  release_slot(t);
  if (rc != L_LATE) done_queued(j, rc == L_GATE ? UB_STORE_W_GATE : UB_STORE_W_NO_TOOL);
  return;
 }
 t->res.reason = rc == L_GATE ? UB_STORE_W_GATE : UB_STORE_W_NO_TOOL;
 if (t->kind == K_PROBE) probe_arm(t, 0);                 /* no tight retry of a probe that cannot fork */
 finish(t, t->kind == K_FLUSH ? UB_STORE_C_NOT_RUN : UB_STORE_C_FAILED);
}
/* From the scheduler: 1 when retire() must look again at once (the generation went, or the deadline). */
static int start(struct st *t, int kind, int ix, int dom) {
 int rc = launch(t, kind, ix, dom, 0);
 if (rc == L_GATE || rc == L_NO_TOOL || (rc == L_LATE && t->kind == K_EXPLICIT && t->lockfd >= 0)) launch_failed(t, rc);
 return rc == L_STALE || rc == L_LATE;
}
static int oldest(const struct st *t, int startup) {
 int best = -1;
 for (unsigned i = 0; i < ST_POOL; i++) {
  const struct st_job *j = &t->pool[i];
  if (j->state != JS_QUEUED || (j->startup != 0) != (startup != 0)) continue;
  if (best < 0 || j->id < t->pool[best].id) best = (int)i;
 }
 return best;
}
/* Picks and starts the next job. Returns 1 when the store changed. Queued work that
 * cannot run any more was retired before (retire, every pass). */
static int schedule(struct st *t) {
 uint64_t n = now(t);
 uint32_t rev = t->state_rev;
 int ix, again = 0;
 if (t->slot != SL_IDLE && t->slot != SL_LOCKED_OUT) return 0;
 if (n < t->lock_retry_at) return 0;                         /* a failed lock attempt: wait for the retry time */
 if (probe_wanted(t) && n >= t->probe_at) { build_probe(t); again = start(t, K_PROBE, -1, -1); goto out; }
 if ((ix = oldest(t, 1)) >= 0 && explicit_eligible(t, &t->pool[ix])) { again = start(t, K_EXPLICIT, ix, -1); goto out; }
 for (unsigned k = 0; k < UB_STORE_D_MAX; k++) {             /* NOW domains */
  struct st_dom *d = &t->dom_t[k];
  if (d->d && d->urgency == UB_STORE_NOW && n >= d->retry_at && flush_eligible(t, d)) { build_dom(t, k); again = start(t, K_FLUSH, -1, (int)k); goto out; }
 }
 if ((ix = oldest(t, 0)) >= 0 && explicit_eligible(t, &t->pool[ix])) { again = start(t, K_EXPLICIT, ix, -1); goto out; }
 if (reads_allowed(t))
  for (unsigned k = 0; k < UB_STORE_D_MAX; k++) {            /* READ refreshes (a flush's own read serves an eligible one) */
   struct st_dom *d = &t->dom_t[k];
   if (d->d && !d->current && n >= d->retry_at && !flush_eligible(t, d)) { build_dom(t, k); again = start(t, K_READ, -1, (int)k); goto out; }
  }
 for (unsigned k = 0; k < UB_STORE_D_MAX; k++) {             /* LATER domains */
  struct st_dom *d = &t->dom_t[k];
  if (d->d && n >= d->retry_at && n >= d->last_change + d->d->debounce_ms && flush_eligible(t, d)) {
   build_dom(t, k); again = start(t, K_FLUSH, -1, (int)k); goto out;
  }
 }
out:
 return again || t->state_rev != rev;
}
/* The fence (G8): with the gate closed or no verified attachment,
 * unfrozen dirty domains settle at once (mark 0). It runs on every pass, whatever the runner and the lock
 * retry; a domain with a job in flight, already notified, or with a settlement not yet delivered is left
 * alone. 1 when it settled one (an event: the pass reports progress). */
static int fence(struct st *t) {
 int any = 0;
 for (unsigned i = 0; i < UB_STORE_D_MAX; i++) {
  struct st_dom *d = &t->dom_t[i];
  int saved, reason;
  if (!d->d || !d->dirty || d->in_flight || d->notified || d->ev_settled) continue;
  if (!t->write_enabled) { saved = UB_STORE_APPLIED_ONLY; reason = UB_STORE_W_GATE; }
  else if (t->mstate != UB_STORE_M_VERIFIED) { saved = UB_STORE_NOT_SAVED; reason = reason_of_state(t); }
  else continue;
  dom_settle(t, d, 0, saved, reason, 0);
  d->notified = 1;
  any = 1;
 }
 return any;
}
/* G3: every pass, whatever the runner and the lock retry, a QUEUED explicit job ends for
 * the first of: admitted with no attachment; its generation gone; a write on a permanent T4 stick;
 * its admission deadline passed. 1 when one did (an event). */
static int retire(struct st *t) {
 uint64_t n = now(t);
 int any = 0;
 for (unsigned i = 0; i < ST_POOL; i++) {
  struct st_job *j = &t->pool[i];
  uint8_t why;
  if (j->state != JS_QUEUED) continue;
  if (!j->gen) why = j->admit_reason;
  else if (j->gen != t->epoch) why = UB_STORE_W_CONTINUITY;
  else if (ops_write(&j->run1) && t->mstate == UB_STORE_M_READABLE && t->probe_out == UB_UFS_MM_UNVERIFIABLE) why = UB_STORE_W_UNVERIFIABLE;
  else if (n >= j->admitted_at + UB_STORE_ADMIT_MS) why = UB_STORE_W_LATE;
  else continue;
  done_queued(j, why);
  any = 1;
 }
 return any;
}
/* A flush between its runs: the fresh read becomes the view and the compose base; run 2 writes, launched
 * after compose and staging (its sample comes after them). */
static void flush_between(struct st *t) {
 struct st_dom *d = &t->dom_t[t->dom];
 uint8_t tc = t->res.op_class[0][0], lc = d->d->legacy ? t->res.op_class[0][1] : 0xff;
 int source, rc;
 uint32_t n = 0, used = 0;
 const char *base = 0;
 if (tc == UB_UFS_DONE) { source = t->g.op[0].from_old ? UB_STORE_SRC_OLD : UB_STORE_SRC_TARGET; base = t->ij.ram[0]; }
 else if (tc == UB_UFS_ABSENT && lc == UB_UFS_DONE) { source = UB_STORE_SRC_LEGACY; base = t->ij.ram[1]; }
 else if (tc == UB_UFS_ABSENT && (lc == 0xff || lc == UB_UFS_ABSENT)) source = UB_STORE_SRC_ABSENT;
 else { t->res.reason = UB_STORE_W_UNREAD; finish(t, UB_STORE_C_FAILED); return; }
 if (base && file_load(base, t->scratch, d->d->max_bytes, &n)) { t->res.reason = UB_STORE_W_UNREAD; finish(t, UB_STORE_C_FAILED); return; }
 dom_view(t, d, n, source, 1);
 t->in_hook++;
 rc = d->d->compose(d->d->user, t->mark, t->scratch, n, source, t->scratch + SCRATCH_HALF, d->d->max_bytes, &used);
 t->in_hook--;
 if (rc == 1 && source == UB_STORE_SRC_TARGET) { finish(t, UB_STORE_C_DURABLE); return; }
 memset(&t->run2, 0, sizeof t->run2);
 {
  char out[PATHSZ];
  snprintf(out, sizeof out, "%sd%d.out", UB_UFS_RAM_PREFIX, t->dom);
  if (rc < 0 || used > d->d->max_bytes || file_store(out, t->scratch + SCRATCH_HALF, used)) {   /* OLD, LEGACY: written */
   t->res.reason = UB_STORE_W_COMPOSE; finish(t, UB_STORE_C_FAILED); return;
  }
  if (rc == 2 && d->d->before && base) {
   unsigned k = t->run2.count++;
   t->run2.o[k].op = UB_UFS_OP_WRITE; t->run2.o[k].flags = UB_STORE_OP_STOP_ON_FAIL;
   snprintf(t->run2.stick[k], PATHSZ, "%s", d->d->before); snprintf(t->run2.ram[k], PATHSZ, "%s", base);
  }
  {
   unsigned k = t->run2.count++;
   t->run2.o[k].op = UB_UFS_OP_WRITE;
   snprintf(t->run2.stick[k], PATHSZ, "%s", d->d->target); snprintf(t->run2.ram[k], PATHSZ, "%s", out);
  }
 }
 rc = launch(t, K_FLUSH, -1, t->dom, 1);
 if (rc == L_FORKED) return;
 t->res.reason = rc == L_STALE ? UB_STORE_W_CONTINUITY : rc == L_GATE ? UB_STORE_W_GATE : rc == L_NO_TOOL ? UB_STORE_W_NO_TOOL : reason_of_state(t);
 finish(t, rc == L_GATE || rc == L_HOLD ? UB_STORE_C_NOT_RUN : UB_STORE_C_FAILED);
}
/* BETWEEN, after the owner's answer (J16-J18). */
static void between_go(struct st *t) {
 uint8_t a = t->answer;
 int rc;
 t->answer = ANS_NONE; t->emitted_between = 0;
 if (a == ANS_DONE) { t->ans_done = 1; end_explicit(t, UB_STORE_C_FAILED, 0); return; }
 if (a == ANS_ABORT) { end_explicit(t, UB_STORE_C_FAILED, UB_STORE_W_COMPOSE); return; }
 rc = launch(t, K_EXPLICIT, t->ix, -1, 1);
 if (rc == L_FORKED) return;
 end_explicit(t, UB_STORE_C_NOT_RUN, rc == L_STALE ? UB_STORE_W_CONTINUITY : rc == L_GATE ? UB_STORE_W_GATE :
                                      rc == L_NO_TOOL ? UB_STORE_W_NO_TOOL : reason_of_state(t));
}
/* After a run was reaped: an exec retry (in the runner), the media machine after a fresh sample (G5, G7),
 * a T6 yield (G4), BETWEEN, or the job's end. */
static void after_run(struct st *t, int status) {
 uint8_t cls, mm;
 int exited = status >= 0 && WIFEXITED(status), live;
 int no_exec = exited && WEXITSTATUS(status) == UB_UFS_EXEC && !t->g.n && !t->g.gap;   /* nothing at all came */
 pipe_close(t);
 if (t->late) { reason_up(&t->res, UB_STORE_W_LATE); t->res.late = 1; }
 if (no_exec) {                                           /* nothing ran; one retry per logical run */
  uint8_t why = UB_STORE_W_NO_TOOL;
  if (!t->tool_retry) {
   int rc;
   t->tool_retry = 1; t->tool_written = 0;
   rc = launch(t, t->kind, t->ix, t->dom, t->run);
   if (rc == L_FORKED) return;
   why = rc == L_STALE ? UB_STORE_W_CONTINUITY : rc == L_GATE ? UB_STORE_W_GATE : rc == L_NO_TOOL ? UB_STORE_W_NO_TOOL : reason_of_state(t);
  }
  for (unsigned i = 0; i < run_ops(t)->count; i++) t->res.op_class[t->run][i] = UB_UFS_FAILED;   /* nothing touched */
  if (t->kind == K_PROBE && why == UB_STORE_W_NO_TOOL && job_live(t)) probe_arm(t, 0);
  if (t->kind == K_EXPLICIT) { end_explicit(t, UB_STORE_C_FAILED, why); return; }
  reason_up(&t->res, why);
  finish(t, UB_STORE_C_FAILED);
  return;
 }
 cls = classify(t, status);
 if (t->run == 1) t->r2_reaped = 1;
 if (t->g.first_mm || t->g.later_mm) reason_up(&t->res, UB_STORE_W_CONTINUITY);
 if (cls == UB_STORE_C_RESTORED) reason_up(&t->res, UB_STORE_W_RESTORED);
 if (cls != UB_STORE_C_DURABLE) reason_up(&t->res, UB_STORE_W_IO);
 live = live_now(t);                                      /* G5: the reap sample */
 mm = t->g.first_mm ? t->g.first_mm : t->g.later_mm;
 if (live && (mm == UB_UFS_MM_BRACKET || mm == UB_UFS_MM_DISKS || mm == UB_UFS_MM_KERNEL)) { child_t1(t); live = 0; }   /* G7 */
 if (live) {
  if (t->kind == K_PROBE) {
   t->first_probe_done = 1;
   if (t->verified) {                                  /* complete, exit 0, P_VOLUME and P_PROBE */
    if (t->mstate == UB_STORE_M_READABLE) t2(t);
   } else check_failed(t, t->g.first_mm, 1);   /* none recorded (0: an exit 3, a lost stream): T3, held, no idle retries */
  } else {
   if (t->g.first_mm) check_failed(t, t->g.first_mm, 0);
   else if (t->g.later_mm) check_failed(t, t->g.later_mm, 0);
   else if (t->g.probe_seen && !t->g.gap) t6_release(t);   /* a passing check: the mount is there */
   /* T6: a first-run mode-r read found nothing mounted: the generation's read hold; an explicit job
    * yields to the queue on its own generation with its attempt. Its reads ended 13 and classify()
    * removed their RAM output under the lock; it stages nothing (no write). */
   if (t->run == 0 && !t->g.probe_seen && t->g.first_mm == UB_UFS_MM_VENDOR && t->mode == UB_UFS_MODE_READABLE &&
       (t->kind == K_EXPLICIT || t->kind == K_READ) && !ops_write(run_ops(t))) {
    t6_arm(t);
    if (t->kind == K_EXPLICIT) {
     struct st_job *j = &t->pool[t->ix];
     j->attempts++;
     j->res = t->res; j->res.job_id = j->id; j->res.media_gen = j->gen;
     j->state = JS_QUEUED;
    }
    release_slot(t);
    return;
   }
  }
 }
 if (t->run == 0 && cls == UB_STORE_C_DURABLE &&
     ((t->kind == K_EXPLICIT && t->pool[t->ix].run_count == 2) || t->kind == K_FLUSH)) {
  if (!live) {                                         /* the attachment is gone: no run 2 */
   if (t->kind == K_EXPLICIT) { end_explicit(t, UB_STORE_C_FAILED, UB_STORE_W_CONTINUITY); return; }
   reason_up(&t->res, UB_STORE_W_CONTINUITY); finish(t, UB_STORE_C_FAILED); return;
  }
  t->slot = SL_BETWEEN;
  if (t->kind == K_FLUSH) { flush_between(t); return; }
  t->res.media_gen = t->job_epoch;                     /* run 1 ran on it */
  t->ev_between = 1;                                   /* the owner decides run 2 */
  publish(t);
  return;
 }
 finish(t, cls);
}
/* Drains the pipe (non-blocking); at EOF the child is reaped as soon as it is due. */
static void drain(struct st *t) {
 for (;;) {
  ssize_t n = read(t->pipe, t->rbuf + t->rgot, UB_UFS_RECORD_BYTES - t->rgot);
  if (n > 0) {
   t->rgot = (uint8_t)(t->rgot + n);
   if (t->rgot == UB_UFS_RECORD_BYTES) { ub_ufs_gram_feed(&t->g, t->rbuf); t->rgot = 0; }
   continue;
  }
  if (n < 0 && errno == EINTR) continue;
  if (n < 0) return;                                          /* EAGAIN: more later */
  break;                                                      /* EOF: every write end closed */
 }
 if (t->rgot) { ub_ufs_gram_gap(&t->g); t->rgot = 0; }       /* a partial record at EOF */
 pipe_close(t);
 t->reap_next = now(t);
}
static void reap(struct st *t) {
 int status = 0;
 pid_t r = waitpid(t->pid, &status, WNOHANG);
 if (r == t->pid) { t->pid = 0; after_run(t, status); return; }
 if (r < 0 && errno == ECHILD) { t->pid = 0; after_run(t, -1); return; }   /* termination established, no status */
 t->reap_next = now(t) + 20;                                  /* alive though it closed fd 3: keep the slot */
}

static int done_waiting(const struct st *t) {
 for (unsigned i = 0; i < ST_POOL; i++) if (t->pool[i].state == JS_DONE) return 1;
 return 0;
}
static int events_pending(const struct st *t) {
 if (t->ev_between || done_waiting(t)) return 1;
 for (unsigned i = 0; i < UB_STORE_D_MAX; i++) if (t->dom_t[i].ev_stale || t->dom_t[i].ev_viewed || t->dom_t[i].ev_settled) return 1;
 return 0;
}
/* G5: the runner's finished job keeps a read op's DONE/ABSENT only while its generation is current
 * at the handover sample; otherwise the op becomes CONTINUITY (13), its RAM output goes (the job holds the
 * lock) and the receipt is reduced again. Run-1 reads handed over at JOB_BETWEEN are not judged again. */
static void handover_demote(struct st *t) {
 struct st_job *j;
 int changed = 0;
 if (t->slot != SL_SETTLING || t->kind != K_EXPLICIT || t->ix < 0) return;
 j = &t->pool[t->ix];
 if (j->state != JS_DONE || !j->res.runs || (readable(t) && j->gen == t->epoch)) return;
 for (unsigned run = 0; run < 2; run++) {
  struct st_ops *o = run ? &t->run2 : &j->run1;
  if (!run && j->handed1) continue;
  for (unsigned i = 0; i < o->count; i++) {
   uint8_t *c = &j->res.op_class[run][i];
   if ((o->o[i].op == UB_UFS_OP_READ || o->o[i].op == UB_UFS_OP_LOAD) && (*c == UB_UFS_DONE || *c == UB_UFS_ABSENT)) {
    *c = UB_UFS_CONTINUITY;
    unlink_ram(o->ram[i]);
    changed = 1;
   }
  }
 }
 if (!changed) return;
 reason_up(&j->res, UB_STORE_W_CONTINUITY);
 j->res.cls = reduce(&j->res, &j->run1, &t->run2, j->inc, j->inc_cls);
}
#ifdef UB_HOST_TEST
void (*ub_store_test_pre_handover)(void);    /* test hook: called after an event is prepared, before the handover sample */
#endif
/* Does the runner's finished job (slot i) still hand over a read op's DONE/ABSENT? */
static int done_evidence(const struct st *t, int i) {
 const struct st_job *j = &t->pool[i];
 if (t->slot != SL_SETTLING || t->kind != K_EXPLICIT || t->ix != i) return 0;
 for (unsigned run = 0; run < 2; run++) {
  const struct st_ops *o = run ? &t->run2 : &j->run1;
  if (!run && j->handed1) continue;
  for (unsigned k = 0; k < o->count; k++) {
   uint8_t c = j->res.op_class[run][k];
   if ((o->o[k].op == UB_UFS_OP_READ || o->o[k].op == UB_UFS_OP_LOAD) && (c == UB_UFS_DONE || c == UB_UFS_ABSENT)) return 1;
  }
 }
 return 0;
}
/* G5, the handover sample: then every pending piece of evidence is settled at once (a view against its own
 * generation, a pending BETWEEN, the finished job's reads), so a T1 found here destroys it for good and no later
 * pull samples for it again. */
static void handover_sample(struct st *t) {
#ifdef UB_HOST_TEST
 if (ub_store_test_pre_handover) ub_store_test_pre_handover();
#endif
 sample(t, 0);
 for (unsigned i = 0; i < UB_STORE_D_MAX; i++) {
  struct st_dom *d = &t->dom_t[i];
  if (d->ev_viewed && (!readable(t) || d->view_gen != t->epoch)) { d->ev_viewed = 0; d->ev_stale = 1; d->current = 0; }
 }
 if (t->ev_between && !job_live(t)) end_explicit(t, UB_STORE_C_FAILED, UB_STORE_W_CONTINUITY);   /* BETWEEN on a gone attachment */
 handover_demote(t);                                  /* the finished job's reads */
}
/* One event, by priority (stale, viewed, settled, BETWEEN, the oldest JOB_DONE). A candidate that carries
 * evidence (a view with bytes, BETWEEN, a read's DONE/ABSENT) is handed over only after one sample in this
 * call; after it the selection starts again, so a stale notification it caused goes first. */
static int emit(struct st *t, struct ub_store_event *ev) {
 int sampled = 0;
 for (;;) {
  int best = -1, again = 0;
  memset(ev, 0, sizeof *ev);
  for (unsigned i = 0; i < UB_STORE_D_MAX; i++) {
   struct st_dom *d = &t->dom_t[i];
   if (!d->ev_stale) continue;
   d->ev_stale = 0;
   ev->kind = UB_STORE_EV_DOMAIN_VIEWED; ev->domain = (uint8_t)i;
   return 1;
  }
  for (unsigned i = 0; i < UB_STORE_D_MAX && !again; i++) {
   struct st_dom *d = &t->dom_t[i];
   if (!d->ev_viewed) continue;
   if (!sampled) { handover_sample(t); sampled = again = 1; continue; }
   d->ev_viewed = 0;
   ev->kind = UB_STORE_EV_DOMAIN_VIEWED; ev->domain = (uint8_t)i; ev->source = d->view_src; ev->verified = d->view_verified;
   ev->u.view.media_gen = d->view_gen; ev->u.view.n = d->view_n; ev->u.view.bytes = t->scratch;
   return 1;
  }
  if (again) continue;
  for (unsigned i = 0; i < UB_STORE_D_MAX; i++) {
   struct st_dom *d = &t->dom_t[i];
   if (!d->ev_settled) continue;
   d->ev_settled = 0;
   ev->kind = UB_STORE_EV_DOMAIN_SETTLED; ev->domain = (uint8_t)i;
   ev->u.settled.mark = d->set_mark; ev->u.settled.media_gen = d->set_gen; ev->u.settled.saved = d->set_saved; ev->u.settled.reason = d->set_reason;
   return 1;
  }
  if (t->ev_between) {
   if (!sampled) { handover_sample(t); sampled = 1; continue; }
   t->ev_between = 0; t->emitted_between = 1;
   t->pool[t->ix].handed1 = 1;                         /* run 1's reads are handed over here, once */
   ev->kind = UB_STORE_EV_JOB_BETWEEN; ev->u.job.job_id = t->pool[t->ix].id; ev->u.job.user = t->pool[t->ix].user; ev->u.job.res = t->res;
   return 1;
  }
  for (unsigned i = 0; i < ST_POOL; i++)              /* one JOB_DONE, oldest id first, from its own slot */
   if (t->pool[i].state == JS_DONE && (best < 0 || t->pool[i].id < t->pool[best].id)) best = (int)i;
  if (best < 0) return 0;
  if (!sampled && done_evidence(t, best)) { handover_sample(t); sampled = 1; continue; }
  {
   struct st_job *j = &t->pool[best];
   j->state = JS_EMITTED; t->emitted_ix = best;
   ev->kind = UB_STORE_EV_JOB_DONE; ev->u.job.job_id = j->id; ev->u.job.user = j->user; ev->u.job.res = j->res;
   return 1;
  }
 }
}
/* Retires what the previous event lent. G3: only the runner's job (ACTIVE -> DONE) holds the slot and the
 * lock; its RAM files go under the lock. A job retired from the queue frees its pool slot alone. */
static void finish_event(struct st *t) {
 if (t->emitted_ix >= 0) {
  int i = t->emitted_ix;
  struct st_job *j = &t->pool[i];
  t->emitted_ix = -1;
  if (t->kind == K_EXPLICIT && t->ix == i && t->slot == SL_SETTLING) {
   if (t->lockfd >= 0) {                              /* only under the lock: a stale child may use job/ */
    for (unsigned k = 0; k < j->run1.count; k++) unlink_ram(j->run1.ram[k]);
    for (unsigned k = 0; k < t->run2.count; k++) unlink_ram(t->run2.ram[k]);
   }
   memset(j, 0, sizeof *j);
   memset(&t->run2, 0, sizeof t->run2);
   release_slot(t);
  } else memset(j, 0, sizeof *j);
 }
 if (t->emitted_between && t->answer == ANS_NONE) t->answer = ANS_ABORT;   /* unanswered: W_COMPOSE */
}
/* One step of work; 1 if anything was done. retire() and fence() run on every pass, before anything else
 * is selected; a pass that created an event reports it (G3, G8). */
static int work(struct st *t) {
 uint64_t n = now(t);
 int retired, fenced;
 if (t->tick_armed) {
  t->tick_armed = 0;
  sample(t, 0);
  fence(t);
  if (t->pipe >= 0) drain(t);
  if (t->slot == SL_RUNNING && t->pid && n >= t->deadline) { t->slot = SL_OVERDUE; t->late = 1; publish(t); }
  return 1;
 }
 if (t->t6_at && n >= t->t6_at) t->t6_at = 0;              /* the T6 hold is over: consumed when due */
 retired = retire(t);
 fenced = fence(t);
 if (retired || fenced) return 1;
 if (t->slot == SL_BETWEEN && t->emitted_between && t->answer != ANS_NONE) { between_go(t); return 1; }
 if (t->pipe >= 0 && t->pipe_ready) { t->pipe_ready = 0; drain(t); return 1; }
 if (t->pid && t->pipe < 0 && n >= t->reap_next) { reap(t); return 1; }
 if (t->slot == SL_IDLE || t->slot == SL_LOCKED_OUT) return schedule(t);
 return 0;
}
int ub_store_next(struct ub_store *s, struct ub_store_event *ev) {
 struct st *t = S(s);
 if (t->magic != ST_MAGIC || reentered(t)) return 0;
 finish_event(t);
 t->kick = 0;
 for (;;) {
  if (emit(t, ev)) return 1;
  if (!t->usable || !work(t)) return 0;
 }
}

/* ---- public API -------------------------------------------------------------------------------------- */
int ub_store_open(struct ub_store *s, const struct ub_store_cfg *cfg) {
 struct st *t = S(s);
 int fd;
 memset(t, 0, sizeof *t);
 t->magic = ST_MAGIC;
 t->cfg = *cfg;
 t->pipe = t->lockfd = -1;
 t->dom = -1; t->ix = -1; t->emitted_ix = -1;
 for (unsigned i = 0; i < cfg->write_firmware_count; i++) if (cfg->write_firmwares[i] == cfg->firmware) t->write_enabled = 1;
 for (unsigned i = 0; i < cfg->raw_firmware_count; i++) if (cfg->raw_firmwares[i] == cfg->firmware) t->raw_enabled = 1;
 if (t->write_enabled && !t->raw_enabled) {                  /* write => raw: a write entry without its raw entry is ignored */
  t->write_enabled = 0; t->write_dropped = 1;
  dprintf(2, "store: storage set %u is in the write list but not in the raw list: writes stay off\n", (unsigned)cfg->firmware);
 }
 fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
 if (fd >= 0) { if (read(fd, &t->boot, sizeof t->boot) != (ssize_t)sizeof t->boot) t->boot = 0; close(fd); }
 if (!t->boot) t->boot = (uint64_t)getpid() * 0x9E3779B97F4A7C15ull ^ now(t);
 if (!t->boot) t->boot = 1;
 t->usable = dir_ok("/tmp/.ub820") && dir_ok(UB_STORE_DIR) && dir_ok(UB_STORE_JOB_DIR);
 if (t->usable) {                                           /* the one lock inode: created, never unlinked */
  fd = open(UB_STORE_LOCK, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd >= 0) close(fd);                                   /* else lock_take reports it at each attempt */
 }
 ub_bus_blob_reap();
 t->last_reap = now(t);
 if (t->usable) {
  void *m = mmap(0, 2u * SCRATCH_HALF, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (m == MAP_FAILED) t->usable = 0; else t->scratch = m;
 }
 if (!t->usable) return -1;
 t->tick_armed = 1; t->kick = 1;
 sample(t, 0);
 return 0;
}
void ub_store_close(struct ub_store *s) {
 struct st *t = S(s);
 if (t->magic != ST_MAGIC || reentered(t)) return;          /* a hook may not close the store under its caller */
 if (t->pipe >= 0) close(t->pipe);
 if (t->lockfd >= 0) close(t->lockfd);
 if (t->scratch) munmap(t->scratch, 2u * SCRATCH_HALF);
 memset(t, 0, sizeof *t);
}
int ub_store_domain_add(struct ub_store *s, const struct ub_store_domain *d) {
 struct st *t = S(s);
 if (reentered(t) || !d->id || d->id >= UB_STORE_D_MAX || t->dom_t[d->id].d || !path_ok(d->target, UB_UFS_STICK_PREFIX) ||
     !d->freeze || !d->compose || !d->max_bytes || d->max_bytes > UB_STORE_DOMAIN_MAX ||
     !ub_ufs_owned(d->target) || (d->before && (!path_ok(d->before, UB_UFS_STICK_PREFIX) || !ub_ufs_owned(d->before))) ||
     (d->legacy && !path_ok(d->legacy, UB_UFS_STICK_PREFIX)) ||
     (d->kind != UB_STORE_K_OVERLAY && d->kind != UB_STORE_K_DOCUMENT) ||
     !d->admit_check != !d->admit_apply || !d->admit_apply != !d->covered) return -1;   /* all three or none (24) */
 t->dom_t[d->id].d = d;
 t->kick = 1;
 return 0;
}
unsigned ub_store_watch(const struct ub_store *s, struct ub_bus_watch *w, unsigned cap) {
 const struct st *t = CS(s);
 if (t->pipe < 0 || !cap) return 0;
 w[0].fd = t->pipe; w[0].events = POLLIN; w[0].reserved = 0;
 return 1;
}
uint64_t ub_store_deadline(const struct ub_store *s) {
 const struct st *t = CS(s);
 uint64_t d = t->last_tick + 1000;
 int idle = t->slot == SL_IDLE || t->slot == SL_LOCKED_OUT;
 if (!t->usable) return d;
 if (t->kick || t->tick_armed || (t->pipe >= 0 && t->pipe_ready) || events_pending(t) || t->emitted_ix >= 0 ||
     (t->emitted_between && t->answer != ANS_NONE)) return 0;
 if (t->pid && t->pipe < 0 && t->reap_next < d) d = t->reap_next;
 if (t->slot == SL_RUNNING && t->pid && t->deadline < d) d = t->deadline;
 if (idle && probe_wanted(t) && t->probe_at < d) d = t->probe_at;
 if (idle && t->t6_at && t->t6_at < d) {
  int waiting = 0;
  for (unsigned i = 0; i < ST_POOL; i++) if (t->pool[i].state == JS_QUEUED && !ops_write(&t->pool[i].run1)) waiting = 1;
  for (unsigned i = 0; i < UB_STORE_D_MAX; i++) if (t->dom_t[i].d && !t->dom_t[i].current) waiting = 1;
  if (waiting) d = t->t6_at;
 }
 if (idle)
  for (unsigned i = 0; i < UB_STORE_D_MAX; i++) {
   const struct st_dom *x = &t->dom_t[i];
   uint64_t due;
   if (!x->d) continue;
   if (x->dirty && flush_eligible(t, x)) {
    due = x->retry_at;
    if (x->urgency != UB_STORE_NOW && x->last_change + x->d->debounce_ms > due) due = x->last_change + x->d->debounce_ms;
    if (due < d) d = due;
   } else if (!x->current && reads_allowed(t) && x->retry_at < d) d = x->retry_at;
  }
 if (idle && d < t->lock_retry_at) d = t->lock_retry_at;       /* nothing starts before the next lock attempt */
 for (unsigned i = 0; i < ST_POOL; i++)                         /* admission deadlines: their own wakeup (G3) */
  if (t->pool[i].state == JS_QUEUED && t->pool[i].admitted_at + UB_STORE_ADMIT_MS < d) d = t->pool[i].admitted_at + UB_STORE_ADMIT_MS;
 return d;
}
void ub_store_dispatch(struct ub_store *s, int fd, short revents) {
 struct st *t = S(s);
 if (reentered(t) || fd != t->pipe || t->pipe < 0 || !(revents & (POLLIN | POLLHUP | POLLERR))) return;
 t->pipe_ready = 1;
}
void ub_store_tick(struct ub_store *s) {
 struct st *t = S(s);
 uint64_t n;
 if (reentered(t)) return;
 n = now(t);
 t->last_tick = n;
 if (n >= t->last_reap + 1000) { ub_bus_blob_reap(); t->last_reap = n; }   /* never gated on the lock */
 t->tick_armed = 1;
}
int ub_store_submit(struct ub_store *s, const struct ub_store_job_spec *spec, uint32_t *job_id) {
 struct st *t = S(s);
 int free_ix = -1;
 unsigned waiting = 0;
 if (reentered(t) || !t->usable || !spec || spec->run_count < 1 || spec->run_count > 2) return -1;
 for (unsigned i = 0; i < ST_POOL; i++) {
  if (t->pool[i].state == JS_FREE) { if (free_ix < 0) free_ix = (int)i; }
  else if (t->pool[i].state == JS_QUEUED) waiting++;
 }
 if (free_ix < 0 || waiting >= UB_STORE_QUEUE) return -1;
 {
  struct st_job *j = &t->pool[free_ix];
  if (ops_copy(t, &j->run1, spec->ops, spec->op_count, free_ix, 0)) { memset(&j->run1, 0, sizeof j->run1); return -1; }
  if (ops_write(&j->run1) && !t->write_enabled) { memset(&j->run1, 0, sizeof j->run1); return -2; }
  j->kind = spec->kind; j->startup = spec->startup ? 1 : 0; j->run_count = spec->run_count; j->user = spec->user;
  if (!++t->next_id) t->next_id = 1;
  j->id = t->next_id;
  j->state = JS_QUEUED;
  /* G1: the admission record, never rewritten */
  j->gen = readable(t) ? t->epoch : 0;
  j->admit_reason = j->gen ? 0 : reason_of_state(t);
  j->admitted_at = now(t);
  j->attempts = 0; j->handed1 = 0; j->inc = 0; j->inc_cls = 0;
  memset(&j->res, 0, sizeof j->res);
  /* an admission held during the slow probe backoff brings the next probe forward, at most once
   * per UB_STORE_ADMIT_MS, so the job gets one fresh probe inside its window */
  if (j->gen && probe_wanted(t) && t->probe_step >= BACKOFF_LAST && t->probe_at > j->admitted_at && !explicit_eligible(t, j) &&
      (!t->probe_boosted || j->admitted_at >= t->probe_boost_at + UB_STORE_ADMIT_MS)) {
   t->probe_at = j->admitted_at; t->probe_boosted = 1; t->probe_boost_at = j->admitted_at;
  }
  if (job_id) *job_id = j->id;
 }
 t->kick = 1;
 return 0;
}
int ub_store_continue(struct ub_store *s, uint32_t job_id, int decision, const struct ub_store_op *ops2, uint8_t op_count2) {
 struct st *t = S(s);
 if (reentered(t) || t->slot != SL_BETWEEN || t->kind != K_EXPLICIT || !t->emitted_between || t->answer != ANS_NONE ||
     t->pool[t->ix].id != job_id) return -1;
 if (decision == UB_STORE_CONT_RUN) {
  if (ops_copy(t, &t->run2, ops2, op_count2, t->ix, &t->pool[t->ix].run1)) { memset(&t->run2, 0, sizeof t->run2); return -1; }
  t->answer = ANS_RUN;
 } else if (decision == UB_STORE_CONT_DONE) t->answer = ANS_DONE;
 else if (decision == UB_STORE_CONT_ABORT) t->answer = ANS_ABORT;
 else return -1;
 t->kick = 1;
 return 0;
}

/* ---- engage.sock --------------------------------------------------------------------------------- */
static uint32_t *seq_slot(struct st *t, uint32_t session, uint32_t domain, int create) {
 for (unsigned i = 0; i < ST_SEQS; i++) if (t->seqs[i].session == session && t->seqs[i].domain == domain) return &t->seqs[i].seq;
 if (!create) return 0;
 for (unsigned i = 0; i < ST_SEQS; i++) if (!t->seqs[i].session) { t->seqs[i].session = session; t->seqs[i].domain = domain; t->seqs[i].seq = 0; return &t->seqs[i].seq; }
 return 0;
}
static void mark_changed(struct st *t, struct st_dom *d, unsigned urgency) {
 d->dirty = 1; d->notified = 0; d->unknown_held = 0;
 if (d->in_flight) d->after = 1;
 if (urgency == UB_STORE_NOW) { d->urgency = UB_STORE_NOW; d->retry_at = 0; }
 else if (d->urgency != UB_STORE_NOW) d->urgency = UB_STORE_LATER;
 d->last_change = now(t);
 t->kick = 1;
}
void ub_store_changed(struct ub_store *s, uint8_t domain, unsigned urgency) {
 struct st *t = S(s);
 if (reentered(t) || domain >= UB_STORE_D_MAX || !t->dom_t[domain].d) return;
 mark_changed(t, &t->dom_t[domain], urgency);
}
/* STORE_COMMIT_SUBMEM (stage 0) and STORE_STAGE_SUBMEM/_ENC (stage 1): one admission path.
 * A STAGE is answered DONE(UB_BUS_OK) whatever the gate and the media: it never takes a ref. */
static void on_commit(struct st *t, struct ub_bus_call *c, uint32_t domain, int stage) {
 struct ub_store_commit_hdr h;
 struct st_dom *d = &t->dom_t[domain];
 uint16_t len = 0;
 const uint8_t *body = ub_bus_call_body(c, &len);
 uint32_t session = ub_bus_call_session(c), *last;
 struct ub_bus_ref ref;
 struct st_ref *rec = 0;
 struct ub_store_cover cover[UB_STORE_COVER_MAX];
 unsigned n;
 int rc = ub_store_commit_hdr_get(body, len, domain, &h);
 if (rc) { ub_bus_refuse(c, rc); return; }
 if (!d->d || !d->d->admit_check || !d->d->admit_apply || !d->d->covered) { ub_bus_refuse(c, UB_STORE_R_DOMAIN); return; }
 last = seq_slot(t, session, domain, 0);                       /* claimed only once admitted, below */
 if (!last) {
  unsigned i;
  for (i = 0; i < ST_SEQS && t->seqs[i].session; i++) {}
  if (i == ST_SEQS) { ub_bus_busy(c, 1000); return; }
 }
 if (h.id.seq == 0 || (last && h.id.seq <= *last)) { ub_bus_refuse(c, UB_STORE_R_SEQ); return; }
 t->in_hook++;
 rc = d->d->admit_check(d->d->user, body + UB_STORE_COMMIT_HDR, h.delta_len, &h.media);
 t->in_hook--;
 if (rc) { ub_bus_refuse(c, rc); return; }
 if (stage) {
  if (ub_bus_done(c, UB_BUS_OK, 0, 0) != 0) return;
 } else if (!t->write_enabled || t->mstate != UB_STORE_M_VERIFIED) {
  uint8_t r[UB_STORE_DONE_BODY];
  uint32_t reason = t->write_enabled ? reason_of_state(t) : UB_STORE_W_GATE;
  r[0] = (uint8_t)reason; r[1] = r[2] = r[3] = 0;
  if (ub_bus_done(c, t->write_enabled ? UB_STORE_NOT_SAVED : UB_STORE_APPLIED_ONLY, r, sizeof r) != 0) return;
 } else {
  unsigned free_ref = ST_REFS, ahead = t->slot != SL_IDLE;
  uint32_t dl;
  for (unsigned i = 0; i < ST_POOL; i++) if (t->pool[i].state == JS_QUEUED) ahead++;
  dl = (ahead + 1) * 20000u;
  for (unsigned i = 0; i < ST_REFS; i++) if (!t->refs[i].used) { free_ref = i; break; }
  if (free_ref == ST_REFS) { ub_bus_busy(c, 1000); return; }
  if (ub_bus_defer(c, dl < UB_STORE_COMMIT_DEFER_MAX_MS ? dl : UB_STORE_COMMIT_DEFER_MAX_MS, &ref) != 0) return;
  rec = &t->refs[free_ref];
  memset(rec, 0, sizeof *rec);
  rec->ref = ref; rec->used = 1; rec->dom = (uint8_t)domain;
 }
 memset(cover, 0, sizeof cover);
 t->in_hook++;
 n = d->d->admit_apply(d->d->user, cover);                    /* only after the bus admitted it */
 t->in_hook--;
 if (n < 1 || n > UB_STORE_COVER_MAX) t->hook_defects++;      /* checked before any narrowing */
 else if (rec) { memcpy(rec->cover, cover, sizeof cover); rec->cover_n = (uint8_t)n; rec->cover_ok = 1; }
 if (!last) last = seq_slot(t, session, domain, 1);           /* a free entry was seen above */
 if (last) *last = h.id.seq;
 mark_changed(t, d, h.urgency);
}
static void on_get(struct st *t, struct ub_bus_call *c) {
 struct ub_store_get_hdr q;
 struct ub_store_answer_hdr a;
 uint8_t out[UB_STORE_ANSWER_HDR + UB_STORE_VALUE_MAX];
 uint16_t len = 0;
 const uint8_t *body = ub_bus_call_body(c, &len);
 struct st_dom *d;
 int current, n;
 if (ub_store_get_hdr_get(body, len, &q)) { ub_bus_answer(c, UB_BUS_E_LENGTH, 0, 0, 0); return; }
 if (q.domain >= UB_STORE_D_MAX || !t->dom_t[q.domain].d || !t->dom_t[q.domain].d->lookup) { ub_bus_answer(c, UB_STORE_V_NO_DOMAIN, 0, 0, 0); return; }
 d = &t->dom_t[q.domain];
 current = d->current && d->view_gen == t->epoch && readable(t);
 t->in_hook++;
 n = d->d->lookup(d->d->user, body + UB_STORE_GET_HDR, q.key_len, current, out + UB_STORE_ANSWER_HDR, UB_STORE_VALUE_MAX);
 t->in_hook--;
 if (n < 0 || n > (int)UB_STORE_VALUE_MAX) { ub_bus_answer(c, UB_BUS_E_LENGTH, 0, 0, 0); return; }
 memset(&a, 0, sizeof a);
 if (current) ub_store_media_ref((const struct ub_store *)(const void *)t, &a.media);
 a.view_rev = d->view_rev; a.value_len = (uint16_t)n;
 ub_store_answer_hdr_put(out, &a);
 if (!current) t->kick = 1;                                   /* a READ refresh may be due */
 ub_bus_answer(c, current ? UB_STORE_V_CURRENT : UB_STORE_V_NOT_CURRENT, 0, out, (uint16_t)(UB_STORE_ANSWER_HDR + n));
}
void ub_store_on_request(struct ub_store *s, struct ub_bus_call *call) {
 struct st *t = S(s);
 const struct ub_bus_op *op = ub_bus_call_op(call);
 if (reentered(t)) { ub_bus_answer(call, UB_BUS_E_OP, 0, 0, 0); return; }
 if (op->op == UB_STORE_OP_COMMIT_SUBMEM) on_commit(t, call, UB_STORE_D_SUBMEM, 0);
 else if (op->op == UB_STORE_OP_STAGE_SUBMEM) on_commit(t, call, UB_STORE_D_SUBMEM, 1);
 else if (op->op == UB_STORE_OP_STAGE_ENC) on_commit(t, call, UB_STORE_D_ENCODINGS, 1);   /* 0x0202 reserved: E_OP below */
 else if (op->op == UB_STORE_OP_GET) on_get(t, call);
 else if (op->kind == UB_BUS_K_QUERY) ub_bus_answer(call, UB_BUS_E_OP, 0, 0, 0);
 else ub_bus_refuse(call, UB_BUS_E_OP);
}
void ub_store_on_session(struct ub_store *s, uint32_t session, const struct ub_bus_peer *peer, int end) {
 struct st *t = S(s);
 (void)peer;
 if (reentered(t) || end != UB_BUS_END_GONE) return;
 for (unsigned i = 0; i < ST_SEQS; i++) if (t->seqs[i].session == session) memset(&t->seqs[i], 0, sizeof t->seqs[i]);
}
static uint8_t wire_slot(const struct st *t) {
 switch (t->slot) {
 case SL_IDLE: return UB_STORE_S_IDLE;
 case SL_OVERDUE: return UB_STORE_S_OVERDUE;
 case SL_BETWEEN: return UB_STORE_S_BETWEEN;
 case SL_LOCKED_OUT: return UB_STORE_S_LOCKED_OUT;
 default: return UB_STORE_S_RUNNING;                          /* RUNNING, REAPING, a JOB_DONE not yet taken */
 }
}
uint16_t ub_store_render_state(void *store, uint16_t topic, uint32_t *rev, uint8_t *body, uint16_t cap) {
 struct st *t = S(store);
 struct ub_store_state_hdr h;
 unsigned n = 0;
 (void)topic;
 if (cap < UB_STORE_STATE_MAX) return 0;
 ub_store_status((const struct ub_store *)store, &h);
 for (unsigned i = 1; i < UB_STORE_D_MAX; i++) {
  const struct st_dom *d = &t->dom_t[i];
  struct ub_store_state_dom e;
  if (!d->d) continue;
  e.domain = (uint8_t)i; e.reserved = 0; e.view_rev = d->view_rev;
  e.flags = (uint8_t)((d->dirty ? UB_STORE_F_DIRTY : 0) | (d->current && d->view_gen == t->epoch ? UB_STORE_F_CURRENT : 0) |
                      (d->retry_at > now(t) ? UB_STORE_F_RETRY_WAIT : 0) | (d->unknown_held ? UB_STORE_F_UNKNOWN_HELD : 0) |
                      (d->in_flight ? UB_STORE_F_COVERED : 0));
  ub_store_state_dom_put(body + UB_STORE_STATE_HDR + n * UB_STORE_STATE_DOM, &e);
  n++;
 }
 h.domain_count = (uint8_t)n;
 ub_store_state_hdr_put(body, &h);
 *rev = t->state_rev;
 return (uint16_t)(UB_STORE_STATE_HDR + n * UB_STORE_STATE_DOM);
}
void ub_store_status(const struct ub_store *s, struct ub_store_state_hdr *out) {
 const struct st *t = CS(s);
 memset(out, 0, sizeof *out);
 out->boot_lo = (uint32_t)t->boot; out->boot_hi = (uint32_t)(t->boot >> 32);
 out->media_gen = readable(t) ? t->epoch : 0;
 out->media_state = t->mstate;
 out->write_gate = (uint8_t)t->write_enabled;
 out->slot_state = wire_slot(t);
 out->job_id = t->slot == SL_IDLE || t->slot == SL_LOCKED_OUT ? 0 : t->res.job_id;
 out->overdue_ms = t->slot == SL_OVERDUE && now(t) > t->deadline ? (uint32_t)(now(t) - t->deadline) : 0;
 out->media_reason = t->mstate == UB_STORE_M_VERIFIED ? 0 : t->reason;
}
void ub_store_media_ref(const struct ub_store *s, struct ub_bus_media_ref *out) {
 const struct st *t = CS(s);
 memset(out, 0, sizeof *out);
 if (!readable(t)) return;
 out->store_boot_lo = (uint32_t)t->boot; out->store_boot_hi = (uint32_t)(t->boot >> 32); out->media_gen = t->epoch;
}
int ub_store_write_enabled(const struct ub_store *s) { return CS(s)->write_enabled; }
void ub_store_dump(const struct ub_store *s, struct ub_bus_json *j) {
 const struct st *t = CS(s);
 ub_bus_json_begin(j, "store");
 ub_bus_json_u32(j, "media_state", t->mstate);
 ub_bus_json_u32(j, "media_gen", readable(t) ? t->epoch : 0);
 ub_bus_json_u32(j, "epoch", t->epoch);
 ub_bus_json_u32(j, "slot", t->slot);
 ub_bus_json_u32(j, "job", t->res.job_id);
 ub_bus_json_i32(j, "pid", (int32_t)t->pid);
 ub_bus_json_bool(j, "write_gate", t->write_enabled);
 ub_bus_json_bool(j, "raw_enabled", t->raw_enabled);
 ub_bus_json_bool(j, "write_dropped", t->write_dropped);
 ub_bus_json_u32(j, "host", t->id.host_no);
 ub_bus_json_u32(j, "fs", t->id.fs);
 ub_bus_json_u32(j, "probe_out", t->probe_out);
 ub_bus_json_u32(j, "hook_defects", t->hook_defects);
 ub_bus_json_u32(j, "superseded", t->superseded);
 ub_bus_json_u32(j, "cover_defects", t->cover_defects);
 ub_bus_json_array(j, "ring");
 for (uint64_t i = t->ring_n > ST_RING ? t->ring_n - ST_RING : 0; i < t->ring_n; i++) {   /* seq = i */
  const typeof(t->ring[0]) *r = &t->ring[i % ST_RING];
  ub_bus_json_begin(j, 0);
  ub_bus_json_u64(j, "seq", i); ub_bus_json_u64(j, "t", r->t); ub_bus_json_u64(j, "since", r->since);
  ub_bus_json_u32(j, "src", r->src); ub_bus_json_u32(j, "from", r->from); ub_bus_json_u32(j, "to", r->to);
  ub_bus_json_u32(j, "mm", r->mm); ub_bus_json_u32(j, "gen", r->gen);
  ub_bus_json_end(j);
 }
 ub_bus_json_end(j);
 ub_bus_json_end(j);
}
