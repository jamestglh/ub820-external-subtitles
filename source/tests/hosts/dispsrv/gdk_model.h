/* A GDK 1.2 / GLib 1.2 model for host tests, level-triggered like the stock library
 * (libgdk-1.2.so.0.9.1: gdk_io_invoke returns TRUE always): an installed watch
 * whose descriptor is ready fires on every iteration. Counts adds, removes and callbacks per fd. */
#ifndef UB_TEST_GDK_MODEL_H
#define UB_TEST_GDK_MODEL_H
#include <assert.h>
#include <poll.h>
/* ---- the GDK model ---- */
typedef void (*gdk_fn)(void *, int, int);
static struct { int fd, cond, live; gdk_fn fn; void *data; } w[16384];
static int nw, adds[1024], removes[1024], callbacks[1024];
static int (*timer_fn)(void *); static void *timer_data; static int timers;
int gdk_input_add(int fd, int cond, gdk_fn fn, void *data) {
 assert(nw < 16384 && fd >= 0 && fd < 1024); w[nw].fd = fd; w[nw].cond = cond; w[nw].fn = fn; w[nw].data = data; w[nw].live = 1;
 adds[fd]++; return ++nw;
}
void gdk_input_remove(int tag) { assert(tag > 0 && tag <= nw && w[tag - 1].live); w[tag - 1].live = 0; removes[w[tag - 1].fd]++; }
unsigned int g_timeout_add(unsigned int ms, int (*fn)(void *), void *data) { assert(ms == UB_UI_TICK_MS); timer_fn = fn; timer_data = data; return (unsigned)++timers; }
static int installed(int fd) { int i, n = 0; for (i = 0; i < nw; i++) n += w[i].live && w[i].fd == fd; return n; }
/* one GLib iteration: every installed watch whose descriptor is ready fires (level-triggered) */
static int iterate(void) {
 int i, fired = 0, n = nw;
 for (i = 0; i < n; i++) {
  struct pollfd p; if (!w[i].live) continue;
  p.fd = w[i].fd; p.events = (short)(((w[i].cond & 1) ? POLLIN : 0) | ((w[i].cond & 2) ? POLLOUT : 0)); p.revents = 0;
  if (poll(&p, 1, 0) > 0) { int c = ((p.revents & (POLLIN | POLLHUP | POLLERR)) ? 1 : 0) | ((p.revents & POLLOUT) ? 2 : 0);
   if (c & w[i].cond) { callbacks[w[i].fd]++; fired++; w[i].fn(w[i].data, w[i].fd, c & w[i].cond); } }
 }
 return fired;
}

#endif
