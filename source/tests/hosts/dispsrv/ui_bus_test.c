/* A bus client as a GTK loop source (platform/ui/ui_bus.c) against the pull API of the frozen
 * platform/bus/bus.h, with a fake client and the
 * level-triggered GDK model: dispatch then drain, tick then drain, a mutation outside the loop
 * followed by ub_ui_bus_sync (POLLOUT registered at once, committed events handed over), an
 * owner that calls the bus inside on_event (no recursion, nothing lost). */
#include <assert.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include "platform/ui/ui_bus.h"
#include "tests/hosts/dispsrv/gdk_model.h"

/* ---- the fake client ---- */
static int c_fd, c_want_out, c_dispatches, c_ticks; static uint32_t c_gen = 1;
static uint8_t q[16]; static unsigned qh, qt;
static void commit(uint8_t kind) { q[qt++ & 15] = kind; }
unsigned ub_bus_client_watch(const struct ub_bus_client *c, struct ub_bus_watch *w, unsigned cap) {
 (void)c; if (!cap) return 0; w[0].fd = c_fd; w[0].events = (short)(POLLIN | (c_want_out ? POLLOUT : 0)); w[0].reserved = 0; return 1;
}
uint32_t ub_bus_client_watch_gen(const struct ub_bus_client *c) { (void)c; return c_gen; }
void ub_bus_client_dispatch(struct ub_bus_client *c, int fd, short rev) {
 char b; (void)c; c_dispatches++;
 if (rev & POLLIN) { assert(read(fd, &b, 1) == 1); commit(UB_BUS_CEV_EVENT); }
 if (rev & POLLOUT) { c_want_out = 0; c_gen++; commit(UB_BUS_CEV_MUTATION); }
}
void ub_bus_client_tick(struct ub_bus_client *c) { (void)c; c_ticks++; commit(UB_BUS_CEV_LINK); }
int ub_bus_client_next(struct ub_bus_client *c, struct ub_bus_client_event *ev) {
 (void)c; if (qh == qt) return 0; memset(ev, 0, sizeof *ev); ev->kind = q[qh++ & 15]; return 1;
}
/* ---- the owner ---- */
static unsigned seen[5], nested; static struct ub_ui_bus b;
static void on_event(void *user, const struct ub_bus_client_event *ev) {
 (void)user; seen[ev->kind]++;
 if (ev->kind == UB_BUS_CEV_EVENT && !nested++) { commit(UB_BUS_CEV_QUERY); ub_ui_bus_sync(&b); }   /* the owner queries inside */
}
int main(void) {
 static struct ub_ui_loop loop; static uint64_t client_storage[8]; int p[2];
 assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, p)); c_fd = p[0];   /* writable, unlike a pipe's read end */
 assert(ub_ui_loop_start(&loop, 0, 0) == 0);
 assert(ub_ui_bus_attach(&b, (struct ub_bus_client *)client_storage, &loop, on_event, 0) == 0);
 assert(installed(c_fd) == 1);
 /* dispatch, then every committed event; one handed over inside the handler too, no recursion */
 { char one = 1; assert(write(p[1], &one, 1) == 1); }
 assert(iterate() == 1 && seen[UB_BUS_CEV_EVENT] == 1 && seen[UB_BUS_CEV_QUERY] == 1 && b.drained == 2 && !b.in_drain);
 /* tick, then drain */
 assert(timer_fn(timer_data) == 1 && c_ticks == 1 && seen[UB_BUS_CEV_LINK] == 1);
 /* a mutation from a native hook (outside the loop): POLLOUT armed, sync registers it at once */
 c_want_out = 1; c_gen++; commit(UB_BUS_CEV_MUTATION);
 { int before = adds[c_fd]; ub_ui_bus_sync(&b); assert(adds[c_fd] == before + 1 && seen[UB_BUS_CEV_MUTATION] == 1); }
 assert(iterate() == 1 && seen[UB_BUS_CEV_MUTATION] == 2 && !c_want_out);   /* writable: served, POLLOUT dropped */
 assert(iterate() == 0);                                                     /* nothing ready: no spin */
 printf("ui_bus_test passed (dispatch/tick then drain, sync after an out-of-loop mutation, no recursion)\n");
 return 0;
}
