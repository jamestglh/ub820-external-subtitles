/* The DAVEX runtime of the one presenter (interface present_rt.h): the backend
 * table (struct ub_present_ops) and the runtime the presenter core (present.c) runs on, over the window
 * of davex_screen.h, the vsync grid (vsync_grid.h) and one lead per source kind.
 *
 * Execution model. Every function here runs on the presenter thread only (present.c calls them through
 * struct ub_pres_rt), takes no lock but the grid's leaf ub_vsg_lock and returns after at most the X round
 * trips it names. Nothing here calls back into the presenter or into a source. The host binds the X
 * calls, the monotonic clock, the sleep of the planned send, the clock thread's snapshot and the
 * observer's FrameRate (struct ub_drt_host); host tests bind fakes.
 *
 * The window. Opened at a binding's first need (a PGS binding: as soon as it is visible, stage 1's
 * rule), closed only by the presenter's release. A commit writes
 * the buffer (never read), then XdxUpdateWindow per rectangle, XFlush and XSync; what was written but not
 * sent stays pending damage, cleared and sent with the next commit. A confirmation is a
 * clear of the whole buffer, the unmap and an XSync with no X protocol error counted meanwhile.
 *
 * Stock libX11 1.82/1.85 (identical code for these paths): XSync and XUnmapWindow branch on the global
 * xgll mode word, which only XGLL_SetMode writes and no library in apl_meda_bdplay's NEEDED closure
 * imports; so here they are the plain Xlib calls (org_XSync: GetInputFocus and _XReply, which hands every
 * error to the installed handler before it returns; org_XUnmapWindow: request 10). An error reaches the
 * handler as XErrorEvent {type, display, resourceid, serial, error_code, request_code, minor_code}
 * (_XError fills error_code at byte 16 and request_code at 17 on the player's 32-bit ABI).
 *
 * The grid's host (its log and the observer's FrameRate) is this runtime's: ub_drt_init binds it from struct
 * ub_drt_host's log and rate_code. */
#ifndef UB_DAVEX_RT_H
#define UB_DAVEX_RT_H
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include "hosts/bdplay/present/davex_screen.h"
#include "hosts/bdplay/present/present_rt.h"
#include "hosts/bdplay/present/vsync_grid.h"

#define UB_DRT_LEAD_START_MS 35u    /* a commit's whole cost until measured (stage 1's UB_PGS_LEAD_START) */
#define UB_DRT_LEAD_MAX_MS 150u
#define UB_DRT_COMPOSE_MAX_MS 40u
#define UB_DRT_BAD_WINDOW 3u        /* X protocol error code BadWindow */
#define UB_DRT_REQ_UNMAP 10u        /* X protocol request X_UnmapWindow */

/* What the host binds. All but x and now are optional. */
struct ub_drt_host {
 const struct ub_dvx_x *x;
 ub_dvx_log_fn log;
 uint64_t (*now)(void);                                   /* monotonic ms */
 void (*sleep_ms)(unsigned ms);                           /* the planned send's wait */
 int (*clock)(struct ub_clock_snap *io, uint32_t play_gen, uint32_t kind);   /* present_rt.h's clock */
 int (*rate_code)(void);                                  /* the observer's FrameRate, 0 unknown or aged */
};

/* Per source kind: the kind's lead and its commit estimates, and its probe runs. */
struct ub_drt_kind {
 struct ub_vs_lead lead;          /* kept for the process; follows the grid's generation */
 uint32_t compose_ms16;           /* begin to the end of the copy, ms x 16 (moving average); per binding */
 uint32_t lead_ms16;              /* unlocked: a commit's whole cost, ms x 16; per binding */
 unsigned runs, unpaced_runs;     /* probe runs of this binding */
 uint64_t probe_after;
};
/* The rules of each kind: TEXT sets its server stalls aside and measures from the send; stage 1 (frozen)
 * lets every landing vote and measures from the flush, and its probe runs decide on their next grid probe
 * when the last one returned and stop their lead probes a compose estimate (not 4 ms) before the change;
 * the first PGS compose is cold. */
