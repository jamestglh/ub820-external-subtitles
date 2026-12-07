/* engage's start: the bus directories (platform/bus/setup.h). engage only: no payload links it. */
#include "platform/bus/sys.h"
#include "platform/bus/setup.h"
#include "platform/bus/blob.h"
#include <sys/stat.h>

int ub_bus_dirs_create(void) {
 static const char *const dirs[3] = {UB_BUS_ROOT, UB_BUS_RUN_DIR, UB_BUS_BLOB_DIR};
 for (unsigned i = 0; i < 3u; i++) {
  if (mkdir(dirs[i], 0700) && errno != EEXIST) { ub_bus_log("cannot create a bus directory (errno %u)", (uint32_t)errno, 0, 0); return -1; }
  if (!ub_bus_dir_ok(dirs[i])) { ub_bus_log("a bus directory is not ours with mode 0700: the bus is off", 0, 0, 0); return -1; }
 }
 return 0;
}

