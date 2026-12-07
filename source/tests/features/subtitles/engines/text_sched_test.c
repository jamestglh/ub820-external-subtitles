/* text_sched.h, pure: the producer's
 * decisions (deadlines, depth, lookahead, a full queue), handover validity,
 * the presenter's pick / boundary / reap, seek detection, warm-glyph budget
 * slicing, the T_prep average, the log histograms, and a timeline
 * simulation of both roles over a chain of cues with a preparation cost:
 * with a cost well inside the gaps every boundary is committed on time and
 * no glyph slice reaches into a preparation; with cues denser than the cost
 * the depth grows; with a cost beyond a cue's length late and dropped links
 * are counted, and a cue is never on screen outside its interval. Built with
 * ASan/UBSan/alignment. */
#include "features/subtitles/model/sub_sync.h"
#include "features/subtitles/engines/text_sched.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("text_sched_test FAILED: %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
static unsigned cases;

static void decide_test(void) {
 struct ub_ts_plan p;
 int64_t at;
 memset(&p, 0, sizeof p);
 ub_ts_plan_reset(&p, 7, 90000, 0);
 CHECK(p.epoch == 7 && p.chain == 90000 && p.cold && p.prep_us == UB_TS_PREP_START_US);
 p.commit_us = 40000;
 /* the chain is complete */
 p.chain = UB_TS_FOREVER;
 CHECK(ub_ts_decide(&p, 0, 0, 1, 0, 0, 1, &at) == UB_TS_DONE);
 p.chain = 90000;
 CHECK(ub_ts_decide(&p, 0, 5000000, 1, 0, 0, 0, &at) == UB_TS_FULL);      /* no free slot */
 CHECK(ub_ts_decide(&p, 0, 5000000, 1, 1, 3, 1, &at) == UB_TS_PREPARE);   /* current: catch-up even when "full" of layouts */
 CHECK(ub_ts_decide(&p, 0, 5000000, 1, 0, 3, 1, &at) == UB_TS_FULL);      /* 3 prepared ahead */
 CHECK(ub_ts_decide(&p, 0, 5000000, 0, 0, 1, 1, &at) == UB_TS_PREPARE);   /* paused: finish the chain */
 /* playing: wait until deadline - max(2 T_prep, lookahead) */
 CHECK(ub_ts_decide(&p, 1000000, 5000000, 1, 0, 0, 1, &at) == UB_TS_WAIT);
 CHECK(at == 5000000 - 40000 - (int64_t)UB_TS_LOOKAHEAD_US);
 CHECK(ub_ts_decide(&p, at, 5000000, 1, 0, 0, 1, &at) == UB_TS_PREPARE);
 /* a heavy style whose 2 x T_prep exceeds the lookahead starts earlier */
 p.prep_us = 400000;
 CHECK(ub_ts_decide(&p, 0, 5000000, 1, 0, 0, 1, &at) == UB_TS_WAIT && at == 5000000 - 40000 - 800000);
 /* T_prep: warm preparations only, quarter weight */
 p.prep_us = 10000;
 ub_ts_plan_measured(&p, 50000, 1); CHECK(p.prep_us == 10000);
 ub_ts_plan_measured(&p, 2000, 0); CHECK(p.prep_us == 10000 - 2500 + 500);
 ub_ts_plan_style(&p, 1); CHECK(p.prep_us == UB_TS_PREP_START_HEAVY_US);
 /* handover validity */
 CHECK(ub_ts_valid(3, 3, 1000, 500, 90));
 CHECK(!ub_ts_valid(2, 3, 1000, 500, 90));        /* another epoch */
 CHECK(!ub_ts_valid(3, 3, 1000, 950, 90));        /* ends before the commit could show it */
 CHECK(ub_ts_valid(3, 3, UB_TS_FOREVER, 1ll << 40, 90));
 cases += 4;
}
static void warm_test(void) {
 CHECK(ub_ts_warm_budget(0, -1) == UB_TS_WARM_SLICE_US);
 CHECK(ub_ts_warm_budget(0, 100000) == UB_TS_WARM_SLICE_US);
 CHECK(ub_ts_warm_budget(0, 2500) == 1500);                       /* ends UB_TS_WARM_MARGIN_US before the start */
 CHECK(ub_ts_warm_budget(0, 1100) == 0);                          /* below UB_TS_WARM_MIN_US: no call */
 CHECK(ub_ts_warm_budget(5000, 4000) == 0);                       /* already due */
 cases++;
}
static struct ub_ts_slot *put(struct ub_ts_queue *q, unsigned i, uint32_t st, uint32_t epoch, uint32_t style, int64_t a, int64_t b, unsigned n) {
 struct ub_ts_slot *s = &q->slot[i];
 memset(s, 0, sizeof *s);
 s->epoch = epoch; s->style_gen = style; s->link.start = a; s->link.end = b; s->n = n;
 ub_ts_set(s, st);
 return s;
}
static void pick_reap_test(void) {
 struct ub_ts_queue q;
 struct ub_ts_counts c;
 memset(&q, 0, sizeof q); memset(&c, 0, sizeof c);
 put(&q, 0, UB_TS_SHOWN, 1, 1, 100, 200, 1);
 put(&q, 1, UB_TS_READY, 1, 1, 200, 300, 1);
 put(&q, 2, UB_TS_READY, 1, 2, 150, 200, 1);       /* a restyle of the shown link from 150 on */
 put(&q, 3, UB_TS_READY, 0, 1, 100, 200, 1);       /* old epoch */
 put(&q, 4, UB_TS_BUSY, 1, 1, 300, 400, 1);        /* the producer's: invisible here */
 CHECK(ub_ts_pick(&q, 1, 120) == 0);
 CHECK(ub_ts_pick(&q, 1, 160) == 2);               /* the newer style */
 CHECK(ub_ts_pick(&q, 1, 200) == 1);               /* [start, end): 200 belongs to the next */
 CHECK(ub_ts_pick(&q, 1, 350) == -1);              /* BUSY is not shown */
 CHECK(ub_ts_next_boundary(&q, 1, 0, 120) == 150);
 CHECK(ub_ts_next_boundary(&q, 1, 0, 160) == 200);
 CHECK(ub_ts_next_boundary(&q, 1, -1, 250) == UB_TS_FOREVER);
 CHECK(ub_ts_ahead(&q) == 4);
 put(&q, 5, UB_TS_READY, 1, 1, 150, 200, 1);       /* the same link as 2, older style: superseded */
 put(&q, 6, UB_TS_READY, 1, 1, 50, 90, 1);         /* ended: dropped */
 put(&q, 7, UB_TS_READY, 1, 1, 60, 95, 0);         /* an ended gap: freed, not a drop */
 ub_ts_reap(&q, 1, 120, 0, &c);
 CHECK(ub_ts_state(&q.slot[3]) == UB_TS_FREE && c.discarded == 1);
 CHECK(ub_ts_state(&q.slot[5]) == UB_TS_FREE && c.superseded == 1);
 CHECK(ub_ts_state(&q.slot[6]) == UB_TS_FREE && ub_ts_state(&q.slot[7]) == UB_TS_FREE && c.dropped == 1);
 CHECK(ub_ts_state(&q.slot[0]) == UB_TS_SHOWN && ub_ts_state(&q.slot[1]) == UB_TS_READY && ub_ts_state(&q.slot[4]) == UB_TS_BUSY);
 /* a slot of a NEWER epoch (published after the caller read its epoch) is kept */
 put(&q, 5, UB_TS_READY, 2, 1, 100, 200, 1);
 ub_ts_reap(&q, 1, 120, 0, &c);
 CHECK(ub_ts_state(&q.slot[5]) == UB_TS_READY && c.discarded == 1);
 put(&q, 5, UB_TS_READY, 0xffffffffu, 1, 100, 200, 1);  /* older across the wrap */
 ub_ts_reap(&q, 1, 120, 0, &c);
 CHECK(ub_ts_state(&q.slot[5]) == UB_TS_FREE && c.discarded == 2);
 ub_ts_reap(&q, 1, 250, 1, &c);                    /* the shown one is kept even after its end */
 CHECK(ub_ts_state(&q.slot[1]) == UB_TS_READY && ub_ts_state(&q.slot[0]) == UB_TS_FREE);
 CHECK(ub_ts_take(&q) == 0 && ub_ts_state(&q.slot[0]) == UB_TS_BUSY);
 cases += 3;
}
static void jump_test(void) {
 /* playing: 1 s of monotonic time is 90000 ticks */
 CHECK(!ub_ts_jumped(90000, 1000000, 1, 180000, 2000000));
 CHECK(!ub_ts_jumped(90000, 1000000, 1, 180000 + 89000, 2000000));
 CHECK(ub_ts_jumped(90000, 1000000, 1, 180000 + 91000, 2000000));     /* more than 1 s ahead */
 CHECK(!ub_ts_jumped(90000, 1000000, 1, 180000 - 44000, 2000000));
 CHECK(ub_ts_jumped(90000, 1000000, 1, 180000 - 46000, 2000000));     /* more than 0.5 s behind */
 /* paused: the clock stays, expected stays */
 CHECK(!ub_ts_jumped(90000, 1000000, 0, 90000, 9000000));
 CHECK(ub_ts_jumped(90000, 1000000, 0, 90000 + 91000, 9000000));
 CHECK(ub_ts_jumped(90000, 1000000, 0, 0, 9000000));
 cases++;
}
static void hist_test(void) {
 struct ub_ts_hist h;
 unsigned i;
 memset(&h, 0, sizeof h);
 CHECK(ub_ts_hquantile(&h, 500) == 0);
 for (i = 0; i < 100; i++) ub_ts_hadd(&h, i < 90 ? 600 : 2800);
 CHECK(h.n == 100 && h.max == 2800);
 CHECK(ub_ts_hquantile(&h, 500) == 750);           /* bucket [500, 750) */
 CHECK(ub_ts_hquantile(&h, 950) == 2800);          /* bucket [2500, 3000), capped at the max */
 ub_ts_hadd(&h, 0xfffffff0u);
 CHECK(ub_ts_hquantile(&h, 1000) == 0xfffffff0u);
 cases++;
}

