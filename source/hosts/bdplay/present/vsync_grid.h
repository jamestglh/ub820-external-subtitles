/* vsync_grid.h: the output's vsync grid, one owner for PGS stage 1 and TEXT.
 *
 * Owns the completion history, phase, period, lock state and an output
 * generation, under its own mutex (ub_vsg_lock). Every reader gets one
 * consistent snapshot (ub_vsg_view); observations are grid-only
 * (ub_vsg_observe). The lead (how early an update goes out) is NOT here:
 * each engine keeps its own (struct ub_vs_lead: PGS ub_pgs_lead in
 * pgs_mode.h, TEXT ub_dvx_lead in davex_present.h) and never touches the
 * other's.
 *
 * Generation (ub_vsg_view.gen): a new output rate, i.e. the firmware's rate
 * changed (ub_vsg_firmware) or a lock, or a fit replacing one, on a period
 * more than 0.5 % from the last generation's (so not a relock on the same
 * rate, nor the 59.94 <-> 60 correction). A lead learnt on another
 * generation is reset (ub_vs_lead_follow). Deliberate difference from stage 1:
 * a lock replaced by a fit on another rate without being lost resets PGS's
 * lead too; stage 1 kept it.
 * Plan revision (ub_vsg_view.rev): +1 on every event that invalidates a plan
 * made before it: a lock gained, lost or replaced, learning again, a
 * firmware reset, a rate correction, and a refit that moves the predicted
 * vsync by more than 1 ms (a phase discontinuity). A plan keeps the revision
 * it was made on; the sender revalidates it before the send and a landing
 * votes only on its own revision. Observations and firmware codes are published
 * only by the screen's owner, under ub_pgs_screen_lock.
 * An engine whose own observation lost the grid (UB_VSG_LOST from
 * ub_vsg_observe) also resets its own lead: stage 1 did so on every loss,
 * and a loss caused by the other engine no longer erases it.
 *
 * Lock order: ub_vsg_lock is a leaf. It may be taken while holding
 * ub_pgs_screen_lock, ub_pgs_pub_lock, ub_pgs_ctl.lock or ub_text_ctl.lock;
 * while it is held only its host's log is called (the PGS channel of the one RAM log in the payload: one
 * append by path, no lock), and its host's rate_now reads the observer's snapshot (lock-free). What it calls outside itself is
 * its host (struct ub_vsg_host), bound by its writer's runtime (davex_rt.h ub_drt_init); the rate
 * vocabulary is output_rate.h's.
 *
 * The fitting is stage 1's (pgs_mode.h, frozen), unchanged; subtitle_pgs_test checks that stage 1 plans exactly as before
 * (tests/hosts/bdplay/vsync_stage1_ref.h). */
#ifndef UB_VSYNC_GRID_H
#define UB_VSYNC_GRID_H
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include "hosts/bdplay/present/output_rate.h"
/* The X server completes an update (XSync returns) on the output's vertical
 * refresh: on the player at 24p every completion lay on the 23.976 Hz
 * grid. That grid is learnt here from completion times: each completion is
 * given a vsync number by stepping from the one before with the current
 * period (so slow clock drift cannot mis-number it), and period and phase
 * are fitted by least squares for each nominal output rate. Locked when
 * every completion of a run ending at the newest one is within
 * UB_PGS_VS_TOLERANCE of the fit: older completions that do not fit (ones
 * the server did not pace while the output switched mode at title start)
 * are dropped instead of holding the lock back. The firmware's own
 * output rate (MOC FrameRate, read on its own thread, see below) narrows the
 * rates tried, so a few completions lock it; without it, or when the
 * completions do not fit it, all rates are tried from more completions. Two
 * completions off the grid in a row (output mode change), or a change of the
 * firmware's rate, start the learning again. Doubles on 32-bit offsets: VFP
 * instructions only, no libm, no 64-bit conversion or division helper. */
