/* The native power EV wake lane (an exception to one mechanism per concern): the only way to run code on apl_mgr's
 * own event thread. engage writes one 40-byte packet into RAM and runs the producer tools/events,
 * which reads it and posts it as one EV message to apl_mgr's existing queue; the policy payload
 * (hosts/mgr/policy.c) takes it in apl_mgr's message classifier and applies it there. The lane
 * carries only the request: the result goes back as the REPORT UB_SYS_POWER_REPORT on engage.sock
 * (features/power/power_report.h), never as a file.
 *
 * The packet names its target: target_pid is the apl_mgr process id engage checked when it wrote
 * the packet; the policy refuses a packet aimed at another process before any effect, so a
 * replacement apl_mgr can never apply an older packet.
 */
#ifndef UB_POWER_LANE_H
#define UB_POWER_LANE_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#define UB_POWER_QUEUE UINT32_C(0x90c35100)
#define UB_POWER_SENDER UINT32_C(0x55425057)
#define UB_POWER_MAGIC UINT32_C(0x55425057)
#define UB_POWER_VERSION 1u
#define UB_POWER_TOKEN "/tmp/ub820_power.token"
#define UB_POWER_PACKET "/tmp/ub820_power.packet"
#define UB_POWER_TOOL "/tmp/.ub820_events"
struct ub_power_packet {
 uint32_t magic,version;
 unsigned char token[16];
 uint32_t seq,auto_off,expires,target_pid;
};
_Static_assert(sizeof(struct ub_power_packet)==40,"Power event ABI");
_Static_assert(offsetof(struct ub_power_packet,target_pid)==36,"Power event ABI: target_pid is the last word");
/* The REPORT's result (power_report.h carries it as a 32-bit word). OK applies; every other result
 * leaves the native state unknown (a non-OK is never a verified Off). */
enum { UB_POWER_OK=0,UB_POWER_REJECTED=1,UB_POWER_NATIVE_ERROR=2,UB_POWER_EXPIRED=3,
       UB_POWER_EEP_ERROR=4,UB_POWER_FPC_ERROR=5,UB_POWER_CONTEXT_ERROR=6,UB_POWER_IO_ERROR=7 };
/* A well-formed packet: magic, version, seq >= 1, choice 0 or 1, a named target. Each receiver
 * checks the rest in its own order: the producer the expiry (0 is expired), the policy the token,
 * its own process id against target_pid, its cache and then the expiry. */
static inline int ub_power_packet_valid(const struct ub_power_packet *p){
 return p&&p->magic==UB_POWER_MAGIC&&p->version==UB_POWER_VERSION&&p->seq&&p->auto_off<=1&&p->target_pid;
}
#endif
