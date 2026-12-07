/* A bus client as a GTK loop source (platform/ui/ui_bus.h). */
#include <stddef.h>
#include "platform/ui/ui_bus.h"

static unsigned ub_watch(const void *o, struct ub_bus_watch *w, unsigned cap) {
 return ub_bus_client_watch(((const struct ub_ui_bus *)o)->client, w, cap);
}
static uint32_t ub_watch_gen(const void *o) { return ub_bus_client_watch_gen(((const struct ub_ui_bus *)o)->client); }
/* every committed event, each handed over on this thread; the owner may call the bus again */
static void drain(struct ub_ui_bus *b) {
 struct ub_bus_client_event ev;
 if (b->in_drain) return;   /* the outer drain goes on with whatever the handler committed */
 b->in_drain = 1;
 while (ub_bus_client_next(b->client, &ev)) {
  b->drained++;
  if (b->on_event) b->on_event(b->user, &ev);
 }
 b->in_drain = 0;
}
static void ub_dispatch(void *o, int fd, short rev) {
 struct ub_ui_bus *b = o;
 ub_bus_client_dispatch(b->client, fd, rev);
 drain(b);
}
static void ub_tick(void *o) {
 struct ub_ui_bus *b = o;
 ub_bus_client_tick(b->client);
 drain(b);
}
int ub_ui_bus_attach(struct ub_ui_bus *b, struct ub_bus_client *c, struct ub_ui_loop *loop,
                     void (*on_event)(void *user, const struct ub_bus_client_event *ev), void *user) {
 b->client = c; b->loop = loop; b->on_event = on_event; b->user = user; b->drained = 0; b->in_drain = 0;
 b->source.obj = b; b->source.watch = ub_watch; b->source.watch_gen = ub_watch_gen;
 b->source.dispatch = ub_dispatch; b->source.tick = ub_tick;
 return ub_ui_loop_add(loop, &b->source);
}
void ub_ui_bus_sync(struct ub_ui_bus *b) {
 /* events a call outside the loop committed (a local refusal, an immediate answer) */
 drain(b);
 ub_ui_loop_sync(b->loop);
}
