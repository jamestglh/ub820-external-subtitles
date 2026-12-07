/* The PGS source of the one presenter: stage 1's rules as the source
 * operations the presenter calls (struct ub_source_ops, sub_present.h), over a decode thread that publishes
 * display sets into two LUT8 frame slots. The controller (controller.c) binds a PGS session to the presenter
 * with ub_pgs_source_ops; nothing here calls X, DAVEX or UCDD.
 *
 * Two roles, one writer each way, the slot discipline of text_sched.h (UB_TS_FREE, BUSY, READY, SHOWN):
 *   - the PRODUCER (the decode thread: ub_pgs_produce, the worker's file, index, decoder and line-now
 *     service) decodes the set the presenter-side asks for and the one after it, composes each completely
 *     (its END included) and copies the drawn objects' union, LUT8, with the palette, the canvas size, the
 *     set's PTS and the engine session into a FREE slot: FREE -> BUSY -> READY. It finishes a slot under
 *     ub_pgs_ctl.lock, READY only while its session is still the engine's current one, else FREE: a session
 *     is retired (start, stop) under the same lock, so no slot of a retired session becomes READY after it.
 *     It frees slot memory only in FREE slots.
 *   - the PRESENTER side (the operations below, on the presenter thread) moves READY -> SHOWN -> FREE and
 *     READY -> FREE, chooses by stage 1's rules and expands LUT8 to ARGB32 in draw().
 * Two slots are enough: one SHOWN, one ahead. prepare() frees every READY slot that is neither the set it
 * chooses nor the one after it, and those of older sessions, so the producer always has a slot for what
 * the clock asks for (a seek, On after a hidden stretch); release() frees every READY or SHOWN slot of a
 * session not newer than the bound one. Together the rules leave no slot neither thread frees.
 *
 * Execution model. The operations run on the presenter thread only, never block, take ub_pgs_ctl.lock
 * briefly (the session, D, the level, the clock and the index are read there; the producer grows and frees
 * the index under it), never across a call back into the presenter, and touch only the consumer side of
 * the slots. The presenter's wish (the set it shows or wants now, the one after) is posted under the same
 * lock and the producer is woken (ub_pgs_kick); the publication of the set the presenter waits for wakes it
 * through the host's hook.
 *
 * Stage 1's rules (frozen; the presenter keeps their timing, present.c's stage 1 step):
 *   - the choice: the last set whose PTS is at or before the subtitle time asked for (the presenter asks
 *     for the media time the commit will land at); a new D chooses on the subtitle time itself, without
 *     the early-show tolerance; a subtitle time before 0 shows nothing;
 *   - the early-show tolerance: a set committed ahead of its PTS stays while the time asked for is at most
 *     UB_PGS_EARLY_PTS before it;
 *   - a timed commit is the choice of exactly the set after the one shown, while playing; only those are
 *     logged as "commit set" lines (today's format) and kept in the commit ring;
 *   - a frame chosen for another D is not sent (still()); a level change redraws the frame on screen.
 * Tags: 1 + the slot of a set with pixels; 0 for nothing (a clear, an empty set). */
#ifndef UB_PGS_SOURCE_H
#define UB_PGS_SOURCE_H
#include "text_sched.h"   /* the slot states and the wrap-safe session order */

#define UB_PGS_SLOTS 2u

/* One decoded display set. Written by the producer while BUSY; read by the presenter after its acquire of
 * READY (or SHOWN). */
struct ub_pgs_slot {
 uint32_t state;                          /* UB_TS_* (text_sched.h); atomic */
 uint32_t session;                        /* the engine session that decoded it */
 long set;                                /* its index entry */
 uint32_t pts;                            /* PCS PTS, subtitle time, 90 kHz */
 uint16_t width, height;                  /* the canvas */
 uint8_t n, frame_rate;                   /* drawn objects (0: an empty set); PCS frame_rate code */
 struct pgs_rect area[PGS_MAX_COMP_OBJECTS];   /* canvas areas drawn */
 struct pgs_rect box;                     /* their union: the pixels kept */
 struct pgs_ycbcra palette[256];
 uint8_t *pixels;                         /* box.w x box.h LUT8, allocated in BUSY, freed in FREE (producer) */
 size_t cap;
};
static inline uint32_t ub_pgs_slot_state(const struct ub_pgs_slot *s) { return __atomic_load_n(&s->state, __ATOMIC_ACQUIRE); }
static inline void ub_pgs_slot_set(struct ub_pgs_slot *s, uint32_t v) { __atomic_store_n(&s->state, v, __ATOMIC_RELEASE); }

/* The producer's state, and the presenter's wish (wish_*: under ub_pgs_ctl.lock). */
static struct {
 struct ub_pgs_slot slot[UB_PGS_SLOTS];
 long pos;                                /* the set the decoder holds composed, -1 none */
 uint32_t pos_session;
 uint32_t rate_mhz;                       /* atomic: the content rate of the last set decoded (0 unknown) */
 uint32_t wish_session;
 long wish_set, wish_next;                /* -1: none */
 uint32_t published;                      /* slots published READY (statistics, tests) */
} ub_pgs_prod = {.pos = -1, .wish_set = -1, .wish_next = -1};
#ifdef UB_HOST_TEST
static void (*ub_pgs_publish_hook)(void);   /* tests: between a set's composition and its publication */
static int (*ub_pgs_decode_hook)(long set); /* tests: a slow decode, ms until set may be decoded (0 now) */
#endif

