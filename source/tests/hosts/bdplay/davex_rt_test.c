/* The DAVEX runtime (hosts/bdplay/present/davex_rt.h) under the presenter core (present.c), over a fake
 * X11/Xdx/UCDD that keeps the window's state, records every call with its simulated time, completes an
 * XSync on a simulated vsync and delivers injected X protocol errors to the installed handler inside the
 * XSync, as Xlib does (_XReply -> _XError). One thread steps the presenter on a simulated clock.
 *
 * Cases: the window's open and release order; the confirmed hide (clear, unmap, XSync, no error) and the
 * release after it; BadWindow on the unmap (the retry is a bare XSync); another error on the unmap (the
 * retry unmaps again); three failed retries, then the window closed and the END confirmed by a fresh
 * connection's XSync (a failed one first); the planned-send wait (the updates go out at the plan's send
 * time and the landing teaches the kind's lead); a want change during that wait (seen by the
 * authorisation: no X call, the written rectangles stay pending damage and go with the next commit); probes
 * in the mapped window showing nothing, before and between contents; one lead per kind; the rate hint; the
 * health snapshot; PR13, a phase shift at the same rate (a new grid revision, not a new generation). */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#include <stdarg.h>
#include "hosts/bdplay/present/present.c"
/* the grid's host is the runtime's (ub_drt_init binds it from struct ub_drt_host: no log, f_rate below) */
static int rate_code;                            /* the observer's FrameRate (0 unknown) */
#include "hosts/bdplay/present/davex_rt.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { printf("davex_rt_test FAILED: %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
static unsigned cases;

