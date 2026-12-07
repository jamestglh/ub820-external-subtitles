/* The TEXT source of the one presenter: TEXT's presenter-side rules as the
 * source operations the presenter calls (struct ub_source_ops, sub_present.h). The controller (controller.c)
 * binds a TEXT session to the presenter with ub_text_source_ops. The producer, its queue (text_sched.h)
 * and the slots' FREE/BUSY/READY/SHOWN discipline are unchanged; the mechanism (the window, begin and
 * submit, the grid, the leads, the map, probes, visibility) is the presenter's.
 *
 * Execution model. Every operation runs on the presenter thread only, never blocks, takes the engine's
 * control lock (ub_text_ctl.lock) or the preview's lock (ub_text_pv.lock) briefly, one at a time, never
 * across a call back into the presenter, and touches only the consumer side of the slots: READY -> SHOWN
 * -> FREE, READY -> FREE. The state below is the presenter's view of TEXT and has no other writer.
 *
 * The rules, as today:
 *   - one frame per commit: prepare() chooses it and records what the commit stands for (its slot, the
 *     boundary of subtitle time it aims at, its epoch, timed or catch-up, a held clear released by a
 *     stall); the presenter commits the frame of its last prepare(), and still() and shown() concern it;
 *   - prepare(pts): with pts ahead of the clock, the timed commit of the boundary pts; else the catch-up:
 *     what belongs on screen now, a commit sent ahead standing while the clock has not reached it;
 *   - merged clears: a cue's end is not sent on its own when the next cue starts within
 *     UB_TEXT_MERGE_US; the next cue's commit clears it (next_change() names that cue's start);
 *   - the held clear released by a stall: samples stalled (not a pause) past its due: sent at once, and
 *     only while still true at the send (its own epoch, stall, pause and due predicate in still());
 *   - the step-back replan: the clock behind the boundary already committed (paused before it, or a step
 *     back too small to be a seek) asks the producer for a new epoch, and the screen is cleared;
 *   - a timed commit is abandoned when the clock pauses before it goes out; a catch-up is not;
 *   - the room's preview: a picture of the Subtitle Configurator (its plate, bars and subtitle) is a
 *     frame of its own, tagged UB_TAG_PREVIEW, shown whatever the viewer's display intent; while the room
 *     is open no film commit is planned; when it closes the screen is cleared and the film comes back.
 * Tags: 1 + the slot of a cue with pixels; 0 for nothing (a clear, an empty link); UB_TAG_PREVIEW | n for
 * a preview picture (n = 1 + its sequence number's low 7 bits, never the tag on screen). */
#ifndef UB_TEXT_SOURCE_H
#define UB_TEXT_SOURCE_H

#define UB_TEXT_SRC_AHEAD90 (200 * 90)   /* playing: a commit sent this far ahead of the clock stands */

static struct ub_text_src {
 uint32_t session;                /* the bound engine session (ub_text_ctl.gen), 0 none */
 uint32_t epoch;                  /* the epoch the shown state belongs to */
 int shown;                       /* the slot on screen (empty links included), -1 none */
 int shown_content;               /* the screen, or the buffer behind it, holds pixels of ours */
 int32_t shown_tag;               /* the tag of the last commit that landed */
 int64_t shown_for;               /* the boundary that commit aimed at (subtitle time, 90 kHz) */
 struct ub_ts_counts c;
 uint32_t stale;                  /* commits abandoned before they went out */
 uint32_t merged;                 /* clears not sent: the next cue's commit cleared them */
 int64_t merge_to;                /* a clear held for the cue starting here (sub 90 kHz), -1 none */
 int64_t merge_from, merge_due;   /* that clear: its boundary (sub 90 kHz) and due (monotonic ms) */
 int32_t due_min, due_max;
 int due_seen;
 /* the commit of the last prepare() */
 int32_t commit_tag;              /* -1 none */
 int commit_slot, commit_pv;      /* the queue slot (-1 none), the preview buffer (-1: not a preview) */
 struct ub_pv_key commit_key;     /* the preview picture */
 int64_t commit_for, commit_due;  /* its boundary (sub 90 kHz) and due (monotonic ms) */
 uint32_t commit_epoch;
 int commit_timed, commit_content, commit_stall, commit_asked;
 int resend;                      /* the last commit was not sent (abandoned, failed): the frame the screen
                                   * should show is chosen afresh, so draw() and still() concern it; the
                                   * next commit that lands sends the window's pending pixels and ends it */
 uint64_t draw_us;                /* the last draw: render at display (the copy into the window's buffer) */
 uint32_t faults, fault_shows;    /* page faults in the last draw; draws that took any (0x333 is mapped: 0) */
 struct ub_ts_hist display_h, prep_h, cold_h;   /* render at display, preparation, cold preparation (us) */
 uint64_t last_summary;           /* the last periodic summary (monotonic ms) */
} ub_text_src = {.shown = -1, .merge_to = -1, .commit_tag = -1, .commit_slot = -1, .commit_pv = -1};