/* ---------------------------------------------------- timeline simulation */
/* Cues of a film (subtitle time = monotonic time here: sync 0, clock 1:1).
 * Producer: one preparation at a time costing cost_us of simulated time, warm
 * slices in between; presenter: commits at each boundary at due - commit_us
 * (commit_us is what the commit takes to become visible). Checks: committed
 * no later than due + slack_us; never a cue on screen outside its interval
 * once a commit is visible. */
struct sim_cue { int64_t a, b; };
static int sim_links(const struct sim_cue *cue, unsigned n, int64_t t, int64_t *end, unsigned *idx) {
 unsigned i;
 int64_t next = UB_TS_FOREVER;
 int in = -1;
 for (i = 0; i < n; i++) {
  if (cue[i].a <= t && t < cue[i].b) in = (int)i;
  if (cue[i].a > t && cue[i].a < next) next = cue[i].a;
  if (cue[i].b > t && cue[i].b < next) next = cue[i].b;
 }
 *end = next; *idx = in < 0 ? 0 : (unsigned)in + 1;
 return in >= 0;
}
struct sim_result { unsigned commits, on_time, late, warm_calls, warm_overrun, max_depth, prepared; struct ub_ts_counts c; };
static void simulate(const struct sim_cue *cue, unsigned n, uint32_t cost_us, uint32_t commit_us, int64_t until, struct sim_result *r) {
 struct ub_ts_queue q;
 struct ub_ts_plan p;
 int64_t now = 0, prod_busy_until = 0, pending_chain = 0, pend_end = 0, next_prep = -1;
 int prod_slot = -1, shown = -1, cold = 1;
 int64_t shown_for = -1;
 unsigned pend_n = 0, pend_idx = 0;
 const uint32_t epoch = 1;
 int64_t visible_at = -1;   /* when the last commit becomes visible */
 int vis_slot = -1;
 int64_t vis_a = 0, vis_b = 0;
 unsigned vis_n = 0;
 memset(&q, 0, sizeof q); memset(&p, 0, sizeof p); memset(r, 0, sizeof *r);
 ub_ts_plan_reset(&p, epoch, 0, 0);
 p.commit_us = commit_us; p.prep_us = cost_us ? cost_us : 1;
 for (now = 0; now < until; now += 250) {   /* 0.25 ms steps */
  /* producer */
  if (prod_slot >= 0 && now >= prod_busy_until) {     /* a preparation finished */
   struct ub_ts_slot *s = &q.slot[prod_slot];
   s->epoch = epoch; s->style_gen = 1; s->link.start = pending_chain; s->link.end = pend_end; s->n = pend_n; s->cold = (uint32_t)cold;
   s->rect[0] = (struct ub_rect){(uint16_t)pend_idx, 0, 1, 1};
   if (pend_n) cold = 0;                              /* as the producer: an empty gap leaves the cold start to the first cue */
   if (ub_ts_valid(epoch, epoch, pend_end, now, (int64_t)commit_us)) ub_ts_set(s, UB_TS_READY);
   else { ub_ts_set(s, UB_TS_FREE); r->c.dropped += pend_n; }   /* too late to hand over: dropped by the producer */
   p.chain = pend_end; prod_slot = -1;
   r->prepared++;
  }
  if (prod_slot < 0) {
   int64_t end, at;
   unsigned idx;
   int d, free_slot = 0;
   unsigned k;
   if (p.chain != UB_TS_FOREVER) (void)sim_links(cue, n, p.chain, &end, &idx);
   else { end = UB_TS_FOREVER; idx = 0; }
   if (p.chain != UB_TS_FOREVER && end != UB_TS_FOREVER && end <= now) { p.chain = end; continue; }
   for (k = 0; k < UB_TS_SLOTS; k++) if (ub_ts_state(&q.slot[k]) == UB_TS_FREE) free_slot = 1;
   d = ub_ts_decide(&p, now, p.chain, 1, p.chain <= now, ub_ts_ahead(&q), free_slot, &at);
   if (d == UB_TS_PREPARE) {
    prod_slot = ub_ts_take(&q);
    CHECK(prod_slot >= 0);
    pending_chain = p.chain <= now ? now : p.chain; pend_end = end; pend_idx = idx; pend_n = idx ? 1 : 0;
    prod_busy_until = now + (idx ? cost_us : 50);
    next_prep = -1;
   } else {
    next_prep = d == UB_TS_WAIT ? at : -1;
    /* a warm slice: it must end before the next preparation starts */
    {
     uint32_t b = ub_ts_warm_budget(now, next_prep);
     if (b) { r->warm_calls++; if (next_prep >= 0 && now + (int64_t)b > next_prep - (int64_t)UB_TS_WARM_MARGIN_US) r->warm_overrun++; }
    }
   }
   {
    unsigned depth = ub_ts_ahead(&q);
    if (depth > r->max_depth) r->max_depth = depth;
   }
  }
  /* presenter */
  ub_ts_reap(&q, epoch, now, shown, &r->c);
  {
   int64_t t = now > shown_for ? now : shown_for, b;
   int want = ub_ts_pick(&q, epoch, t);
   if (want != shown && (want >= 0 || shown >= 0)) {            /* catch-up */
    if (shown >= 0 && shown != want) ub_ts_set(&q.slot[shown], UB_TS_FREE);
    shown = want; shown_for = t;
    if (want >= 0) { ub_ts_set(&q.slot[want], UB_TS_SHOWN); r->c.late += q.slot[want].n && !q.slot[want].cold; }
    visible_at = now + commit_us; vis_slot = want;
   } else if ((b = ub_ts_next_boundary(&q, epoch, shown, t)) != UB_TS_FOREVER && now >= b - (int64_t)commit_us) {
    int i = ub_ts_pick(&q, epoch, b);
    if (shown >= 0 && shown != i) ub_ts_set(&q.slot[shown], UB_TS_FREE);
    shown = i; shown_for = b;
    if (i >= 0) ub_ts_set(&q.slot[i], UB_TS_SHOWN);
    r->commits++;
    if (now + commit_us <= b + 1000) r->on_time++; else r->late++;
    visible_at = now + commit_us; vis_slot = i;
   }
   if (visible_at >= 0 && now >= visible_at) {
    vis_n = vis_slot >= 0 ? q.slot[vis_slot].n : 0;
    if (vis_slot >= 0) { vis_a = q.slot[vis_slot].link.start; vis_b = q.slot[vis_slot].link.end; }
    visible_at = -1;
   }
   /* the invariant: what is visible belongs to now (one commit's latency of slack at the edges) */
   if (vis_n) CHECK(now >= vis_a - (int64_t)commit_us - 1000 && (vis_b == UB_TS_FOREVER || now < vis_b + (int64_t)commit_us + 1000));
  }
 }
}
static void simulation_test(void) {
 static const struct sim_cue film[] = {
  {1000000, 3000000}, {3000000, 5500000}, {6000000, 6400000}, {6400000, 6500000}, {7000000, 9000000},
  {9200000, 9300000}, {9300000, 9400000}, {9400000, 9500000}, {9500000, 9600000}, {12000000, 14000000}};
 struct sim_result r;
 const unsigned n = sizeof film / sizeof film[0];
 /* typical (Classic 0.7 ms / styled 8 ms prepared ahead) */
 simulate(film, n, 8000, 40000, 15000000, &r);
 CHECK(r.late == 0 && r.c.late == 0 && r.c.dropped == 0 && r.warm_overrun == 0 && r.warm_calls > 0);
 CHECK(r.commits == 15 && r.on_time == r.commits);   /* 15 boundaries: cue after cue is one commit */
 CHECK(r.max_depth >= 2);           /* the 100 ms cues: prepared ahead of each other */
 printf("  typical: %u commits on time, depth up to %u, %u warm slices, none into a preparation\n", r.commits, r.max_depth, r.warm_calls);
 /* Large with every effect (33 ms on the A53) */
 simulate(film, n, 33000, 40000, 15000000, &r);
 CHECK(r.late == 0 && r.c.late == 0 && r.c.dropped == 0 && r.warm_overrun == 0);
 CHECK(r.max_depth <= UB_TS_MAX_AHEAD);
 printf("  large: %u commits on time, depth up to %u\n", r.commits, r.max_depth);
 /* preparations of 400 ms against four 100 ms cues: those are dropped or late,
  * the others stay on time and nothing shows outside its interval */
 simulate(film, n, 400000, 40000, 15000000, &r);
 CHECK(r.c.dropped + r.c.late + r.late > 0);
 printf("  overload (400 ms each): %u commits, %u late, %u dropped, %u caught up late\n", r.commits, r.late, r.c.dropped, r.c.late);
 cases += 3;
}
int main(void) {
 decide_test();
 warm_test();
 pick_reap_test();
 jump_test();
 hist_test();
 simulation_test();
 printf("text_sched_test passed: %u cases; deadlines, depth and lookahead, handover validity, pick/boundary/reap, seek detection, warm slices, T_prep, histograms, timelines (typical, Large, overload)\n", cases);
 return 0;
}