/* ------------------------------------------------------------ simulated time and the X server */
static uint64_t sim_ms;
static double vs_period, vs_phase;          /* 0: every XSync takes a fixed 20 ms */
static uint64_t f_now(void) { return sim_ms; }
static void f_sleep(unsigned ms) { sim_ms += ms; }
static uint64_t sync_done(uint64_t sent) {
 double t = (double)(sent + 13), k;
 long n;
 if (vs_period <= 0) return sent + 20;
 k = (t - vs_phase) / vs_period; n = (long)k; if ((double)n < k) n++;
 return (uint64_t)(vs_phase + n * vs_period);
}
static char xlog[8192];
static void xl(const char *fmt, ...) {
 char b[96]; va_list ap; size_t n = strlen(xlog);
 CHECK(!ub_pres_locks_held());
 va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
 if (n + strlen(b) + 2 < sizeof xlog) { strcat(xlog, b); strcat(xlog, " "); }
}
static char dpy_token;
static int (*handler)(void *, void *);
static int s_open, s_mapped, s_ucdd, s_conns, open_fail, unmaps, updates, syncs, cupdates;   /* cupdates: content (not 1x1 probes) */
static uint64_t last_update_ms;
static int64_t update_plan_ms, update_target_ms;  /* the runtime's plan when the update went out */
static const struct ub_drt *the_rt;
static struct ub_rect last_update_rect;
static unsigned char pend_code, pend_req;    /* an error delivered at the next XSync */
static unsigned char unmap_err[8], unmap_err_n, unmap_err_i, conn_sync_err;
static uint8_t *screen;
static void *fx_open(const char *n) { CHECK(!strcmp(n, ":0.9")); if (open_fail) { open_fail--; xl("open-failed"); return 0; } s_conns++; xl("open"); return &dpy_token; }
static unsigned long fx_root(void *d) { (void)d; return 0x10; }
static unsigned long fx_create(void *d, unsigned long root, int x, int y, unsigned w, unsigned h, unsigned bw, unsigned long b, unsigned long bg) {
 CHECK(d == &dpy_token && root == 0x10 && !x && !y && w == 1920 && h == 1080 && !bw && !b && bg == 0xffffff00ul); xl("create"); s_open = 1; return 0x20;
}
static int fx_layer(void *d, unsigned long w, int l) { (void)d; CHECK(w == 0x20 && !l); return 0; }
static int fx_buffer(void *d, unsigned long w, int f, uint32_t a, int pitch, int ww, int hh) { (void)d; (void)w; (void)f; CHECK(a == 0x90000000u && pitch == 7680 && ww == 1920 && hh == 1080); xl("buffer"); return 0; }
static int fx_update(void *d, unsigned long w, void *r, int flag) {
 const struct { int16_t x, y; uint16_t w, h; } *xr = r;
 (void)flag; CHECK(d == &dpy_token && w == 0x20 && s_open);
 last_update_rect.x = (uint16_t)xr->x; last_update_rect.y = (uint16_t)xr->y; last_update_rect.w = xr->w; last_update_rect.h = xr->h;
 last_update_ms = sim_ms; updates++; if (xr->w > 1) cupdates++;
 if (the_rt) { update_plan_ms = the_rt->locked ? the_rt->plan_ms : -1; update_target_ms = the_rt->target_ms; } xl("update"); sim_ms += 1;
 return 0;
}
static int fx_map(void *d, unsigned long w) { (void)d; (void)w; xl("map"); s_mapped = 1; sim_ms += 5; return 0; }
static int fx_unmap(void *d, unsigned long w) {
 (void)d; (void)w; unmaps++; sim_ms += 5;
 if (unmap_err_i < unmap_err_n && unmap_err[unmap_err_i++]) { pend_code = unmap_err[unmap_err_i - 1]; pend_req = 10; xl("unmap-err%u", pend_code); return 1; }
 if (s_open) s_mapped = 0;
 xl("unmap"); return 1;
}
static int mapped_at_destroy = -1;
static int fx_destroy(void *d, unsigned long w) { (void)d; (void)w; xl("destroy"); mapped_at_destroy = s_mapped; s_open = 0; s_mapped = 0; return 1; }
static int fx_sync(void *d, int discard) {
 (void)discard; syncs++;
 if (!s_open && conn_sync_err) { conn_sync_err = 0; pend_code = 8; pend_req = 43; }   /* a connection without our window */
 sim_ms = sync_done(sim_ms);
 xl("sync");
 if (pend_code && handler) {                     /* delivered inside XSync, as _XReply -> _XError */
  struct ub_x_error_event e;
  memset(&e, 0, sizeof e); e.type = 0; e.display = d; e.error_code = pend_code; e.request_code = pend_req;
  pend_code = 0;
  handler(d, &e);
 }
 return 1;
}
static int fx_close(void *d) { CHECK(d == &dpy_token); xl("close"); s_open = 0; s_mapped = 0; s_conns--; return 0; }
static void *fx_handler(void *h) { handler = (int (*)(void *, void *))h; return 0; }
static int fx_ucdd_map(uint32_t id) { CHECK(id == 0x333); s_ucdd++; return 0; }
static int fx_ucdd_info(uint32_t id, void *p) { uint32_t *i = p; CHECK(id == 0x333); i[1] = 0; i[2] = 0x90000000u; i[3] = 0xb0000000u; i[4] = 0x7e9000u; return 0; }
static int fx_ucdd_unmap(uint32_t id) { CHECK(id == 0x333); s_ucdd--; xl("ucdd-unmap"); return 0; }
static uint8_t *fx_buffer_at(uint32_t a) { return a == 0x90000000u ? screen : 0; }
static int fx_flush(void *d) { (void)d; return 0; }
static const struct ub_dvx_x fake_x = {fx_open, fx_root, fx_create, fx_layer, fx_buffer, fx_update, fx_map, fx_unmap, fx_destroy,
                                       fx_sync, fx_close, fx_handler, fx_ucdd_map, fx_ucdd_info, fx_ucdd_unmap, fx_buffer_at, fx_flush};
static int screen_clear(void) { size_t i; for (i = 0; i < UB_DVX_BUFFER_BYTES; i++) if (screen[i]) return 0; return 1; }