/* The counters as the summary reads them; published under the lock for the bound
 * session only (a retired session's never overwrite a new one's). */
static void ub_text_src_stats(struct ub_text_stats *out) {
 struct ub_text_stats k;
 k.commits = ub_text_src.c.commits; k.clears = ub_text_src.c.clears; k.merged = ub_text_src.merged; k.late = ub_text_src.c.late;
 k.dropped = ub_text_src.c.dropped; k.discarded = ub_text_src.c.discarded; k.superseded = ub_text_src.c.superseded;
 k.stale = ub_text_src.stale; k.over_budget = ub_text_src.c.over_budget; k.fault_shows = ub_text_src.fault_shows;
 k.display_p50 = ub_ts_hquantile(&ub_text_src.display_h, 500); k.display_p95 = ub_ts_hquantile(&ub_text_src.display_h, 950);
 k.display_max = ub_text_src.display_h.max;
 k.prepare_p50 = ub_ts_hquantile(&ub_text_src.prep_h, 500); k.prepare_max = ub_text_src.prep_h.max; k.cold_max = ub_text_src.cold_h.max;
 k.due_min = ub_text_src.due_min; k.due_max = ub_text_src.due_max;
 *out = k;
}
static void ub_text_src_publish(void) {
 struct ub_text_stats k;
 ub_text_src_stats(&k);
 pthread_mutex_lock(&ub_text_ctl.lock);
 if (ub_text_src.session == ub_text_ctl.gen) ub_text_ctl.stats = k;
 pthread_mutex_unlock(&ub_text_ctl.lock);
}
/* The engine's state as one consistent view, the clock refreshed (ub_text_ctl.lock, briefly). */
struct ub_text_view {
 uint32_t gen, epoch;
 int want, mode, playing, paused, valid;
 int32_t sync_ms;
 int64_t now_sub;
 uint64_t now_ms;
};
static void ub_text_src_view(struct ub_text_view *v) {
 pthread_mutex_lock(&ub_text_ctl.lock);
 ub_text_clk_locked();
 v->now_ms = ub_pgs_ms();
 v->gen = ub_text_ctl.gen; v->epoch = ub_text_ctl.epoch; v->want = ub_text_ctl.want; v->mode = ub_text_ctl.mode;
 v->sync_ms = ub_text_ctl.sync_ms;
 v->now_sub = ub_text_sub_now_locked(v->now_ms);
 v->playing = ub_clk_playing(&ub_text_ctl.clock, v->now_ms);
 v->paused = ub_text_paused_locked();
 v->valid = ub_text_clk_valid_locked();
 pthread_mutex_unlock(&ub_text_ctl.lock);
}
static int ub_text_src_current(const struct ub_text_view *v) {
 return v->want && v->mode == UB_TEXT_OWN && v->gen == ub_text_src.session && ub_text_src.session;
}
static int64_t ub_text_src_due(int64_t sub90, int32_t sync_ms) {
 int64_t due;
 pthread_mutex_lock(&ub_text_ctl.lock);
 due = ub_clk_due_ms(&ub_text_ctl.clock, ub_sync_title90(sub90, sync_ms));
 pthread_mutex_unlock(&ub_text_ctl.lock);
 return due;
}
static void ub_text_src_free_shown(void) {
 if (ub_text_src.shown >= 0 && ub_ts_state(&ub_text_q.slot[ub_text_src.shown]) == UB_TS_SHOWN) ub_ts_set(&ub_text_q.slot[ub_text_src.shown], UB_TS_FREE);
 ub_text_src.shown = -1;
}
/* A new epoch (a seek, a new D or charcode, a replan): nothing planned from the old one is shown. */
static void ub_text_src_epoch(uint32_t epoch) {
 ub_text_src_free_shown();
 ub_text_src.shown_for = 0; ub_text_src.epoch = epoch; ub_text_src.merge_to = -1;
}
/* Records the commit of slot i (-1: nothing) for boundary b and returns its tag. A clear when nothing
 * of ours is on screen needs no commit: only the slots move (as today). */
