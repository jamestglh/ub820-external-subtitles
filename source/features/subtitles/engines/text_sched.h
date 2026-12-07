/* TEXT mode scheduling, pure (the budget is counted at display time, the next cue is prepared while the current one is
 * shown, like ordinary players).
 *
 * Two roles share a queue of handoff slots, one writer each way:
 *   - the PRODUCER (the TEXT thread, the only caller of the single-threaded
 *     engine) walks the chain of links subs_at() gives, prepares each one
 *     (layout + render into the slot's own pixels) ahead of its deadline and
 *     marks it READY; between preparations it warms glyphs in slices that
 *     never reach into the next preparation's start;
 *   - the PRESENTER owns timed clears and commits: at each boundary it shows
 *     the READY slot that covers it, or clears what it showed when its link
 *     ended, on time, whether or not a successor is ready. It never calls the
 *     engine, so no preparation (33 ms for Large with every effect on the A53)
 *     can hold a deadline back.
 *
 * Slot states: FREE -> BUSY (producer) -> READY (producer, release) ->
 * SHOWN (presenter) -> FREE (presenter); READY -> FREE (presenter: expired,
 * superseded, other epoch); BUSY -> FREE (producer: abandoned). The producer
 * takes only FREE slots and the presenter frees only READY/SHOWN ones, so one
 * atomic state word per slot is the whole protocol.
 *
 * Identity of work: epoch (+1 on a seek, a file, sync or charcode change, a
 * start/stop), the link [start, end) in subtitle time (media time + sync, 90
 * kHz; end UB_TS_FOREVER for the chain's last link) and style_gen. A result
 * is handed over and committed only in its own epoch and while end > now +
 * T_commit; a cue is never on screen outside its interval in the current
 * epoch. Empty links (no cue) are links too: they only clear.
 *
 * No platform calls, no allocation, no division helper. Times: subtitle time
 * in 90 kHz, monotonic time in microseconds. */
#ifndef UB_TEXT_SCHED_H
#define UB_TEXT_SCHED_H
#include <stdint.h>
#include "features/subtitles/model/sub_present.h"

#define UB_TS_SLOTS 8u                  /* links in flight, empty ones included */
#define UB_TS_MAX_AHEAD 3u              /* prepared layouts with pixels besides the shown one */
#define UB_TS_FOREVER INT64_MAX
#define UB_TS_LOOKAHEAD_US 500000u      /* a link this close to its deadline may be prepared */
#define UB_TS_PREP_START_US 10000u      /* T_prep before anything was measured: typical style */
#define UB_TS_PREP_START_HEAVY_US 40000u/* ... a style with large effects */
#define UB_TS_WARM_SLICE_US 2000u       /* one warm_glyphs call at most */
#define UB_TS_WARM_MARGIN_US 1000u      /* kept free before a preparation starts */
#define UB_TS_WARM_MIN_US 200u          /* a smaller slice is not worth a call */
#define UB_TS_BUDGET_US 3000u           /* render at display */
#define UB_TS_JUMP_BACK90 (500u * 90u)  /* a clock this far behind the expected time: a seek */
#define UB_TS_JUMP_FWD90 (1000u * 90u)  /* ... this far ahead of it */

enum { UB_TS_FREE = 0, UB_TS_BUSY = 1, UB_TS_READY = 2, UB_TS_SHOWN = 3 };

struct ub_ts_link { int64_t start, end; };
struct ub_ts_slot {
 uint32_t state;                 /* UB_TS_*; atomic */
 uint32_t epoch, style_gen;
 struct ub_ts_link link;
 int64_t planned;                /* the chain position it was prepared for (its real start, or earlier when late) */
 uint32_t n;                     /* regions; 0: an empty link */
 struct ub_rect rect[UB_MAX_RECTS];
 uint32_t prep_us;               /* what preparing it took */
 uint32_t cold;                  /* the first of its epoch (after a start or seek) */
 uint32_t misses;                /* glyph cache misses while it was prepared */
 uint64_t ready_us;              /* monotonic time it became READY */
 uint32_t session;               /* the engine session that produced it (written while BUSY) */
};
struct ub_ts_queue { struct ub_ts_slot slot[UB_TS_SLOTS]; };

