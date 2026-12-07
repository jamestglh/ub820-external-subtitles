/* PGS stage 1's vsync estimator and lead controller exactly as before the
 * grid extraction (fixed), identifiers renamed ub_pgs_vs* -> ref_vs*, the
 * UB_PGS_VS_* constants taken from vsync_grid.h. Test-only reference: the
 * extracted module (vsync_grid.h + pgs_mode.h's lead) must plan exactly as
 * this did (subtitle_pgs_test, vsync_equivalence). Do not edit. */
/* ------------------------------------------------------------------ vsync */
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
/* The lead: how long before its vsync an update must go out. The server
 * shows an update on the first vsync after it has processed it, ~13-20 ms
 * after the send on the player: at 24p that fits in the frame before
 * (lead = one period - 4 ms), at 60 Hz it does not (two periods - 4 ms),
 * at 50 Hz it straddles the vsync (1.5 periods). The lead is kept in half
 * periods and learnt from where updates sent on plan land. */
static const double ref_vs_rates[UB_PGS_VS_RATES] = {23.976, 24.0, 25.0, 29.97, 50.0, 59.94, 60.0};
static int ref_vs_quiet;          /* a trial refit: no log */
static unsigned ref_vs_only;      /* a trial refit: only these rates, whole history (bit i = rate i) */
static struct ref_vs_state {
 int64_t obs[UB_PGS_VS_N];       /* completion ms, oldest first */
 unsigned n;
 int locked, misses, relearn;      /* relearn: lock lost, probe again */
 int64_t ref;                    /* times below are ms relative to this */
 double period, base;            /* vsync k at ref + base + k * period (ms) */
 double rate;                    /* nominal Hz of the lock, for the log */
 double hint;                    /* content rate from the stream's PCS (0 = none): breaks ties only */
 int half;                       /* lead in half periods (0 = default 2: one period) */
 int prev, ban;                  /* lead before the last change; one never to return to */
 signed char land[UB_PGS_VS_LAND_N];   /* vsyncs from the aimed one, since the last change */
 unsigned nland, seen;           /* seen: on-plan landings since the lock */
 int firmware;                   /* MOC FrameRate last seen by the worker (0 none) */
} ref_vs;

static int ref_vs_round(double x) { return x >= 0 ? (int)(x + 0.5) : -(int)(-x + 0.5); }
/* Fits the observations from obs[first] on with nominal period c. 0 and
 * period, base (relative to obs[first]), worst on success (every gap
 * numbered, every completion within tol ms), -1 when they do not line up. */
