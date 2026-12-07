/* The one presenter's core (hosts/bdplay/present/present.c) against a fake backend,
 * a fake clock and fake sources, stepped inline on a simulated clock (one thread is the presenter), except
 * the waiter cases, which run the real presenter thread or a second thread for a writer.
 *
 * Every fake backend call, source operation and log line checks that the presenter holds no lock of its own
 * (S4, PR21). Cases: PR1-PR11, PR4b, PR5b, PR5c, PR5d, PR6b, PR6c, PR8, PR8b, PR14, PR14b, PR21, V1-V6, R1-R5,
 * and the re-entrancy rule (a source operation calling ub_pres_* is refused). */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#include "hosts/bdplay/present/present.c"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define CHECK(c) do { if (!(c)) { printf("presenter_test FAILED: %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
static unsigned cases;

/* ------------------------------------------------------------ the fake backend */
static uint64_t sim_ms = 100000;
static int real_time;
static uint64_t f_now(void) {
 if (real_time) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u; }
 return sim_ms;
}
static char xlog[4096];
static void xl(const char *s) { CHECK(!ub_pres_locks_held()); if (strlen(xlog) + strlen(s) + 2 < sizeof xlog) { strcat(xlog, s); strcat(xlog, " "); } }
static int f_open_rc, f_confirm_rc[8], f_confirm_i, f_bare_rc, f_reconnect_rc, f_submit_rc;
static int f_open, f_mapped, f_taught, f_untaught, f_submits, f_clears;
static void (*f_in_begin)(void), (*f_in_submit)(void), (*f_in_confirm)(void), (*f_in_wait)(void), (*f_before_x)(void);
static int f_waits, f_bounds;
static int fx_caps(void *p, struct ub_present_caps *c) { (void)p; memset(c, 0, sizeof *c); c->size = sizeof *c; c->max_rects = UB_MAX_RECTS; return 0; }
static int fx_open(void *p) { (void)p; xl("open"); if (f_open_rc) return f_open_rc; f_open = 1; return 0; }
static int fx_close(void *p) { (void)p; xl("close"); f_open = 0; f_mapped = 0; return 0; }
static int fx_show(void *p, int on) { (void)p; xl(on ? "map" : "unmap"); f_mapped = on; return 0; }
static int fx_begin(void *p, const struct ub_rect *d, unsigned n, struct ub_surface *s) {
 static uint8_t px[16];
 (void)p; (void)d; (void)n;
 xl("begin"); if (f_in_begin) { void (*f)(void) = f_in_begin; f_in_begin = 0; f(); }
 s->pixels = px; s->stride = 4; s->width = s->height = 2; s->format = UB_FORMAT_ARGB32;
 return 0;
}
static int fx_abort(void *p) { (void)p; xl("abort"); return 0; }
static int fx_submit(void *p, const struct ub_rect *r, unsigned n, int64_t frame, int po, uint32_t tag) {
 (void)p; (void)r; (void)frame; (void)po;
 if (f_before_x) { void (*f)(void) = f_before_x; f_before_x = 0; f(); }   /* authorised, before the first X call */
 xl(tag ? "submit" : "clear");
 if (tag && !f_submit_rc) f_mapped = 1;            /* a send with content maps the window (as DAVEX) */
 if (f_in_submit) { void (*f)(void) = f_in_submit; f_in_submit = 0; f(); }   /* inside its XSync */
 if (tag) f_submits++; else f_clears++;
 (void)n;
 return f_submit_rc;
}
static int fx_landed(void *p, int *st, int64_t *fr, int64_t *us) { (void)p; *st = 0; *fr = -1; *us = 0; return 0; }
static int fx_pal(void *p, const struct ub_palette *pal) { (void)p; (void)pal; return 0; }
static const struct ub_present_ops fx_ops = {sizeof(struct ub_present_ops), fx_caps, fx_open, fx_close, fx_begin, fx_pal,
                                             fx_submit, fx_landed, fx_show, fx_abort};
static int fx_confirm(void *p) {
 int rc;
 (void)p; xl("confirm");
 if (f_in_confirm) { void (*f)(void) = f_in_confirm; f_in_confirm = 0; f(); }
 rc = f_confirm_i < 8 ? f_confirm_rc[f_confirm_i++] : 0;
 if (!rc) f_mapped = 0;
 return rc;
}
static int fx_bare(void *p) { (void)p; xl("bare"); return f_bare_rc; }
static int fx_reconnect(void *p) { (void)p; xl("reconnect"); return f_reconnect_rc; }
/* the clock: playing, media time = sim time + offset (90 kHz), its own gen and playback */
static int64_t media_off_ms = 0;
static uint32_t clk_gen = 1, clk_play = 1, clk_valid = 1, clk_paused;
/* 0 the lane (precise, arriving now); CLK_DRAW a whole-second Draw time (clk_hold_ms of media
 * read at clk_hold_at, the lane not asked); CLK_LANE_PAUSED the lane's paused sample read at clk_hold_at;
 * CLK_LANE_HELD the lane's last moving sample (clk_hold_ms read at clk_hold_at, still fresh) */