#define UB_PGS_VS_N 24
#define UB_PGS_VS_MIN 6
#define UB_PGS_VS_MIN_PRIOR 4        /* completions that lock the firmware's rate */
#define UB_PGS_VS_TOLERANCE 3.0      /* ms; completion times have 1 ms resolution */
#define UB_PGS_VS_LOCK_TOL 2.0       /* ms, to lock: trying many runs and rates must not find a grid by chance
                                        (player, 12 completions: worst 0.5 ms median, 1.9 ms max at 60 Hz) */
#define UB_PGS_VS_DROP_MORE 2        /* more completions for a lock that drops older ones */
#define UB_PGS_VS_GUARD 3            /* ms after the vsync before the target one */
#define UB_PGS_VS_PROBES 12
#define UB_PGS_VS_AMBIGUOUS 12       /* completions before a grid that also fits double rate locks */
#define UB_PGS_VS_SPAN_FIT 200       /* vsyncs of history before the period itself is fitted */
#define UB_PGS_VS_PACED 5            /* ms: a sync quicker than this was not paced by a vsync */
/* The lead: how long before its vsync an update must go out. The server
 * shows an update on the first vsync after it has processed it, ~13-20 ms
 * after the send on the player: at 24p that fits in the frame before
 * (lead = one period - 4 ms), at 60 Hz it does not (two periods - 4 ms),
 * at 50 Hz it straddles the vsync (1.5 periods). The lead is kept in half
 * periods and learnt from where updates sent on plan land. */
#define UB_PGS_VS_PHASE (1 + UB_PGS_VS_GUARD)   /* ms after a vsync, whole-period leads */
#define UB_PGS_VS_LAND_N 12
#define UB_PGS_VS_ON_PLAN 3          /* ms: an update sent this late is still on plan */
#define UB_PGS_VS_LEAD_MAX_MS 120
#define UB_PGS_VS_WAKE_MAX 250u      /* ms before due a vsync-aimed commit may start (lead + compose) */
#define UB_PGS_VS_LEAD_PROBES 12
#define UB_PGS_VS_LEAD_KNOWN 4       /* on-plan landings before the lead needs no probes */
#define UB_PGS_VS_PROBE_RUNS 4       /* probe runs per session without a lock */
#define UB_PGS_VS_PROBE_AGAIN_MS 3000u
#define UB_PGS_VS_UNPACED_AGAIN_MS 400u   /* after a run the server did not pace (mode switch) */
#define UB_PGS_VS_UNPACED_RUNS 10
#define UB_PGS_VS_RATES 7
static const double ub_vsg_rates[UB_PGS_VS_RATES] = {23.976, 24.0, 25.0, 29.97, 50.0, 59.94, 60.0};
static int ub_vsg_quiet;          /* a trial refit: no log */
static unsigned ub_vsg_only;      /* a trial refit: only these rates, whole history (bit i = rate i) */
static struct ub_vsg_state {
 int64_t obs[UB_PGS_VS_N];       /* completion ms, oldest first */
 unsigned n;
 int locked, misses, relearn;      /* relearn: lock lost, probe again (PGS reads it) */
 int64_t ref;                    /* times below are ms relative to this */
 double period, base;            /* vsync k at ref + base + k * period (ms) */
 double rate;                    /* nominal Hz of the lock, for the log */
 double hint;                    /* content rate from the stream's PCS (0 = none): breaks ties only */
 int firmware;                   /* MOC FrameRate last given to ub_vsg_firmware (0 none) */
 uint32_t gen;                   /* output generation: a new output rate (see above) */
 double gen_period;              /* the period that generation locked on (0: none yet) */
 uint32_t rev;                   /* plan revision: +1 on any event that invalidates a plan (see above) */
} ub_vsg;
static pthread_mutex_t ub_vsg_lock = PTHREAD_MUTEX_INITIALIZER;
static int ub_vsg_lost;              /* this observation lost the grid (lock lost or learning again) */
/* What the grid calls outside itself: its log (lines written under ub_vsg_lock) and the observer's current
 * FrameRate code (aged by the reader; 0 unknown). Bound by the grid's writer's runtime (ub_drt_init), kept
 * by ub_vsg_reset; unbound: no log, no prior. */