static const struct { uint8_t stalls_aside, from_flush, stage1; uint16_t compose16; } ub_drt_policy[UB_SRC_KINDS] = {
 {0, 0, 0, 2 * 16}, {1, 0, 0, 2 * 16}, {0, 1, 1, 8 * 16}
};
_Static_assert(UB_PRES_STAGE1_WAKE_MAX_MS == UB_PGS_VS_WAKE_MAX, "stage 1's choice looks as far ahead as its wake");

struct ub_drt {
 struct ub_drt_host h;
 struct ub_pres_screen w;
 struct ub_drt_kind k[UB_SRC_KINDS];
 /* the commit: pending damage, what goes out, its plan */
 struct ub_rect drawn[UB_MAX_RECTS];
 unsigned drawn_n;
 struct ub_rect send[2 * UB_MAX_RECTS];
 unsigned send_n;
 int begun, waited, locked, stage;
 uint32_t kind, plan_rev;
 int64_t plan_ms, target_ms, frame, wake_ms;
 int64_t began_ms, written_ms, sent_ms, flushed_ms, done_ms;
 uint32_t err0;                   /* X errors counted when the commit's first X call went out */
 /* one probe run at a time (one invisible 1x1 update per call) */
 int probing, probe_phase;
 unsigned probe_i, probe_unpaced;
 int64_t probe_st, probe_tg, probe_at;
 uint32_t probe_rev;
 struct ub_pres_rt rt;            /* what present.c runs on */
};

static uint32_t ub_drt_kind_of(uint32_t kind) { return kind < UB_SRC_KINDS ? kind : UB_SRC_NONE; }
static int64_t ub_drt_now(const struct ub_drt *d) { return (int64_t)d->h.now(); }
static void ub_drt_quiet_log(const char *fmt, ...) { (void)fmt; }
/* the grid now, the kind's lead following its generation */
static void ub_drt_view(struct ub_drt_kind *k, struct ub_vsg_view *v) { ub_vsg_view(v); ub_vs_lead_follow(&k->lead, v); }
/* the observer's FrameRate, read by the grid's only writer: a mode switch relearns grid and leads */
static void ub_drt_firmware(struct ub_drt *d) {
 unsigned i;
 if (d->h.rate_code && ub_vsg_firmware(d->h.rate_code()))
  for (i = 0; i < UB_SRC_KINDS; i++) ub_vs_lead_reset(&d->k[i].lead);
}
/* a completion paced by a vsync teaches the grid; one that lost it resets the observer's own lead */
static void ub_drt_observe(struct ub_drt_kind *k, int64_t t) { if (ub_vsg_observe(t) & UB_VSG_LOST) ub_vs_lead_reset(&k->lead); }
static int64_t ub_drt_compose_est(const struct ub_drt_kind *k) { return (int64_t)((k->compose_ms16 * 3u) >> 5) + 2; }
static void ub_drt_unsent(struct ub_drt *d) {
 unsigned i;
 for (i = 0; i < d->send_n; i++) d->drawn_n = ub_dvx_rects_add(d->drawn, d->drawn_n, UB_MAX_RECTS, d->send[i]);
 d->send_n = 0;
}

/* ------------------------------------------------------------------- the backend (ub_present_ops) */
static int ub_drt_caps(void *p, struct ub_present_caps *out) {
 (void)p;
 memset(out, 0, sizeof *out);
 out->size = sizeof *out; out->formats = 1u << UB_FORMAT_ARGB32; out->buffers = 1; out->max_rects = UB_MAX_RECTS;
 out->timing = UB_TIMING_SEND; out->palette_only = 0; out->transparent_index = 0;
 return 0;
}
static int ub_drt_set_palette(void *p, const struct ub_palette *pal) { (void)p; (void)pal; return -EINVAL; }
/* The window's setup with its XSync; an X protocol error counted meanwhile (a create, layer or buffer
 * request the server refused, delivered in that XSync) is a failed open: the window is released again */