enum { CLK_LANE, CLK_DRAW, CLK_LANE_PAUSED, CLK_LANE_HELD };
static int clk_mode;
static uint64_t clk_hold_ms, clk_hold_at;
static int fx_clock(struct ub_clock_snap *io, uint32_t play_gen, uint32_t kind) {
 (void)kind;
 uint64_t now = f_now(), m = (uint64_t)((int64_t)now + media_off_ms);
 CHECK(!ub_pres_locks_held());
 if (play_gen != clk_play) { memset(io, 0, sizeof *io); return -1; }
 memset(io, 0, sizeof *io);
 io->gen = clk_gen; io->play_gen = clk_play;
 io->flags = clk_valid ? UB_CLK_VALID | UB_CLK_PRECISE | UB_CLK_FRESH | (clk_paused ? UB_CLK_PAUSED : UB_CLK_PLAYING) : 0;
 io->ticks_lo = (uint32_t)(m * 45u); io->stamp_lo = (uint32_t)now; io->arrived_lo = (uint32_t)now;
 if (clk_valid && clk_mode != CLK_LANE) {
  io->flags = UB_CLK_VALID | (clk_mode == CLK_LANE_PAUSED ? UB_CLK_PRECISE | UB_CLK_PAUSED :
                               clk_mode == CLK_LANE_HELD ? UB_CLK_PRECISE | UB_CLK_FRESH | UB_CLK_PLAYING : 0u);
  io->ticks_lo = (uint32_t)(clk_hold_ms * 45u); io->stamp_lo = io->arrived_lo = (uint32_t)clk_hold_at;
 }
 return 0;
}
static void fx_plan(void *p, uint32_t kind, int64_t due, int64_t *wake, int64_t *frame) { (void)p; (void)kind; CHECK(!ub_pres_locks_held()); *wake = due - 5; *frame = 7; }
static void fx_land(void *p, uint32_t kind, int taught) { (void)p; (void)kind; CHECK(!ub_pres_locks_held()); if (taught) f_taught++; else f_untaught++; }
static int f_probe_left;
static int fx_probe(void *p, uint32_t kind, int64_t dl) { (void)p; (void)kind; (void)dl; CHECK(!ub_pres_locks_held()); if (!f_probe_left) return -1; f_probe_left--; xl("probe"); return 0; }
static uint32_t f_hint;
static void fx_hint(void *p, uint32_t mhz) { (void)p; f_hint = mhz; }
/* the planned send: the pixels are written (begin came first), nothing sent yet */
static void fx_wait(void *p, const struct ub_rect *w, unsigned n, int64_t frame) {
 (void)p; (void)frame; CHECK(n <= UB_MAX_RECTS && (!n || w)); CHECK(!ub_pres_locks_held()); xl("wait"); f_waits++;
 if (f_in_wait) { void (*f)(void) = f_in_wait; f_in_wait = 0; f(); }
}
static void fx_bound(void *p, uint32_t kind) { (void)p; (void)kind; CHECK(!ub_pres_locks_held()); f_bounds++; }
/* the presenter's log lines (any thread; never under the presenter's own lock) */
static pthread_mutex_t plog_lock = PTHREAD_MUTEX_INITIALIZER;
static char plog[8192];
static void fx_log(const char *fmt, ...) {
 char line[512];
 va_list ap;
 CHECK(!ub_pres_locks_held());
 va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
 pthread_mutex_lock(&plog_lock);
 if (strlen(plog) + strlen(line) + 2 < sizeof plog) { strcat(plog, line); strcat(plog, "|"); }
 pthread_mutex_unlock(&plog_lock);
}
static int plog_has(const char *s) { int r; pthread_mutex_lock(&plog_lock); r = strstr(plog, s) != 0; pthread_mutex_unlock(&plog_lock); return r; }
static void plog_clear(void) { pthread_mutex_lock(&plog_lock); plog[0] = 0; pthread_mutex_unlock(&plog_lock); }
static const struct ub_pres_rt rt = {&fx_ops, 0, fx_confirm, fx_bare, fx_reconnect, fx_clock, fx_plan, fx_wait, fx_land, fx_bound, fx_probe, fx_hint, 0, f_now, 0, fx_log};