/* ------------------------------------------------------------ the clock and the observer */
static int64_t media_off;
static int f_clock(struct ub_clock_snap *io, uint32_t play_gen, uint32_t kind) {
 (void)kind;
 uint64_t m = (uint64_t)((int64_t)sim_ms + media_off);
 (void)play_gen;
 memset(io, 0, sizeof *io);
 io->gen = 1; io->play_gen = play_gen;
 io->flags = UB_CLK_VALID | UB_CLK_PRECISE | UB_CLK_FRESH | UB_CLK_PLAYING;
 io->ticks_lo = (uint32_t)(m * 45u); io->ticks_hi = (uint32_t)((m * 45u) >> 32);
 io->stamp_lo = (uint32_t)sim_ms; io->arrived_lo = (uint32_t)sim_ms;
 return 0;
}
static int f_rate(void) { return rate_code; }
static void at_media(int64_t ms) { media_off = ms - (int64_t)sim_ms; }

/* ------------------------------------------------------------ a source: cues drawn as white bars */
struct cue { int64_t start, end; };
struct fsrc { const struct cue *cues; unsigned n; int32_t landed, prepared; uint32_t hint; int refuse; };
static int32_t fs_tag(struct fsrc *s, int64_t pts) { unsigned i; for (i = 0; i < s->n; i++) if (pts >= s->cues[i].start * 90 && pts < s->cues[i].end * 90) return (int32_t)(1 + i); return 0; }
static int fs_next(void *c, int64_t after, int64_t *pts) {
 struct fsrc *s = c; unsigned i; int64_t best = -1;
 for (i = 0; i < s->n; i++) {
  if (s->cues[i].start * 90 > after && (best < 0 || s->cues[i].start * 90 < best)) best = s->cues[i].start * 90;
  if (s->cues[i].end * 90 > after && (best < 0 || s->cues[i].end * 90 < best)) best = s->cues[i].end * 90;
 }
 if (best < 0) return -1;
 *pts = best; return 0;
}
static int fs_prepare(void *c, int64_t pts, struct ub_rect *d, unsigned *n) {
 struct fsrc *s = c; int32_t t = fs_tag(s, pts);
 d[0] = (struct ub_rect){(uint16_t)(100 * (t > 0 ? t : 1)), 900, 400, 60}; *n = t != s->landed;
 s->prepared = t;
 return t;
}
static int fs_draw(void *c, const struct ub_present_caps *caps, struct ub_surface *sf, struct ub_rect *out, unsigned *n) {
 struct fsrc *s = c; uint32_t y, x, x0 = 100u * (uint32_t)s->prepared;   /* a bar per cue, at its own place */
 (void)caps;
 for (y = 900; y < 960; y++) for (x = x0; x < x0 + 400; x++) ((uint32_t *)(void *)(sf->pixels + (size_t)y * sf->stride))[x] = 0xffffffffu;
 out[0] = (struct ub_rect){(uint16_t)x0, 900, 400, 60}; *n = 1;
 return 0;
}
static void fs_bind(void *c, uint32_t s) { (void)c; (void)s; }
static int fs_still(void *c, int32_t tag) { struct fsrc *s = c; (void)tag; if (s->refuse) { s->refuse = 0; return 0; } return 1; }
static void fs_shown(void *c, int32_t tag, int r, int64_t at) { struct fsrc *s = c; (void)at; if (r == UB_SHOWN_LANDED) s->landed = tag; else if (tag == s->landed) s->landed = -1; }
static void fs_release(void *c) { ((struct fsrc *)c)->landed = -1; }
static int fs_hint(void *c, uint32_t *mhz) { *mhz = ((struct fsrc *)c)->hint; return 0; }
static const struct ub_source_ops fs_ops = {sizeof(struct ub_source_ops), fs_next, fs_prepare, fs_draw, 0, 0, 0,
                                            fs_bind, fs_still, fs_shown, fs_release, fs_hint};
static const struct cue film[] = {{1000, 2000}, {3000, 4000}, {6000, 7000}, {9000, 10000}, {12000, 13000}, {15000, 16000}};
static struct fsrc src;
static struct ub_pres_source source(uint32_t kind) {
 struct ub_pres_source p;
 memset(&p, 0, sizeof p);
 p.size = sizeof p; p.kind = kind; p.ops = &fs_ops; p.ctx = &src; p.session = 1; p.premap_ms = 1500; p.unmap_idle_ms = 3000;
 return p;
}