static int32_t ub_text_src_choose(int i, int64_t b, int64_t due, int timed, int stall, uint32_t epoch, struct ub_rect *dirty, unsigned *n) {
 const struct ub_ts_slot *s = i >= 0 ? &ub_text_q.slot[i] : 0;
 int content = s && s->n;
 unsigned k;
 ub_text_src.commit_slot = i; ub_text_src.commit_pv = -1; ub_text_src.commit_for = b; ub_text_src.commit_due = due;
 ub_text_src.commit_epoch = epoch; ub_text_src.commit_timed = timed; ub_text_src.commit_stall = stall;
 ub_text_src.commit_content = content; ub_text_src.commit_asked = 0;
 ub_text_src.commit_tag = content ? (int32_t)(1 + i) : 0;
 *n = 0;
 if (!content && !ub_text_src.shown_content) {
  if (ub_text_src.shown >= 0 && ub_text_src.shown != i) ub_ts_set(&ub_text_q.slot[ub_text_src.shown], UB_TS_FREE);
  ub_text_src.shown = i; if (s) ub_ts_set(&ub_text_q.slot[i], UB_TS_SHOWN);
  ub_text_src.shown_for = b; ub_text_src.shown_tag = 0;
  return 0;
 }
 for (k = 0; content && k < s->n && k < UB_MAX_RECTS; k++) dirty[(*n)++] = s->rect[k];
 return ub_text_src.commit_tag;
}

/* --------------------------------------------------------------------------- the room's preview */
/* The room while its request is live (ub_text_preview_poll): >= 0 or -1 the tag to return (a new
 * picture, or what is on screen); -2 the room is not open. The film's queue is kept meanwhile. */
static int32_t ub_text_src_room(const struct ub_text_view *v, struct ub_rect *dirty, unsigned *n) {
 int k = -1;
 unsigned i;
 if (!ub_text_preview_poll(v->now_ms, v->epoch)) {
  if (!ub_text_room.active) return -2;
  ub_text_room.active = 0;                       /* closed: cleared, the film's cue comes back */
  memset(&ub_text_room.shown, 0, sizeof ub_text_room.shown);
  ub_text_preview_forget();
  ub_text_src.shown_for = 0;
  ub_text_log("preview: the room closed; back to the film");
  if (ub_text_src.shown_content) return ub_text_src_choose(-1, v->now_sub, (int64_t)v->now_ms, 0, 0, v->epoch, dirty, n);
  return -2;
 }
 if (!ub_text_room.active) { ub_text_room.active = 1; ub_text_log("preview: the room is open"); }
 if (ub_text_src.epoch != v->epoch) ub_text_src_epoch(v->epoch);
 ub_ts_reap(&ub_text_q, v->epoch, v->now_sub, ub_text_src.shown, &ub_text_src.c);
 ub_precision_wake_signal(&ub_text_wake_prod);
 pthread_mutex_lock(&ub_text_pv.lock);
 for (i = 0; i < UB_PV_SLOTS && k < 0; i++)
  if (ub_text_pv.slot[i].state == UB_PV_S_READY && ub_text_pv.have && ub_pv_same(&ub_text_pv.slot[i].key, &ub_text_pv.want) &&
      !ub_pv_same(&ub_text_pv.slot[i].key, &ub_text_room.shown)) k = (int)i;
 if (k >= 0) {
  const struct ub_pv_slot *sl = &ub_text_pv.slot[k];
  int32_t tag = (int32_t)UB_TAG_PREVIEW | (int32_t)(1u + (sl->key.seq & 127u));   /* no division helper in the payload */
  if (tag == ub_text_src.shown_tag) tag = (int32_t)UB_TAG_PREVIEW | (int32_t)(1u + ((sl->key.seq + 1u) & 127u));
  ub_text_src.commit_pv = k; ub_text_src.commit_key = sl->key; ub_text_src.commit_slot = -1;
  ub_text_src.commit_content = 1; ub_text_src.commit_timed = 0; ub_text_src.commit_stall = 0; ub_text_src.commit_asked = 0;
  ub_text_src.commit_epoch = v->epoch; ub_text_src.commit_tag = tag;
  if (sl->plate != UB_PV_FILM) { dirty[0] = (struct ub_rect){0, 0, UB_CANVAS_W, UB_CANVAS_H}; *n = 1; }
  else for (*n = 0; *n < sl->rn; (*n)++) dirty[*n] = sl->rect[*n];
  pthread_mutex_unlock(&ub_text_pv.lock);
  return tag;
 }
 pthread_mutex_unlock(&ub_text_pv.lock);
 /* nothing new: what is on screen stays. After a commit that was not sent the window holds other pixels
  * than the screen shows, and the picture on screen cannot be drawn again (consumed when it landed): not
  * ready (-1) until the wanted picture is, whose publication wakes the presenter. Naming the tag on screen
  * would have the presenter commit a frame draw() refuses, at once again, until then. */
 return ub_text_src.resend ? -1 : ub_text_src.shown_tag;
}