static int ub_drt_open(void *p) {
 struct ub_drt *d = (struct ub_drt *)p;
 uint32_t e0 = __atomic_load_n(&ub_dvx_x_errors, __ATOMIC_RELAXED);
 if (ub_dvx_win_open(&d->w, d->h.x, d->h.log ? d->h.log : ub_drt_quiet_log)) return -EIO;
 if (__atomic_load_n(&ub_dvx_x_errors, __ATOMIC_RELAXED) != e0) {
  if (d->h.log) d->h.log("present: the window's setup counted an X error: released, the open failed");
  ub_dvx_win_close(&d->w, d->h.x);
  return -EIO;
 }
 d->drawn_n = 0; d->send_n = 0; d->probing = 0;
 return 0;
}
/* the release: destroy, XSync, XCloseDisplay, UCDD_Unmap_Mem (the buffer cleared first) */
static int ub_drt_close(void *p) {
 struct ub_drt *d = (struct ub_drt *)p;
 ub_dvx_win_close(&d->w, d->h.x);
 d->drawn_n = 0; d->send_n = 0; d->begun = 0; d->probing = 0;
 return 0;
}
/* map with an invisible 1x1 update, so the server's work for the map is done ahead; or unmap. An unmap
 * whose XSync counted an X error is not taken as done: the window stays possibly mapped (-EIO), so the
 * next hide, an END's confirmation included, unmaps it again */
static int ub_drt_show(void *p, int on) {
 struct ub_drt *d = (struct ub_drt *)p;
 const struct ub_dvx_x *x = d->h.x;
 uint32_t e0 = __atomic_load_n(&ub_dvx_x_errors, __ATOMIC_RELAXED);
 if (!d->w.dpy) return -EPIPE;
 if (!!on == d->w.mapped) return 0;
 ub_dvx_win_map(&d->w, x, on);
 if (!on && __atomic_load_n(&ub_dvx_x_errors, __ATOMIC_RELAXED) != e0) { d->w.mapped = 1; return -EIO; }
 if (on && d->w.mapped && x->x_update && x->x_sync) {
  struct { int16_t x, y; uint16_t w, h; } r = {0, 0, 1, 1};
  x->x_update(d->w.dpy, d->w.win, &r, 0);
  if (x->x_flush) x->x_flush(d->w.dpy);
  x->x_sync(d->w.dpy, 0);
 }
 if (!on) d->probing = 0;
 return 0;
}
/* the buffer itself, what it holds of ours cleared (CPU only, no X call) */
static int ub_drt_begin(void *p, const struct ub_rect *dirty, unsigned n, struct ub_surface *out) {
 struct ub_drt *d = (struct ub_drt *)p;
 unsigned i;
 (void)dirty; (void)n;
 if (d->begun) return -EBUSY;
 if (!d->w.buf) return -EPIPE;
 d->began_ms = ub_drt_now(d); d->waited = 0; d->send_n = 0;
 for (i = 0; i < d->drawn_n; i++) { ub_dvx_zero(d->w.buf, UB_DVX_PITCH, d->drawn[i]); d->send_n = ub_dvx_rects_add(d->send, d->send_n, 2 * UB_MAX_RECTS, d->drawn[i]); }
 d->drawn_n = 0;
 out->pixels = d->w.buf; out->stride = UB_DVX_PITCH; out->width = UB_CANVAS_W; out->height = UB_CANVAS_H; out->format = UB_FORMAT_ARGB32;
 d->begun = 1;
 return 0;
}
/* not sent: what the buffer holds now but the screen does not yet show stays pending damage */
static int ub_drt_abort(void *p) {
 struct ub_drt *d = (struct ub_drt *)p;
 if (!d->begun) return -EINVAL;
 d->begun = 0;
 ub_drt_unsent(d);
 return 0;
}
/* A probe updates the pixel at (0,0): invisible unless a rectangle of ours there holds pixels. */
static int ub_drt_covers_origin(const struct ub_drt *d) {
 unsigned i;
 for (i = 0; i < d->drawn_n; i++) if (!d->drawn[i].x && !d->drawn[i].y && d->drawn[i].w && d->drawn[i].h) return 1;
 return 0;
}
/* The compose is over: the begun surface holds new pixels over these rectangles. From here they are the
 * buffer's (pending damage if the commit is not sent) and go with the send. Once per commit. */
