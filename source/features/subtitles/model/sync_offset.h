/* The subtitle synchronization offset D of Helper's subtitle model: one value in milliseconds for every engine, + = subtitles earlier
 * (the native Synchronization row's sense: subtitle time = media time + D),
 * steps of 10 ms, at most +-5 min. Pure arithmetic shared by the payload in
 * apl_meda_bdplay and the helper; no platform calls.
 *
 * Payload rule: no integer '/' or '%' (no __aeabi_*div imports).
 * Every division here is a multiply by an exact 32-bit reciprocal (checked
 * for every uint32 in tests/features/subtitles/model/sync_offset_test.c). */
#ifndef UB_SYNC_OFFSET_H
#define UB_SYNC_OFFSET_H
#include <stdint.h>
/* D itself, its range (UB_SYNC_MAX_MS, +-5 min), step and the engines' one
 * transformation are TEXT's sub_sync.h; this adds what the native engine and
 * the helper's records need. */
#include "sub_sync.h"

#define UB_SYNC_LEGACY_MAX_S 30         /* play_dat b3, disc= field, Set_Attr sync: +-30 s */

static inline uint32_t ub_sync_div100(uint32_t x) { return (uint32_t)(((uint64_t)x * 0x51EB851Fu) >> 37); }
static inline uint32_t ub_sync_div1000(uint32_t x) { return (uint32_t)(((uint64_t)x * 0x10624DD3u) >> 38); }

/* Any value to D: clamped to +-5 min, then to the nearest 10 ms (halves away
 * from zero), so D always is a whole number of centiseconds. */
static inline int32_t ub_sync_norm(int64_t ms) {
 uint32_t a;
 if (ms > UB_SYNC_MAX_MS) ms = UB_SYNC_MAX_MS;
 if (ms < -UB_SYNC_MAX_MS) ms = -UB_SYNC_MAX_MS;
 a = ub_sync_div10((uint32_t)(ms < 0 ? -ms : ms) + 5u) * 10u;
 return ms < 0 ? -(int32_t)a : (int32_t)a;
}
static inline int ub_sync_valid(int64_t ms) { return ms >= -UB_SYNC_MAX_MS && ms <= UB_SYNC_MAX_MS; }
/* D in whole seconds, halves away from zero (1500 -> 2, -1500 -> -2). */
static inline int32_t ub_sync_seconds(int32_t ms) {
 uint32_t a = ub_sync_div1000((uint32_t)(ms < 0 ? -(int64_t)ms : ms) + 500u);
 return ms < 0 ? -(int32_t)a : (int32_t)a;
}
/* The approximation the old seconds fields keep (play_dat b3 on a player
 * without the window, the disc= line for a downgrade): whole seconds, +-30. */
static inline int ub_sync_legacy(int32_t ms) {
 int32_t s = ub_sync_seconds(ms);
 return s > UB_SYNC_LEGACY_MAX_S ? UB_SYNC_LEGACY_MAX_S : s < -UB_SYNC_LEGACY_MAX_S ? -UB_SYNC_LEGACY_MAX_S : (int)s;
}
/* Media time (whole seconds + centiseconds, cc 0..99) shifted by D, as the
 * native engine searches it. 0 and *s, *cc (cc 0..99); -1 before the title's
 * start or past INT32_MAX seconds (stock esl_tst_Update: both unmap). D is a
 * multiple of 10 (ub_sync_norm); a remainder is dropped toward zero. */
static inline int ub_sync_shift(uint32_t seconds, uint32_t cc, int32_t ms, uint32_t *s, uint32_t *ccout) {
 uint32_t c = ub_sync_div10((uint32_t)(ms < 0 ? -(int64_t)ms : ms)), ds = ub_sync_div100(c), dc = c - ds * 100u;
 int64_t sec = (int64_t)seconds;
 int32_t cs = (int32_t)cc;
 if (ms < 0) { sec -= ds; cs -= (int32_t)dc; if (cs < 0) { cs += 100; sec--; } }
 else { sec += ds; cs += (int32_t)dc; if (cs >= 100) { cs -= 100; sec++; } }
 if (sec < 0 || sec > 0x7fffffffll) return -1;
 *s = (uint32_t)sec; *ccout = (uint32_t)cs;
 return 0;
}
#endif