struct ub_vsg_host {
 void (*log)(const char *fmt, ...);
 int (*rate_now)(void);
};
static struct ub_vsg_host ub_vsg_host;
#define UB_VSG_LOG(...) do { if (ub_vsg_host.log) ub_vsg_host.log(__VA_ARGS__); } while (0)
static int ub_vsg_rate_now(void) { return ub_vsg_host.rate_now ? ub_vsg_host.rate_now() : 0; }

static int ub_vsg_round(double x) { return x >= 0 ? (int)(x + 0.5) : -(int)(-x + 0.5); }
/* Fits the observations from obs[first] on with nominal period c. 0 and
 * period, base (relative to obs[first]), worst on success (every gap
 * numbered, every completion within tol ms), -1 when they do not line up. */
static int ub_vsg_fit(unsigned first, double c, double tol, double *period, double *base, double *worst) {
 int k[UB_PGS_VS_N], pass;
 double t, T = c, b = 0;
 unsigned i, m = ub_vsg.n > first ? ub_vsg.n - first : 0;
 const int64_t *o = ub_vsg.obs + first;
 if (m < 2) return -1;
 for (pass = 0; pass < 2; pass++) {
  double sk = 0, st = 0, skk = 0, skt = 0, n = m, d;
  k[0] = 0;
  for (i = 1; i < m; i++) {
   double gap = (double)(int32_t)(o[i] - o[i - 1]);
   k[i] = k[i - 1] + ub_vsg_round(gap / T);
   if (k[i] <= k[i - 1] || gap > 3600000.0) return -1;
  }
  for (i = 0; i < m; i++) {
   t = (double)(int32_t)(o[i] - o[0]);
   sk += k[i]; st += t; skk += (double)k[i] * k[i]; skt += (double)k[i] * t;
  }
  /* Output rates are exact nominal values; with 1 ms timestamps a short
   * span would fit the period worse than that. Fit only the phase until
   * the history covers enough vsyncs for the period (drift) to be measured. */
  if (k[m - 1] < UB_PGS_VS_SPAN_FIT) { T = c; b = (st - c * sk) / n; break; }
  d = n * skk - sk * sk;
  if (d <= 0) return -1;
  T = (n * skt - sk * st) / d;
  b = (st - T * sk) / n;
  if (T < c * 0.995 || T > c * 1.005) return -1;
 }
 *worst = 0;
 for (i = 0; i < m; i++) {
  double r = (double)(int32_t)(o[i] - o[0]) - (b + T * k[i]);
  if (r < 0) r = -r;
  if (r > *worst) *worst = r;
 }
 if (*worst > tol) return -1;
 *period = T;
 *base = b;
 return 0;
}
static double ub_vsg_offset_l(int64_t t, int *k);
static void ub_vsg_refit(void) {
 double best = 1e9, period = 0, base = 0, rate = 0, worst = 0;
 unsigned i, first = 0, pass, mask, dropped;
 unsigned char fits[UB_PGS_VS_RATES];
 int was = ub_vsg.locked, code = ub_vsg_rate_now();
 /* a lock stays on its rate while that still fits: another rate's grid can
  * fit a few completions by chance (subtitles near whole seconds fit 60 Hz) */
 if (was && !ub_vsg_fit(0, 1000.0 / ub_vsg.rate, UB_PGS_VS_TOLERANCE, &period, &base, &best)) {
  /* the same lock refitted: a vsync predicted more than 1 ms elsewhere at the
   * newest completion is a phase discontinuity (plans made before are stale) */
  int64_t last = ub_vsg.obs[ub_vsg.n - 1];
  double old = ub_vsg_offset_l(last, 0), moved;
  ub_vsg.period = period; ub_vsg.base = base; ub_vsg.ref = ub_vsg.obs[0];
  moved = ub_vsg_offset_l(last, 0) - old;
  if (moved > 1.0 || moved < -1.0) ub_vsg.rev++;
  return;
 }
 ub_vsg.locked = 0;
 mask = ub_vsg_only ? 0 : ub_rate_mask(code);
 /* pass 0: the firmware's rate, from a few completions; pass 1: every rate */
 for (pass = mask ? 0 : 1; pass < 2 && !ub_vsg.locked; pass++) {
  unsigned need = pass ? UB_PGS_VS_MIN : UB_PGS_VS_MIN_PRIOR, allow = pass ? (ub_vsg_only ? ub_vsg_only : ~0u) : mask;
  /* the longest run ending at the newest completion that fits */
  for (first = 0; first + need + (first ? UB_PGS_VS_DROP_MORE : 0) <= ub_vsg.n && !ub_vsg.locked && (!ub_vsg_only || !first); first++) {
   best = 1e9; period = 0; base = 0; rate = 0;
   for (i = 0; i < UB_PGS_VS_RATES; i++) {
    double p, b, w, c = 1000.0 / ub_vsg_rates[i], raw;
    fits[i] = 0;
    if (!(allow >> i & 1u) || ub_vsg_fit(first, c, UB_PGS_VS_LOCK_TOL, &p, &b, &w)) continue;
    fits[i] = 1; raw = w;
    /* several nominal rates can fit a short span; the fit itself gives the
     * period, the nominal closest to it only names it */
    /* the stream's frame rate is only a hint (output can differ from
     * content): it settles near-equal fits such as 23.976 vs 24 */
    if (ub_vsg.hint == ub_vsg_rates[i]) w -= 0.5;
    if (w < best - 0.25 || (w < best + 0.25 && (p - c < 0 ? c - p : p - c) < (period - 1000.0 / rate < 0 ? 1000.0 / rate - period : period - 1000.0 / rate))) {
     best = w; period = p; base = b; rate = ub_vsg_rates[i]; worst = raw;
    }
   }
   /* Completions that all fall on every other vsync fit half the rate too
    * (59.94 Hz completions two vsyncs apart look like 29.97 Hz). Not locked
    * until a completion on an odd vsync or enough of them tell which. The
    * firmware's rate allows no such pair. */
   for (i = 0; pass && period > 0 && ub_vsg.n - first < UB_PGS_VS_AMBIGUOUS && i < UB_PGS_VS_RATES; i++)
    if (fits[i] && ub_vsg_rates[i] > rate * 1.99 && ub_vsg_rates[i] < rate * 2.01) period = 0;
   ub_vsg.locked = period > 0;
  }
 }
 if (!ub_vsg.locked) {
  if (was) {                      /* the grid is unknown again: so is the observer's lead; probe again */
   if (!ub_vsg_quiet) UB_VSG_LOG("vsync lock lost");
   if (ub_vsg.n > 1) { ub_vsg.obs[0] = ub_vsg.obs[ub_vsg.n - 1]; ub_vsg.n = 1; }   /* older: the old grid */
   if (!ub_vsg_quiet) ub_vsg_lost = 1;   /* the observer's lead too (a trial's is undone) */
   ub_vsg.relearn = 1; ub_vsg.rev++;
  }
  return;
 }
 dropped = first - 1;
 if (dropped) {                    /* older completions off this grid: gone */
  memmove(ub_vsg.obs, ub_vsg.obs + dropped, sizeof ub_vsg.obs[0] * (ub_vsg.n - dropped));
  ub_vsg.n -= dropped;
 }
 ub_vsg.period = period; ub_vsg.base = base; ub_vsg.rate = rate; ub_vsg.ref = ub_vsg.obs[0];
 ub_vsg.rev++;                     /* a new lock or a replacement fit: plans are stale */
 /* another output rate: a new generation, also when a lock is replaced by a
  * fit on another rate without being lost (59.94 -> 50 Hz at MOC code 2); not a relock on the same rate, nor 59.94 <-> 60 */
 if (ub_vsg.gen_period <= 0 || period < ub_vsg.gen_period * 0.995 || period > ub_vsg.gen_period * 1.005) {
  ub_vsg.gen++; ub_vsg.gen_period = period;
 }
 if (!was && !ub_vsg_quiet)
  UB_VSG_LOG("vsync locked: %d.%03d Hz grid, period %d us, from %u completions (worst %d us, %u older dropped), firmware rate %s%s",
             (int)rate, (int)((rate - (int)rate) * 1000 + 0.5), (int)(period * 1000 + 0.5),
             ub_vsg.n, (int)(worst * 1000 + 0.5), dropped, ub_rate_name(code),
             !mask ? "" : pass == 1 ? " (used)" : " (did not fit: all rates tried)");
}
/* Nearest vsync to ms t (locked only), as ms relative to t (lock held). */
static double ub_vsg_offset_l(int64_t t, int *k) {
 double rel = (double)(int32_t)(t - ub_vsg.ref);
 int n = ub_vsg_round((rel - ub_vsg.base) / ub_vsg.period);
 if (k) *k = n;
 return ub_vsg.base + n * ub_vsg.period - rel;
}
/* An update completion at ms t (lock held). */
static void ub_vsg_observe_l(int64_t t) {
 if (ub_vsg.n && t <= ub_vsg.obs[ub_vsg.n - 1]) return;
 if (ub_vsg.locked) {
  double r = ub_vsg_offset_l(t, 0);
  if (r < 0) r = -r;
  if (r > UB_PGS_VS_TOLERANCE + 1.0) {
   /* Off this grid. A neighbouring rate 0.1 % away (60 vs 59.94 Hz, 24 vs
    * 23.976) cannot be told apart over a short span: if it fits the whole
    * history with this completion, that is the grid, history kept. */
   if (ub_vsg.n >= UB_PGS_VS_MIN) {
    struct ub_vsg_state save = ub_vsg;
    unsigned i;
    if (ub_vsg.n == UB_PGS_VS_N) {
     memmove(ub_vsg.obs, ub_vsg.obs + 1, sizeof ub_vsg.obs[0] * (UB_PGS_VS_N - 1));
     ub_vsg.n--;
    }
    ub_vsg.obs[ub_vsg.n++] = t;
    ub_vsg.locked = 0;
    for (i = 0; i < UB_PGS_VS_RATES; i++)
     if (ub_vsg_rates[i] != save.rate && ub_vsg_rates[i] > save.rate * 0.998 && ub_vsg_rates[i] < save.rate * 1.002)
      ub_vsg_only |= 1u << i;
    if (ub_vsg_only) { ub_vsg_quiet = 1; ub_vsg_refit(); ub_vsg_quiet = 0; ub_vsg_only = 0; }
    if (ub_vsg.locked && ub_vsg.rate != save.rate) {
     UB_VSG_LOG("vsync: rate corrected from %d.%03d to %d.%03d Hz (period %d us)", (int)save.rate,
                (int)((save.rate - (int)save.rate) * 1000 + 0.5), (int)ub_vsg.rate,
                (int)((ub_vsg.rate - (int)ub_vsg.rate) * 1000 + 0.5), (int)(ub_vsg.period * 1000 + 0.5));
     ub_vsg.misses = 0;
     return;
    }
    ub_vsg = save;              /* no other rate fits: as it was */
   }
   if (++ub_vsg.misses >= 2) {   /* the grid changed: learn again from here */
    UB_VSG_LOG("vsync: completions left the %d Hz grid; learning again", (int)(ub_vsg.rate + 0.5));
    ub_vsg.n = 0; ub_vsg.locked = 0; ub_vsg.misses = 0; ub_vsg.relearn = 1; ub_vsg.rev++;
    ub_vsg_lost = 1;
   } else return;                   /* one stray completion is not kept */
  } else ub_vsg.misses = 0;
 }
 if (ub_vsg.n == UB_PGS_VS_N) {
  memmove(ub_vsg.obs, ub_vsg.obs + 1, sizeof ub_vsg.obs[0] * (UB_PGS_VS_N - 1));
  ub_vsg.n--;
 }
 ub_vsg.obs[ub_vsg.n++] = t;
 ub_vsg_refit();
}
/* The firmware's output rate (MOC FrameRate), as the PGS worker reads it each
 * step. A change from one known rate to another is an output mode switch:
 * the grid is learnt again from the completions after it (a new generation,
 * so every engine's lead too). A lock that disagrees with the firmware is
 * kept (completions decide) and logged once. Returns 1 when the grid was
 * reset. Lock held. */
