/* sync_offset.h: the division-free arithmetic of the offset D (host and ARM,
 * the payload's Thumb -Os flags): the reciprocals for every uint32 (a stride
 * plus the edges), normalization to 10 ms and +-5 min, whole seconds and the
 * legacy +-30 s field, and the shifted native time for every D step against
 * plain 64-bit arithmetic. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "features/subtitles/model/sync_offset.h"
#ifdef __arm__   /* under qemu-arm: the same checks, sparser */
#define STRIDE 1009u
#define MS_STEP 130
#else
#define STRIDE 97u
#define MS_STEP 10
#endif

static int64_t ref_round(int64_t ms, int64_t unit) { int64_t a = ms < 0 ? -ms : ms; a = (a + unit / 2) / unit; return ms < 0 ? -a : a; }
int main(void) {
 unsigned long long checked = 0;
 /* the reciprocals: exact for every uint32 (every 97th value, all small values and the top) */
 for (uint64_t x = 0; x <= 0xffffffffull; x += x < 2000000 ? 1 : STRIDE) {
  uint32_t v = (uint32_t)x;
  assert(ub_sync_div10(v) == v / 10 && ub_sync_div100(v) == v / 100 && ub_sync_div1000(v) == v / 1000);
  checked++;
 }
 for (uint32_t v = 0xffffffffu - 100000; v; v++) assert(ub_sync_div10(v) == v / 10 && ub_sync_div100(v) == v / 100 && ub_sync_div1000(v) == v / 1000);
 /* normalization: 10 ms steps (halves away from zero), +-5 min */
 for (int64_t ms = -400000; ms <= 400000; ms++) {
  int64_t c = ms > 300000 ? 300000 : ms < -300000 ? -300000 : ms;
  int32_t n = ub_sync_norm(ms);
  assert(n == ref_round(c, 10) * 10 && n % 10 == 0 && n >= -300000 && n <= 300000);
  assert(ub_sync_valid(ms) == (ms >= -300000 && ms <= 300000));
  if (ms >= -300000 && ms <= 300000) {
   int32_t s = ub_sync_seconds((int32_t)ms);
   assert(s == ref_round(ms, 1000));
   assert(ub_sync_legacy((int32_t)ms) == (s > 30 ? 30 : s < -30 ? -30 : s));
  }
 }
 assert(ub_sync_norm(INT64_C(1) << 40) == 300000 && ub_sync_norm(-(INT64_C(1) << 40)) == -300000);
 assert(ub_sync_norm(5) == 10 && ub_sync_norm(-5) == -10 && ub_sync_norm(4) == 0 && ub_sync_norm(-4) == 0);
 assert(ub_sync_seconds(500) == 1 && ub_sync_seconds(-500) == -1 && ub_sync_seconds(499) == 0 && ub_sync_seconds(-300000) == -300);
 /* the shifted time: every D step over a range of media times and centiseconds */
 {
  static const uint32_t secs[] = {0, 1, 59, 299, 300, 301, 1027, 3599, 3600, 86399, 0x7fffffe1u - 300, 0x7fffffe1u};
  for (unsigned i = 0; i < sizeof secs / sizeof *secs; i++)
   for (uint32_t cc = 0; cc < 100; cc += 7)
    for (int32_t ms = -300000; ms <= 300000; ms += MS_STEP) {
     int64_t t = (int64_t)secs[i] * 100 + cc + ms / 10;
     uint32_t s, c;
     int rc = ub_sync_shift(secs[i], cc, ms, &s, &c);
     if (t < 0 || t / 100 > 0x7fffffff) assert(rc == -1);
     else assert(!rc && s == (uint32_t)(t / 100) && c == (uint32_t)(t % 100));
     checked++;
    }
 }
 printf("sync_offset_test passed: %llu values; reciprocals, 10 ms steps, +-5 min, seconds and the +-30 s field, the shifted native time\n", checked);
 return 0;
}
