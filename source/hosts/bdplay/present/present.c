/* The one presenter of apl_meda_bdplay with Helper (header present.h). Stock
 * firmware draws its own ESL subtitles on UCDD 0x333; with Helper the ESL originals are never called, and
 * this presenter is the only code that opens, maps and draws the DAVEX window there.
 *
 * Execution and re-entrancy model
 * -------------------------------
 * Threads.
 *   - The presenter thread (ub_pres_start, nice -10) is the only caller of the backend (struct ub_pres_rt:
 *     Xlib, DAVEX, UCDD 0x333), the only writer of the vsync grid's observations and of every lead, and the
 *     only caller of the bound source's ub_source_ops. Nothing else in apl_meda_bdplay opens, maps or draws
 *     the window: the PGS decode thread and TEXT's producer only prepare frames.
 *   - Writers (the controller: ub_pres_attach, ub_pres_detach, ub_pres_visible; the lifecycle hooks:
 *     ub_pres_end) take pres_q_lock, change the want register, signal the presenter's command eventfd and
 *     return. They never wait for the presenter.
 *   - Wakers (the clock thread on a new snapshot or a PGS sample, the sources' producers on a published
 *     frame, any setter of D or the level) call ub_pres_wake: the command eventfd, nothing else.
 *   - One waiter (the stock main thread in Close and SessionEnd) waits in ub_pres_wait on its own eventfd
 *     with an absolute deadline.
 * Locks. pres_q_lock is a leaf mutex held only for RAM work. The presenter holds no lock of its own across
 *   a backend call or a source operation: ub_pres_locks_held() counts the presenter thread's holds and
 *   the host tests' fakes assert it is 0 inside every backend call. A source operation may take its own
 *   engine's control lock, briefly; pres_q_lock is never held then.
 * Re-entrancy. The presenter calls into the source and into the host runtime from its own loop only.
 *   Allowed inside those calls: the source's engine lock, the clock and output snapshots, a wake of the
 *   source's producer, ub_pres_health (a read). Refused: ub_pres_attach, ub_pres_detach, ub_pres_visible and
 *   ub_pres_end from inside a source operation on the presenter thread (they return 0 and are counted in
 *   ub_pres_reentries()), so the presenter's state never changes under its own feet.
 * Blocking. The presenter thread blocks in poll() on its command eventfd (the one wake: a source's publication,
 *   a writer's command, the controller's hand-over of the room's preview), in the backend's X round trips,
 *   and in the planned-send wait of one commit (rt->wait_send, a few ms: it wakes the compose estimate
 *   before the send time); the authorisation follows the wait, so nothing that arrives during it is lost.
 * Progress. Every X round trip ends the step ("go back to 1"): no bind, visibility change or commit
 *   acts on a want copied before a round trip. An END is sticky and satisfied only by a confirmed
 *   quiescence (clear, unmap, XSync without an X error); ordinary convergence (done_seq) never stands in
 *   for it. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>
#include "platform/os/precision_wake.h"
#include "platform/os/payload_thread.h"
/* bdplay's own interface: nothing of it is exported from the payload */
#pragma GCC visibility push(hidden)
#include "hosts/bdplay/present/present.h"
#include "hosts/bdplay/present/present_rt.h"
#pragma GCC visibility pop

static int seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
/* a waiter's fault (0 none) that a confirmation of END n clears: armed for n or an earlier END */
static int covers(uint32_t fault, uint32_t n) { return fault && !seq_lt(n, fault); }
#define UB_PRES_NO_PTS INT64_MIN
#define UB_PRES_TAG_UNKNOWN (-1)   /* the next frame the source names is committed, whatever it is */

/* ---- shared: the want register, the END record and the published health (pres_q_lock) ---- */
static struct {
 pthread_mutex_t q;
 uint32_t cmd_seq;
 uint32_t play_gen, bind_id;
 struct ub_pres_source src;
 uint32_t visible;
 uint32_t shown_seq;                /* section 28: presenting started (+1 per edge) ... */
 uint64_t shown_at;                 /* ... at this monotonic ms, as its writer saw it */
 uint32_t end_seq, end_gen, end_done_seq, fault_seq;
 int32_t end_result;
 uint64_t end_at;                   /* when the newest END was asked (monotonic ms; its log line) */
 uint32_t done_seq;
 int started;                       /* presenter_started: the cold rule of ub_pres_end */
 int inflight;                      /* an authorized commit is between its first X call and XSync */
 uint32_t inflight_seq;
 uint32_t reentries;
 struct ub_pres_health pub;         /* the presenter's own fields, published at the end of each step */
} Q = {.q = PTHREAD_MUTEX_INITIALIZER};
static struct ub_precision_wake cmd_wake = {-1, 0}, wait_wake = {-1, 0};

/* ---- the presenter thread's own state (no lock) ---- */
static struct {
 const struct ub_pres_rt *rt;
 pthread_t tid;
 int have_tid, in_source;
 unsigned held;
 /* the binding */
 uint32_t play_gen, bind_id;
 struct ub_pres_source src;
 uint32_t failed_bind;              /* T3: the window's open failed for this bind_id (0 none) */
 uint32_t attach;                   /* enum ub_pres_attach for the binding */
 /* the window */
 int window_open, mapped;
 uint32_t window_play_gen;
 struct ub_present_caps caps;
 uint32_t vis;                      /* enum ub_pres_vis */
 int32_t shown_tag;                 /* what the window shows: 0 nothing, UB_PRES_TAG_UNKNOWN after a commit
                                     * not sent or failed (the buffer holds what the screen does not show) */
 int preview_up;                    /* the room's preview picture is on screen (section 8's exception): set
                                     * when one lands, cleared when anything else lands, at a clear, a hide
                                     * or a release; a commit not sent leaves it (the screen did not change) */
 int64_t ahead_pts;                 /* the media time a timed commit was prepared for, sent ahead of it: the
                                     * catch-up never undoes it (INT64_MIN none) */
 uint64_t idle_since, unbound_since;
 uint64_t unmap_at;                 /* stage 1: unmapped at this ms, nothing shown or due meanwhile (0 none) */
 /* quiescence */
 int quiescing, last_bad_window, closed_unconfirmed;
 unsigned fails;
 uint64_t retry_at;
 /* the step */
 uint32_t copied_seq;
 uint32_t shown_seen;               /* section 28: the last Q.shown_seq copied */
 int reacq;                         /* section 28: presenting started at reacq_since, the clock not yet current
                                     * (2: a frame was held, logged) */
 uint64_t reacq_since;
 struct ub_clock_snap clk;
 uint32_t clk_gen, hint_mhz;
 uint32_t commits, clears, abandoned;
} P;

