/* The ufs record grammar: one specification, two users.
 *
 * The ufs tool (tools/ufs/ufs3.c) emits every record through ub_ufs_gram_step on its own copy of
 * the run's grammar state and refuses to emit anything the grammar rejects; the store
 * (platform/store/store.c) parses every record through the same function and classifies a reaped
 * run only through ub_ufs_gram_classify. The tool's dispatcher stops and settles its exit code by
 * ub_ufs_gram_stops and ub_ufs_gram_exit, the same rules the classifier uses to decide whether a
 * run is complete. Nothing else in either program knows the order of phases.
 *
 * Freestanding (stdint only, no division, no libc): it is compiled into the tool, which links the
 * player's libc 2.20 without its headers, and into engage.
 *
 * The specification, per op (opcode opc; states below):
 *   INIT --P_BEGIN(call none, rc 0, aux = opc)--> OPEN
 *   transitions: UB_UFS_GRAM_T (first matching row wins);
 *   P_PROBE: once per run, in OPEN, its call the op's first check (UB_UFS_GRAM_FIRST_CHECK); mode r
 *     rc 0 and aux 0; mode v rc = a known file system (the pinned one when the run carries a volume)
 *     and aux 1..UB_UFS_ANCHOR_MAX; a probe op in mode v only right after its P_VOLUME;
 *   P_VOLUME: mode v, a probe op, in OPEN, before P_PROBE, once; call none, rc = vol_lba below the
 *     disk's size, aux = vbr_digest != 0, equal to the pinned volume when the run carries one;
 *   P_CHECK_FAIL before the run's P_PROBE: the op's first check only (its call as above); a run has
 *     at most one P_CHECK_FAIL (a failed check ends the run's provider calls): only that op's P_END
 *     may follow it, and no op begins after it;
 *   P_CALL_FAIL: rc -1, aux 0; only after the run's first passing check (P_PROBE), only the calls the op's state
 *     makes (its rows in UB_UFS_GRAM_T), each call at most once per op, a follow-up failure only
 *     after the failure it follows (a close after its read, a cleanup after a presence failure);
 *   P_CHECK_FAIL: only at the tool's check sites (rows in UB_UFS_GRAM_T: state, last failure, call);
 *   P_END: UB_UFS_GRAM_END (state, opcodes, class, what it needs);
 *   caps: UB_UFS_RECORDS_PER_OP per op, UB_UFS_RECORDS_MAX per run, checked before any change.
 *   P_STAGED: aux = the staged length, at most UB_UFS_FILE_MAX;
 * Per run: ops in order, one at a time, none after an op the dispatcher stops at (ub_ufs_gram_stops);
 * consecutive n from 0; the run's token. A record that breaks
 * any rule is a gap: nothing after it is evidence, ops ended before it keep their class.
 * Mandatory records: BEGIN and END of every executed op; P_PROBE (or the failing check) once per run;
 * a write's STAGED, REPLACE_INTENT and REPLACED before its DONE (the states enforce it).
 *
 * Presence steps: a presence step is one bracket, check, its calls,
 * check: mode v check(RAW), the raw walk of the parent folder, UFS_Stat of the name and of its .old,
 * check(STAT); mode r check(STAT), the two Stats, check(STAT). No folder is ever enumerated through
 * libufs: OPENDIR, READDIR and CLOSEDIR have no row, so a record naming them is a gap.
 * After P_CALL_FAIL(RAW) there is no check site by construction. A raw failure is not a
 * provider call (nothing happened on the stick since the step's pre-check), so a read, a load or a
 * mkdir ends at once (P_END 14, nothing owed) and a write unstages: its next check is unstage()'s
 * check(UNLINK_NEW) from FAILING, whose row admits RAW and STAT in its after-mask. There is
 * deliberately no KF(FAILING, RAW) row. After P_CALL_FAIL(STAT) a read, load or mkdir owes its
 * post-check (op_end: KF(FAILING, STAT)); a write unstages as above.
 */
#ifndef UB_STORE_UFS_GRAMMAR_H
#define UB_STORE_UFS_GRAMMAR_H
#include <stdint.h>
#include "platform/store/ufs_abi.h"

enum ub_ufs_gram_state {
 UB_GS_INIT = 0, UB_GS_OPEN, UB_GS_FROM_OLD, UB_GS_STAGED, UB_GS_INTENT, UB_GS_REPLACED, UB_GS_CLEANUP,
 UB_GS_FAILING, UB_GS_POST_R2, UB_GS_POST_INTENT, UB_GS_ENDED
};
#define UB_GS(x) (1u << UB_GS_##x)
#define UB_GS_PRE (UB_GS(OPEN) | UB_GS(FROM_OLD) | UB_GS(STAGED) | UB_GS(FAILING))   /* before the intent */
#define UB_GO(x) (1u << UB_UFS_OP_##x)
#define UB_GO_RD (UB_GO(READ) | UB_GO(LOAD))
#define UB_GO_ALL (UB_GO(PROBE) | UB_GO(READ) | UB_GO(LOAD) | UB_GO(WRITE) | UB_GO(MKDIR))
#define UB_GC(x) (1u << UB_UFS_C_##x)