static int ub_vsg_firmware_l(int code) {
 int old = ub_vsg.firmware;
 unsigned i;
 if (!code || code == old) return 0;
 ub_vsg.firmware = code;
 if (old && ub_rate_mask(old) && ub_rate_mask(code) && (ub_vsg.locked || ub_vsg.n)) {
  UB_VSG_LOG("vsync: firmware output rate changed from %s to %s; learning again", ub_rate_name(old), ub_rate_name(code));
  ub_vsg.n = 0; ub_vsg.locked = 0; ub_vsg.misses = 0; ub_vsg.relearn = 1;
  ub_vsg.gen++; ub_vsg.gen_period = 0; ub_vsg.rev++;
  return 1;
 }
 for (i = 0; ub_vsg.locked && ub_rate_mask(code) && i < UB_PGS_VS_RATES; i++)
  if (ub_vsg_rates[i] == ub_vsg.rate && !(ub_rate_mask(code) >> i & 1u))
   UB_VSG_LOG("vsync: the firmware says %s, completions are on the %d.%03d Hz grid (kept)", ub_rate_name(code),
              (int)ub_vsg.rate, (int)((ub_vsg.rate - (int)ub_vsg.rate) * 1000 + 0.5));
 return 0;
}

/* ---------------------------------------------------------------- the API */
/* One consistent snapshot of the grid. */
struct ub_vsg_view {
 int locked;
 int64_t ref;
 double period, base, rate;
 uint32_t gen, rev;
};
static void ub_vsg_view(struct ub_vsg_view *v) {
 pthread_mutex_lock(&ub_vsg_lock);
 v->locked = ub_vsg.locked; v->ref = ub_vsg.ref; v->period = ub_vsg.period; v->base = ub_vsg.base;
 v->rate = ub_vsg.rate; v->gen = ub_vsg.gen; v->rev = ub_vsg.rev;
 pthread_mutex_unlock(&ub_vsg_lock);
}
/* Nearest vsync to ms t on a locked snapshot, as ms relative to t. */
static double ub_vsg_offset(const struct ub_vsg_view *v, int64_t t, int *k) {
 double rel = (double)(int32_t)(t - v->ref);
 int n = ub_vsg_round((rel - v->base) / v->period);
 if (k) *k = n;
 return v->base + n * v->period - rel;
}
#define UB_VSG_LOST 1
/* An update completion at ms t (grid only). UB_VSG_LOST: this observation
 * lost the grid; the caller resets its own lead. */