/* A set is in a slot of session `session` (READY or SHOWN). Producer side. */
static int ub_pgs_prod_held(uint32_t session, long set) {
 unsigned i;
 for (i = 0; i < UB_PGS_SLOTS; i++) {
  uint32_t st = ub_pgs_slot_state(&ub_pgs_prod.slot[i]);
  if ((st == UB_TS_READY || st == UB_TS_SHOWN) && ub_pgs_prod.slot[i].session == session && ub_pgs_prod.slot[i].set == set) return 1;
 }
 return 0;
}
/* The memory of every FREE slot back (a session's end). */
static void ub_pgs_prod_trim(void) {
 unsigned i;
 for (i = 0; i < UB_PGS_SLOTS; i++) {
  struct ub_pgs_slot *sl = &ub_pgs_prod.slot[i];
  if (ub_pgs_slot_state(sl) == UB_TS_FREE && sl->pixels) { free(sl->pixels); sl->pixels = 0; sl->cap = 0; }
 }
}
/* Brings the decoder to set k (composed, its END included): forward from the set it holds when that is
 * close, else from the nearest entry point (stage 1's ub_pgs_schedule). */
static void ub_pgs_prod_seek(struct ub_pgs_session *s, long k) {
 size_t start, i;
 uint64_t t0 = ub_pgs_ms();
 if (ub_pgs_prod.pos == k && ub_pgs_prod.pos_session == s->gen) return;
 if (ub_pgs_prod.pos_session == s->gen && ub_pgs_prod.pos >= 0 && k > ub_pgs_prod.pos && k - ub_pgs_prod.pos <= 8) start = (size_t)ub_pgs_prod.pos + 1;
 else {
  for (start = (size_t)k; start && !(s->idx[start].flags & PGS_IDX_ENTRY_POINT); start--);   /* pgs_index_find's entry point */
  pgs_decoder_reset(&s->dec);
  if (ub_pgs_prod.pos >= 0)
   ub_pgs_log("seek: set %ld -> set %ld (start %lu, %lu sets fed)", ub_pgs_prod.pos, k, (unsigned long)start, (unsigned long)((size_t)k - start + 1));
 }
 for (i = start; i <= (size_t)k; i++)
  if (ub_pgs_feed(s, i)) { ub_pgs_log("read error in display set %lu", (unsigned long)i); break; }
 ub_pgs_prod.pos = k; ub_pgs_prod.pos_session = s->gen;
 ub_pgs_log("set %ld pts %u state %02x objects %u decoded in %llu ms", k, s->idx[k].pts, s->idx[k].state, s->idx[k].objects,
            (unsigned long long)(ub_pgs_ms() - t0));
}
static uint32_t ub_pgs_rate_mhz(uint8_t code) {
 switch (code) {
 case 0x10: return 23976; case 0x20: return 24000; case 0x30: return 25000;
 case 0x40: return 29970; case 0x60: return 50000; case 0x70: return 59940;
 default: return 0;
 }
}
/* Decodes set k into FREE slot i and publishes it; the presenter is woken when it waits for it (the set it
 * wants now; the one after it is wanted only at its planned wake). */
static void ub_pgs_prod_make(struct ub_pgs_session *s, unsigned i, long k, int waited) {
 struct ub_pgs_slot *sl = &ub_pgs_prod.slot[i];
 const struct pgs_frame *f;
 unsigned o, y;
 size_t need;
 int ok;
 ub_pgs_slot_set(sl, UB_TS_BUSY);
 ub_pgs_prod_seek(s, k);
 f = pgs_decoder_frame(&s->dec);
 sl->session = s->gen; sl->set = k; sl->pts = s->idx[k].pts; sl->width = f->width; sl->height = f->height;
 sl->frame_rate = f->frame_rate; sl->n = 0;
 memset(&sl->box, 0, sizeof sl->box);
 for (o = 0; !f->empty && o < f->object_count && o < PGS_MAX_COMP_OBJECTS; o++)
  if (f->objects[o].drawn && f->objects[o].area.w && f->objects[o].area.h) { sl->area[sl->n++] = f->objects[o].area; sl->box = ub_pgs_union(sl->box, f->objects[o].area); }
 memcpy(sl->palette, f->palette, sizeof sl->palette);
 need = (size_t)sl->box.w * sl->box.h;
 if (need > sl->cap) {
  uint8_t *p = realloc(sl->pixels, need);
  if (!p) { ub_pgs_log("set %ld: no memory for its frame (%lu bytes): shown as nothing", k, (unsigned long)need); sl->n = 0; need = 0; }
  else { sl->pixels = p; sl->cap = need; }
 }
 for (y = 0; need && y < sl->box.h; y++)
  memcpy(sl->pixels + (size_t)y * sl->box.w, f->pixels + (size_t)(sl->box.y + y) * f->stride + sl->box.x, sl->box.w);
 if (ub_pgs_rate_mhz(f->frame_rate)) __atomic_store_n(&ub_pgs_prod.rate_mhz, ub_pgs_rate_mhz(f->frame_rate), __ATOMIC_RELAXED);
#ifdef UB_HOST_TEST
 if (ub_pgs_publish_hook) ub_pgs_publish_hook();
#endif
 pthread_mutex_lock(&ub_pgs_ctl.lock);       /* publication linearized with the session's retirement */
 ok = ub_pgs_ctl.gen == sl->session && ub_pgs_ctl.want;
 /* the presenter waits for it when it is the set wished for now, also when it became that one while it
  * was decoded as the set after (the live wish, read under the lock it is posted under) */
 waited = waited || (ub_pgs_prod.wish_session == sl->session && ub_pgs_prod.wish_set == k);
 ub_pgs_slot_set(sl, ok ? UB_TS_READY : UB_TS_FREE);
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 if (ok) { ub_pgs_prod.published++; if (waited && ub_pgs_src_wake_presenter) ub_pgs_src_wake_presenter(); }
}