/* The call of each opcode's first check (W0 for a write). */
static const uint8_t UB_UFS_GRAM_FIRST_CHECK[6] = {
 0, UB_UFS_C_MEDIAINFO, UB_UFS_C_OPEN_SRC, UB_UFS_C_OPEN_SRC, UB_UFS_C_OPEN_NEW, UB_UFS_C_MKDIR };
/* Transitions: from (state mask), phase, call, opcodes, to, needs, after (a mask of UB_GC: the op's
 * last recorded call failure must be one of them, UB_GC(NONE) for none yet; 0: any).
 * P_CHECK_FAIL rows are the tool's check sites: check(call) runs at exactly these points, so its
 * call names the site (the call about to be made, or just made for an op's post-check). */
#define UB_GN_PROBED  1u    /* the run's P_PROBE seen */
#define UB_GN_MODE_V  2u
#define UB_GN_R1      4u    /* the op's intent was RENAME_R1 (the target existed) */
#define UB_GN_R2      8u    /* the op's intent was RENAME_R2 (a new target) */
#define UB_GN_FIRST  16u    /* the op's first check: never after the op's own P_PROBE */
struct ub_ufs_gram_tr { uint16_t from; uint8_t phase, call, opcs, to, needs; uint32_t after; };
#define UB_GT_CF(from, call, opcs, to, needs, after) {from, UB_UFS_P_CALL_FAIL, UB_UFS_C_##call, opcs, to, UB_GN_PROBED | (needs), after}
#define UB_GT_KF(from, call, opcs, to, needs, after) {from, UB_UFS_P_CHECK_FAIL, UB_UFS_C_##call, opcs, to, needs, after}
#define UB_GA_NONE   UB_GC(NONE)
#define UB_GA_STALE  (UB_GC(NONE) | UB_GC(UNLINK_STALE))          /* a failed stale unlink is advisory */
/* the failures after which a write removes its staged .new (unstage) */
#define UB_GA_UNSTAGE (UB_GC(WRITE) | UB_GC(CLOSE_NEW) | UB_GC(OPEN_BACK) | UB_GC(READ_BACK) | UB_GC(CLOSE_BACK) | \
                       UB_GC(CLOSE_TO) | UB_GC(STAT) | UB_GC(RAW))