static int ub_vsg_observe(int64_t t) {
 int lost;
 pthread_mutex_lock(&ub_vsg_lock);
 ub_vsg_lost = 0;
 ub_vsg_observe_l(t);
 lost = ub_vsg_lost;
 pthread_mutex_unlock(&ub_vsg_lock);
 return lost ? UB_VSG_LOST : 0;
}
/* The firmware's FrameRate code (0 unknown); 1 when the grid was reset. */
static int ub_vsg_firmware(int code) {
 int r;
 pthread_mutex_lock(&ub_vsg_lock);
 r = ub_vsg_firmware_l(code);
 pthread_mutex_unlock(&ub_vsg_lock);
 return r;
}
/* The stream's content rate (ties only). */
static void ub_vsg_set_hint(double hz) {
 pthread_mutex_lock(&ub_vsg_lock);
 ub_vsg.hint = hz;
 pthread_mutex_unlock(&ub_vsg_lock);
}
/* The lock was lost since the last ub_vsg_relearn_clear (PGS probes again). */
static int ub_vsg_relearn(void) {
 int r;
 pthread_mutex_lock(&ub_vsg_lock);
 r = ub_vsg.relearn;
 pthread_mutex_unlock(&ub_vsg_lock);
 return r;
}
static void ub_vsg_relearn_clear(void) {
 pthread_mutex_lock(&ub_vsg_lock);
 ub_vsg.relearn = 0;
 pthread_mutex_unlock(&ub_vsg_lock);
}
/* Forget everything (tests; a new generation, so every lead follows). */
__attribute__((unused)) static void ub_vsg_reset(void) {
 uint32_t gen, rev;
 pthread_mutex_lock(&ub_vsg_lock);
 gen = ub_vsg.gen; rev = ub_vsg.rev;
 memset(&ub_vsg, 0, sizeof ub_vsg);
 ub_vsg.gen = gen + 1; ub_vsg.rev = rev + 1;
 pthread_mutex_unlock(&ub_vsg_lock);
}
/* The grid's host: bound by its writer's runtime before the presenter thread runs (davex_rt.h ub_drt_init),
 * and by tests that drive the grid alone; ub_vsg_reset keeps it. */
