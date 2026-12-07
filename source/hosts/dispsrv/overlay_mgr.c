/* The overlay manager (with Helper's modules, apl_dispsrv's GTK main thread): the one owner
 * of the modal slot, the only writer of the key lease snapshot CL0, the receiver of keys.sock.
 * The slot, CL0, the receiver and the loop; headers
 * platform/ui/overlay.h (windows) and hosts/dispsrv/overlay_mgr.h (host).
 *
 * EXECUTION MODEL. Everything here runs on the GTK main thread. The
 * manager runs one thing at a time, named by ov->phase:
 *
 *   IDLE      nothing runs: open, close, close_to_tail, refresh, tick and keys.sock are served
 *   HOST      a host callback (ub_ov_host), or the manager's own work around one
 *   CLOSING   a transition: the slot is published, the old modal's closed() runs
 *   OPENING   a transition: the slot is published, the new modal's opened() runs
 *   KEY       a modal's key() runs; the action it returns is carried out after it
 *
 * Outside IDLE every public call that changes, refreshes or ticks the slot is refused (0, counted
 * in ov->refused), keys.sock is masked out of the loop's watch set (GDK 1.2 watches are
 * level-triggered: an unread ready socket would spin a nested GTK loop; its records stay queued
 * and are served against the then-current state), and ub_ov_busy() is 1 for the process's native
 * hooks. No callback calls the manager: key() returns its action (KEEP, CLOSE, TAIL, REPLACE);
 * opened() cleans up after itself when it fails (no closed()); closed() runs exactly once for
 * every modal whose opened() returned 0. (The room reaches TEXT by its own ROOM_PREVIEW and ROOM_STOP on
 * bdplay.sock, never from inside a callback.)
 *
 *   caller / may call     open  close  close_to_tail  refresh/tick  current/busy
 *   opened(gen)            no    no     no             no            yes
 *   key(gen, key, act)     no    no     no             no            yes
 *   closed(gen, end)       no    no     no             no            yes
 *   host callbacks         no    no     no             no            yes
 *   native hooks           only while !ub_ov_busy()
 *
 * ONE CLOSE POINT. close_modal() is the only way out of MODAL (T5, T6, T11, T15, and the previous
 * modal's end in T2 is REPLACED only while its lease is live). It checks the lease first: a
 * lapsed modal ends EXPIRED, and a picker then gets no tail. publish() extends a lease only on
 * admission (open, a PAGE entered) and on the tick's renewal of a live lease; a policy-only
 * republication keeps the lease it had.
 *
 * TRANSITION ORDER. open: the slot, then one CL0 publication, then the old modal's closed(),
 * then the new one's opened(). close: the slot (recomputed: PAGE when a Helper page has the
 * focus in OPTIONS, else NONE), one publication, then closed(). Publication always comes
 * before teardown, so apl_mgr never sends a key to a window that is already gone.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <unistd.h>
#include "hosts/dispsrv/overlay_mgr.h"
#include "platform/os/payload_time.h"

#ifndef UB_OV_NOW
#define UB_OV_NOW ub_payload_now_ms
#endif
#ifndef UB_OV_NOW_S
#define UB_OV_NOW_S ub_payload_now
#endif
#define OV_OPEN_RETRY_MS 1000u
#define OV_DRAIN_MIN 32u
#define KEY_RED 0x141u
#define KEY_NETFLIX 0x168u
#define KEY_INTERNET 0x159u

static uint32_t ov_now(void) { uint64_t t = 0; (void)UB_OV_NOW(&t); return (uint32_t)t; }
static int live(uint32_t until) { return ub_key_live(until, ov_now()); }
static int live_at(uint32_t until, uint32_t now) { return ub_key_live(until, now); }

/* ---- the phase (the one re-entrancy rule) ---- */
/* keys.sock is listed only in IDLE: the watch set changes on every IDLE <-> busy edge */
static void mask_sync(struct ub_ov *ov) { ov->key_watch_gen++; if (ov->loop) ub_ui_loop_sync(ov->loop); }
static uint32_t enter(struct ub_ov *ov, uint32_t p) {
 uint32_t prev = ov->phase;
 ov->phase = p;
 if (prev == UB_OV_P_IDLE) mask_sync(ov);
 return prev;
}
static void leave(struct ub_ov *ov, uint32_t prev) {
 ov->phase = prev;
 if (prev == UB_OV_P_IDLE) mask_sync(ov);
}
static int refuse(struct ub_ov *ov) { ov->refused++; return 0; }
int ub_ov_busy(const struct ub_ov *ov) { return ov->phase != UB_OV_P_IDLE; }