static const struct ub_ufs_gram_tr UB_UFS_GRAM_T[] = {
 /* progress records */
 {UB_GS(OPEN),     UB_UFS_P_STAGED,         UB_UFS_C_CLOSE_BACK, UB_GO(WRITE), UB_GS_STAGED,   UB_GN_PROBED, UB_GA_NONE},
 {UB_GS(STAGED),   UB_UFS_P_REPLACE_INTENT, UB_UFS_C_RENAME_R1,  UB_GO(WRITE), UB_GS_INTENT,   0, UB_GA_STALE},
 {UB_GS(STAGED),   UB_UFS_P_REPLACE_INTENT, UB_UFS_C_RENAME_R2,  UB_GO(WRITE), UB_GS_INTENT,   0, UB_GA_NONE},    /* a new target: no stale unlink was made */
 {UB_GS(INTENT),   UB_UFS_P_REPLACED,       UB_UFS_C_RENAME_R2,  UB_GO(WRITE), UB_GS_REPLACED, 0, 0},
 {UB_GS(OPEN),     UB_UFS_P_FROM_OLD,       UB_UFS_C_OPEN_OLD,   UB_GO(LOAD),  UB_GS_FROM_OLD, UB_GN_PROBED | UB_GN_MODE_V, UB_GA_NONE},

 /* P_CALL_FAIL: the calls each state makes */
 /* presence (read, load after a failed open; mkdir's confirmation; W1b's raw read-back) */
 UB_GT_CF(UB_GS(OPEN),     RAW,          UB_GO_RD | UB_GO(MKDIR) | UB_GO(WRITE), UB_GS_FAILING, UB_GN_MODE_V, UB_GA_NONE),   /* presence; W1b */
 UB_GT_CF(UB_GS(OPEN),     STAT,         UB_GO_RD | UB_GO(MKDIR), UB_GS_FAILING, 0, UB_GA_NONE),
 /* read, load: the read and its close; load: .old's open */
 UB_GT_CF(UB_GS(OPEN) | UB_GS(FROM_OLD), READ,      UB_GO_RD, UB_GS_FAILING, 0, UB_GA_NONE),
 UB_GT_CF(UB_GS(OPEN) | UB_GS(FROM_OLD), CLOSE_SRC, UB_GO_RD, UB_GS_FAILING, 0, UB_GA_NONE),
 UB_GT_CF(UB_GS(FAILING),  CLOSE_SRC,    UB_GO_RD,     UB_GS_FAILING, 0, UB_GC(READ)),
 UB_GT_CF(UB_GS(FROM_OLD), OPEN_OLD,     UB_GO(LOAD),  UB_GS_FAILING, 0, UB_GA_NONE),
 /* write before STAGED: staging and its read-back */
 UB_GT_CF(UB_GS(OPEN),     OPEN_NEW,     UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_NONE),
 UB_GT_CF(UB_GS(OPEN),     WRITE,        UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_NONE),
 UB_GT_CF(UB_GS(OPEN),     CLOSE_NEW,    UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_NONE),
 UB_GT_CF(UB_GS(OPEN),     OPEN_BACK,    UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_NONE),
 UB_GT_CF(UB_GS(OPEN),     READ_BACK,    UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_NONE),
 UB_GT_CF(UB_GS(OPEN),     CLOSE_BACK,   UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_NONE),
 UB_GT_CF(UB_GS(FAILING),  CLOSE_BACK,   UB_GO(WRITE), UB_GS_FAILING, 0, UB_GC(READ_BACK)),
 /* write after STAGED: the target's existence, the stale .old, the presence step (W3, W3') */
 UB_GT_CF(UB_GS(STAGED),   CLOSE_TO,     UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_NONE),
 UB_GT_CF(UB_GS(STAGED),   UNLINK_STALE, UB_GO(WRITE), UB_GS_STAGED,  0, UB_GA_NONE),   /* advisory; presence decides */
 UB_GT_CF(UB_GS(STAGED),   RAW,          UB_GO(WRITE), UB_GS_FAILING, UB_GN_MODE_V, UB_GA_STALE),   /* W3, W3' */
 UB_GT_CF(UB_GS(STAGED),   STAT,         UB_GO(WRITE), UB_GS_FAILING, UB_GN_MODE_V, UB_GA_STALE),
 /* write: removing .new (unstage) after a read-back mismatch, a presence verdict or a staging error */
 UB_GT_CF(UB_GS(OPEN) | UB_GS(STAGED), UNLINK_NEW, UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_STALE),
 UB_GT_CF(UB_GS(FAILING),  UNLINK_NEW,   UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_UNSTAGE),
 /* write after the intent */
 UB_GT_CF(UB_GS(INTENT),   RENAME_R1,    UB_GO(WRITE), UB_GS_POST_INTENT, UB_GN_R1, 0),
 UB_GT_CF(UB_GS(INTENT),   RENAME_R2,    UB_GO(WRITE), UB_GS_POST_R2,     0, 0),
 UB_GT_CF(UB_GS(POST_R2),  RENAME_BACK,  UB_GO(WRITE), UB_GS_POST_INTENT, UB_GN_R1, UB_GC(RENAME_R2)),
 UB_GT_CF(UB_GS(REPLACED), UNLINK_OLD,   UB_GO(WRITE), UB_GS_CLEANUP,     0, 0),

 /* P_CHECK_FAIL: the check sites (before the run's P_PROBE only an op's first check, see step) */
 UB_GT_KF(UB_GS(OPEN),     MEDIAINFO,    UB_GO(PROBE), UB_GS_FAILING, UB_GN_FIRST, UB_GA_NONE),
 /* read, load */
 UB_GT_KF(UB_GS(OPEN),     OPEN_SRC,     UB_GO_RD,     UB_GS_FAILING, UB_GN_FIRST, UB_GA_NONE),
 /* the presence step's two check sites (read, load, mkdir); op_end's check after a failed Stat */
 UB_GT_KF(UB_GS(OPEN),     RAW,          UB_GO_RD | UB_GO(MKDIR), UB_GS_FAILING, UB_GN_MODE_V, UB_GA_NONE),   /* before (mode v) */
 UB_GT_KF(UB_GS(OPEN),     STAT,         UB_GO_RD | UB_GO(MKDIR), UB_GS_FAILING, 0, UB_GA_NONE),   /* before (mode r), after */
 UB_GT_KF(UB_GS(FAILING),  STAT,         UB_GO_RD | UB_GO(MKDIR), UB_GS_FAILING, 0, UB_GC(STAT)),
 UB_GT_KF(UB_GS(OPEN),     OPEN_OLD,     UB_GO(LOAD),  UB_GS_FAILING, UB_GN_MODE_V, UB_GA_NONE),           /* before P_FROM_OLD */
 UB_GT_KF(UB_GS(FAILING),  OPEN_OLD,     UB_GO(LOAD),  UB_GS_FAILING, UB_GN_MODE_V, UB_GC(OPEN_OLD)),
 UB_GT_KF(UB_GS(OPEN) | UB_GS(FROM_OLD), CLOSE_SRC, UB_GO_RD, UB_GS_FAILING, 0, UB_GA_NONE),
 UB_GT_KF(UB_GS(FAILING),  CLOSE_SRC,    UB_GO_RD,     UB_GS_FAILING, 0, UB_GC(READ) | UB_GC(CLOSE_SRC)),
 /* mkdir */
 UB_GT_KF(UB_GS(OPEN),     MKDIR,        UB_GO(MKDIR), UB_GS_FAILING, 0, UB_GA_NONE),   /* first, and after the mkdir */
 /* write before the intent */
 UB_GT_KF(UB_GS(OPEN),     OPEN_NEW,     UB_GO(WRITE), UB_GS_FAILING, UB_GN_FIRST, UB_GA_NONE),
 UB_GT_KF(UB_GS(FAILING),  OPEN_NEW,     UB_GO(WRITE), UB_GS_FAILING, 0, UB_GC(OPEN_NEW)),
 UB_GT_KF(UB_GS(OPEN),     OPEN_BACK,    UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_NONE),
 UB_GT_KF(UB_GS(OPEN),     CLOSE_BACK,   UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_NONE),
 UB_GT_KF(UB_GS(OPEN) | UB_GS(STAGED), UNLINK_NEW, UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_STALE),
 UB_GT_KF(UB_GS(FAILING),  UNLINK_NEW,   UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_UNSTAGE | UB_GC(UNLINK_NEW)),
 UB_GT_KF(UB_GS(STAGED),   OPEN_TO,      UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_NONE),
 UB_GT_KF(UB_GS(STAGED),   UNLINK_STALE, UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_NONE),
 UB_GT_KF(UB_GS(STAGED),   RAW,          UB_GO(WRITE), UB_GS_FAILING, UB_GN_MODE_V, UB_GA_STALE),   /* W3/W3' before */
 UB_GT_KF(UB_GS(STAGED),   STAT,         UB_GO(WRITE), UB_GS_FAILING, UB_GN_MODE_V, UB_GA_STALE),   /* W3/W3' after */
 UB_GT_KF(UB_GS(STAGED),   RENAME_R1,    UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_STALE),
 UB_GT_KF(UB_GS(STAGED),   RENAME_R2,    UB_GO(WRITE), UB_GS_FAILING, 0, UB_GA_NONE),     /* a new target only */
 /* write after the intent (lost() is 10 from here) */
 UB_GT_KF(UB_GS(INTENT),   RENAME_R2,    UB_GO(WRITE), UB_GS_POST_INTENT, 0, 0),           /* W5 before (after RENAME_R1), W6 */
 UB_GT_KF(UB_GS(POST_INTENT), RENAME_R1, UB_GO(WRITE), UB_GS_POST_INTENT, 0, UB_GC(RENAME_R1)),
 UB_GT_KF(UB_GS(POST_R2),  RENAME_R2,    UB_GO(WRITE), UB_GS_POST_INTENT, UB_GN_R2, UB_GC(RENAME_R2)),
 UB_GT_KF(UB_GS(POST_R2),  RENAME_BACK,  UB_GO(WRITE), UB_GS_POST_INTENT, UB_GN_R1, UB_GC(RENAME_R2)),
 UB_GT_KF(UB_GS(POST_INTENT), RENAME_BACK, UB_GO(WRITE), UB_GS_POST_INTENT, 0, UB_GC(RENAME_BACK)),
 UB_GT_KF(UB_GS(REPLACED), UNLINK_OLD,   UB_GO(WRITE), UB_GS_CLEANUP, 0, 0),
 UB_GT_KF(UB_GS(CLEANUP),  UNLINK_OLD,   UB_GO(WRITE), UB_GS_CLEANUP, 0, UB_GC(UNLINK_OLD)),
};
/* P_END: from (state mask), opcodes, class, needs (PROBED, CHECKED: a check failed in this op,
 * UNCHECKED: none failed, UB_GE_R1, UB_GE_R2: the intent was RENAME_R1, RENAME_R2; AUX: aux =
 * CLEANUP_UNVERIFIED; else aux 0). */