static void ub_vsg_bind(const struct ub_vsg_host *h) {
 pthread_mutex_lock(&ub_vsg_lock);
 ub_vsg_host = *h;
 pthread_mutex_unlock(&ub_vsg_lock);
}

/* --------------------------------------------------------------- the lead */
/* One engine's lead: how long before its vsync an update goes out, in half
 * periods, learnt from where that engine's updates sent on plan land. Owned
 * by one engine and used under that engine's own serialisation (PGS: its
 * worker; TEXT: ub_pgs_screen_lock). */
struct ub_vs_lead {
 int half;                       /* lead in half periods (0 = default 2: one period) */
 int prev, ban;                  /* lead before the last change; one never to return to */
 signed char land[UB_PGS_VS_LAND_N];   /* vsyncs from the aimed one, since the last change */
 unsigned nland, seen;           /* seen: on-plan landings since the lock */
 uint32_t gen;                   /* the grid generation it was learnt on */
 unsigned moves, late, n, early; /* moves so far; the last move's vote (for the log) */
};
static void ub_vs_lead_reset(struct ub_vs_lead *l) {
 uint32_t gen = l->gen;
 unsigned moves = l->moves;
 memset(l, 0, sizeof *l);
 l->gen = gen; l->moves = moves;
}
/* Learnt on another output: start again. */
static void ub_vs_lead_follow(struct ub_vs_lead *l, const struct ub_vsg_view *v) {
 if (l->gen != v->gen) { ub_vs_lead_reset(l); l->gen = v->gen; }
}
static int ub_vs_half(const struct ub_vs_lead *l) { return l->half ? l->half : 2; }
/* ms before its vsync an update goes out (locked only) */
static double ub_vs_lead_ms(const struct ub_vs_lead *l, const struct ub_vsg_view *v) { return ub_vs_half(l) * v->period * 0.5 - UB_PGS_VS_PHASE; }
static int ub_vs_ceil(double x) { return x >= 0 ? (int)x + (x > (int)x) : -(int)(-x); }
/* When to start the commit of an update due at ms `due`: the lead before the
 * vsync nearest to `due` (by default just after the vsync before it, a whole
 * frame for the server). Returns the start ms and the target vsync (ms,
 * rounded up as completions are seen); -1 unlocked. */