/* One step of the decode thread: the session (open, index, line now, failures, as the worker's), then the
 * set the presenter wishes for and the one after it, each into a FREE slot. Returns the poll timeout
 * (ms; 0 again at once; -1 wait for a wake). */
static int ub_pgs_produce(void) {
 struct ub_pgs_session *s = &ub_pgs_sess;
 uint32_t gen, wsess;
 int want;
 long wset, wnext, k = -1;
 char path[UB_PGS_PATH_BYTES];
 unsigned i;
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 gen = ub_pgs_ctl.gen; want = ub_pgs_ctl.want;
 memcpy(path, ub_pgs_ctl.path, sizeof path);
 wsess = ub_pgs_prod.wish_session; wset = ub_pgs_prod.wish_set; wnext = ub_pgs_prod.wish_next;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 if (!want) { if (s->gen) ub_pgs_session_end(s); ub_pgs_prod.pos = -1; ub_pgs_prod_trim(); return -1; }
 if (s->gen != gen) {
  int fail = ub_pgs_session_begin(s, gen, path);
  ub_pgs_prod.pos = -1; ub_pgs_prod_trim();
  pthread_mutex_lock(&ub_pgs_ctl.lock);
  if (fail) { s->failed = 1; if (ub_pgs_ctl.gen == gen) { ub_pgs_ctl.state = UB_PGS_FAILED; ub_pgs_ctl.failed_gen = gen; ub_pgs_ctl.fail_code = fail; } }
  else if (ub_pgs_ctl.gen == gen) ub_pgs_ctl.ready_gen = gen;   /* the readiness receipt: before the index */
  pthread_mutex_unlock(&ub_pgs_ctl.lock);
 }
 if (s->failed) return -1;
 if (!s->index_done) {
  size_t n0 = s->n;
  ub_pgs_index_step(s);
  if (s->n != n0 && ub_pgs_src_wake_presenter) ub_pgs_src_wake_presenter();   /* more sets choosable: the presenter looks again */
  if (s->index_unreadable) {
   s->failed = 1;
   pthread_mutex_lock(&ub_pgs_ctl.lock);
   if (ub_pgs_ctl.gen == gen) { ub_pgs_ctl.state = UB_PGS_FAILED; ub_pgs_ctl.failed_gen = gen; ub_pgs_ctl.fail_code = s->index_fail; }
   pthread_mutex_unlock(&ub_pgs_ctl.lock);
   return -1;
  }
 } else ub_pgs_line_serve(s);
 /* what the presenter wishes for, the set it wants first */
 if (wsess == gen) {
  if (wset >= 0 && (size_t)wset < s->n && !ub_pgs_prod_held(gen, wset)) k = wset;
  else if (wnext >= 0 && (size_t)wnext < s->n && !ub_pgs_prod_held(gen, wnext)) k = wnext;
 }
#ifdef UB_HOST_TEST
 if (k >= 0 && ub_pgs_decode_hook) { int late = ub_pgs_decode_hook(k); if (late > 0) return late; }
#endif
 for (i = 0; k >= 0 && i < UB_PGS_SLOTS; i++)
  if (ub_pgs_slot_state(&ub_pgs_prod.slot[i]) == UB_TS_FREE) { ub_pgs_prod_make(s, i, k, k == wset); k = -2; }
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 if (ub_pgs_ctl.gen == gen) {
  ub_pgs_ctl.state = ub_pgs_ctl.failed_gen == gen ? UB_PGS_FAILED : s->index_done ? UB_PGS_READY : UB_PGS_INDEXING;
  ub_pgs_ctl.line_ready = ub_pgs_line_ok(s);
  ub_pgs_ctl.sets = (uint32_t)s->n;
  ub_pgs_ctl.usable = s->usable;
  ub_pgs_ctl.content = s->content;
 }
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 return !s->index_done || k == -2 ? 0 : -1;   /* a set made: the other wish may be next */
}
/* The decode thread. */
__attribute__((unused)) static void *ub_pgs_producer(void *unused) {
 (void)unused;
 for (;;) {
  uint32_t seen = ub_precision_wake_generation(&ub_pgs_wake);
  int timeout = ub_pgs_produce(), fd = ub_precision_wake_fd(&ub_pgs_wake);
  struct pollfd p;
  if (!timeout) continue;
  if (ub_precision_wake_generation(&ub_pgs_wake) != seen) { ub_precision_wake_drain(&ub_pgs_wake); continue; }
  if (fd >= 0) {
   p.fd = fd; p.events = POLLIN; p.revents = 0;
   (void)poll(&p, 1, timeout);
   ub_precision_wake_drain(&ub_pgs_wake);
  } else usleep(20000);
 }
 return 0;
}

