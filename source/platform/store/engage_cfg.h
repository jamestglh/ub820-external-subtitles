/* engage's store configuration: the player's storage set, the raw and write gates
 * of write_gate.h (keyed on the set) and the embedded ufs tool. The store package is the one place that names the tool
 * (boundaries.py "ufs_tool"); engage's loop opens the store with this. */
#ifndef UB_STORE_ENGAGE_CFG_H
#define UB_STORE_ENGAGE_CFG_H
#include <stdint.h>
#include "platform/store/store.h"
/* cfg zeroed and filled for the storage set (ub_storage_set_running(); 0 for an unknown player: no
 * gate entry, mode r reads only); the caller sets bus and now. */
void ub_store_engage_cfg(struct ub_store_cfg *cfg, uint32_t set);
#endif