static int ub_vs_plan(const struct ub_vs_lead *l, const struct ub_vsg_view *v, int64_t due, int64_t *start, int64_t *target, int *k) {
 double o;
 if (!v->locked) return -1;
 o = ub_vsg_offset(v, due, k);                 /* target vsync - due */
 *target = due + ub_vs_ceil(o);
 *start = due + ub_vs_ceil(o - ub_vs_half(l) * v->period * 0.5) + 1 + UB_PGS_VS_GUARD;
 return 0;
}
/* An update planned to go out at `plan` went out at `sent`, aimed at the
 * vsync at `target`, and completed at `done` (all ms). Only updates sent on
 * plan say anything about the lead. Nine in ten late (four at least; at
 * 50 Hz about half land late, and three of four can by chance): the lead grows by
 * whole periods (the same phase one vsync earlier, as proven by these
 * landings). One in four or more late and none early (the server's time
 * straddles the vsync): half a period. Mirrored for early. Turning back to
 * the lead just left goes half way instead, and the lead given up is not
 * tried again: no oscillation. stalls_aside (TEXT; stage 1 passes 0):
 * landings two or more vsyncs late are server stalls (a 60 Hz TEXT soak on the
 * player: bursts of 70-98 ms completions among 29-38 ms ones), not a lead one
 * frame short, and raise the lead only when they are 2/3 of a full window.
 * Returns 1 when the lead moved (l->late, n, early: the vote). */