/* ---- CL0 ---- */
/* extend: a new lease from now (admission, a PAGE entered, the tick's renewal); else the lease stays */
static void publish_at(struct ub_ov *ov, int extend, uint32_t now) {
 struct ub_key_cl0 s;
 memset(&s, 0, sizeof s);
 s.state = ub_ov_cl0_state(ov->state);
 s.lease_gen = ov->state == UB_OV_S_NONE ? 0 : ov->gen;
 s.modal_kind = ov->state == UB_OV_S_NONE ? 0 : ov->kind;
 s.button_policy = ov->policy;
 if (ov->state == UB_OV_S_MODAL || ov->state == UB_OV_S_PAGE) {
  if (extend) ov->lease_until = now + UB_OV_LEASE_MS;
  if (ov->state == UB_OV_S_MODAL) s.overlay_until_ms = ov->lease_until; else s.page_until_ms = ov->lease_until;
 }
 if (ov->state == UB_OV_S_TAIL) s.tail_until_ms = ov->tail_until;
 if (ov->open && !ub_key_cl0_publish(&ov->ch, &s)) ov->publications++;
}
static void publish(struct ub_ov *ov, int extend) { publish_at(ov, extend, ov_now()); }

/* ---- host callbacks (phase HOST, nested in whatever runs) ---- */
static uint32_t host_focus(struct ub_ov *ov) {
 uint32_t f, pr;
 if (!ov->host || !ov->host->page_focus) return 0;
 pr = enter(ov, UB_OV_P_HOST); f = ov->host->page_focus(ov->host->ctx); leave(ov, pr);
 return f;
}
static uint32_t host_policy(struct ub_ov *ov) {
 uint32_t p, pr;
 if (!ov->host || !ov->host->button_policy) return 0;
 pr = enter(ov, UB_OV_P_HOST); p = ov->host->button_policy(ov->host->ctx); leave(ov, pr);
 return p;
}

/* The state under a closed modal: a Helper page focused in OPTIONS, else nothing. 1: PAGE entered. */
static int set_base(struct ub_ov *ov) {
 uint32_t f = host_focus(ov);
 if (f) { ov->state = UB_OV_S_PAGE; ov->kind = f; ov->gen++; return 1; }
 ov->state = UB_OV_S_NONE; ov->kind = 0;
 return 0;
}

/* THE close point (T5, T6 with to_tail, T11, T15): the caller holds a phase and checked that
 * the slot is MODAL. A lapsed lease decides the end. */
static void close_modal(struct ub_ov *ov, uint32_t end, int to_tail) {
 struct ub_ov_modal old = ov->modal;
 uint32_t g = ov->gen, pr;
 int page = 0;
 if (!live(ov->lease_until)) { end = UB_OV_END_EXPIRED; to_tail = 0; }
 if (to_tail) { ov->state = UB_OV_S_TAIL; ov->tail_until = ov_now() + UB_OV_TAIL_MS; end = UB_OV_END_TAIL; }
 else page = set_base(ov);
 memset(&ov->modal, 0, sizeof ov->modal);
 publish(ov, page);
 pr = enter(ov, UB_OV_P_CLOSING);
 ov->last_end = end;
 if (old.closed) old.closed(old.self, g, end);
 leave(ov, pr);
}

/* T1-T4 and T2's replacement: the caller holds a phase. need: the gen a replacement is bound to
 * (a modal key's REPLACE, a gen-bound slot key; 0 for a fresh opener): when that gen is no longer
 * the live MODAL the press is dropped, never turned into an open. */
