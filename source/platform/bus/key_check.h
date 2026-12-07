/* The receiver's two checks on the key channel (apl_dispsrv, the CL0 writer).
 *
 * Which keys route where is the overlay manager's contract; these two checks are the part
 * every route shares, so that a delayed key or abort from one modal can never act on another.
 *
 * ub_key_event_mine: a received ub_key_event acts only when it names this writer incarnation
 *   (the pid and starttime the channel stamped into CL0) and the lease generation the caller's
 *   current state requires. 1 yes, 0 no.
 *
 * ub_key_abort_take: the one CL1 consume path. apl_mgr publishes CL1 {abort_count + 1, target}
 *   first and then sends a SYSTEM_ABORT datagram as a wake-up; the receiver runs this on that
 *   wake-up and on its own timer alike. 1 exactly once per abort: a stable CL1 of this build,
 *   aimed at this writer incarnation and at lease_gen, whose abort_count differs from the last
 *   one honoured for that apl_mgr incarnation (*seen, owned by the caller, zero at start). A
 *   new apl_mgr incarnation restarts from its empty snapshot (count 0).
 */
#ifndef UB_BUS_KEY_CHECK_H
#define UB_BUS_KEY_CHECK_H
#include <stdint.h>
#include "platform/bus/keys.h"

struct ub_key_abort_seen { uint32_t mgr_pid, mgr_birth, count; };
int ub_key_event_mine(const struct ub_key_channel *ch, const struct ub_key_event *e, uint32_t lease_gen);
int ub_key_abort_take(const struct ub_key_channel *ch, uint32_t lease_gen, struct ub_key_abort_seen *seen);
#endif