static void ub_drt_written(struct ub_drt *d, const struct ub_rect *r, unsigned n) {
 struct ub_drt_kind *k = &d->k[d->kind];
 uint32_t comp;
 unsigned i;
 if (d->waited) return;
 d->waited = 1;
 for (i = 0; i < n && i < UB_MAX_RECTS; i++) {
  struct ub_rect c = r[i];
  if (!ub_dvx_clip(&c)) continue;
  d->drawn_n = ub_dvx_rects_add(d->drawn, d->drawn_n, UB_MAX_RECTS, c);
  d->send_n = ub_dvx_rects_add(d->send, d->send_n, 2 * UB_MAX_RECTS, c);
 }
 d->written_ms = ub_drt_now(d);
 comp = (uint32_t)(d->written_ms - d->began_ms);
 if (comp > UB_DRT_COMPOSE_MAX_MS) comp = UB_DRT_COMPOSE_MAX_MS;
 k->compose_ms16 = k->compose_ms16 - (k->compose_ms16 >> 2) + ((comp * 16u) >> 2);
}
/* The send: updates, XFlush, XSync. -EIO when an X protocol error was counted meanwhile (the commit
 * failed: it teaches nothing). A plan of another grid revision goes out untimed. */
static int ub_drt_submit(void *p, const struct ub_rect *r, unsigned n, int64_t target_frame, int palette_only, uint32_t image_id) {
 struct ub_drt *d = (struct ub_drt *)p;
 const struct ub_dvx_x *x = d->h.x;
 struct ub_drt_kind *k = &d->k[d->kind];
 unsigned i;
 (void)image_id;
 if (!d->begun) return -EINVAL;
 if (palette_only || n > UB_MAX_RECTS) { ub_drt_abort(p); return -EINVAL; }
 ub_drt_written(d, r, n);                         /* no planned-send wait came first: the rectangles now */
 if (target_frame >= 0 && d->locked) {
  struct ub_vsg_view v;
  ub_vsg_view(&v);
  if (v.rev != d->plan_rev) d->locked = 0;
 }
 if (target_frame < 0 || !d->locked) { d->locked = 0; target_frame = -1; }
 d->err0 = __atomic_load_n(&ub_dvx_x_errors, __ATOMIC_RELAXED);
 if (d->drawn_n && !d->w.mapped && x->x_map) { x->x_map(d->w.dpy, d->w.win); d->w.mapped = 1; }
 d->sent_ms = ub_drt_now(d);
 for (i = 0; i < d->send_n && x->x_update; i++) {
  struct { int16_t x, y; uint16_t w, h; } xr;   /* XRectangle, as stock 0x21828 builds it */
  xr.x = (int16_t)d->send[i].x; xr.y = (int16_t)d->send[i].y; xr.w = d->send[i].w; xr.h = d->send[i].h;
  x->x_update(d->w.dpy, d->w.win, &xr, 0);
 }
 if (x->x_flush) x->x_flush(d->w.dpy);
 d->flushed_ms = ub_drt_now(d);
 d->stage = UB_LANDED_ACCEPTED;
 if (d->send_n && x->x_sync) {
  x->x_sync(d->w.dpy, 0);
  d->done_ms = ub_drt_now(d);
  d->stage = UB_LANDED_VISIBLE;
 } else d->done_ms = d->sent_ms;
 d->frame = target_frame;
 d->send_n = 0;
 d->begun = 0;
 if (target_frame < 0) {          /* unlocked: the whole cost, compose included, for the next start */
  uint32_t took = (uint32_t)(d->done_ms - d->began_ms);
  if (took > UB_DRT_LEAD_MAX_MS) took = UB_DRT_LEAD_MAX_MS;
  k->lead_ms16 = k->lead_ms16 - (k->lead_ms16 >> 2) + ((took * 16u) >> 2);
 }
 return __atomic_load_n(&ub_dvx_x_errors, __ATOMIC_RELAXED) != d->err0 ? -EIO : 0;
}
static int ub_drt_landed(void *p, int *stage, int64_t *frame, int64_t *mono_us) {
 struct ub_drt *d = (struct ub_drt *)p;
 *stage = d->stage; *frame = d->frame; *mono_us = d->done_ms * 1000;
 return 0;
}
static const struct ub_present_ops ub_drt_ops = {
 sizeof(struct ub_present_ops), ub_drt_caps, ub_drt_open, ub_drt_close, ub_drt_begin, ub_drt_set_palette,
 ub_drt_submit, ub_drt_landed, ub_drt_show, ub_drt_abort
};