/* PGS's own estimator as the presenter's clock (PGS does not read the clock thread's snapshot):
 * the estimate the worker plans with; ub_clk_playing then ages PLAYING as the worker does. */
__attribute__((unused)) static int ub_pgs_clock_snap(struct ub_clock_snap *io) {
 int want;
 memset(io, 0, sizeof *io);
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 want = ub_pgs_ctl.want;
 io->flags = (ub_pgs_ctl.clock_valid ? UB_CLK_VALID : 0u) | (ub_pgs_ctl.clock_playing ? UB_CLK_PLAYING : 0u);
 if (ub_pgs_ctl.clock_valid && ub_pgs_ctl.clock_lane)   /* the lane's provenance and pause */
  io->flags |= UB_CLK_PRECISE | (ub_pgs_ctl.clock_paused ? UB_CLK_PAUSED : 0u);
 io->ticks_lo = (uint32_t)ub_pgs_ctl.clock_ticks; io->ticks_hi = (uint32_t)(ub_pgs_ctl.clock_ticks >> 32);
 io->stamp_lo = (uint32_t)ub_pgs_ctl.clock_stamp; io->stamp_hi = (uint32_t)(ub_pgs_ctl.clock_stamp >> 32);
 io->arrived_lo = (uint32_t)ub_pgs_ctl.clock_arrived; io->arrived_hi = (uint32_t)(ub_pgs_ctl.clock_arrived >> 32);
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 if (want) {                                      /* the recording's reader evaluation of PGS */
  uint32_t ev[6] = {io->flags & UB_CLK_VALID ? 1u : 0u, io->flags & UB_CLK_PLAYING ? 1u : 0u, io->ticks_lo, io->ticks_hi, io->stamp_lo, io->stamp_hi};
  UB_CLOCK_REC(UB_CREC_EVAL_PGS, ev, sizeof ev, ub_pgs_ms());
 }
 return 0;
}

/* ------------------------------------------------------------------ the presenter side */
/* What the presenter measured of the commit that just landed: struct ub_pgs_landing (engines.h). */
static int (*ub_pgs_src_landing)(struct ub_pgs_landing *out);   /* the host's; 0 filled */

static struct ub_pgs_src {
 uint32_t session;                        /* the bound engine session (ub_pgs_ctl.gen), 0 none */
 long cur;                                /* the set the screen stands at (stage 1's position), -1 none */
 int shown_slot;                          /* the SHOWN slot, -1 none */
 int32_t shown_tag;                       /* what the window shows: 0 nothing, -1 unknown (a commit not sent) */
 int shown_level;
 uint32_t chosen_gen;                     /* the D generation of the last choice (a new one: chosen afresh) */
 /* the commit of the last prepare() */
 int32_t commit_tag;                      /* -1 none */
 int commit_slot, commit_asked, commit_timed, commit_level;
 long commit_set;
 uint32_t commit_gen;                     /* the D generation it was chosen with */
 int64_t commit_due, commit_at, commit_stamp;
 struct ub_pgs_scale scale;
 struct ub_pgs_commit commits[64];        /* the timed commits (stage 1's ring) */
 uint32_t ncommits, dropped;
} ub_pgs_src = {.cur = -1, .shown_slot = -1, .commit_tag = -1, .commit_slot = -1, .commit_set = -1};

/* The engine as one consistent view (ub_pgs_ctl.lock held by the caller). */
struct ub_pgs_view {
 uint32_t gen, sync_gen;
 int want, level, clock_valid, playing;
 int32_t sync_ms;
 uint64_t ticks, stamp, now;
 int64_t sub_now;
};
static void ub_pgs_view_locked(struct ub_pgs_view *v) {
 v->now = ub_pgs_ms();
 v->gen = ub_pgs_ctl.gen; v->sync_gen = ub_pgs_ctl.sync_gen; v->want = ub_pgs_ctl.want; v->level = ub_pgs_ctl.level;
 v->sync_ms = ub_pgs_ctl.sync_ms; v->clock_valid = ub_pgs_ctl.clock_valid; v->ticks = ub_pgs_ctl.clock_ticks; v->stamp = ub_pgs_ctl.clock_stamp;
 v->playing = ub_pgs_ctl.clock_playing && v->now <= ub_pgs_ctl.clock_arrived + UB_PGS_STALE_MS && v->now <= v->stamp + UB_PGS_EXTRAPOLATE_MS;
 v->sub_now = ub_pgs_media_pts(v->ticks, v->stamp, v->playing, v->sync_ms, v->now);
}
/* The index is the bound session's (ub_pgs_ctl.lock held). */
static int ub_pgs_src_indexed(const struct ub_pgs_view *v) { return v->want && v->gen == ub_pgs_src.session && ub_pgs_sess.gen == v->gen && ub_pgs_sess.idx; }
/* A set changes nothing when nothing is on screen: an empty set, or a palette for a composition without
 * objects (lock held). */
static int ub_pgs_src_noop(long k) { return k < 0 || (ub_pgs_sess.idx[k].flags & (PGS_IDX_EMPTY | PGS_IDX_PALETTE_UPDATE)) || !ub_pgs_sess.idx[k].objects; }
/* The next set whose picture differs from what the set after `from` leaves (lock held): the one after it,
 * skipping sets that change nothing while nothing is on screen. -1 none. */