/* the presenter's own log line (presenter thread; the host's log takes its own lock, no presenter lock held) */
#define PLOG(...) do { if (P.rt && P.rt->log) P.rt->log(__VA_ARGS__); } while (0)
static const char *kind_name(uint32_t k) { return k == UB_SRC_TEXT ? "TEXT" : k == UB_SRC_PGS ? "PGS" : "none"; }

/* the presenter thread's identity: written once (tid, then have_tid with release), read by any thread */
static int on_presenter(void) { return __atomic_load_n(&P.have_tid, __ATOMIC_ACQUIRE) && pthread_equal(pthread_self(), P.tid); }
static void become_presenter(void) { P.tid = pthread_self(); __atomic_store_n(&P.have_tid, 1, __ATOMIC_RELEASE); }
static void q_lock(void) { pthread_mutex_lock(&Q.q); if (on_presenter()) P.held++; }
static void q_unlock(void) { if (on_presenter()) P.held--; pthread_mutex_unlock(&Q.q); }
unsigned ub_pres_locks_held(void) { return P.held; }
uint32_t ub_pres_reentries(void) { uint32_t n; pthread_mutex_lock(&Q.q); n = Q.reentries; pthread_mutex_unlock(&Q.q); return n; }
/* a writer called from inside a source operation on the presenter thread: refused */
static int reentry(void) {
 if (!on_presenter() || !P.in_source) return 0;
 pthread_mutex_lock(&Q.q); Q.reentries++; pthread_mutex_unlock(&Q.q);
 return 1;
}
static uint32_t next_seq(void) { if (!++Q.cmd_seq) Q.cmd_seq = 1; return Q.cmd_seq; }
static uint64_t now_ms(void);
/* section 28: the binding became visible, or another binding came while visible (under pres_q_lock; the
 * time read as ub_pres_end reads its own: a started presenter has its runtime; 0 before, nothing waits) */
static void shown_edge(void) { Q.shown_seq++; Q.shown_at = Q.started ? now_ms() : 0; }

/* ---------------------------------------------------------------- writers */
uint32_t ub_pres_attach(uint32_t play_gen, uint32_t bind_id, const struct ub_pres_source *src) {
 uint32_t seq = 0;
 if (!src || src->size < sizeof *src || !src->ops || !bind_id || !play_gen || reentry()) return 0;
 pthread_mutex_lock(&Q.q);
 if (seq_lt(Q.end_gen, play_gen) && !seq_lt(play_gen, Q.play_gen)) {
  if (play_gen != Q.play_gen) Q.visible = 0;     /* a new playback starts hidden until the intent comes */
  if (Q.visible && bind_id != Q.bind_id) shown_edge();
  Q.play_gen = play_gen; Q.bind_id = bind_id; Q.src = *src;
  seq = next_seq();
 }
 pthread_mutex_unlock(&Q.q);
 if (seq) ub_precision_wake_signal(&cmd_wake);
 return seq;
}
uint32_t ub_pres_detach(uint32_t play_gen, uint32_t bind_id) {
 uint32_t seq = 0;
 if (!bind_id || reentry()) return 0;
 pthread_mutex_lock(&Q.q);
 if (Q.play_gen == play_gen && Q.bind_id == bind_id) { Q.bind_id = 0; memset(&Q.src, 0, sizeof Q.src); seq = next_seq(); }
 pthread_mutex_unlock(&Q.q);
 if (seq) ub_precision_wake_signal(&cmd_wake);
 return seq;
}
uint32_t ub_pres_visible(uint32_t play_gen, int on) {
 uint32_t seq = 0;
 if (reentry()) return 0;
 pthread_mutex_lock(&Q.q);
 if (Q.play_gen == play_gen && seq_lt(Q.end_gen, play_gen)) {
  if (on && !Q.visible && Q.bind_id) shown_edge();
  Q.visible = on != 0; seq = next_seq();
 }
 pthread_mutex_unlock(&Q.q);
 if (seq) ub_precision_wake_signal(&cmd_wake);
 return seq;
}
uint32_t ub_pres_end(uint32_t play_gen) {
 uint32_t seq;
 if (reentry()) return 0;
 pthread_mutex_lock(&Q.q);
 if (seq_lt(Q.end_gen, play_gen)) Q.end_gen = play_gen;
 Q.bind_id = 0; memset(&Q.src, 0, sizeof Q.src);
 seq = next_seq();
 /* the time it was asked, read here: a started presenter had its runtime set up before ub_pres_start published
  * started in this lock (0: not started, the END is confirmed below at once) */
 Q.end_seq = seq; Q.end_at = Q.started ? now_ms() : 0;
 if (!Q.started) {                                /* cold rule: nothing of ours can be on screen */
  Q.end_done_seq = seq; Q.end_result = 0;
  if (Q.fault_seq && !seq_lt(seq, Q.fault_seq)) Q.fault_seq = 0;
 }
 pthread_mutex_unlock(&Q.q);
 ub_precision_wake_signal(&cmd_wake);
 return seq;
}
static uint64_t now_ms(void) { return P.rt && P.rt->now_ms ? P.rt->now_ms() : 0; }
#ifdef UB_HOST_TEST
void (*ub_pres_wait_hook)(void);
void (*ub_pres_confirm_hook)(uint32_t end_seq);
static int test_inline;
void ub_pres_test_inline(int on) { test_inline = on; }
#endif
int ub_pres_wait(uint32_t end_seq, uint32_t timeout_ms) {
 uint64_t deadline = now_ms() + timeout_ms;
#ifdef UB_HOST_TEST
 if (test_inline) {                               /* the presenter steps on this thread, as its own would run */
  int i, done = 0;
  for (i = 0; i <= 200 && !done; i++) {
   pthread_mutex_lock(&Q.q);
   done = !seq_lt(Q.end_done_seq, end_seq);
   if (!done && i == 200) Q.fault_seq = end_seq;
   pthread_mutex_unlock(&Q.q);
   if (!done && i < 200) (void)ub_pres_step();
  }
  return done ? 0 : -1;
 }
#endif
 for (;;) {
  uint32_t g = ub_precision_wake_generation(&wait_wake);
  uint64_t now;
  int done, fd;
  pthread_mutex_lock(&Q.q);
  done = !seq_lt(Q.end_done_seq, end_seq);
  pthread_mutex_unlock(&Q.q);
  if (done) return 0;
  now = now_ms();
#ifdef UB_HOST_TEST
  if (now >= deadline && ub_pres_wait_hook) ub_pres_wait_hook();   /* PR8b: between the last read and the deadline */
#endif
  if (now >= deadline) {
   pthread_mutex_lock(&Q.q);                     /* armed in the section the presenter confirms in */
   done = !seq_lt(Q.end_done_seq, end_seq);
   if (!done) Q.fault_seq = end_seq;
   pthread_mutex_unlock(&Q.q);
   return done ? 0 : -1;
  }
  if (ub_precision_wake_generation(&wait_wake) != g) continue;
  fd = ub_precision_wake_fd(&wait_wake);
  if (fd >= 0) {
   struct pollfd p = {fd, POLLIN, 0};
   uint64_t left = deadline - now;
   (void)poll(&p, 1, left > 1000 ? 1000 : (int)left);   /* EINTR or a wake: the predicate again */
   ub_precision_wake_drain(&wait_wake);
  } else usleep(10000);                           /* no eventfd: a 10 ms polling fallback */
 }
}
void ub_pres_health(struct ub_pres_health *out) {
 pthread_mutex_lock(&Q.q);
 *out = Q.pub;
 out->size = sizeof *out;
 out->want_seq = Q.cmd_seq; out->done_seq = Q.done_seq;
 out->end_seq = Q.end_seq; out->end_gen = Q.end_gen; out->end_done_seq = Q.end_done_seq;
 out->end_result = Q.end_result; out->fault_seq = Q.fault_seq;
 if (Q.fault_seq || Q.end_result) out->state = UB_P_FAULT_UNCONFIRMED;
 pthread_mutex_unlock(&Q.q);
}