static inline uint32_t ub_ts_state(const struct ub_ts_slot *s) { return __atomic_load_n(&s->state, __ATOMIC_ACQUIRE); }
static inline void ub_ts_set(struct ub_ts_slot *s, uint32_t v) { __atomic_store_n(&s->state, v, __ATOMIC_RELEASE); }

/* ------------------------------------------------------------- producer */
struct ub_ts_plan {
 uint32_t epoch;
 int64_t chain;          /* subtitle time the next link starts at; UB_TS_FOREVER: chain complete */
 uint32_t prep_us;       /* T_prep, moving average of warm preparations */
 uint32_t commit_us;     /* T_commit: how long before its time a commit starts */
 uint32_t handoff_us;    /* T_handoff: the copy into the slot (part of the preparation here) */
 int cold;               /* the next preparation is its epoch's first */
};
static inline void ub_ts_plan_reset(struct ub_ts_plan *p, uint32_t epoch, int64_t now_sub, int heavy) {
 p->epoch = epoch; p->chain = now_sub < 0 ? 0 : now_sub; p->cold = 1;
 if (!p->prep_us) p->prep_us = heavy ? UB_TS_PREP_START_HEAVY_US : UB_TS_PREP_START_US;
}
/* A new style: its cost is not the old one's. */
static inline void ub_ts_plan_style(struct ub_ts_plan *p, int heavy) { p->prep_us = heavy ? UB_TS_PREP_START_HEAVY_US : UB_TS_PREP_START_US; }
/* Moving average (1/4 weight) of warm preparations; a cold one says how cold
 * the cache was, not what the next one costs. */
static inline void ub_ts_plan_measured(struct ub_ts_plan *p, uint32_t us, int cold) {
 if (cold) return;
 if (us > 1000000u) us = 1000000u;
 p->prep_us = p->prep_us - (p->prep_us >> 2) + (us >> 2);
 if (!p->prep_us) p->prep_us = 1;
}
/* The deadline of a link whose start is due at monotonic due_us: its result
 * must be in the slot before the presenter starts that commit. */
static inline int64_t ub_ts_deadline(const struct ub_ts_plan *p, int64_t due_us) {
 return due_us - (int64_t)p->commit_us - (int64_t)p->handoff_us;
}
enum { UB_TS_PREPARE = 0, UB_TS_WAIT = 1, UB_TS_FULL = 2, UB_TS_DONE = 3 };
/* What the producer does with the link at p->chain. due_us: when its start is
 * due (meaningless unless playing); current: the link covers the present
 * (catch-up: always now); ahead: prepared layouts with pixels not yet shown;
 * free_slot: a FREE slot exists. *at: for WAIT, when to look again. */
static inline int ub_ts_decide(const struct ub_ts_plan *p, int64_t now_us, int64_t due_us, int playing, int current,
                               unsigned ahead, int free_slot, int64_t *at) {
 int64_t start;
 *at = 0;
 if (p->chain == UB_TS_FOREVER) return UB_TS_DONE;
 if (!free_slot) return UB_TS_FULL;
 if (current) return UB_TS_PREPARE;
 if (ahead >= UB_TS_MAX_AHEAD) return UB_TS_FULL;
 if (!playing) return UB_TS_PREPARE;          /* paused: the clock waits, the chain may be finished */
 /* start no later than 2 x T_prep before the deadline; earlier within the
  * lookahead, so a free thread is ahead of dense cues (depth follows the
  * deadlines: typically 1, 2-3 when the next ones are closer than T_prep) */
 start = ub_ts_deadline(p, due_us) - (int64_t)(2u * p->prep_us > UB_TS_LOOKAHEAD_US ? 2u * p->prep_us : UB_TS_LOOKAHEAD_US);
 if (now_us >= start) return UB_TS_PREPARE;
 *at = start;
 return UB_TS_WAIT;
}
/* A finished preparation: hand it over only if still valid. */
static inline int ub_ts_valid(uint32_t epoch, uint32_t current_epoch, int64_t end, int64_t now_sub, int64_t commit90) {
 return epoch == current_epoch && (end == UB_TS_FOREVER || end > now_sub + commit90);
}
/* Glyph warming between preparations: a slice that ends UB_TS_WARM_MARGIN_US
 * before the next preparation must start (next_us < 0: none planned). 0 =
 * no call now. */