#define UB_GE_PROBED  1u
#define UB_GE_CHECKED 2u
#define UB_GE_R1      4u
#define UB_GE_AUX     8u
#define UB_GE_R2     16u
#define UB_GE_UNCHECKED 32u   /* no check failed in this op (a failed check before the intent ends 13) */
struct ub_ufs_gram_end { uint16_t from; uint8_t opcs, cls, needs; };
static const struct ub_ufs_gram_end UB_UFS_GRAM_END[] = {
 {UB_GS(OPEN),        UB_GO(PROBE) | UB_GO_RD | UB_GO(MKDIR), UB_UFS_DONE,       UB_GE_PROBED},
 {UB_GS(OPEN),        UB_GO_RD,                 UB_UFS_ABSENT,     UB_GE_PROBED},
 {UB_GS(OPEN),        UB_GO_RD,                 UB_UFS_TOO_LARGE,  UB_GE_PROBED},
 {UB_GS(OPEN),        UB_GO_RD,                 UB_UFS_FAILED,     UB_GE_PROBED},
 {UB_GS(OPEN),        UB_GO(MKDIR),             UB_UFS_FAILED,     UB_GE_PROBED}, /* mkdir's confirmation found no folder,
                                                                                    * or the views disagree (no call failed) */
 {UB_GS(OPEN),        UB_GO(WRITE),             UB_UFS_USAGE,      0},            /* before its first check */
 {UB_GS(OPEN),        UB_GO(WRITE),             UB_UFS_TOO_LARGE,  0},            /* W1a */
 {UB_GS(OPEN),        UB_GO(WRITE),             UB_UFS_FAILED,     0},            /* W1a: an unusable source */
 {UB_GS(FROM_OLD),    UB_GO(LOAD),              UB_UFS_DONE,       0},
 {UB_GS(FROM_OLD),    UB_GO(LOAD),              UB_UFS_TOO_LARGE,  0},
 {UB_GS(FROM_OLD),    UB_GO(LOAD),              UB_UFS_FAILED,     0},
 {UB_GS(STAGED),      UB_GO(WRITE),             UB_UFS_FAILED,     0},
 {UB_GS(FAILING),     UB_GO_ALL,                UB_UFS_FAILED,     UB_GE_UNCHECKED},
 {UB_GS(FAILING),     UB_GO_ALL,                UB_UFS_CONTINUITY, UB_GE_CHECKED},
 {UB_GS(POST_R2),     UB_GO(WRITE),             UB_UFS_UNKNOWN,    UB_GE_R2},     /* a new target: no rollback */
 {UB_GS(POST_R2),     UB_GO(WRITE),             UB_UFS_RESTORED,   UB_GE_R1},
 {UB_GS(POST_INTENT), UB_GO(WRITE),             UB_UFS_UNKNOWN,    0},
 {UB_GS(REPLACED),    UB_GO(WRITE),             UB_UFS_DONE,       0},
 {UB_GS(CLEANUP),     UB_GO(WRITE),             UB_UFS_DONE,       UB_GE_AUX},
};