static uint32_t open_modal(struct ub_ov *ov, const struct ub_ov_modal *m, uint32_t how, uint32_t need) {
 struct ub_ov_modal old;
 uint32_t old_gen, gen, pr, opts = 0;
 int had, fail;
 if (ov->state == UB_OV_S_MODAL && !live(ov->lease_until)) close_modal(ov, UB_OV_END_EXPIRED, 0);   /* never REPLACED */
 if (need && !ub_ov_current(ov, need)) return 0;
 if (how == UB_OV_WAIT) {
  if (ov->state != UB_OV_S_NONE) return 0;
  if (ov->host && ov->host->options_shown) { pr = enter(ov, UB_OV_P_HOST); opts = (uint32_t)ov->host->options_shown(ov->host->ctx); leave(ov, pr); }
  if (opts) return 0;
 }
 had = ov->state == UB_OV_S_MODAL; old = ov->modal; old_gen = ov->gen;
 ov->state = UB_OV_S_MODAL; ov->kind = m->kind; gen = ++ov->gen; ov->modal = *m;
 publish(ov, 1);
 if (had) {
  pr = enter(ov, UB_OV_P_CLOSING);
  ov->last_end = UB_OV_END_REPLACED;
  if (old.closed) old.closed(old.self, old_gen, UB_OV_END_REPLACED);
  leave(ov, pr);
 }
 /* the old closed() may have used up the new lease: the successor is not built (nothing of it
  * exists yet, so the rollback of a failed opened() applies; its opened() never runs) */
 if (!live(ov->lease_until)) fail = 1;
 else {
  pr = enter(ov, UB_OV_P_OPENING);
  fail = m->opened ? m->opened(m->self, gen) != 0 : 0;
  leave(ov, pr);
 }
 if (fail) {   /* T17: opened() cleaned up after itself; no closed() */
  int page;
  memset(&ov->modal, 0, sizeof ov->modal);
  page = set_base(ov);
  publish(ov, page);
  return 0;
 }
 /* an opened() that outlived its lease: apl_mgr has been routing stock meanwhile */
 if (!live(ov->lease_until)) { close_modal(ov, UB_OV_END_EXPIRED, 0); return 0; }
 return gen;
}

uint32_t ub_ov_open(struct ub_ov *ov, const struct ub_ov_modal *m, uint32_t how) {
 uint32_t pr, g;
 if (ov->phase || !m || m->kind == UB_OV_KIND_NONE || m->kind >= UB_OV_KINDS || (how != UB_OV_WAIT && how != UB_OV_REPLACE)) return refuse(ov);
 if (!ov->open) return 0;
 pr = enter(ov, UB_OV_P_OPENING);
 g = open_modal(ov, m, how, 0);
 leave(ov, pr);
 return g;
}
int ub_ov_close(struct ub_ov *ov, uint32_t gen, uint32_t end) {
 uint32_t pr;
 if (ov->phase) return refuse(ov);
 if (!ub_ov_current(ov, gen)) return 0;
 if (end < UB_OV_END_USER || end > UB_OV_END_LOST || end == UB_OV_END_TAIL) end = UB_OV_END_USER;
 pr = enter(ov, UB_OV_P_CLOSING);
 close_modal(ov, end, 0);
 leave(ov, pr);
 return 1;
}
int ub_ov_close_to_tail(struct ub_ov *ov, uint32_t gen) {
 uint32_t pr;
 if (ov->phase) return refuse(ov);
 if (!ub_ov_current(ov, gen) || ov->kind != UB_OV_KIND_PICKER) return 0;
 pr = enter(ov, UB_OV_P_CLOSING);
 close_modal(ov, UB_OV_END_TAIL, 1);
 leave(ov, pr);
 return 1;
}
int ub_ov_current(const struct ub_ov *ov, uint32_t gen) { return ov->state == UB_OV_S_MODAL && gen && gen == ov->gen; }

uint32_t ub_ov_state(const struct ub_ov *ov, uint32_t *kind, uint32_t *gen) {
 if (kind) *kind = ov->kind;
 if (gen) *gen = ov->gen;
 return ov->state;
}