static int ref_vs_fit(unsigned first, double c, double tol, double *period, double *base, double *worst) {
 int k[UB_PGS_VS_N], pass;
 double t, T = c, b = 0;
 unsigned i, m = ref_vs.n > first ? ref_vs.n - first : 0;
 const int64_t *o = ref_vs.obs + first;
 if (m < 2) return -1;
 for (pass = 0; pass < 2; pass++) {
  double sk = 0, st = 0, skk = 0, skt = 0, n = m, d;
  k[0] = 0;
  for (i = 1; i < m; i++) {
   double gap = (double)(int32_t)(o[i] - o[i - 1]);
   k[i] = k[i - 1] + ref_vs_round(gap / T);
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
static void ref_vs_refit(void) {
 double best = 1e9, period = 0, base = 0, rate = 0, worst = 0;
 unsigned i, first = 0, pass, mask, dropped;
 unsigned char fits[UB_PGS_VS_RATES];
 int was = ref_vs.locked, code = ub_pgs_moc_now();
 /* a lock stays on its rate while that still fits: another rate's grid can
  * fit a few completions by chance (subtitles near whole seconds fit 60 Hz) */
 if (was && !ref_vs_fit(0, 1000.0 / ref_vs.rate, UB_PGS_VS_TOLERANCE, &period, &base, &best)) {
  ref_vs.period = period; ref_vs.base = base; ref_vs.ref = ref_vs.obs[0];
  return;
 }
 ref_vs.locked = 0;
 mask = ref_vs_only ? 0 : ub_rate_mask(code);
 /* pass 0: the firmware's rate, from a few completions; pass 1: every rate */
 for (pass = mask ? 0 : 1; pass < 2 && !ref_vs.locked; pass++) {
  unsigned need = pass ? UB_PGS_VS_MIN : UB_PGS_VS_MIN_PRIOR, allow = pass ? (ref_vs_only ? ref_vs_only : ~0u) : mask;
  /* the longest run ending at the newest completion that fits */
  for (first = 0; first + need + (first ? UB_PGS_VS_DROP_MORE : 0) <= ref_vs.n && !ref_vs.locked && (!ref_vs_only || !first); first++) {
   best = 1e9; period = 0; base = 0; rate = 0;
   for (i = 0; i < UB_PGS_VS_RATES; i++) {
    double p, b, w, c = 1000.0 / ref_vs_rates[i], raw;
    fits[i] = 0;
    if (!(allow >> i & 1u) || ref_vs_fit(first, c, UB_PGS_VS_LOCK_TOL, &p, &b, &w)) continue;
    fits[i] = 1; raw = w;
    /* several nominal rates can fit a short span; the fit itself gives the
     * period, the nominal closest to it only names it */
    /* the stream's frame rate is only a hint (output can differ from
     * content): it settles near-equal fits such as 23.976 vs 24 */
    if (ref_vs.hint == ref_vs_rates[i]) w -= 0.5;
    if (w < best - 0.25 || (w < best + 0.25 && (p - c < 0 ? c - p : p - c) < (period - 1000.0 / rate < 0 ? 1000.0 / rate - period : period - 1000.0 / rate))) {
     best = w; period = p; base = b; rate = ref_vs_rates[i]; worst = raw;
    }
   }
   /* Completions that all fall on every other vsync fit half the rate too
    * (59.94 Hz completions two vsyncs apart look like 29.97 Hz). Not locked
    * until a completion on an odd vsync or enough of them tell which. The
    * firmware's rate allows no such pair. */
   for (i = 0; pass && period > 0 && ref_vs.n - first < UB_PGS_VS_AMBIGUOUS && i < UB_PGS_VS_RATES; i++)
    if (fits[i] && ref_vs_rates[i] > rate * 1.99 && ref_vs_rates[i] < rate * 2.01) period = 0;
   ref_vs.locked = period > 0;
  }
 }
 if (!ref_vs.locked) {
  if (was) {                      /* the grid is unknown again: so is its lead; probe again */
   if (!ref_vs_quiet) ub_pgs_log("vsync lock lost");
   if (ref_vs.n > 1) { ref_vs.obs[0] = ref_vs.obs[ref_vs.n - 1]; ref_vs.n = 1; }   /* older: the old grid */
   ref_vs.half = 0; ref_vs.prev = 0; ref_vs.ban = 0; ref_vs.nland = 0; ref_vs.seen = 0;
   ref_vs.relearn = 1;
  }
  return;
 }
 dropped = first - 1;
 if (dropped) {                    /* older completions off this grid: gone */
  memmove(ref_vs.obs, ref_vs.obs + dropped, sizeof ref_vs.obs[0] * (ref_vs.n - dropped));
  ref_vs.n -= dropped;
 }
 ref_vs.period = period; ref_vs.base = base; ref_vs.rate = rate; ref_vs.ref = ref_vs.obs[0];
 if (!was && !ref_vs_quiet)
  ub_pgs_log("vsync locked: %d.%03d Hz grid, period %d us, from %u completions (worst %d us, %u older dropped), firmware rate %s%s",
             (int)rate, (int)((rate - (int)rate) * 1000 + 0.5), (int)(period * 1000 + 0.5),
             ref_vs.n, (int)(worst * 1000 + 0.5), dropped, ub_rate_name(code),
             !mask ? "" : pass == 1 ? " (used)" : " (did not fit: all rates tried)");
}
/* Nearest vsync to ms t (locked only), as ms relative to t. */
static double ref_vs_offset(int64_t t, int *k) {
 double rel = (double)(int32_t)(t - ref_vs.ref);
 int n = ref_vs_round((rel - ref_vs.base) / ref_vs.period);
 if (k) *k = n;
 return ref_vs.base + n * ref_vs.period - rel;
}
/* An update completion at ms t. */
static void ref_vs_observe(int64_t t) {
 if (ref_vs.n && t <= ref_vs.obs[ref_vs.n - 1]) return;
 if (ref_vs.locked) {
  double r = ref_vs_offset(t, 0);
  if (r < 0) r = -r;
  if (r > UB_PGS_VS_TOLERANCE + 1.0) {
   /* Off this grid. A neighbouring rate 0.1 % away (60 vs 59.94 Hz, 24 vs
    * 23.976) cannot be told apart over a short span: if it fits the whole
    * history with this completion, that is the grid, history kept. */
   if (ref_vs.n >= UB_PGS_VS_MIN) {
    struct ref_vs_state save = ref_vs;
    unsigned i;
    if (ref_vs.n == UB_PGS_VS_N) {
     memmove(ref_vs.obs, ref_vs.obs + 1, sizeof ref_vs.obs[0] * (UB_PGS_VS_N - 1));
     ref_vs.n--;
    }
    ref_vs.obs[ref_vs.n++] = t;
    ref_vs.locked = 0;
    for (i = 0; i < UB_PGS_VS_RATES; i++)
     if (ref_vs_rates[i] != save.rate && ref_vs_rates[i] > save.rate * 0.998 && ref_vs_rates[i] < save.rate * 1.002)
      ref_vs_only |= 1u << i;
    if (ref_vs_only) { ref_vs_quiet = 1; ref_vs_refit(); ref_vs_quiet = 0; ref_vs_only = 0; }
    if (ref_vs.locked && ref_vs.rate != save.rate) {
     ub_pgs_log("vsync: rate corrected from %d.%03d to %d.%03d Hz (period %d us)", (int)save.rate,
                (int)((save.rate - (int)save.rate) * 1000 + 0.5), (int)ref_vs.rate,
                (int)((ref_vs.rate - (int)ref_vs.rate) * 1000 + 0.5), (int)(ref_vs.period * 1000 + 0.5));
     ref_vs.misses = 0;
     return;
    }
    ref_vs = save;              /* no other rate fits: as it was */
   }
   if (++ref_vs.misses >= 2) {   /* the grid changed: learn again from here */
    ub_pgs_log("vsync: completions left the %d Hz grid; learning again", (int)(ref_vs.rate + 0.5));
    ref_vs.n = 0; ref_vs.locked = 0; ref_vs.misses = 0; ref_vs.relearn = 1;
    ref_vs.half = 0; ref_vs.prev = 0; ref_vs.ban = 0; ref_vs.nland = 0; ref_vs.seen = 0;
   } else return;                   /* one stray completion is not kept */
  } else ref_vs.misses = 0;
 }
 if (ref_vs.n == UB_PGS_VS_N) {
  memmove(ref_vs.obs, ref_vs.obs + 1, sizeof ref_vs.obs[0] * (UB_PGS_VS_N - 1));
  ref_vs.n--;
 }
 ref_vs.obs[ref_vs.n++] = t;
 ref_vs_refit();
}
/* The worker's view of the firmware's output rate, each step. A change from
 * one known rate to another is an output mode switch: the grid and the lead
 * are learnt again from the completions after it. A lock that disagrees
 * with the firmware is kept (completions decide) and logged once. */
static void ref_vs_firmware(void) {
 int code = ub_pgs_moc_now(), old = ref_vs.firmware;
 unsigned i;
 if (!code || code == old) return;
 ref_vs.firmware = code;
 if (old && ub_rate_mask(old) && ub_rate_mask(code) && (ref_vs.locked || ref_vs.n)) {
  ub_pgs_log("vsync: firmware output rate changed from %s to %s; learning again", ub_rate_name(old), ub_rate_name(code));
  ref_vs.n = 0; ref_vs.locked = 0; ref_vs.misses = 0; ref_vs.relearn = 1;
  ref_vs.half = 0; ref_vs.prev = 0; ref_vs.ban = 0; ref_vs.nland = 0; ref_vs.seen = 0;
  return;
 }
 for (i = 0; ref_vs.locked && ub_rate_mask(code) && i < UB_PGS_VS_RATES; i++)
  if (ref_vs_rates[i] == ref_vs.rate && !(ub_rate_mask(code) >> i & 1u))
   ub_pgs_log("vsync: the firmware says %s, completions are on the %d.%03d Hz grid (kept)", ub_rate_name(code),
              (int)ref_vs.rate, (int)((ref_vs.rate - (int)ref_vs.rate) * 1000 + 0.5));
}
static int ref_vs_half(void) { return ref_vs.half ? ref_vs.half : 2; }
/* ms before its vsync an update goes out (locked only) */
static double ref_vs_lead(void) { return ref_vs_half() * ref_vs.period * 0.5 - UB_PGS_VS_PHASE; }
static int ref_vs_ceil(double x) { return x >= 0 ? (int)x + (x > (int)x) : -(int)(-x); }
/* When to start the commit of a set due at ms `due`: the lead before the
 * vsync nearest to `due` (by default just after the vsync before it, a whole
 * frame for the server). Returns the start ms and the target vsync (ms,
 * rounded up as completions are seen); -1 unlocked. */
static int ref_vs_plan(int64_t due, int64_t *start, int64_t *target, int *k) {
 double v;
 if (!ref_vs.locked) return -1;
 v = ref_vs_offset(due, k);                 /* target vsync - due */
 *target = due + ref_vs_ceil(v);
 *start = due + ref_vs_ceil(v - ref_vs_half() * ref_vs.period * 0.5) + 1 + UB_PGS_VS_GUARD;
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
 * tried again: no oscillation. */
static void ref_vs_landed(int64_t plan, int64_t sent, int64_t target, int64_t done) {
 unsigned i, n, late = 0, early = 0;
 int m, h = ref_vs_half(), move = 0, to, minlate = 3, minearly = 3;
 double r;
 if (!ref_vs.locked || sent < plan - 1 || sent > plan + UB_PGS_VS_ON_PLAN) return;
 r = ref_vs_offset(done, 0);
 if (r < 0) r = -r;
 if (r > UB_PGS_VS_TOLERANCE + 1.0) return;    /* not on the grid: says nothing */
 m = ref_vs_round((double)(int32_t)(done - target) / ref_vs.period);
 if (m > 3) m = 3;
 if (m < -3) m = -3;
 if (ref_vs.nland == UB_PGS_VS_LAND_N) {
  memmove(ref_vs.land, ref_vs.land + 1, UB_PGS_VS_LAND_N - 1);
  ref_vs.nland--;
 }
 ref_vs.land[ref_vs.nland++] = (signed char)m;
 ref_vs.seen++;
 n = ref_vs.nland;
 for (i = 0; i < n; i++) {
  int x = ref_vs.land[i];
  if (x > 0) { late++; if (x < minlate) minlate = x; }
  if (x < 0) { early++; if (-x < minearly) minearly = -x; }
 }
 if (late >= 4 && 10 * late >= 9 * n) move = 2 * minlate;
 else if (early >= 4 && 10 * early >= 9 * n) move = -2 * minearly;
 else if (n >= 6 && 4 * late >= n && !early) move = 1;
 else if (n >= 6 && 4 * early >= n && !late) move = -1;
 if (!move) return;
 to = h + move;
 if (ref_vs.prev && (move > 0) == (ref_vs.prev > h) && (move > 0 ? to >= ref_vs.prev : to <= ref_vs.prev)) {
  /* back towards the lead just left: stop between the two */
  to = (h + ref_vs.prev) / 2 == h ? ref_vs.prev : (h + ref_vs.prev) / 2;
  ref_vs.ban = h;
 }
 if (to == ref_vs.ban || to < 1 || to * ref_vs.period * 0.5 - UB_PGS_VS_PHASE < 1.0 ||
     to * ref_vs.period * 0.5 - UB_PGS_VS_PHASE > UB_PGS_VS_LEAD_MAX_MS) { ref_vs.nland = 0; return; }
 ref_vs.prev = h; ref_vs.half = to; ref_vs.nland = 0;
 ub_pgs_log("vsync lead: %u of %u updates landed late, %u early; now sent %d us before their vsync (%d.%d frames)",
            late, n, early, (int)(ref_vs_lead() * 1000 + 0.5), to / 2, to & 1 ? 5 : 0);
}