/* ------------------------------------------------------------ fake sources */
struct cue { int64_t start, end; int preview; };   /* ms of media time */
struct fsrc {
 const struct cue *cues; unsigned n;
 uint32_t session, binds, releases, seeks;
 int still;                          /* still() answers this */
 int32_t last_shown, last_landed; int last_result, shown_calls, abandoned;
 void (*in_still)(void);
 void (*in_prepare)(void);
};
static int32_t fs_tag_at(struct fsrc *s, int64_t pts90) {
 unsigned i;
 for (i = 0; i < s->n; i++) if (pts90 >= s->cues[i].start * 90 && pts90 < s->cues[i].end * 90) return (int32_t)(1 + i) | (s->cues[i].preview ? (int32_t)UB_TAG_PREVIEW : 0);
 return 0;
}
static int fs_next(void *c, int64_t after, int64_t *pts) {
 struct fsrc *s = c; unsigned i; int64_t best = -1;
 CHECK(!ub_pres_locks_held());
 for (i = 0; i < s->n; i++) {
  if (s->cues[i].start * 90 > after && (best < 0 || s->cues[i].start * 90 < best)) best = s->cues[i].start * 90;
  if (s->cues[i].end * 90 > after && (best < 0 || s->cues[i].end * 90 < best)) best = s->cues[i].end * 90;
 }
 if (best < 0) return -1;
 *pts = best; return 0;
}
static int fs_prepare(void *c, int64_t pts, struct ub_rect *d, unsigned *n) {
 struct fsrc *s = c;
 CHECK(!ub_pres_locks_held());
 if (s->in_prepare) { void (*f)(void) = s->in_prepare; s->in_prepare = 0; f(); }
 {int32_t tag = fs_tag_at(s, pts);
  *n = tag != s->last_landed;                        /* only what changes against the shown frame */
  d[0] = (struct ub_rect){0, 900, 1920, 100};
  return tag;}
}
static int fs_draw(void *c, const struct ub_present_caps *caps, struct ub_surface *sf, struct ub_rect *out, unsigned *n) {
 (void)c; (void)caps; (void)sf; CHECK(!ub_pres_locks_held());
 out[0] = (struct ub_rect){0, 900, 1920, 100}; *n = 1; return 0;
}
static void fs_seek(void *c, int64_t pts) { (void)pts; ((struct fsrc *)c)->seeks++; }
static void fs_bind(void *c, uint32_t session) { struct fsrc *s = c; CHECK(!ub_pres_locks_held()); s->session = session; s->binds++; }
static int fs_still(void *c, int32_t tag) { struct fsrc *s = c; (void)tag; if (s->in_still) { void (*f)(void) = s->in_still; s->in_still = 0; f(); } return s->still; }
static void fs_shown(void *c, int32_t tag, int r, int64_t at) {
 struct fsrc *s = c; (void)at;
 s->last_shown = tag; s->last_result = r; s->shown_calls++;
 if (r == UB_SHOWN_ABANDONED) { s->abandoned++; if (tag == s->last_landed) s->last_landed = -1; }
 if (r == UB_SHOWN_LANDED) s->last_landed = tag;
}
static void fs_release(void *c) { ((struct fsrc *)c)->releases++; ((struct fsrc *)c)->last_landed = -1; }
static int fs_hint(void *c, uint32_t *mhz) { (void)c; *mhz = 23976; return 0; }
static const struct ub_source_ops fs_ops = {sizeof(struct ub_source_ops), fs_next, fs_prepare, fs_draw, fs_seek, 0, 0,
                                            fs_bind, fs_still, fs_shown, fs_release, fs_hint};
static const struct cue film[] = {{1000, 2000, 0}, {3000, 4000, 0}, {6000, 7000, 0}};
static const struct cue room[] = {{0, 100000000, 1}};
static struct fsrc text_src, pgs_src, room_src;
static struct ub_pres_source src_of(struct fsrc *s, uint32_t kind, uint32_t session) {
 struct ub_pres_source p;
 memset(&p, 0, sizeof p);
 p.size = sizeof p; p.kind = kind; p.ops = &fs_ops; p.ctx = s; p.session = session;
 p.premap_ms = 1500; p.unmap_idle_ms = kind == UB_SRC_TEXT ? 30000 : 3000;
 return p;
}
static void reset(void) {
 ub_pres_test_reset(); ub_pres_setup(&rt); ub_pres_test_started(1);
 memset(xlog, 0, sizeof xlog); plog_clear();
 f_open_rc = f_bare_rc = f_reconnect_rc = f_submit_rc = 0; memset(f_confirm_rc, 0, sizeof f_confirm_rc); f_confirm_i = 0;
 f_open = f_mapped = f_taught = f_untaught = f_submits = f_clears = 0; f_in_begin = f_in_submit = f_in_confirm = 0;
 f_in_wait = f_before_x = 0; f_waits = f_bounds = 0;
 f_probe_left = 0; f_hint = 0; real_time = 0;
 sim_ms = 100000; media_off_ms = -100000; clk_gen = 1; clk_play = 1; clk_valid = 1; clk_paused = 0;
 clk_mode = CLK_LANE; clk_hold_ms = clk_hold_at = 0;
 memset(&text_src, 0, sizeof text_src); text_src.cues = film; text_src.n = 3; text_src.still = 1;
 memset(&pgs_src, 0, sizeof pgs_src); pgs_src.cues = film; pgs_src.n = 3; pgs_src.still = 1;
 memset(&room_src, 0, sizeof room_src); room_src.cues = room; room_src.n = 1; room_src.still = 1;
}
static struct ub_pres_health H(void);
/* steps until the presenter asks to wait (at most 50 steps) */
static int settle(void) {
 int t = 0, i;
 for (i = 0; i < 50 && !(t = ub_pres_step()); i++);
 if (i >= 50) printf("stuck: %.300s | vis %u state %u\n", xlog + (strlen(xlog) > 300 ? strlen(xlog) - 300 : 0), H().vis, H().state);
 CHECK(i < 50);
 return t;
}
static void advance(uint64_t ms) { uint64_t end = sim_ms + ms; while (sim_ms < end) { int t = settle(); sim_ms += (uint64_t)(t > 0 && sim_ms + (uint64_t)t <= end ? t : (int)(end - sim_ms)); } settle(); }
static struct ub_pres_health H(void) { struct ub_pres_health h; ub_pres_health(&h); return h; }
static void at_media(int64_t ms) { media_off_ms = ms - (int64_t)f_now(); }
/* a writer on another thread (the controller or a hook), joined before returning */
static void (*other_fn)(void);
static void *other_main(void *u) { (void)u; other_fn(); return 0; }
static void on_other_thread(void (*fn)(void)) { pthread_t t; other_fn = fn; CHECK(!pthread_create(&t, 0, other_main, 0)); pthread_join(t, 0); }

