/* The presenter contract's frozen headers (features/subtitles/model/sub_present.h, hosts/bdplay/present/present.h)
 * and their pure helpers (tags, clock snapshot). Run by tests/run_tests.py: host unit presenter_check (sanitizers),
 * ARM under qemu and payload-style PIC with -DUB_FREESTANDING (job presenter_headers). */
#include "features/subtitles/model/sub_present.h"
#include "hosts/bdplay/present/present.h"
#ifndef UB_FREESTANDING
#include <stdio.h>
#endif
static int fail;
#define CHECK(c) do { if (!(c)) { fail++; } } while (0)
int ub_present_check(void) {
 struct ub_clock_snap s = {0};
 CHECK(UB_TAG_PREVIEW > UB_TAG_SLOT_MASK && (UB_TAG_PREVIEW & UB_TAG_SLOT_MASK) == 0);
 /* clock: ticks 45000 (1 s media) stamped at 10000 ms, arrived 10010, playing */
 s.flags = UB_CLK_VALID | UB_CLK_PLAYING | UB_CLK_PRECISE | UB_CLK_FRESH;
 s.ticks_lo = 45000; s.stamp_lo = 10000; s.arrived_lo = 10010;
 CHECK(ub_clk_playing(&s, 10100) && !ub_clk_playing(&s, 10131) && !ub_clk_playing(&s, 10251));
 CHECK(ub_clk_pts90(&s, 10100) == 90000 + 100 * 90);
 CHECK(ub_clk_pts90(&s, 10200) == 90000);           /* not playing at 10200: no extrapolation */
 CHECK(ub_clk_due_ms(&s, 90000 + 900) == 10010);
 CHECK(ub_clk_due_ms(&s, 90000 - 900) == 9990);
 s.ticks_hi = 1;                                      /* 64-bit halves */
 CHECK(ub_clk_u64(s.ticks_lo, s.ticks_hi) == ((uint64_t)1 << 32) + 45000u);
 {
  struct ub_source_ops o = {0};
  o.size = (uint32_t)offsetof(struct ub_source_ops, still);   /* an old table: still absent */
  o.still = (int (*)(void *, int32_t))0x1;
  CHECK(!UB_OPS_HAS(&o, still));
  o.size = sizeof o;
  CHECK(UB_OPS_HAS(&o, still));
 }
 CHECK(sizeof(struct ub_pres_health) == 84 && UB_PRES_END_WAIT_MS == 500u);
 s.play_gen = 7; CHECK(s.play_gen == 7);
 return fail;
}
#ifndef UB_FREESTANDING
int main(void) {
 int f = ub_present_check();
 printf("presenter_check %s (%u-bit pointers, ub_source_ops %u B, ub_clock_ops %u B)\n", f ? "FAILED" : "passed",
        (unsigned)(sizeof(void *) * 8), (unsigned)sizeof(struct ub_source_ops), (unsigned)sizeof(struct ub_clock_ops));
 return f != 0;
}
#endif