/* ----------------------------------------------------- the presenter thread */
/* a source operation: the re-entrancy guard is up while it runs */
#define SRC_CALL(expr) do { P.in_source = 1; expr; P.in_source = 0; } while (0)
static const struct ub_source_ops *src_ops(void) { return P.bind_id ? P.src.ops : 0; }
static void src_shown(int32_t tag, int result, int64_t landed) {
 const struct ub_source_ops *o = src_ops();
 if (o && UB_OPS_HAS(o, shown)) SRC_CALL(o->shown(P.src.ctx, tag, result, landed));
}
/* retires the bound session once (release); the window stays */
static void src_release(void) {
 const struct ub_source_ops *o = src_ops();
 if (o && UB_OPS_HAS(o, release)) SRC_CALL(o->release(P.src.ctx));
 P.bind_id = 0; P.failed_bind = 0; P.attach = UB_PA_NONE; P.ahead_pts = UB_PRES_NO_PTS;
 memset(&P.src, 0, sizeof P.src);
}
static void publish(void) {
 struct ub_pres_health h;
 memset(&h, 0, sizeof h);
 h.state = P.quiescing ? UB_P_QUIESCING : P.bind_id ? (P.window_open ? UB_P_ACTIVE : UB_P_ATTACHING)
                                         : P.window_open ? UB_P_ACTIVE : UB_P_IDLE;
 h.vis = P.window_open ? P.vis : UB_PV_NONE;
 h.play_gen = P.bind_id ? P.play_gen : P.window_play_gen; h.bind_id = P.bind_id; h.kind = P.bind_id ? P.src.kind : 0;
 h.attach = P.attach;
 h.commits = P.commits; h.clears = P.clears; h.abandoned = P.abandoned;
 if (P.rt && P.rt->health) P.rt->health(P.rt->p, &h);   /* grid and X errors, no presenter lock held */
 q_lock(); Q.pub = h; q_unlock();
}

/* the release: after a confirmation (or the bounded fallback of a fresh connection) */
static void window_release(void) {
 const struct ub_pres_rt *rt = P.rt;
 if (P.window_open) (void)rt->ops->close(rt->p);
 P.window_open = 0; P.window_play_gen = 0; P.mapped = 0; P.shown_tag = 0; P.preview_up = 0; P.vis = UB_PV_NONE; P.ahead_pts = UB_PRES_NO_PTS; P.unmap_at = 0;
}
/* the confirmation, once: UB_PRES_CONFIRMED or an error */
static int quiesce_attempt(void) {
 const struct ub_pres_rt *rt = P.rt;
 int rc;
 if (P.closed_unconfirmed) {                     /* confirmed by a fresh connection's XSync */
  rc = rt->reconnect(rt->p) ? UB_PRES_X_ERROR : UB_PRES_CONFIRMED;
  if (rc == UB_PRES_CONFIRMED) P.closed_unconfirmed = 0;
  return rc;
 }
 if (!P.window_open) return UB_PRES_CONFIRMED;    /* nothing of ours on screen */
 if (P.fails && P.last_bad_window) rc = rt->bare_sync(rt->p) ? UB_PRES_X_ERROR : UB_PRES_CONFIRMED;
 else rc = rt->confirm_hide(rt->p);
 P.mapped = 0; P.shown_tag = 0; P.preview_up = 0; P.ahead_pts = UB_PRES_NO_PTS;
 P.last_bad_window = rc == UB_PRES_BAD_WINDOW;
 return rc;
}
/* step 2: retire, then the confirmation. Returns the step's timeout. */
static int retire(int end_out, uint32_t end_seq, uint64_t asked, uint64_t now) {
 int rc;
 if (!P.quiescing) {                             /* on entering P_QUIESCING only: release() once */
  P.quiescing = 1; P.fails = 0; P.retry_at = 0; P.last_bad_window = 0;
  if (P.bind_id) { if (P.shown_tag > 0) src_shown(P.shown_tag, UB_SHOWN_ABANDONED, 0); src_release(); }
 }
 if (P.retry_at && now < P.retry_at) return (int)(P.retry_at - now);
 rc = quiesce_attempt();
 if (rc == UB_PRES_CONFIRMED) {
  /* The line goes out before the confirmation is published. Once it is, the one waiter (the stock main
   * thread in Close or SessionEnd) may return, and stock apl_meda_bdplay (1.82 and 1.85) leaves the
   * process right after its exit path's SessionEnd(0): 0x12662, then _exit at 0x12672 (HOME, EJECT,
   * SIGTERM). A line written after the publication, or after the window's release (two more X round
   * trips), died with the process at every playback end on the player. */
  uint64_t at = now_ms();
  uint32_t late = 0;
  int had_window = P.window_open, timed_out = 0;
  if (end_out) {
   q_lock(); timed_out = covers(Q.fault_seq, end_seq); q_unlock();
   PLOG("present: END %u confirmed %llu ms after it was asked (%s)%s", end_seq, (unsigned long long)(asked && at >= asked ? at - asked : 0),
        had_window ? "cleared, unmapped, synced; the window is released next" : "no window",
        timed_out ? "; the waiter had timed out: its fault is cleared" : "");
  } else PLOG("present: playback %u quiesced (%s)", P.window_play_gen, had_window ? "the window is released next" : "no window");
  q_lock();                                      /* T6: the confirmation; a fault <= it cleared with it */
  if (end_out) {
   if (seq_lt(Q.end_done_seq, end_seq)) Q.end_done_seq = end_seq;
   Q.end_result = 0;
   if (covers(Q.fault_seq, end_seq)) { late = !timed_out; Q.fault_seq = 0; }
  }
  q_unlock();
#ifdef UB_HOST_TEST
  if (ub_pres_confirm_hook) ub_pres_confirm_hook(end_out ? end_seq : 0);   /* the waiter may return from here on */
#endif
  ub_precision_wake_signal(&wait_wake);
  if (late) PLOG("present: END %u: the waiter timed out just before the confirmation; its fault is cleared", end_seq);
  window_release();
  P.quiescing = 0; P.fails = 0; P.retry_at = 0;
  return 0;
 }
 P.fails++;                                      /* T7: the END stays outstanding, every bind fenced */
 if (end_out) { q_lock(); Q.end_result = -EIO; q_unlock(); }
 PLOG("present: quiescence not confirmed (%s, attempt %u): retried in %u ms, every bind fenced", rc == UB_PRES_BAD_WINDOW ? "BadWindow on the unmap" : "X protocol error",
      P.fails, (unsigned)UB_PRES_END_RETRY_MS);
 if (P.fails > UB_PRES_RETRIES && P.window_open && !P.closed_unconfirmed) {
  window_release();                              /* the server frees a closed client's windows */
  P.closed_unconfirmed = 1;
  PLOG("present: window destroyed and connection closed unconfirmed; a new connection's XSync confirms");
 }
 P.retry_at = now + UB_PRES_END_RETRY_MS;
 return (int)UB_PRES_END_RETRY_MS;
}

