/* The media clock of apl_meda_bdplay as a value (with Helper: precision
 * samples from apl_bdv, 45 kHz, stamped mid-query; stock firmware has only
 * the whole-second Draw time). The same estimator stage-1 PGS runs inside
 * ub_pgs_clock() (pgs_mode.h, frozen),
 * made reusable for every source: a lower bound of (media - monotonic) over
 * the newest samples of continuous playback, so it never runs ahead, plus
 * "playing" while samples advance at about real time. See ub_pgs_clock() for
 * the measurements behind each rule; sub_clock_test.c replays sample streams
 * into both and requires identical estimates, so the two cannot drift apart
 * until PGS moves onto this copy.
 *
 * Pure: no locks (the owner serialises), no platform calls, no division
 * helper (the due time uses sub_present.h's divider). The one writer is the
 * clock thread (media_clock.h); readers use its published snapshot. Times: ticks are
 * 45 kHz media time, stamps and arrivals monotonic ms. */
#ifndef UB_SUB_CLOCK_H
#define UB_SUB_CLOCK_H
#include <stdint.h>
#include <string.h>
#include "features/subtitles/model/sub_present.h"

#define UB_SC_HOLD_MS 100u          /* = UB_PGS_CLOCK_HOLD_MS */
#define UB_SC_CARRY_MS 1000u        /* = UB_PGS_CLOCK_CARRY_MS */
#define UB_SC_WINDOW 256u           /* = UB_PGS_CLOCK_WINDOW */
#define UB_SC_EXTRAPOLATE_MS 250u   /* = UB_PGS_EXTRAPOLATE_MS */
#define UB_SC_STALE_MS 120u         /* = UB_PGS_STALE_MS */

struct ub_sub_clock {
 int valid;
 uint64_t ticks;          /* estimate (45 kHz) ... */
 uint64_t stamp;          /* ... at this monotonic ms */
 int playing;
 uint64_t raw, raw_at, arrived;
 uint32_t raw_half;
 uint32_t late_min, late_max;
 int64_t low[UB_SC_WINDOW];
 unsigned nlow, ilow;
};

static inline void ub_sc_reset(struct ub_sub_clock *c) {
 c->valid = 0; c->playing = 0; c->nlow = 0; c->ilow = 0;
 c->late_min = 0xffffffffu; c->late_max = 0;
}
static inline unsigned ub_sc_mod(unsigned i) { return i & (UB_SC_WINDOW - 1u); }
_Static_assert((UB_SC_WINDOW & (UB_SC_WINDOW - 1u)) == 0, "window is a power of two");

/* One sample: ticks read at stamp (mid-query), arriving at `arrived` (all
 * monotonic ms). precise: from the 45 kHz clock and not paused. Returns
 * bit 0: the estimate or its stamp changed (a consumer should look again),
 * bit 1: the raw value changed (wake a sleeping consumer). A repeated or older
 * precise stamp is ignored (returns 0). */