static long ub_pgs_src_after(long from, int nothing_shown) {
 long k = from + 1;
 while (nothing_shown && (size_t)k < ub_pgs_sess.n && ub_pgs_src_noop(k)) k++;
 return (size_t)k < ub_pgs_sess.n ? k : -1;
}
static int ub_pgs_src_slot_of(long set) {
 unsigned i;
 for (i = 0; i < UB_PGS_SLOTS; i++) {
  const struct ub_pgs_slot *sl = &ub_pgs_prod.slot[i];
  uint32_t st = ub_pgs_slot_state(sl);
  if ((st == UB_TS_READY || st == UB_TS_SHOWN) && sl->session == ub_pgs_src.session && sl->set == set) return (int)i;
 }
 return -1;
}
static struct ub_rect ub_pgs_src_screen(const struct ub_pgs_slot *sl, unsigned o) { return ub_pgs_rect(ub_pgs_to_screen(sl->width, sl->height, sl->area[o])); }
/* Records the commit of the last prepare(): tag, slot (-1 none), set, and what stage 1 keeps of it. */
static int32_t ub_pgs_src_commit(int32_t tag, int slot, long set, const struct ub_pgs_view *v, int timed, int64_t due, struct ub_rect *dirty, unsigned *n) {
 unsigned o;
 ub_pgs_src.commit_tag = tag; ub_pgs_src.commit_slot = slot; ub_pgs_src.commit_set = set; ub_pgs_src.commit_asked = 0;
 ub_pgs_src.commit_timed = timed; ub_pgs_src.commit_level = v->level; ub_pgs_src.commit_gen = v->sync_gen;
 ub_pgs_src.commit_due = due; ub_pgs_src.commit_at = (int64_t)v->now; ub_pgs_src.commit_stamp = (int64_t)v->stamp;
 *n = 0;
 for (o = 0; slot >= 0 && o < ub_pgs_prod.slot[slot].n && *n < UB_MAX_RECTS; o++) dirty[(*n)++] = ub_pgs_src_screen(&ub_pgs_prod.slot[slot], o);
 return tag;
}

/* The frame for subtitle time asked for as media time pts90 (D applied here): stage 1's choice. */
static int ub_pgs_src_prepare(void *ctx, int64_t pts90, struct ub_rect *dirty, unsigned *n) {
 struct ub_pgs_view v;
 long w = ub_pgs_src.cur, after = -1;
 int fresh, slot = -1, noop = 0, timed = 0, freed = 0, i;
 int64_t due = 0;
 uint32_t pts_w = 0, chosen0 = ub_pgs_src.chosen_gen;
 (void)ctx;
 *n = 0;
 ub_pgs_src.commit_tag = -1;
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 ub_pgs_view_locked(&v);
 if (!ub_pgs_src_indexed(&v) || !v.clock_valid) { pthread_mutex_unlock(&ub_pgs_ctl.lock); return v.want && v.gen == ub_pgs_src.session && ub_pgs_src.shown_tag >= 0 ? ub_pgs_src.shown_tag : -1; }
 fresh = v.sync_gen != ub_pgs_src.chosen_gen;   /* a new D: on the subtitle time itself, no tolerance */
 if (v.sub_now < 0) { if (ub_pgs_src.cur >= 0) { w = -1; ub_pgs_src.chosen_gen = v.sync_gen; } }
 else {
  int64_t t64 = fresh ? v.sub_now : ub_sync_sub90(pts90, v.sync_ms);
  uint32_t t = t64 < 0 ? 0 : t64 > 0xffffffffll ? 0xffffffffu : (uint32_t)t64;
  size_t start, want = pgs_index_find(ub_pgs_sess.idx, ub_pgs_sess.n, t, &start);
  ub_pgs_src.chosen_gen = v.sync_gen;
  if (want == ub_pgs_sess.n) w = -1;
  else if ((long)want != ub_pgs_src.cur) {
   w = (long)want;
   if (!fresh && ub_pgs_src.cur >= 0 && w < ub_pgs_src.cur && ub_pgs_sess.idx[ub_pgs_src.cur].pts > t &&
       ub_pgs_sess.idx[ub_pgs_src.cur].pts - t <= UB_PGS_EARLY_PTS) w = ub_pgs_src.cur;   /* committed ahead: still current */
  }
 }
 if (w >= 0) pts_w = ub_pgs_sess.idx[w].pts;
 noop = w < 0 || (ub_pgs_sess.idx[w].flags & PGS_IDX_EMPTY);
 timed = v.playing && w >= 0 && w == ub_pgs_src.cur + 1;
 if (timed) due = ub_pgs_due(pts_w, v.ticks, v.stamp, v.sync_ms);
 after = ub_pgs_src_after(w, noop && ub_pgs_src.shown_tag == 0);
 /* the wish: this set and the one after; READY slots of neither (and of older sessions) go */
 if (ub_pgs_prod.wish_session != ub_pgs_src.session || ub_pgs_prod.wish_set != (noop ? -1 : w) || ub_pgs_prod.wish_next != after) freed = 1;
 ub_pgs_prod.wish_session = ub_pgs_src.session; ub_pgs_prod.wish_set = noop ? -1 : w; ub_pgs_prod.wish_next = after;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 for (i = 0; i < (int)UB_PGS_SLOTS; i++) {
  struct ub_pgs_slot *sl = &ub_pgs_prod.slot[i];
  if (ub_pgs_slot_state(sl) != UB_TS_READY) continue;
  if (ub_ts_older(sl->session, ub_pgs_src.session) || (sl->session == ub_pgs_src.session && sl->set != w && sl->set != after)) {
   ub_pgs_slot_set(sl, UB_TS_FREE);
   freed = 1;
  }
 }
 if (freed) ub_pgs_kick();                        /* a new wish, or a slot for it */
 if (noop) {
  if (ub_pgs_src.shown_tag == 0) {                /* nothing on screen: nothing to send, the position moves */
   if (ub_pgs_src.shown_slot >= 0) { ub_pgs_slot_set(&ub_pgs_prod.slot[ub_pgs_src.shown_slot], UB_TS_FREE); ub_pgs_src.shown_slot = -1; ub_pgs_kick(); }
   ub_pgs_src.cur = w;
   return 0;
  }
  return ub_pgs_src_commit(0, -1, w, &v, timed, due, dirty, n);   /* a clear */
 }
 slot = ub_pgs_src_slot_of(w);
 if (slot < 0) {                                  /* not decoded yet: the producer's publication wakes the presenter */
  for (i = 0; i < (int)UB_PGS_SLOTS; i++)         /* the set wanted now first: every other READY slot goes */
   if (ub_pgs_slot_state(&ub_pgs_prod.slot[i]) == UB_TS_READY) ub_pgs_slot_set(&ub_pgs_prod.slot[i], UB_TS_FREE);
  ub_pgs_kick();
  ub_pgs_src.chosen_gen = chosen0;                /* a new D still chooses afresh once the set is there (stage 1 decoded in its step) */
  return -2;
 }
 if (!ub_pgs_prod.slot[slot].n) {                 /* composed to nothing: a clear */
  if (ub_pgs_src.shown_tag == 0) { ub_pgs_src.cur = w; return 0; }
  return ub_pgs_src_commit(0, slot, w, &v, timed, due, dirty, n);
 }
 if (w == ub_pgs_src.cur && ub_pgs_src.shown_tag == (int32_t)(1 + slot)) {
  if (v.level == ub_pgs_src.shown_level) return ub_pgs_src.shown_tag;   /* no change */
  return ub_pgs_src_commit(ub_pgs_src.shown_tag, slot, w, &v, 0, 0, dirty, n);   /* a new level: redrawn */
 }
 return ub_pgs_src_commit((int32_t)(1 + slot), slot, w, &v, timed, due, dirty, n);
}
/* The next change the screen has to make, as media time: the set after the one the screen stands at while
 * `after` has not reached the set after that one (it is ahead, or due and not made yet: stage 1's staged
 * set, timed even when late); once `after` is a whole set or more past it, the first change after `after`.
 * Sets that change nothing while nothing is shown are skipped. So next_change(t) names the planned change
 * exactly when the frame chosen at t is that change (present.c's stage 1 step uses it to tell a timed
 * choice from a catch-up). */