/* -------------------------------------------------------------- the runtime (struct ub_pres_rt) */
/* the confirmation: clear the whole buffer, unmap, XSync, no X error counted meanwhile */
static int ub_drt_confirm_hide(void *p) {
 struct ub_drt *d = (struct ub_drt *)p;
 const struct ub_dvx_x *x = d->h.x;
 uint32_t e0 = __atomic_load_n(&ub_dvx_x_errors, __ATOMIC_RELAXED);
 int unmapped = 0;
 unsigned i;
 if (!d->w.dpy) return UB_PRES_CONFIRMED;          /* nothing of ours on screen */
 if (d->w.buf) ub_dvx_win_clear(&d->w);
 /* the areas of ours go out cleared before the unmap: the server shows a DAVEX window's buffer only as
  * of its last update, so a later map must not bring back what was there */
 for (i = 0; d->w.mapped && i < d->drawn_n && x->x_update; i++) {
  struct { int16_t x, y; uint16_t w, h; } xr;
  xr.x = (int16_t)d->drawn[i].x; xr.y = (int16_t)d->drawn[i].y; xr.w = d->drawn[i].w; xr.h = d->drawn[i].h;
  x->x_update(d->w.dpy, d->w.win, &xr, 0);
 }
 d->drawn_n = 0; d->send_n = 0; d->probing = 0;
 if (d->w.mapped && x->x_unmap) { x->x_unmap(d->w.dpy, d->w.win); unmapped = 1; }
 if (!x->x_sync) return UB_PRES_X_ERROR;            /* nothing can confirm it */
 x->x_sync(d->w.dpy, 0);
 if (__atomic_load_n(&ub_dvx_x_errors, __ATOMIC_RELAXED) == e0) { d->w.mapped = 0; return UB_PRES_CONFIRMED; }
 {
  uint32_t last = __atomic_load_n(&ub_dvx_x_last, __ATOMIC_RELAXED);
  if (unmapped && (last & 0xffu) == UB_DRT_BAD_WINDOW && (last >> 8 & 0xffu) == UB_DRT_REQ_UNMAP) {
   d->w.mapped = 0;                                 /* the window no longer exists on the server */
   return UB_PRES_BAD_WINDOW;
  }
 }
 return UB_PRES_X_ERROR;                            /* still taken as mapped: the retry unmaps again */
}
/* an XSync with no window request; 0 when no new X error was counted */
static int ub_drt_bare_sync(void *p) {
 struct ub_drt *d = (struct ub_drt *)p;
 uint32_t e0 = __atomic_load_n(&ub_dvx_x_errors, __ATOMIC_RELAXED);
 if (!d->w.dpy) return 0;
 if (!d->h.x->x_sync) return -1;
 d->h.x->x_sync(d->w.dpy, 0);
 return __atomic_load_n(&ub_dvx_x_errors, __ATOMIC_RELAXED) == e0 ? 0 : -1;
}
/* after the window was destroyed and its connection closed unconfirmed: the server
 * freed a closed client's windows; a fresh connection's XSync without an error confirms */
static int ub_drt_reconnect(void *p) {
 struct ub_drt *d = (struct ub_drt *)p;
 const struct ub_dvx_x *x = d->h.x;
 uint32_t e0;
 void *dpy;
 int ok;
 if (!x->x_open || !x->x_sync || !x->x_close) return -1;
 if (x->x_handler) x->x_handler((void *)ub_dvx_x_error);
 if (!(dpy = x->x_open(":0.9"))) return -1;
 e0 = __atomic_load_n(&ub_dvx_x_errors, __ATOMIC_RELAXED);
 x->x_sync(dpy, 0);
 ok = __atomic_load_n(&ub_dvx_x_errors, __ATOMIC_RELAXED) == e0;
 x->x_close(dpy);
 return ok ? 0 : -1;
}
/* the plan of a commit of `kind` due at monotonic ms `due`: aimed at a vsync when the grid is locked
 * (the kind's lead before it, the compose estimate before that), else the kind's learnt commit cost
 * before due (*frame -1) */