/* What a run is: its mode, ops, "!" flags and the attachment it carries. */
struct ub_ufs_gram_ctx {
 uint8_t mode, count, known, pinned_fs;          /* known: the expected identity names a volume */
 uint8_t opc[UB_UFS_OPS_MAX], stop[UB_UFS_OPS_MAX];
 uint32_t pinned_lba, pinned_digest;
 uint64_t disk_sectors;
};
struct ub_ufs_gram_op { uint8_t state, cls, cleanup, checked, intent_call, nrec, last_phase, closed_before_gap, from_old, last_fail_call, probed; uint32_t failed_calls; };
struct ub_ufs_gram {
 struct ub_ufs_gram_ctx c;
 uint32_t token;
 uint8_t n, next_op, in_op, gap, probe_seen, vol_seen, probe_fs, last_phase;
 uint8_t first_mm, later_mm;      /* the failed first check's mismatch; the first later one */
 uint8_t check_failed;            /* the run's one P_CHECK_FAIL was seen */
 uint32_t vol_lba, vol_digest;
 struct ub_ufs_gram_op op[UB_UFS_OPS_MAX];
};

static inline void ub_ufs_gram_init(struct ub_ufs_gram *g, const struct ub_ufs_gram_ctx *c, uint32_t token) {
 uint8_t *z = (uint8_t *)g;
 for (unsigned i = 0; i < sizeof *g; i++) z[i] = 0;
 g->c = *c; g->token = token;
}
static inline void ub_ufs_gram_gap(struct ub_ufs_gram *g) {
 if (g->gap) return;
 g->gap = 1;
 for (unsigned i = 0; i < UB_UFS_OPS_MAX; i++) g->op[i].closed_before_gap = g->op[i].state == UB_GS_ENDED;
}
static inline int ub_ufs_gram_known_fs(int32_t fs) { return fs == UB_UFS_FS_FAT32; }
/* Does the run stop after op i, ended with class cls and aux? (the tool's dispatcher rule) */
static inline int ub_ufs_gram_stops(const struct ub_ufs_gram_ctx *c, unsigned i, uint8_t cls, uint8_t cleanup) {
 if (cls == UB_UFS_UNKNOWN || cls == UB_UFS_CONTINUITY || cls == UB_UFS_RESTORED) return 1;
 if (cleanup) return 1;                                             /* W6: the run ends after the replacement */
 if (c->stop[i] && cls != UB_UFS_DONE) return 1;
 return 0;
}
/* The exit code of a run whose ops ended as recorded (the tool exits with exactly this). */
static inline uint8_t ub_ufs_gram_exit(const struct ub_ufs_gram *g) {
 uint8_t first_bad = 0;
 for (unsigned i = 0; i < g->c.count && i < UB_UFS_OPS_MAX; i++) {
  const struct ub_ufs_gram_op *o = &g->op[i];
  uint8_t cls;
  if (o->state != UB_GS_ENDED) break;
  cls = o->cls;
  if (cls != UB_UFS_DONE && cls != UB_UFS_ABSENT && !first_bad) first_bad = cls;
  if (ub_ufs_gram_stops(&g->c, i, cls, o->cleanup)) {
   if (cls != UB_UFS_DONE && cls != UB_UFS_ABSENT) return cls;
   break;
  }
 }
 return first_bad;
}
/* One record. 0 taken; -1 refused: the state is then a gap (nothing else changed). */
static inline int ub_ufs_gram_step(struct ub_ufs_gram *g, const struct ub_ufs_record *r) {
 const struct ub_ufs_gram_ctx *c = &g->c;
 struct ub_ufs_gram_op *o;
 uint8_t opc, to = 0, ok = 0, v = c->mode == UB_UFS_MODE_VERIFIED;
 if (g->gap) return -1;
 if (r->token != g->token || r->n != g->n || g->n >= UB_UFS_RECORDS_MAX || r->op >= c->count || r->op >= UB_UFS_OPS_MAX ||
     r->phase < UB_UFS_P_BEGIN || r->phase > UB_UFS_P_VOLUME || r->call >= UB_UFS_C_COUNT) goto bad;
 o = &g->op[r->op];
 opc = c->opc[r->op];
 if (opc < UB_UFS_OP_PROBE || opc > UB_UFS_OP_MKDIR) goto bad;
 if (o->nrec >= UB_UFS_RECORDS_PER_OP) goto bad;                    /* caps before any change */
 if (r->phase == UB_UFS_P_BEGIN) {
  if (g->in_op || g->check_failed || r->op != g->next_op || r->call != UB_UFS_C_NONE || r->rc != 0 || r->aux != opc) goto bad;
  if (r->op && ub_ufs_gram_stops(c, r->op - 1u, g->op[r->op - 1u].cls, g->op[r->op - 1u].cleanup)) goto bad;   /* the run stopped */
  o->state = UB_GS_OPEN; g->in_op = 1;
  goto took;
 }
 if (!g->in_op || r->op != g->next_op) goto bad;
 if (g->check_failed && r->phase != UB_UFS_P_END) goto bad;           /* after a failed check: its END only */
 switch (r->phase) {
 case UB_UFS_P_VOLUME:
  if (opc != UB_UFS_OP_PROBE || !v || o->state != UB_GS_OPEN || g->probe_seen || g->vol_seen || r->call != UB_UFS_C_NONE ||
      !r->aux || (uint64_t)(uint32_t)r->rc >= c->disk_sectors) goto bad;
  if (c->known && ((uint32_t)r->rc != c->pinned_lba || r->aux != c->pinned_digest)) goto bad;
  g->vol_seen = 1; g->vol_lba = (uint32_t)r->rc; g->vol_digest = r->aux;
  goto took;
 case UB_UFS_P_PROBE:
  if (o->state != UB_GS_OPEN || g->probe_seen || r->call != UB_UFS_GRAM_FIRST_CHECK[opc]) goto bad;
  if (v) {
   if (!ub_ufs_gram_known_fs(r->rc) || r->aux < 1 || r->aux > UB_UFS_ANCHOR_MAX) goto bad;
   if (c->known && r->rc != c->pinned_fs) goto bad;
   if (opc == UB_UFS_OP_PROBE && g->last_phase != UB_UFS_P_VOLUME) goto bad;   /* adjacent discovery evidence */
  } else if (r->rc != 0 || r->aux != 0) goto bad;
  g->probe_seen = 1; g->probe_fs = (uint8_t)r->rc; o->probed = 1;
  goto took;
 case UB_UFS_P_END: {
  uint8_t cleanup = r->aux == UB_UFS_END_CLEANUP_UNVERIFIED;
  if (r->call != UB_UFS_C_NONE || (r->aux && !cleanup)) goto bad;
  for (unsigned k = 0; k < sizeof UB_UFS_GRAM_END / sizeof UB_UFS_GRAM_END[0] && !ok; k++) {
   const struct ub_ufs_gram_end *e = &UB_UFS_GRAM_END[k];
   if (!(e->from & (1u << o->state)) || !(e->opcs & (1u << opc)) || r->rc != e->cls) continue;
   if ((e->needs & UB_GE_PROBED) && !g->probe_seen) continue;
   if ((e->needs & UB_GE_CHECKED) && !o->checked) continue;
   if ((e->needs & UB_GE_UNCHECKED) && o->checked) continue;
   if ((e->needs & UB_GE_R1) && o->intent_call != UB_UFS_C_RENAME_R1) continue;
   if ((e->needs & UB_GE_R2) && o->intent_call != UB_UFS_C_RENAME_R2) continue;
   if (((e->needs & UB_GE_AUX) != 0) != (cleanup != 0)) continue;
   ok = 1;
  }
  if (!ok) goto bad;
  o->cls = (uint8_t)r->rc; o->cleanup = cleanup; o->state = UB_GS_ENDED;
  g->in_op = 0; g->next_op++;
  goto took;
 }
 default: break;
 }
 if (r->rc && r->phase != UB_UFS_P_CALL_FAIL) goto bad;
 if (r->phase == UB_UFS_P_CHECK_FAIL) {
  if (r->aux < UB_UFS_MM_DISKS || r->aux > UB_UFS_MM_RAW) goto bad;
  if (!g->probe_seen && r->call != UB_UFS_GRAM_FIRST_CHECK[opc]) goto bad;   /* the run's first check */
 } else if (r->phase == UB_UFS_P_CALL_FAIL) {
  if (r->rc != -1 || r->aux || (o->failed_calls & (1u << r->call))) goto bad;       /* each call of the op once */
 } else if (r->phase == UB_UFS_P_STAGED) {
  if (r->aux > UB_UFS_FILE_MAX) goto bad;                            /* W1a bounds the source */
 } else if (r->aux) goto bad;
 for (unsigned k = 0; k < sizeof UB_UFS_GRAM_T / sizeof UB_UFS_GRAM_T[0] && !ok; k++) {
  const struct ub_ufs_gram_tr *t = &UB_UFS_GRAM_T[k];
  if (t->phase != r->phase || !(t->from & (1u << o->state)) || !(t->opcs & (1u << opc))) continue;
  if (t->call != r->call) continue;
  if (t->after && !(t->after & (1u << o->last_fail_call))) continue;
  if ((t->needs & UB_GN_PROBED) && !g->probe_seen) continue;
  if ((t->needs & UB_GN_MODE_V) && !v) continue;
  if ((t->needs & UB_GN_R1) && o->intent_call != UB_UFS_C_RENAME_R1) continue;
  if ((t->needs & UB_GN_R2) && o->intent_call != UB_UFS_C_RENAME_R2) continue;
  if ((t->needs & UB_GN_FIRST) && o->probed) continue;
  to = t->to; ok = 1;
 }
 if (!ok) goto bad;
 if (r->phase == UB_UFS_P_CALL_FAIL) { o->failed_calls |= 1u << r->call; o->last_fail_call = r->call; }
 if (r->phase == UB_UFS_P_CHECK_FAIL) {
  o->checked = 1; g->check_failed = 1;
  if (!g->probe_seen) { if (!g->first_mm) g->first_mm = (uint8_t)r->aux; }
  else if (!g->later_mm) g->later_mm = (uint8_t)r->aux;
 }
 if (r->phase == UB_UFS_P_FROM_OLD) o->from_old = 1;
 if (r->phase == UB_UFS_P_REPLACE_INTENT) o->intent_call = r->call;
 o->state = to;
took:
 o->nrec++; o->last_phase = r->phase;
 g->last_phase = r->phase;
 g->n++;
 return 0;
bad:
 ub_ufs_gram_gap(g);
 return -1;
}
/* Decodes and takes one 16-byte record from the pipe. */
static inline int ub_ufs_gram_feed(struct ub_ufs_gram *g, const uint8_t b[UB_UFS_RECORD_BYTES]) {
 struct ub_ufs_record r;
 if (ub_ufs_record_get(b, g->token, &r)) { ub_ufs_gram_gap(g); return -1; }
 return ub_ufs_gram_step(g, &r);
}
/* The run is complete: no gap, ended by status 0..255 (exited), every executed op ended, ops ended
 * in order up to a stop the rules allow (or the last op), the exit code the rules give, and the
 * run's P_PROBE (or a failed first check) present when any op checked; or the tool stopped before an
 * op's BEGIN with 2 (argv, no record) or 3 (UFS_Init) and nothing before it touched the stick. */