static inline int ub_sc_sample(struct ub_sub_clock *c, uint64_t ticks, uint64_t stamp, int precise, uint64_t arrived) {
 int changed, fresh, was, out = 0;
 uint64_t est = ticks;
 if (precise && c->valid && stamp <= c->stamp) return 0;
 c->arrived = arrived;
 if (precise && arrived >= stamp && arrived - stamp < 10000) {
  uint32_t late = (uint32_t)(arrived - stamp);
  if (late < c->late_min) c->late_min = late;
  if (late > c->late_max) c->late_max = late;
 }
 if (arrived < stamp || arrived - stamp > UB_SC_CARRY_MS) arrived = stamp;
 changed = !c->valid || c->raw != ticks;
 fresh = precise && c->valid && stamp > c->stamp;
 was = c->playing;
 if (!fresh) c->playing = 0;
 else {
  uint64_t since = stamp - c->raw_at, real = since * 45u,
           slack = ((uint64_t)(arrived - stamp) + c->raw_half) * 45u;
  if (changed)
   c->playing = since <= UB_SC_CARRY_MS && ticks > c->raw &&
    ticks - c->raw + slack >= real / 2 && ticks - c->raw <= real * 2 + 900 + 2 * slack;
  else if (since > UB_SC_HOLD_MS) c->playing = 0;
  if (!(was && c->playing && stamp - c->stamp <= UB_SC_CARRY_MS &&
        ticks + UB_SC_HOLD_MS * 45u >= c->ticks + (stamp - c->stamp) * 45u))
   c->nlow = 0;
  if (c->playing) {
   int64_t best = INT64_MIN;
   unsigned i;
   c->low[c->ilow] = (int64_t)ticks - (int64_t)arrived * 45;
   c->ilow = ub_sc_mod(c->ilow + 1);
   if (c->nlow < UB_SC_WINDOW) c->nlow++;
   for (i = 0; i < c->nlow; i++) {
    int64_t l = c->low[ub_sc_mod(c->ilow + UB_SC_WINDOW - 1 - i)];
    if (l > best) best = l;
   }
   if (best + (int64_t)stamp * 45 > 0) est = (uint64_t)(best + (int64_t)stamp * 45);
  }
 }
 if (!fresh || !c->playing) c->nlow = 0;
 if (changed || !fresh) { c->raw_at = stamp; c->raw_half = (uint32_t)(arrived - stamp); }
 c->raw = ticks;
 if (!c->valid || est != c->ticks || c->stamp != stamp) {
  c->valid = 1; c->ticks = est; c->stamp = stamp; out |= 1;
 }
 if (changed) out |= 2;
 return out;
}
/* The estimate as the published snapshot's anchor (VALID, PLAYING, ticks, stamp, arrived): the arithmetic
 * below is the one copy in sub_present.h, which readers of the clock thread's snapshot use too. */
static inline void ub_sc_anchor(const struct ub_sub_clock *c, struct ub_clock_snap *s) {
 memset(s, 0, sizeof *s);
 s->flags = (c->valid ? UB_CLK_VALID : 0u) | (c->playing ? UB_CLK_PLAYING : 0u);
 s->ticks_lo = (uint32_t)c->ticks; s->ticks_hi = (uint32_t)(c->ticks >> 32);
 s->stamp_lo = (uint32_t)c->stamp; s->stamp_hi = (uint32_t)(c->stamp >> 32);
 s->arrived_lo = (uint32_t)c->arrived; s->arrived_hi = (uint32_t)(c->arrived >> 32);
}
_Static_assert(UB_SC_STALE_MS == UB_CLK_STALE_MS && UB_SC_EXTRAPOLATE_MS == UB_CLK_EXTRAPOLATE_MS,
               "the estimator and the snapshot age a sample alike");
/* Still playing at monotonic ms now: no sample for UB_SC_STALE_MS (counted
 * from arrival) or the estimate older than UB_SC_EXTRAPOLATE_MS is a stall. */
static inline int ub_sc_playing(const struct ub_sub_clock *c, uint64_t now) {
 struct ub_clock_snap s;
 ub_sc_anchor(c, &s);
 return ub_clk_playing(&s, now);
}
/* Paused by the samples themselves: the last one was not precise (the
 * source's PCE pause, a whole-second Draw time) or the media time stood
 * still for UB_SC_HOLD_MS. Unlike !ub_sc_playing() this is never true merely
 * because samples are late (a stall): the device's 60 Hz shadow run
 * saw a >120 ms gap during playback taken for a pause. */
static inline int ub_sc_paused(const struct ub_sub_clock *c) { return c->valid && !c->playing; }
/* Media time at monotonic ms now as 90 kHz, extrapolated while playing
 * (at most UB_SC_EXTRAPOLATE_MS past the estimate's stamp). */
static inline int64_t ub_sc_pts90(const struct ub_sub_clock *c, uint64_t now) {
 struct ub_clock_snap s;
 ub_sc_anchor(c, &s);
 return ub_clk_pts90(&s, now);
}
static inline uint32_t ub_sc_udiv(uint32_t n, uint32_t d) { return ub_clk_udiv(n, d); }   /* d != 0 */
/* Monotonic ms at which media time reaches pts90 at normal speed (saturates
 * at about +-24 days, far beyond any use). */
static inline int64_t ub_sc_due_ms(const struct ub_sub_clock *c, int64_t pts90) {
 struct ub_clock_snap s;
 ub_sc_anchor(c, &s);
 return ub_clk_due_ms(&s, pts90);
}
#endif