static void ub_drt_plan(void *p, uint32_t kind, int64_t due, int64_t *wake, int64_t *frame) {
 struct ub_drt *d = (struct ub_drt *)p;
 struct ub_drt_kind *k;
 struct ub_vsg_view v;
 int64_t st = 0, tg = 0;
 int n = 0;
 d->kind = ub_drt_kind_of(kind); k = &d->k[d->kind];
 ub_drt_firmware(d);
 ub_drt_view(k, &v);
 d->locked = !ub_vs_plan(&k->lead, &v, due, &st, &tg, &n);
 d->plan_rev = v.rev;
 if (d->locked) {
  d->plan_ms = st; d->target_ms = tg;
  *frame = n;
  *wake = st - ub_drt_compose_est(k);
 } else {
  d->plan_ms = 0; d->target_ms = 0;
  *frame = -1;
  *wake = due - (int64_t)(k->lead_ms16 >> 4);
 }
 d->wake_ms = *wake;
}
/* the kind's learnt cost of a commit not aimed at a vsync */
static int64_t ub_drt_cost_ms(void *p, uint32_t kind) { return (int64_t)(((struct ub_drt *)p)->k[ub_drt_kind_of(kind)].lead_ms16 >> 4); }
/* What the last submit measured (the PGS source's commit line): target and plan 0 when it was not aimed. */
struct ub_drt_last { int64_t began, written, flushed, done, target, plan, wake; uint32_t lead_us, cost_ms; };
__attribute__((unused)) static void ub_drt_last(const struct ub_drt *d, struct ub_drt_last *out) {
 const struct ub_drt_kind *k = &d->k[d->kind];
 struct ub_vsg_view v;
 ub_vsg_view(&v);
 out->began = d->began_ms; out->written = d->written_ms; out->flushed = d->flushed_ms; out->done = d->done_ms;
 out->target = d->frame >= 0 ? d->target_ms : 0; out->plan = d->frame >= 0 ? d->plan_ms : 0; out->wake = d->wake_ms;
 out->lead_us = v.locked && k->lead.gen == v.gen ? (uint32_t)(ub_vs_lead_ms(&k->lead, &v) * 1000 + 0.5) : 0u;
 out->cost_ms = k->lead_ms16 >> 4;
}
/* the planned send: the compose ends here (the written rectangles recorded); a commit on a plan that still
 * holds waits for its send time */
static void ub_drt_wait_send(void *p, const struct ub_rect *written, unsigned n, int64_t frame) {
 struct ub_drt *d = (struct ub_drt *)p;
 int64_t now;
 if (!d->begun) return;
 ub_drt_written(d, written, n);
 if (frame < 0 || !d->locked) return;
 {
  struct ub_vsg_view v;
  ub_vsg_view(&v);
  if (v.rev != d->plan_rev) return;              /* the grid moved: sent untimed, no vote */
 }
 now = ub_drt_now(d);
 if (d->plan_ms > now && d->h.sleep_ms) d->h.sleep_ms((unsigned)(d->plan_ms - now));
}
/* the landing of the last submit: a commit sent on its plan teaches the kind's lead on that revision; a
 * paced completion teaches the grid; neither when the presenter says the want changed meanwhile */
static void ub_drt_landed_kind(void *p, uint32_t kind, int taught) {
 struct ub_drt *d = (struct ub_drt *)p;
 struct ub_drt_kind *k;
 int64_t sent;
 kind = ub_drt_kind_of(kind); k = &d->k[kind];
 if (!taught || d->stage != UB_LANDED_VISIBLE) return;
 sent = ub_drt_policy[kind].from_flush ? d->flushed_ms : d->sent_ms;
 if (d->frame >= 0) {
  struct ub_vsg_view v;
  ub_drt_view(k, &v);
  if (v.rev == d->plan_rev) (void)ub_vs_landed(&k->lead, &v, d->plan_ms, sent, d->target_ms, d->done_ms, ub_drt_policy[kind].stalls_aside);
 }
 if (d->done_ms - sent >= UB_PGS_VS_PACED) ub_drt_observe(k, d->done_ms);
}
/* A new binding of `kind`: its estimates and probe runs start afresh (its lead stays). */
static void ub_drt_bound(void *p, uint32_t kind) {
 struct ub_drt *d = (struct ub_drt *)p;
 struct ub_drt_kind *k = &d->k[ub_drt_kind_of(kind)];
 d->kind = ub_drt_kind_of(kind);
 k->compose_ms16 = ub_drt_policy[ub_drt_kind_of(kind)].compose16;
 k->lead_ms16 = UB_DRT_LEAD_START_MS * 16;
 k->runs = 0; k->unpaced_runs = 0; k->probe_after = 0;
 d->probing = 0;
}
/* One probe step while the window is mapped and shows nothing (IDLE_TRANSPARENT, before
 * the first content and between contents): learns the grid, then the kind's lead, one invisible 1x1 update per call, never across more than one
 * round trip. The procedure and limits are stage 1's: irregular gaps; three syncs the server did not pace
 * end the grid phase (an output mode switch at title start), and such a run comes back sooner; a run when
 * the grid or the kind's lead still learns, at most UB_PGS_VS_PROBE_RUNS per binding unless the lock was
 * lost. Nothing is sent this close to deadline_ms. Returns the ms until the next step, or -1: no run. */