static inline uint32_t ub_ts_warm_budget(int64_t now_us, int64_t next_us) {
 int64_t gap;
 if (next_us < 0) return UB_TS_WARM_SLICE_US;
 gap = next_us - now_us - (int64_t)UB_TS_WARM_MARGIN_US;
 if (gap < (int64_t)UB_TS_WARM_MIN_US) return 0;
 return gap > (int64_t)UB_TS_WARM_SLICE_US ? UB_TS_WARM_SLICE_US : (uint32_t)gap;
}
/* Prepared layouts with pixels the presenter has not shown yet. */
static inline unsigned ub_ts_ahead(const struct ub_ts_queue *q) {
 unsigned i, n = 0;
 for (i = 0; i < UB_TS_SLOTS; i++) {
  uint32_t st = ub_ts_state(&q->slot[i]);
  if ((st == UB_TS_READY || st == UB_TS_BUSY) && q->slot[i].n) n++;
 }
 return n;
}
static inline int ub_ts_take(struct ub_ts_queue *q) {
 unsigned i;
 for (i = 0; i < UB_TS_SLOTS; i++)
  if (ub_ts_state(&q->slot[i]) == UB_TS_FREE) { ub_ts_set(&q->slot[i], UB_TS_BUSY); return (int)i; }
 return -1;
}

/* ------------------------------------------------------------- presenter */
/* The slot to show at subtitle time t: READY or SHOWN, this epoch, covering
 * t; of several (a restyle), the newest style, then the latest start. -1:
 * none known (nothing may be shown). */
static inline int ub_ts_pick(const struct ub_ts_queue *q, uint32_t epoch, int64_t t) {
 int best = -1;
 unsigned i;
 for (i = 0; i < UB_TS_SLOTS; i++) {
  const struct ub_ts_slot *s = &q->slot[i];
  uint32_t st = ub_ts_state(s);
  if ((st != UB_TS_READY && st != UB_TS_SHOWN) || s->epoch != epoch || s->link.start > t || (s->link.end != UB_TS_FOREVER && s->link.end <= t)) continue;
  if (best < 0) { best = (int)i; continue; }
  {
   const struct ub_ts_slot *b = &q->slot[best];
   if ((int32_t)(s->style_gen - b->style_gen) > 0 || (s->style_gen == b->style_gen && s->link.start > b->link.start)) best = (int)i;
  }
 }
 return best;
}
/* The next subtitle time after t at which the picture changes: the shown
 * link's end, or a READY link's start in this epoch. UB_TS_FOREVER: none. */
static inline int64_t ub_ts_next_boundary(const struct ub_ts_queue *q, uint32_t epoch, int shown, int64_t t) {
 int64_t next = UB_TS_FOREVER;
 unsigned i;
 if (shown >= 0 && q->slot[shown].link.end > t) next = q->slot[shown].link.end;
 for (i = 0; i < UB_TS_SLOTS; i++) {
  const struct ub_ts_slot *s = &q->slot[i];
  if (ub_ts_state(s) == UB_TS_READY && s->epoch == epoch && s->link.start > t && s->link.start < next) next = s->link.start;
 }
 return next;
}
/* Counters the presenter keeps. */
struct ub_ts_counts { uint32_t commits, clears, late, dropped, discarded, superseded, over_budget; };
/* Frees what can never be shown: READY slots of an OLDER epoch (discarded;
 * wrap-safe, so a slot of a newer epoch the producer published after this
 * caller's snapshot of the epoch is kept), whose link ended by t
 * (dropped: prepared too late), or with an older style than another valid
 * slot for the same link (superseded). keep: the slot on screen, never freed
 * here. Every read of a slot happens before it is published FREE (the
 * producer may take it at once). */
