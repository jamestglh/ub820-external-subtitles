/* sub_sync.h: D in ms (subtitle = title + D), +-5 min clamp, generations, the
 * divisions without ARM helpers (exhaustive on the host, sampled on ARM), and
 * the "line now" choice for negative, fractional and +-5 min offsets. */
#include "features/subtitles/model/sub_sync.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(c) do { if (!(c)) { printf("sub_sync_test FAILED: %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
int main(void) {
 struct ub_sync s = {0, 0};
 int32_t d;
 uint32_t x, step;
 /* the transformation and its inverse, any sign, fractional seconds */
 CHECK(ub_sync_sub90(900000, 1250) == 900000 + 112500 && ub_sync_title90(900000 + 112500, 1250) == 900000);
 CHECK(ub_sync_sub90(900000, -800) == 900000 - 72000 && ub_sync_sub90(0, -300000) == -27000000);
 CHECK(ub_sync_from_seconds(-3) == -3000 && ub_sync_from_seconds(400) == UB_SYNC_MAX_MS);
 CHECK(ub_sync_clamp_ms(300001) == 300000 && ub_sync_clamp_ms(-300001) == -300000 && ub_sync_clamp_ms(-1234) == -1234);
 /* generations: the first set, each change, never 0; the same value is no change */
 CHECK(ub_sync_set(&s, 0) && s.gen == 1 && !ub_sync_set(&s, 0) && ub_sync_set(&s, -50) && s.gen == 2 && s.ms == -50);
 s.gen = 0xffffffffu; CHECK(ub_sync_set(&s, 10) && s.gen == 1);
 CHECK(ub_sync_set(&s, 999999) && s.ms == UB_SYNC_MAX_MS && !ub_sync_set(&s, 400000));
 /* the reciprocals: exact on every value the code passes */
#ifdef UB_SYNC_EXHAUSTIVE
 step = 1;
#else
 step = 9973;
#endif
 for (x = 0; x < 0x80000000u - step; x += step) CHECK(ub_sync_div90(x) == x / 90u && ub_sync_div10(x) == x / 10u);
 for (x = 0x7fffff00u; x < 0x80000000u; x++) CHECK(ub_sync_div90(x) == x / 90u && ub_sync_div10(x) == x / 10u);
 /* line now: the smallest 10 ms grid D that lands at or after the cue's start */
 CHECK(!ub_sync_for_cue(900000, 900000, 990000, &d) && d == 0);
 CHECK(!ub_sync_for_cue(900000, 900001, 990000, &d) && d == 10);        /* just after: the next grid point */
 CHECK(!ub_sync_for_cue(900000, 900000 + 112500, 2000000, &d) && d == 1250);
 CHECK(!ub_sync_for_cue(900000, 900000 - 72000, 900000, &d) && d == -800);  /* a cue already started: later */
 CHECK(!ub_sync_for_cue(900000, 900000 - 72001, 900000, &d) && d == -800 && 900000 + d * 90 >= 900000 - 72001);
 CHECK(!ub_sync_for_cue(27000000, 0, 90000, &d) && d == -300000);        /* exactly -5 min */
 CHECK(ub_sync_for_cue(27000000 + 900, 0, 90000, &d));                    /* beyond -5 min: refused */
 CHECK(!ub_sync_for_cue(0, 27000000, -1, &d) && d == 300000);             /* +5 min, open end */
 CHECK(ub_sync_for_cue(0, 27000001, -1, &d));
 CHECK(ub_sync_for_cue(900000, 900001, 900500, &d));                      /* too short for a grid point */
 /* every sign and offset against brute force */
 {
  int64_t t, st;
  for (t = 0; t < 900000; t += 7919)
   for (st = t - 27000000; st <= t + 27000000; st += 1234567) {
    int64_t over = st - t + 27000000;                         /* >= 0 */
    int32_t want = (int32_t)(-300000 + 10 * ((over + 899) / 900));
    CHECK(!ub_sync_for_cue(t, st, -1, &d) && d == want);
   }
 }
 printf("sub_sync_test passed: subtitle = title + D (negative, fractional, +-5 min), generations, exact reciprocals, line now on the 10 ms grid\n");
 return 0;
}