/* ---- page focus and policy (T9, T10, T13); the caller holds a phase ---- */
static void refresh(struct ub_ov *ov) {
 uint32_t f = host_focus(ov), p = host_policy(ov);
 /* the callbacks may have outlived the lease: an expired modal is closed, never republished */
 if (ov->state == UB_OV_S_MODAL && !live(ov->lease_until)) { close_modal(ov, UB_OV_END_EXPIRED, 0); return; }
 if (ov->state != UB_OV_S_MODAL) {
  /* a new focus, or a lapsed PAGE still focused: PAGE again with a new gen and a fresh lease */
  if (f && (ov->state != UB_OV_S_PAGE || ov->kind != f || !live(ov->lease_until))) {
   ov->state = UB_OV_S_PAGE; ov->kind = f; ov->gen++; ov->policy = p; publish(ov, 1); return;
  }
  if (!f && ov->state == UB_OV_S_PAGE) { ov->state = UB_OV_S_NONE; ov->kind = 0; ov->policy = p; publish(ov, 0); return; }
 }
 if (p != ov->policy) { ov->policy = p; publish(ov, 0); }   /* T13: the lease stays as it was */
}
void ub_ov_refresh(struct ub_ov *ov) {
 uint32_t pr;
 if (ov->phase || !ov->open || !ov->host) return;
 pr = enter(ov, UB_OV_P_HOST);
 refresh(ov);
 leave(ov, pr);
}

/* ---- the channel (rule 8: first tick, then at most once a second while it fails) ---- */
static const struct ub_ui_source *key_source(struct ub_ov *ov);
static void channel(struct ub_ov *ov) {
 uint32_t now = ov_now();
 if (ov->open) return;
 if (ov->tried && (int32_t)(now - ov->next_try_ms) < 0) return;
 ov->tried = 1; ov->next_try_ms = now + OV_OPEN_RETRY_MS;
 if (ub_key_channel_open(&ov->ch, UB_KEY_MODE_DISPSRV)) return;
 if (ub_key_cl0_restart(&ov->ch)) { ub_key_channel_close(&ov->ch); return; }
 /* T14 */
 ov->open = 1;
 ov->state = UB_OV_S_NONE; ov->kind = 0;
 memset(&ov->seen, 0, sizeof ov->seen);
 ov->policy = host_policy(ov);
 publish(ov, 0);
 if (ov->loop) (void)ub_ui_loop_add(ov->loop, key_source(ov));   /* listed once the phase is IDLE again */
}

/* ---- slot commands: NETFLIX, INTERNET (the order of the overlay key);
 * the caller holds a phase ---- */
/* bound: the press was routed under the current MODAL's gen (row 4), not as an opener (row 3) */
static void slot_command(struct ub_ov *ov, uint32_t key, int bound) {
 uint32_t kind = key == KEY_NETFLIX ? UB_OV_KIND_HELPER : UB_OV_KIND_PICKER, pr;
 const struct ub_ov_modal *m = 0;
 int engine = 0, shown = 0;
 uint32_t need = bound ? ov->gen : 0;   /* a gen-bound press replaces only that live gen */
 if (ov->host) {
  pr = enter(ov, UB_OV_P_HOST);
  m = ov->host->modal ? ov->host->modal(ov->host->ctx, kind) : 0;
  engine = ov->host->engine_live ? ov->host->engine_live(ov->host->ctx) : 0;
  shown = ov->host->helper_page_shown ? ov->host->helper_page_shown(ov->host->ctx) : 0;
  leave(ov, pr);
 }
 /* an opener acts on the state after T11; a press bound to the lapsed gen is dropped with it */
 if (ov->state == UB_OV_S_MODAL && !live(ov->lease_until)) { close_modal(ov, UB_OV_END_EXPIRED, 0); if (bound) return; }
 if (ov->state == UB_OV_S_MODAL && (ov->kind == UB_OV_KIND_HELPER || ov->kind == UB_OV_KIND_PICKER)) {
  if (ov->kind == kind) { close_modal(ov, UB_OV_END_USER, 0); return; }
  if (kind == UB_OV_KIND_PICKER && !engine) return;
  if (m) (void)open_modal(ov, m, UB_OV_REPLACE, need);
  return;
 }
 if (ov->state == UB_OV_S_MODAL) {   /* ROOM, SYNC, ENC: one T2, or a close when INTERNET has no engine */
  if (kind == UB_OV_KIND_PICKER && !engine) { close_modal(ov, UB_OV_END_REPLACED, 0); return; }
  if (m) (void)open_modal(ov, m, UB_OV_REPLACE, need);
  return;
 }
 if (shown || ov->state == UB_OV_S_PAGE) return;
 if (kind == UB_OV_KIND_PICKER && !engine) return;
 if (m) (void)open_modal(ov, m, UB_OV_REPLACE, need);
}