/* A clear of the whole window (T4, T8; a lost clock), not a source frame. Confirmed by construction: the
 * backend's begin clears every rectangle the buffer holds of ours (shown, or written and not sent) and its
 * submit sends them and ends in XSync. When the buffer holds nothing of ours there is nothing to send and no
 * XSync: the last commit or clear that sent anything already ended in one, and nothing has been drawn since
 * (probes and the map's priming update are one transparent pixel), so the screen shows nothing of ours. A
 * protocol error during it is counted (health x_errors) and logged; it is not retried. */
static void clear_window(const char *why) {
 const struct ub_pres_rt *rt = P.rt;
 struct ub_rect full = {0, 0, (uint16_t)UB_CANVAS_W, (uint16_t)UB_CANVAS_H};
 struct ub_surface s;
 int rc = rt->ops->begin(rt->p, &full, 1, &s);
 if (!rc) rc = rt->ops->submit(rt->p, &full, 0, -1, 0, 0);
 P.shown_tag = 0; P.preview_up = 0; P.clears++; P.ahead_pts = UB_PRES_NO_PTS;
 if (P.mapped && P.vis != UB_PV_VIEWER_HIDDEN) P.vis = UB_PV_IDLE_TRANSPARENT;
 PLOG("present: window cleared (%s)%s", why, rc ? ": the clear failed" : "");
}
/* T2: the window at the binding's first need; T3 latched for this bind_id only */
static int window_open(void) {
 const struct ub_pres_rt *rt = P.rt;
 if (P.failed_bind == P.bind_id) return -1;
 if (rt->ops->open(rt->p)) {
  P.failed_bind = P.bind_id; P.attach = UB_PA_WINDOW_FAILED;
  PLOG("present: the window could not be opened for binding %u (playback %u): not tried again for it", P.bind_id, P.play_gen);
  return -1;
 }
 memset(&P.caps, 0, sizeof P.caps);
 if (rt->ops->caps) (void)rt->ops->caps(rt->p, &P.caps);
 P.window_open = 1; P.window_play_gen = P.play_gen; P.mapped = 0; P.shown_tag = 0; P.preview_up = 0; P.ahead_pts = UB_PRES_NO_PTS;
 P.vis = UB_PV_IDLE_UNMAPPED;
 P.attach = UB_PA_OPEN;
 return 0;
}
static int window_map(int on) {
 const struct ub_pres_rt *rt = P.rt;
 int rc = rt->ops->show(rt->p, on);
 if (!rc) P.mapped = on != 0;
 return rc;
}
/* One commit: the pixels are written (begin, the source's draw: the buffer only, no X
 * call), the presenter waits for the planned send time (wait_send), then authorises: the source's still()
 * and, under pres_q_lock, the want this step copied with no END outstanding. Only then the first X call
 * (submit: updates, XFlush, XSync). A refusal at the authorisation sends nothing and keeps the written
 * rectangles as pending damage; after it, at most this one submission completes whatever arrives. 0 when
 * it landed. draw_clear: the source's draw() runs for a clear too (it writes nothing; stage 1 composes
 * every commit). */
static int commit(int32_t tag, const struct ub_rect *dirty, unsigned n, int64_t frame, uint64_t now, int draw_clear) {
 const struct ub_pres_rt *rt = P.rt;
 const struct ub_source_ops *o = src_ops();
 struct ub_surface s;
 struct ub_rect out[UB_MAX_RECTS];
 unsigned on = 0;
 int rc, still = 1, ok, taught = 0;
 int64_t landed = 0;
 rc = rt->ops->begin(rt->p, dirty, n, &s);
 if (!rc && (tag > 0 || draw_clear)) {
  SRC_CALL(rc = o->draw(P.src.ctx, &P.caps, &s, out, &on));
  if (rc) (void)rt->ops->abort(rt->p);             /* written rectangles stay pending damage */
 } else if (!rc) {
  on = n > UB_MAX_RECTS ? UB_MAX_RECTS : n;
  if (on) memcpy(out, dirty, on * sizeof *out);
 }
 if (!rc) {
  if (rt->wait_send) rt->wait_send(rt->p, out, on, frame);   /* the planned send time; then the authorisation */
  if (o && UB_OPS_HAS(o, still)) SRC_CALL(still = o->still(P.src.ctx, tag));
  q_lock();
  ok = still && Q.cmd_seq == P.copied_seq && !seq_lt(Q.end_done_seq, Q.end_seq);
  if (ok) { Q.inflight = 1; Q.inflight_seq = P.copied_seq; }
  q_unlock();
  if (!ok) {
   (void)rt->ops->abort(rt->p);                    /* not sent: the written rectangles stay pending damage */
   src_shown(tag, UB_SHOWN_ABANDONED, 0); P.abandoned++;
   P.shown_tag = UB_PRES_TAG_UNKNOWN;              /* the buffer changed: the next frame goes out, even the same */
   return -1;
  }
  rc = rt->ops->submit(rt->p, out, on, frame, 0, (uint32_t)tag);
  landed = (int64_t)rt->now_ms();
  q_lock();                                      /* teach only if no want change came meanwhile */
  taught = Q.inflight && Q.cmd_seq == Q.inflight_seq && !seq_lt(Q.end_done_seq, Q.end_seq);
  Q.inflight = 0;
  q_unlock();
 }
 rt->landed(rt->p, P.src.kind, taught && !rc);
 src_shown(tag, rc ? UB_SHOWN_FAILED : UB_SHOWN_LANDED, rc ? 0 : landed);
 if (rc) { P.shown_tag = UB_PRES_TAG_UNKNOWN; return rc; }
 P.shown_tag = tag; P.preview_up = tag > 0 && (tag & (int32_t)UB_TAG_PREVIEW);
 if (tag) { P.commits++; P.mapped = 1; if (P.vis != UB_PV_VIEWER_HIDDEN) P.vis = UB_PV_SHOWING; }   /* the send maps a window it draws on */
 else { P.clears++; P.idle_since = now; if (P.vis != UB_PV_VIEWER_HIDDEN) P.vis = UB_PV_IDLE_TRANSPARENT; }
 return 0;
}
/* The room's picture is on screen, also after a commit that was not sent (the screen still shows it): the
 * viewer's Off then keeps it instead of unmapping it for one step */
