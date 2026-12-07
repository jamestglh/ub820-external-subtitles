/* The auto power-off result, from apl_mgr's EV thread to engage (power
 * through the bus). Op body of the
 * one-shot REPORT UB_SYS_POWER_REPORT (0x0101 in platform/bus/ops.h, family
 * SYSTEM, kind REPORT, role MGR). The request travels the EV wake lane
 * (features/power/power_lane.h); the result comes back only this way.
 *
 * Producer: hosts/mgr/policy.c, once per validated EV packet, including a
 * re-sent cached result (cached = 1, no new effect). Consumer: engage's power
 * module, which records a report once per (token, seq) and only from the
 * apl_mgr incarnation its packet was aimed at (the session-less REPORT peer is
 * authenticated by the bus; its build id travels in the frame header).
 *
 * Layout (48 bytes, little-endian, encoded and decoded byte by byte):
 *  +0  token[16]   the engage run's power token (as in the EV packet)
 *  +16 seq         the EV packet's seq (>= 1)
 *  +20 choice      the packet's auto_off (0 off, 1 on)
 *  +24 result      UB_POWER_OK .. UB_POWER_IO_ERROR (power_lane.h values)
 *  +28 eep_seen    observations of the native apply (0 when none ran)
 *  +32 eep_rc
 *  +36 fpc_seen
 *  +40 fpc_rc
 *  +44 cached      1: re-sent from policy.c's cache for a duplicate packet
 */
#ifndef UB_POWER_REPORT_H
#define UB_POWER_REPORT_H
#include <stdint.h>

#define UB_POWER_REPORT_BYTES 48u
struct ub_power_report {
 uint8_t  token[16];
 uint32_t seq, choice;
 int32_t  result;
 uint32_t eep_seen; int32_t eep_rc;
 uint32_t fpc_seen; int32_t fpc_rc;
 uint32_t cached;
};
_Static_assert(sizeof(struct ub_power_report) == UB_POWER_REPORT_BYTES, "power report body");

static inline void ub_power_report_put32(uint8_t *b, uint32_t v) {
 b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
}
static inline uint32_t ub_power_report_get32(const uint8_t *b) {
 return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}
static inline void ub_power_report_encode(uint8_t out[UB_POWER_REPORT_BYTES], const struct ub_power_report *r) {
 unsigned i;
 for (i = 0; i < 16u; i++) out[i] = r->token[i];
 ub_power_report_put32(out + 16, r->seq);  ub_power_report_put32(out + 20, r->choice);
 ub_power_report_put32(out + 24, (uint32_t)r->result);
 ub_power_report_put32(out + 28, r->eep_seen); ub_power_report_put32(out + 32, (uint32_t)r->eep_rc);
 ub_power_report_put32(out + 36, r->fpc_seen); ub_power_report_put32(out + 40, (uint32_t)r->fpc_rc);
 ub_power_report_put32(out + 44, r->cached);
}
#define UB_POWER_REPORT_RESULT_MAX 7   /* UB_POWER_IO_ERROR, the last result power_lane.h defines */
/* 0 decoded; -1 wrong length, seq 0, choice > 1, cached > 1, result outside
 * 0..UB_POWER_REPORT_RESULT_MAX (nothing written). Any buffer alignment. */
static inline int ub_power_report_decode(struct ub_power_report *r, const uint8_t *in, uint16_t len) {
 unsigned i; uint32_t seq, choice, cached, result;
 if (len != UB_POWER_REPORT_BYTES) return -1;
 seq = ub_power_report_get32(in + 16); choice = ub_power_report_get32(in + 20); cached = ub_power_report_get32(in + 44);
 result = ub_power_report_get32(in + 24);
 if (!seq || choice > 1u || cached > 1u || result > UB_POWER_REPORT_RESULT_MAX) return -1;
 for (i = 0; i < 16u; i++) r->token[i] = in[i];
 r->seq = seq; r->choice = choice; r->result = (int32_t)result;
 r->eep_seen = ub_power_report_get32(in + 28); r->eep_rc = (int32_t)ub_power_report_get32(in + 32);
 r->fpc_seen = ub_power_report_get32(in + 36); r->fpc_rc = (int32_t)ub_power_report_get32(in + 40);
 r->cached = cached;
 return 0;
}
#endif
