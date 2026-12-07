/* The GTK loop adapter (platform/ui/ui_loop.h).
 *
 * Stock GDK 1.2 watches are level-triggered and stay installed (gdk_io_invoke returns TRUE
 * always): a descriptor that is ready and not served fires on every loop iteration. So:
 *  - a watch is installed only while its source lists the descriptor, and the adapter
 *    re-registers a source's watches whenever its watch_gen moved (after every dispatch,
 *    tick and ub_ui_loop_sync);
 *  - a GDK callback that finds the adapter already running (depth > 0: a nested GTK loop
 *    inside a handler) removes its own watch, records the condition as pending and returns;
 *    the outermost call revalidates every pending descriptor against its source's current
 *    watch set (withdrawn or replaced: dropped), serves the rest and re-syncs before it returns;
 *  - a re-entered timer only marks the tick pending.
 * One adapter per process, on its GTK main thread; it never blocks, locks or allocates.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <poll.h>
#include "platform/ui/ui_loop.h"

/* GDK 1.2 / GLib 1.2 (stock apl_dispsrv and apl_setting) */
enum { UB_GDK_INPUT_READ = 1, UB_GDK_INPUT_WRITE = 2 };
typedef void (*ub_gdk_input_fn)(void *data, int source, int condition);
extern int gdk_input_add(int source, int condition, ub_gdk_input_fn fn, void *data);
extern void gdk_input_remove(int tag);
extern unsigned int g_timeout_add(unsigned int interval, int (*fn)(void *), void *data);

struct ui_loop_impl;
struct ui_slot {
 struct ui_loop_impl *l;
 int fd, tag;              /* tag 0: not installed */
 short events, pending;    /* pending: POLLIN/POLLOUT seen by a re-entered callback */
 uint32_t pgen;            /* the source's watch_gen when pending was seen: readiness belongs to that watch set */
 uint8_t source, used;
};
struct ui_loop_impl {
 struct ub_ui_source src[UB_UI_SOURCES_MAX];
 uint32_t gen[UB_UI_SOURCES_MAX];
 uint8_t synced[UB_UI_SOURCES_MAX];
 struct ui_slot slot[UB_UI_SOURCES_MAX * UB_UI_WATCH_MAX];
 void (*host_tick)(void *host);
 void *host;
 unsigned nsrc, depth;
 int started, stopping, timer, need_sync, tick_pending, any_pending;
};
union ui_loop_store { struct ub_ui_loop pub; struct ui_loop_impl impl; };
_Static_assert(sizeof(struct ui_loop_impl) <= UB_UI_LOOP_STORAGE, "loop state fits its storage");
_Static_assert(_Alignof(struct ui_loop_impl) <= _Alignof(struct ub_ui_loop), "loop state alignment");
static struct ui_loop_impl *impl(struct ub_ui_loop *l) { return &((union ui_loop_store *)(void *)l)->impl; }

static void gdk_cb(void *data, int source, int condition);

static int gdk_condition(short events) {
 return ((events & POLLIN) ? UB_GDK_INPUT_READ : 0) | ((events & POLLOUT) ? UB_GDK_INPUT_WRITE : 0);
}
static void slot_remove(struct ui_slot *s) {
 if (s->tag) gdk_input_remove(s->tag);
 s->tag = 0;
}
/* Re-register one source: every installed watch of it goes, then what watch() lists now is
 * added (a pending descriptor stays removed until it has been served). */
static void sync_source(struct ui_loop_impl *l, unsigned i, int add) {
 struct ub_bus_watch w[UB_UI_WATCH_MAX];
 unsigned n, k;
 struct ui_slot *base = &l->slot[i * UB_UI_WATCH_MAX];
 uint32_t g = l->src[i].watch_gen(l->src[i].obj);
 int dirty = !l->synced[i] || g != l->gen[i];
 for (k = 0; k < UB_UI_WATCH_MAX; k++) if (base[k].used && !base[k].tag && !base[k].pending) dirty = 1;
 if (!dirty) return;
 n = l->src[i].watch(l->src[i].obj, w, UB_UI_WATCH_MAX);
 if (n > UB_UI_WATCH_MAX) n = UB_UI_WATCH_MAX;
 for (k = 0; k < UB_UI_WATCH_MAX; k++) {
  struct ui_slot *s = &base[k];
  short ev = k < n ? (short)(w[k].events & (POLLIN | POLLOUT)) : 0;
  int fd = k < n ? w[k].fd : -1;
  if (s->used && s->tag && s->fd == fd && s->events == ev) continue;
  /* a pending condition belongs to the descriptor it was seen on, and only to what is still watched */
  if (s->fd != fd) s->pending = 0; else s->pending = (short)(s->pending & ev);
  if (!add && k < n && fd >= 0 && ev) { slot_remove(s); continue; }   /* removals now, additions later */
  slot_remove(s);
  s->l = l; s->source = (uint8_t)i; s->fd = fd; s->events = ev; s->used = k < n && fd >= 0 && ev;
  if (!s->used) { s->pending = 0; continue; }
  if (s->pending) continue;   /* served by the outermost call first */
  s->tag = gdk_input_add(fd, gdk_condition(ev), gdk_cb, s);
 }
 if (add) { l->gen[i] = g; l->synced[i] = 1; }
}
static void sync_all(struct ui_loop_impl *l) {
 unsigned i;
 l->need_sync = 0;
 if (l->stopping) return;
 for (i = 0; i < l->nsrc; i++) sync_source(l, i, 1);
}
/* inside a dispatch or tick: a descriptor a source no longer lists is removed at once (a masked
 * one must never fire again); additions wait for the outermost call */
