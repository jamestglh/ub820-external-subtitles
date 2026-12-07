/* A bus client as a source of the GTK loop adapter (platform/ui/ui_loop.h), for apl_dispsrv and
 * apl_setting (with Helper's modules). The bus is pulled (bus.h: ub_bus_client_next): after every
 * dispatch and every tick the source drains every committed event and hands each to the owner,
 * on the GTK main thread. A mutation, query or abandon made outside the loop (a native hook)
 * is followed by ub_ui_bus_sync, so an armed POLLOUT or a queued event is served at once.
 * Lifetimes: an event's borrowed body is valid only inside on_event.
 */
#ifndef UB_UI_BUS_H
#define UB_UI_BUS_H
#include "platform/ui/ui_loop.h"
#include "platform/bus/bus.h"

struct ub_ui_bus {
 struct ub_bus_client *client;
 struct ub_ui_loop *loop;
 void (*on_event)(void *user, const struct ub_bus_client_event *ev);
 void *user;
 struct ub_ui_source source;
 unsigned drained;                  /* events handed over (tests, dump) */
 int in_drain;                      /* an event is being handed over: a nested sync does not recurse */
};
/* Adds the client as a loop source. 0 / -1 (the loop is full or not started). */
int  ub_ui_bus_attach(struct ub_ui_bus *b, struct ub_bus_client *c, struct ub_ui_loop *loop,
                      void (*on_event)(void *user, const struct ub_bus_client_event *ev), void *user);
/* After ub_bus_mutate / ub_bus_query / ub_bus_abandon called outside the loop. */
void ub_ui_bus_sync(struct ub_ui_bus *b);
#endif