/* ------------------------------------------------------------------ cases */
static uint32_t G = 1;
static void w_off(void) { CHECK(ub_pres_visible(G, 0)); }
static void w_end(void) { CHECK(ub_pres_end(G)); }
static void w_attach_pgs(void) { struct ub_pres_source p = src_of(&pgs_src, UB_SRC_PGS, 1); CHECK(ub_pres_attach(G, 2, &p)); }
static void w_attach_pgs_b(void) { struct ub_pres_source p = src_of(&pgs_src, UB_SRC_PGS, 5); CHECK(ub_pres_attach(G, 3, &p)); }
static void w_off_elsewhere(void) { on_other_thread(w_off); }
static void r_attach(void) { struct ub_pres_source p = src_of(&pgs_src, UB_SRC_PGS, 9); CHECK(!ub_pres_attach(G, 9, &p)); }

static void core_cases(void) {
 struct ub_pres_source t1 = src_of(&text_src, UB_SRC_TEXT, 1), p1 = src_of(&pgs_src, UB_SRC_PGS, 1);
 uint32_t seq, n;
 struct ub_pres_health h;
 /* PR1: the first attach from P_IDLE falls through and binds; nothing on X; done_seq published */
 reset(); at_media(0);
 seq = ub_pres_attach(G, 1, &t1); CHECK(seq);
 (void)settle();
 h = H(); CHECK(text_src.binds == 1 && text_src.session == 1 && !xlog[0] && h.done_seq == seq && h.state == UB_P_ATTACHING && h.bind_id == 1);
 cases++;
 /* PR2 + V: hidden until the intent; then premap opens, maps ahead, the cue on time */
 CHECK(ub_pres_visible(G, 1)); advance(10);
 CHECK(!strcmp(xlog, "open map ") && H().vis == UB_PV_IDLE_TRANSPARENT);
 advance(1000);
 CHECK(f_submits == 1 && text_src.last_shown == 1 && text_src.last_result == UB_SHOWN_LANDED && H().vis == UB_PV_SHOWING && f_taught == 1);
 advance(1000);                                          /* the cue ends: a clear, mapped, not unmapped */
 CHECK(f_clears >= 1 && f_mapped && H().vis == UB_PV_IDLE_TRANSPARENT);
 cases++;
 /* PR4: TEXT -> PGS inside the playback: release, one clear, window kept, PGS bound */
 advance(1100);                                          /* the second cue up */
 n = (uint32_t)f_clears; memset(xlog, 0, sizeof xlog);
 CHECK(ub_pres_attach(G, 2, &p1)); (void)settle();
 CHECK(text_src.releases == 1 && (uint32_t)f_clears == n + 1 && !strstr(xlog, "close") && !strstr(xlog, "open") && pgs_src.binds == 1 && H().kind == UB_SRC_PGS);
 cases++;
 /* PR4b: equal engine sessions are two bindings; a stale detach naming the old bind_id is refused */
 CHECK(!ub_pres_detach(G, 1) && H().bind_id == 2);
 { struct ub_pres_source t1b = src_of(&text_src, UB_SRC_TEXT, 1); CHECK(ub_pres_attach(G, 3, &t1b)); }
 (void)settle(); CHECK(pgs_src.releases == 1 && text_src.binds == 2 && H().bind_id == 3);
 cases++;
 /* PR5: END: confirm (clear, unmap, XSync) then the release, in that order */
 memset(xlog, 0, sizeof xlog);
 seq = ub_pres_end(G); (void)settle();
 h = H(); CHECK(!strcmp(xlog, "confirm close ") && h.end_done_seq == seq && !h.end_result && h.state == UB_P_IDLE && text_src.releases == 2);
 cases++;
 /* PR10: attach for an ended playback refused */
 CHECK(!ub_pres_attach(G, 4, &t1));
 cases++;
}
static void quiesce_cases(void) {
 struct ub_pres_source t1 = src_of(&text_src, UB_SRC_TEXT, 1), p1 = src_of(&pgs_src, UB_SRC_PGS, 1);
 uint32_t seq;
 struct ub_pres_health h;
 /* PR5b: a playback switch without an END; -EIO first: retried without a second release() */
 reset(); at_media(1500);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(20);
 CHECK(f_submits == 1 && H().vis == UB_PV_SHOWING);
 f_confirm_rc[0] = UB_PRES_X_ERROR;
 CHECK(ub_pres_attach(2, 1, &p1)); (void)ub_pres_step();
 h = H(); CHECK(h.state == UB_P_QUIESCING && h.play_gen == 1 && text_src.releases == 1 && !pgs_src.binds);
 advance(600);
 h = H(); CHECK(text_src.releases == 1 && pgs_src.binds == 1 && h.bind_id == 1 && h.kind == UB_SRC_PGS && strstr(xlog, "confirm confirm close"));
 cases++;
 /* PR6: X errors: -EIO, END outstanding, window kept, retried every 500 ms; BadWindow -> a bare sync */
 reset(); at_media(1500); clk_play = 1;
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(20);
 f_confirm_rc[0] = UB_PRES_X_ERROR; f_confirm_rc[1] = UB_PRES_BAD_WINDOW;
 seq = ub_pres_end(1); (void)ub_pres_step();
 h = H(); CHECK(h.end_result == -EIO && h.end_done_seq != seq && f_open && h.state == UB_P_FAULT_UNCONFIRMED);
 sim_ms += 499; (void)ub_pres_step(); CHECK(f_confirm_i == 1);      /* not before 500 ms */
 sim_ms += 1; (void)ub_pres_step(); CHECK(f_confirm_i == 2 && H().end_result == -EIO);
 sim_ms += 500; memset(xlog, 0, sizeof xlog); (void)settle();
 h = H(); CHECK(!strcmp(xlog, "bare close ") && h.end_done_seq == seq && !h.end_result);
 /* three failed retries: destroyed and closed; the next connection's XSync confirms */
 reset(); at_media(1500);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(20);
 { int i; for (i = 0; i < 4; i++) f_confirm_rc[i] = UB_PRES_X_ERROR; }
 f_reconnect_rc = -1;
 seq = ub_pres_end(1);
 { int i; for (i = 0; i < 4; i++) { (void)ub_pres_step(); sim_ms += 500; } }
 CHECK(!f_open && H().end_done_seq != seq && H().end_result == -EIO);
 (void)ub_pres_step(); CHECK(H().end_done_seq != seq);              /* the reconnect failed too */
 f_reconnect_rc = 0; sim_ms += 500; (void)settle();
 h = H(); CHECK(h.end_done_seq == seq && !h.end_result && h.state == UB_P_IDLE);
 cases++;
 /* PR6c: a cold END before the thread starts is confirmed inside the call; the wait returns at once */
 reset(); ub_pres_test_started(0);
 seq = ub_pres_end(0); CHECK(!ub_pres_wait(seq, 500)); h = H(); CHECK(h.end_done_seq == seq && !h.fault_seq && !h.end_result);
 /* ... once running, from P_IDLE, the presenter confirms it; an attach gated before step 3 never binds */
 reset();
 CHECK(ub_pres_attach(3, 1, &t1)); seq = ub_pres_end(3);
 CHECK(H().end_done_seq != seq);
 (void)settle(); h = H(); CHECK(h.end_done_seq == seq && !text_src.binds && !xlog[0]);
 cases++;
 /* PR6b + PR9: END n fails; an attach for G+1 and a visibility change meanwhile: no bind, no X call of
  * the attach before END n is confirmed; done_seq never satisfies the END */
 reset(); at_media(1500);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(20);
 f_confirm_rc[0] = UB_PRES_X_ERROR;
 seq = ub_pres_end(1); (void)ub_pres_step();
 clk_play = 2;
 CHECK(ub_pres_attach(2, 1, &p1) && ub_pres_visible(2, 1));
 (void)ub_pres_step(); (void)ub_pres_step();
 h = H(); CHECK(!pgs_src.binds && h.end_done_seq != seq && seq_lt(h.done_seq, h.want_seq));
 sim_ms += 500; memset(xlog, 0, sizeof xlog); (void)settle();
 h = H(); CHECK(h.end_done_seq == seq && pgs_src.binds == 1 && !strncmp(xlog, "confirm close", 13));
 cases++;
 /* PR7 (T8): detach keeps the window, clears it, unmaps; released after 3000 ms */
 reset(); at_media(1500);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(20);
 memset(xlog, 0, sizeof xlog);
 CHECK(ub_pres_detach(1, 1)); advance(10);
 CHECK(!strcmp(xlog, "begin clear unmap ") && f_open && text_src.releases == 1);
 advance(3000); CHECK(!f_open && strstr(xlog, "close"));
 cases++;
}
/* PR5d: an END's line gives the time since that END was asked, also when a newer END arrives
 * inside its confirmation's XSync; the newer one is confirmed next, with its own time */