/* ----------------------------------------------------------------------------- the operations */
static int ub_text_src_prepare(void *ctx, int64_t pts90, struct ub_rect *dirty, unsigned *n) {
 struct ub_text_view v;
 int64_t t, b, sub;
 int want;
 int32_t tag;
 (void)ctx;
 *n = 0;
 ub_text_src.commit_tag = -1; ub_text_src.commit_pv = -1;
 ub_text_src_view(&v);
 if (!ub_text_src_current(&v)) return -1;         /* the session ended or moved on: the presenter's END or switch clears */
 if ((tag = ub_text_src_room(&v, dirty, n)) != -2) return tag;   /* the room needs no film clock */
 /* no clock: nothing of the film (the presenter clears). The presenter's own clock (INT64_MIN: it has none
  * for the binding's playback) decides as well as TEXT's: the two can differ while an old binding is still
  * attached during an Open's probe, and the film path must never see INT64_MIN */
 if (pts90 == INT64_MIN || !v.valid) return -1;
 if (ub_text_src.epoch != v.epoch) {             /* a seek, a sync or charcode change: clear now */
  ub_text_src_epoch(v.epoch);
  if (ub_text_src.shown_content) return ub_text_src_choose(-1, v.now_sub, (int64_t)v.now_ms, 0, 0, v.epoch, dirty, n);
 }
 /* the clock behind the boundary last committed for: committed ahead and then paused before it, or a
  * step back too small to count as a seek; the queue only goes forward, so the present is planned
  * afresh */
 if ((v.playing || v.paused) && ub_text_src.shown_for > v.now_sub + (v.paused ? 0 : UB_TEXT_SRC_AHEAD90) && ub_text_src.shown_for > 0) {
  ub_text_replan(v.epoch, v.paused ? "paused before the boundary already committed" : "the clock stepped back behind the cue on screen");
  ub_text_src_view(&v);
  if (ub_text_src.epoch != v.epoch) {
   ub_text_src_epoch(v.epoch);
   if (ub_text_src.shown_content) return ub_text_src_choose(-1, v.now_sub, (int64_t)v.now_ms, 0, 0, v.epoch, dirty, n);
  }
  return -1;
 }
 ub_ts_reap(&ub_text_q, v.epoch, v.now_sub, ub_text_src.shown, &ub_text_src.c);
 ub_precision_wake_signal(&ub_text_wake_prod);
 /* a clear held for the next cue whose due passed while the samples stalled (not a pause): sent now,
  * as if it had not been held; its boundary becomes the committed one, so the stale clock stepping back
  * to its last stamp does not bring the old cue back */
 if (ub_text_src.merge_to >= 0 && ub_text_src.shown_content && !v.playing && !v.paused && (int64_t)v.now_ms >= ub_text_src.merge_due) {
  int64_t from = ub_text_src.merge_from;
  return ub_text_src_choose(ub_ts_pick(&ub_text_q, v.epoch, from), from, ub_text_src.merge_due, 0, 1, v.epoch, dirty, n);
 }
 /* the timed commit of a boundary ahead of the clock */
 sub = ub_sync_sub90(pts90, v.sync_ms);
 if (sub > v.now_sub && v.playing) {
  int i = ub_ts_pick(&ub_text_q, v.epoch, sub);
  return ub_text_src_choose(i, sub, ub_text_src_due(sub, v.sync_ms), 1, 0, v.epoch, dirty, n);
 }
 /* the catch-up: what belongs on screen now (playing: or at the boundary already committed for) */
 t = !v.paused && ub_text_src.shown_for > v.now_sub ? ub_text_src.shown_for : v.now_sub;
 want = ub_ts_pick(&ub_text_q, v.epoch, t);
 /* the clock past a merged clear but not yet at the next cue's commit: the cue on screen stays */
 if (want != ub_text_src.shown && v.playing && ub_text_src.shown_content && ub_text_src.shown >= 0 &&
     (b = ub_text_merge_to(v.epoch, want, ub_text_q.slot[ub_text_src.shown].link.end, t)) >= 0) {
  if (ub_text_src.merge_to != b) {               /* not planned before: its due is past now */
   ub_text_src.merge_from = ub_text_q.slot[ub_text_src.shown].link.end; ub_text_src.merge_due = (int64_t)v.now_ms;
  }
  ub_text_src.merge_to = b;
  want = ub_text_src.shown;
 }
 if (want != ub_text_src.shown && (want >= 0 || ub_text_src.shown_content || ub_text_src.shown >= 0))
  return ub_text_src_choose(want, t, ub_text_src_due(want >= 0 ? ub_text_q.slot[want].planned : t, v.sync_ms), 0, 0, v.epoch, dirty, n);
 /* no change; after a commit that was not sent the window holds other pixels than the screen shows: the
  * frame of now is chosen again (its own slot and rectangles, the pending ones cleared with it) */
 if (ub_text_src.resend) { ub_text_src.resend = 0; return ub_text_src_choose(ub_text_src.shown, t, (int64_t)v.now_ms, 0, 0, v.epoch, dirty, n); }
 return ub_text_src.shown_tag;
}
/* The next change, as media time: the shown cue's end or the next cue's start; a clear merged into the
 * next cue names that cue's start. Only while playing, and not while the room's preview is up. */
