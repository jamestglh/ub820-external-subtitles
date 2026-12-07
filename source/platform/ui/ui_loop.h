/* The GTK loop adapter: how a GTK 1.2 program with Helper's modules (apl_dispsrv,
 * apl_setting) runs its bus endpoints and its own periodic work on its GTK main
 * thread.
 *
 * Stock GDK 1.2 (libgdk-1.2.so.0.9.1, the same code in 1.82 and 1.85):
 * gdk_input_add is a g_io_add_watch whose wrapper (gdk_io_invoke) always returns
 * TRUE, so a watch is level-triggered and stays installed: a descriptor that is
 * ready and not read (or written) fires again on every main-loop iteration, a
 * busy spin inside any GTK loop, nested ones included. Hence the two rules below:
 * a watch is never left installed on a ready descriptor that will not be served
 * now, and a watch-set change takes effect at once (ub_ui_loop_sync).
 *
 * One adapter per process, and it is that process's only Helper timer:
 *  - every source's descriptors are registered with gdk_input_add and
 *    re-registered (gdk_input_remove + add) whenever the source's watch_gen
 *    changes, checked after every dispatch, every tick and every
 *    ub_ui_loop_sync;
 *  - one g_timeout_add(UB_UI_TICK_MS) drives every source's tick and then the
 *    host's tick; it returns FALSE (and is gone) once the adapter is stopped,
 *    also when the stop came from inside one of those ticks (nothing after it runs).
 *    No endpoint of these processes needs a deadline finer than UB_UI_TICK_MS;
 *  - re-entry: a GDK callback that finds the adapter already dispatching or
 *    ticking (a nested GTK main loop inside a handler) removes that watch
 *    (gdk_input_remove), marks it pending and returns; the outer call serves
 *    every pending descriptor, then re-syncs all watches before it returns. A
 *    re-entered tick only marks the tick pending.
 * Nothing here blocks, locks or allocates. Imports: gdk_input_add,
 * gdk_input_remove, g_timeout_add (stock GTK/GDK/GLib 1.2 of apl_dispsrv and
 * apl_setting, 1.82 and 1.85). g_source_remove is deliberately not used: it
 * frees the active timeout's data under its own dispatch (libglib-1.2.so.0.0.10:
 * g_source_remove 0x299107c8 -> g_hook_destroy_link; g_timeout_dispatch
 * 0x29911df0 writes the expiry only after a TRUE return, 0x29911e0e).
 */
#ifndef UB_UI_LOOP_H
#define UB_UI_LOOP_H
#include <stdint.h>
#include "platform/bus/bus.h"

#define UB_UI_TICK_MS     100u
#define UB_UI_SOURCES_MAX 4u     /* dispsrv: engage client, bdplay client, key channel */
#define UB_UI_WATCH_MAX   4u     /* descriptors per source */

/* A bus client, the key channel's receiver, or anything with descriptors.
 * watch() may return a different set at any time (a source masks a descriptor
 * it must not serve now by leaving it out and changing watch_gen).
 * dispatch() gets POLLIN or POLLOUT only: GDK 1.2 reports readable, hang-up and
 * error all as READ (POLLIN) and writable or error as WRITE (POLLOUT), so a
 * source detects end of file and errors from recv()/send(), never from
 * revents & (POLLHUP | POLLERR). */
struct ub_ui_source {
 void *obj;
 unsigned (*watch)(const void *obj, struct ub_bus_watch *w, unsigned cap);
 uint32_t (*watch_gen)(const void *obj);
 void (*dispatch)(void *obj, int fd, short revents);   /* POLLIN or POLLOUT */
 void (*tick)(void *obj);                              /* may be 0 */
};

/* Caller-owned storage (.bss in a payload: no bytes in the .so). The
 * implementation asserts that its private state fits (size and alignment, on
 * 32-bit ARM and 64-bit host builds) and reaches it through a union with this
 * type, never through a cast of an unrelated pointer. */
#define UB_UI_LOOP_STORAGE 1024u
struct ub_ui_loop { uint64_t opaque[UB_UI_LOOP_STORAGE / 8u]; };

/* host_tick runs on every timer firing, after the sources' ticks. Idempotent:
 * a second call on a started adapter does nothing and returns 0. 0 / -1. */
int  ub_ui_loop_start(struct ub_ui_loop *l, void (*host_tick)(void *host), void *host);
/* 0 added (and registered at once); -1 full or not started. Sources are added
 * once, for the process's life. */
int  ub_ui_loop_add(struct ub_ui_loop *l, const struct ub_ui_source *s);
/* Reconcile every source's watches now (a native hook that queued a mutation
 * or a query, the overlay manager entering or leaving a transition, a channel
 * opened late). Called while the adapter is dispatching, it only marks a sync
 * pending for the outer call. */
void ub_ui_loop_sync(struct ub_ui_loop *l);
/* Unregisters every input; the timer ends at its next firing. */
void ub_ui_loop_stop(struct ub_ui_loop *l);
#endif
