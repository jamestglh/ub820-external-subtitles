/* A UI process's one link to engage (apl_dispsrv's Helper page and room, apl_setting's tile): the
 * engage.sock client, its source in the process's GTK loop adapter (ui_bus.h), and the
 * Helper settings model it feeds (helper_model.h). Everything runs on the process's GTK main thread.
 *
 * The SYSTEM and STORE STATE topics and the answers to SYS_SET_OPTION / SYS_ACTION go to the model;
 * any other subscribed topic (STYLE) and the answers to other mutations (STYLE_SAVE) go to the
 * owner's callbacks with their borrowed bodies (copy inside the callback). After every event that
 * changed something, changed() runs so the owner renders. A mutation made from a native hook is
 * synced at once (ub_ui_bus_sync). Payload code: no libc calls of its own, no division. */
#ifndef UB_HELPER_LINK_H
#define UB_HELPER_LINK_H
#include <stdint.h>
#include "platform/bus/bus.h"
#include "platform/ui/ui_bus.h"
#include "platform/ui/helper_model.h"

#define HELPER_LINK_GIVE_UP_MS 5000u   /* a mutation not admitted by then is abandoned */
struct helper_link {
 struct ub_bus_client client;
 struct ub_ui_bus bus;
 struct helper_model model;
 struct ub_bus_peer server;            /* engage's incarnation (READY): the publisher of its blobs */
 uint8_t started, ready, reserved[2];
 void (*changed)(void *user);
 void (*topic)(void *user, uint16_t topic, const uint8_t *body, uint16_t len);
 void (*answer)(void *user, uint32_t ticket, uint8_t state, int32_t result, const uint8_t *body, uint16_t len);
 void (*link)(void *user, int up);     /* optional: the link went down (0) or a new connection is ready (1) */
 void *user;
};
/* Opens the client (role, the engage topics to subscribe: platform/bus/ops.h UB_ENGAGE_SUB_*) and
 * adds it to the started loop. 0 / -1. Idempotent once started. */
int  helper_link_start(struct helper_link *l, struct ub_ui_loop *loop, uint32_t role, uint32_t topics);
/* Closes the client (apl_setting's shutdown: no watch or timer outlives the view). The adapter
 * itself is stopped by its owner. */
void helper_link_stop(struct helper_link *l);
/* SYS_SET_OPTION(option, value) (coalesced per option) and SYS_ACTION(action); tracked by the model.
 * 0 queued, else the bus's refusal (link refused, queue full). */
int  helper_link_set(struct helper_link *l, uint16_t option, int32_t value);
int  helper_link_action(struct helper_link *l, uint16_t action);
/* Any other mutation; its answer comes to answer(). 0 and *ticket, else the bus's refusal. */
int  helper_link_mutate(struct helper_link *l, uint16_t op, const void *body, uint16_t len, uint32_t key, uint32_t *ticket);
#endif