static int ub_text_src_next_change(void *ctx, int64_t after, int64_t *pts90) {
 struct ub_text_view v;
 int64_t t, b;
 (void)ctx; (void)after;
 ub_text_src_view(&v);
 if (!ub_text_src_current(&v) || ub_text_room.active || !v.playing || ub_text_src.epoch != v.epoch) return -1;
 t = !v.paused && ub_text_src.shown_for > v.now_sub ? ub_text_src.shown_for : v.now_sub;
 b = ub_ts_next_boundary(&ub_text_q, v.epoch, ub_text_src.shown, t);
 if (b != UB_TS_FOREVER && ub_text_src.shown_content) {
  int64_t b2 = ub_text_merge_to(v.epoch, ub_ts_pick(&ub_text_q, v.epoch, b), b, b);
  if (b2 >= 0) {                                 /* the next cue's commit clears it */
   ub_text_src.merge_due = ub_text_src_due(b, v.sync_ms);
   ub_text_src.merge_to = b2; ub_text_src.merge_from = b;
   b = b2;
  }
 }
 if (b == UB_TS_FOREVER) return -1;
 *pts90 = ub_sync_title90(b, v.sync_ms);
 return 0;
}
static int ub_text_src_draw(void *ctx, const struct ub_present_caps *caps, struct ub_surface *surf, struct ub_rect *out, unsigned *n) {
 uint64_t t0 = ub_text_us();
 unsigned long flt0 = ub_text_minflt();
 int i = ub_text_src.commit_slot;
 (void)ctx; (void)caps;
 *n = 0;
 if (ub_text_src.commit_tag < 0) return -1;      /* no frame chosen by the last prepare(): nothing of an older choice */
 if (ub_text_src.commit_pv >= 0) {               /* the preview picture: pinned while it is read */
  struct ub_pv_slot *sl = &ub_text_pv.slot[ub_text_src.commit_pv];
  int ok;
  pthread_mutex_lock(&ub_text_pv.lock);
  ok = sl->state == UB_PV_S_READY && ub_pv_same(&sl->key, &ub_text_src.commit_key);
  if (ok) sl->state = UB_PV_S_READING;
  pthread_mutex_unlock(&ub_text_pv.lock);
  if (!ok) return -1;                            /* replaced by a newer picture meanwhile */
  *n = ub_text_preview_paint(sl, surf, out);
 } else {
  const struct ub_ts_slot *s;
  uint32_t st;
  unsigned k;
  if (i < 0) return -1;
  s = &ub_text_q.slot[i]; st = ub_ts_state(s);
  if ((st != UB_TS_READY && st != UB_TS_SHOWN) || s->epoch != ub_text_src.commit_epoch) return -1;
  ub_text_slot_copy(i, surf);
  for (k = 0; k < s->n && k < UB_MAX_RECTS; k++) out[(*n)++] = s->rect[k];
 }
 ub_text_src.draw_us = ub_text_us() - t0;
 ub_text_src.faults = (uint32_t)(ub_text_minflt() - flt0);
 return 0;
}
/* Right before the send: the commit is still wanted by TEXT's rules (a check: no lock held after it). */
static int ub_text_src_still(void *ctx, int32_t tag) {
 int ok;
 (void)ctx; (void)tag;
#ifdef UB_HOST_TEST
 if (ub_text_submit_hook) ub_text_submit_hook();
#endif
 ub_text_src.commit_asked = 1;
 pthread_mutex_lock(&ub_text_ctl.lock);
 ub_text_clk_locked();
 ok = ub_text_ctl.want && ub_text_ctl.gen == ub_text_src.session && ub_text_ctl.mode == UB_TEXT_OWN;
 /* a picture only for its epoch, and not paused if timed; a clear always (Off and a seek end in one);
  * the room's preview always */
 if (ok && ub_text_src.commit_pv < 0 && ub_text_src.commit_content)
  ok = ub_text_ctl.epoch == ub_text_src.commit_epoch && (!ub_text_src.commit_timed || !ub_text_paused_locked());
 /* a held clear released by a stall goes out only while that is still true: same epoch, still stalled,
  * not paused, past its due (a pause since then keeps the cue) */
 if (ok && ub_text_src.commit_stall) {
  uint64_t now = ub_pgs_ms();
  ok = ub_text_ctl.epoch == ub_text_src.commit_epoch && !ub_clk_playing(&ub_text_ctl.clock, now) && !ub_text_paused_locked() &&
       (int64_t)now >= ub_text_src.commit_due;
 }
 pthread_mutex_unlock(&ub_text_ctl.lock);
 return ok;
}
/* the preview picture: consumed (drawn, or not drawable), or kept READY when its commit was not sent (it
 * is chosen again under a new tag) */