/* ------------------------------------------------------------ the harness */
static struct ub_drt drt;
static void reset(void) {
 struct ub_drt_host h = {&fake_x, 0, f_now, f_sleep, f_clock, f_rate};
 ub_pres_test_reset();
 ub_vsg_reset();
 ub_pres_setup(ub_drt_init(&drt, &h));
 the_rt = &drt;
 ub_pres_test_started(1);
 memset(xlog, 0, sizeof xlog);
 s_open = s_mapped = s_ucdd = s_conns = open_fail = unmaps = updates = syncs = cupdates = 0; handler = 0;
 pend_code = 0; unmap_err_n = unmap_err_i = 0; conn_sync_err = 0; rate_code = 0;
 sim_ms = 1000000; vs_period = 0; vs_phase = 0; media_off = -1000000;
 memset(&src, 0, sizeof src); src.cues = film; src.n = 6; src.landed = -1;
 memset(screen, 0x5a, UB_DVX_BUFFER_BYTES);      /* stale native content */
}
static int settle(void) { int t = 0, i; for (i = 0; i < 50 && !(t = ub_pres_step()); i++); CHECK(i < 50); return t; }
static void advance(uint64_t ms) { uint64_t end = sim_ms + ms; while (sim_ms < end) { int t = settle(); sim_ms += (uint64_t)(t > 0 && sim_ms + (uint64_t)t <= end ? t : (int)(end - sim_ms)); } settle(); }
static struct ub_pres_health H(void) { struct ub_pres_health h; ub_pres_health(&h); return h; }
static void mark(void) { memset(xlog, 0, sizeof xlog); }
static void w_off(void) { CHECK(ub_pres_visible(1, 0)); }
static void w_end(void) { (void)ub_pres_end(1); }
static void (*in_sleep)(void);
static void f_sleep_gate(unsigned ms) { sim_ms += ms; if (in_sleep) { void (*f)(void) = in_sleep; in_sleep = 0; f(); } }
static void show_first_cue(uint32_t kind) {
 struct ub_pres_source p = source(kind);
 at_media(0);
 CHECK(ub_pres_attach(1, 1, &p) && ub_pres_visible(1, 1));
 advance(1100);
 CHECK(H().vis == UB_PV_SHOWING && s_mapped && updates >= 1);
}

/* the window: open (cleared, not mapped), map ahead of content, the commit; the END confirmed by the
 * hide, then released; the buffer cleared, nothing left */