static int shows_preview(void) { return P.preview_up; }
/* VIEWER_HIDDEN: the shown frame back to its source (On shows it again at once), the
 * buffer cleared and the window unmapped, confirmed by its XSync */
static void viewer_hide(void) {
 const struct ub_pres_rt *rt = P.rt;
 int was = P.mapped, rc = 0;
 if (P.shown_tag > 0) src_shown(P.shown_tag, UB_SHOWN_ABANDONED, 0);
 if (P.mapped) rc = rt->confirm_hide(rt->p);
 P.mapped = 0; P.shown_tag = 0; P.preview_up = 0; P.vis = UB_PV_VIEWER_HIDDEN; P.ahead_pts = UB_PRES_NO_PTS;
 PLOG("present: hidden (the viewer's Off)%s", !was ? ", the window was not mapped" : rc ? ": cleared and unmapped, an X error counted" : ": cleared, unmapped, synced");
}
static int cap_ms(int64_t ms) { return ms <= 0 ? 0 : ms > (int64_t)UB_PRES_POLL_MAX_MS ? (int)UB_PRES_POLL_MAX_MS : (int)ms; }

/* The clock a re-show chooses by. With Helper the clock lane is asked only while subtitles
 * are presented (controller.c subtitle_live), so at On, at a STOP's "shown again" or at a new binding the
 * clock holds the whole seconds of the Draw hook at best: up to a second behind, and a clear that came due
 * while hidden is not yet due on it. A frame (not a clear, not the room's picture) is chosen only once the
 * clock is current again: an anchor read at or after the edge (its stamp: a sample read before it, even
 * one still fresh and moving, may predate a seek) that is precise motion (PLAYING and fresh) or says the
 * film stands (PRECISE and PAUSED); or after UB_PRES_REACQUIRE_MS without one (no lane: the whole seconds
 * are all there is). Each new sample wakes the presenter. Returns 0 when current, else the ms left
 * to wait (at least 1). */
static int clock_wait(uint64_t now) {
 uint32_t both = UB_CLK_PRECISE | UB_CLK_PAUSED;
 if (!P.reacq) return 0;
 if (now >= P.reacq_since + UB_PRES_REACQUIRE_MS ||
     (ub_clk_u64(P.clk.stamp_lo, P.clk.stamp_hi) >= P.reacq_since &&
      (ub_clk_playing(&P.clk, now) || (P.clk.flags & both) == both))) {
  P.reacq = 0;
  return 0;
 }
 return (int)(P.reacq_since + UB_PRES_REACQUIRE_MS - now);
}
/* a frame chosen before the clock is current is not shown (the caller says what its source is told);
 * logged once per edge */
static int clock_hold(int32_t tag, int wait, uint64_t now) {
 if (P.reacq == 1) {
  P.reacq = 2;
  PLOG("present: frame %d waits for a current clock (%u ms after presenting started, at most %u ms)", (int)tag,
       (unsigned)(now - P.reacq_since), (unsigned)UB_PRES_REACQUIRE_MS);
 }
 return wait;
}