static int ub_drt_probe(void *p, uint32_t kind, int64_t deadline_ms) {
 static const unsigned char gap[UB_PGS_VS_PROBES] = {0, 29, 7, 21, 3, 35, 11, 17, 5, 25, 13, 2};
 struct ub_drt *d = (struct ub_drt *)p;
 const struct ub_dvx_x *x = d->h.x;
 struct ub_drt_kind *k;
 struct ub_vsg_view v;
 struct { int16_t x, y; uint16_t w, h; } r = {0, 0, 1, 1};
 int64_t now = ub_drt_now(d), sent;
 int next = -1;
 kind = ub_drt_kind_of(kind); k = &d->k[kind];
 if (!d->w.dpy || !d->w.mapped || ub_drt_covers_origin(d) || !x->x_update || !x->x_sync) { d->probing = 0; return -1; }
 ub_drt_firmware(d);
 ub_drt_view(k, &v);
 if (!d->probing) {
  int wants = !v.locked || k->lead.seen < UB_PGS_VS_LEAD_KNOWN;
  if (!wants || !((k->runs < UB_PGS_VS_PROBE_RUNS && (uint64_t)now >= k->probe_after) || ub_vsg_relearn())) return -1;
  if (deadline_ms - now <= (int64_t)UB_PRES_PROBE_QUIET_MS) return -1;   /* not this close to the change */
  d->probing = 1; d->probe_phase = 0; d->probe_i = 0; d->probe_unpaced = 0; d->probe_st = 0; d->probe_at = now;
  k->runs++; k->probe_after = (uint64_t)now + UB_PGS_VS_PROBE_AGAIN_MS;
 }
 if (now < d->probe_at) return (int)(d->probe_at - now);
 if (d->probe_phase == 0) {
  if (v.locked || d->probe_i >= UB_PGS_VS_PROBES || d->probe_unpaced >= 3 || now + 150 >= deadline_ms) { d->probe_phase = 1; d->probe_i = 0; }
  else {
   if (!d->probe_i) ub_vsg_relearn_clear();       /* the first probe answers a pending relearn */
   sent = now;
   x->x_update(d->w.dpy, d->w.win, &r, 0);
   if (x->x_flush) x->x_flush(d->w.dpy);
   x->x_sync(d->w.dpy, 0);
   now = ub_drt_now(d);
   if (now - sent < UB_PGS_VS_PACED) d->probe_unpaced++;
   else ub_drt_observe(k, now);
   d->probe_i++;
   next = d->probe_i < UB_PGS_VS_PROBES ? gap[d->probe_i] : 0;
   if (ub_drt_policy[kind].stage1) {                /* stage 1 decides on the next probe now, before its gap */
    ub_drt_view(k, &v);
    if (v.locked || d->probe_i >= UB_PGS_VS_PROBES || d->probe_unpaced >= 3 || now + 150 >= deadline_ms) { d->probe_phase = 1; d->probe_i = 0; next = -1; }
   }
  }
 }
 if (d->probe_phase == 1 && next < 0) {
  int kk;
  ub_drt_view(k, &v);
  if (!v.locked || k->lead.nland >= 6 || d->probe_i >= UB_PGS_VS_LEAD_PROBES) d->probe_phase = 2;
  else if (!d->probe_st) {                         /* plan one aimed update, sent on a later step */
   if (ub_vs_plan(&k->lead, &v, now + (int64_t)ub_vs_lead_ms(&k->lead, &v) + (int64_t)v.period + 2, &d->probe_st, &d->probe_tg, &kk) ||
       d->probe_tg + 20 > deadline_ms - (int64_t)ub_vs_lead_ms(&k->lead, &v) - (int64_t)v.period - (ub_drt_policy[kind].stage1 ? ub_drt_compose_est(k) : 4)) d->probe_phase = 2;
   else { next = d->probe_st > now ? (int)(d->probe_st - now) : 0; d->probe_rev = v.rev; }
  } else if (v.rev != d->probe_rev) {              /* the grid moved since it was planned: aimed anew */
   d->probe_st = 0; next = 0;
  } else if (now >= d->probe_st) {
   sent = now;
   x->x_update(d->w.dpy, d->w.win, &r, 0);
   if (x->x_flush) x->x_flush(d->w.dpy);
   x->x_sync(d->w.dpy, 0);
   now = ub_drt_now(d);
   if (now - sent < UB_PGS_VS_PACED) { d->probe_unpaced++; d->probe_phase = 2; }
   else {
    struct ub_vsg_view w;
    ub_drt_view(k, &w);
    if (w.rev == d->probe_rev) (void)ub_vs_landed(&k->lead, &w, d->probe_st, sent, d->probe_tg, now, ub_drt_policy[kind].stalls_aside);
    ub_drt_observe(k, now); d->probe_i++; next = 0;
   }
   d->probe_st = 0;
  } else next = (int)(d->probe_st - now);
 }
 if (d->probe_phase == 2) {                         /* the run is over */
  d->probing = 0;
  ub_vsg_view(&v);
  if (d->probe_unpaced >= 3 && !v.locked && ++k->unpaced_runs <= UB_PGS_VS_UNPACED_RUNS) {
   k->runs--;                                      /* not paced yet (a mode switch): soon again, not counted */
   k->probe_after = (uint64_t)ub_drt_now(d) + UB_PGS_VS_UNPACED_AGAIN_MS;
  }
  return -1;
 }
 d->probe_at = ub_drt_now(d) + (next < 0 ? 0 : next);
 return next < 0 ? 0 : next;
}
static void ub_drt_rate_hint(void *p, uint32_t mhz) { (void)p; ub_vsg_set_hint((double)mhz / 1000.0); }
static void ub_drt_health(void *p, struct ub_pres_health *h) {
 struct ub_vsg_view v;
 (void)p;
 ub_vsg_view(&v);
 h->grid_locked = (uint32_t)v.locked; h->grid_gen = v.gen; h->grid_rev = v.rev;
 h->x_errors = __atomic_load_n(&ub_dvx_x_errors, __ATOMIC_RELAXED);
}