static int ub_vs_landed(struct ub_vs_lead *l, const struct ub_vsg_view *v, int64_t plan, int64_t sent, int64_t target, int64_t done, int stalls_aside) {
 unsigned i, n, late = 0, early = 0, stalls = 0, eff;
 int m, h = ub_vs_half(l), move = 0, to, minlate = 3, minearly = 3;
 double r;
 if (!v->locked || sent < plan - 1 || sent > plan + UB_PGS_VS_ON_PLAN) return 0;
 r = ub_vsg_offset(v, done, 0);
 if (r < 0) r = -r;
 if (r > UB_PGS_VS_TOLERANCE + 1.0) return 0;  /* not on the grid: says nothing */
 m = ub_vsg_round((double)(int32_t)(done - target) / v->period);
 if (m > 3) m = 3;
 if (m < -3) m = -3;
 if (l->nland == UB_PGS_VS_LAND_N) {
  memmove(l->land, l->land + 1, UB_PGS_VS_LAND_N - 1);
  l->nland--;
 }
 l->land[l->nland++] = (signed char)m;
 l->seen++;
 n = l->nland;
 for (i = 0; i < n; i++) {
  int x = l->land[i];
  if (stalls_aside && x >= 2) { stalls++; continue; }
  if (x > 0) { late++; if (x < minlate) minlate = x; }
  if (x < 0) { early++; if (-x < minearly) minearly = -x; }
 }
 eff = n - stalls;   /* the landings that say something about the lead */
 if (stalls >= 2 * UB_PGS_VS_LAND_N / 3 && n == UB_PGS_VS_LAND_N) { late += stalls; minlate = 1; eff = n; }   /* stalls all the time: the lead after all */
 if (late >= 4 && 10 * late >= 9 * eff) move = 2 * minlate;
 else if (early >= 4 && 10 * early >= 9 * eff) move = -2 * minearly;
 else if (eff >= 6 && 4 * late >= eff && !early) move = 1;
 else if (eff >= 6 && 4 * early >= eff && !late) move = -1;
 if (!move) return 0;
 to = h + move;
 if (l->prev && (move > 0) == (l->prev > h) && (move > 0 ? to >= l->prev : to <= l->prev)) {
  /* back towards the lead just left: stop between the two */
  to = (h + l->prev) / 2 == h ? l->prev : (h + l->prev) / 2;
  l->ban = h;
 }
 if (to == l->ban || to < 1 || to * v->period * 0.5 - UB_PGS_VS_PHASE < 1.0 ||
     to * v->period * 0.5 - UB_PGS_VS_PHASE > UB_PGS_VS_LEAD_MAX_MS) { l->nland = 0; return 0; }
 l->prev = h; l->half = to; l->nland = 0;
 l->moves++; l->late = late; l->n = n; l->early = early;
 return 1;
}
#endif
