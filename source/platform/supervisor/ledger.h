/* The waiters of a store domain owner: which change
 * of which unit a job carried, and what each change's settlement was. One implementation for every
 * domain owner of engage (CONFIG, SUBMEM, ENCODINGS, STYLE_LOOK, STYLE_YOURS); the owner keeps the
 * values themselves (active, and the frozen copy it takes when freeze() is called).
 *
 * Per unit: pend = the newest stage not yet frozen (stamp, chg); fly = the stage a job in flight
 * carries; last = the newest settlement (chg, saved, reason, media_gen). A unit is dirty while it
 * has pend or fly. Rules:
 *   stage: pend = (++stamp, chg), replacing an older pend (that change is superseded).
 *   freeze: every unit with pend moves it to fly (the owner copies the value it freezes);
 *      cutoff = stamp; returns a nonzero, increasing mark.
 *   settled(mark != 0): every fly gets the result once. SAVED: fly clears (a unit with a newer
 *      pend stays dirty). Not SAVED: a unit with a newer pend drops its fly (superseded: the next job
 *      writes and settles the newer change); a unit without one moves fly back to pend (same chg: a
 *      later SAVED upgrades that change).
 *   settled(mark == 0, a fence, never SAVED): every pend gets the result once and stays armed.
 *   drop: the owner withdraws a unit's change without a write of its own: pend clears, and a fly
 *      already frozen is not moved back to pend by a settlement that is not SAVED (it is still
 *      reported). For a change whose meaning ended with its first outcome (the CPU safety marker's
 *      arm), so a later flush never writes it.
 * A change already settled SAVED is never revised downward for the same chg. Pure, no I/O. */
#ifndef UB_LEDGER_H
#define UB_LEDGER_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "platform/store/store_wire.h"

struct ub_ledger_unit {
 uint32_t pend_stamp, pend_chg, fly_stamp, fly_chg;
 uint32_t last_chg, last_gen;
 uint8_t last_saved, last_reason, pend, fly, dropped;   /* last_saved 0xff: none yet; dropped: a drop for the fly */
 uint32_t first_chg, first_gen; uint8_t first_saved, first_reason;   /* the first settlement of the newest change settled
                                                                      * (a retry of it never replaces it): an exact join's */
};
struct ub_ledger {
 uint32_t stamp, job_seq, cutoff;              /* cutoff: the stamp the job in flight was frozen at */
 uint32_t settled_cutoff;                      /* the newest settlement covered stamps <= this */
 int32_t settled_saved, settled_reason;
 uint32_t settled_gen;
 unsigned count;
 struct ub_ledger_unit *u;
};
static inline void ub_ledger_init(struct ub_ledger *l, struct ub_ledger_unit *units, unsigned count) {
 l->stamp = l->job_seq = l->cutoff = l->settled_cutoff = 0; l->settled_saved = -1; l->settled_reason = 0; l->settled_gen = 0;
 l->count = count; l->u = units;
 for (unsigned i = 0; i < count; i++) {
  struct ub_ledger_unit *x = &units[i];
  x->pend_stamp = x->pend_chg = x->fly_stamp = x->fly_chg = x->last_chg = x->last_gen = 0;
  x->pend = x->fly = x->dropped = 0; x->last_saved = 0xffu; x->last_reason = 0;
  x->first_chg = x->first_gen = 0; x->first_saved = 0xffu; x->first_reason = 0;
 }
}
static inline int ub_ledger_dirty(const struct ub_ledger *l, unsigned i) { return l->u[i].pend || l->u[i].fly; }
static inline uint32_t ub_ledger_stage(struct ub_ledger *l, unsigned i, uint32_t chg) {
 struct ub_ledger_unit *x = &l->u[i];
 if (!++l->stamp) l->stamp = 1;
 x->pend = 1; x->pend_stamp = l->stamp; x->pend_chg = chg;
 return l->stamp;
}
/* freeze. frozen(user, i) copies unit i's active value into its frozen slot. */
static inline uint32_t ub_ledger_freeze(struct ub_ledger *l, void (*frozen)(void *user, unsigned i), void *user) {
 for (unsigned i = 0; i < l->count; i++) {
  struct ub_ledger_unit *x = &l->u[i];
  if (!x->pend) continue;
  x->fly = 1; x->fly_stamp = x->pend_stamp; x->fly_chg = x->pend_chg; x->pend = 0; x->dropped = 0;
  if (frozen) frozen(user, i);
 }
 l->cutoff = l->stamp;
 if (!++l->job_seq) l->job_seq = 1;
 return l->job_seq;
}
/* 1 when unit i is in the batch of the job in flight (compose writes its frozen value). */
static inline int ub_ledger_in_batch(const struct ub_ledger *l, unsigned i) { return l->u[i].fly; }
static inline void ub_ledger_report(struct ub_ledger_unit *x, uint32_t chg, int saved, int reason, uint32_t gen) {
 if (x->first_saved == 0xffu || x->first_chg != chg) {
  x->first_chg = chg; x->first_saved = (uint8_t)saved; x->first_reason = (uint8_t)reason; x->first_gen = saved == UB_STORE_SAVED ? gen : 0;
 }
 if (x->last_chg == chg && x->last_saved == UB_STORE_SAVED && saved != UB_STORE_SAVED) return;   /* never downward */
 x->last_chg = chg; x->last_saved = (uint8_t)saved; x->last_reason = (uint8_t)reason;
 x->last_gen = saved == UB_STORE_SAVED ? gen : 0;
}
/* settled, with a mark or as a fence. */
static inline void ub_ledger_settled(struct ub_ledger *l, uint32_t mark, int saved, int reason, uint32_t gen) {
 l->settled_saved = saved; l->settled_reason = reason; l->settled_gen = saved == UB_STORE_SAVED ? gen : 0;
 l->settled_cutoff = mark ? l->cutoff : l->stamp;
 for (unsigned i = 0; i < l->count; i++) {
  struct ub_ledger_unit *x = &l->u[i];
  if (!mark) { if (x->pend) ub_ledger_report(x, x->pend_chg, saved, reason, gen); continue; }
  if (!x->fly) continue;
  ub_ledger_report(x, x->fly_chg, saved, reason, gen);
  if (saved != UB_STORE_SAVED && !x->pend && !x->dropped) { x->pend = 1; x->pend_stamp = x->fly_stamp; x->pend_chg = x->fly_chg; }
  x->fly = 0; x->dropped = 0;
 }
}
/* The one log wording of a settlement for every domain owner: "saved" only for SAVED, and the reason
 * only when there is one ("not saved (no USB disk)"). b, for convenience. */
static inline const char *ub_ledger_outcome(int saved, int reason, char *b, size_t cap) {
 const char *what = saved == UB_STORE_SAVED ? "saved" : saved == UB_STORE_UNKNOWN ? "may not be saved" :
                    saved == UB_STORE_APPLIED_ONLY ? "applied, not saved to USB" : "not saved";
 if (reason == UB_STORE_W_NONE) snprintf(b, cap, "%s", what);
 else snprintf(b, cap, "%s (%s)", what, ub_store_reason_name((uint32_t)reason));
 return b;
}
/* drop. */
static inline void ub_ledger_drop(struct ub_ledger *l, unsigned i) {
 struct ub_ledger_unit *x = &l->u[i];
 x->pend = 0;
 if (x->fly) x->dropped = 1;
}
#endif