static inline int ub_ufs_gram_complete(const struct ub_ufs_gram *g, int exited, int code) {
 unsigned last = 0, any = 0;
 if (g->gap || !exited || g->in_op) return 0;
 if (code == UB_UFS_NO_LAYER || (code == UB_UFS_USAGE && !g->n)) {
  /* the tool stopped before op k's BEGIN: argv refused (2, no record) or UFS_Init failed (3) when
   * op k first needed the provider, so no op before it touched the stick (W1a writes only) */
  unsigned k = 0;
  while (k < g->c.count && g->op[k].state == UB_GS_ENDED) k++;
  for (unsigned i = k; i < g->c.count; i++) if (g->op[i].state != UB_GS_INIT) return 0;
  if (k >= g->c.count || g->probe_seen || g->check_failed) return 0;
  if (code == UB_UFS_USAGE) return 1;
  for (unsigned i = 0; i < k; i++) if (ub_ufs_gram_stops(&g->c, i, g->op[i].cls, g->op[i].cleanup)) return 0;
  return 1;
 }
 for (unsigned i = 0; i < g->c.count; i++) if (g->op[i].state == UB_GS_ENDED) { last = i; any = 1; }
 if (!any) return 0;
 for (unsigned i = 0; i <= last; i++) if (g->op[i].state != UB_GS_ENDED) return 0;
 for (unsigned i = last + 1; i < g->c.count; i++) if (g->op[i].state != UB_GS_INIT) return 0;
 if (last + 1 < g->c.count && !ub_ufs_gram_stops(&g->c, last, g->op[last].cls, g->op[last].cleanup)) return 0;
 for (unsigned i = 0; i < last; i++) if (ub_ufs_gram_stops(&g->c, i, g->op[i].cls, g->op[i].cleanup)) return 0;
 return code == ub_ufs_gram_exit(g);
}
#define UB_UFS_GRAM_SKIPPED 0xffu
/* Per-op classes of a reaped run: exited/code as waitpid gave them
 * (exited 0: a signal or no status). Writes = WRITE/MKDIR. Precedence:
 *   a gap: ops ended before it keep their class, every other write UNKNOWN, read FAILED;
 *   complete: ended ops their class, ops after a stop not run: FAILED, or SKIPPED after "!" ABSENT;
 *   an exit status the records do not account for (not complete): records are missing, so ended
 *     ops keep their class, every other write UNKNOWN, read FAILED;
 *   a signal (no status): the records are whole up to the death (each is written before its act):
 *     ended ops their class, an op open after its intent UNKNOWN, else FAILED, never begun FAILED.
 * *verified: the run may verify its attachment (T2): complete, exit 0, op 0 a probe ended DONE with
 * both P_VOLUME and P_PROBE. */