static void ub_text_src_pv_done(int keep) {
 if (ub_text_src.commit_pv < 0) return;
 pthread_mutex_lock(&ub_text_pv.lock);
 if (ub_text_pv.slot[ub_text_src.commit_pv].state == UB_PV_S_READING) ub_text_pv.slot[ub_text_src.commit_pv].state = keep ? UB_PV_S_READY : UB_PV_S_FREE;
 pthread_mutex_unlock(&ub_text_pv.lock);
}
/* A landed commit: the slots move, the statistics and the log line. */
static void ub_text_src_landed(int32_t tag, int64_t landed_ms) {
 int i = ub_text_src.commit_slot;
 const struct ub_ts_slot *s = i >= 0 ? &ub_text_q.slot[i] : 0;
 unsigned n = ub_text_src.commit_content && s ? s->n : 0;
 int32_t shown_due = (int32_t)(landed_ms - ub_text_src.commit_due);
 int playing, late;
 ub_text_src.resend = 0;                         /* the commit sent the window's pending pixels with it */
 if (ub_text_src.commit_pv >= 0) {               /* the room's picture; the film's cue waits */
  const struct ub_pv_slot *sl = &ub_text_pv.slot[ub_text_src.commit_pv];
  int told = 0;
  /* the picture drawn, for the controller's ROOM_SHOWN: only while its request is still the room's (a stopped or
   * replaced request's late landing tells nothing) */
  pthread_mutex_lock(&ub_text_room_in.lock);
  if (ub_text_room_in.live && ub_text_room_in.req == ub_text_src.commit_key.req) {
   ub_text_room_in.shown_count++; ub_text_room_in.shown_req = ub_text_src.commit_key.req; ub_text_room_in.shown_owner = ub_text_src.commit_key.owner;
   ub_text_room_in.shown_seq = ub_text_src.commit_key.seq; ub_text_room_in.shown_us = sl->prep_us + (uint32_t)ub_text_src.draw_us;
   told = 1;
  }
  pthread_mutex_unlock(&ub_text_room_in.lock);
  if (told) ub_text_post();
  ub_text_log("preview %u: plate %s, %u regions, subtitle %u us, drawn %u us", ub_text_src.commit_key.seq, ub_text_plates[sl->plate], sl->rn,
              sl->prep_us, (uint32_t)ub_text_src.draw_us);
  ub_text_room.shown = ub_text_src.commit_key;
  ub_text_src_pv_done(0);
  if (ub_text_src.shown >= 0) { ub_ts_set(&ub_text_q.slot[ub_text_src.shown], UB_TS_READY); ub_text_src.shown = -1; }
  ub_text_src.shown_content = 1; ub_text_src.shown_for = 0; ub_text_src.shown_tag = tag;
  return;
 }
 if (ub_text_src.shown >= 0 && ub_text_src.shown != i) ub_ts_set(&ub_text_q.slot[ub_text_src.shown], UB_TS_FREE);
 ub_text_src.shown = i; ub_text_src.shown_content = n != 0; ub_text_src.shown_for = ub_text_src.commit_for; ub_text_src.shown_tag = tag;
 if (s) ub_ts_set(&ub_text_q.slot[i], UB_TS_SHOWN);
 pthread_mutex_lock(&ub_text_ctl.lock);
 playing = ub_clk_playing(&ub_text_ctl.clock, ub_pgs_ms());
 pthread_mutex_unlock(&ub_text_ctl.lock);
 /* late: a timed commit shown more than a 24p frame after due while playing, or a catch-up of a link
  * that became ready that late; a cold first cue after a start or seek is the one exception */
 late = playing && n && !s->cold &&
        (ub_text_src.commit_timed ? shown_due > UB_TEXT_LATE_MS : ub_text_us_ms((int64_t)s->ready_us) > ub_text_src.commit_due + UB_TEXT_LATE_MS);
 if (n) ub_text_src.c.commits++; else ub_text_src.c.clears++;
 if (n && ub_text_src.merge_to >= 0 && s->link.start == ub_text_src.merge_to) ub_text_src.merged++;   /* that cue, not a restyle */
 if (!n || s->link.start >= ub_text_src.merge_to) ub_text_src.merge_to = -1;
 if (late) ub_text_src.c.late++;
 if (playing && ub_text_src.commit_timed) {
  if (!ub_text_src.due_seen) { ub_text_src.due_min = ub_text_src.due_max = shown_due; ub_text_src.due_seen = 1; }
  if (shown_due < ub_text_src.due_min) ub_text_src.due_min = shown_due;
  if (shown_due > ub_text_src.due_max) ub_text_src.due_max = shown_due;
 }
 {   /* render at display (the draw of a picture; a clear draws nothing), preparation, the budget, faults */
  uint32_t du = (uint32_t)ub_text_src.draw_us;
  if (n) ub_ts_hadd(&ub_text_src.display_h, du);
  if (n && du > UB_TS_BUDGET_US && !s->cold) ub_text_src.c.over_budget++;
  if (s && n) { if (s->cold || s->misses) ub_ts_hadd(&ub_text_src.cold_h, s->prep_us); else ub_ts_hadd(&ub_text_src.prep_h, s->prep_us); }
  if (n && ub_text_src.faults) ub_text_src.fault_shows++;
 }
 ub_text_log("%s %lld%s: %u regions, due %lld, shown %+d ms (drawn in %u us), ready %+lld ms before due, prepared in %u us%s",
             n ? "show" : "clear", (long long)ub_text_src.commit_for, ub_text_src.commit_timed ? "" : " (catch-up)", n,
             (long long)ub_text_src.commit_due, shown_due, n ? (uint32_t)ub_text_src.draw_us : 0u,
             n ? (long long)(ub_text_src.commit_due - ub_text_us_ms((int64_t)s->ready_us)) : 0ll, s ? s->prep_us : 0u, s && n && s->cold ? " (cold)" : "");
 if (ub_text_src.commit_stall) ub_text_log("clock stalled after a clear held for the next cue: sent");
 ub_text_src_publish();
 if ((uint64_t)landed_ms - ub_text_src.last_summary >= UB_TEXT_SUMMARY_MS) { ub_text_src.last_summary = (uint64_t)landed_ms; ub_text_summary("periodic", 0); }
}
static void ub_text_src_shown(void *ctx, int32_t tag, int result, int64_t landed_ms) {
 (void)ctx;
 if (tag != ub_text_src.commit_tag || !ub_text_src.commit_asked) {
  /* no commit of ours: the frame on screen retired (the viewer's Off: On shows it again at once), or a
   * frame the presenter did not show while hidden (kept READY until its time passes) */
  if (result == UB_SHOWN_ABANDONED && tag == ub_text_src.shown_tag && tag > 0) {
   if (ub_text_src.shown >= 0) { ub_ts_set(&ub_text_q.slot[ub_text_src.shown], UB_TS_READY); ub_text_src.shown = -1; }
   ub_text_src.shown_content = 0; ub_text_src.shown_for = 0; ub_text_src.shown_tag = 0;
  }
  /* a commit that failed before its authorisation (its draw): the window holds what the screen may not
   * show, so the frame of now is chosen again */
  if (result == UB_SHOWN_FAILED) { ub_text_src.shown_content = 1; ub_text_src.resend = 1; }
  if (ub_text_src.commit_pv >= 0 && result != UB_SHOWN_LANDED) ub_text_src_pv_done(1);
  ub_text_src.commit_tag = -1; ub_text_src.commit_pv = -1;
  return;
 }
 if (result == UB_SHOWN_LANDED) ub_text_src_landed(tag, landed_ms);
 else {
  /* not sent (a seek, Off, a pause, a session gone at the authorisation) or refused by the backend:
   * the buffer may hold unsent pixels, so the next clear must go through */
  ub_text_src.shown_content = 1; ub_text_src.resend = 1;
  if (result == UB_SHOWN_ABANDONED) ub_text_src.stale++;
  if (ub_text_src.commit_pv >= 0) ub_text_src_pv_done(1);
  if (ub_text_src.commit_stall) {               /* a pause (or a seek) came first: the old cue is shown again */
   ub_text_log("clock stalled after a clear held for the next cue: not sent (paused or moved meanwhile)");
   ub_text_src.shown = -1;
   ub_text_src.merge_to = -1;                   /* disarmed: the clock after the pause plans it again */
  } else ub_text_log("commit for %lld %s before it went out (seek, Off or pause)", (long long)ub_text_src.commit_for,
                     result == UB_SHOWN_ABANDONED ? "abandoned" : "failed");
 }
 ub_text_src.commit_tag = -1; ub_text_src.commit_asked = 0; ub_text_src.commit_pv = -1;
}
/* Every READY or SHOWN slot of a session not newer than `session` (wrap-safe) goes FREE. */
static void ub_text_src_free_sessions(uint32_t session) {
 unsigned i;
 for (i = 0; i < UB_TS_SLOTS; i++) {
  struct ub_ts_slot *s = &ub_text_q.slot[i];
  uint32_t st = ub_ts_state(s);
  if ((st == UB_TS_READY || st == UB_TS_SHOWN) && !ub_ts_older(session, s->session)) ub_ts_set(s, UB_TS_FREE);
 }
}
/* The presenter binds engine session `session`: the presenter-side state starts afresh; slots of older
 * sessions and older epochs go (a newer one's, published before this, stays). */