/* Binds the runtime to its host; returns what ub_pres_setup takes. Called once, before the presenter
 * runs (the leads persist for the process). */
static const struct ub_pres_rt *ub_drt_init(struct ub_drt *d, const struct ub_drt_host *host) {
 unsigned i;
 memset(d, 0, sizeof *d);
 d->h = *host;
 {struct ub_vsg_host g = {host->log, host->rate_code}; ub_vsg_bind(&g);}
 d->frame = -1;
 for (i = 0; i < UB_SRC_KINDS; i++) { d->k[i].compose_ms16 = ub_drt_policy[i].compose16; d->k[i].lead_ms16 = UB_DRT_LEAD_START_MS * 16; }
 d->rt.ops = &ub_drt_ops; d->rt.p = d;
 d->rt.confirm_hide = ub_drt_confirm_hide; d->rt.bare_sync = ub_drt_bare_sync; d->rt.reconnect = ub_drt_reconnect;
 d->rt.clock = host->clock; d->rt.plan = ub_drt_plan; d->rt.wait_send = ub_drt_wait_send; d->rt.landed = ub_drt_landed_kind;
 d->rt.bound = ub_drt_bound; d->rt.probe = ub_drt_probe; d->rt.rate_hint = ub_drt_rate_hint; d->rt.health = ub_drt_health;
 d->rt.cost_ms = ub_drt_cost_ms;
 d->rt.now_ms = host->now;
 d->rt.log = host->log;
 return &d->rt;
}
#endif