static int ub_pgs_src_next_change(void *ctx, int64_t after, int64_t *pts90) {
 struct ub_pgs_view v;
 long k1, k2, k = -1;
 int nothing = ub_pgs_src.shown_tag == 0;
 (void)ctx;
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 ub_pgs_view_locked(&v);
 if (ub_pgs_src_indexed(&v) && ub_pgs_sess.n && (k1 = ub_pgs_src_after(ub_pgs_src.cur, nothing && ub_pgs_src_noop(ub_pgs_src.cur))) >= 0) {
  int64_t s64 = ub_sync_sub90(after, v.sync_ms);
  k2 = ub_pgs_src_after(k1, ub_pgs_src_noop(k1));
  if (k2 < 0 || s64 < (int64_t)ub_pgs_sess.idx[k2].pts) k = k1;
  else {
   size_t start, f = pgs_index_find(ub_pgs_sess.idx, ub_pgs_sess.n, s64 > 0xffffffffll ? 0xffffffffu : (uint32_t)s64, &start);
   k = ub_pgs_src_after((long)f, ub_pgs_src_noop((long)f));
  }
 }
 if (k >= 0) *pts90 = ub_sync_title90(ub_pgs_sess.idx[k].pts, v.sync_ms);
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 return k >= 0 ? 0 : -1;
}
static int ub_pgs_src_draw(void *ctx, const struct ub_present_caps *caps, struct ub_surface *surf, struct ub_rect *out, unsigned *n) {
 int i = ub_pgs_src.commit_slot;
 (void)ctx; (void)caps;
 *n = 0;
 if (i >= 0 && ub_pgs_src.commit_tag > 0) {
  const struct ub_pgs_slot *sl = &ub_pgs_prod.slot[i];
  uint32_t st = ub_pgs_slot_state(sl), argb[256];
  struct ub_pgs_lut8 l;
  unsigned o;
  if ((st != UB_TS_READY && st != UB_TS_SHOWN) || sl->session != ub_pgs_src.session || sl->set != ub_pgs_src.commit_set) return -1;
  l.px = sl->pixels; l.stride = sl->box.w; l.at = sl->box; l.width = sl->width; l.height = sl->height;
  ub_pgs_palette_argb(sl->palette, sl->width, sl->height, (unsigned)ub_pgs_src.commit_level, argb);
  for (o = 0; o < sl->n && *n < UB_MAX_RECTS; o++) {
   struct pgs_rect r = ub_pgs_to_screen(sl->width, sl->height, sl->area[o]);
   ub_pgs_expand_lut8(&ub_pgs_src.scale, surf->pixels, &l, argb, r);
   out[(*n)++] = ub_pgs_rect(r);
  }
 }
 if (ub_pgs_compose_hook) ub_pgs_compose_hook();  /* a test charges simulated compose time, a clear's included */
 return 0;
}
/* Right before the send: the frame is still the session's and chosen with today's D (stage 1's commit check). */
static int ub_pgs_src_still(void *ctx, int32_t tag) {
 int ok;
 (void)ctx; (void)tag;
 ub_pgs_src.commit_asked = 1;
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 ok = ub_pgs_ctl.want && ub_pgs_ctl.gen == ub_pgs_src.session && ub_pgs_ctl.sync_gen == ub_pgs_src.commit_gen;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 return ok;
}
/* A timed commit in stage 1's ring and its "commit set" log line. */
static void ub_pgs_src_record(const struct ub_pgs_landing *g, int landed, unsigned objects) {
 struct ub_pgs_commit *c = &ub_pgs_src.commits[ub_pgs_src.ncommits++ & 63u];
 int64_t due = ub_pgs_src.commit_due, flush = landed ? g->flushed : g->done;
 uint32_t pts = 0, lmin, lmax;
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 if (ub_pgs_sess.gen == ub_pgs_src.session && ub_pgs_src.commit_set >= 0 && (size_t)ub_pgs_src.commit_set < ub_pgs_sess.n) pts = ub_pgs_sess.idx[ub_pgs_src.commit_set].pts;
 lmin = ub_pgs_ctl.clock_late_min; lmax = ub_pgs_ctl.clock_late_max;
 if (g->target) { ub_pgs_ctl.clock_late_min = 0xffffffffu; ub_pgs_ctl.clock_late_max = 0; }
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 c->set = (uint32_t)ub_pgs_src.commit_set; c->pts = pts; c->due = due; c->flush = flush; c->done = g->done; c->target = g->target; c->plan = g->plan;
 if (g->target)
  ub_pgs_log("commit set %ld pts %u objects %u: due %lld, flush %+lld ms, done %+lld ms (compose %llu, sync %llu, vsync %+lld ms from due, landed %+lld ms from it, sent %+lld ms from plan, lead %d us, x errors %u; woke %+lld ms from plan, sample %llu ms old, samples arrive %u-%u ms after their stamp)",
             ub_pgs_src.commit_set, pts, objects, (long long)due, (long long)(flush - due), (long long)(g->done - due),
             (unsigned long long)(g->written - g->began), (unsigned long long)(g->done - flush), (long long)(g->target - due),
             (long long)(g->done - g->target), (long long)(flush - g->plan), (int)g->lead_us, g->x_errors,
             (long long)(ub_pgs_src.commit_at - g->wake), (unsigned long long)(ub_pgs_src.commit_at > ub_pgs_src.commit_stamp ? ub_pgs_src.commit_at - ub_pgs_src.commit_stamp : 0),
             lmin == 0xffffffffu ? 0u : lmin, lmax);
 else
  ub_pgs_log("commit set %ld pts %u objects %u: due %lld, flush %+lld ms, done %+lld ms (compose %llu, sync %llu, lead %u ms, no vsync lock, x errors %u)",
             ub_pgs_src.commit_set, pts, objects, (long long)due, (long long)(flush - due), (long long)(g->done - due),
             (unsigned long long)(g->written - g->began), (unsigned long long)(g->done - flush), g->cost_ms, g->x_errors);
}
static void ub_pgs_src_shown(void *ctx, int32_t tag, int result, int64_t landed_ms) {
 struct ub_pgs_landing g;
 (void)ctx;
 if (tag != ub_pgs_src.commit_tag || !ub_pgs_src.commit_asked) {
  /* not a commit of ours that went to the send: the frame on screen retired (the viewer's Off: it is
   * READY again, On shows it at once), or a frame chosen while hidden (the position moves to it; kept
   * READY until a later choice passes it) */
  if (result != UB_SHOWN_ABANDONED) return;
  if (tag > 0 && tag == ub_pgs_src.shown_tag) {
   if (ub_pgs_src.shown_slot >= 0) ub_pgs_slot_set(&ub_pgs_prod.slot[ub_pgs_src.shown_slot], UB_TS_READY);
   ub_pgs_src.shown_slot = -1; ub_pgs_src.shown_tag = 0;
  } else if (tag == ub_pgs_src.commit_tag && ub_pgs_src.commit_set >= 0) ub_pgs_src.cur = ub_pgs_src.commit_set;
  ub_pgs_src.commit_tag = -1;
  return;
 }
 memset(&g, 0, sizeof g);
 if (ub_pgs_src_landing) (void)ub_pgs_src_landing(&g);
 if (result == UB_SHOWN_LANDED) {
  int s = ub_pgs_src.commit_slot;
  g.done = landed_ms;
  unsigned objects = s >= 0 ? (unsigned)ub_pgs_prod.slot[s].n : 0u;   /* read before the slot can go FREE */
  if (s != ub_pgs_src.shown_slot) {
   if (ub_pgs_src.shown_slot >= 0) ub_pgs_slot_set(&ub_pgs_prod.slot[ub_pgs_src.shown_slot], UB_TS_FREE);
   if (s >= 0 && tag > 0) ub_pgs_slot_set(&ub_pgs_prod.slot[s], UB_TS_SHOWN);
   else if (s >= 0) ub_pgs_slot_set(&ub_pgs_prod.slot[s], UB_TS_FREE);   /* an empty set, cleared */
   ub_pgs_src.shown_slot = tag > 0 ? s : -1;
  }
  ub_pgs_src.cur = ub_pgs_src.commit_set; ub_pgs_src.shown_tag = tag; ub_pgs_src.shown_level = ub_pgs_src.commit_level;
  if (ub_pgs_src.commit_timed) ub_pgs_src_record(&g, 1, objects);
  else if (ub_pgs_src.commit_set >= 0 || tag == 0)
   ub_pgs_log("present set %ld level=%d objects=%u rc=0 in %llu ms (%s, x errors %u)", ub_pgs_src.commit_set, ub_pgs_src.commit_level,
              objects, (unsigned long long)(landed_ms - ub_pgs_src.commit_at), "catch-up",
              g.x_errors);
  ub_pgs_kick();                                   /* a slot may be free: the producer goes on */
 } else {
  /* not sent (a new D, a stop, Off at the authorisation) or refused by the backend: the window holds what
   * the screen does not show, so whatever is chosen next goes out, the same frame included */
  ub_pgs_src.shown_tag = -1;
  ub_pgs_src.cur = ub_pgs_src.commit_set;         /* stage 1's position moved with its choice: the retry is a catch-up */
  if (result == UB_SHOWN_ABANDONED) { ub_pgs_src.dropped++; ub_pgs_log("frame for D generation %u dropped: D changed", ub_pgs_src.commit_gen); }
  else ub_pgs_log("present set %ld failed (x errors %u)", ub_pgs_src.commit_set, g.x_errors);
  unsigned objects = ub_pgs_src.commit_slot >= 0 ? (unsigned)ub_pgs_prod.slot[ub_pgs_src.commit_slot].n : 0u;   /* still held */
  if (ub_pgs_src.commit_timed && result == UB_SHOWN_FAILED) ub_pgs_src_record(&g, 1, objects);   /* sent: its flush and done */
  else if (ub_pgs_src.commit_timed) { g.done = (int64_t)ub_pgs_ms(); ub_pgs_src_record(&g, 0, objects); }   /* not sent */
 }
 ub_pgs_src.commit_tag = -1; ub_pgs_src.commit_asked = 0;
}
/* Every READY or SHOWN slot of a session not newer than `session` (wrap-safe) goes FREE. */
static void ub_pgs_src_free_sessions(uint32_t session) {
 unsigned i;
 for (i = 0; i < UB_PGS_SLOTS; i++) {
  struct ub_pgs_slot *sl = &ub_pgs_prod.slot[i];
  uint32_t st = ub_pgs_slot_state(sl);
  if ((st == UB_TS_READY || st == UB_TS_SHOWN) && !ub_ts_older(session, sl->session)) ub_pgs_slot_set(sl, UB_TS_FREE);
 }
}
static void ub_pgs_src_reset(uint32_t session) {
 ub_pgs_src.session = session; ub_pgs_src.cur = -1; ub_pgs_src.shown_slot = -1; ub_pgs_src.shown_tag = 0; ub_pgs_src.shown_level = 0;
 ub_pgs_src.chosen_gen = 0;                       /* the first choice of a binding is on the subtitle time itself */
 ub_pgs_src.commit_tag = -1; ub_pgs_src.commit_slot = -1; ub_pgs_src.commit_set = -1; ub_pgs_src.commit_asked = 0;
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 ub_pgs_prod.wish_session = session; ub_pgs_prod.wish_set = -1; ub_pgs_prod.wish_next = -1;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 ub_pgs_kick();
}
/* The presenter binds engine session `session`: slots of older sessions go (a newer one's stays). */
static void ub_pgs_src_bind(void *ctx, uint32_t session) {
 (void)ctx;
 ub_pgs_src_free_sessions(session - 1u);
 ub_pgs_src_reset(session);
 ub_pgs_src.ncommits = 0; ub_pgs_src.dropped = 0;
}
/* The presenter retires the bound session k: every READY or SHOWN slot of a session <= k goes FREE. */
static void ub_pgs_src_release(void *ctx) {
 (void)ctx;
 if (ub_pgs_src.session) ub_pgs_src_free_sessions(ub_pgs_src.session);
 if (ub_pgs_src.session) ub_pgs_log("source released: %u timed commits, %u dropped", ub_pgs_src.ncommits, ub_pgs_src.dropped);
 ub_pgs_src_reset(0);
}
/* The stream's content rate (its PCS), for the grid's prior. */
static int ub_pgs_src_rate_hint(void *ctx, uint32_t *mhz) { (void)ctx; *mhz = __atomic_load_n(&ub_pgs_prod.rate_mhz, __ATOMIC_RELAXED); return *mhz ? 0 : -1; }
__attribute__((unused)) static const struct ub_source_ops ub_pgs_source_ops = {
 sizeof(struct ub_source_ops), ub_pgs_src_next_change, ub_pgs_src_prepare, ub_pgs_src_draw, 0, 0, 0,
 ub_pgs_src_bind, ub_pgs_src_still, ub_pgs_src_shown, ub_pgs_src_release, ub_pgs_src_rate_hint
};
#endif