static void hide_cases(void) {
 uint32_t seq;
 reset();
 show_first_cue(UB_SRC_TEXT);
 CHECK(!strncmp(xlog, "open create buffer sync map ", 28) && s_ucdd == 1 && !screen_clear());
 mark();
 seq = ub_pres_end(1); (void)settle();
 CHECK(!strcmp(xlog, "update unmap sync destroy sync close ucdd-unmap ") && H().end_done_seq == seq && !H().end_result && H().state == UB_P_IDLE);
 CHECK(screen_clear() && !s_open && !s_mapped && !s_ucdd && !s_conns);
 cases++;
 /* BadWindow on the unmap: -EIO, the window kept; the retry 500 ms later is a bare XSync, which confirms */
 reset();
 show_first_cue(UB_SRC_TEXT);
 unmap_err[0] = 3; unmap_err_n = 1;               /* BadWindow */
 mark();
 seq = ub_pres_end(1); (void)ub_pres_step();
 CHECK(!strcmp(xlog, "update unmap-err3 sync ") && H().end_result == -EIO && H().end_done_seq != seq && s_open && H().x_errors >= 1);
 mark(); sim_ms += 500; (void)settle();
 CHECK(!strcmp(xlog, "sync destroy sync close ucdd-unmap ") && H().end_done_seq == seq && !H().end_result && !s_conns);
 cases++;
 /* another error on the unmap (BadMatch): the window is still taken as mapped, the retry unmaps again */
 reset();
 show_first_cue(UB_SRC_TEXT);
 unmap_err[0] = 8; unmap_err_n = 1;
 mark();
 seq = ub_pres_end(1); (void)ub_pres_step();
 CHECK(!strcmp(xlog, "update unmap-err8 sync ") && H().end_result == -EIO);
 mark(); sim_ms += 500; (void)settle();
 CHECK(!strcmp(xlog, "unmap sync destroy sync close ucdd-unmap ") && H().end_done_seq == seq && !H().end_result);
 cases++;
 /* three failed retries: the window destroyed and its connection closed unconfirmed; the END confirmed by
  * a fresh connection's XSync (the first attempt cannot connect) */
 reset();
 show_first_cue(UB_SRC_TEXT);
 { unsigned i; for (i = 0; i < 5; i++) unmap_err[i] = 8; unmap_err_n = 5; }
 seq = ub_pres_end(1);
 { int i; for (i = 0; i < 4; i++) { (void)ub_pres_step(); sim_ms += 500; } }
 CHECK(!s_open && !s_ucdd && H().end_result == -EIO && H().end_done_seq != seq && !s_conns);
 open_fail = 1; mark();
 (void)ub_pres_step();
 CHECK(!strcmp(xlog, "open-failed ") && H().end_done_seq != seq);
 sim_ms += 500; mark(); (void)settle();
 CHECK(!strcmp(xlog, "open sync close ") && H().end_done_seq == seq && !H().end_result && H().state == UB_P_IDLE && !s_conns);
 cases++;
 /* a fresh connection whose XSync reports an error does not confirm */
 reset();
 show_first_cue(UB_SRC_TEXT);
 { unsigned i; for (i = 0; i < 5; i++) unmap_err[i] = 8; unmap_err_n = 5; }
 seq = ub_pres_end(1);
 { int i; for (i = 0; i < 4; i++) { (void)ub_pres_step(); sim_ms += 500; } }
 conn_sync_err = 1; (void)ub_pres_step();
 CHECK(H().end_done_seq != seq && H().end_result == -EIO);
 sim_ms += 500; (void)settle();
 CHECK(H().end_done_seq == seq && !H().end_result);
 cases++;
}

/* the planned send: on a locked grid a timed commit's updates go out at the plan's send time, after the
 * presenter waited for it; the landing teaches the kind's lead; a want change during the wait is seen by
 * the authorisation right before the first X call. A TEXT binding: the fake source names the frame of a
 * media time as TEXT's does (PGS keeps stage 1's schedule, subtitle_pgs_test) */
static void timing_cases(void) {
 struct ub_pres_source p;
 struct ub_vsg_view v;
 struct ub_drt_host h = {&fake_x, 0, f_now, f_sleep_gate, f_clock, f_rate};
 uint64_t u0;
 reset();
 ub_pres_setup(ub_drt_init(&drt, &h));
 vs_period = 1000.0 / 23.976; vs_phase = (double)sim_ms + 7.3;
 { int i; for (i = 1; i <= 12; i++) (void)ub_vsg_observe((int64_t)(vs_phase + i * 3 * vs_period + 0.5)); }
 ub_vsg_view(&v); CHECK(v.locked);
 sim_ms = (uint64_t)(vs_phase + 40 * vs_period);
 p = source(UB_SRC_TEXT); at_media(0);
 CHECK(ub_pres_attach(1, 1, &p) && ub_pres_visible(1, 1));
 advance(1100);
 CHECK(H().vis == UB_PV_SHOWING && drt.frame >= 0);
 CHECK(update_plan_ms > 0 && last_update_ms == (uint64_t)update_plan_ms);   /* sent exactly at the plan's send time */
 CHECK(drt.sent_ms == (int64_t)last_update_ms && drt.sent_ms - drt.began_ms >= 3);    /* after the wait (TEXT's 5 ms compose estimate), not at the wake */
 CHECK(drt.done_ms - update_target_ms >= -1 && drt.done_ms - update_target_ms <= 1);   /* on the aimed vsync */
 CHECK(drt.k[UB_SRC_TEXT].lead.seen >= 1 && !drt.k[UB_SRC_PGS].lead.seen);           /* the kind's own lead */
 cases++;
 /* the source refuses at the authorisation (its token moved): nothing sent, the written rectangle stays
  * pending damage; the window's content is unknown, so what belongs on screen now goes out (a clear
  * carrying the refused frame's area), then the cue on time */
 advance(1000);                                    /* the cue ends: a clear */
 src.refuse = 1; u0 = (uint64_t)cupdates;
 advance(1000);                                    /* the second cue: written, waited, refused, then sent */
 CHECK(!src.refuse && H().abandoned == 1 && (uint64_t)cupdates == u0 + 2 && H().vis == UB_PV_SHOWING);
 CHECK(last_update_rect.x <= 200 && last_update_rect.x + last_update_rect.w >= 600 && drt.drawn_n == 1 && drt.drawn[0].x == 200);
 cases++;
 /* Off during the planned-send wait: seen by the authorisation, the frame not sent; hidden: the whole
  * buffer cleared, and the areas of ours (the refused frame's included) sent cleared before the unmap */
 advance(1000);
 in_sleep = w_off; u0 = (uint64_t)cupdates;
 advance(1950);                                    /* the third cue (6 s): written, waited, refused */
 CHECK((uint64_t)cupdates == u0 + 1 && !in_sleep && H().vis == UB_PV_VIEWER_HIDDEN && H().abandoned == 2 && !s_mapped && !drt.drawn_n && screen_clear());
 CHECK(last_update_rect.x <= 300 && last_update_rect.x + last_update_rect.w >= 700 && strstr(xlog, "update unmap sync "));
 CHECK(ub_pres_visible(1, 1)); advance(10);
 CHECK((uint64_t)cupdates == u0 + 2 && H().vis == UB_PV_SHOWING && last_update_rect.x == 300);
 cases++;
 /* an END during the wait: the frame not sent; the confirmation sends the cleared areas, then unmaps */
 in_sleep = w_end; u0 = (uint64_t)cupdates; mark();
 advance(3000);
 CHECK((uint64_t)cupdates == u0 + 1 && strstr(xlog, "update unmap sync destroy") && !in_sleep && H().state == UB_P_IDLE && H().end_done_seq == H().end_seq && !s_open);
 cases++;
}