static void sync_removals(struct ui_loop_impl *l) {
 unsigned i;
 for (i = 0; i < l->nsrc; i++) sync_source(l, i, 0);
}
static void serve(struct ui_loop_impl *l, struct ui_slot *s, short rev) {
 const struct ub_ui_source *src = &l->src[s->source];
 if (rev && src->dispatch) src->dispatch(src->obj, s->fd, rev);
}
/* The outermost call's tail: every pending descriptor, every pending tick, then the watches. */
static void finish(struct ui_loop_impl *l) {
 unsigned k;
 int again = 1;
 while (again) {
  again = 0;
  while (l->any_pending) {
   l->any_pending = 0;
   for (k = 0; k < UB_UI_SOURCES_MAX * UB_UI_WATCH_MAX; k++) {
    struct ui_slot *s = &l->slot[k];
    short rev;
    if (!s->pending) continue;
    /* revalidated before each replay: a source whose watch_gen moved without a sync (a
     * descriptor withdrawn or replaced in the nested loop, or by the dispatch just served)
     * drops what it no longer watches */
    sync_removals(l);
    /* readiness seen under another watch set (a descriptor closed and its number reused, a
     * reconnect) is dropped: the level-triggered watch re-added below reports it again if it holds */
    rev = s->used && s->pgen == l->src[s->source].watch_gen(l->src[s->source].obj) ? s->pending : 0;
    s->pending = 0;
    if (rev) serve(l, s, rev);
   }
  }
  sync_all(l);
  if (l->tick_pending && !l->stopping) {
   l->tick_pending = 0; again = 1;
   for (k = 0; k < l->nsrc && !l->stopping; k++) if (l->src[k].tick) l->src[k].tick(l->src[k].obj);
   if (l->host_tick && !l->stopping) l->host_tick(l->host);
  }
  if (l->any_pending || l->need_sync) again = 1;
 }
}
static void gdk_cb(void *data, int source, int condition) {
 struct ui_slot *s = data;
 struct ui_loop_impl *l = s->l;
 short rev = (short)(((condition & UB_GDK_INPUT_READ) ? POLLIN : 0) | ((condition & UB_GDK_INPUT_WRITE) ? POLLOUT : 0));
 (void)source;
 if (l->stopping) return;
 if (l->depth) {
  /* re-entered (a nested GTK loop): never leave a ready descriptor installed unserved */
  slot_remove(s);
  if (!s->pending) s->pgen = l->src[s->source].watch_gen(l->src[s->source].obj);
  s->pending = (short)(s->pending | rev);
  l->any_pending = 1;
  return;
 }
 l->depth++;
 serve(l, s, rev);
 finish(l);
 l->depth--;
}
static int timer_cb(void *data) {
 struct ui_loop_impl *l = data;
 unsigned k;
 if (l->stopping) { l->timer = 0; return 0; }
 if (l->depth) { l->tick_pending = 1; return 1; }
 l->depth++;
 /* a tick may stop the adapter (apl_setting's shutdown, also from a nested GTK loop): nothing after
  * it runs, and this call returns FALSE so GLib removes the timer when it returns */
 for (k = 0; k < l->nsrc && !l->stopping; k++) if (l->src[k].tick) l->src[k].tick(l->src[k].obj);
 if (l->host_tick && !l->stopping) l->host_tick(l->host);
 if (!l->stopping) finish(l);
 l->depth--;
 if (l->stopping) { l->timer = 0; return 0; }
 return 1;
}

int ub_ui_loop_start(struct ub_ui_loop *pub, void (*host_tick)(void *host), void *host) {
 struct ui_loop_impl *l = impl(pub);
 if (l->started) return l->stopping ? -1 : 0;   /* idempotent; a stopped adapter stays stopped */
 memset(l, 0, sizeof *l);
 l->host_tick = host_tick; l->host = host;
 l->timer = (int)g_timeout_add(UB_UI_TICK_MS, timer_cb, l);
 if (!l->timer) return -1;
 l->started = 1;
 return 0;
}
int ub_ui_loop_add(struct ub_ui_loop *pub, const struct ub_ui_source *s) {
 struct ui_loop_impl *l = impl(pub);
 if (!l->started || l->stopping || l->nsrc >= UB_UI_SOURCES_MAX || !s || !s->watch || !s->watch_gen) return -1;
 l->src[l->nsrc] = *s;
 l->synced[l->nsrc] = 0;
 l->nsrc++;
 ub_ui_loop_sync(pub);
 return 0;
}
void ub_ui_loop_sync(struct ub_ui_loop *pub) {
 struct ui_loop_impl *l = impl(pub);
 if (!l->started || l->stopping) return;
 if (l->depth) { sync_removals(l); l->need_sync = 1; return; }
 l->depth++;
 sync_all(l);
 finish(l);
 l->depth--;
}
void ub_ui_loop_stop(struct ub_ui_loop *pub) {
 struct ui_loop_impl *l = impl(pub);
 unsigned k;
 if (!l->started) return;
 for (k = 0; k < UB_UI_SOURCES_MAX * UB_UI_WATCH_MAX; k++) { slot_remove(&l->slot[k]); l->slot[k].used = 0; l->slot[k].pending = 0; }
 l->stopping = 1;
 /* The timer is not removed here: GLib 1.2's g_source_remove frees the timeout's data at once, and
  * g_timeout_dispatch writes into it after a callback that returns TRUE (stop called inside the
  * timer's own dispatch). Its next call, or the one under way, returns FALSE and touches nothing
  * of the view; GLib then removes it. */
}