/* step 6: the bound source's timing and its visibility. Returns the step's timeout. */
static int source_step(uint32_t visible, uint64_t now) {
 const struct ub_pres_rt *rt = P.rt;
 const struct ub_source_ops *o = src_ops();
 struct ub_rect dirty[UB_MAX_RECTS];
 unsigned n = 0;
 int32_t tag;
 int64_t pts_now, next = -1, due = -1, wake = 0, frame = -1;
 int playing, hidden = !visible, nc = -1, rc, wait;
 uint32_t mhz = 0;
 rc = rt->clock(&P.clk, P.play_gen, P.src.kind);
 if (rc < 0 || !(P.clk.flags & UB_CLK_VALID)) {
  /* no clock: the room's picture needs none (prepare() at
   * UB_PRES_NO_PTS answers only frames that need no clock, a preview or its end); what else is on screen
   * goes (TEXT's rule), its frame back to the source, which shows it again once the clock is back */
  SRC_CALL(tag = o->prepare(P.src.ctx, UB_PRES_NO_PTS, dirty, &n));
  if (tag >= 0 && tag != P.shown_tag && ((tag & (int32_t)UB_TAG_PREVIEW) || shows_preview())) {
   if (hidden && !(tag & (int32_t)UB_TAG_PREVIEW)) { viewer_hide(); return 0; }   /* the room's picture ended while subtitles are Off */
   if (!P.window_open) return window_open() ? (int)UB_PRES_POLL_MAX_MS : 0;
   (void)commit(tag, dirty, n, -1, now, 0);
   return 0;
  }
  if (P.window_open && P.shown_tag != 0 && !shows_preview()) {
   if (P.shown_tag > 0) src_shown(P.shown_tag, UB_SHOWN_ABANDONED, 0);
   clear_window("no clock");
   return 0;
  }
  return (int)UB_PRES_POLL_MAX_MS;
 }
 if (P.clk_gen && P.clk.gen != P.clk_gen) {      /* a seek: nothing sent ahead holds; 11.3: wake the producer */
  P.ahead_pts = UB_PRES_NO_PTS;
  if (UB_OPS_HAS(o, on_seek)) SRC_CALL(o->on_seek(P.src.ctx, ub_clk_pts90(&P.clk, now)));
 }
 P.clk_gen = P.clk.gen;
 (void)clock_wait(now);                          /* section 28: current once, current until the next edge */
 if (UB_OPS_HAS(o, rate_hint)) {
  SRC_CALL(rc = o->rate_hint(P.src.ctx, &mhz));
  if (!rc && mhz && mhz != P.hint_mhz && rt->rate_hint) { P.hint_mhz = mhz; rt->rate_hint(rt->p, mhz); }
 }
 playing = ub_clk_playing(&P.clk, now);
 pts_now = ub_clk_pts90(&P.clk, now);
 if (P.ahead_pts != UB_PRES_NO_PTS && pts_now < P.ahead_pts) pts_now = P.ahead_pts;   /* a commit sent ahead stands */
 /* what belongs on screen now (catch-up; On after a seek while hidden): never the frame Off left */
 SRC_CALL(tag = o->prepare(P.src.ctx, pts_now, dirty, &n));
 if (tag >= 0 && tag != P.shown_tag) {
  int preview = (tag & (int32_t)UB_TAG_PREVIEW) != 0;
  if (hidden && !preview) {
   if (shows_preview()) { viewer_hide(); return 0; }     /* the room's picture ended while subtitles are Off */
   if (tag > 0) src_shown(tag, UB_SHOWN_ABANDONED, 0);   /* retired if its time passed, else kept READY */
  } else if (tag > 0 && !preview && (wait = clock_wait(now)) > 0) {
   src_shown(tag, UB_SHOWN_ABANDONED, 0);                /* section 28: as while hidden, kept READY */
   return clock_hold(tag, wait, now);
  } else if (tag > 0 || P.window_open) {
   if (!P.window_open) return window_open() ? (int)UB_PRES_POLL_MAX_MS : 0;
   (void)commit(tag, dirty, n, -1, now, 0);        /* a catch-up into an unmapped window maps it in its send */
   return 0;
  }
 }
 /* the next change, on time */
 if (UB_OPS_HAS(o, next_change)) SRC_CALL(nc = o->next_change(P.src.ctx, pts_now, &next));
 if (!nc && playing) due = ub_clk_due_ms(&P.clk, next);
 if (hidden) return due >= 0 ? cap_ms(due - (int64_t)now) : (int)UB_PRES_POLL_MAX_MS;
 if (due >= 0 && due - (int64_t)now <= (int64_t)P.src.premap_ms) {    /* premap ahead of content */
  if (!P.window_open) return window_open() ? (int)UB_PRES_POLL_MAX_MS : 0;
  if (!P.mapped) {
   if (window_map(1)) return (int)UB_PRES_POLL_MAX_MS;
   P.vis = UB_PV_IDLE_TRANSPARENT; P.idle_since = now;
   return 0;
  }
 }
 if (due >= 0 && P.window_open) {
  rt->plan(rt->p, P.src.kind, due, &wake, &frame);
  if ((int64_t)now >= wake) {
   n = 0;
   SRC_CALL(tag = o->prepare(P.src.ctx, next, dirty, &n));
   if (tag >= 0 && (tag != P.shown_tag || n)) {
    if (!commit(tag, dirty, n, frame, now, 0)) P.ahead_pts = next;
    return 0;
   }
  }
 }
 /* idle: probes while IDLE_TRANSPARENT, unmapped after the source's idle time */
 if (P.window_open && P.mapped && P.shown_tag == 0) {
  int quiet = due < 0 || due - (int64_t)now > (int64_t)UB_PRES_PROBE_QUIET_MS;
  if (quiet && rt->probe && (rc = rt->probe(rt->p, P.src.kind, due < 0 ? (int64_t)now + 1000 : due)) >= 0) return cap_ms(rc);
  if ((due < 0 || due - (int64_t)now > (int64_t)P.src.premap_ms) && now - P.idle_since >= P.src.unmap_idle_ms) {
   if (window_map(0)) return (int)UB_PRES_END_RETRY_MS;   /* not confirmed: still taken as mapped, again later */
   P.vis = UB_PV_IDLE_UNMAPPED;
   return 0;
  }
 }
 if (due >= 0) {
  if (P.window_open && P.mapped) return cap_ms(wake - (int64_t)now);
  return cap_ms(due - (int64_t)P.src.premap_ms - (int64_t)now);
 }
 return (int)UB_PRES_POLL_MAX_MS;
}

/* The want this step copied still holds (after an X round trip that the step goes on from). */
static int want_holds(void) {
 int same;
 q_lock();
 same = Q.cmd_seq == P.copied_seq && !seq_lt(Q.end_done_seq, Q.end_seq);
 q_unlock();
 return same;
}
static int stage1_wait(int64_t wake, uint64_t now) {
 int64_t t = wake - (int64_t)now;
 return t <= 0 ? 1 : t > (int64_t)UB_PRES_POLL_MAX_MS ? (int)UB_PRES_POLL_MAX_MS : (int)t;
}
/* PGS stage 1's timing (frozen), on the same window, grid and authorisation. A step reads
 * the clock once and decides on it, as stage 1's did:
 *   - one choice, by the media time the commit will land at: the clock plus the lead planned for the
 *     source's next change (from its vsync-aimed send time back over the compose estimate, at most
 *     UB_PRES_STAGE1_WAKE_MAX_MS; not aimed: the kind's learnt commit cost; none while not playing). So
 *     the next change is chosen exactly when its planned wake comes (a timed commit, sent on its plan, also
 *     when the clock already passed it), and any other frame the clock asks for (a seek, On, a new D, a
 *     level) goes out at once. The source keeps stage 1's choice (its early-show tolerance, a new D on the
 *     subtitle time itself);
 *   - the window is set up as soon as the binding is visible (stage 1 sets it up at its session's start:
 *     its first need is the binding), mapped ahead of a change (the source names only changes of the
 *     picture), unmapped after the source's idle time with nothing shown and nothing due within it; probes
 *     while the grid or the lead still learns, also while a set shows (the runtime leaves a probe out
 *     when a frame covers its pixel);
 *   - after the window's setup or a commit that landed, the step goes on with the clock it read (the want
 *     checked again first); a refused or failed commit is followed at once by what belongs on screen;
 *   - a step with nothing to send wakes at the planned wake, at least 1 ms later (a choice can miss its
 *     wake by less than a ms of media time).
 * While the viewer has subtitles Off the choice still moves (the frames chosen are told ABANDONED) and
 * nothing is mapped, sent or probed. */