static uint32_t pr5d_second;
static void pr5d_end_in_confirm(void) { sim_ms += 300; pr5d_second = ub_pres_end(1); }
static void end_time_cases(void) {
 struct ub_pres_source t1 = src_of(&text_src, UB_SRC_TEXT, 1);
 uint32_t seq;
 char want[96];
 reset(); at_media(1500);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(20);
 sim_ms += 40; seq = ub_pres_end(1);
 f_in_confirm = pr5d_end_in_confirm;
 (void)settle();
 CHECK(pr5d_second && pr5d_second != seq && H().end_done_seq == pr5d_second);
 snprintf(want, sizeof want, "present: END %u confirmed 300 ms after it was asked (cleared", seq); CHECK(plog_has(want));
 snprintf(want, sizeof want, "present: END %u confirmed 0 ms after it was asked (no window)", pr5d_second); CHECK(plog_has(want));
 cases++;
}
/* PR11: attach A, then B (or an END), while the presenter is inside a clear's round trip: A never binds */
static void supersede_cases(void) {
 struct ub_pres_source t1 = src_of(&text_src, UB_SRC_TEXT, 1);
 reset(); at_media(1500);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(20);
 G = 1;
 f_in_submit = w_attach_pgs_b;                /* inside the clear's XSync, B replaces A */
 w_attach_pgs(); (void)settle();
 CHECK(pgs_src.binds == 1 && pgs_src.session == 5 && H().bind_id == 3);
 reset(); at_media(1500);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(20);
 f_in_submit = w_end;
 w_attach_pgs(); (void)settle();
 CHECK(!pgs_src.binds && H().state == UB_P_IDLE && H().end_done_seq == H().end_seq);
 cases++;
}
/* PR14, PR14b: Off, an END published at each gate: at most the authorized submission completes and it
 * teaches nothing; nothing later is sent for the old want. The order of a commit: begin (the pixels
 * written, no X call), the planned-send wait, the authorisation (still, then the want), submit. */