/* T15: an abort aimed at this MODAL's gen; the caller holds a phase */
static void abort_check(struct ub_ov *ov) {
 if (ov->open && ov->state == UB_OV_S_MODAL && ub_key_abort_take(&ov->ch, ov->gen, &ov->seen))
  close_modal(ov, UB_OV_END_ABORT, 0);   /* EXPIRED when the lease lapsed first */
}

/* row 7: the modal's key() and then its action, in one phase (KEY) */
static void modal_key(struct ub_ov *ov, uint32_t k) {
 struct ub_ov_modal m = ov->modal;
 struct ub_ov_action act;
 uint32_t g = ov->gen;
 if (!live(ov->lease_until)) { close_modal(ov, UB_OV_END_EXPIRED, 0); return; }   /* dropped after T11 */
 if (!m.key) return;
 act.kind = UB_OV_ACT_KEEP; act.end = 0; act.next = 0;
 m.key(m.self, g, k, &act);
 /* no callback changes the slot: it is still MODAL(g) here */
 switch (act.kind) {
 case UB_OV_ACT_CLOSE:
  close_modal(ov, act.end >= UB_OV_END_USER && act.end <= UB_OV_END_LOST && act.end != UB_OV_END_TAIL ? act.end : UB_OV_END_USER, 0);
  return;
 case UB_OV_ACT_TAIL:
  if (ov->kind == UB_OV_KIND_PICKER) { close_modal(ov, UB_OV_END_TAIL, 1); return; }
  break;
 case UB_OV_ACT_REPLACE:   /* T16; after a stall the modal ends EXPIRED and the press is dropped */
  if (!live(ov->lease_until)) break;
  if (act.next && act.next->kind != UB_OV_KIND_NONE && act.next->kind < UB_OV_KINDS) { (void)open_modal(ov, act.next, UB_OV_REPLACE, g); return; }
  break;
 default: break;
 }
 if (!live(ov->lease_until)) close_modal(ov, UB_OV_END_EXPIRED, 0);   /* KEEP after a stall */
}

/* One record (receiver rows 1-9 on the exact flag word), in IDLE. */
static void on_record(struct ub_ov *ov, const struct ub_key_event *e) {
 uint32_t f = e->flags, k = e->key, pr;
 if (!ub_key_event_mine(&ov->ch, e, e->lease_gen)) return;                              /* another incarnation */
 if (f == UB_KEY_F_SYSTEM_ABORT) {                                                      /* row 1: as the timer */
  pr = enter(ov, UB_OV_P_HOST);
  if (ov->state == UB_OV_S_MODAL && !live(ov->lease_until)) close_modal(ov, UB_OV_END_EXPIRED, 0);
  abort_check(ov);
  leave(ov, pr);
  return;
 }
 if (!(f & UB_KEY_F_PRESS)) return;                                                     /* row 2: probe */
 if (f == (UB_KEY_F_PRESS | UB_KEY_F_OPENER) && (k == KEY_NETFLIX || k == KEY_INTERNET)) {   /* row 3 */
  pr = enter(ov, UB_OV_P_HOST); slot_command(ov, k, 0); leave(ov, pr);
  return;
 }
 if (f == (UB_KEY_F_PRESS | UB_KEY_F_TAIL)) {                                           /* row 5 */
  if (k == KEY_RED && ov->state == UB_OV_S_TAIL && e->lease_gen == ov->gen && live(ov->tail_until)) goto toggle;
  return;
 }
 if (f == (UB_KEY_F_PRESS | UB_KEY_F_PAGE)) {                                           /* row 8 */
  if (ov->state == UB_OV_S_PAGE && e->lease_gen == ov->gen && live(ov->lease_until) && k >= 0x140u && k <= 0x143u && ov->host && ov->host->page_key) {
   pr = enter(ov, UB_OV_P_HOST); ov->host->page_key(ov->host->ctx, k); leave(ov, pr);
  }
  return;
 }
 if (f != UB_KEY_F_PRESS) return;                                                       /* row 9 */
 if (k == KEY_RED && ov->state == UB_OV_S_TAIL && e->lease_gen == ov->gen && live(ov->tail_until)) goto toggle;   /* row 6 */
 if (ov->state != UB_OV_S_MODAL || e->lease_gen != ov->gen) return;
 if (k == KEY_NETFLIX || k == KEY_INTERNET) {                                           /* row 4 */
  pr = enter(ov, UB_OV_P_HOST);
  if (!live(ov->lease_until)) close_modal(ov, UB_OV_END_EXPIRED, 0);                  /* dropped after T11 */
  else slot_command(ov, k, 1);
  leave(ov, pr);
  return;
 }
 pr = enter(ov, UB_OV_P_KEY); modal_key(ov, k); leave(ov, pr);                         /* row 7 */
 return;
toggle:
 if (ov->host && ov->host->tail_red) { pr = enter(ov, UB_OV_P_HOST); ov->host->tail_red(ov->host->ctx); leave(ov, pr); }
}