static int source_step_stage1(uint32_t visible, uint64_t now) {
 const struct ub_pres_rt *rt = P.rt;
 const struct ub_source_ops *o = src_ops();
 struct ub_rect dirty[UB_MAX_RECTS];
 unsigned n = 0;
 int32_t tag;
 int64_t pts_now, next = -1, next2 = -1, due = -1, wake = 0, frame = -1, lead = 0, target;
 int playing, nc = -1, rc, t, wait;
 uint32_t mhz = 0;
 int setup = visible && !P.window_open && P.failed_bind != P.bind_id;
 rc = rt->clock(&P.clk, P.play_gen, P.src.kind);
 if (rc < 0 || !(P.clk.flags & UB_CLK_VALID)) { if (setup) (void)window_open(); return (int)UB_PRES_POLL_MAX_MS; }
 (void)clock_wait(now);                            /* section 28: current once, current until the next edge */
 if (UB_OPS_HAS(o, rate_hint)) {
  SRC_CALL(rc = o->rate_hint(P.src.ctx, &mhz));
  if (!rc && mhz && mhz != P.hint_mhz && rt->rate_hint) { P.hint_mhz = mhz; rt->rate_hint(rt->p, mhz); }
 }
 playing = ub_clk_playing(&P.clk, now);
 pts_now = ub_clk_pts90(&P.clk, now);
 if (UB_OPS_HAS(o, next_change)) SRC_CALL(nc = o->next_change(P.src.ctx, pts_now, &next));
 if (!nc && playing) due = ub_clk_due_ms(&P.clk, next);
 if (playing) {
  if (due >= 0) { rt->plan(rt->p, P.src.kind, due, &wake, &frame); lead = due - wake; }
  else if (rt->cost_ms) lead = rt->cost_ms(rt->p, P.src.kind);
  if (lead < 0) lead = 0;
  if (lead > (int64_t)UB_PRES_STAGE1_WAKE_MAX_MS) lead = UB_PRES_STAGE1_WAKE_MAX_MS;
 }
 target = pts_now + lead * 90;
 SRC_CALL(tag = o->prepare(P.src.ctx, target, dirty, &n));
 if (setup) {                                      /* the window first, then the step goes on */
  if (window_open()) return (int)UB_PRES_POLL_MAX_MS;
  if (!want_holds() || (P.reacq && tag > 0)) return 0;   /* section 28: a frame is chosen again on the clock after the open */
  now = rt->now_ms();
 }
 if (tag < 0) return (int)UB_PRES_POLL_MAX_MS;     /* not decoded yet: its publication wakes the presenter */
 if (tag != P.shown_tag || n) {
  if (!visible) { if (tag > 0) src_shown(tag, UB_SHOWN_ABANDONED, 0); }   /* hidden: the choice moves, nothing shown */
  else if (tag > 0 && !(tag & (int32_t)UB_TAG_PREVIEW) && (wait = clock_wait(now)) > 0)
   return clock_hold(tag, wait, now);              /* the clock is not current: the preparation is dropped, the choice not moved
                                                    * (stage 1's position stays; the slot stays READY) */
  else if (P.window_open) {
   int timed = due >= 0 && target >= next, nc2 = -1;
   /* the frame chosen is the change planned for (not a later one) when the source names that same change
    * as the next one at the time chosen */
   if (timed && UB_OPS_HAS(o, next_change)) SRC_CALL(nc2 = o->next_change(P.src.ctx, target, &next2));
   timed = timed && !nc2 && next2 == next;
   if (commit(tag, dirty, n, timed ? frame : -1, now, 1)) return 0;   /* refused or failed: at once again */
   if (!want_holds()) return 0;
   /* the step goes on with the change after this one, planned on the clock this step read */
   now = rt->now_ms(); nc = -1; due = -1;
   if (playing && UB_OPS_HAS(o, next_change)) SRC_CALL(nc = o->next_change(P.src.ctx, pts_now, &next));
   if (!nc) { due = ub_clk_due_ms(&P.clk, next); rt->plan(rt->p, P.src.kind, due, &wake, &frame); }
  }
 }
 t = due >= 0 ? stage1_wait(wake, now) : (int)UB_PRES_POLL_MAX_MS;
 if (!visible || !P.window_open) return t;
 if (due >= 0 && due - (int64_t)now < (int64_t)P.src.premap_ms && !P.mapped) {   /* mapped ahead of the change */
  if (window_map(1)) return (int)UB_PRES_POLL_MAX_MS;
  P.vis = UB_PV_IDLE_TRANSPARENT; P.idle_since = now; P.unmap_at = 0;
  if (!want_holds()) return 0;
  now = rt->now_ms();
 } else if (P.mapped) {                            /* unmapped after the idle time */
  if (P.shown_tag != 0 || (due >= 0 && due - (int64_t)now < (int64_t)P.src.unmap_idle_ms)) P.unmap_at = 0;
  else {
   if (!P.unmap_at) P.unmap_at = now + P.src.unmap_idle_ms;
   if (now >= P.unmap_at) {
    P.unmap_at = 0;
    if (!window_map(0)) P.vis = UB_PV_IDLE_UNMAPPED;
    return t;
   }
   if ((int64_t)(P.unmap_at - now) < t) t = (int)(P.unmap_at - now);
  }
 }
 /* probes: the grid or the kind's lead still learns, the change not imminent (the runtime's rule) */
 if (P.mapped && P.shown_tag >= 0 && due >= 0 && rt->probe && (rc = rt->probe(rt->p, P.src.kind, due)) >= 0) return cap_ms(rc);
 return t;
}