/* probes in the mapped, empty window learn the grid before the first content; the rate hint reaches the
 * grid; the health snapshot carries the grid and the X error count */
static void probe_cases(void) {
 struct ub_pres_source p;
 struct ub_vsg_view v;
 reset();
 vs_period = 1000.0 / 59.94; vs_phase = (double)sim_ms + 3.1;
 src.hint = 23976;
 p = source(UB_SRC_TEXT); at_media(0);
 CHECK(ub_pres_attach(1, 1, &p) && ub_pres_visible(1, 1));
 /* nothing due within 500 ms for a while: content at 3 s, mapped 1.5 s ahead, probes until 2.5 s */
 src.cues = film + 1; src.n = 5;
 advance(2400);
 ub_vsg_view(&v);
 CHECK(s_mapped && v.locked && v.rate == 59.94 && drt.k[UB_SRC_TEXT].runs >= 1 && updates >= 6);
 CHECK(ub_vsg.hint == 23.976);
 advance(700);
 CHECK(H().vis == UB_PV_SHOWING && H().grid_locked && H().grid_gen == v.gen);
 /* the lead learnt from the run (no more runs wanted); forgotten while a cue shows, it is learnt again
  * between contents (the cue cleared, the next 2 s away), with the window holding cleared areas of ours */
 CHECK(drt.k[UB_SRC_TEXT].lead.seen >= UB_PGS_VS_LEAD_KNOWN);
 ub_vs_lead_reset(&drt.k[UB_SRC_TEXT].lead); drt.k[UB_SRC_TEXT].probe_after = 0;
 { unsigned runs = drt.k[UB_SRC_TEXT].runs; int u = updates, c = cupdates;
   advance(1500);
   CHECK(drt.drawn_n &&H().vis == UB_PV_IDLE_TRANSPARENT && drt.k[UB_SRC_TEXT].runs > runs && updates - u > cupdates - c + 1); }
 cases++;
}

/* PR13: a phase shift at the same rate. TEXT shows on a locked 59.94 Hz grid; while a
 * TEXT commit waits for its planned send, the output's phase moves by 7.3 ms (a mode re-set at the same
 * rate) and the grid relocks on the moved completions: the same rate and generation, a new revision. The
 * waiting plan was made on the old revision: it goes out at once, untimed, and teaches no lead. Then TEXT ->
 * PGS inside the playback (T4, the window kept): PGS's sets go out and its next one is planned on its own
 * lead on the new phase; TEXT's lead is not touched by it. */