/* ---- keys.sock as a loop source ---- */
static unsigned ks_watch(const void *o, struct ub_bus_watch *w, unsigned cap) {
 const struct ub_ov *ov = o;
 if (!ov->open || ov->phase || ov->ch.sock_fd < 0 || !cap) return 0;   /* masked while busy */
 w[0].fd = ov->ch.sock_fd; w[0].events = POLLIN; w[0].reserved = 0;
 return 1;
}
static uint32_t ks_watch_gen(const void *o) { return ((const struct ub_ov *)o)->key_watch_gen; }
static void ks_dispatch(void *o, int fd, short rev) {
 struct ub_ov *ov = o;
 struct ub_key_event e;
 struct ub_bus_peer from;
 unsigned n = 0;
 int r;
 (void)fd; (void)rev;
 if (ov->phase || !ov->open) return;
 /* until empty, at least OV_DRAIN_MIN records a turn (more than the kernel's queue of 10) */
 while ((r = ub_key_recv(&ov->ch, &e, &from)) != 0) {
  if (r > 0) on_record(ov, &e);
  if (++n >= 4u * OV_DRAIN_MIN || ov->phase || !ov->open) break;
 }
}
static const struct ub_ui_source *key_source(struct ub_ov *ov) {
 static struct ub_ui_source s;
 s.obj = ov; s.watch = ks_watch; s.watch_gen = ks_watch_gen; s.dispatch = ks_dispatch; s.tick = 0;
 return &s;
}
const struct ub_ui_source *ub_ov_key_source(struct ub_ov *ov) { return key_source(ov); }

/* ---- the host's tick, in one phase ---- */
void ub_ov_tick(struct ub_ov *ov) {
 uint32_t pr;
 if (ov->phase) return;
 pr = enter(ov, UB_OV_P_HOST);
 channel(ov);
 if (ov->open) {
  if (ov->state == UB_OV_S_MODAL && !live(ov->lease_until)) close_modal(ov, UB_OV_END_EXPIRED, 0);   /* T11 */
  abort_check(ov);
  if (ov->state == UB_OV_S_TAIL && !live(ov->tail_until)) { int page = set_base(ov); publish(ov, page); }   /* T8 */
  refresh(ov);
  {uint32_t now = ov_now();   /* one sample decides the renewal and the new deadline */
   if ((ov->state == UB_OV_S_MODAL || ov->state == UB_OV_S_PAGE) && live_at(ov->lease_until, now) &&
       (int32_t)(ov->lease_until - now) <= (int32_t)UB_OV_RENEW_MS)
    publish_at(ov, 1, now);}                                                             /* T12 */
 }
 leave(ov, pr);
}

void ub_ov_init(struct ub_ov *ov, const struct ub_ov_host *host, struct ub_ui_loop *loop) {
 memset(ov, 0, sizeof *ov);
 ov->host = host; ov->loop = loop;
 ov->ch.lease = 0; ov->ch.lock_fd = ov->ch.lease_fd = ov->ch.sock_fd = -1; ov->ch.mode = UB_KEY_MODE_DISPSRV;
}
void ub_ov_shutdown(struct ub_ov *ov) {
 if (ov->open) ub_key_channel_close(&ov->ch);
 ov->open = 0;
}
#ifdef UB_HOST_TEST
/* Host tests of the menu: one record as if it came over keys.sock, and the manager's clock. */
void ub_ov_test_record(struct ub_ov *ov, const struct ub_key_event *e);
void ub_ov_test_record(struct ub_ov *ov, const struct ub_key_event *e) { if (!ov->phase && ov->open) on_record(ov, e); }
uint32_t ub_ov_test_now(void);
uint32_t ub_ov_test_now(void) { return ov_now(); }
#endif
