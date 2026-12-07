/* engage's store configuration (engage_cfg.h). */
#include "platform/store/engage_cfg.h"
#include "platform/store/write_gate.h"
#include "generated/tools.h"
#include <string.h>

static const uint32_t raw_list[] = {UB_STORE_RAW_SETS(UB_STORE_GATE_ID) 0};
static const uint32_t write_list[] = {UB_STORE_WRITE_SETS(UB_STORE_GATE_ID) 0};
void ub_store_engage_cfg(struct ub_store_cfg *cfg, uint32_t set) {
 memset(cfg, 0, sizeof *cfg);
 cfg->firmware = set;                            /* the gates are keyed on the storage set */
 cfg->raw_firmwares = raw_list; cfg->raw_firmware_count = UB_STORE_RAW_SET_COUNT;
 cfg->write_firmwares = write_list; cfg->write_firmware_count = UB_STORE_WRITE_SET_COUNT;
 cfg->tool = ub_tool_ufs; cfg->tool_size = (uint32_t)ub_tool_ufs_size;
}