static uint32_t pr13_rev0;
static void pr13_relock(void) {                  /* inside the wait: the moved phase's completions */
 static const unsigned char gap[16] = {0, 29, 7, 21, 3, 35, 11, 17, 5, 25, 13, 2, 23, 9, 31, 15};
 struct ub_vsg_view v;
 unsigned i;
 double t = (double)sim_ms;
 vs_phase += 7.3;
 for (i = 0; i < 16; i++) { t += 30 + gap[i]; (void)ub_vsg_observe((int64_t)sync_done((uint64_t)t)); }
 ub_vsg_view(&v);
 CHECK(v.locked && v.rev != pr13_rev0);
}
static void phase_shift_case(void) {
 struct ub_pres_source p;
 struct ub_vsg_view v;
 struct ub_drt_host h = {&fake_x, 0, f_now, f_sleep_gate, f_clock, f_rate};
 struct ub_vs_lead text0;
 uint32_t gen0, seen0;
 double off;
 reset();
 ub_pres_setup(ub_drt_init(&drt, &h));
 vs_period = 1000.0 / 59.94; vs_phase = (double)sim_ms + 3.3;
 { int i; for (i = 1; i <= 12; i++) (void)ub_vsg_observe((int64_t)(vs_phase + i * 3 * vs_period + 0.5)); }
 ub_vsg_view(&v); CHECK(v.locked && v.rate == 59.94);
 gen0 = v.gen;
 sim_ms = (uint64_t)(vs_phase + 40 * vs_period);
 p = source(UB_SRC_TEXT); at_media(0);
 CHECK(ub_pres_attach(1, 1, &p) && ub_pres_visible(1, 1));
 advance(1100);                                    /* cue 1 on the grid: TEXT's lead learns */
 CHECK(H().vis == UB_PV_SHOWING && drt.frame >= 0 && drt.k[UB_SRC_TEXT].lead.seen >= 1);
 advance(1400);                                    /* 2.5 s: cue 1 cleared; cue 2 (3.0 s) next */
 ub_vsg_view(&v); pr13_rev0 = v.rev;
 seen0 = drt.k[UB_SRC_TEXT].lead.seen;
 in_sleep = pr13_relock;
 advance(560);                                     /* cue 2: planned on the old revision, the grid moves in its wait */
 ub_vsg_view(&v);
 CHECK(!in_sleep && v.locked && v.rate == 59.94 && v.gen == gen0 && v.rev != pr13_rev0);   /* rev + 1, gen the same */
 CHECK(H().vis == UB_PV_SHOWING && drt.frame == -1);                                         /* sent untimed */
 CHECK(drt.k[UB_SRC_TEXT].lead.seen == seen0);                                               /* and no vote */
 text0 = drt.k[UB_SRC_TEXT].lead;
 {   /* T4: PGS of the same playback; the window kept */
  struct ub_pres_source q = source(UB_SRC_PGS);
  int conns = s_conns;
  CHECK(ub_pres_attach(1, 2, &q));
  advance(3500);                                   /* 6.0 s: cue 3, PGS's first commit */
  CHECK(H().kind == UB_SRC_PGS && H().bind_id == 2 && s_conns == conns && H().vis == UB_PV_SHOWING);
 }
 {   /* PGS's next plan (cue 3's end) on PGS's own lead and the new phase */
  int64_t wake = 0, frame = -1;
  drt.rt.plan(&drt, UB_SRC_PGS, (int64_t)sim_ms + 400, &wake, &frame);
  CHECK(frame >= 0 && drt.locked && drt.kind == UB_SRC_PGS && drt.plan_rev != pr13_rev0);
  off = (double)drt.target_ms - vs_phase; off -= vs_period * (double)(long)(off / vs_period); if (off < 0) off += vs_period;
  CHECK(off < 1.0 || off > vs_period - 1.0);                                                 /* a vsync of the new phase */
 }
 CHECK(drt.k[UB_SRC_PGS].lead.seen >= 1 && !memcmp(&drt.k[UB_SRC_TEXT].lead, &text0, sizeof text0));
 cases++;
}