static inline int ub_ts_older(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
static inline void ub_ts_reap(struct ub_ts_queue *q, uint32_t epoch, int64_t t, int keep, struct ub_ts_counts *c) {
 unsigned i, k;
 for (i = 0; i < UB_TS_SLOTS; i++) {
  struct ub_ts_slot *s = &q->slot[i];
  uint32_t st = ub_ts_state(s), n;
  if ((int)i == keep || (st != UB_TS_READY && st != UB_TS_SHOWN)) continue;
  n = s->n;
  if (s->epoch != epoch) {
   if (!ub_ts_older(s->epoch, epoch)) continue;   /* newer than the caller's view: not ours to judge */
   if (st == UB_TS_READY) c->discarded++;
   ub_ts_set(s, UB_TS_FREE);
   continue;
  }
  if (s->link.end != UB_TS_FOREVER && s->link.end <= t) { if (st == UB_TS_READY && n) c->dropped++; ub_ts_set(s, UB_TS_FREE); continue; }
  for (k = 0; k < UB_TS_SLOTS; k++) {
   const struct ub_ts_slot *o = &q->slot[k];
   uint32_t ot = ub_ts_state(o);
   if (k != i && (ot == UB_TS_READY || ot == UB_TS_SHOWN) && o->epoch == epoch && o->link.start == s->link.start &&
       o->link.end == s->link.end && (int32_t)(o->style_gen - s->style_gen) > 0) {
    c->superseded++; ub_ts_set(s, UB_TS_FREE); break;
   }
  }
 }
}
/* A clock that left its course: behind the time it should show by more than
 * UB_TS_JUMP_BACK90, or ahead by more than UB_TS_JUMP_FWD90, while
 * the previous observation was playing (a paused clock does not move: then
 * any change of over UB_TS_JUMP_BACK90 is a jump). */
static inline int ub_ts_jumped(int64_t last_sub, int64_t last_us, int last_playing, int64_t now_sub, int64_t now_us) {
 int64_t expected = last_sub;
 if (last_playing && now_us > last_us) {
  uint64_t el = (uint64_t)(now_us - last_us);
  /* microseconds -> 90 kHz without division: x * 90 / 1e6 = x * 1509949 >> 24 (error < 1e-6) */
  if (el > 600000000u) el = 600000000u;
  expected += (int64_t)((el * 1509949u) >> 24);
 }
 return now_sub < expected - (int64_t)UB_TS_JUMP_BACK90 || now_sub > expected + (int64_t)UB_TS_JUMP_FWD90;
}

/* --------------------------------------------- small histograms for logs */
/* Fixed bucket edges (us), dense around the 3 ms budget: p50/p95/max for the
 * logs without keeping samples. */
#define UB_TS_HBUCKETS 20u
static const uint32_t ub_ts_hedges[UB_TS_HBUCKETS] = {
 125, 250, 500, 750, 1000, 1500, 2000, 2500, 3000, 4000, 5000, 7500,
 10000, 15000, 20000, 30000, 50000, 100000, 250000, 0xffffffffu};
struct ub_ts_hist { uint32_t n, max, bucket[UB_TS_HBUCKETS]; };
static inline void ub_ts_hadd(struct ub_ts_hist *h, uint32_t us) {
 unsigned b = 0;
 while (us >= ub_ts_hedges[b] && b + 1 < UB_TS_HBUCKETS) b++;
 h->n++;
 if (us > h->max) h->max = us;
 h->bucket[b]++;
}
/* An upper bound of the permille quantile: the upper edge of its bucket,
 * capped at the maximum seen. */
static inline uint32_t ub_ts_hquantile(const struct ub_ts_hist *h, unsigned permille) {
 uint64_t want, seen = 0;
 unsigned b;
 if (!h->n) return 0;
 want = ((uint64_t)h->n * permille * 1049u + 1048575u) >> 20;   /* ceil(n * permille / 1000), no division */
 if (!want) want = 1;
 for (b = 0; b < UB_TS_HBUCKETS; b++) {
  seen += h->bucket[b];
  if (seen >= want) return ub_ts_hedges[b] < h->max ? ub_ts_hedges[b] : h->max;
 }
 return h->max;
}
#endif
