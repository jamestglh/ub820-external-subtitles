/* What a process does once before it uses the bus.
 *
 *  - Every process with a bus endpoint may hand the bus a log sink: the bus writes one line
 *    per event worth keeping (an identity refused once per incarnation, a client
 *    desynchronised, a build mismatch). Without a sink the lines are dropped. The sink is
 *    called on the thread that called into the bus, never with a bus lock held (it has none).
 *    Install it before the first endpoint opens and keep it (and its ctx) unchanged while any
 *    endpoint runs: the bus reads it without synchronisation.
 *  - engage creates the bus directories at its start, before it installs any payload:
 *    UB_BUS_ROOT, UB_BUS_RUN_DIR and the blob directory, each 0700 and owned by engage's
 *    euid. Every other process only checks them (open O_NOFOLLOW, owner, mode) and fails
 *    closed when they are not as created.
 */
#ifndef UB_BUS_SETUP_H
#define UB_BUS_SETUP_H
#include "platform/bus/bus.h"

void ub_bus_set_log(void (*sink)(void *ctx, const char *line), void *ctx);
/* engage only. 0 every directory exists with owner and mode as required; -1 otherwise
 * (one log line; the bus is then unavailable in every process until the next engage). */
int ub_bus_dirs_create(void);
#endif