static inline void ub_ufs_gram_classify(const struct ub_ufs_gram *g, int exited, int code, uint8_t cls[UB_UFS_OPS_MAX], uint8_t *verified) {
 int complete = ub_ufs_gram_complete(g, exited, code), last = -1;
 int skipped_ok = 0;
 for (unsigned i = 0; i < g->c.count; i++) if (g->op[i].state != UB_GS_INIT) last = (int)i;
 if (complete && last >= 0 && last + 1 < (int)g->c.count)
  skipped_ok = g->c.stop[last] && g->op[last].cls == UB_UFS_ABSENT;
 for (unsigned i = 0; i < UB_UFS_OPS_MAX; i++) {
  const struct ub_ufs_gram_op *o = &g->op[i];
  int writes = ub_ufs_op_writes(g->c.opc[i]);
  uint8_t c;
  if (i >= g->c.count) { cls[i] = UB_UFS_GRAM_SKIPPED; continue; }
  if (g->gap) c = o->closed_before_gap ? o->cls : writes ? UB_UFS_UNKNOWN : UB_UFS_FAILED;   /* whatever the status */
  else if (o->state == UB_GS_ENDED) c = o->cls;
  else if (complete) c = skipped_ok && (int)i > last ? UB_UFS_GRAM_SKIPPED : UB_UFS_FAILED;
  else if (exited) c = writes ? UB_UFS_UNKNOWN : UB_UFS_FAILED;
  else if (o->state != UB_GS_INIT)
   c = writes && (o->state == UB_GS_INTENT || o->state == UB_GS_POST_R2 || o->state == UB_GS_POST_INTENT ||
                  o->state == UB_GS_REPLACED || o->state == UB_GS_CLEANUP) ? UB_UFS_UNKNOWN : UB_UFS_FAILED;
  else c = UB_UFS_FAILED;
  cls[i] = c;
 }
 *verified = (uint8_t)(complete && code == 0 && g->c.count >= 1 && g->c.opc[0] == UB_UFS_OP_PROBE &&
                       g->op[0].state == UB_GS_ENDED && g->op[0].cls == UB_UFS_DONE && g->vol_seen && g->probe_seen &&
                       g->c.mode == UB_UFS_MODE_VERIFIED);
}
#endif