int ub_pres_step(void) {
 const struct ub_pres_rt *rt = P.rt;
 uint32_t play_gen, bind_id, visible, end_seq, end_done, cmd, shown_seq;
 struct ub_pres_source src;
 uint64_t now, end_at, shown_at;
 int end_out, rc;
 if (!__atomic_load_n(&P.have_tid, __ATOMIC_ACQUIRE)) become_presenter();   /* host tests step inline */
 if (!rt) return (int)UB_PRES_POLL_MAX_MS;
 /* 1: the want and the END record */
 q_lock();
 cmd = Q.cmd_seq; play_gen = Q.play_gen; bind_id = Q.bind_id; src = Q.src; visible = Q.visible;
 end_seq = Q.end_seq; end_done = Q.end_done_seq; end_at = Q.end_at;   /* the newest END and its time, one pair */
 shown_seq = Q.shown_seq; shown_at = Q.shown_at;
 q_unlock();
 now = rt->now_ms();                               /* after the copy: never before an edge it copied */
 P.copied_seq = cmd;
 end_out = seq_lt(end_done, end_seq);
 /* section 28: presenting started (its writer's edge): the clock from before is not current */
 if (shown_seq != P.shown_seen) { P.shown_seen = shown_seq; P.reacq = 1; P.reacq_since = shown_at; }
 if (!visible || !bind_id) P.reacq = 0;
 /* 2: retire on an END, or when something of another playback is held */
 if (end_out || P.quiescing || P.closed_unconfirmed ||
     ((P.bind_id || P.window_open) && play_gen != (P.window_open ? P.window_play_gen : P.play_gen))) {
  rc = retire(end_out, end_seq, end_at, now);
  publish();
  return rc;
 }
 /* 3: another binding: release the old one, a confirmed clear, back to 1; then bind */
 if (bind_id != P.bind_id) {
  if (P.bind_id) {
   uint32_t old = P.bind_id, kind = P.src.kind;
   if (P.shown_tag > 0) src_shown(P.shown_tag, UB_SHOWN_ABANDONED, 0);
   src_release();
   P.unbound_since = now;
   PLOG("present: binding %u (%s) released%s", old, kind_name(kind), bind_id ? "; another binding of this playback comes" : "; window kept until idle");
   if (P.window_open) { clear_window(bind_id ? "switch: window kept" : "detach"); publish(); return 0; }
  }
  if (bind_id) {
   P.src = src; P.play_gen = play_gen; P.bind_id = bind_id; P.attach = P.window_open ? UB_PA_OPEN : UB_PA_NONE;
   P.clk_gen = 0; P.hint_mhz = 0;
   if (rt->bound) rt->bound(rt->p, src.kind);      /* the kind's per-binding estimates and probe runs afresh */
   if (UB_OPS_HAS(src.ops, bind)) SRC_CALL(src.ops->bind(src.ctx, src.session));
   PLOG("present: binding %u: %s session %u of playback %u%s", bind_id, kind_name(src.kind), src.session, play_gen,
        P.window_open ? " (window kept)" : "");
  }
 }
 /* 4: the viewer's display intent (a room preview stays: the one exception, section 8) */
 if (P.window_open) {
  if (!visible && P.vis != UB_PV_VIEWER_HIDDEN && !shows_preview()) {
   viewer_hide();
   publish();
   return 0;
  }
  if (visible && P.vis == UB_PV_VIEWER_HIDDEN) {
   P.vis = P.mapped ? UB_PV_IDLE_TRANSPARENT : UB_PV_IDLE_UNMAPPED;
   PLOG("present: shown again (the viewer's On)");
  }
 }
 /* 5: converged */
 q_lock();
 rc = Q.cmd_seq == cmd;
 if (rc && seq_lt(Q.done_seq, cmd)) Q.done_seq = cmd;
 q_unlock();
 if (!rc) { publish(); return 0; }
 /* 6: the bound source's timing, or the unbound window's unmap and idle release (T8) */
 if (P.bind_id) rc = P.src.kind == UB_SRC_PGS ? source_step_stage1(visible, now) : source_step(visible, now);
 else if (P.window_open) {
  if (P.mapped) rc = window_map(0) ? (int)UB_PRES_END_RETRY_MS : 0;   /* not confirmed: again later */
  else if (now - P.unbound_since >= UB_PRES_DETACH_IDLE_MS) { window_release(); PLOG("present: window released (no source for %u ms)", (unsigned)UB_PRES_DETACH_IDLE_MS); rc = 0; }
  else rc = cap_ms((int64_t)(P.unbound_since + UB_PRES_DETACH_IDLE_MS - now));
 } else rc = (int)UB_PRES_POLL_MAX_MS;
 publish();
 return rc;
}

void ub_pres_setup(const struct ub_pres_rt *rt) { P.rt = rt; }
void ub_pres_wake(void) { ub_precision_wake_signal(&cmd_wake); }
/* The presenter wakes for each commit and must run then: a late wake was a third of the late planned shows
 * in a 60 Hz soak on the player (TEXT's presenter), and a copy preempted mid-way took 6-17 ms. Nice
 * -10, not real time: it sleeps between commits and never spins, and a stuck presenter must not starve the
 * player. setpriority by number (no libc wrapper needed). */
static void presenter_priority(void) {
 long tid = syscall(SYS_gettid);
 long rc = syscall(SYS_setpriority, 0 /* PRIO_PROCESS */, tid, -10);
 if (rc) PLOG("present: nice -10 refused (errno %d), the thread stays as it was", errno);
 else PLOG("present: thread started, nice -10");
}
static void *presenter_main(void *unused) {
 (void)unused;
 become_presenter();
 presenter_priority();
 for (;;) {
  int timeout, fd;
  struct pollfd p[1];
  ub_precision_wake_drain(&cmd_wake);
  timeout = ub_pres_step();
  if (!timeout) continue;
  fd = ub_precision_wake_fd(&cmd_wake);
  if (fd < 0) { usleep(10000); continue; }      /* no eventfd: a 10 ms polling fallback */
  p[0].fd = fd; p[0].events = POLLIN; p[0].revents = 0;
  (void)poll(p, 1u, timeout);
 }
 return 0;
}
int ub_pres_start(void) {
 pthread_t t;
 int rc = 0;
 pthread_mutex_lock(&Q.q);
#ifdef UB_HOST_TEST
 if (test_inline && P.rt) { Q.started = 1; pthread_mutex_unlock(&Q.q); return 0; }   /* stepped inline */
#endif
 if (!Q.started && P.rt) {
  ub_precision_wake_init(&cmd_wake); ub_precision_wake_init(&wait_wake);
  if (ub_payload_thread_start(&t, presenter_main, 0)) rc = -1;
  else { pthread_detach(t); Q.started = 1; }
 } else if (!Q.started) rc = -1;
 pthread_mutex_unlock(&Q.q);
 return rc;
}
#ifdef UB_HOST_TEST
void ub_pres_test_reset(void) {
 pthread_mutex_lock(&Q.q);
 {
  struct ub_pres_health z;
  memset(&z, 0, sizeof z);
  Q.cmd_seq = Q.play_gen = Q.bind_id = Q.visible = 0; memset(&Q.src, 0, sizeof Q.src);
  Q.shown_seq = 0; Q.shown_at = 0;
  Q.end_seq = Q.end_gen = Q.end_done_seq = Q.fault_seq = 0; Q.end_result = 0; Q.end_at = 0; Q.done_seq = 0;
  Q.started = 0; Q.inflight = 0; Q.inflight_seq = 0; Q.reentries = 0; Q.pub = z;
 }
 pthread_mutex_unlock(&Q.q);
 memset(&P, 0, sizeof P);
}
/* a test that steps the presenter inline sets the cold rule as a running thread would */
void ub_pres_test_started(int on) { pthread_mutex_lock(&Q.q); Q.started = on; pthread_mutex_unlock(&Q.q); }
void ub_pres_test_wakes(void) { ub_precision_wake_init(&cmd_wake); ub_precision_wake_init(&wait_wake); }
#endif