static void auth_cases(void) {
 struct ub_pres_source t1 = src_of(&text_src, UB_SRC_TEXT, 1);
 int s0;
 G = 1;
 /* the order: written, waited, then sent; one wait per commit */
 reset(); at_media(0);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(10);
 memset(xlog, 0, sizeof xlog);
 advance(1000);
 CHECK(f_submits == 1 && strstr(xlog, "begin wait submit") && f_waits == 1 && f_bounds == 1);
 /* before still(): refused at authorization, abandoned, nothing sent, the rectangles kept (abort) */
 reset(); at_media(0);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(10);
 text_src.in_still = w_off_elsewhere;
 memset(xlog, 0, sizeof xlog);
 advance(1000);
 CHECK(!f_submits && text_src.abandoned >= 1 && H().vis == UB_PV_VIEWER_HIDDEN && H().abandoned >= 1 && strstr(xlog, "begin wait abort"));
 /* during the planned-send wait (an Off, then an END): seen by the authorisation, nothing sent */
 reset(); at_media(0);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(10);
 f_in_wait = w_off_elsewhere; memset(xlog, 0, sizeof xlog);
 advance(1000);
 CHECK(!f_submits && !f_taught && !f_untaught && strstr(xlog, "begin wait abort") && H().vis == UB_PV_VIEWER_HIDDEN && text_src.abandoned >= 1);
 reset(); at_media(0);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(10);
 f_in_wait = w_end; memset(xlog, 0, sizeof xlog);
 advance(1000);
 CHECK(!f_submits && strstr(xlog, "begin wait abort confirm close") && H().state == UB_P_IDLE && H().end_done_seq == H().end_seq);
 /* a want change while the pixels are written (before the wait): refused as well */
 reset(); at_media(0);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(10);
 f_in_begin = w_off_elsewhere;
 advance(1000);
 CHECK(!f_submits && text_src.abandoned >= 1 && H().vis == UB_PV_VIEWER_HIDDEN);
 /* between the authorization and the first X call: that one submission completes, teaches nothing */
 reset(); at_media(0);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(10);
 f_before_x = w_off_elsewhere; s0 = f_submits;
 advance(1000);
 CHECK(f_submits == s0 + 1 && !f_taught && f_untaught == 1 && H().vis == UB_PV_VIEWER_HIDDEN);
 /* PR14: Stop (END) inside the commit's XSync: no grid or lead observation, END confirmed after */
 reset(); at_media(0);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(10);
 f_in_submit = w_end;
 advance(1000);
 CHECK(f_submits == 1 && !f_taught && f_untaught == 1 && H().end_done_seq == H().end_seq && H().state == UB_P_IDLE && !f_open);
 cases++;
}
/* V1-V6: visibility */
static void vis_cases(void) {
 struct ub_pres_source t1 = src_of(&text_src, UB_SRC_TEXT, 1), r1 = src_of(&room_src, UB_SRC_TEXT, 2);
 int s0;
 G = 1;
 /* V1: Off from SHOWING: the frame returned to the source, cleared and unmapped */
 reset(); at_media(1500);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(20);
 CHECK(H().vis == UB_PV_SHOWING);
 memset(xlog, 0, sizeof xlog);
 CHECK(ub_pres_visible(1, 0)); advance(10);
 CHECK(!strcmp(xlog, "confirm ") && H().vis == UB_PV_VIEWER_HIDDEN && text_src.last_result == UB_SHOWN_ABANDONED && !f_mapped);
 cases++;
 /* V2: a seek while hidden, then On: the frame of the current media time, never the one Off left */
 at_media(3500); clk_gen++; advance(10);
 CHECK(!f_mapped && text_src.seeks == 1);
 s0 = f_submits;
 CHECK(ub_pres_visible(1, 1)); advance(10);
 CHECK(f_submits == s0 + 1 && text_src.last_shown == 2 && H().vis == UB_PV_SHOWING);
 cases++;
 /* V3, V4: a clear leaves the window mapped and transparent; probes run there; unmapped after idle */
 advance(600);
 CHECK(H().vis == UB_PV_IDLE_TRANSPARENT && f_mapped);
 f_probe_left = 2; memset(xlog, 0, sizeof xlog); advance(5);
 CHECK(strstr(xlog, "probe probe") != 0);
 at_media(10000);                               /* nothing more due */
 advance(31000);
 CHECK(H().vis == UB_PV_IDLE_UNMAPPED && !f_mapped);
 cases++;
 /* V5: content ahead maps again (premap) */
 at_media(5000); advance(10); CHECK(f_mapped);
 cases++;
 /* V6: a room preview is shown while hidden; a film frame is not */
 reset(); at_media(0);
 CHECK(ub_pres_attach(1, 2, &r1)); advance(10);
 CHECK(H().vis != UB_PV_SHOWING || f_mapped);
 CHECK(f_submits == 1 && (room_src.last_shown & (int32_t)UB_TAG_PREVIEW) && f_mapped);
 cases++;
}
/* R1-R5: when presenting starts, a frame is chosen only by a current clock */
static void reacquire_cases(void) {
 struct ub_pres_source t1 = src_of(&text_src, UB_SRC_TEXT, 1), p1 = src_of(&pgs_src, UB_SRC_PGS, 2);
 int s0, a0;
 G = 1;
 /* R1: On after the cue's end passed while hidden; the clock holds a Draw second before that end (the lane
  * is not asked while hidden). The cue Off left is not shown; the lane's first sample decides: nothing. */
 reset(); at_media(1500);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(20);
 CHECK(H().vis == UB_PV_SHOWING && text_src.last_shown == 1);
 CHECK(ub_pres_visible(1, 0)); advance(1100);                      /* media 2.6 s: cue 1 ended at 2.0 s */
 CHECK(H().vis == UB_PV_VIEWER_HIDDEN);
 clk_mode = CLK_DRAW; clk_hold_ms = 1900; clk_hold_at = sim_ms - 100;
 s0 = f_submits; a0 = text_src.abandoned; plog_clear();
 CHECK(ub_pres_visible(1, 1)); advance(1);
 CHECK(f_submits == s0 && text_src.abandoned > a0 && text_src.last_shown == 1 && plog_has("waits for a current clock"));
 advance(250); CHECK(f_submits == s0);
 clk_mode = CLK_LANE; advance(5);                                   /* the lane: 2.86 s, nothing up */
 CHECK(f_submits == s0);
 advance(200); CHECK(f_submits == s0 + 1 && text_src.last_shown == 2 && text_src.last_result == UB_SHOWN_LANDED);   /* cue 2 at 3.0 s */
 cases++;
 /* R2: no lane sample at all (precision off): the Draw clock is used after UB_PRES_REACQUIRE_MS */
 CHECK(ub_pres_visible(1, 0)); advance(10);
 clk_mode = CLK_DRAW; clk_hold_ms = 3500; clk_hold_at = sim_ms;
 s0 = f_submits;
 CHECK(ub_pres_visible(1, 1)); advance(UB_PRES_REACQUIRE_MS - 2);
 CHECK(f_submits == s0);
 advance(4); CHECK(f_submits == s0 + 1 && text_src.last_shown == 2 && text_src.last_result == UB_SHOWN_LANDED);
 cases++;
 /* R3: the film stands: a paused lane sample read before On is not current, the first one after it is */
 CHECK(ub_pres_visible(1, 0)); advance(10);
 clk_mode = CLK_LANE_PAUSED; clk_hold_ms = 6500; clk_hold_at = sim_ms - 50;
 s0 = f_submits;
 CHECK(ub_pres_visible(1, 1)); advance(20);
 CHECK(f_submits == s0);
 clk_hold_at = sim_ms; advance(1);
 CHECK(f_submits == s0 + 1 && text_src.last_shown == 3 && text_src.last_result == UB_SHOWN_LANDED);
 cases++;
 /* R4: another binding while visible (PGS stage 1): its first frame waits for the lane as well; a clear
  * does not wait */
 reset(); at_media(1500);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(20);
 CHECK(text_src.last_shown == 1 && text_src.last_result == UB_SHOWN_LANDED);
 clk_mode = CLK_DRAW; clk_hold_ms = 1000; clk_hold_at = sim_ms - 520;
 s0 = f_submits; a0 = f_clears;
 CHECK(ub_pres_attach(1, 2, &p1)); advance(1);
 CHECK(pgs_src.binds == 1 && f_clears == a0 + 1 && f_submits == s0 && !pgs_src.shown_calls);   /* PGS: the held choice
                                                                     * is dropped, its position not moved */
 clk_mode = CLK_LANE; advance(2);
 CHECK(f_submits == s0 + 1 && pgs_src.last_shown == 1 && pgs_src.last_result == UB_SHOWN_LANDED);
 cases++;
 /* R5: a short Off/On; the lane's last moving sample, read before On, is still fresh, but
  * the film was moved past the cue's end meanwhile: that anchor is not current, the next sample is */
 reset(); at_media(1500);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(20);
 CHECK(text_src.last_shown == 1 && text_src.last_result == UB_SHOWN_LANDED);
 CHECK(ub_pres_visible(1, 0)); advance(5);
 clk_mode = CLK_LANE_HELD; clk_hold_ms = 1520; clk_hold_at = sim_ms - 35;
 at_media(2500);                                                     /* the film was moved past cue 1's end */
 s0 = f_submits;
 CHECK(ub_pres_visible(1, 1)); advance(1);
 CHECK(f_submits == s0 && text_src.last_result == UB_SHOWN_ABANDONED);
 clk_mode = CLK_LANE; advance(2);
 CHECK(f_submits == s0);                                             /* 2.5 s: nothing up */
 cases++;
}
/* T3 (PR3): a failed open latches for its bind_id only; a new bind_id opens again */
static void open_fail_cases(void) {
 struct ub_pres_source t1 = src_of(&text_src, UB_SRC_TEXT, 1), t2 = src_of(&text_src, UB_SRC_TEXT, 2);
 reset(); at_media(0);
 f_open_rc = -1;
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(600);
 CHECK(H().attach == UB_PA_WINDOW_FAILED && H().state == UB_P_ATTACHING);
 { const char *p = xlog; int opens = 0; while ((p = strstr(p, "open"))) { opens++; p++; } CHECK(opens == 1); }
 f_open_rc = 0;
 CHECK(ub_pres_attach(1, 2, &t2)); advance(600);
 CHECK(H().attach == UB_PA_OPEN && f_submits == 1);
 cases++;
}
/* a source operation calling ub_pres_* on the presenter thread is refused; from another thread it is not */
static void reentry_cases(void) {
 struct ub_pres_source t1 = src_of(&text_src, UB_SRC_TEXT, 1);
 reset(); at_media(0); G = 1;
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1));
 text_src.in_prepare = r_attach;
 advance(10);
 CHECK(ub_pres_reentries() == 1 && H().bind_id == 1);
 /* allowed nesting: a write from another thread while a source operation runs on the presenter */
 text_src.in_prepare = w_off_elsewhere;
 advance(10);
 CHECK(ub_pres_reentries() == 1 && H().vis == UB_PV_VIEWER_HIDDEN);
 cases++;
}
/* PR8b: the confirmation lands between the waiter's last read and its deadline: no fault remains */
static void confirm_now(void) { (void)settle(); }
static void late_ack_inline_cases(void) {
 struct ub_pres_source t1 = src_of(&text_src, UB_SRC_TEXT, 1);
 uint32_t seq;
 reset(); at_media(1500);
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1)); advance(20);
 seq = ub_pres_end(1);
 ub_pres_wait_hook = confirm_now;
 CHECK(!ub_pres_wait(seq, 0));
 ub_pres_wait_hook = 0;
 CHECK(!H().fault_seq && H().end_done_seq == seq);
 cases++;
}
/* PR8 with the real presenter thread: X gated in the END's confirmation for longer than the wait; the
 * wait returns -1 at its deadline with fault_seq = n; an ordinary convergence meanwhile leaves the fault;
 * the late confirmation of n clears it in the same section. Runs last: the thread stays. */