static void ub_text_src_bind(void *ctx, uint32_t session) {
 struct ub_ts_counts gone;
 uint32_t epoch;
 (void)ctx;
 pthread_mutex_lock(&ub_text_ctl.lock);
 epoch = ub_text_ctl.epoch;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 memset(&gone, 0, sizeof gone);
 ub_text_src_free_sessions(session - 1u);
 ub_ts_reap(&ub_text_q, epoch, INT64_MIN, -1, &gone);
 memset(&ub_text_src, 0, sizeof ub_text_src);
 ub_text_src.session = session; ub_text_src.epoch = epoch; ub_text_src.last_summary = ub_pgs_ms();
 ub_text_src.shown = -1; ub_text_src.merge_to = -1; ub_text_src.commit_tag = -1; ub_text_src.commit_slot = -1; ub_text_src.commit_pv = -1;
 ub_text_room.active = 0; memset(&ub_text_room.shown, 0, sizeof ub_text_room.shown);   /* no preview survives its session */
 ub_text_preview_forget();
 ub_text_src_publish();                          /* a new session's counters start at 0 */
 ub_precision_wake_signal(&ub_text_wake_prod);
}
/* The presenter retires the bound session k: every READY or SHOWN slot of a session <= k goes FREE, its
 * later epochs (a seek the presenter has not seen yet) included; a newer session's stay, for the next
 * binding. No preview survives it. */