/* an idle unmap whose XSync counts an X error is not taken as done (the window is
 * still possibly mapped); an END right after it unmaps again in its confirmation, and the window is never
 * destroyed while the server still has it mapped. Finding 9: an X error delivered in the window's setup
 * XSync is a failed open (WINDOW_FAILED, nothing left open), not an open window. */
static void sol_r1_cases(void) {
 int i, u0;
 uint32_t seq;
 reset();
 show_first_cue(UB_SRC_TEXT);
 src.n = 1;                                        /* nothing after the first cue: the idle unmap comes */
 unmap_err[0] = 8; unmap_err_n = 1; unmap_err_i = 0;
 for (i = 0; i < 100 && !unmap_err_i; i++) advance(100);
 CHECK(unmap_err_i == 1 && s_mapped && s_open);   /* the idle unmap failed: the server still maps it */
 u0 = unmaps; mapped_at_destroy = -1;
 seq = ub_pres_end(1); (void)settle();
 CHECK(unmaps == u0 + 1 && mapped_at_destroy == 0 && H().end_done_seq == seq && !H().end_result && H().state == UB_P_IDLE && !s_open);
 cases++;
 reset();
 {
  struct ub_pres_source p = source(UB_SRC_TEXT);
  at_media(0);
  pend_code = 8; pend_req = 1;                    /* refused by the server, delivered in the setup XSync */
  CHECK(ub_pres_attach(1, 1, &p) && ub_pres_visible(1, 1));
  advance(1100);
  CHECK(H().attach == UB_PA_WINDOW_FAILED && H().state == UB_P_ATTACHING && !s_open && !s_ucdd && !s_conns && !pend_code);
  CHECK(ub_pres_attach(1, 2, &p)); advance(300);     /* a new binding opens again; cue 1 (1.0-2.0 s) shows */
  CHECK(H().attach == UB_PA_OPEN && s_open && H().vis == UB_PV_SHOWING);
 }
 cases++;
 /* the detach variant: the unbound window's unmap fails; it is still
  * taken as mapped (retried after UB_PRES_END_RETRY_MS, not at once), and the END unmaps it before the
  * window is destroyed */
 reset();
 show_first_cue(UB_SRC_TEXT);
 CHECK(ub_pres_detach(1, 1));                     /* the binding goes: cleared, the window kept until idle */
 unmap_err[0] = 8; unmap_err_n = 1; unmap_err_i = 0;
 i = settle();
 CHECK(unmap_err_i == 1 && s_mapped && s_open && i == (int)UB_PRES_END_RETRY_MS && !H().bind_id);
 u0 = unmaps; mapped_at_destroy = -1;
 seq = ub_pres_end(1); (void)settle();
 CHECK(unmaps == u0 + 1 && mapped_at_destroy == 0 && H().end_done_seq == seq && !H().end_result && H().state == UB_P_IDLE && !s_open);
 cases++;
}

int main(void) {
 screen = malloc(UB_DVX_BUFFER_BYTES);
 CHECK(screen);
 hide_cases();
 timing_cases();
 probe_cases();
 phase_shift_case();
 sol_r1_cases();
 free(screen);
 printf("davex_rt_test passed: %u cases; open and release order, the confirmed hide (clear, unmap, XSync), BadWindow then a bare XSync, another error then the unmap again, three failed retries then a fresh connection (failing once), the planned-send wait (sent at the plan's time, on the aimed vsync, the kind's lead taught), a refusal at the authorisation (no X call, the written area pending and sent with the retry), Off and END during the wait (no X call, hidden or released), probes learning the grid before the first content and the lead again between contents, the rate hint, health, PR13 (a phase shift at the same rate: a new revision, the waiting plan sent untimed with no vote, PGS's first set on its own lead on the new phase); an idle or unbound window's unmap with an X error still taken as mapped (retried after 500 ms) and unmapped by the END before its destroy; no presenter lock held in any X call\n", cases);
 return 0;
}