static int gate_fd[2];
static void gate_block(void) { char c; CHECK(read(gate_fd[0], &c, 1) == 1); }
static int wait_for(int (*pred)(void)) { int i; for (i = 0; i < 2000 && !pred(); i++) usleep(1000); return pred(); }
static int p_shown(void) { return H().vis == UB_PV_SHOWING; }
static int p_fault_gone(void) { struct ub_pres_health h = H(); return !h.fault_seq && h.end_done_seq == h.end_seq; }
static int p_bound2(void) { return H().play_gen == 2 && H().bind_id == 1; }
static int p_active2(void) { struct ub_pres_health h = H(); return h.play_gen == 2 && h.state == UB_P_ACTIVE; }   /* the PGS window opens at the binding */
static int confirm_entered;
static void confirm_hold(uint32_t n) { if (!n) return; __atomic_store_n(&confirm_entered, 1, __ATOMIC_RELEASE); ub_pres_confirm_hook = 0; gate_block(); }
static int p_confirm_entered(void) { return __atomic_load_n(&confirm_entered, __ATOMIC_ACQUIRE); }
static int p_idle_ended(void) { struct ub_pres_health h = H(); return h.state == UB_P_IDLE && h.end_done_seq == h.end_seq; }
static void threaded_cases(void) {
 struct ub_pres_source t1 = src_of(&text_src, UB_SRC_TEXT, 1), p1 = src_of(&pgs_src, UB_SRC_PGS, 1);
 uint32_t seq;
 struct ub_pres_health h;
 reset(); ub_pres_test_started(0); real_time = 1; at_media(1500);
 CHECK(!pipe(gate_fd));
 CHECK(!ub_pres_start());
 CHECK(ub_pres_attach(1, 1, &t1) && ub_pres_visible(1, 1));
 CHECK(wait_for(p_shown));
 f_in_confirm = gate_block;
 seq = ub_pres_end(1);
 CHECK(ub_pres_wait(seq, 500) == -1);
 h = H(); CHECK(h.fault_seq == seq && h.end_done_seq != seq && h.state == UB_P_FAULT_UNCONFIRMED);
 clk_play = 2;
 CHECK(ub_pres_attach(2, 1, &p1) && ub_pres_visible(2, 1));    /* accepted, fenced behind END n */
 CHECK(H().fault_seq == seq);
 CHECK(write(gate_fd[1], "x", 1) == 1);                        /* the late confirmation */
 CHECK(wait_for(p_fault_gone));
 CHECK(wait_for(p_bound2) && pgs_src.binds == 1);
 cases++;
 /* PR5c (P1): the END's line is in the log before the waiter can see the confirmation. Stock
  * apl_meda_bdplay leaves with _exit (0x12672) right after its exit path's SessionEnd(0) (0x12662) returns,
  * so whatever the presenter writes after the publication may never be written. The presenter is held right
  * after it published the confirmation (before the waiter's wake and the window's release): the wait returns
  * 0 at once, and the line is already there. */
 CHECK(wait_for(p_active2));
 confirm_entered = 0; plog_clear();
 ub_pres_confirm_hook = confirm_hold;                          /* ordered before the END by pres_q_lock */
 seq = ub_pres_end(2);
 CHECK(wait_for(p_confirm_entered));
 CHECK(ub_pres_wait(seq, 500) == 0);
 { char want[64]; snprintf(want, sizeof want, "present: END %u confirmed ", seq); CHECK(plog_has(want) && plog_has("cleared, unmapped, synced")); }
 CHECK(!plog_has("not confirmed") && f_open);                  /* the window is released only after the line */
 CHECK(write(gate_fd[1], "x", 1) == 1);
 CHECK(wait_for(p_idle_ended));
 cases++;
}
int main(void) {
 core_cases();
 quiesce_cases();
 supersede_cases();
 auth_cases();
 vis_cases();
 reacquire_cases();
 open_fail_cases();
 reentry_cases();
 late_ack_inline_cases();
 end_time_cases();
 threaded_cases();
 printf("presenter_test passed: %u cases; first attach, premap and timed commit, TEXT <-> PGS in one playback, equal sessions, END order, refused stale attach, playback switch with a retried confirmation, X errors (retry, BadWindow, three failures and a fresh connection), cold END, END behind a fault, detach and idle release, superseded attach in a round trip, the planned-send wait before the authorisation, authorization at each gate, Stop in XSync, visibility V1-V6 with a preview while hidden, a re-show chosen only by a current clock (R1-R5), a failed open latched per binding, re-entry refused, a confirmation racing the deadline, timeout and late ACK on the real thread, the END's line written before the waiter can return and timed from its own request; no presenter lock held in any backend call or source operation\n", cases);
 return 0;
}