static void ub_text_src_release(void *ctx) {
 (void)ctx;
 if (ub_text_src.commit_pv >= 0) ub_text_src_pv_done(0);
 if (ub_text_src.session) ub_text_src_free_sessions(ub_text_src.session);
 if (ub_text_src.session) { struct ub_text_stats k; ub_text_src_stats(&k); ub_text_src_publish(); ub_text_summary("session end", &k); }
 ub_text_src.session = 0; ub_text_src.shown = -1; ub_text_src.shown_content = 0; ub_text_src.shown_tag = 0; ub_text_src.shown_for = 0;
 ub_text_src.merge_to = -1; ub_text_src.commit_tag = -1; ub_text_src.commit_slot = -1; ub_text_src.commit_pv = -1;
 ub_text_room.active = 0; memset(&ub_text_room.shown, 0, sizeof ub_text_room.shown);
 ub_text_preview_forget();
 ub_precision_wake_signal(&ub_text_wake_prod);
}
/* the clock thread's snapshot moved to another position: the seek check runs, the producer starts on it */
static void ub_text_src_on_seek(void *ctx, int64_t pts90) { (void)ctx; (void)pts90; ub_text_clock_moved(); }
__attribute__((unused)) static const struct ub_source_ops ub_text_source_ops = {
 sizeof(struct ub_source_ops), ub_text_src_next_change, ub_text_src_prepare, ub_text_src_draw, ub_text_src_on_seek, 0, 0,
 ub_text_src_bind, ub_text_src_still, ub_text_src_shown, ub_text_src_release, 0
};
#endif
