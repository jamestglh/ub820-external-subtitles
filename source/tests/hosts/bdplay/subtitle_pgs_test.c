/* PGS mode through the real controller (backend.c + pgs_mode.h) and the one presenter (present.c, linked;
 * its DAVEX runtime in backend.c): listing, selection from an SRT (the test engine in TEXT's place) and
 * back, the schedule (playback, seeks, palette-only updates, sync, display, text level), the screen buffer
 * against an independent decode, scaling of a 720p canvas, the hooks the firmware calls (Open, Draw, Close,
 * Set_Attr, Set_DisplayMode), an unusable UFS_Seek, a non-PGS .sup and the memory released at Close; the
 * PGS timing on a simulated player; PR18b (the one presenter with the PGS source against stage 1 frozen)
 * and PR16 (the PGS frame slots). The decode thread and the presenter run inline (UB_PGS_NO_THREAD, the
 * presenter stepped by the test and by the hooks' wait); UFS, X11, Xdx and UCDD are fakes. */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#define UB_PGS_NO_THREAD 1
static char play_path[160], lock_path[160], log_path[160];   /* log_path: the frozen stage-1 reference's own log */
#define UB_PLAY_DAT play_path
#define UB_PLAY_LOCK lock_path
#define UB_SUB_SELECTION_FILE "/tmp/ub820-subtitle-pgs-test.selection"
#include "tests/hosts/bdplay/bdplay_units.h"
#include "tests/hosts/bdplay/picker_world.h"
#include "tests/platform/log/log_demux.h"   /* the one RAM log's channels read back */
#define SR_PGS_LOG log_path
#include "pgs_stage1_ref.h"   /* stage 1 as before the one presenter (PR18b compares the one presenter against it) */
/* G1: the old screen owners and everything that arbitrated between them are gone from
 * the payload's unit (backend.c with pgs_mode.h, text_mode.h and the DAVEX runtime): each name below
 * collides with a leftover definition and the build fails. Xlib, Xdx and UCDD outside
 * hosts/bdplay/present/ are refused by boundaries.py (its x11 rule; no bdplay entry is left in the
 * ratchet), and every thread by its owner entries. */
#if __has_include("hosts/bdplay/present/davex_present.h")
#error "G1: davex_present.h (TEXT's DAVEX screen owner) is back"
#endif
enum ub_g1_gone {
 ub_pgs_screen_lock, ub_pgs_pub_lock, ub_pgs_commit_lock, ub_pgs_commit_unlock, ub_scr_claim, ub_scr_revoke, ub_scr_mine,
 ub_scr_close, ub_pgs_scr, ub_pgs_scr_live, ub_pgs_tkt, ub_pgs_worker, ub_pgs_service, ub_pgs_map_now, ub_pgs_screen_commit,
 ub_pgs_vs_probe, ub_pgs_scr_snap, ub_pgs_hold, ub_pgs_send_hold, ub_pgs_claim_hold, ub_pgs_set_display, ub_pgs_display_on,
 ub_text_dvx, ub_text_presenter, ub_text_present, ub_text_s, ub_text_session_current, ub_text_session_hold, ub_text_session_release,
 ub_text_commit_still, ub_text_commit_done, ub_text_set_display, ub_text_display_on, ub_text_wake_pres
};
struct ub_dvx { int g1; };
struct ub_pgs_screen { int g1; };
#include "fake_engine.h"
#include "tests/lib/pgs/pgs_encoder.h"
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <time.h>
#ifndef PGS_BENCH_SETS
#define PGS_BENCH_SETS 400
#endif
/* PR16's cycles with real threads: 100 in the ASan build; run_tests.py's ThreadSanitizer build
 * (subtitle_pgs_tsan_test) runs 1000, 200 with --quick */
#ifndef PR16_CYCLES
#define PR16_CYCLES 100
#endif

#define CHECK(c) do { if (!(c)) { printf("subtitle_pgs_test FAILED: %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

/* ----------------------------------------- the SRT engine (fake_engine.h) */
static uint32_t clock_value = 1;
static unsigned char loaded_value;
static int pgs_on(void) { return eng_now() == &ub_engine_pgs; }
static void srt_start_check(const char *path) {
 (void)path;
 CHECK(!pgs_on());
}

/* --------------------------------------------------------------- UFS */
struct fake_file { const char *path; const uint8_t *data; size_t n; };
static struct fake_file files[32];
static unsigned nfiles;
static struct { int used; unsigned file; uint64_t pos; } handles[16];
static int seek_mode;           /* 0 right, 1 refuses, 2 reports success but lands 7 bytes late */
static unsigned ufs_opens, ufs_closes, ufs_seeks, ufs_inits, open_handles;
static void add_file(const char *path, const uint8_t *data, size_t n) { CHECK(nfiles < sizeof files / sizeof files[0]); files[nfiles++] = (struct fake_file){path, data, n}; }
static int f_init(void) { ufs_inits++; return 0; }
static unsigned f_open_fail_nth;   /* G7c: the nth open from now on fails (1 = the next) */
static int f_open(const char *path, uint32_t flags, uint32_t mode, uint32_t *h) {
 unsigned i, k;
 (void)flags; (void)mode;
 if (f_open_fail_nth && !--f_open_fail_nth) return -2;
 for (i = 0; i < nfiles; i++)
  if (!strcmp(files[i].path, path)) {
   for (k = 1; k < 16; k++) if (!handles[k].used) { handles[k].used = 1; handles[k].file = i; handles[k].pos = 0; *h = k; ufs_opens++; open_handles++; return 0; }
   return -10;
  }
 return -2;
}
static unsigned long f_reads;      /* every read through the file layer */
static const char *f_read_fail_path;   /* reads of this file from f_read_fail_at on fail (a cut index) */
static uint64_t f_read_fail_at;
static const char *f_read_once_path;   /* this file answers its first read, then every read fails */
static unsigned f_read_once_n;
static int f_read(uint32_t h, void *buf, uint64_t n, uint64_t *got) {
 const struct fake_file *f;
 uint64_t k;
 CHECK(h < 16 && handles[h].used);
 f = &files[handles[h].file];
 if (f_read_once_path && !strcmp(f->path, f_read_once_path) && f_read_once_n++) return -5;
 if (f_read_fail_path && !strcmp(f->path, f_read_fail_path) && handles[h].pos >= f_read_fail_at) return -5;
 k = handles[h].pos >= f->n ? 0 : f->n - handles[h].pos;
 if (k > n) k = n;
 if (f_read_fail_path && !strcmp(f->path, f_read_fail_path) && handles[h].pos + k > f_read_fail_at) k = f_read_fail_at - handles[h].pos;   /* short, then the error */
 memcpy(buf, f->data + handles[h].pos, (size_t)k);
 f_reads++;
 handles[h].pos += k;
 *got = k;
 return 0;
}
static int f_seek(uint32_t h, int64_t off, int whence, int64_t *pos) {
 CHECK(h < 16 && handles[h].used && whence == 0 && pos);
 ufs_seeks++;
 if (seek_mode == 1) return -5;
 handles[h].pos = (uint64_t)off + (seek_mode == 2 ? 7 : 0);
 *pos = off;
 return 0;
}
static int f_close(uint32_t h) { CHECK(h < 16 && handles[h].used); handles[h].used = 0; ufs_closes++; open_handles--; return 0; }
/* listing: a fixed folder */
static const char *dir_names[] = {"sub.srt", "movie.sup", "notes.txt", "MOVIE720.SUP", "garbage.sup"};
static unsigned dir_next;
int UFS_OpenDir(const char *path, uint32_t *h) { (void)path; *h = 1; dir_next = 0; return 0; }
int UFS_ReadDir(uint32_t h, void *p, void **res) {
 unsigned char *r = p;
 (void)h;
 if (dir_next >= sizeof dir_names / sizeof dir_names[0]) { *res = 0; return 0; }
 r[10] = 8; snprintf((char *)r + 11, 0x100, "%s", dir_names[dir_next++]); *res = p; return 0;
}
int UFS_CloseDir(uint32_t h) { (void)h; return 0; }

/* --------------------------------------------------- X11 / Xdx / UCDD */
#define FAKE_ADDRESS 0x90000000u
static uint8_t *screen;
/* every call into the fake X11 / Xdx / UCDD, hashed with the simulated time and its arguments: two
 * paths made the same calls at the same times iff their traces are equal (pr18b_equivalence) */
static uint64_t sim_clock_ms(void);
static uint64_t xt_hash = 1469598103934665603ull;
static unsigned xt_calls;
static FILE *xt_file;               /* diagnostics: UB820_PGS_XTRACE=<file prefix> writes every call of an eq run */
/* the calls themselves, kept during an eq run (PR18b aligns the two paths' traces call by call) */
struct eq_x { uint64_t op, t, a, b; };
#define EQ_XT 1024u
static struct eq_x *xt_rec;
static void xt(unsigned op, uint64_t a, uint64_t b) {
 uint64_t w[4] = {op, sim_clock_ms(), a, b};
 unsigned i;
 if (xt_file) { fprintf(xt_file, "%u %llu %llx %llx", op, (unsigned long long)w[1], (unsigned long long)a, (unsigned long long)b); fputc(10, xt_file); }
 for (i = 0; i < 4; i++) xt_hash = (xt_hash ^ w[i]) * 1099511628211ull;
 if (xt_rec && xt_calls < EQ_XT) xt_rec[xt_calls] = (struct eq_x){w[0], w[1], w[2], w[3]};
 xt_calls++;
}
/* PR18b's marks: where in the X trace an event an allowance names happened (eq_run) */
enum {EQ_M_HIDE = 1, EQ_M_RETRY_D, EQ_M_RETRY_X, EQ_M_SWITCH};
static void eq_mark(unsigned kind);
static int x_open_calls, x_close_calls, mapped, map_calls, unmap_calls, ucdd_maps, ucdd_unmaps, x_buffer_pitch;
static struct { int16_t x, y; uint16_t w, h; } last_update;
static unsigned updates;
static char dpy_token;
static int x_open_fail;   /* the next x_open calls that fail */
static void *x_open(const char *name) { CHECK(!strcmp(name, ":0.9")); xt(1, 0, 0); x_open_calls++; if (x_open_fail) { x_open_fail--; return 0; } return &dpy_token; }
static unsigned long x_root(void *d) { CHECK(d == &dpy_token); return 0x10; }
static unsigned long x_create(void *d, unsigned long root, int x, int y, unsigned w, unsigned h, unsigned bw, unsigned long b, unsigned long bg) {
 CHECK(d == &dpy_token && root == 0x10 && !x && !y && w == 1920 && h == 1080 && !bw && !b && bg == 0xffffff00ul);
 xt(2, 0, 0);
 return 0x20;
}
static int x_layer(void *d, unsigned long w, int l) { CHECK(d == &dpy_token && w == 0x20 && l == 0); xt(3, 0, 0); return 0; }
/* Simulated clock and X latency for the timing test (off elsewhere). */
static int sim_on;
static uint64_t sim_ms, sim_sync_ms = 33, sim_map_ms = 40, sim_unmap_ms = 25, sim_setup_ms = 120;
static uint64_t sim_now(void) { return sim_ms; }
static uint64_t sim_clock_ms(void) { return sim_ms; }
static void sim_samples(void);
static void sim_cost(uint64_t ms) { if (sim_on) { sim_ms += ms; sim_samples(); } }
static void sim_sleep(unsigned ms) { sim_cost(ms); }
/* Vsync server model: a sync completes on the first vsync at least the
 * server's processing time after it was issued (vsync k at sim_vs_phase +
 * k * period), read by a millisecond clock as the real one is. 0 = fixed
 * latency. The processing time is what the player showed: more than 12.7 ms
 * (at 60 Hz an update sent 4 ms after a vsync never made the next one, 191
 * of 191) and up to ~20 ms (at 24p updates sent 20 ms before a vsync made
 * it): sim_proc_ms + 0..sim_proc_jitter ms, and every sim_spike_every-th
 * update sim_spike_ms more (the server stalls the player showed at 24p). */
static double sim_vs_period, sim_vs_phase;
static uint64_t sim_proc_ms = 13, sim_proc_jitter = 6, sim_spike_ms, sim_spike_every;
static uint32_t sim_proc_seed = 1, sim_syncs;
/* a burst: syncs sim_burst_from + 1 .. sim_burst_from + sim_burst_n (counted
 * in sim_syncs) take sim_burst_ms longer (a 60 Hz soak: runs of
 * 70-98 ms completions among 29-38 ms ones) */
static uint32_t sim_burst_from, sim_burst_n;
static uint64_t sim_burst_ms;
/* the next sim_unpaced syncs complete sim_unpaced_ms after the send, off any
 * vsync (as the player's 12 probes did, 2 ms each, while the output
 * switched to 24p at title start) */
static unsigned sim_unpaced;
static uint64_t sim_unpaced_ms;
/* when an update sent at ms `sent` completes (the server's state moves on) */
static uint64_t sim_vsync_at(uint64_t sent) {
 uint64_t proc = sim_proc_ms;
 double t, k, v;
 sim_proc_seed = sim_proc_seed * 1103515245u + 12345u;
 proc += (sim_proc_seed >> 16) % (sim_proc_jitter + 1);
 ++sim_syncs;
 if (sim_spike_every && sim_syncs % sim_spike_every == 0) proc += sim_spike_ms;
 if (sim_syncs > sim_burst_from && sim_syncs - sim_burst_from <= sim_burst_n) proc += sim_burst_ms;
 t = (double)(sent + proc); k = (t - sim_vs_phase) / sim_vs_period;
 long n = (long)k;
 if ((double)n < k) n++;
 v = sim_vs_phase + n * sim_vs_period;
 return (uint64_t)v;
}
static void sim_vsync_sync(void) {
 if (sim_unpaced) { sim_unpaced--; sim_cost(sim_unpaced_ms); return; }
 sim_ms = sim_vsync_at(sim_ms);
 sim_samples();
}
static int x_buffer(void *d, unsigned long w, int fmt, uint32_t a, int pitch, int ww, int hh) {
 xt(4, a, (uint64_t)pitch);
 sim_cost(sim_setup_ms);
 CHECK(d == &dpy_token && w == 0x20 && !fmt && a == FAKE_ADDRESS && ww == 1920 && hh == 1080);
 x_buffer_pitch = pitch; return 0;
}
static void (*x_update_hook)(void);
static int eq_xerr_armed, eq_xerr_pending;   /* the next XSync after an update with content reports an X protocol error */
static int x_update(void *d, unsigned long w, void *r, int flag) { CHECK(d == &dpy_token && w == 0x20 && !flag); memcpy(&last_update, r, sizeof last_update);
 if (eq_xerr_armed && last_update.w > 1) { eq_xerr_armed = 0; eq_xerr_pending = 1; } xt(5, (uint64_t)(uint16_t)last_update.x << 16 | (uint16_t)last_update.y, (uint64_t)last_update.w << 16 | last_update.h); updates++; sim_cost(1); if (x_update_hook) x_update_hook(); return 0; }
static int x_map(void *d, unsigned long w) { (void)d; (void)w; xt(6, 0, 0); mapped = 1; map_calls++; sim_cost(sim_map_ms); return 0; }
static int x_unmap(void *d, unsigned long w) { (void)d; (void)w; xt(7, 0, 0); mapped = 0; unmap_calls++; sim_cost(sim_unmap_ms); return 0; }
static int x_destroy(void *d, unsigned long w) { (void)d; (void)w; xt(8, 0, 0); return 0; }
static void (*x_sync_hook)(void);   /* runs inside the XSync (the screen lock held by the caller) */
static void *handler_set;
static int x_sync(void *d, int discard) {
 (void)d; (void)discard;
 xt(9, 0, 0);
 if (sim_on && sim_vs_period > 0) sim_vsync_sync(); else sim_cost(sim_sync_ms);
 if (eq_xerr_pending && handler_set) {           /* BadMatch on XdxUpdateWindow (a request the server refused) */
  struct ub_x_error_event ev;
  memset(&ev, 0, sizeof ev); ev.display = d; ev.error_code = 8; ev.request_code = 151;
  eq_xerr_pending = 0;
  eq_mark(EQ_M_RETRY_X);
  ((int (*)(void *, void *))handler_set)(d, &ev);
 }
 if (x_sync_hook) x_sync_hook();
 return 0;
}
static unsigned flushes;
static int x_flush(void *d) { CHECK(d == &dpy_token); xt(10, 0, 0); flushes++; return 0; }
static int x_close(void *d) { CHECK(d == &dpy_token); xt(11, 0, 0); x_close_calls++; return 0; }
static void *x_handler(void *h) { handler_set = h; return 0; }
static int ucdd_map(uint32_t id) { CHECK(id == 0x333); xt(12, 0, 0); ucdd_maps++; return 0; }
static int ucdd_info(uint32_t id, void *p) {
 uint32_t *i = p;
 CHECK(id == 0x333);
 i[0] = 1; i[1] = 0; i[2] = FAKE_ADDRESS; i[3] = 0xb0000000u; i[4] = 0x7e9000u;
 return 0;
}
static int ucdd_unmap(uint32_t id) { CHECK(id == 0x333); xt(13, 0, 0); ucdd_unmaps++; return 0; }
static uint8_t *buffer_at(uint32_t a) { return a == FAKE_ADDRESS ? screen : 0; }
/* MOC FrameRate as the firmware would answer (0: no answer, as without
 * an RPC reply); every query counted. */
static int sim_moc_code;
static unsigned moc_queries;
static int moc_get(void *pairs, int count) {
 struct { uint16_t key; int16_t value; } *p = pairs;
 int i;
 moc_queries++;
 for (i = 0; i < count; i++) {
  if (p[i].key == 0x9b && sim_moc_code) p[i].value = (int16_t)sim_moc_code;
  if (p[i].key == 0x9a) p[i].value = 7;
 }
 return sim_moc_code ? 0 : -1;
}
static const struct ub_pgs_platform fake_platform = {
 f_init, f_open, f_read, f_seek, f_close, moc_get, ub_obs_read, ub_clock_read, ub_hrt_next_vsync
};
/* the window's calls, as the presenter's DAVEX runtime makes them */
static const struct ub_dvx_x fake_x = {x_open, x_root, x_create, x_layer, x_buffer, x_update,
 x_map, x_unmap, x_destroy, x_sync, x_close, x_handler, ucdd_map, ucdd_info, ucdd_unmap, buffer_at, x_flush};
/* the host's output-profile observer (output_observer.h) as its thread would run it while subtitles show */
static int on_ref;   /* the scenario drives the frozen stage-1 reference (pgs_stage1_ref.h), not the presenter */
static int pres_shown_now(void);
static void obs_tick(void) { (void)ub_obs_step(ub_pgs_ms(), on_ref ? sr_pgs_display_on() : pres_shown_now(), 0); }
static void w_clock(uint64_t ticks, uint64_t stamp, int precise) { if (on_ref) sr_pgs_clock(ticks, stamp, precise); else ub_pgs_clock(ticks, stamp, precise); }
static void w_coarse(uint64_t ticks, uint64_t stamp) { if (on_ref) sr_pgs_clock(ticks, stamp, 0); else ub_pgs_clock_coarse(ticks, stamp); }   /* a Draw second */

/* ------------------------------------------------- the presenter path: the one presenter, the PGS source */
/* The one presenter on backend.c's DAVEX runtime over the fake X calls (ub_test_presenter), and the PGS
 * decode thread (ub_pgs_produce), stepped inline. The controller is backend.c (a SELECT, the hooks) in the
 * cases through the controller, or the test (pp_ctl) in the engine-level cases (PR18b, PR16): there a PGS
 * session is bound with a new bind_id per session, the display intent is the test's (pp_display) and the
 * playback ends when PGS stops. Two threads at one instant: each runs again while the other woke it (a wish
 * posted; the set waited for published) or it asked to; then the earlier timeout. */
static int pp_ctl, pp_display = 1;
static uint32_t pp_play = 1, pp_bind = 1000, pp_session;
static int pp_vis = -1;
static unsigned pp_wakes;
static void pp_wake(void) { pp_wakes++; ub_pres_wake(); }
static void pres_presenter(int ctl) { ub_test_presenter(&fake_x); pp_ctl = ctl; pp_session = 0; pp_vis = -1; pp_display = 1; pp_play = 1; }
static void pres_begin(void) { pres_presenter(1); }
static struct ub_pres_health pres_health(void) { struct ub_pres_health h; ub_pres_health(&h); return h; }
static int pres_shown_now(void) { return pp_ctl ? pp_display && ub_pgs_ctl.want : own_display_on(); }
/* a playback the test starts without the firmware's Open (the session flag set directly): its own playback
 * generation, as the Open hook gives it, so the presenter binds it after the last one's END */
static void new_playback(void) { ub_test_playback(); }
/* the test as the controller (pp_ctl), inline */
static void pres_sync(void) {
 uint32_t gen;
 int want;
 if (!pp_ctl) return;
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 gen = ub_pgs_ctl.gen; want = ub_pgs_ctl.want;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 if (want && gen != pp_session) {
  struct ub_pres_source src = {sizeof src, UB_SRC_PGS, &ub_pgs_source_ops, 0, gen, UB_PGS_PREMAP_MS, UB_PGS_UNMAP_IDLE_MS, 0};
  CHECK(ub_pres_attach(pp_play, ++pp_bind, &src));
  pp_session = gen; pp_vis = -1;
 }
 if (!want && pp_session) { (void)ub_pres_end(pp_play); pp_play++; pp_session = 0; pp_vis = -1; }
 if (pp_session && pp_display != pp_vis) { CHECK(ub_pres_visible(pp_play, pp_display)); pp_vis = pp_display; }
}
static void (*pp_after_produce)(void);   /* tests: right after a step of the decode thread */
static int pp_produce(void) { int t = ub_pgs_produce(); if (pp_after_produce) pp_after_produce(); return t; }
static int pres_service(void) {
 int i, t = 0, tp = 0, pres_due = 1, prod_due = 1;
 unsigned pw = pp_wakes;
 ub_pgs_src_wake_presenter = pp_wake;              /* counted (ub_test_reset installs ub_pres_wake) */
 for (i = 0; i < 10000 && (pres_due || prod_due); i++) {
  if (prod_due) { tp = pp_produce(); prod_due = !tp; }            /* the decode thread until it waits */
  if (pp_wakes != pw) { pw = pp_wakes; pres_due = 1; }            /* it published what the presenter waits for */
  if (pres_due) {
   uint32_t k0 = ub_precision_wake_generation(&ub_pgs_wake);
   pres_sync();
   t = ub_pres_step();
   pres_due = !t;
   if (ub_precision_wake_generation(&ub_pgs_wake) != k0) prod_due = 1;   /* a wish posted: the decode thread runs */
  }
 }
 CHECK(i < 10000);                                 /* the two settled */
 return tp > 0 && tp < t ? tp : t;
}
/* the END confirmed and the session's memory released, as the Close hook leaves them */
/* the stock SessionEnd original as 1.82 runs it with a subtitle loaded: it calls Close (nested) */
static int nested_seen_end, nested_close_rc = -1, nested_confirmed;
static uint32_t nested_end0, nested_end1;
static int nested_original(int notify) {
 struct ub_pres_health h = pres_health();
 (void)notify;
 nested_seen_end = h.end_seq != nested_end0 && h.end_done_seq != h.end_seq;   /* E1 asked the END before the original ran */
 nested_end1 = h.end_seq;
 nested_close_rc = ub_hook_close();
 h = pres_health();
 nested_confirmed = h.end_done_seq == h.end_seq && h.state == UB_P_IDLE;            /* C2: the nested Close waited for it */
 return 7;
}
/* stock 0x18544 (the OPTIONS popup's External row) as the viewer turns subtitles Off: it toggles play_dat
 * b5 (not modelled here) and calls the display wrapper, which calls Set_DisplayMode(1) on this thread */
static int viewer_toggle_off(int how) { (void)how; return ub_hook_set_display(1); }
static void pres_settle(void) {
 int i;
 for (i = 0; i < 100; i++) {
  struct ub_pres_health h;
  (void)pres_service();
  h = pres_health();
  if (h.state == UB_P_IDLE && h.end_done_seq == h.end_seq && !ub_pgs_sess.gen) return;
 }
 CHECK(0);
}
static int w_service(void) { return on_ref ? sr_pgs_service() : pres_service(); }
/* a FrameRate value as the observer would have published it at sim_ms (0: none) */
static void obs_set_rate(int code) {
 ub_obs.cur.rate_code = (uint32_t)code; ub_obs.cur.rate_valid = code != 0; ub_obs.cur.rate_at_ms = (uint32_t)sim_ms; ub_obs.cur.rev++;
 ub_obs_publish(&ub_obs.cur);
}

/* ---------------------------------------------------------- fixtures */
static uint32_t hash3(uint32_t x, uint32_t y, uint32_t z) {
 uint32_t h = x * 0x9e3779b1u ^ y * 0x85ebca77u ^ z * 0xc2b2ae3du; h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12; return h;
}
static struct timg *img_text(uint16_t w, uint16_t h, uint32_t seed) {
 struct timg *im = malloc(sizeof *im);
 unsigned x, y;
 CHECK(im && (im->px = calloc((size_t)w * h, 1)));
 im->w = w; im->h = h;
 for (y = 0; y < h; y++)
  for (x = 0; x < w; x++) {
   uint32_t v = 0;
   if (y > h / 8u && y < h - h / 8u && (hash3(x / 9, y / 13, seed) & 3)) v = (x % 9 == 0 || y % 13 == 0) ? 2 : 1;
   if (!(hash3(x, y, seed) % 61)) v = 3 + hash3(y, x, seed) % 250;
   im->px[(size_t)y * w + x] = (uint8_t)v;
  }
 return im;
}
static struct tpal PAL[256], PAL2[256];
static int npal;
static struct tbuf sup1080, sup720, garbage;
static struct timg *A, *B, *C, *D;
static void build_streams(void) {
 struct tds ds = {0};
 int i;
 PAL[npal++] = (struct tpal){0, 16, 128, 128, 0};
 PAL[npal++] = (struct tpal){1, 235, 128, 128, 255};
 PAL[npal++] = (struct tpal){2, 16, 128, 128, 255};
 for (i = 3; i < 255; i++) PAL[npal++] = (struct tpal){(uint8_t)i, (uint8_t)(16 + i * 219 / 255), (uint8_t)(128 + i % 40 - 20), (uint8_t)(128 - i % 30 + 15), (uint8_t)i};
 for (i = 0; i < npal; i++) { PAL2[i] = PAL[i]; PAL2[i].a = PAL[i].a / 3; }
 A = img_text(800, 90, 1); B = img_text(600, 70, 2); C = img_text(1000, 100, 3); D = img_text(500, 60, 4);
 /* 1080p: sets at 1 s (show A), 3 s (clear), 5 s (B forced, cropped),
  * 6 s (palette only), 8 s (acquisition point: C), 10 s (clear). */
 ds.w = 1920; ds.h = 1080; ds.nwin = 1; ds.win[0] = (struct twin){0, 400, 900, 1100, 120};
 ds.pts = 90000; ds.state = PGS_STATE_EPOCH_START; ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 0, .x = 560, .y = 910};
 ds.has_pds = 1; ds.npal = npal; ds.pal = PAL; ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, A, 0};
 t_ds(&sup1080, &ds);
 ds.pts = 270000; ds.state = 0; ds.ncomp = 0; ds.nobj = 0; ds.has_pds = 0; t_ds(&sup1080, &ds);
 ds.pts = 450000; ds.state = PGS_STATE_EPOCH_START; ds.ncomp = 1;
 ds.comp[0] = (struct tcomp){.obj = 1, .x = 600, .y = 900, .forced = 1, .cropped = 1, .cx = 50, .cy = 5, .cw = 500, .ch = 60};
 ds.has_pds = 1; ds.nobj = 1; ds.obj[0] = (struct tobj){1, 0, B, 0}; t_ds(&sup1080, &ds);
 ds.pts = 540000; ds.state = 0; ds.pal_update = 1; ds.pal_id = 1; ds.pds_id = 1; ds.pal = PAL2; ds.nobj = 0; ds.nwin = -1;
 t_ds(&sup1080, &ds);
 ds.pts = 720000; ds.state = PGS_STATE_ACQUISITION; ds.pal_update = 0; ds.nwin = 1; ds.pds_id = 1;
 ds.comp[0] = (struct tcomp){.obj = 2, .x = 460, .y = 920}; ds.nobj = 1; ds.obj[0] = (struct tobj){2, 0, C, 0};
 t_ds(&sup1080, &ds);
 ds.pts = 900000; ds.state = 0; ds.ncomp = 0; ds.nobj = 0; ds.has_pds = 0; t_ds(&sup1080, &ds);
 /* 720p: one set at 2 s */
 memset(&ds, 0, sizeof ds);
 ds.w = 1280; ds.h = 720; ds.nwin = 1; ds.win[0] = (struct twin){0, 390, 600, 500, 60};
 ds.pts = 180000; ds.state = PGS_STATE_EPOCH_START; ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 0, .x = 390, .y = 600};
 ds.has_pds = 1; ds.npal = npal; ds.pal = PAL; ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, D, 0};
 t_ds(&sup720, &ds);
 tb_put(&garbage, "not a subtitle stream at all", 28);
}
/* Reference picture: an independent decoder up to the last set with pts <=
 * target, expanded per pixel with plain division for scaling. */
static uint8_t *ref_canvas_mem, *ref_arena;
static void reference(const struct tbuf *sup, uint32_t target, unsigned level, int display, uint32_t *out) {
 struct pgs_decoder d;
 struct pgs_reader *r = malloc(sizeof *r);
 const uint8_t *p = sup->p;
 size_t left = sup->n;
 struct pgs_segment seg;
 const struct pgs_frame *f;
 uint32_t pal[256];
 unsigned x, y, i, shown = 0;
 CHECK(r);
 CHECK(!pgs_decoder_init(&d, ref_canvas_mem, 1920 * 1080, 1920, ref_arena, 4u << 20, 0));
 pgs_reader_init(r, 0);
 while (pgs_reader_next(r, &p, &left, &seg) == 1) {
  if (seg.type == PGS_SEG_PCS && seg.pts > target) break;
  if (pgs_decoder_segment(&d, &seg) == PGS_FRAME) shown = 1;
 }
 free(r);
 memset(out, 0, 1920u * 1080u * 4u);
 f = pgs_decoder_frame(&d);
 if (!display || !shown || f->empty) return;
 pgs_palette_to_argb32(f->palette, pal, pgs_matrix_for_size(f->width, f->height));
 for (i = 0; i < 256 && level < 255; i++) {
  uint32_t c = pal[i], rr = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
  rr = (rr * level * 257 + 32768) >> 16; g = (g * level * 257 + 32768) >> 16; b = (b * level * 257 + 32768) >> 16;
  pal[i] = (c & 0xff000000u) | (rr << 16) | (g << 8) | b;
 }
 for (i = 0; i < f->object_count; i++) {
  struct pgs_rect a = f->objects[i].area;
  if (!f->objects[i].drawn) continue;
  for (y = 0; y < 1080; y++)
   for (x = 0; x < 1920; x++) {
    unsigned cx = x * f->width / 1920, cy = y * f->height / 1080;
    if (cx < a.x || cx >= (unsigned)a.x + a.w || cy < a.y || cy >= (unsigned)a.y + a.h) continue;
    out[(size_t)y * 1920 + x] = pal[f->pixels[(size_t)cy * f->stride + cx]];
   }
 }
}
static uint32_t *want_buf;
static void run_worker(void) { int i; for (i = 0; i < 400 && (obs_tick(), w_service()) == 0; i++); }
/* the presenter's PGS commits (the PGS source's ring) and lead (its DAVEX runtime's kind PGS) */
static unsigned pgs_ncommits(void) { return ub_pgs_src.ncommits; }
static const struct ub_pgs_commit *pgs_commit(unsigned k) { return &ub_pgs_src.commits[k & 63u]; }
static long pgs_cur(void) { return ub_pgs_src.cur; }
static unsigned pgs_cost_ms(void) { return pres_drt.k[UB_SRC_PGS].lead_ms16 >> 4; }
static struct ub_vs_lead *pgs_lead(void) {
 struct ub_vsg_view v;
 ub_vsg_view(&v);
 ub_vs_lead_follow(&pres_drt.k[UB_SRC_PGS].lead, &v);
 return &pres_drt.k[UB_SRC_PGS].lead;
}
/* Stage 1's own lead on the one grid, as its worker kept it (fixed; the presenter's lead of
 * kind PGS follows the same rules, davex_rt.h ub_drt_policy): the vsync-level cases below exercise
 * vsync_grid.h with it. */
static struct ub_vs_lead ub_pgs_lead;
static void ub_pgs_vs_observe(int64_t t) { if (ub_vsg_observe(t) & UB_VSG_LOST) ub_vs_lead_reset(&ub_pgs_lead); }
static void ub_pgs_vs_firmware(void) { if (ub_vsg_firmware(ub_pgs_moc_now())) ub_vs_lead_reset(&ub_pgs_lead); }
static void ub_pgs_vs_now(struct ub_vsg_view *v) { ub_vsg_view(v); ub_vs_lead_follow(&ub_pgs_lead, v); }
static int ub_pgs_vs_half(void) { struct ub_vsg_view v; ub_pgs_vs_now(&v); return ub_vs_half(&ub_pgs_lead); }
static double ub_pgs_vs_lead(void) { struct ub_vsg_view v; ub_pgs_vs_now(&v); return ub_vs_lead_ms(&ub_pgs_lead, &v); }
static int ub_pgs_vs_plan(int64_t due, int64_t *start, int64_t *target, int *k) { struct ub_vsg_view v; ub_pgs_vs_now(&v); return ub_vs_plan(&ub_pgs_lead, &v, due, start, target, k); }
static void ub_pgs_vs_landed(int64_t plan, int64_t sent, int64_t target, int64_t done) { struct ub_vsg_view v; ub_pgs_vs_now(&v); (void)ub_vs_landed(&ub_pgs_lead, &v, plan, sent, target, done, 0); }
static int pgs_half(void) { return ub_vs_half(pgs_lead()); }
static double pgs_lead_ms(void) { struct ub_vsg_view v; struct ub_vs_lead *l = pgs_lead(); ub_vsg_view(&v); return ub_vs_lead_ms(l, &v); }
static int screen_is(const struct tbuf *sup, uint32_t target, unsigned level, int display) {
 reference(sup, target, level, display, want_buf);
 return !memcmp(screen, want_buf, 1920u * 1080u * 4u);
}
static int screen_blank(void) { size_t i; for (i = 0; i < 1920u * 1080u * 4u; i++) if (screen[i]) return 0; return 1; }
static void at(uint64_t ms) { ub_pgs_clock(ms * 45u, ub_pgs_ms(), 0); run_worker(); }   /* media time in ms (not playing: no early commit) */

/* ------------------------------------------------------------- requests */
static unsigned seq;
static struct ub_sub_req request(unsigned op) {
 struct ub_sub_req r; memset(&r, 0, sizeof r); r.seq = ++seq; r.epoch = bd.state.epoch; r.op = op; return r;
}
static int req(unsigned op, const char *path, struct ub_sub_state *out) {
 struct ub_sub_req r = request(op);
 if (path) snprintf(r.path, sizeof r.path, "%s", path);
 return ub_test_process(&r, out);
}
static int send_level(unsigned v, struct ub_sub_state *out) {
 struct ub_sub_req r = request(UB_SUB_SET_TEXT_LEVEL); r.text_level.value = v; return ub_test_process(&r, out);
}
/* The player's OPTIONS change as stock apl_meda_bdplay makes it (0x185e0): the
 * Set_Attr record (hooked), then play_dat's byte for that field (b0 position, b2 size,
 * b3 sync, b4 code). */
static void player_change(const int32_t *rec) {
 unsigned char b[8];
 FILE *f = fopen(play_path, "r+b");
 CHECK(ub_hook_set_attr(rec) == 0 || rec[0] == 0);
 CHECK(f && fread(b, 1, 8, f) == 8);
 if (rec[0] == 1) b[4] = (unsigned char)rec[1];
 if (rec[0] == 2) b[0] = (unsigned char)(signed char)-rec[2];
 if (rec[0] == 3) b[2] = (unsigned char)rec[3];
 if (rec[0] == 4) b[3] = (unsigned char)(signed char)rec[4];
 CHECK(!fseek(f, 0, SEEK_SET) && fwrite(b, 1, 8, f) == 8 && !fclose(f));
}
/* D changed from another thread while x_update runs (inside the send window): race_seen is
 * whether the setter got through before the update returned */
static pthread_t race_tid;
static volatile int race_done, race_seen;
static void ub_pgs_set_sync_ms(int64_t ms);
static void *race_setter(void *u) { (void)u; ub_pgs_set_sync_ms(-2000); __atomic_store_n(&race_done, 1, __ATOMIC_RELEASE); return 0; }
static void pgs_update_races_d(void) {
 int i;
 static int started;
 if (started++) return;
 CHECK(!pthread_create(&race_tid, 0, race_setter, 0));
 for (i = 0; i < 100 && !__atomic_load_n(&race_done, __ATOMIC_ACQUIRE); i++) usleep(1000);
 race_seen = __atomic_load_n(&race_done, __ATOMIC_ACQUIRE);
}
static void pgs_scan_changes_d(void) { ub_pgs_set_sync_ms(20); }
/* a compose hook that changes D once (as the owner's thread would, mid-commit) */
static int d_hook_armed;
static void ub_pgs_set_sync_ms(int64_t ms);
static void pgs_change_d_hook(void) { if (d_hook_armed) { d_hook_armed = 0; ub_pgs_set_sync_ms(-2000); } }
static unsigned char playdat_byte(unsigned i) {
 unsigned char b[8] = {0}; FILE *f = fopen(play_path, "rb"); CHECK(f && fread(b, 1, 8, f) == 8); fclose(f); return b[i];
}

/* Plays media time from..to (ms) on the simulated clock with a sample every
 * sim_sample_ms (paused: the same time, flagged paused as the source's PCE
 * state does); the worker runs on samples and on its own timeouts, X calls
 * cost simulated time. sim_frame_ms > 0: the native time steps once per
 * output frame, as on the player; sim_sample_jitter: samples come
 * 0..that many ms later than every sim_sample_ms. */
static uint64_t sim_media0, sim_t0, sim_sample_ms = 20, sim_sample_jitter;
static uint32_t sim_sample_seed = 7;
static double sim_frame_ms;
static uint64_t sim_ticks(uint64_t media_ms) {
 if (sim_frame_ms <= 0) return media_ms * 45u;
 return (uint64_t)((double)(uint64_t)((double)media_ms / sim_frame_ms) * sim_frame_ms * 45.0);
}
static uint64_t sim_sample_gap(void) {
 if (!sim_sample_jitter) return sim_sample_ms;
 sim_sample_seed = sim_sample_seed * 1103515245u + 12345u;
 return sim_sample_ms + (sim_sample_seed >> 16) % (sim_sample_jitter + 1);
}
/* The player's clock samples come from another thread: every one due by
 * now is delivered, each stamped at its own time, also while the worker is
 * busy in a probe or a commit. */
static int sim_in_play, sim_play_playing;
static uint64_t sim_play_from, sim_next_sample, sim_sample_age, sim_last_ticks, sim_last_stamp;
/* sim_sample_age: as on the player, the native query takes 0..2 x that
 * many ms, one at a time: a request goes out sim_sample_gap() after the one
 * before, but never before that one's reply (on the player samples arrive up to
 * 78 ms after their stamp). The time is read anywhere inside the query, the
 * sample is stamped at its middle and arrives at its end. */
static uint32_t sim_query_seed = 11;
static uint64_t sim_req, sim_query;
static int sim_read_end;          /* the read falls at the query's end (the reply waits for the tick) */
static void sim_next_query(uint64_t after) {
 uint64_t req = sim_req + sim_sample_gap();
 sim_req = req > after ? req : after;
 sim_query = 0;
 if (sim_sample_age) {
  sim_query_seed = sim_query_seed * 1103515245u + 12345u;
  sim_query = (sim_query_seed >> 16) % (2 * sim_sample_age + 1);
 }
 sim_next_sample = sim_req + sim_query;
}
/* Precision 0 (sim_coarse, a device fact): only the Draw hook's whole second, once a second while the
 * title plays, a coarse sample (never precise: nothing early); a pause is not flagged, the second simply
 * stops. */
static int sim_coarse;
static void sim_samples(void) {
 while (sim_coarse && sim_in_play && sim_next_sample <= sim_ms) {
  uint64_t t = sim_next_sample, media = sim_play_playing ? sim_media0 + (t - sim_t0) : sim_play_from, now = sim_ms;
  sim_next_sample = t + 1000; sim_req = sim_next_sample;
  sim_ms = t; w_coarse(media / 1000u * 1000u * 45u, t); sim_ms = now;
 }
 while (!sim_coarse && sim_in_play && sim_next_sample <= sim_ms) {
  uint64_t t = sim_next_sample, at = sim_req + sim_query / 2, read = sim_req;
  sim_query_seed = sim_query_seed * 1103515245u + 12345u;
  if (sim_query) read += sim_read_end ? sim_query - (sim_query_seed >> 16) % (sim_query < 2 ? sim_query + 1 : 3)
                                      : (sim_query_seed >> 16) % (sim_query + 1);
  sim_next_query(t);
  sim_last_ticks = sim_ticks(sim_play_playing ? sim_media0 + (read - sim_t0) : sim_play_from); sim_last_stamp = at;
  {                               /* it arrives at t, on the backend's thread */
   uint64_t now = sim_ms;
   sim_ms = t; w_clock(sim_last_ticks, at, sim_play_playing); sim_ms = now;
  }
 }
}
/* The backend's precision loop hands its latest sample over again on every
 * pass (every 20 ms poll, or sooner), the same ticks and stamp. */
static void sim_redeliver(void) {
 if (sim_in_play && sim_last_stamp && !sim_coarse) w_clock(sim_last_ticks, sim_last_stamp, sim_play_playing);
}
static void sim_play(uint64_t from, uint64_t to, int playing) {
 sim_media0 = from; sim_t0 = sim_ms; sim_play_from = from; sim_play_playing = playing;
 sim_req = sim_ms; sim_query = 0; sim_next_sample = sim_ms; sim_in_play = 1; sim_last_stamp = 0;
 while (sim_ms < sim_t0 + (to - from)) {
  int t;
  sim_samples();
  sim_redeliver();
  obs_tick();
  t = w_service();
  if (!t) continue;
  {
   uint64_t step = t < 0 ? 20 : (uint64_t)t;
   if (sim_ms + step > sim_next_sample) step = sim_next_sample > sim_ms ? sim_next_sample - sim_ms : 1;
   sim_ms += step;
  }
 }
 sim_in_play = 0;
}
/* Each timing case starts from the simulated server and samples where the case before left them. */
static void sim_fresh(void) {}
/* Every display set within one 24p frame (41.7 ms) of its PTS, measured to
 * the end of the X sync (when the server has the picture), including clears
 * and the first subtitle; nothing early while paused; the window mapped
 * ahead and unmapped after a gap. Simulated device costs: sync 33 ms, map
 * 40 ms, unmap 25 ms, window setup 120 ms. */
static void timing_test(void) {
 struct ub_sub_state st;
 unsigned k, maps;
 int64_t worst = 0;
 sim_on = 1; sim_ms = 5000000; ub_pgs_now_hook = sim_now; ub_pgs_sleep_hook = sim_sleep;
 ub_vsg_reset();
 loaded_value = 1; new_playback();
 bd.state.count = 1; bd.state.items[0].kind = UB_KIND_FILE; snprintf(bd.state.items[0].path, sizeof bd.state.items[0].path, "/mnt/usb/sub/movie.sup");
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/movie.sup", &st) == UB_OK);
 maps = map_calls;
 sim_play(0, 11000, 1);
 CHECK(pgs_ncommits() == 6);
 for (k = 0; k < 6; k++) {
  const struct ub_pgs_commit *c = pgs_commit(k);
  int64_t want_due = (int64_t)sim_t0 + c->pts / 90, late = c->done - c->due;
  CHECK(c->set == k && c->due >= want_due - 1 && c->due <= want_due + 1);
  CHECK(!c->target);                                 /* a fixed-latency server shows no vsync grid */
  if (late < 0) late = -late;
  if (late > worst) worst = late;
  CHECK(late <= 42);
 }
 CHECK((unsigned)map_calls == maps + 1 && mapped);           /* once, ahead of the first subtitle */
 printf("pgs timing: 6 sets (show, clear, show, palette, show, clear) at most %lld ms from PTS, lead %u ms\n",
        (long long)worst, pgs_cost_ms());
 sim_play(11000, 15000, 1);                         /* nothing due: unmapped after the gap */
 CHECK(!mapped && unmap_calls >= 1 && screen_blank());
 /* Seek back, play into set 2, pause 60 ms before the palette update at 6 s
  * (outside the lead): nothing happens while paused; after Play it comes
  * within a frame of its time. */
 sim_play(4900, 5940, 1);
 CHECK(pgs_cur() == 2 && screen_is(&sup1080, 495000, 255, 1));
 k = pgs_ncommits();
 sim_play(5940, 7940, 0);
 CHECK(pgs_cur() == 2 && pgs_ncommits() == k);
 sim_play(5940, 6500, 1);
 {
  const struct ub_pgs_commit *c = pgs_commit(k);
  CHECK(pgs_ncommits() == k + 1 && c->set == 3 && c->done - ((int64_t)sim_t0 + 60) <= 42 && c->done - ((int64_t)sim_t0 + 60) >= -42);
 }
 CHECK(screen_is(&sup1080, 585000, 255, 1));
 CHECK(!ub_vsg.locked);                          /* a fixed-latency server never shows a grid */
 CHECK(ub_hook_close() == 0);
 run_worker();
 sim_on = 0; ub_pgs_now_hook = 0; ub_pgs_sleep_hook = 0;
}
/* Vsync-locked server (as measured on the player: every completion on the
 * 23.976 Hz output grid). The grid is learnt from probes before the first
 * set; each set is aimed at the vsync nearest its PTS and its update
 * completes exactly on it. Then the output switches to 59.94 Hz: the grid
 * is learnt again and sets land on the new one. */
/* Compose cost charged inside the commit, before the update is sent. */
static uint64_t sim_compose_ms;
static void sim_compose(void) { sim_cost(sim_compose_ms); }
/* One output rate: the grid is learnt and, in the last of `loops` plays of
 * movie.sup, every set lands on the vsync nearest its PTS (not further than
 * half a frame) and the fitted period is within 0.1 % of the true one. The
 * stream's frame rate (23.976) is a deliberately wrong hint for most rates. */
static void vsync_rate(double hz, double phase_ms, uint64_t compose, unsigned loops, int half, const char *name) {
 struct ub_sub_state st;
 unsigned k, l;
 int64_t worst = 0;
 double period = 1000.0 / hz, err;
 sim_fresh();
 sim_vs_period = period; sim_vs_phase = (double)sim_ms + phase_ms; sim_compose_ms = compose;
 ub_vsg_reset();
 loaded_value = 1; new_playback();
 bd.state.count = 1; bd.state.items[0].kind = UB_KIND_FILE; snprintf(bd.state.items[0].path, sizeof bd.state.items[0].path, "/mnt/usb/sub/movie.sup");
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/movie.sup", &st) == UB_OK);
 for (l = 0; l < loops; l++) sim_play(0, 11000, 1);
 CHECK(ub_vsg.locked && pgs_ncommits() == 6 * loops);
 err = ub_vsg.period / period - 1; if (err < 0) err = -err;
 CHECK(err < 0.001);
 /* the grid and the lead are learnt by the probes before the first set:
  * every set, the first included, lands on the vsync nearest its PTS. At
  * 24.000 and 60.000 Hz the first lock can be 23.976 / 59.94 (0.1 % apart,
  * which a few probes cannot tell): still the aimed vsync, but a few ms
  * from its estimate until the rate is corrected (< 1/3 of a 60 Hz frame). */
 int tol = hz == 24.0 || hz == 60.0 ? 5 : 1;
 for (k = 0; k < 6 * loops; k++) {
  const struct ub_pgs_commit *c = pgs_commit(k);
  int64_t off = c->target - c->due;
  CHECK(c->target && c->done - c->target >= -tol && c->done - c->target <= tol);
  CHECK(off >= -(int64_t)(period / 2) - 1 && off <= (int64_t)(period / 2) + 1);
  if (off < 0) off = -off;
  if (off > worst) worst = off;
 }
 CHECK(pgs_half() == half);
 printf("pgs vsync %s: locked (period %.3f ms), lead %.1f ms (%d.%d frames), %u sets from set %u on the aimed vsync, at most %lld ms from PTS\n",
        name, ub_vsg.period, pgs_lead_ms(), half / 2, half & 1 ? 5 : 0, 6 * loops, 0u, (long long)worst);
 CHECK(ub_hook_close() == 0); run_worker();
 sim_compose_ms = 0;
}
/* One output rate with the native clock stepping once per output frame:
 * three plays of movie.sup; every set sent on plan (-1..+3 ms) and on the
 * aimed vsync, every due time within 4 ms of the true one. */
/* `age`: native queries take 0..2 x age ms; `read_end`: the time is read at
 * the query's end (else anywhere in it, the worst case). The due time must
 * never be early (the estimate never runs ahead); it must be within 3 ms of
 * the true one when the queries are short or read at the end, and within
 * one frame otherwise. */
static void quantised_clock(double frame, double phase, int half, uint64_t age, int read_end, const char *name) {
 struct ub_sub_state st;
 unsigned k, l, onplan = 0;
 int64_t t0[3], late = 0, early = 0;
 sim_fresh();
 sim_vs_period = frame; sim_vs_phase = (double)sim_ms + phase;
 sim_frame_ms = frame; sim_sample_jitter = 7; sim_sample_age = age; sim_read_end = read_end;
 ub_vsg_reset();
 loaded_value = 1; new_playback();
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/movie.sup", &st) == UB_OK);
 for (l = 0; l < 3; l++) { t0[l] = (int64_t)sim_ms; sim_play(0, 11000, 1); }
 CHECK(ub_vsg.locked && pgs_ncommits() == 18 && pgs_half() == half);
 for (k = 0; k < 18; k++) {
  const struct ub_pgs_commit *c = pgs_commit(k);
  int64_t err = c->due - (t0[k / 6] + c->pts / 90), sent = c->flush - c->plan;
  CHECK(c->target && c->done - c->target >= -1 && c->done - c->target <= 1);
  if (sent >= -1 && sent <= UB_PGS_VS_ON_PLAN) onplan++;
  if (err > late) late = err;
  if (err < early) early = err;
 }
 CHECK(onplan == 18 && early >= -2 && late <= (!age || read_end ? 3 : (int64_t)frame));
 printf("pgs vsync %s, native clock in %.1f ms steps, native queries 0-%llu ms read %s: %u/18 sets sent on plan (24p on the TV: 16/30 before), all on the aimed vsync, due %lld..+%lld ms from the true time\n",
        name, frame, (unsigned long long)(2 * age), read_end ? "at their end" : "anywhere in them", onplan, (long long)early, (long long)late);
 CHECK(ub_hook_close() == 0); run_worker();
 sim_frame_ms = 0; sim_sample_jitter = 0; sim_sample_age = 0; sim_read_end = 0;
}
/* Title start at 23.976 Hz: the first 6 syncs come back unpaced after
 * `ms`, then every one on a vsync. moc: the firmware's FrameRate (0 none). */
static void title_start(uint64_t ms, int moc, unsigned aimed, const char *name) {
 struct ub_sub_state st;
 unsigned k;
 sim_fresh();
 sim_vs_period = 1000.0 / 23.976; sim_vs_phase = (double)sim_ms + 13.7;
 sim_unpaced = 6; sim_unpaced_ms = ms;
 sim_moc_code = moc; ub_obs_reset(moc_get);
 ub_vsg_reset();
 loaded_value = 1; new_playback();
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/movie.sup", &st) == UB_OK);
 sim_play(0, 11000, 1);
 CHECK(!sim_unpaced && ub_vsg.locked && ub_vsg.rate == 23.976 && pgs_ncommits() == 6 && pgs_half() == 2);
 for (k = 0; k < 6; k++) {
  const struct ub_pgs_commit *c = pgs_commit(k);
  if (k >= aimed) CHECK(c->target && c->done - c->target >= -1 && c->done - c->target <= 1);
 }
 printf("pgs vsync title start (%s): 6 unpaced syncs (%llu ms) then paced; sets %u-5 on the aimed vsync\n",
        name, (unsigned long long)ms, aimed);
 CHECK(ub_hook_close() == 0); run_worker();
 sim_moc_code = 0; sim_unpaced = 0;
 ub_obs_reset(moc_get);
}
/* Grid lock from completion times (unit level, simulated ms clock). n
 * completions on a grid of `period`, k vsyncs apart (odd and even k, or
 * only even ones); the firmware's FrameRate is read before each, as its
 * thread does. Returns the completion (1-based) that locked, 0 none. */
static unsigned vs_feed(double period, unsigned n, int even) {
 static const unsigned steps[] = {3, 5, 2, 7, 4, 9, 2, 6, 11, 3, 8, 5, 4};
 unsigned i, k = 0;
 double base = (double)sim_ms + 50.3;
 for (i = 0; i < n; i++) {
  k += even ? 2 * steps[i % 13] : steps[i % 13];
  sim_ms = (uint64_t)(base + k * period);
  if (sim_moc_code) ub_obs_rate_query(sim_ms);
  ub_pgs_vs_observe((int64_t)sim_ms);
  if (ub_vsg.locked) return i + 1;
 }
 return 0;
}
/* 12 completions off any grid (fixed 8 ms after sends with the probe gaps). */
static void vs_junk(void) {
 static const unsigned char gap[12] = {0, 29, 7, 21, 3, 35, 11, 17, 5, 25, 13, 2};
 unsigned i;
 for (i = 0; i < 12; i++) { sim_ms += gap[i] + 1 + 8; ub_pgs_vs_observe((int64_t)sim_ms); }
}
static void vs_reset(int moc) {
 ub_vsg_reset();
 sim_moc_code = moc;
 ub_obs_reset(moc_get);
 if (moc) ub_obs_rate_query(sim_ms);
}
static void vsync_prior_test(void) {
 unsigned at, q;
 sim_on = 1; sim_ms = 9000000; ub_pgs_now_hook = sim_now; ub_pgs_sleep_hook = sim_sleep;
 /* junk first, then the 23.976 Hz grid: the junk is dropped */
 vs_reset(0); vs_junk(); at = vs_feed(1000.0 / 23.976, 30, 0);
 CHECK(at == UB_PGS_VS_MIN + UB_PGS_VS_DROP_MORE && ub_vsg.rate == 23.976 && ub_vsg.n == at);
 printf("pgs vsync lock: 12 off-grid completions, then 23.976 Hz: locked at the %u%s paced one (24 before), the 12 dropped\n", at, "th");
 vs_reset(3); vs_junk(); at = vs_feed(1000.0 / 23.976, 30, 0);
 CHECK(at == UB_PGS_VS_MIN_PRIOR + UB_PGS_VS_DROP_MORE && ub_vsg.rate == 23.976 && ub_vsg.n == at);
 printf("pgs vsync lock with firmware FrameRate 3 (23.976 Hz): locked at the %uth paced completion\n", at);
 /* the firmware's rate changes (24p output switched off): learnt again */
 ub_pgs_vs_firmware();
 CHECK(ub_vsg.firmware == 3 && ub_vsg.locked);
 sim_moc_code = 2; ub_obs_rate_query(sim_ms); ub_pgs_vs_firmware();
 CHECK(!ub_vsg.locked && !ub_vsg.n && ub_vsg.relearn && ub_vsg.firmware == 2);
 at = vs_feed(1000.0 / 59.94, 30, 1);    /* every completion on an even 59.94 Hz vsync */
 CHECK(at == UB_PGS_VS_MIN_PRIOR && ub_vsg.rate == 59.94);
 printf("pgs vsync lock: FrameRate 3 -> 2 relearnt at once; 59.94 Hz from %u completions all on even vsyncs (29.97 fits them too)\n", at);
 /* the same without the firmware: not before UB_PGS_VS_AMBIGUOUS */
 vs_reset(0); at = vs_feed(1000.0 / 59.94, 30, 1);
 CHECK(at >= UB_PGS_VS_AMBIGUOUS);
 /* a firmware rate the completions do not fit: they decide */
 vs_reset(3); at = vs_feed(20.0, 30, 0);
 CHECK(at == UB_PGS_VS_MIN && ub_vsg.rate == 50.0);
 printf("pgs vsync lock: FrameRate 3 but completions on 50 Hz: 50 Hz locked from %u (completions decide)\n", at);
 /* an unknown FrameRate value: no prior */
 vs_reset(7); at = vs_feed(1000.0 / 23.976, 30, 0);
 CHECK(at == UB_PGS_VS_MIN && ub_vsg.rate == 23.976);
 /* 24 vs 23.976: FrameRate 4 locks 24.000 */
 vs_reset(4); at = vs_feed(1000.0 / 24.0, 30, 0);
 CHECK(at == UB_PGS_VS_MIN_PRIOR && ub_vsg.rate == 24.0);
 /* a firmware that never answers is asked UB_PGS_MOC_GIVE_UP times, then never */
 vs_reset(0); q = moc_queries;
 for (at = 0; at < 20; at++) ub_obs_rate_query(sim_ms);
 CHECK(moc_queries - q == UB_OBS_RATE_GIVE_UP && !ub_pgs_moc_now());
 ub_obs_reset(moc_get);
 ub_vsg_reset();
 sim_on = 0; ub_pgs_now_hook = 0; ub_pgs_sleep_hook = 0;
}
/* A precise clock that repeats its value within one output frame is still
 * playing; one that stands still longer is not; a paused one stops at once. */
/* The arrival clock of clock_hold_test: each sample arrives at its stamp.
 * With the host's monotonic clock the test depended on uptime: a fresh WSL
 * VM about 50 s old put "now" among the stamps (50000-50230 ms) and the
 * samples counted as late (the core's flake under load). */
static uint64_t hold_now;
static uint64_t hold_clock(void) { return hold_now; }
static void hold_sample(uint64_t ticks, uint64_t stamp, int precise) { hold_now = stamp; ub_pgs_clock(ticks, stamp, precise); }
static void clock_hold_test(void) {
 int playing;
 uint64_t est;
 ub_pgs_now_hook = hold_clock;                 /* not the host's uptime (the flake): every sample read at its stamp */
 pthread_mutex_lock(&ub_pgs_ctl.lock); ub_pgs_ctl.clock_valid = 0; ub_pgs_ctl.clock_playing = 0; pthread_mutex_unlock(&ub_pgs_ctl.lock);
 hold_sample(1000 * 45u, 50000, 1);
 hold_sample(1020 * 45u, 50020, 1);
 hold_sample(1020 * 45u, 50042, 1);          /* same frame */
 hold_sample(1020 * 45u, 50042, 1);          /* the same sample handed over again */
 hold_sample(1020 * 45u, 50020, 1);          /* an older one */
 pthread_mutex_lock(&ub_pgs_ctl.lock); playing = ub_pgs_ctl.clock_playing; est = ub_pgs_ctl.clock_ticks; pthread_mutex_unlock(&ub_pgs_ctl.lock);
 CHECK(playing && est >= 1041 * 45u && est <= 1042 * 45u);   /* carried forward at real time, repeats ignored */
 hold_sample(1061 * 45u, 50063, 1);          /* next step */
 hold_sample(1061 * 45u, 50110, 1);
 hold_sample(1061 * 45u, 50170, 1);          /* 107 ms without a change: stalled */
 pthread_mutex_lock(&ub_pgs_ctl.lock); playing = ub_pgs_ctl.clock_playing; pthread_mutex_unlock(&ub_pgs_ctl.lock);
 CHECK(!playing);
 hold_sample(1080 * 45u, 50190, 1);
 hold_sample(1100 * 45u, 50210, 1);
 hold_sample(1100 * 45u, 50230, 0);          /* paused */
 pthread_mutex_lock(&ub_pgs_ctl.lock); playing = ub_pgs_ctl.clock_playing; est = ub_pgs_ctl.clock_ticks; pthread_mutex_unlock(&ub_pgs_ctl.lock);
 CHECK(!playing && est == 1100 * 45u);
 ub_pgs_now_hook = 0;
 printf("pgs clock: a repeated value within a frame keeps playing (carried at real time), a sample handed over again is ignored, 107 ms still is a stall, pause stops at once\n");
}
static void timing_vsync_test(void) {
 struct ub_sub_state st;
 unsigned k, from;
 int64_t worst = 0;
 sim_on = 1; sim_ms = 7000000; ub_pgs_now_hook = sim_now; ub_pgs_sleep_hook = sim_sleep;
 /* the display clock runs 50 ppm away from the CPU clock: the phase drifts
  * about 11 ms over the 220 s below, more than a quarter frame */
 sim_fresh();
 sim_vs_period = 1000.0 / 23.976 * 1.00005; sim_vs_phase = 7000000.0 + 17.3;
 ub_vsg_reset();
 loaded_value = 1; new_playback();
 bd.state.count = 1; bd.state.items[0].kind = UB_KIND_FILE; snprintf(bd.state.items[0].path, sizeof bd.state.items[0].path, "/mnt/usb/sub/movie.sup");
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/movie.sup", &st) == UB_OK);
 for (from = 0; from < 20; from++) {   /* 20 plays of 11 s, each after a seek back */
  sim_play(0, 11000, 1);
  CHECK(ub_vsg.locked && ub_vsg.rate == 23.976);
  CHECK(pgs_ncommits() == 6 * (from + 1));
 }
 for (k = 0; k < 6 * 20; k++) {
  const struct ub_pgs_commit *c = pgs_commit(k);
  if (k < 6 * 20 - 64) continue;                    /* the ring keeps the last 64 */
  int64_t off = c->done - c->due, landed = c->done - c->target;
  CHECK(c->target);                                  /* locked from the first set on */
  CHECK(landed >= -1 && landed <= 1);                /* completed on the vsync aimed at */
  CHECK(c->target - c->due >= -21 && c->target - c->due <= 22);   /* the vsync nearest PTS */
  if (off < 0) off = -off;
  if (off > worst) worst = off;
 }
 printf("pgs vsync: 23.976 Hz grid learnt before the first set; 120 sets over 220 s (display clock 50 ppm off) landed on the vsync nearest PTS (at most %lld ms away)\n",
        (long long)worst);
 CHECK(ub_hook_close() == 0); run_worker();
 /* output mode change: 59.94 Hz with another phase */
 sim_fresh();
 sim_vs_period = 1000.0 / 59.94; sim_vs_phase = (double)sim_ms + 5.1;
 loaded_value = 1; new_playback();
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/movie.sup", &st) == UB_OK);
 sim_play(0, 11000, 1);
 CHECK(ub_vsg.locked && ub_vsg.rate == 59.94 && pgs_ncommits() == 6);
 from = 3;
 for (k = from; k < 6; k++) {
  const struct ub_pgs_commit *c = pgs_commit(k);
  CHECK(c->target && c->done - c->target >= -1 && c->done - c->target <= 1);
  CHECK(c->target - c->due >= -9 && c->target - c->due <= 9);
 }
 CHECK(ub_hook_close() == 0); run_worker();
 /* every standard output rate (film 23.976/24, PAL 25/50, NTSC 29.97/59.94,
  * 60), and 2160p60 HFR with a 9 ms compose: still on the aimed vsync */
 ub_pgs_compose_hook = sim_compose;
 vsync_rate(23.976, 3.3, 0, 2, 2, "23.976 Hz");
 vsync_rate(24.0, 11.1, 0, 3, 2, "24 Hz");
 vsync_rate(25.0, 7.7, 0, 2, 2, "25 Hz");
 vsync_rate(29.97, 1.9, 0, 2, 2, "29.97 Hz");
 vsync_rate(50.0, 13.4, 0, 3, 3, "50 Hz");
 vsync_rate(59.94, 9.2, 0, 3, 4, "59.94 Hz");
 vsync_rate(60.0, 0.6, 0, 3, 4, "60 Hz");
 vsync_rate(60.0, 4.4, 9, 3, 4, "2160p60, 9 ms compose");
 /* output mode change in the middle of a title (24p passthrough to 50 Hz):
  * the old grid is dropped, the new one learnt, later sets land on it */
 sim_fresh();
 sim_vs_period = 1000.0 / 23.976; sim_vs_phase = (double)sim_ms + 2.2;
 ub_vsg_reset();
 loaded_value = 1; new_playback();
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/movie.sup", &st) == UB_OK);
 sim_play(0, 5500, 1);
 CHECK(ub_vsg.locked && ub_vsg.rate == 23.976);
 sim_vs_period = 20.0; sim_vs_phase = (double)sim_ms + 6.3;
 sim_play(5500, 11000, 1);
 sim_play(0, 11000, 1);
 CHECK(ub_vsg.locked && ub_vsg.rate == 50.0);
 for (k = pgs_ncommits() - 6; k < pgs_ncommits(); k++) {
  const struct ub_pgs_commit *c = pgs_commit(k);
  CHECK(c->target && c->done - c->target >= -1 && c->done - c->target <= 1 && c->target - c->due >= -11 && c->target - c->due <= 11);
 }
 printf("pgs vsync mode change mid-title: 23.976 Hz -> 50 Hz relearnt, later sets on the new grid\n");
 CHECK(ub_hook_close() == 0); run_worker();
 /* A player log at 60 Hz: with the one-frame lead every set landed one
  * vsync late (the server's ~13-20 ms does not fit in the 12.7 ms left
  * after a send 4 ms past the vsync). Reproduced here with the lead forced
  * back to one frame and no probes: the first sets land exactly one vsync
  * late, as on the TV, and the commits themselves move the lead to two
  * frames; the rest land on the aimed vsync. */
 sim_fresh();
 sim_vs_period = 1000.0 / 59.94; sim_vs_phase = (double)sim_ms + 3.9;
 ub_vsg_reset();
 loaded_value = 1; new_playback();
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/movie.sup", &st) == UB_OK);
 sim_play(0, 11000, 1);
 CHECK(ub_vsg.locked && pgs_half() == 4);
 pgs_lead()->half = 2; pgs_lead()->prev = 0; pgs_lead()->ban = 0; pgs_lead()->nland = 0;   /* the earlier one-frame lead */
 from = pgs_ncommits();
 sim_play(0, 11000, 1);
 {
  unsigned late = 0, on = 0;
  for (k = from; k < pgs_ncommits(); k++) {
   const struct ub_pgs_commit *c = pgs_commit(k);
   int64_t landed = c->done - c->target;
   if (landed >= 15 && landed <= 18) late++;       /* one 16.7 ms vsync late, as the TV log */
   else { CHECK(late == 4 && landed >= -1 && landed <= 1); on++; }
  }
  CHECK(late == 4 && on == 2 && pgs_half() == 4);
  printf("pgs vsync 59.94 Hz with the earlier one-frame lead: %u sets one vsync late (as on the TV), lead learnt from them (2 frames), next %u on the aimed vsync\n", late, on);
 }
 CHECK(ub_hook_close() == 0); run_worker();
 /* A player log at 24p: 8 of 89 sets slipped a vsync, on server stalls
  * (sync 64-74 ms). Every 9th update here takes 40 ms longer: the lead stays
  * one frame (a stall is not a pipeline), the stalled sets slip and only
  * they; a half-frame step tried on them is undone and not tried again. */
 sim_fresh();
 sim_vs_period = 1000.0 / 23.976; sim_vs_phase = (double)sim_ms + 8.8;
 sim_spike_ms = 40; sim_spike_every = 9; sim_syncs = 0;
 ub_vsg_reset();
 loaded_value = 1; new_playback();
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/movie.sup", &st) == UB_OK);
 for (k = 0; k < 8; k++) sim_play(0, 11000, 1);
 {
  unsigned on = 0, slips = 0, early = 0, n = pgs_ncommits();
  for (k = 0; k < n; k++) {
   const struct ub_pgs_commit *c = pgs_commit(k);
   int64_t landed = c->done - c->target;
   if (landed >= -1 && landed <= 1) on++;
   else if (landed > 1) slips++;
   else early++;
  }
  CHECK(n == 48 && ub_vsg.locked && ub_vsg.rate == 23.976 && pgs_half() == 2);
  CHECK(on * 100 >= n * 80 && early <= 3);
  printf("pgs vsync 23.976 Hz with server stalls (every 9th update +40 ms): lead stays 1 frame; %u/%u sets on the aimed vsync, %u slipped, %u early\n",
         on, n, slips, early);
 }
 sim_spike_ms = 0; sim_spike_every = 0;
 CHECK(ub_hook_close() == 0); run_worker();
 /* A player log at 24p: the native time steps once per output frame and
  * samples come every ~20-27 ms, so every other one repeats the last value.
  * An earlier worker took that for a stall: it lost its planned wake until the
  * next step and every set went out ~35 ms before due whatever its plan
  * (sent on plan 4/9, late ones +7..+16 ms), and the due time itself was
  * up to a sample interval late. Now every set is sent on plan and lands on
  * the aimed vsync, its due time within a few ms of the true one; the same
  * at 60 Hz output (16.7 ms steps). */
 quantised_clock(1000.0 / 23.976, 4.6, 2, 0, 0, "23.976 Hz");
 quantised_clock(1000.0 / 59.94, 7.9, 4, 0, 0, "59.94 Hz");
 /* On the player samples reach the worker tens of ms after their stamp; the media
  * time was extrapolated at most 60 ms past it (not playing after 100 ms),
  * so before a planned wake it stopped and the commit waited for the next
  * sample. The stamp is the middle of a query of up to ~80 ms, and an
  * estimate taken from the stamps ran ~15 ms ahead, every set aimed half a
  * 24p frame from its due time. Queries of 0-80 ms here, read at their end
  * (as the player suggests: commits started on samples 0-3 ms old landed within
  * 23 ms of the vsync, not across the whole frame) and anywhere in them. */
 quantised_clock(1000.0 / 23.976, 4.6, 2, 40, 1, "23.976 Hz");
 quantised_clock(1000.0 / 59.94, 7.9, 4, 40, 1, "59.94 Hz");
 quantised_clock(1000.0 / 23.976, 4.6, 2, 40, 0, "23.976 Hz");
 quantised_clock(1000.0 / 59.94, 7.9, 4, 40, 0, "59.94 Hz");
 /* A title start on the player: the first updates are not paced by the server
  * (the output switches mode), then they are. Their completions are
  * dropped from the grid instead of holding the lock back (before: locked
  * after 24 completions, 140 s): with or without the firmware's rate
  * (which locks it from fewer completions), locked in the first probe run
  * when those syncs are slow enough to be kept (8 ms), every set on the
  * aimed vsync; when they return at once (2 ms, as on the player) they are
  * not kept, the probes stop and come again 400 ms later, and every set
  * after the one whose own sync is still unpaced is on the aimed vsync. */
 title_start(8, 0, 0, "no firmware rate");
 title_start(8, 3, 0, "firmware FrameRate 3");
 title_start(2, 3, 1, "2 ms syncs as on the player, firmware FrameRate 3");
 title_start(2, 0, 1, "2 ms syncs as on the player, no firmware rate");
 ub_pgs_compose_hook = 0;
 sim_vs_period = 0;
 sim_on = 0; ub_pgs_now_hook = 0; ub_pgs_sleep_hook = 0;
}

/* Real TV logs (UB820_PGS_DEVICE_LOGS, colon-separated /tmp/ub820_pgs.log
 * copies; skipped when unset or absent): every logged commit's completion
 * is fed through the learner in order, as the player saw it, with the
 * probe completions of a "vsync probes: N grid ... no grid found" line put
 * back as off-grid ones (12 not paced, ~2 ms each, in one log). The grid must
 * lock within 8 commits (before: 24 completions, ~140 s), and within 6 with
 * the firmware rate the player reports at that output (FrameRate 3 at 24p,
 * 2 at 60 Hz). For logs where most sets were vsync-aimed (the earlier plan, one
 * frame ahead), the lead learnt from the sets sent on that plan (once it
 * differs, the logged sends no longer match its plan and say nothing more)
 * must put them on their aimed vsync, judged by where each set sent on plan
 * landed: k vsyncs late with a one-frame lead is on time with a (k + 1)-frame
 * one. */
struct replay { unsigned n, aimed, locked_at, learnt_at, plan, tv_on, now_on, junk; double first_rate; };
static int replay_log(const char *path, int moc, struct replay *r) {
 static int64_t sent[4096], done[4096], target[4096];
 static const unsigned char gap[12] = {0, 29, 7, 21, 3, 35, 11, 17, 5, 25, 13, 2};
 FILE *lf = fopen(path, "r");
 char line[512];
 int half = 2;
 unsigned k;
 if (!lf) return -1;
 memset(r, 0, sizeof *r);
 ub_vsg_reset();
 sim_moc_code = moc;
 ub_obs_reset(moc_get);
 while (fgets(line, sizeof line, lf) && r->n < 4096) {
  unsigned long long at, compose, sync, took;
  long set;
  unsigned pts, objects;
  long long due, flush, dn, vs;
  int64_t st, tg;
  int kk, pos = 0, probes;
  if (sscanf(line, "%llu vsync probes: %d grid", &at, &probes) == 2 && strstr(line, "no grid found") &&
      sscanf(strstr(line, " in ") ? strstr(line, " in ") : "", " in %llu ms", &took) == 1) {
   int64_t t = (int64_t)(at - took);
   int i;
   for (i = 0; i < probes && i < 12; i++) { t += gap[i] + 2; sim_ms = (uint64_t)t; ub_pgs_vs_observe(t); r->junk++; }
   continue;
  }
  if (sscanf(line, "%llu commit set %ld pts %u objects %u: due %lld, flush %lld ms, done %lld ms (compose %llu, sync %llu, %n",
             &at, &set, &pts, &objects, &due, &flush, &dn, &compose, &sync, &pos) != 9 || !pos) continue;
  sim_ms = at;
  if (moc) ub_obs_rate_query(sim_ms);
  sent[r->n] = due + flush; done[r->n] = due + dn; target[r->n] = 0;
  if (sscanf(line + pos, "vsync %lld ms from due", &vs) == 1) { target[r->n] = due + vs; r->aimed++; }
  if (target[r->n] && ub_vsg.locked && !ub_pgs_vs_plan(due, &st, &tg, &kk)) {
   if (half == ub_pgs_vs_half()) ub_pgs_vs_landed(st, sent[r->n], tg, done[r->n]);
   if (ub_pgs_vs_half() != half && !r->learnt_at) r->learnt_at = r->n + 1;
   half = ub_pgs_vs_half();
  }
  if (sync >= UB_PGS_VS_PACED) ub_pgs_vs_observe(done[r->n]);
  if (ub_vsg.locked && !r->locked_at) { r->locked_at = r->n + 1; r->first_rate = ub_vsg.rate; }
  r->n++;
 }
 fclose(lf);
 /* sets sent on the earlier plan (4 ms after the vsync before the aimed one) */
 for (k = 0; ub_vsg.locked && k < r->n; k++) {
  double phase = (double)(sent[k] - target[k]) + ub_vsg.period;
  int m;
  if (!target[k] || phase < 1 || phase > 4 + UB_PGS_VS_ON_PLAN + 1) continue;
  m = ub_vsg_round((double)(done[k] - target[k]) / ub_vsg.period);
  r->plan++;
  if (!m) r->tv_on++;
  if (!(ub_pgs_vs_half() & 1) && m == (ub_pgs_vs_half() - 2) / 2) r->now_on++;
 }
 return 0;
}
/* Stage 1 before and after the grid extraction: the
 * fixed estimator and lead of vsync_stage1_ref.h and the module
 * (vsync_grid.h) with stage 1's own lead (ub_pgs_lead) get the same events,
 * and after every one the grid state, the lead and every plan must be
 * identical: completions on several output rates, firmware rate changes, a
 * mode change without one, neighbouring rates, strays off the grid, unpaced
 * completions, server spikes and updates sent off plan. Recorded device
 * logs (UB820_PGS_DEVICE_LOGS) are replayed through both as well. */
#include "vsync_stage1_ref.h"
static unsigned eq_checks, eq_plans, eq_moves, eq_lost, eq_corrected, eq_fw, eq_probes, eq_untimed;
static unsigned eq_exceptions;
static uint32_t eq_gen;
static int eq_locked0;
static double eq_rate0;
static void eq_same(void) {
 int h = ub_pgs_vs_half();                       /* follows the generation first */
 if (ub_vsg.gen != eq_gen) {
  /* the accepted exception to the reference (vsync_grid.h), and only it: a lock
   * replaced by one on another rate without being lost resets stage 1's lead */
  if (eq_locked0 && ref_vs.locked && (ref_vs.rate < eq_rate0 * 0.995 || ref_vs.rate > eq_rate0 * 1.005) &&
      (ref_vs.half || ref_vs.nland || ref_vs.seen || ref_vs.prev || ref_vs.ban)) {
   ref_vs.half = 0; ref_vs.prev = 0; ref_vs.ban = 0; ref_vs.nland = 0; ref_vs.seen = 0; eq_exceptions++;
  }
  eq_gen = ub_vsg.gen;
 }
 eq_locked0 = ref_vs.locked; eq_rate0 = ref_vs.rate;
 CHECK(ref_vs.locked == ub_vsg.locked && ref_vs.n == ub_vsg.n && ref_vs.misses == ub_vsg.misses && ref_vs.relearn == ub_vsg.relearn);
 CHECK(!memcmp(ref_vs.obs, ub_vsg.obs, sizeof ref_vs.obs[0] * ref_vs.n) && ref_vs.firmware == ub_vsg.firmware && ref_vs.hint == ub_vsg.hint);
 CHECK(ref_vs.ref == ub_vsg.ref && ref_vs.period == ub_vsg.period && ref_vs.base == ub_vsg.base && ref_vs.rate == ub_vsg.rate);
 CHECK(ref_vs_half() == h && ref_vs.prev == ub_pgs_lead.prev && ref_vs.ban == ub_pgs_lead.ban && ref_vs.nland == ub_pgs_lead.nland &&
       ref_vs.seen == ub_pgs_lead.seen && !memcmp(ref_vs.land, ub_pgs_lead.land, ref_vs.nland));
 eq_checks++;
}
static void eq_reset(void) {
 memset(&ref_vs, 0, sizeof ref_vs); ub_vsg_reset(); memset(&ub_pgs_lead, 0, sizeof ub_pgs_lead); eq_gen = ub_vsg.gen; eq_locked0 = 0; eq_rate0 = 0;
 obs_set_rate(0);
}
static void eq_observe(int64_t t) {
 int was = ref_vs.locked;
 double rate = ref_vs.rate;
 ref_vs_observe(t); ub_pgs_vs_observe(t); eq_same();
 eq_lost += was && !ref_vs.locked;
 eq_corrected += was && ref_vs.locked && ref_vs.rate != rate;
}
static void eq_firmware(int code) {
 obs_set_rate(code);
 ref_vs_firmware(); ub_pgs_vs_firmware(); eq_same();
}
/* One planned update: both plans identical; then where it landed teaches both. */
static void eq_update(int64_t due, int64_t sent_off, int64_t (*server)(int64_t), int observe_fast) {
 int64_t s1, t1, s2, t2, sent, done;
 int k1, k2, r1 = ref_vs_plan(due, &s1, &t1, &k1), r2 = ub_pgs_vs_plan(due, &s2, &t2, &k2);
 unsigned before = ub_pgs_lead.moves;
 CHECK(r1 == r2);
 if (r1) return;
 CHECK(s1 == s2 && t1 == t2 && k1 == k2 && ref_vs_lead() == ub_pgs_vs_lead());
 eq_plans++;
 sent = s1 + sent_off; done = server(sent);
 ref_vs_landed(s1, sent, t1, done); ub_pgs_vs_landed(s2, sent, t2, done);
 eq_moves += ub_pgs_lead.moves != before;
 if (done - sent >= UB_PGS_VS_PACED || observe_fast) eq_observe(done); else eq_same();
}
/* the server of the model: completes on the first vsync of (eq_period,
 * eq_phase) at least proc ms after the send; strays 8 ms off it */
static double eq_period, eq_phase;
static uint32_t eq_seed = 99;
static int eq_dense;
static unsigned eq_proc = 13, eq_jitter = 6, eq_spike_every, eq_stray_every, eq_count;
static uint32_t eq_rand(void) { eq_seed = eq_seed * 1103515245u + 12345u; return eq_seed >> 16; }
static int64_t eq_vsync(int64_t t) {
 double k = ((double)t - eq_phase) / eq_period, v;
 long n = (long)k;
 if ((double)n < k) n++;
 v = eq_phase + n * eq_period;
 return (int64_t)v;
}
static int64_t eq_server(int64_t sent) {
 unsigned proc = eq_proc + eq_rand() % (eq_jitter + 1);
 eq_count++;
 if (eq_spike_every && eq_count % eq_spike_every == 0) proc += 45;
 if (eq_stray_every && eq_count % eq_stray_every == 0) return eq_vsync(sent + proc) + 8;
 return eq_vsync(sent + proc);
}
static void eq_segment(double hz, double phase, int code, double hint, unsigned updates, unsigned spike, unsigned stray) {
 static const unsigned char gap[12] = {0, 29, 7, 21, 3, 35, 11, 17, 5, 25, 13, 2};
 int64_t t = (int64_t)sim_ms;
 unsigned i;
 eq_period = 1000.0 / hz; eq_spike_every = spike; eq_stray_every = stray;
 eq_phase = phase >= 0 ? (double)sim_ms + phase : (double)ref_vs.ref + ref_vs.base;   /* < 0: in phase with the grid locked now */
 if (code >= 0) eq_firmware(code);
 if (hint >= 0) { ref_vs.hint = hint; ub_vsg_set_hint(hint); eq_same(); }
 for (i = 0; i < 12; i++) { t = eq_vsync(t + gap[i] + 2 + eq_proc); eq_observe(t); }   /* probes, as the worker's */
 if (eq_dense) {   /* a short dense history (phase fitted on the nominal period), then a long pause: the drift shows */
  for (i = 0; i < 12; i++) { t = eq_vsync(t + 90 + gap[i]); eq_observe(t); }
  t += 6000;
 }
 for (i = 0; i < updates; i++) {
  int64_t due = t + 150 + (int64_t)(eq_rand() % 900);
  int64_t off = (int64_t)(eq_rand() % 7) - 1;                 /* -1..+5: some off plan */
  eq_update(due, off, eq_server, 0);
  if (eq_rand() % 9 == 0) { int64_t u = due + 40; eq_same(); (void)u; }   /* an unpaced completion: not observed */
  t = due + 30;
  sim_ms = (uint64_t)t;
 }
 sim_ms = (uint64_t)t + 500;
}
static int eq_replay(const char *path, unsigned *commits) {
 FILE *lf = fopen(path, "r");
 char line[512];
 if (!lf) return -1;
 eq_reset();
 while (fgets(line, sizeof line, lf)) {
  unsigned long long at, compose, sync;
  long set;
  unsigned pts, objects;
  long long due, flush, dn;
  int pos = 0, code, probes;
  unsigned long long took;
  long long vs;
  if (sscanf(line, "%llu firmware output rate: FrameRate %d", &at, &code) == 2) {   /* the firmware's rate */
   sim_ms = at; eq_firmware(code); eq_fw++;
   continue;
  }
  if (sscanf(line, "%llu vsync probes: %d grid", &at, &probes) == 2 && strstr(line, "no grid found") &&
      sscanf(strstr(line, " in ") ? strstr(line, " in ") : "", " in %llu ms", &took) == 1) {   /* unpaced probes, as replay_log */
   static const unsigned char gap[12] = {0, 29, 7, 21, 3, 35, 11, 17, 5, 25, 13, 2};
   int64_t t = (int64_t)(at - took);
   int i;
   for (i = 0; i < probes && i < 12; i++) { t += gap[i] + 2; sim_ms = (uint64_t)t; eq_observe(t); eq_probes++; }
   continue;
  }
  if (sscanf(line, "%llu commit set %ld pts %u objects %u: due %lld, flush %lld ms, done %lld ms (compose %llu, sync %llu, %n",
             &at, &set, &pts, &objects, &due, &flush, &dn, &compose, &sync, &pos) != 9 || !pos) continue;
  sim_ms = at;
  if (sscanf(line + pos, "vsync %lld ms from due", &vs) != 1) {   /* untimed (no vsync aimed): the completion only */
   if (sync >= UB_PGS_VS_PACED) eq_observe(due + dn);
   eq_untimed++; (*commits)++;
   continue;
  }
  {
   int64_t s1, t1, s2, t2, sent = due + flush, done = due + dn;
   int k1, k2, r1 = ref_vs_plan(due, &s1, &t1, &k1), r2 = ub_pgs_vs_plan(due, &s2, &t2, &k2);
   CHECK(r1 == r2);
   if (!r1) {
    CHECK(s1 == s2 && t1 == t2 && k1 == k2);
    eq_plans++;
    ref_vs_landed(s1, sent, t1, done); ub_pgs_vs_landed(s2, sent, t2, done); eq_same();
   }
   if (sync >= UB_PGS_VS_PACED) eq_observe(done);
  }
  (*commits)++;
 }
 fclose(lf);
 return 0;
}
static void vsync_equivalence(void) {
 const char *list = getenv("UB820_PGS_DEVICE_LOGS");
 char *copy = list ? strdup(list) : 0, *tok, *save = 0;
 unsigned logs = 0, commits = 0;
 sim_on = 1; ub_pgs_now_hook = sim_now; sim_ms = 9000000;
 eq_reset();
 eq_segment(23.976, 4.1, 3, 23.976, 220, 0, 0);
 eq_segment(59.94, 7.7, 2, -1, 220, 0, 0);        /* the firmware's rate changes: both relearn */
 eq_segment(59.94, 2.2, -1, -1, 160, 11, 0);      /* a phase jump without a firmware change: misses, learning again */
 eq_firmware(3);                                   /* a mode switch to 60 Hz: learnt anew from a short span, */
 eq_dense = 1; eq_segment(60.0, 9.3, 2, -1, 200, 0, 0); eq_dense = 0;   /* first as 59.94 Hz, then corrected */
 eq_segment(50.0, 5.5, 1, -1, 200, 0, 23);        /* strays off the grid */
 eq_segment(24.0, 1.7, 4, 23.976, 160, 9, 17);    /* a hint that disagrees; spikes and strays */
 eq_segment(29.97, 3.3, 0, 0, 160, 0, 0);          /* no firmware rate */
 eq_proc = 30; eq_segment(59.94, 6.1, 2, -1, 200, 7, 0); eq_proc = 13;   /* a slow server: the lead grows */
 printf("pgs vsync equivalence: %u states and %u plans identical between stage 1's reference and vsync_grid.h + ub_pgs_lead "
        "(8 output segments, firmware changes, a phase jump, 59.94 -> 60, strays, spikes; %u lead moves, %u locks lost, %u rates corrected, "
        "%u leads reset by the accepted exception)\n", eq_checks, eq_plans, eq_moves, eq_lost, eq_corrected, eq_exceptions);
 CHECK(eq_plans > 1000 && eq_moves >= 2 && eq_lost >= 1 && eq_corrected >= 1);
 for (tok = copy ? strtok_r(copy, ":", &save) : 0; tok; tok = strtok_r(0, ":", &save)) {
  unsigned c = 0, p0 = eq_plans, f0 = eq_fw, q0 = eq_probes, u0 = eq_untimed;
  CHECK(!eq_replay(tok, &c));                     /* a trace named must be there */
  CHECK(eq_plans > p0);                           /* and plan something (no empty replay passes) */
  logs++; commits += c;
  printf("pgs vsync equivalence replay %s: %u commits, %u plans identical (%u firmware codes, %u probe completions, %u untimed)\n",
         strrchr(tok, '/') ? strrchr(tok, '/') + 1 : tok, c, eq_plans - p0, eq_fw - f0, eq_probes - q0, eq_untimed - u0);
 }
 if (!logs) printf("pgs vsync equivalence replay skipped (set UB820_PGS_DEVICE_LOGS)\n");
 free(copy);
 eq_reset();
 sim_on = 0; ub_pgs_now_hook = 0;
}
/* M3: MOC code 2 and completions 0, 100, ..., 600 ms lock
 * 59.94 Hz; one at 721 ms fails it and fits 50 Hz: the lock is replaced, the
 * generation moves on and stage 1's lead (learnt on 59.94) is reset, the
 * accepted exception to the reference. */
static void grid_rate_change_test(void) {
 static const int off[8] = {0, 100, 200, 300, 400, 500, 600, 721};
 int64_t t0 = 8000000;
 uint32_t gen1;
 unsigned i;
 sim_on = 1; ub_pgs_now_hook = sim_now;
 ub_vsg_reset(); memset(&ub_pgs_lead, 0, sizeof ub_pgs_lead);
 sim_ms = (uint64_t)t0;
 obs_set_rate(2);
 for (i = 0; i < 7; i++) { sim_ms = (uint64_t)(t0 + off[i]); ub_pgs_vs_observe(t0 + off[i]); }
 CHECK(ub_vsg.locked && ub_vsg.rate == 59.94);
 gen1 = ub_vsg.gen;
 (void)ub_pgs_vs_half(); ub_pgs_lead.half = 4;   /* a 2-frame lead learnt on it */
 sim_ms = (uint64_t)(t0 + off[7]); ub_pgs_vs_observe(t0 + off[7]);
 CHECK(ub_vsg.locked && ub_vsg.rate == 50.0 && ub_vsg.gen == gen1 + 1 && ub_pgs_vs_half() == 2);
 printf("pgs vsync grid: MOC code 2, 59.94 Hz replaced by a 50 Hz fit without losing the lock: new generation, stage 1's lead reset\n");
 ub_vsg_reset(); memset(&ub_pgs_lead, 0, sizeof ub_pgs_lead);
 obs_set_rate(0);
 sim_on = 0; ub_pgs_now_hook = 0;
}
/* #7: the file's content, at the engine and through the controller's receipt. The
 * engine: 0 B EMPTY at once; complete COMPLETE; a valid set then a cut TRUNCATED with that set usable and no line
 * now; a cut inside the first PCS TRUNCATED with nothing usable; a clear-only file EMPTY; a read error after a
 * usable set TRUNCATED (what was read plays). The controller: commits only when something is usable or the content
 * is known: 0 B APPLIED/EMPTY with value EMPTY, the cut-in-the-first-PCS file APPLIED/EMPTY with value TRUNCATED,
 * the valid-then-cut file APPLIED/NORMAL (its later TRUNCATED is a status line, never the receipt). */
static size_t set_offsets(const struct tbuf *b, uint64_t *off, size_t max) {
 struct pgs_scanner sc; uint64_t o; uint32_t want; size_t n = 0; struct pgs_index_entry e;
 pgs_scan_init(&sc, 0);
 while ((want = pgs_scan_want(&sc, &o)) != 0) {
  size_t got = o >= b->n ? 0 : (b->n - o < want ? b->n - o : want);
  if (pgs_scan_feed(&sc, b->p + (o >= b->n ? b->n : o), got, &e) == 1 && n < max) off[n++] = e.offset;
 }
 return n;
}
static void content_engine(const char *path, uint64_t from, uint32_t content, int usable_min, int usable_max, int line) {
 struct ub_engine_now en;
 CHECK(ub_pgs_start(path, 255, 0) == 0);
 sim_play(from, from + 300, 1);
 ub_pgs_engine_now(&en);
 if (!(en.ready && !en.failed && en.content == content && (int)en.usable >= usable_min && (int)en.usable <= usable_max && en.line_ready == line)) {
  printf("subtitle_pgs_test FAILED: content of %s: ready %d failed %d content %u usable %u line %d\n", path, en.ready, en.failed,
         en.content, en.usable, en.line_ready);
  exit(1);
 }
}
static const struct ub_sub_receipt *content_select(const char *path, uint64_t from) {
 struct ub_sub_state st;
 uint32_t id;
 bd.state.count = 1; bd.state.items[0].kind = UB_KIND_FILE; snprintf(bd.state.items[0].path, sizeof bd.state.items[0].path, "%s", path);
 CHECK(req(UB_SUB_SELECT, path, &st) == UB_OK);
 id = seq;
 sim_play(from, from + 300, 1);
 ub_test_tick();
 return ub_receipt_find(&bd.state, id);
}
/* the engine's decision table once an index is done (ub_pgs_index_classify), every branch: how the scan stopped,
 * its end kind and damage, the usable sets kept */
static void content_table(void) {
 static const struct { int err; uint32_t usable; uint8_t end, damaged; uint32_t entries, content; int fail; } t[] = {
  {1, 0, PGS_END_NONE, 0, 0, UB_CONTENT_TRUNCATED, UB_ENGINE_FAIL_FILE},      /* a read error before a usable set */
  {1, 2, PGS_END_NONE, 0, 3, UB_CONTENT_TRUNCATED, 0},                        /* ... after two: they play */
  {3, 0, PGS_END_NONE, 0, 0, UB_CONTENT_TRUNCATED, UB_ENGINE_FAIL_MEMORY},    /* no memory for the index, nothing kept */
  {3, 5, PGS_END_NONE, 0, 9, UB_CONTENT_PARTIAL, 0},                          /* ... after five usable: they play */
  {2, 0, PGS_END_NONE, 0, 0, UB_CONTENT_TRUNCATED, 0},                        /* the cap with nothing usable */
  {2, 7, PGS_END_NONE, 0, 9, UB_CONTENT_PARTIAL, 0},                          /* the cap */
  {0, 0, PGS_END_RESYNC, 1, 0, UB_CONTENT_UNKNOWN, UB_ENGINE_FAIL_PARSE},     /* only resync, no set ever seen */
  {0, 0, PGS_END_RESYNC, 1, 1, UB_CONTENT_TRUNCATED, 0},                      /* a set seen, none usable */
  {0, 3, PGS_END_TRUNCATED, 1, 4, UB_CONTENT_TRUNCATED, 0},
  {0, 3, PGS_END_CLEAN, 1, 4, UB_CONTENT_TRUNCATED, 0},                       /* clean end, damaged */
  {0, 3, PGS_END_CLEAN, 0, 4, UB_CONTENT_COMPLETE, 0},
  {0, 0, PGS_END_CLEAN, 0, 2, UB_CONTENT_EMPTY, 0}};                          /* clears only */
 unsigned i;
 for (i = 0; i < sizeof t / sizeof t[0]; i++) {
  struct ub_pgs_session ss;
  memset(&ss, 0, sizeof ss);
  ss.index_error = t[i].err; ss.usable = t[i].usable;
  ss.scanner.end = t[i].end; ss.scanner.damaged = t[i].damaged; ss.scanner.entries = t[i].entries;
  ub_pgs_index_classify(&ss);
  if (ss.content != t[i].content || ss.index_unreadable != (t[i].fail != 0) || (t[i].fail && ss.index_fail != t[i].fail)) {
   printf("subtitle_pgs_test FAILED: classify row %u: content %u unreadable %d fail %d%c", i, ss.content, ss.index_unreadable, ss.index_fail, 10);
   exit(1);
  }
 }
}
static void content_test(void) {
 static const uint8_t none[1];
 static struct tbuf cut1, cut0, clear, resync, cutbody, tail;
 static const uint8_t pds[11];
 static const uint8_t junk[24] = "xxxxxxxxxxxxxxxxxxxxxxx";
 uint64_t off[8];
 const struct ub_sub_receipt *r;
 size_t n;
 content_table();
 sim_on = 1; sim_ms = 11800000; ub_pgs_now_hook = sim_now; ub_pgs_sleep_hook = sim_sleep;
 sim_vs_period = 0;
 ub_vsg_reset();
 n = set_offsets(&sup1080, off, 8);
 CHECK(n == 6);
 tb_put(&cut1, sup1080.p, (size_t)off[1] + 20);              /* set 1 (A), then 20 bytes of the clear */
 tb_put(&cut0, sup1080.p, 13 + 5);                          /* inside the first PCS */
 tb_put(&clear, sup1080.p + off[1], (size_t)(off[2] - off[1]));
 tb_put(&resync, sup1080.p, (size_t)off[1]); tb_put(&resync, junk, sizeof junk);    /* set 1, junk, then sets 3-6 whole */
 tb_put(&resync, sup1080.p + off[2], sup1080.n - (size_t)off[2]);
 tb_put(&cutbody, sup1080.p, (size_t)off[1] / 2);            /* inside set 1's object data: a skipped body cut */
 tb_put(&tail, sup1080.p, sup1080.n); t_segment(&tail, 0x14, 99, pds, sizeof pds);   /* a whole segment after the last END */
 add_file("/mnt/usb/sub/none.sup", none, 0);
 add_file("/mnt/usb/sub/cut1.sup", cut1.p, cut1.n);
 add_file("/mnt/usb/sub/cut0.sup", cut0.p, cut0.n);
 add_file("/mnt/usb/sub/clear.sup", clear.p, clear.n);
 add_file("/mnt/usb/sub/late.sup", sup1080.p, sup1080.n);
 add_file("/mnt/usb/sub/resync.sup", resync.p, resync.n);
 add_file("/mnt/usb/sub/cutbody.sup", cutbody.p, cutbody.n);
 add_file("/mnt/usb/sub/tail.sup", tail.p, tail.n);
 add_file("/mnt/usb/sub/once.sup", none, 0);
 loaded_value = 1; new_playback();
 content_engine("/mnt/usb/sub/none.sup", 0, UB_CONTENT_EMPTY, 0, 0, 0);
 content_engine("/mnt/usb/sub/movie.sup", 300, UB_CONTENT_COMPLETE, 4, 4, 1);
 content_engine("/mnt/usb/sub/cut1.sup", 600, UB_CONTENT_TRUNCATED, 1, 1, 0);
 content_engine("/mnt/usb/sub/cut0.sup", 900, UB_CONTENT_TRUNCATED, 0, 0, 0);
 content_engine("/mnt/usb/sub/clear.sup", 1200, UB_CONTENT_EMPTY, 0, 0, 0);
 content_engine("/mnt/usb/sub/resync.sup", 1350, UB_CONTENT_TRUNCATED, 4, 4, 0);   /* clean end, damaged: never COMPLETE */
 content_engine("/mnt/usb/sub/cutbody.sup", 1360, UB_CONTENT_TRUNCATED, 0, 0, 0);   /* the end of file, not a read error */
 content_engine("/mnt/usb/sub/tail.sup", 1370, UB_CONTENT_COMPLETE, 4, 4, 1);     /* the skipped tail's last byte read */
 f_read_once_path = "/mnt/usb/sub/once.sup"; f_read_once_n = 0;                    /* 0 B: one read, nothing after it */
 content_engine("/mnt/usb/sub/once.sup", 1380, UB_CONTENT_EMPTY, 0, 0, 0);
 f_read_once_path = 0;
 f_read_fail_path = "/mnt/usb/sub/late.sup"; f_read_fail_at = off[3];   /* a read error after two usable sets */
 content_engine("/mnt/usb/sub/late.sup", 1500, UB_CONTENT_TRUNCATED, 1, 3, 0);
 f_read_fail_path = 0;
 ub_pgs_stop("test"); run_worker();
 /* through the controller (LT17, LT18) */
 r = content_select("/mnt/usb/sub/none.sup", 1800);
 CHECK(r && r->outcome == UB_BUS_O_APPLIED && r->detail == UB_SUBTITLE_EMPTY && r->value == UB_CONTENT_EMPTY && bd.state.subtitle_state == UB_SUBTITLE_EMPTY);
 r = content_select("/mnt/usb/sub/cut0.sup", 2100);
 CHECK(r && r->outcome == UB_BUS_O_APPLIED && r->detail == UB_SUBTITLE_EMPTY && r->value == UB_CONTENT_TRUNCATED);
 r = content_select("/mnt/usb/sub/cut1.sup", 2400);
 CHECK(r && r->outcome == UB_BUS_O_APPLIED && r->detail == UB_SUBTITLE_NORMAL && r->value == 0 && bd.state.subtitle_state == UB_SUBTITLE_NORMAL);
 CHECK(bd.committed_content.content == UB_CONTENT_TRUNCATED || bd.committed_content.content == UB_CONTENT_UNKNOWN);
 ub_test_tick();                                            /* the content seen later: a status change only */
 CHECK(bd.committed_content.content == UB_CONTENT_TRUNCATED);
 /* the last file chosen is movie.sup again, as the cases after this one expect of the next Open (the fake
  * files keep pointing at these buffers: they stay) */
 r = content_select("/mnt/usb/sub/movie.sup", 2700);
 CHECK(r && r->outcome == UB_BUS_O_APPLIED && r->detail == UB_SUBTITLE_NORMAL);
 CHECK(ub_hook_close() == 0); run_worker();
 printf("pgs content (#7): 0 B EMPTY at once, complete, a valid set then a cut TRUNCATED and not line-ready, a cut in the first PCS "
        "TRUNCATED with nothing usable, clear only EMPTY, junk resynchronised then complete sets TRUNCATED, a skipped body cut TRUNCATED (end of file, not "
        "FILE), a whole segment after the last END COMPLETE, a 0 B file EMPTY from one read, a read error after usable sets TRUNCATED; the receipt waits for a usable set "
        "or a known content: APPLIED/EMPTY (EMPTY, TRUNCATED), APPLIED/NORMAL for the cut file\n");
 ub_vsg_reset();
 sim_on = 0; ub_pgs_now_hook = 0; ub_pgs_sleep_hook = 0;
}
/* The model's recovery paths, each deterministic: a window the presenter could not open
 * is the session's failure with a window error, so the controller's one silent retry binds the same file
 * again and the new binding opens the window; an index cut by a read error is not line-ready; the
 * readiness receipt. */
static void recovery_test(void) {
 struct ub_sub_state st;
 sim_on = 1; sim_ms = 9800000; ub_pgs_now_hook = sim_now; ub_pgs_sleep_hook = sim_sleep;
 sim_vs_period = 0;
 ub_vsg_reset();
 {   /* T3 through the controller */
  struct ub_pres_health h;
  uint32_t s1, b1;
  x_open_fail = 1;
  loaded_value = 1; new_playback();
  CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/movie.sup", &st) == UB_OK);
  ub_test_tick();
  sim_play(0, 500, 1);
  h = pres_health(); s1 = ub_pgs_ctl.gen; b1 = h.bind_id;
  CHECK(!x_open_fail && h.attach == UB_PA_WINDOW_FAILED && h.state == UB_P_ATTACHING && !pres_drt.w.dpy);
  ub_test_tick();                                      /* the window error: the one silent retry */
  CHECK(ub_pgs_ctl.gen != s1 && pgs_on());
  sim_play(500, 1500, 1);
  h = pres_health();
  CHECK(h.bind_id != b1 && h.attach == UB_PA_OPEN && pres_drt.w.dpy && mapped && screen_is(&sup1080, 135000, 255, 1));
  CHECK(ub_hook_close() == 0); run_worker();
 }
 /* an index cut short by a read error: not line-ready, line now declines */
 {
  struct ub_engine_now en;
  struct ub_line_ans a;
  add_file("/mnt/usb/sub/cut.sup", sup1080.p, sup1080.n);
  f_read_fail_path = "/mnt/usb/sub/cut.sup"; f_read_fail_at = sup1080.n / 2;
  loaded_value = 1; new_playback();
  CHECK(ub_pgs_start("/mnt/usb/sub/cut.sup", 255, 0) == 0);
  sim_play(0, 2000, 1);
  CHECK(ub_pgs_sess.index_done && !ub_pgs_sess.index_ok && ub_pgs_sess.n > 0);
  ub_pgs_engine_now(&en);
  CHECK(en.active && !en.line_ready);
  ub_pgs_line_ask(950, +1, 0, -1); run_worker(); CHECK(ub_pgs_line_answer(950, &a) && !a.ok);
  f_read_fail_path = 0;
  ub_pgs_stop("test"); run_worker();
 }
 {   /* the readiness receipt (sub_sync.h): ready before the index and the window, the sets indexed, typed failures */
  struct ub_engine_now en;
  static const uint8_t empty[1];
  uint32_t g;
  add_file("/mnt/usb/sub/empty.sup", empty, 0);
  loaded_value = 1; new_playback();
  CHECK(ub_pgs_start("/mnt/usb/sub/movie.sup", 255, 0) == 0);
  ub_pgs_engine_now(&en);                              /* asked, not opened yet */
  CHECK(en.active && !en.ready && !en.cues && !en.failed && en.fail_code == UB_ENGINE_FAIL_NONE);
  g = en.session;
  CHECK(ub_pgs_produce() >= -1);                       /* one decode-thread step: opened, the first slice indexed */
  ub_pgs_engine_now(&en);
  CHECK(en.session == g && en.ready && !en.failed && en.fail_code == UB_ENGINE_FAIL_NONE);
  sim_play(0, 500, 1);                                 /* display Off: ready all the same */
  ub_pgs_engine_now(&en);
  CHECK(en.ready && en.cues == ub_pgs_sess.n && en.cues > 0 && en.line_ready); 
  /* a file that is not PGS: PARSE at the engine (the controller's probe aside) */
  CHECK(ub_pgs_start("/mnt/usb/sub/garbage.sup", 255, 0) == 0);
  ub_pgs_engine_now(&en);
  CHECK(en.session != g && !en.ready && !en.failed);   /* the old session's receipt is not this one's */
  sim_play(500, 800, 1);
  ub_pgs_engine_now(&en);
  CHECK(!en.ready && !en.cues && en.failed && en.fail_code == UB_ENGINE_FAIL_PARSE); 
  /* an empty file: valid, no subtitles */
  CHECK(ub_pgs_start("/mnt/usb/sub/empty.sup", 255, 0) == 0);
  sim_play(800, 1100, 1);
  ub_pgs_engine_now(&en);
  CHECK(en.ready && !en.cues && !en.failed && en.fail_code == UB_ENGINE_FAIL_NONE && !en.line_ready);
  /* a zero-byte file passes the probe (the worker makes it EMPTY); a short header does not */
  CHECK(ub_pgs_probe("/mnt/usb/sub/empty.sup") == 0 && ub_pgs_probe("/mnt/usb/sub/garbage.sup") == -3);
  /* a read error before any display set: no usable index, FAIL_FILE for the session */
  add_file("/mnt/usb/sub/unread.sup", sup1080.p, sup1080.n);
  f_read_fail_path = "/mnt/usb/sub/unread.sup"; f_read_fail_at = 2;
  CHECK(ub_pgs_start("/mnt/usb/sub/unread.sup", 255, 0) == 0);
  sim_play(1100, 1400, 1);
  f_read_fail_path = 0;
  ub_pgs_engine_now(&en);
  CHECK(en.failed && en.fail_code == UB_ENGINE_FAIL_FILE); 
  /* stopped: no receipt */
  ub_pgs_stop("test"); run_worker();
  ub_pgs_engine_now(&en);
  CHECK(!en.active && !en.ready && !en.cues && !en.failed && en.fail_code == UB_ENGINE_FAIL_NONE);
 }
 printf("pgs recovery: a window the presenter could not open is the session's window failure, retried once with a new binding that opens it; "
        "a cut index is not line-ready; readiness: ready before the index (display Off), sets indexed, FILE, PARSE (not PGS), an empty file "
        "ready with 0 sets and through the probe, an unreadable index FILE\n");
 ub_vsg_reset();
 sim_on = 0; ub_pgs_now_hook = 0; ub_pgs_sleep_hook = 0;
}
/* Stage 1 fixed (pgs_stage1_ref.h) against today's worker: both play the same scenario on the
 * same fake platform and the same simulated player (its clock samples, the vsync server with its unpaced
 * and stalled syncs, the observer's FrameRate). The scenarios are those of the timing cases above, plus
 * display Off/On, a new D (also one landing while a frame is composed), a text level, a restart in the
 * middle of a title and a scaled 720p canvas. Each runs once on each worker from the same start; the
 * commits (set, PTS, due, flush, done, aimed vsync, planned send), every X11/Xdx/UCDD call with its
 * simulated time and arguments, and the buffer and mapping after every step must be identical. The
 * cutover's scheduler comparison compares against the same reference. */
static const struct sr_pgs_platform sr_fake_platform = {
 f_init, f_open, f_read, f_seek, f_close, x_open, x_root, x_create, x_layer, x_buffer, x_update,
 x_map, x_unmap, x_destroy, x_sync, x_close, x_handler, ucdd_map, ucdd_info, ucdd_unmap, buffer_at, x_flush, moc_get, ub_obs_read, ub_clock_read
};
enum {EQ_END, EQ_PLAY, EQ_PAUSE, EQ_DISPLAY, EQ_SYNC, EQ_SYNC_IN_COMPOSE, EQ_LEVEL, EQ_RESTART, EQ_OUTPUT, EQ_LATE, EQ_XERR};
/* PR18b's allowances: what of the X trace before the stop may differ, and why (each a
 * behaviour the contract asks of the one presenter). The commits and the buffer after every step never may.
 *   EQ_A_HIDE     the viewer's Off: the presenter's hide sends the cleared areas and unmaps in one round
 *                 trip; stage 1 commits a clear, then unmaps with its own XSync.
 *   EQ_A_RETRY    a commit refused at the authorisation (a new D while it was composed) or failed (an X
 *                 error in its XSync): the presenter sends what belongs on screen at once (the window holds
 *                 what the screen may not show); stage 1 sent the frame again at its next step (a new D)
 *                 or not at all (an X error, which it only counts).
 *   EQ_A_SWITCH   a restart in place is a new binding: the presenter clears the window with one commit
 *                 an XFlush when nothing is drawn; stage 1's restarted session clears what
 *                 it showed.
 *   EQ_A_ESTIMATE decode runs on its own thread: the presenter's compose estimate runs from its begin to
 *                 the written pixels, and its learnt cost of a commit not aimed at a vsync from begin to
 *                 done, per binding; stage 1 counted both from before its decode. A decode that ends late
 *                 teaches stage 1 a longer compose (which moves the stop of its later lead probes) and a
 *                 longer commit cost (which moves the wake of a later commit not aimed at a vsync, and
 *                 with it that commit's flush and done: the only commit fields this allowance frees).
 *                 The bound (eq_est_bound): both learn the cost of an unaimed commit the same way
 *                 (pgs_stage1_ref.h lead_ms16, davex_rt.h ub_drt_kind.lead_ms16: from 35 ms per session
 *                 or binding, a moving average with weight 1/4 of done - begin, each sample clamped to
 *                 150 ms) and wake for one at due - (lead_ms16 >> 4). Stage 1 also learns from commits
 *                 aimed at a vsync, the presenter not; so the model holds while no aimed commit came
 *                 before in the run, which the check requires of every moved commit (a fixed-latency
 *                 server, or before the grid locks). A commit whose cost stage 1 counted W ms longer
 *                 (the wait for its late decode inside the commit, eq_compose; at most 150 ms after the
 *                 clamp) moves the two leads apart by W/4, and every later commit shrinks that gap by 1/4
 *                 again. So the gap never exceeds the sum of W/4 over the run's late decodes, and stage
 *                 1's lead is never the shorter: the presenter's flush is 0 .. sum(W)/4 ms after stage
 *                 1's, plus 2 ms for the integer steps (>> 2 per sample, < 1/4 ms over the series; >> 4
 *                 to ms, < 1 ms). done moves with flush (the same XSync after it: equal on a
 *                 fixed-latency server, at most one vsync period apart on a paced one). In the X trace
 *                 it frees only that commit's calls, the same calls shifted by the same delta. Today:
 *                 W = 94 ms, bound 26 ms, the largest move 23 ms (a 500 ms one fails).
 * The X trace of every scenario is checked: the two traces to the stop are aligned on their longest
 * common run of equal calls (the same call at the same simulated time with the same arguments), and
 * every stretch where they differ must be one an allowance of the scenario names (eq_x_explain):
 *   EQ_A_HIDE     the first stretch after the viewer's Off: on both sides one unmap and the same updates
 *                 (the cleared areas); the presenter's one round trip (no XFlush, one XSync), stage 1's
 *                 clear (at most one XFlush) and unmap each with their XSync.
 *   EQ_A_RETRY    the first stretch after the refusal (a new D landing while a frame is composed): one
 *                 commit with the same updates on each side (the presenter's: its updates, one XFlush,
 *                 one XSync; stage 1's at most one XFlush); or after the failure (the XSync that reported
 *                 the X error): the presenter's one commit sending the failed submission's area again,
 *                 and nothing of stage 1's.
 *   EQ_A_SWITCH   the first stretch after the restart: the same updates in at most one commit on each
 *                 side; the presenter's with its one XFlush.
 *   EQ_A_ESTIMATE the calls of moved commits (above), one after another.
 * Anything else that differs fails the scenario: an extra, a missing or a moved X call outside these.
 * Never in the X trace: the END (the presenter confirms the quiescence; stage 1's stop closes),
 * which comes after every commit. And one in the commits: a set that passes while the viewer has
 * subtitles Off is a commit that sends nothing in stage 1's ring; the presenter commits nothing while
 * hidden. Those are left out of stage 1's sequence, each checked to have sent nothing. */
enum {EQ_A_HIDE = 1, EQ_A_RETRY = 2, EQ_A_SWITCH = 4, EQ_A_ESTIMATE = 8};
struct eq_step { int op; int64_t a, b; double hz, phase; };
struct eq_scen {
 const char *name, *file;
 double hz, phase;               /* the vsync server (hz 0: every XSync a fixed 33 ms, no grid) */
 uint64_t compose;               /* compose cost charged in every commit */
 double frame;                   /* the native clock steps once per frame this long (0: smooth) */
 uint64_t age; int read_end;     /* native queries take 0..2 x age ms; the time is read at their end */
 unsigned unpaced; uint64_t unpaced_ms;   /* the first syncs come back unpaced, after this long */
 int moc;                        /* the firmware's FrameRate (0: no answer) */
 uint64_t spike_ms; unsigned spike_every;  /* every spike_every-th sync this much slower */
 struct eq_step steps[14];
 int coarse;                     /* precision 0: the Draw hook's whole second only (sim_coarse) */
 unsigned allow;                 /* EQ_A_*: PR18b's allowances that apply */
};
struct eq_commit { uint32_t set, pts; int64_t due, flush, done, target, plan; };
#define EQ_COMMITS 256
/* A run: every timed commit of the scenario in order (stage 1's ring read after every step, across
 * restarts), the buffer and mapping after every step, the X calls with their times (all, and those before
 * the final stop). */
struct eq_mark { unsigned kind, at; };   /* EQ_M_*; at: the X calls made before it */
#define EQ_MARKS 8u
struct eq_run {
 uint64_t xhash, shash, xhash_run, screen[14]; unsigned xcalls, xcalls_run, ncommits, aimed; struct eq_commit c[EQ_COMMITS]; uint8_t off[EQ_COMMITS];
 struct eq_x x[EQ_XT];                  /* every X call, in order (the first xcalls_run before the stop) */
 struct eq_mark m[EQ_MARKS]; unsigned nmarks;
 uint64_t late_wait;                    /* stage 1: the ms its commits waited for a late decode, each at most 150 */
};
static struct eq_run *eq_cur;          /* the run in progress */
static void eq_mark(unsigned kind) {
 if (!eq_cur) return;
 CHECK(eq_cur->nmarks < EQ_MARKS);
 eq_cur->m[eq_cur->nmarks++] = (struct eq_mark){kind, xt_calls};
}
#define EQ_SUP "/mnt/usb/sub/movie.sup"
#define EQ_P(from, to) {.op = EQ_PLAY, .a = (from), .b = (to)}
#define EQ_Z(from, to) {.op = EQ_PAUSE, .a = (from), .b = (to)}
#define EQ_DO(o, x) {.op = (o), .a = (x)}
#define EQ_OUT(rate, ph) {.op = EQ_OUTPUT, .hz = (rate), .phase = (ph)}
#define EQ_LATE_AT(set, ms) {.op = EQ_LATE, .a = (set), .b = (ms)}   /* set's decode ends ms after its PTS (media time) */
static const struct eq_scen eq_scens[] = {
 {"fixed-latency server: play, unmap after a gap, seek back, pause, play", EQ_SUP, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  {EQ_P(0, 11000), EQ_P(11000, 15000), EQ_P(4900, 5940), EQ_Z(5940, 7940), EQ_P(5940, 6500)}, 0, 0},
 {"23.976 Hz, display clock 50 ppm off, 4 plays", EQ_SUP, 23.976 / 1.00005, 17.3, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  {EQ_P(0, 11000), EQ_P(0, 11000), EQ_P(0, 11000), EQ_P(0, 11000)}, 0, 0},
 {"50 Hz", EQ_SUP, 50.0, 13.4, 0, 0, 0, 0, 0, 0, 0, 0, 0, {EQ_P(0, 11000), EQ_P(0, 11000), EQ_P(0, 11000)}, 0, 0},
 {"59.94 Hz", EQ_SUP, 59.94, 9.2, 0, 0, 0, 0, 0, 0, 0, 0, 0, {EQ_P(0, 11000), EQ_P(0, 11000), EQ_P(0, 11000)}, 0, 0},
 {"2160p60, 9 ms compose", EQ_SUP, 60.0, 4.4, 9, 0, 0, 0, 0, 0, 0, 0, 0, {EQ_P(0, 11000), EQ_P(0, 11000), EQ_P(0, 11000)}, 0, 0},
 {"output mode change mid-title, 23.976 -> 50 Hz", EQ_SUP, 23.976, 2.2, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  {EQ_P(0, 5500), EQ_OUT(50.0, 6.3), EQ_P(5500, 11000), EQ_P(0, 11000)}, 0, 0},
 {"23.976 Hz, every 9th sync stalls 40 ms", EQ_SUP, 23.976, 8.8, 0, 0, 0, 0, 0, 0, 0, 40, 9,
  {EQ_P(0, 11000), EQ_P(0, 11000), EQ_P(0, 11000), EQ_P(0, 11000)}, 0, 0},
 {"23.976 Hz, native clock in frame steps, queries 0-80 ms read anywhere", EQ_SUP, 23.976, 4.6, 0, 1000.0 / 23.976, 40, 0, 0, 0, 0, 0, 0,
  {EQ_P(0, 11000), EQ_P(0, 11000)}, 0, 0},
 {"59.94 Hz, native clock in frame steps, queries 0-80 ms read at their end", EQ_SUP, 59.94, 7.9, 0, 1000.0 / 59.94, 40, 1, 0, 0, 0, 0, 0,
  {EQ_P(0, 11000), EQ_P(0, 11000)}, 0, 0},
 {"title start, 6 unpaced 2 ms syncs, FrameRate 3", EQ_SUP, 23.976, 13.7, 0, 0, 0, 0, 6, 2, 3, 0, 0, {EQ_P(0, 11000)}, 0, 0},
 {"title start, 6 unpaced 2 ms syncs, no firmware rate", EQ_SUP, 23.976, 13.7, 0, 0, 0, 0, 6, 2, 0, 0, 0, {EQ_P(0, 11000)}, 0, 0},
 {"23.976 Hz: Off and On, a new D, a new D while composing, a text level, a restart", EQ_SUP, 23.976, 5.5, 2, 0, 0, 0, 0, 0, 3, 0, 0,
  {EQ_P(0, 2500), EQ_DO(EQ_DISPLAY, 0), EQ_P(2500, 4000), EQ_DO(EQ_DISPLAY, 1), EQ_P(4000, 5600), EQ_DO(EQ_SYNC, 300),
   EQ_P(5600, 7600), EQ_DO(EQ_SYNC_IN_COMPOSE, -200), EQ_P(7600, 8600), EQ_DO(EQ_LEVEL, 128), EQ_P(8600, 11000),
   EQ_DO(EQ_RESTART, 0), EQ_P(0, 3500)}, 0, EQ_A_HIDE | EQ_A_RETRY | EQ_A_SWITCH},
 {"720p canvas scaled to the screen, 59.94 Hz", "/mnt/usb/sub/MOVIE720.SUP", 59.94, 3.1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  {EQ_P(0, 4000), EQ_P(1000, 4000)}, 0, 0},
 /* the cutover's scheduler comparison (PR18b) adds these */
 {"23.976 Hz, native clock in frame steps, queries 0-80 ms read at their end, 3 plays", EQ_SUP, 23.976, 4.6, 0, 1000.0 / 23.976, 40, 1, 0, 0, 0, 0, 0,
  {EQ_P(0, 11000), EQ_P(0, 11000), EQ_P(0, 11000)}, 0, 0},
 {"seek catch-up 25 ms before a set and 10 ms before the first, 23.976 Hz", EQ_SUP, 23.976, 6.1, 0, 0, 0, 0, 0, 0, 3, 0, 0,
  {EQ_P(0, 4000), EQ_P(4975, 7000), EQ_P(990, 2600), EQ_P(7990, 8100), EQ_P(5300, 6200)}, 0, 0},
 {"precision 0 (whole seconds from Draw): play, a pause that stops the second, play, a seek back, 23.976 Hz", EQ_SUP, 23.976, 4.4, 0, 0, 0, 0, 0, 0, 3, 0, 0,
  {EQ_P(0, 6500), EQ_Z(6500, 8500), EQ_P(6500, 11000), EQ_P(2000, 7000)}, 1, 0},
 {"precision 0, fixed-latency server: Off and On, a text level, a new D", EQ_SUP, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  {EQ_P(0, 2400), EQ_DO(EQ_DISPLAY, 0), EQ_P(2400, 4600), EQ_DO(EQ_DISPLAY, 1), EQ_P(4600, 6500), EQ_DO(EQ_LEVEL, 100), EQ_P(6500, 8500),
   EQ_DO(EQ_SYNC, -700), EQ_P(8500, 11000)}, 1, EQ_A_HIDE},
 {"late decode (set 2 decoded 20 ms before its PTS, set 4 15 ms after it), a failed submission (an X error on set 3's XSync), 23.976 Hz", EQ_SUP,
  23.976, 9.9, 1, 0, 0, 0, 0, 0, 3, 0, 0,
  {EQ_LATE_AT(2, -20), EQ_P(0, 5500), EQ_DO(EQ_XERR, 0), EQ_LATE_AT(4, 15), EQ_P(5500, 11000), EQ_P(0, 11000)}, 0,
  EQ_A_RETRY | EQ_A_ESTIMATE},
 {"late decode on a fixed-latency server (set 4 decoded 60 ms after its PTS), then a seek back", EQ_SUP, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  {EQ_LATE_AT(4, 60), EQ_P(0, 11000), EQ_P(3500, 9500)}, 0, EQ_A_ESTIMATE},
};
static int eq_d_armed;
static int64_t eq_d_ms;
/* a late decode (EQ_LATE): set eq_late_set is decoded only when media time reaches eq_late_media ms */
static long eq_late_set = -1;
static int64_t eq_late_media;
static uint64_t eq_late_until(void) { return sim_t0 + (uint64_t)(eq_late_media - (int64_t)sim_media0); }
static void eq_compose(void) {
 if (eq_late_set >= 0 && on_ref && sr_pgs_sess.cur == eq_late_set) {   /* stage 1 decodes in its commit: the commit waits */
  if (sim_ms < eq_late_until()) {
   uint64_t w = eq_late_until() - sim_ms;
   if (eq_cur) eq_cur->late_wait += w < SR_PGS_LEAD_MAX ? w : SR_PGS_LEAD_MAX;   /* its commit's cost, clamped as stage 1 clamps it */
   sim_cost(w);
  }
  eq_late_set = -1;
 }
 sim_cost(sim_compose_ms);
 if (eq_d_armed) { eq_d_armed = 0; eq_mark(EQ_M_RETRY_D); if (on_ref) sr_pgs_set_sync_ms(eq_d_ms); else ub_pgs_set_sync_ms(eq_d_ms); }   /* lands while the frame waits for its send */
}
/* the decode thread: that set waits for its decode */
static int eq_decode(long set) {
 if (set != eq_late_set) return 0;
 if (sim_ms < eq_late_until()) return (int)(eq_late_until() - sim_ms);
 eq_late_set = -1;
 return 0;
}
/* the PTS of set k of movie.sup (the fixture's sets: 1, 3, 5, 6, 8, 10 s) */
static uint32_t eq_pts(int64_t k) { static const uint32_t pts[6] = {90000, 270000, 450000, 540000, 720000, 900000}; CHECK(k >= 0 && k < 6); return pts[k]; }
static uint64_t eq_screen_hash(uint64_t h) {
 const uint64_t *w = (const uint64_t *)(const void *)screen;
 size_t i;
 for (i = 0; i < 1920u * 1080u * 4u / 8u; i++) h = (h ^ w[i]) * 1099511628211ull;
 return h;
}
/* One scenario on one path: EQ_REF (stage 1's reference) or EQ_PRES (the
 * one presenter with the PGS source and its decode thread: the cutover's arrangement, PR18b). */
enum {EQ_REF = 1, EQ_PRES = 2};
static void eq_run(const struct eq_scen *sc, int mode, struct eq_run *out) {
 unsigned i, n, seen = 0;
 uint32_t gen = 0;
 int ref = mode == EQ_REF, pres = mode == EQ_PRES, display = 1;
 memset(out, 0, sizeof *out);
 eq_cur = out; xt_rec = out->x;
 out->shash = 1469598103934665603ull;
 sim_on = 1; sim_ms = 30000000;
 ub_pgs_now_hook = sim_now; ub_pgs_sleep_hook = sim_sleep; sr_pgs_now_hook = sim_now; sr_pgs_sleep_hook = sim_sleep;
 sim_compose_ms = sc->compose; ub_pgs_compose_hook = eq_compose; sr_pgs_compose_hook = eq_compose; eq_d_armed = 0;
 sim_vs_period = sc->hz > 0 ? 1000.0 / sc->hz : 0; sim_vs_phase = (double)sim_ms + sc->phase;
 sim_proc_ms = 13; sim_proc_jitter = 6; sim_proc_seed = 1; sim_syncs = 0; sim_spike_ms = sc->spike_ms; sim_spike_every = sc->spike_every;
 sim_burst_from = 0; sim_burst_n = 0; sim_burst_ms = 0; sim_unpaced = sc->unpaced; sim_unpaced_ms = sc->unpaced_ms;
 sim_frame_ms = sc->frame; sim_sample_jitter = sc->frame > 0 ? 7 : 0; sim_sample_age = sc->age; sim_read_end = sc->read_end;
 sim_sample_seed = 7; sim_query_seed = 11;
 sim_moc_code = sc->moc; ub_obs_reset(moc_get);
 sim_coarse = sc->coarse; eq_late_set = -1; eq_xerr_armed = 0; eq_xerr_pending = 0; ub_pgs_decode_hook = eq_decode;
 ub_vsg_reset(); memset(&ub_pgs_lead, 0, sizeof ub_pgs_lead);
 sr_vsg_reset(); memset(&sr_pgs_lead, 0, sizeof sr_pgs_lead);
 memset(screen, 0, 1920u * 1080u * 4u); mapped = 0;
 xt_hash = 1469598103934665603ull; xt_calls = 0;
 on_ref = ref; sr_pgs_pf = &sr_fake_platform;
 if (pres) pres_begin();
 gen = ref ? sr_pgs_sess.gen : ub_pgs_src.session;   /* what the ring holds now is an earlier run's */
 seen = ref ? sr_pgs_sess.ncommits : ub_pgs_src.ncommits;
 if (getenv("UB820_PGS_XTRACE") && *getenv("UB820_PGS_XTRACE")) {
  char name[300];
  snprintf(name, sizeof name, "%s-%d-%d", getenv("UB820_PGS_XTRACE"), (int)(sc - eq_scens), mode);
  xt_file = fopen(name, "w");
 }
 CHECK((ref ? sr_pgs_start_ms(sc->file, 1, 255, 0) : ub_pgs_start_ms(sc->file, 255, 0)) == 0);
 for (i = 0; i < sizeof sc->steps / sizeof sc->steps[0] && sc->steps[i].op != EQ_END; i++) {
  const struct eq_step *st = &sc->steps[i];
  switch (st->op) {
  case EQ_PLAY: case EQ_PAUSE: sim_play((uint64_t)st->a, (uint64_t)st->b, st->op == EQ_PLAY); break;
  case EQ_DISPLAY: if (!st->a) eq_mark(EQ_M_HIDE); if (ref) sr_pgs_set_display((int)st->a); else pp_display = (int)st->a; display = (int)st->a; break;
  case EQ_SYNC: if (ref) sr_pgs_set_sync_ms(st->a); else ub_pgs_set_sync_ms(st->a); break;
  case EQ_SYNC_IN_COMPOSE: eq_d_armed = 1; eq_d_ms = st->a; break;
  case EQ_LEVEL: if (ref) sr_pgs_set_level((unsigned)st->a); else ub_pgs_set_level((unsigned)st->a); break;
  case EQ_RESTART: eq_mark(EQ_M_SWITCH); CHECK((ref ? sr_pgs_start_ms(sc->file, 1, 255, 0) : ub_pgs_start_ms(sc->file, 255, 0)) == 0); break;
  case EQ_OUTPUT: sim_vs_period = 1000.0 / st->hz; sim_vs_phase = (double)sim_ms + st->phase; break;
  case EQ_LATE: eq_late_set = (long)st->a; eq_late_media = (int64_t)(eq_pts(st->a) / 90u) + st->b; break;
  case EQ_XERR: eq_xerr_armed = 1; break;
  default: CHECK(0);
  }
  out->screen[i] = eq_screen_hash(1469598103934665603ull ^ (uint64_t)mapped);
  out->shash = eq_screen_hash(out->shash ^ (uint64_t)mapped);
  {   /* the commits of this step (a new session's ring starts again) */
   uint32_t g = ref ? sr_pgs_sess.gen : ub_pgs_src.session;
   unsigned k;
   n = ref ? sr_pgs_sess.ncommits : ub_pgs_src.ncommits;
   if (g != gen) { gen = g; seen = 0; }
   CHECK(n >= seen && n - seen <= 64);
   for (k = seen; k < n && out->ncommits < EQ_COMMITS; k++) {
    struct eq_commit *e = &out->c[out->ncommits++];
    if (ref) { const struct sr_pgs_commit *c = &sr_pgs_sess.commits[k & 63u]; *e = (struct eq_commit){c->set, c->pts, c->due, c->flush, c->done, c->target, c->plan}; }
    else { const struct ub_pgs_commit *c = &ub_pgs_src.commits[k & 63u]; *e = (struct eq_commit){c->set, c->pts, c->due, c->flush, c->done, c->target, c->plan}; }
    if (e->target) out->aimed++;
    out->off[out->ncommits - 1] = (uint8_t)!display;
   }
   seen = n;
  }
 }
 CHECK(!eq_d_armed && eq_late_set < 0 && !eq_xerr_armed);   /* the D change, the late decode and the X error happened */
 out->xhash_run = xt_hash; out->xcalls_run = xt_calls;
 if (ref) sr_pgs_stop("reference"); else ub_pgs_stop("reference");
 if (pres) pres_settle(); else CHECK(w_service() == -1);   /* the session's memory released */
 out->xhash = xt_hash; out->xcalls = xt_calls;
 if (xt_file) { fclose(xt_file); xt_file = 0; }
 on_ref = 0; pp_ctl = 0; sim_coarse = 0; ub_pgs_decode_hook = 0;
 eq_cur = 0; xt_rec = 0;
 CHECK(out->xcalls_run <= EQ_XT);
}
/* EQ_A_ESTIMATE's bound on how far a commit not aimed at a vsync may move (see EQ_A_ESTIMATE): the
 * presenter's flush is 0 .. sum(W)/4 ms after stage 1's, plus 2 ms for the integer steps, where W are
 * the decode waits stage 1 counted into its commits' cost in that run (eq_compose). */
#define EQ_EST_ROUND_MS 2
static int64_t eq_est_bound(const struct eq_run *ref) { return (int64_t)((ref->late_wait + 3u) / 4u) + EQ_EST_ROUND_MS; }
struct eq_moved { int64_t pf, rf; };   /* a moved commit's flush: the presenter's, stage 1's */
/* One stretch where the two X traces differ: [p0, p1) of the presenter's calls, [r0, r1) of stage 1's. */
struct eq_hunk { unsigned p0, p1, r0, r1; };
static int eq_x_same(const struct eq_x *p, const struct eq_x *q) { return p->op == q->op && p->t == q->t && p->a == q->a && p->b == q->b; }
static uint16_t eq_lcs[EQ_XT + 1][EQ_XT + 1];
/* The stretches where the traces to the stop differ, after aligning them on their longest common
 * subsequence of equal calls. */
static unsigned eq_hunks(const struct eq_run *p, const struct eq_run *r, struct eq_hunk *h, unsigned max) {
 unsigned n = p->xcalls_run, m = r->xcalls_run, i, j, k = 0;
 for (i = n + 1; i-- > 0;)
  for (j = m + 1; j-- > 0;)
   eq_lcs[i][j] = (uint16_t)(i == n || j == m ? 0 : eq_x_same(&p->x[i], &r->x[j]) ? eq_lcs[i + 1][j + 1] + 1
                             : eq_lcs[i + 1][j] > eq_lcs[i][j + 1] ? eq_lcs[i + 1][j] : eq_lcs[i][j + 1]);
 i = j = 0;
 while (i < n || j < m) {
  if (i < n && j < m && eq_x_same(&p->x[i], &r->x[j])) { i++; j++; continue; }   /* an equal pair is always on a longest alignment */
  CHECK(k < max);
  h[k] = (struct eq_hunk){i, i, j, j};
  while ((i < n || j < m) && !(i < n && j < m && eq_x_same(&p->x[i], &r->x[j]))) {
   if (j < m && (i == n || eq_lcs[i][j + 1] >= eq_lcs[i + 1][j])) j++; else i++;
  }
  h[k].p1 = i; h[k].r1 = j; k++;
 }
 return k;
}
/* the calls of one side of a stretch: counts by kind (5 update, 7 unmap, 9 XSync, 10 XFlush; any other
 * kind is counted in other) */
struct eq_ops { unsigned update, unmap, sync, flush, other; };
static struct eq_ops eq_ops_of(const struct eq_x *x, unsigned from, unsigned to) {
 struct eq_ops o = {0, 0, 0, 0, 0};
 for (; from < to; from++)
  switch (x[from].op) { case 5: o.update++; break; case 7: o.unmap++; break; case 9: o.sync++; break; case 10: o.flush++; break; default: o.other++; }
 return o;
}
/* the updates (their areas) of both sides of a stretch are the same, in the same order */
static int eq_same_updates(const struct eq_run *p, const struct eq_run *r, const struct eq_hunk *h) {
 unsigned i = h->p0, j = h->r0;
 for (;;) {
  while (i < h->p1 && p->x[i].op != 5) i++;
  while (j < h->r1 && r->x[j].op != 5) j++;
  if (i == h->p1 || j == h->r1) return i == h->p1 && j == h->r1;
  if (p->x[i].a != r->x[j].a || p->x[i].b != r->x[j].b) return 0;
  i++; j++;
 }
}
/* EQ_A_ESTIMATE: the stretch is moved commits one after another: each the same calls (updates, at most
 * one XFlush, then the XSync at the commit's flush) on both sides, all moved by that commit's delta.
 * Marks the commits it used in used[]. */
static int eq_x_moved(const struct eq_run *p, const struct eq_run *r, const struct eq_hunk *h, const struct eq_moved *mv, unsigned nmv, unsigned *used) {
 unsigned n = h->p1 - h->p0, k0 = 0, k, i, q, took[EQ_COMMITS], nt = 0;
 if (!n || n != h->r1 - h->r0) return 0;
 for (k = 0; k < n; k++) {
  const struct eq_x *a = &p->x[h->p0 + k], *b = &r->x[h->r0 + k];
  unsigned flushes = 0;
  if (a->op != 9) continue;
  for (q = 0; q < nmv; q++) if (!used[q] && (int64_t)a->t == mv[q].pf && (int64_t)b->t == mv[q].rf) break;   /* this commit's XSync */
  if (q == nmv) return 0;
  for (i = k0; i <= k; i++) {
   const struct eq_x *c = &p->x[h->p0 + i], *d = &r->x[h->r0 + i];
   if (c->op != d->op || c->a != d->a || c->b != d->b || (int64_t)c->t - (int64_t)d->t != mv[q].pf - mv[q].rf) return 0;
   if ((c->op != 5 && c->op != 9 && c->op != 10) || (c->op == 9 && i != k) || (c->op == 10 && ++flushes > 1)) return 0;
  }
  used[q] = 1; took[nt++] = q; k0 = k + 1;
 }
 if (k0 == n) return 1;
 for (i = 0; i < nt; i++) used[took[i]] = 0;
 return 0;
}
/* the presenter's updates in [from, to) all send the area of the last update before `at` (the failed
 * submission's), and there is one */
static int eq_resends(const struct eq_run *p, unsigned at, unsigned from, unsigned to) {
 unsigned i = at, n = 0;
 while (i > 0 && p->x[i - 1].op != 5) i--;
 if (!i) return 0;
 for (; from < to; from++) if (p->x[from].op == 5) { if (p->x[from].a != p->x[i - 1].a || p->x[from].b != p->x[i - 1].b) return 0; n++; }
 return n > 0;
}
/* a stretch that a mark's allowance names (see the allowances above); at: the mark in the presenter's trace */
static int eq_x_marked(unsigned kind, unsigned at, const struct eq_run *p, const struct eq_run *r, const struct eq_hunk *h) {
 struct eq_ops a = eq_ops_of(p->x, h->p0, h->p1), b = eq_ops_of(r->x, h->r0, h->r1);
 if (a.other || b.other) return 0;
 if (kind == EQ_M_RETRY_X) return !a.unmap && a.sync == 1 && a.flush == 1 && h->r0 == h->r1 && eq_resends(p, at, h->p0, h->p1);
 if (!eq_same_updates(p, r, h)) return 0;
 switch (kind) {
 case EQ_M_HIDE: return a.unmap == 1 && a.sync == 1 && !a.flush && b.unmap == 1 && b.sync == 2 && b.flush <= 1;
 case EQ_M_RETRY_D: return !a.unmap && !b.unmap && a.sync == 1 && b.sync == 1 && a.flush == 1 && b.flush <= 1;
 case EQ_M_SWITCH: return !a.unmap && !b.unmap && a.sync <= 1 && a.flush == 1 && b.sync <= 1 && b.flush <= 1;
 }
 return 0;
}
static unsigned eq_allows(unsigned kind) {
 return kind == EQ_M_HIDE ? EQ_A_HIDE : kind == EQ_M_SWITCH ? EQ_A_SWITCH : EQ_A_RETRY;
}
/* Every stretch where the traces differ, explained by an allowance of the scenario: a moved commit's
 * (EQ_A_ESTIMATE), or the first stretch after a mark whose allowance applies, which only that mark may
 * explain. Prints and fails on the first one left. Returns the stretches explained. */
static unsigned eq_x_explain(const struct eq_scen *sc, const struct eq_run *p, const struct eq_run *r, const struct eq_moved *mv, unsigned nmv) {
 static struct eq_hunk h[64];
 unsigned nh = eq_hunks(p, r, h, 64), k, q, used_mv[EQ_COMMITS] = {0}, used_m[EQ_MARKS] = {0};
 CHECK(p->nmarks == r->nmarks);
 for (q = 0; q < p->nmarks; q++) CHECK(p->m[q].kind == r->m[q].kind);
 for (k = 0; k < nh; k++) {
  int ok = 0;
  if (sc->allow & EQ_A_ESTIMATE)
   ok = eq_x_moved(p, r, &h[k], mv, nmv, used_mv);
  for (q = 0; q < p->nmarks && !ok; q++) {
   unsigned first = 0;
   if (used_m[q] || !(sc->allow & eq_allows(p->m[q].kind))) continue;
   while (first < nh && (h[first].p0 < p->m[q].at || h[first].r0 < r->m[q].at)) first++;   /* the first stretch at or after it */
   if (first == k && eq_x_marked(p->m[q].kind, p->m[q].at, p, r, &h[k])) used_m[q] = ok = 1;
  }
  if (!ok) {
   unsigned i;
   printf("pr18b: %s: X calls differ where no allowance applies: presenter calls %u-%u, stage 1 calls %u-%u\n", sc->name, h[k].p0, h[k].p1, h[k].r0, h[k].r1);
   for (i = h[k].p0; i < h[k].p1; i++) printf("pr18b:   presenter %llu at %llu %llx %llx\n", (unsigned long long)p->x[i].op, (unsigned long long)p->x[i].t, (unsigned long long)p->x[i].a, (unsigned long long)p->x[i].b);
   for (i = h[k].r0; i < h[k].r1; i++) printf("pr18b:   stage 1   %llu at %llu %llx %llx\n", (unsigned long long)r->x[i].op, (unsigned long long)r->x[i].t, (unsigned long long)r->x[i].a, (unsigned long long)r->x[i].b);
   CHECK(0);
  }
 }
 return nh;
}
/* PR18b: the cutover's scheduler comparison. Every scenario above runs on the one
 * presenter with the PGS source and its decode thread (EQ_PRES) and on stage 1 frozen (EQ_REF), from the
 * same start on the same fake platform and simulated player: late decode, seek catch-up (a seek just before
 * a set: stage 1 chooses by the media time its commit will land at), Off and On, a palette-only and an empty
 * set, a refused (a new D while composing) and a failed (an X error) submission, a new D, a text level, a
 * restart, precision 0, the output rates, server stalls and unpaced title starts. Required: the same timed
 * commits in the same order with the same set, PTS, due, flush, done, aimed vsync and planned send (a
 * commit EQ_A_ESTIMATE moves within its bound); the same buffer and mapping after every step; and the same
 * X11/Xdx/UCDD calls at the same simulated times up to the final stop, except the stretches the
 * scenario's allowances name (EQ_A_*, above). */
static void pr18b_equivalence(void) {
 static struct eq_run a, b;
 static struct eq_moved mv[EQ_COMMITS];
 unsigned i, k, j, commits = 0, aimed = 0, off = 0, traced = 0, calls = 0, moved = 0, allowed = 0, hunks = 0, matched = 0;
 int64_t most = 0, bound_max = 0;
 for (i = 0; i < sizeof eq_scens / sizeof eq_scens[0]; i++) {
  const struct eq_scen *sc = &eq_scens[i];
  int same = 1;
  unsigned nmv = 0;
  eq_run(sc, EQ_PRES, &a);
  eq_run(sc, EQ_REF, &b);
  for (k = 0; k < a.ncommits; k++) CHECK(!a.off[k]);              /* nothing committed while hidden */
  for (k = j = 0; k < b.ncommits; k++) {
   if (b.off[k]) { CHECK(b.c[k].flush == b.c[k].done); off++; continue; }   /* stage 1's commit of nothing while Off */
   if (j < a.ncommits && (sc->allow & EQ_A_ESTIMATE) && !b.c[k].target && !a.c[j].target && a.c[j].set == b.c[k].set &&
       a.c[j].pts == b.c[k].pts && a.c[j].due == b.c[k].due && !a.c[j].plan && !b.c[k].plan) {
    int64_t df = a.c[j].flush - b.c[k].flush, dd = a.c[j].done - b.c[k].done, bound = eq_est_bound(&b);
    int64_t vs = sc->hz > 0 ? (int64_t)(1000.0 / sc->hz) + 1 : 0;   /* done: the same XSync after the flush */
    if (df < -EQ_EST_ROUND_MS || df > bound || dd - df < -vs || dd - df > vs) {
     same = 0;
     printf("pr18b: %s: commit %u/%u (set %u) not aimed moved beyond EQ_A_ESTIMATE's bound: flush %+lld ms, done %+lld ms, bound -%d..%+lld ms "
            "(stage 1 waited %llu ms for late decodes)\n", sc->name, j, k, b.c[k].set, (long long)df, (long long)dd, EQ_EST_ROUND_MS, (long long)bound,
            (unsigned long long)b.late_wait);
    }
    if (df) {   /* the bound's model: no commit aimed at a vsync before it in the run (stage 1 learns from those too) */
     unsigned e;
     for (e = 0; e < k; e++) if (b.c[e].target) { same = 0; printf("pr18b: %s: commit %u moved after an aimed commit: outside EQ_A_ESTIMATE's model\n", sc->name, k); break; }
     mv[nmv++] = (struct eq_moved){a.c[j].flush, b.c[k].flush}; moved++;
    }
    if (df > most) most = df;
    if (bound > bound_max) bound_max = bound;
    j++; continue;
   }
   if (j >= a.ncommits || memcmp(&a.c[j], &b.c[k], sizeof a.c[j])) {
    same = 0;
    printf("pr18b: %s: commit %u/%u differs: set %u/%u pts %u/%u due %lld/%lld flush %lld/%lld done %lld/%lld target %lld/%lld plan %lld/%lld\n",
           sc->name, j, k, a.c[j].set, b.c[k].set, a.c[j].pts, b.c[k].pts, (long long)a.c[j].due, (long long)b.c[k].due, (long long)a.c[j].flush,
           (long long)b.c[k].flush, (long long)a.c[j].done, (long long)b.c[k].done, (long long)a.c[j].target, (long long)b.c[k].target,
           (long long)a.c[j].plan, (long long)b.c[k].plan);
   }
   j++;
  }
  if (j != a.ncommits || memcmp(a.screen, b.screen, sizeof a.screen))
   printf("pr18b: %s: presenter %u commits, stage 1 %u (%u while Off); buffer after every step %s\n", sc->name,
          a.ncommits, b.ncommits, b.ncommits - j, memcmp(a.screen, b.screen, sizeof a.screen) ? "differs" : "same");
  CHECK(same && j == a.ncommits && (a.ncommits > 0 || sc->coarse));
  CHECK(!memcmp(a.screen, b.screen, sizeof a.screen));
  {   /* the X calls to the stop: equal, or a difference an allowance of the scenario names */
   unsigned nh = eq_x_explain(sc, &a, &b, mv, nmv);
   if (!sc->allow) { CHECK(!nh && a.xhash_run == b.xhash_run && a.xcalls_run == b.xcalls_run); traced++; calls += a.xcalls_run; }
   else { allowed++; hunks += nh; matched += eq_lcs[0][0]; }
  }
  commits += a.ncommits; aimed += a.aimed;
 }
 CHECK(off > 0 && aimed > commits / 2 && moved > 0 && hunks > 0);
 sim_vs_period = 0; sim_frame_ms = 0; sim_sample_jitter = 0; sim_sample_age = 0; sim_read_end = 0; sim_unpaced = 0;
 sim_spike_ms = 0; sim_spike_every = 0; sim_compose_ms = 0; sim_moc_code = 0; ub_obs_reset(moc_get);
 ub_pgs_compose_hook = 0; sr_pgs_compose_hook = 0;
 ub_vsg_reset(); memset(&ub_pgs_lead, 0, sizeof ub_pgs_lead);
 sim_on = 0; ub_pgs_now_hook = 0; ub_pgs_sleep_hook = 0; sr_pgs_now_hook = 0; sr_pgs_sleep_hook = 0;
 printf("pgs timing pr18b: %u scenarios through the one presenter and the PGS source against stage 1 frozen: %u timed commits the same "
        "(%u aimed at a vsync; %u of stage 1's while Off sent nothing; %u not aimed identical but for flush and done, moved by their own "
        "estimate at most %lld ms, within EQ_A_ESTIMATE's bound of %lld ms), the buffer after every step identical, the X calls to the stop "
        "identical in the %u scenarios without an allowance (%u calls) and in the %u with one apart from %u stretches each named by an "
        "allowance (%u calls equal)\n",
        (unsigned)(sizeof eq_scens / sizeof eq_scens[0]), commits, aimed, off, moved, (long long)most, (long long)bound_max, traced, calls,
        allowed, hunks, matched);
}
/* PR16: the PGS frame slots. Gated, deterministic schedules on the simulated player
 * (the decode thread and the presenter stepped inline, the test the cutover's controller):
 *   - the 2-slot class the contract closed: the decode thread finishes a BUSY slot of session k just before
 *     (inside its publication) and just after k is retired, on a switch (a restart in place, a new
 *     binding) and on an END (back to P_IDLE). A slot of a retired session never becomes READY after the
 *     retirement (the publication is checked under the engine's lock), the presenter's release() frees
 *     what it holds of k, and afterwards both slots are FREE or hold k + 1;
 *   - two-slot progress while hidden: one SHOWN and one READY when Off comes; while hidden the clock passes
 *     both (they are retired), the set current then is decoded into a free slot, and On shows it at once. */
static int pgs_slots_only(uint32_t session) {   /* every slot FREE, or of that session */
 unsigned i;
 for (i = 0; i < UB_PGS_SLOTS; i++) {
  uint32_t st = ub_pgs_slot_state(&ub_pgs_prod.slot[i]);
  if (st != UB_TS_FREE && ub_pgs_prod.slot[i].session != session) return 0;
 }
 return 1;
}
static int pgs_slot_holds(uint32_t state, long set) {
 unsigned i;
 for (i = 0; i < UB_PGS_SLOTS; i++)
  if (ub_pgs_slot_state(&ub_pgs_prod.slot[i]) == state && ub_pgs_prod.slot[i].session == ub_pgs_ctl.gen && ub_pgs_prod.slot[i].set == set) return 1;
 return 0;
}
static uint32_t pgs_gen(void) { uint32_t g; pthread_mutex_lock(&ub_pgs_ctl.lock); g = ub_pgs_ctl.gen; pthread_mutex_unlock(&ub_pgs_ctl.lock); return g; }
static int pr16_busy = -1, pr16_mode, pr16_seen;   /* the slot inside its publication; what happens there */
static uint32_t pr16_retired;
static void pr16_after(void) {                  /* the step that published it: FREE, not READY */
 if (pr16_busy < 0 || pr16_seen) return;
 CHECK(ub_pgs_slot_state(&ub_pgs_prod.slot[pr16_busy]) == UB_TS_FREE);
 pr16_seen = 1;
}
static void pr16_in_publication(void) {
 unsigned i;
 if (pr16_mode == 0) return;
 for (i = 0; i < UB_PGS_SLOTS; i++) if (ub_pgs_slot_state(&ub_pgs_prod.slot[i]) == UB_TS_BUSY) pr16_busy = (int)i;
 pr16_retired = pgs_gen();
 if (pr16_mode == 1) CHECK(ub_pgs_start_ms(EQ_SUP, 255, 0) == 0);   /* a restart in place: k retired */
 else ub_pgs_stop("PR16: inside a publication");                      /* the END */
 pr16_mode = 0;
}
static void pr16_begin(void) {
 sim_on = 1; if (sim_ms < 40000000) sim_ms = 40000000;
 ub_pgs_now_hook = sim_now; ub_pgs_sleep_hook = sim_sleep;
 sim_vs_period = 1000.0 / 23.976; sim_vs_phase = (double)sim_ms + 3.7; sim_proc_seed = 1; sim_syncs = 0;
 ub_vsg_reset();
 pres_begin();
 CHECK(ub_pgs_start_ms(EQ_SUP, 255, 0) == 0);
}
static void pr16_end(void) {
 ub_pgs_stop("PR16"); pres_settle();
 CHECK(ub_pgs_slot_state(&ub_pgs_prod.slot[0]) == UB_TS_FREE && ub_pgs_slot_state(&ub_pgs_prod.slot[1]) == UB_TS_FREE);
 pp_ctl = 0; ub_pgs_publish_hook = 0;
 sim_vs_period = 0; sim_on = 0; ub_pgs_now_hook = 0; ub_pgs_sleep_hook = 0;
}
static void pr16_slots(void) {
 uint32_t k;
 int round;
 for (round = 0; round < 4; round++) {          /* inside the publication / just after it; a switch / an END */
  int end = round >= 2, after = round & 1;
  pr16_begin();
  sim_play(0, 1500, 1);                          /* set 0 (1 s) on screen, set 1 decoded ahead */
  k = pgs_gen();
  CHECK(pgs_slot_holds(UB_TS_SHOWN, 0) && pgs_slot_holds(UB_TS_READY, 1));
  if (!after) {
   pr16_busy = -1; pr16_seen = 0; pr16_mode = end ? 2 : 1; ub_pgs_publish_hook = pr16_in_publication; pp_after_produce = pr16_after;
   sim_play(1500, 3500, 1);                      /* set 1 shown at 3 s: the decode thread makes set 2, and k goes inside */
   CHECK(!pr16_mode && pr16_busy >= 0 && pr16_retired == k && pr16_seen);   /* the slot finished for k went FREE, never READY */
   pp_after_produce = 0;
  } else {
   sim_play(1500, 3500, 1);                      /* set 2 published READY for k */
   CHECK(pgs_slot_holds(UB_TS_READY, 2));
   if (end) ub_pgs_stop("PR16: just after a publication"); else CHECK(ub_pgs_start_ms(EQ_SUP, 255, 0) == 0);
  }
  if (end) {                                     /* the END: P_IDLE, both slots FREE */
   pres_settle();
   CHECK(pres_health().state == UB_P_IDLE && pgs_slots_only(0) && !ub_pgs_src.session);
   CHECK(ub_pgs_slot_state(&ub_pgs_prod.slot[0]) == UB_TS_FREE && ub_pgs_slot_state(&ub_pgs_prod.slot[1]) == UB_TS_FREE);
   CHECK(!ub_pgs_prod.slot[0].pixels && !ub_pgs_prod.slot[1].pixels);   /* the session's frame memory back */
  } else {                                       /* the switch: k released, k + 1 bound, only its slots */
   (void)pres_service();
   CHECK(pgs_slots_only(k + 1) && ub_pgs_src.session == k + 1 && pres_health().state == UB_P_ACTIVE);
   sim_play(0, 1200, 1);                         /* the restarted session shows its own first set */
   CHECK(pgs_slots_only(k + 1) && pgs_slot_holds(UB_TS_SHOWN, 0) && screen_is(&sup1080, 108000, 255, 1));
  }
  ub_pgs_publish_hook = 0;
  pr16_end();
 }
 /* two-slot progress while hidden */
 pr16_begin();
 sim_play(0, 1500, 1);
 CHECK(pgs_slot_holds(UB_TS_SHOWN, 0) && pgs_slot_holds(UB_TS_READY, 1));
 pp_display = 0; (void)pres_service();    /* Off: hidden, the shown set back to READY */
 CHECK(pres_health().vis == UB_PV_VIEWER_HIDDEN && !mapped && screen_blank() && pgs_slot_holds(UB_TS_READY, 0) && pgs_slot_holds(UB_TS_READY, 1));
 sim_play(1500, 5500, 1);                        /* sets 1 (3 s, a clear) and 2 (5 s) pass while hidden */
 CHECK(!pgs_slot_holds(UB_TS_READY, 0) && !pgs_slot_holds(UB_TS_READY, 1) && pgs_slot_holds(UB_TS_READY, 2) && !mapped);
 {
  uint64_t t0 = sim_ms;
  pp_display = 1; (void)pres_service();   /* On: the set of now, on the first sample read after it */
  sim_play(5500, 5501, 1);
  CHECK(pgs_slot_holds(UB_TS_SHOWN, 2) && mapped && pres_health().vis == UB_PV_SHOWING && screen_is(&sup1080, 495000, 255, 1));
  CHECK(sim_ms - t0 < 150);                      /* the lane's first sample, then one commit (its map inside) */
 }
 pr16_end();
 printf("pgs timing pr16: a slot finished inside and just after the retirement of its session, on a switch and on an END, never READY after it; both slots FREE or the new session's after each; while hidden the shown and the ahead set retired as the clock passed them, the current set decoded and shown at once at On\n");
}

/* PR16 with real threads (as PR15 for TEXT): the decode thread (ub_pgs_producer) and the
 * presenter (present.c's thread) run on their own, this thread feeds the clock in real time and is the
 * controller: PR16_CYCLES cycles of a session started and bound, shown around its first set, stopped and
 * ended (the END confirmed through the waiter) while sets may be decoded or committed. After every END
 * nothing of the retired session is READY or SHOWN, and both slots come back FREE; ASan
 * (subtitle_pgs_asan_test) sees no use of slot memory after the decode thread freed it, ThreadSanitizer
 * (subtitle_pgs_tsan_test) no data race between the decode thread, the presenter and the controller.
 * Bounded real time; runs last (the threads stay). Whether a cycle's 20-60 ms window holds a commit depends
 * on the host's load; only the first cycle is held until one lands, so at least one set is shown. */
static uint64_t real_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u; }
static void real_sleep(unsigned ms) { usleep(ms * 1000u); }
static void pr16_threads(void) {
 pthread_t prod;
 unsigned cycle, shown = 0;
 uint32_t play = 1000, bind = 0;
 sim_on = 0; sim_vs_period = 0;
 ub_pgs_now_hook = real_ms; ub_pgs_sleep_hook = real_sleep;
 pres_begin();
 ub_pgs_src_wake_presenter = ub_pres_wake;
 ub_pres_test_inline(0); ub_pres_test_started(0);   /* the presenter's own thread from here on */
 CHECK(!ub_pres_start());
 CHECK(!pthread_create(&prod, 0, ub_pgs_producer, 0));
 pthread_detach(prod);
 for (cycle = 0; cycle < PR16_CYCLES; cycle++) {
  struct ub_pres_source src = {sizeof src, UB_SRC_PGS, &ub_pgs_source_ops, 0, 0, UB_PGS_PREMAP_MS, UB_PGS_UNMAP_IDLE_MS, 0};
  uint64_t t0, until, media0 = 900 + (uint64_t)(cycle * 37u % 300u);
  uint32_t seq, k;
  int i, ok;
  CHECK(ub_pgs_start_ms(EQ_SUP, 255, 0) == 0);
  k = pgs_gen(); src.session = k;
  play++;
  CHECK(ub_pres_attach(play, ++bind, &src) && ub_pres_visible(play, 1));
  t0 = real_ms(); until = t0 + 20 + cycle % 41;
  /* samples every 4 ms while it plays; the first cycle plays on until a set is committed (5 s at most: a
   * hang), so "shown" never rests on the presenter beating a 20-60 ms window on a loaded host */
  while (real_ms() < until || (!cycle && !pres_health().commits && real_ms() < t0 + 5000)) {
   ub_pgs_clock((media0 + (real_ms() - t0)) * 45u, real_ms(), 1);
   ub_pres_wake();                               /* as the host will on every PGS sample until 5c */
   usleep(4000);
  }
  shown += pres_health().commits > 0;
  ub_pgs_stop("PR16 threads");                  /* the engine stops, then the END */
  seq = ub_pres_end(play);
  CHECK(!ub_pres_wait(seq, 5000));
  {   /* nothing of the retired session READY or SHOWN after its END (the presenter is idle: no slot moves) */
   unsigned j;
   for (j = 0; j < UB_PGS_SLOTS; j++) {
    uint32_t st = ub_pgs_slot_state(&ub_pgs_prod.slot[j]);
    CHECK(!((st == UB_TS_READY || st == UB_TS_SHOWN) && !ub_ts_older(k, ub_pgs_prod.slot[j].session)));
   }
  }
  for (i = 0; i < 5000; i++) {                   /* a decode under way ends FREE */
   ok = ub_pgs_slot_state(&ub_pgs_prod.slot[0]) == UB_TS_FREE && ub_pgs_slot_state(&ub_pgs_prod.slot[1]) == UB_TS_FREE;
   if (ok) break;
   usleep(1000);
  }
  CHECK(ok);
 }
 CHECK(shown > 0 && !pres_health().fault_seq);
 printf("pgs timing pr16 threads: %u starts, shows and ENDs with the decode thread and the presenter on their own threads: every END confirmed, nothing of a retired session READY or SHOWN, both slots FREE after each\n", (unsigned)PR16_CYCLES);
}
static void device_log_replay(void) {
 const char *list = getenv("UB820_PGS_DEVICE_LOGS");
 char *copy = list ? strdup(list) : 0, *tok, *save = 0;
 unsigned logs = 0;
 sim_on = 1; ub_pgs_now_hook = sim_now;
 for (tok = copy ? strtok_r(copy, ":", &save) : 0; tok; tok = strtok_r(0, ":", &save)) {
  const char *name = strrchr(tok, '/') ? strrchr(tok, '/') + 1 : tok;
  struct replay r, p;
  int moc;
  if (replay_log(tok, 0, &r)) { printf("pgs vsync replay: %s absent, skipped\n", tok); continue; }
  CHECK(r.n >= 30 && ub_vsg.locked && r.locked_at && r.locked_at <= 8);
  printf("pgs vsync replay %s: %u commits (%u vsync-aimed on the TV, %u off-grid probe completions put back), %d.%03d Hz grid locked at commit %u\n",
         name, r.n, r.aimed, r.junk, (int)ub_vsg.rate, (int)((ub_vsg.rate - (int)ub_vsg.rate) * 1000 + 0.5), r.locked_at);
  if (r.plan >= 25) {             /* most sets sent on the earlier one-frame plan */
   CHECK(!(ub_pgs_vs_half() & 1) && r.now_on * 100 >= r.plan * 95);
   printf("pgs vsync replay %s: lead %d frame(s)%s; of %u sets sent on the earlier plan %u landed on the aimed vsync on the TV, %u would with the learnt lead\n",
          name, ub_pgs_vs_half() / 2, r.learnt_at ? " (learnt from the first sets)" : " (unchanged)", r.plan, r.tv_on, r.now_on);
   if (r.learnt_at) printf("pgs vsync replay %s: lead changed after commit %u\n", name, r.learnt_at);
  }
  /* the same with the firmware's rate, for a log on one output rate */
  moc = r.first_rate == 23.976 ? 3 : r.first_rate == 24.0 ? 4 : r.first_rate == 50.0 ? 1 : r.first_rate >= 59.9 ? 2 : 0;
  if (moc && r.first_rate == ub_vsg.rate) {
   CHECK(!replay_log(tok, moc, &p) && ub_vsg.locked && ub_vsg.rate == r.first_rate && p.locked_at && p.locked_at <= 6);
   printf("pgs vsync replay %s with firmware FrameRate %d: locked at commit %u\n", name, moc, p.locked_at);
  }
  logs++;
 }
 free(copy);
 if (!logs) printf("pgs vsync replay skipped (set UB820_PGS_DEVICE_LOGS)\n");
 ub_vsg_reset();
 sim_moc_code = 0; ub_obs_reset(moc_get);
 sim_on = 0; ub_pgs_now_hook = 0;
}

/* the outcome of a line question's receipt (0: none yet) */
static uint32_t line_receipt(uint32_t id) { const struct ub_sub_receipt *r = ub_receipt_find(&bd.state, id); return r ? r->outcome : 0; }
/* PR20: the output-profile observer. FrameRate given up after UB_OBS_RATE_GIVE_UP failures;
 * HdrInfo kept through UB_OBS_HDR_FAILS - 1 failures, then unknown with a 30 s back-off and never given up; an
 * unrecognised HdrInfo value is not valid (rendered as SDR); a reader ages the rate out itself; a reader
 * meeting a write in progress keeps what it had. Deterministic: simulated ms, no thread. */
static int sim_hdr;          /* HdrInfo as the fake firmware answers (-1: no answer) */
static unsigned hdr_queries;
static int moc_get_hdr(void *pairs, int count) {
 struct { uint16_t key; int16_t value; } *p = pairs;
 int i, rc = 0;
 for (i = 0; i < count; i++) {
  if (p[i].key == 0x104) { hdr_queries++; if (sim_hdr < 0) rc = -1; else p[i].value = (int16_t)sim_hdr; }
  else if (p[i].key == 0x9b) { moc_queries++; if (sim_moc_code) p[i].value = (int16_t)sim_moc_code; else rc = -1; }
  else if (p[i].key == 0x9a) p[i].value = 7;
 }
 return rc;
}
static void observer_test(void) {
 struct ub_output_snap o;
 uint64_t t = 7000000;
 unsigned i, q;
 const struct ub_pgs_platform *pf0 = ub_pgs_pf;
 sim_on = 1; sim_ms = t; ub_pgs_now_hook = sim_now; ub_pgs_pf = &fake_platform;
 ub_obs_reset(moc_get_hdr);
 CHECK(ub_obs_read(&o) == -1);                                  /* nothing published yet */
 /* FrameRate: answered, then aged out by the reader, then given up after 5 failures */
 sim_moc_code = 3; (void)ub_obs_step(t, 1, 0);
 CHECK(!ub_obs_read(&o) && o.rate_valid && o.rate_code == 3 && ub_pgs_moc_now() == 3);
 sim_ms = t + UB_PGS_MOC_FRESH_MS + 1; CHECK(ub_pgs_moc_now() == 0); sim_ms = t;   /* a stopped observer leaves no stale prior */
 (void)ub_obs_step(t + 100, 1, 0); CHECK(ub_obs.rate_next == t + UB_OBS_RATE_PERIOD_MS);   /* its own cadence */
 sim_moc_code = 0; q = moc_queries;
 for (i = 0; i < 20; i++) (void)ub_obs_step(t + (i + 1) * UB_OBS_RATE_PERIOD_MS, 1, 0);
 CHECK(moc_queries - q == UB_OBS_RATE_GIVE_UP && ub_obs.rate_off);
 /* HdrInfo 0 (mocserver's "invalid") first: no profile, unknown; then SDR, then HDR10; 4 failures keep HDR10,
  * the 5th makes it unknown and backs off 30 s */
 t += 100000; sim_hdr = 0; (void)ub_obs_step(t, 0, 1);
 CHECK(!ub_obs_read(&o) && !o.hdr_valid);
 t += UB_OBS_HDR_PERIOD_MS; sim_hdr = 1; (void)ub_obs_step(t, 0, 1);
 CHECK(!ub_obs_read(&o) && o.hdr_valid && o.hdr_profile == UB_PROFILE_SDR);
 sim_hdr = 2; t += UB_OBS_HDR_PERIOD_MS; (void)ub_obs_step(t, 0, 1);
 CHECK(!ub_obs_read(&o) && o.hdr_valid && o.hdr_profile == UB_PROFILE_HDR);
 sim_hdr = -1;
 for (i = 0; i < UB_OBS_HDR_FAILS - 1; i++) { t += UB_OBS_HDR_PERIOD_MS; (void)ub_obs_step(t, 0, 1); }
 CHECK(!ub_obs_read(&o) && o.hdr_valid && o.hdr_profile == UB_PROFILE_HDR);
 t += UB_OBS_HDR_PERIOD_MS; (void)ub_obs_step(t, 0, 1);
 CHECK(!ub_obs_read(&o) && !o.hdr_valid && ub_obs.hdr_next == t + UB_OBS_HDR_BACKOFF_MS);
 q = hdr_queries; (void)ub_obs_step(t + UB_OBS_HDR_BACKOFF_MS - 1, 0, 1); CHECK(hdr_queries == q);
 sim_hdr = 2; (void)ub_obs_step(t + UB_OBS_HDR_BACKOFF_MS, 0, 1);   /* never given up */
 CHECK(hdr_queries == q + 1 && !ub_obs_read(&o) && o.hdr_valid && o.hdr_profile == UB_PROFILE_HDR);
 {   /* 0 between answers is no profile: HDR10 kept, nothing changed (rev), not a failure */
  uint32_t rev = o.rev;
  sim_hdr = -1; t += UB_OBS_HDR_BACKOFF_MS; (void)ub_obs_step(t + UB_OBS_HDR_PERIOD_MS, 0, 1);   /* one failure */
  sim_hdr = 0; (void)ub_obs_step(t + 2 * UB_OBS_HDR_PERIOD_MS, 0, 1);
  CHECK(!ub_obs_read(&o) && o.hdr_valid && o.hdr_profile == UB_PROFILE_HDR && o.rev == rev && !ub_obs.hdr_fails);
  sim_hdr = 2; (void)ub_obs_step(t + 3 * UB_OBS_HDR_PERIOD_MS, 0, 1);
  CHECK(!ub_obs_read(&o) && o.hdr_valid && o.hdr_profile == UB_PROFILE_HDR && o.rev == rev);
 }
 sim_hdr = 13; (void)ub_obs_step(t + UB_OBS_HDR_BACKOFF_MS + UB_OBS_HDR_PERIOD_MS, 0, 1);   /* unrecognised: not valid */
 CHECK(!ub_obs_read(&o) && !o.hdr_valid);
 {   /* every value from a fresh start: mocserver's enum classed as stock apl_dispsrv classes the output (0x195168) */
  static const int want[15] = {-1, UB_PROFILE_SDR, UB_PROFILE_HDR, UB_PROFILE_SDR, UB_PROFILE_HDR, UB_PROFILE_SDR, UB_PROFILE_HDR,
                               UB_PROFILE_HDR, UB_PROFILE_HDR, UB_PROFILE_SDR, UB_PROFILE_DV, UB_PROFILE_HDR, UB_PROFILE_SDR, -1, -1};
  static const int raw[15] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 0x7fff};
  uint64_t tv = t + UB_OBS_HDR_BACKOFF_MS + 2 * UB_OBS_HDR_PERIOD_MS;
  for (i = 0; i < 15; i++) {
   ub_obs_reset(moc_get_hdr); sim_hdr = raw[i]; (void)ub_obs_step(tv, 0, 1);
   CHECK(!ub_obs_read(&o) && (want[i] < 0 ? !o.hdr_valid : o.hdr_valid && o.hdr_profile == (uint32_t)want[i]));
  }
 }
 /* a write in progress (odd sequence): the reader gives up after 3 tries and keeps its copy */
 {
  uint32_t seq = ub_obs_pub.seq;
  struct ub_output_snap keep = o;
  ub_obs_pub.seq = seq | 1u;
  CHECK(ub_obs_read(&o) == -1 && !memcmp(&o, &keep, sizeof o));
  ub_obs_pub.seq = seq;
 }
 sim_moc_code = 0; sim_hdr = 0; ub_obs_reset(moc_get);
 sim_on = 0; ub_pgs_now_hook = 0; ub_pgs_pf = pf0;
 printf("pgs output observer: FrameRate aged by its reader and given up after %u failures; HdrInfo kept through %u failures, then unknown and asked every 30 s, never given up; 0 no profile (unknown at first, then the answer kept); 1-12 as stock apl_dispsrv classes the output (SDR, HDR, DV); 13 and above not valid; a torn read keeps the old copy\n",
        UB_OBS_RATE_GIVE_UP, UB_OBS_HDR_FAILS - 1);
}
/* the decode thread takes
 * set 2 as the set after the one now (no wake owed) and composes it; between its composition and its
 * publication (ub_pgs_publish_hook, after a slow compose) the presenter's planned wake comes, promotes set
 * 2 to the set of now and finds it not READY: it waits for the publication. No clock sample comes after
 * that (until 5c every sample also wakes the presenter, which hid this): the publication itself must wake
 * the presenter, which then lands set 2 on its plan, not after its 1000 ms poll. */
static int s7_block = 1, s7_rc = -1;
static uint64_t s7_at;
static int s7_decode(long set) { return set == 2 && s7_block ? 50 : 0; }
static void s7_publish(void) {
 unsigned i;
 for (i = 0; i < UB_PGS_SLOTS && s7_rc < 0; i++)
  if (ub_pgs_slot_state(&ub_pgs_prod.slot[i]) == UB_TS_BUSY && ub_pgs_prod.slot[i].set == 2) {
   sim_ms = s7_at;                                  /* a slow compose: the presenter's planned wake meanwhile */
   s7_rc = ub_pres_step();                          /* the presenter thread at that wake */
  }
}
static void sol7_publication_test(void) {
 struct ub_sub_state st;
 unsigned k0, w0, i;
 int t = 0;
 sim_on = 1; sim_ms = 7000000; ub_pgs_now_hook = sim_now; ub_pgs_sleep_hook = sim_sleep;
 /* timing_test's simulated server and samples (runs after the timing cases, so it moves none of theirs) */
 sim_vs_period = 0; sim_compose_ms = 0; sim_coarse = 0; sim_sample_ms = 20; sim_sample_jitter = 0; sim_sample_age = 0;
 sim_frame_ms = 0; sim_read_end = 0; sim_spike_every = 0; sim_burst_n = 0; sim_unpaced = 0;
 ub_vsg_reset();
 loaded_value = 1; new_playback();
 bd.state.count = 1; bd.state.items[0].kind = UB_KIND_FILE; snprintf(bd.state.items[0].path, sizeof bd.state.items[0].path, "/mnt/usb/sub/movie.sup");
 s7_block = 1; s7_rc = -1; ub_pgs_decode_hook = s7_decode;
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/movie.sup", &st) == UB_OK);
 sim_play(0, 4900, 1);                              /* set 0 shown at 1 s, cleared by set 1 at 3 s; the last sample */
 k0 = pgs_ncommits();
 CHECK(k0 == 2 && pgs_cur() == 1 && ub_pgs_prod.wish_set == -1 && ub_pgs_prod.wish_next == 2 && ub_pgs_src_slot_of(2) < 0);
 s7_at = sim_t0 + 4990; ub_pgs_publish_hook = s7_publish; s7_block = 0;
 ub_pgs_src_wake_presenter = pp_wake; w0 = pp_wakes;
 (void)pp_produce();                                /* set 2 as the set after: composed, then published */
 ub_pgs_publish_hook = 0; ub_pgs_decode_hook = 0;
 CHECK(s7_rc == (int)UB_PRES_POLL_MAX_MS && ub_pgs_prod.wish_set == 2);   /* promoted while composed: it waited */
 CHECK(pp_wakes != w0);                             /* the publication woke it */
 for (i = 0; i < 50 && !(t = ub_pres_step()); i++);  /* the presenter, woken (no sample since 4.9 s) */
 CHECK(pgs_ncommits() == k0 + 1);
 {
  const struct ub_pgs_commit *c = pgs_commit(k0);
  int64_t late = c->done - c->due;
  CHECK(c->set == 2 && c->due >= (int64_t)sim_t0 + 4999 && c->due <= (int64_t)sim_t0 + 5001 && late <= 42 && late >= -42);
 }
 CHECK(screen_is(&sup1080, 450000, 255, 1));
 CHECK(ub_hook_close() == 0);
 run_worker();
 sim_on = 0; ub_pgs_now_hook = 0; ub_pgs_sleep_hook = 0;
}
/* A clear that came due while the subtitles were
 * hidden is applied before the first frame after they are shown again, for every way back (the viewer's
 * On, the firmware's On after a STOP).
 * With Helper the clock thread asks the clock lane only while subtitles are shown (backend.c subtitle_live,
 * ub_clock_main's `active`); while hidden PGS's estimator gets only the stock Draw hook's whole second
 * (clock_draw), not playing, so it is not extrapolated. A player log (fw 1.82, PGS log lines
 * 148-153): set 126 (pts 335.997 s) and its clear 127 (337.040 s) both came while hidden; On 691 ms after
 * 127 was due, before Draw's second 338: the presenter caught up by 337.000 s, sent 126 for one vsync and
 * then 127 once the lane's first sample came (98 ms later).
 * The replay: a .sup with set 0 at 1.2 s and its clear at 3.3 s (fractions of a second, as on the disc),
 * set 2 at 6.5 s, its clear at 8.7 s; the lane follows the display intent (subtitle_live): it answers 40 ms
 * after it comes back, then every 20 ms; while hidden only Draw's whole second, 5 ms after it begins (none
 * while paused). Any send with pixels of ours between On and set 2's premap is the defect. */
static struct tbuf sup_frac;
static int rs_live, rs_paused, rs_watch, rs_stale;
static int64_t rs_media0, rs_draw_next;
static uint64_t rs_t0, rs_lane_next;
static int64_t rs_media(void) { return rs_paused ? rs_media0 : rs_media0 + (int64_t)(sim_ms - rs_t0); }
static void rs_set(int64_t ms, int paused) { rs_media0 = ms; rs_t0 = sim_ms; rs_paused = paused; rs_draw_next = (ms / 1000 + 1) * 1000; }
static void rs_on_update(void) { if (rs_watch && !screen_blank()) rs_stale++; }
/* the clock thread as on the player: the lane while shown, Draw's whole second while hidden */
static void rs_clock(void) {
 int live = subtitle_live();
 if (live && !rs_live) rs_lane_next = sim_ms + 40;          /* the lane asked again: its first answer */
 rs_live = live;
 if (live && sim_ms >= rs_lane_next) {
  clock_sync(sim_ms); clock_apply((uint64_t)rs_media() * 45u, sim_ms, !rs_paused, 0, sim_ms);
  rs_lane_next = sim_ms + 20;
 }
 if (!rs_paused && rs_media() >= rs_draw_next + 5) {      /* Draw's new second; taken only without the lane */
  if (!live) { clock_sync(sim_ms); clock_apply((uint64_t)rs_draw_next * 45u, sim_ms, 0, 1, sim_ms); }
  rs_draw_next += 1000;
 }
}
static void rs_run(uint64_t ms) {
 uint64_t end = sim_ms + ms;
 while (sim_ms < end) { rs_clock(); obs_tick(); (void)w_service(); sim_ms++; }
}
static unsigned reshow_replay(void) {
 struct tds ds = {0};
 struct ub_sub_state st;
 unsigned n = 0;
 ds.w = 1920; ds.h = 1080; ds.nwin = 1; ds.win[0] = (struct twin){0, 400, 900, 1100, 120};
 ds.pts = 108000; ds.state = PGS_STATE_EPOCH_START; ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 0, .x = 560, .y = 910};
 ds.has_pds = 1; ds.npal = npal; ds.pal = PAL; ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, A, 0};
 t_ds(&sup_frac, &ds);
 ds.pts = 297000; ds.state = 0; ds.ncomp = 0; ds.nobj = 0; ds.has_pds = 0; t_ds(&sup_frac, &ds);
 ds.pts = 585000; ds.state = PGS_STATE_EPOCH_START; ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 1, .x = 600, .y = 900};
 ds.has_pds = 1; ds.nobj = 1; ds.obj[0] = (struct tobj){1, 0, B, 0}; t_ds(&sup_frac, &ds);
 ds.pts = 783000; ds.state = 0; ds.ncomp = 0; ds.nobj = 0; ds.has_pds = 0; t_ds(&sup_frac, &ds);
 add_file("/mnt/usb/sub/frac.sup", sup_frac.p, sup_frac.n);
 sim_on = 1; sim_ms = 11000000; ub_pgs_now_hook = sim_now; ub_pgs_sleep_hook = sim_sleep;
 sim_vs_period = 0; sim_compose_ms = 0; sim_coarse = 0; sim_in_play = 0;
 ub_vsg_reset();
 loaded_value = 1; new_playback();
 bd.state.count = 1; bd.state.items[0].kind = UB_KIND_FILE; snprintf(bd.state.items[0].path, sizeof bd.state.items[0].path, "/mnt/usb/sub/frac.sup");
 rs_set(0, 0); rs_live = 0;
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/frac.sup", &st) == UB_OK && pgs_on());
 if (!own_display_on()) CHECK(req(UB_SUB_ON, 0, &st) == UB_OK);
 CHECK(own_display_on());
 x_update_hook = rs_on_update;
 /* 1: the viewer's Off (OPTIONS) with set 0 up; its clear (3.3 s) comes due while hidden; the viewer's On
  * at 3.991 s, 691 ms after it, before Draw's second 4 */
 rs_run(1500);
 CHECK(mapped && screen_is(&sup_frac, 1500 * 90, 255, 1));
 CHECK(req(UB_SUB_OFF, 0, &st) == UB_OK); rs_run((uint64_t)(3991 - rs_media()));
 CHECK(!mapped && screen_blank() && !subtitle_live());
 rs_watch = 1; rs_stale = 0;
 CHECK(req(UB_SUB_ON, 0, &st) == UB_OK);
 rs_run((uint64_t)(4900 - rs_media()));
 CHECK(rs_stale == 0 && screen_blank());           /* set 0 never sent again: its clear was applied first */
 rs_watch = 0;
 rs_run((uint64_t)(7000 - rs_media()));
 CHECK(mapped && screen_is(&sup_frac, 7000 * 90, 255, 1)); n++;   /* set 2 on time: the clock is the lane's again */
 /* 2: paused inside set 0, the firmware's Off (as at STOP); the position moves while hidden and paused (no
  * Draw, no lane); the firmware's On: the lane's paused sample at 4.0 s comes 40 ms later */
 rs_set(2000, 1); rs_run(200);
 CHECK(mapped && screen_is(&sup_frac, 2000 * 90, 255, 1));
 CHECK(ub_hook_set_display(1) == 0); rs_run(100);
 CHECK(!mapped && screen_blank() && !subtitle_live());
 rs_set(4000, 1); rs_run(300);
 rs_watch = 1; rs_stale = 0;
 CHECK(ub_hook_set_display(0) == 0 && subtitle_live());
 rs_run(400);
 CHECK(rs_stale == 0 && screen_blank()); n++;      /* the paused clock from before Off did not choose set 0 */
 rs_watch = 0;
 rs_set(4000, 0); rs_run(3000);
 CHECK(mapped && screen_is(&sup_frac, 7000 * 90, 255, 1)); n++;
 x_update_hook = 0;
 CHECK(ub_hook_close() == 0);
 run_worker();
 sim_on = 0; ub_pgs_now_hook = 0; ub_pgs_sleep_hook = 0;
 return n;
}
/* G7c: a session that cannot begin holds no file (pgs_mode.h ub_pgs_session_begin's error exits): play_f's open
 * refused after scan_f opened, the first read failing, a file that is not PGS; each leaves open_handles as before,
 * so a failed session keeps no libufs handle while the decode thread waits */
static void g7c_begin_failures(void) {
 struct ub_pgs_session s;
 const struct ub_pgs_platform *was = ub_pgs_pf;
 unsigned before;
 ub_pgs_pf = &fake_platform;
 memset(&s, 0, sizeof s); before = open_handles;
 f_open_fail_nth = 2;   /* scan_f opens, play_f does not */
 CHECK(ub_pgs_session_begin(&s, 1, "/mnt/usb/sub/movie.sup") == UB_ENGINE_FAIL_FILE && open_handles == before && !s.scan_f.open && !s.play_f.open);
 f_open_fail_nth = 0; ub_pgs_session_end(&s);
 memset(&s, 0, sizeof s);
 f_read_once_path = "/mnt/usb/sub/movie.sup"; f_read_once_n = 1;   /* every read fails */
 CHECK(ub_pgs_session_begin(&s, 1, "/mnt/usb/sub/movie.sup") == UB_ENGINE_FAIL_FILE && open_handles == before);
 f_read_once_path = 0; f_read_once_n = 0; ub_pgs_session_end(&s);
 memset(&s, 0, sizeof s);
 CHECK(ub_pgs_session_begin(&s, 1, "/mnt/usb/sub/garbage.sup") == UB_ENGINE_FAIL_PARSE && open_handles == before);
 ub_pgs_session_end(&s);
 ub_pgs_pf = was;
}

int main(void) {
 picker_world();
 struct ub_api a = {0};
 struct ub_sub_state st;
 unsigned cases = 0, i;
 char dir[] = "/tmp/ub820-pgs-test-XXXXXX";
 unsigned char record[8] = {0, 0, 0, 0, 0, 1, 0, 0};
 FILE *f;
 CHECK(mkdtemp(dir));
 snprintf(play_path, sizeof play_path, "%s/play", dir);
 snprintf(lock_path, sizeof lock_path, "%s/lock", dir);
 snprintf(log_path, sizeof log_path, "%s/pgs.log", dir);
 f = fopen(play_path, "wb"); CHECK(f && fwrite(record, 1, 8, f) == 8); fclose(f);
 screen = malloc(0x7e9000u); want_buf = malloc(1920u * 1080u * 4u);
 ref_canvas_mem = malloc(1920 * 1080); ref_arena = malloc(4u << 20);
 CHECK(screen && want_buf && ref_canvas_mem && ref_arena);
 memset(screen, 0x5a, 0x7e9000u);            /* stale native content */
 observer_test(); cases++;
 build_streams();
 add_file("/mnt/usb/sub/movie.sup", sup1080.p, sup1080.n);
 add_file("/mnt/usb/sub/MOVIE720.SUP", sup720.p, sup720.n);
 add_file("/mnt/usb/sub/garbage.sup", garbage.p, garbage.n);

 a.clock = &clock_value; a.loaded = &loaded_value;
 ub_test_bind(&a); ub_test_reset();
 fe_use(); fe.on_start = srt_start_check;
 ub_pgs_pf = &fake_platform;
 pres_presenter(0);                            /* the one presenter on the fake X calls; backend.c is its controller */

 /* The firmware's own Open: an SRT engine, as today. */
 CHECK(!ub_hook_open("/mnt/usb/sub/sub.srt") && fe.starts == 1 && fe.want); loaded_value = 1; cases++;
 /* The listing shows .sup next to .srt, nothing else. */
 CHECK(req(UB_SUB_Q_LIST, "/mnt/usb/sub", &st) == UB_OK);
 CHECK(st.count == 1 + 4);   /* ".." and sub.srt, movie.sup, MOVIE720.SUP, garbage.sup */
 for (i = 0; i < st.count; i++) CHECK(strstr(st.items[i].name, ".txt") == 0);
 cases++;
 /* Not a PGS stream: refused, the SRT engine untouched. */
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/garbage.sup", &st) == UB_OK && st.result == UB_PARSE_ERROR && strstr(st.message, "Not a subtitle file"));   /* its probe's refusal, under its header */
 CHECK(fe.stops == 0 && fe.want && !pgs_on()); cases++;

 /* SELECT movie.sup: the SRT engine closes, PGS mode takes over, display on. */
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/movie.sup", &st) == UB_OK);
 CHECK(fe.stops == 1 && !fe.want && loaded_value == 1 && pgs_on());
 CHECK(st.active == 1 && st.enabled == 1 && !strcmp(st.current, "/mnt/usb/sub/movie.sup") && playdat_byte(5) == 1);
 CHECK(ufs_inits >= 1); cases++;
 /* Before the first set nothing is shown and no window exists yet. */
 at(500);
 CHECK(ub_pgs_sess.index_done && ub_pgs_sess.n == 6 && x_open_calls == 1 && !mapped); cases++;   /* window ready at start */
 /* 1.5 s: set 0 on screen, mapped, exactly the reference. */
 at(1500);
 CHECK(x_open_calls == 1 && x_buffer_pitch == 7680 && ucdd_maps == 1 && mapped && handler_set);
 CHECK(screen_is(&sup1080, 135000, 255, 1)); cases++;
 CHECK(last_update.x == 560 && last_update.y == 910 && last_update.w == 800 && last_update.h == 90); cases++;
 /* 4 s: cleared and unmapped. */
 at(4000);
 CHECK(screen_blank() && mapped && !unmap_calls); cases++;   /* unmapped only after a gap */
 /* 5.5 s: B (forced, cropped); then the palette-only update at 6 s. */
 at(5500); CHECK(screen_is(&sup1080, 495000, 255, 1) && mapped); cases++;
 at(6500); CHECK(screen_is(&sup1080, 585000, 255, 1)); cases++;
 /* Text level 128 from the menu: palette colour scaled, alpha kept. */
 CHECK(send_level(128, &st) == UB_OK && st.text_level == 128 && st.brightness_known); run_worker();
 CHECK(screen_is(&sup1080, 585000, 128, 1)); cases++;
 /* Menu Off and On: byte 5 written, picture removed and back. With Helper the clock lane is asked only
  * while subtitles show: the picture comes back on the lane's first sample after On. */
 CHECK(req(UB_SUB_OFF, 0, &st) == UB_OK && !st.enabled && playdat_byte(5) == 0); run_worker();
 CHECK(screen_blank() && !mapped); cases++;
 CHECK(req(UB_SUB_ON, 0, &st) == UB_OK && st.enabled && playdat_byte(5) == 1); run_worker();
 CHECK(screen_blank()); at(6500);
 CHECK(screen_is(&sup1080, 585000, 128, 1) && mapped); cases++;
 /* The firmware's OPTIONS toggle and Set_Attr reach PGS, not the stopped SRT engine. */
 CHECK(ub_hook_set_display(1) == 0); run_worker(); CHECK(screen_blank() && !own_display_on()); cases++;
 CHECK(ub_hook_set_display(0) == 0); run_worker(); CHECK(screen_blank()); at(6500); CHECK(screen_is(&sup1080, 585000, 128, 1)); cases++;
 CHECK(send_level(255, &st) == UB_OK); run_worker();
 /* Seek back to 1.2 s (decoder reset, restart from the epoch start). */
 at(1200); CHECK(screen_is(&sup1080, 108000, 255, 1)); cases++;
 /* Seek forward to 8.5 s: acquisition point. */
 at(8500); CHECK(screen_is(&sup1080, 765000, 255, 1)); cases++;
 /* Sync -2 s from the firmware's Synchronization row (no window: D := 1000 * s'):
  * 10.5 s plays as 8.5 s. */
 { int32_t s5[5] = {4, 0, 0, 0, -2}; CHECK(ub_hook_set_attr(s5) == 0 && fe.attrs_calls == 0 && sync_now() == -2000); }
 at(10500); CHECK(screen_is(&sup1080, 765000, 255, 1)); cases++;
 /* B0: OPTIONS Size, Character Code and Position send partial records (selector 3, 1, 2:
  * the other fields zero); the sync stays -2. Synchronization's own record (4) sets it. */
 { int32_t size[5] = {3, 0, 0, 1, 0}, code[5] = {1, 1, 0, 0, 0}, pos[5] = {2, 0, -12, 0, 0};
   CHECK(ub_hook_set_attr(size) == 0 && ub_hook_set_attr(code) == 0 && ub_hook_set_attr(pos) == 0 && fe.attrs_calls == 0); }
 at(10500); CHECK(screen_is(&sup1080, 765000, 255, 1)); cases++;
 /* sync -1: 10.5 s plays as 9.5 s (shown; 0 would be blank), 11.5 s as 10.5 s (blank; -2 would show) */
 { int32_t sync[5] = {4, 0, 0, 0, -1}; CHECK(ub_hook_set_attr(sync) == 0); }
 at(10500); CHECK(screen_is(&sup1080, 765000, 255, 1)); at(11500); CHECK(screen_blank()); cases++;
 { int32_t bad[5] = {7, 0, 0, 0, 0}, far[5] = {4, 0, 0, 0, 31}; CHECK(ub_hook_set_attr(bad) == 0 && ub_hook_set_attr(far) == 0); }   /* not records the player sends */
 at(10500); CHECK(screen_is(&sup1080, 765000, 255, 1)); at(11500); CHECK(screen_blank()); cases++;
 /* the whole record at Open (selector 0) does not carry D (Helper's model: its sync
  * field is play_dat b3, not a record field) */
 { int32_t s5[5] = {0, 0, 0, 0, 0}; CHECK(ub_hook_set_attr(s5) == 0 && sync_now() == -1000); }
 at(10500); CHECK(screen_is(&sup1080, 765000, 255, 1)); cases++;
 /* with the Synchronization window the row does not edit D */
 bd.sync_window = 1;
 { int32_t s0[5] = {4, 0, 0, 0, 0}; CHECK(ub_hook_set_attr(s0) == 0 && sync_now() == -1000); }
 bd.sync_window = 0;
 { int32_t s0[5] = {4, 0, 0, 0, 0}; CHECK(ub_hook_set_attr(s0) == 0 && sync_now() == 0); }
 /* D in ms (sub_sync.h): -1.5 s, fractional: 11.4 s plays as 9.9 s (C), 11.6 s as 10.1 s (cleared) */
 ub_pgs_set_sync_ms(-1500); at(11400); CHECK(screen_is(&sup1080, 891000, 255, 1)); at(11600); CHECK(screen_blank()); cases++;
 /* -5 min: 308.5 s plays as 8.5 s; then 5 s, a subtitle time before 0: cleared (it was C) */
 ub_pgs_set_sync_ms(-300000); at(308500); CHECK(screen_is(&sup1080, 765000, 255, 1)); at(5000); CHECK(screen_blank()); cases++;
 ub_pgs_set_sync_ms(400000); CHECK(ub_pgs_ctl.sync_ms == 300000);            /* +5 min at most */
 bd.sync_window = 1;   /* with the window the row is not D's (backend.c) */
 { int32_t s4[5] = {4, 0, 0, 0, 2}; CHECK(ub_hook_set_attr(s4) == 0 && ub_pgs_ctl.sync_ms == 300000); }   /* owned: seconds are not D */
 bd.sync_window = 0;
 /* a new D chooses the set without the early-show tolerance: C at 8.0 s, then D -100 ms:
  * 7.9 s is B's palette set, not C kept as "sent early" */
 ub_pgs_set_sync_ms(0); at(8000); CHECK(screen_is(&sup1080, 720000, 255, 1));
 ub_pgs_set_sync_ms(-100); at(8000); CHECK(screen_is(&sup1080, 711000, 255, 1)); cases++;
 /* line now (sub_sync.h, PROPOSAL-HISTORIA 2.7): pictures only (A 1 s, B 5 s, C 8 s; not the
  * clears at 3 and 10 s nor the palette set at 6 s), the D on the 10 ms grid */
 {
  struct ub_line_ans a;
  struct ub_engine_now en;
  uint32_t g0;
  ub_pgs_set_sync_ms(0); at(7000);
  ub_pgs_engine_now(&en);   /* the Helper core's view (sub_sync.h): one snapshot */
  CHECK(en.active && en.line_ready && en.owned && en.sync_ms == 0 && en.session == ub_pgs_ctl.gen && en.sync_gen == ub_pgs_ctl.sync_gen);
  g0 = en.sync_gen; ub_pgs_set_sync_ms(-250); ub_pgs_engine_now(&en);
  CHECK(en.sync_ms == -250 && en.sync_gen != g0); ub_pgs_set_sync_ms(0);
  ub_pgs_line_ask(1, +1, 250, -1); run_worker(); CHECK(ub_pgs_line_answer(1, &a) && a.ok && a.d_ms == 1000 && a.base_ms == 0);   /* next: C */
  ub_pgs_line_ask(2, -1, 250, -1); run_worker(); CHECK(ub_pgs_line_answer(2, &a) && a.ok && a.d_ms == -2000 && a.start90 == 450000);   /* last: B, not the palette set */
  ub_pgs_set_sync_ms(-2000); at(7000);
  ub_pgs_line_ask(3, -1, 250, 450000); run_worker(); CHECK(ub_pgs_line_answer(3, &a) && a.ok && a.d_ms == -6000 && a.base_ms == -2000);   /* again: A */
  ub_pgs_line_ask(4, +1, 250, -1); run_worker(); CHECK(ub_pgs_line_answer(4, &a) && a.ok && a.d_ms == 1000);                    /* next after B: C */
  ub_pgs_set_sync_ms(4000); at(7000);
  ub_pgs_line_ask(5, +1, 250, -1); run_worker(); CHECK(ub_pgs_line_answer(5, &a) && !a.ok);                                    /* nothing after C */
  CHECK(!ub_pgs_line_answer(6, &a));
  /* the answer names the session and D generation it was asked in; asked under another D
   * that changed before the worker served it: not found (the owner drops it) */
  ub_pgs_set_sync_ms(0); at(7000);
  ub_pgs_line_ask(7, +1, 0, -1); ub_pgs_set_sync_ms(10);
  run_worker(); CHECK(ub_pgs_line_answer(7, &a) && !a.ok && a.sync_gen != ub_pgs_ctl.sync_gen);
  /* first RED takes the latest start at or before now, even 5 ms before */
  ub_pgs_set_sync_ms(0); at(8005);
  ub_pgs_line_ask(8, -1, 0, -1); run_worker(); CHECK(ub_pgs_line_answer(8, &a) && a.ok && a.d_ms == 0);
  /* D changes between the scan and the publication: "none" */
  ub_pgs_line_scan_hook = pgs_scan_changes_d;
  ub_pgs_line_ask(9, +1, 0, -1); run_worker(); CHECK(ub_pgs_line_answer(9, &a) && !a.ok);
  ub_pgs_line_scan_hook = 0;
  /* the session replaced before service: answered "none" at once */
  ub_pgs_set_sync_ms(0); at(7000);
  ub_pgs_line_ask(10, +1, 0, -1);
  pthread_mutex_lock(&ub_pgs_ctl.lock); ub_pgs_ctl.gen++; pthread_mutex_unlock(&ub_pgs_ctl.lock);
  ub_pgs_line_serve(&ub_pgs_sess); CHECK(ub_pgs_line_answer(10, &a) && !a.ok);
  pthread_mutex_lock(&ub_pgs_ctl.lock); ub_pgs_ctl.gen--; pthread_mutex_unlock(&ub_pgs_ctl.lock);
 }
 /* a D change inside the send window (after the authorisation, before the flush): the setter does not
  * wait for the X server (no lock is held across X); the one submission authorised
  * before it completes, and the next step shows what the new D asks for */
 {
  ub_pgs_set_sync_ms(0); at(4500); CHECK(screen_blank());
  x_update_hook = pgs_update_races_d; race_done = 0;
  at(5100);
  x_update_hook = 0;
  pthread_join(race_tid, 0);
  CHECK(race_seen == 1 && ub_pgs_ctl.sync_ms == -2000);   /* published while the update was out */
  at(5100); CHECK(screen_blank());                         /* then 3.1 s: cleared */
 }
 /* a D change while a frame is composed or waits: that frame is not sent, the next step
  * sends the right one */
 {
  ub_pgs_set_sync_ms(0); at(4500); CHECK(screen_blank());
  unsigned before;
  ub_pgs_compose_hook = pgs_change_d_hook; d_hook_armed = 1; before = updates;
  ub_pgs_clock(5100u * 45u, ub_pgs_ms(), 0); run_worker();        /* B composed for D 0; D becomes -2 s meanwhile */
  ub_pgs_compose_hook = 0;
  CHECK(!d_hook_armed && screen_blank() && updates > before);   /* B (planned for D 0) refused at the authorisation; its
                                                                   * written areas went out cleared at once (3.1 s: nothing) */
  run_worker();
  CHECK(screen_blank());
 }
 cases++;
 /* item #2, the controller's line now (UB_SUB_EDIT_LINE) inside a synchronization edit: the
  * answer is applied as D; a repeated RED goes to the line before the one the last RED applied
  * (the anchor, valid for the D that RED set) */
 {
  struct ub_sub_req r;
  ub_test_ctl_lock(); (void)sync_set(0); copy(bd.sync_source, bd.current_path, sizeof bd.sync_source);
  bd.brightness.param = UB_LIVE_SYNC; bd.brightness.phase = UB_SUB_PHASE_PREVIEW; bd.brightness.id = 77; copy(bd.brightness.edit_source, bd.sync_source, sizeof bd.brightness.edit_source);
  ub_test_ctl_unlock();
  at(7000);
  memset(&r, 0, sizeof r); r.seq = 900; r.op = UB_SUB_EDIT_LINE; r.live.value = 1;
  ub_test_ctl_lock(); bd.txn_now.id = r.seq; bd.txn_now.op = r.op; CHECK(!ctl_bind(UB_LINE_WAIT_MS, &bd.adm) && sync_request(&r) == UB_OK); zero(&bd.txn_now, sizeof bd.txn_now); zero(&bd.adm, sizeof bd.adm); ub_test_ctl_unlock();
  run_worker(); ub_test_tick(); CHECK(sync_now() == 1000 && ub_pgs_ctl.sync_ms == 1000);              /* next: C (8 s) */
  CHECK(line_receipt(900) == UB_BUS_O_APPLIED);                   /* the receipt */
  r.seq = 901; r.live.value = (uint32_t)-1;
  ub_test_ctl_lock(); bd.txn_now.id = r.seq; bd.txn_now.op = r.op; CHECK(!ctl_bind(UB_LINE_WAIT_MS, &bd.adm) && sync_request(&r) == UB_OK); zero(&bd.txn_now, sizeof bd.txn_now); zero(&bd.adm, sizeof bd.adm); ub_test_ctl_unlock();
  run_worker(); ub_test_tick(); CHECK(sync_now() == 1000 && bds.line_anchor.start90 == 720000);                  /* the first RED: C, on screen now (BLUE leaves no anchor) */
  r.seq = 902;
  ub_test_ctl_lock(); bd.txn_now.id = r.seq; bd.txn_now.op = r.op; CHECK(!ctl_bind(UB_LINE_WAIT_MS, &bd.adm) && sync_request(&r) == UB_OK); zero(&bd.txn_now, sizeof bd.txn_now); zero(&bd.adm, sizeof bd.adm); ub_test_ctl_unlock();
  run_worker(); ub_test_tick(); CHECK(sync_now() == -2000 && bds.line_anchor.start90 == 450000);           /* RED again: B (5 s), not C */
  r.seq = 9021;
  ub_test_ctl_lock(); bd.txn_now.id = r.seq; bd.txn_now.op = r.op; CHECK(!ctl_bind(UB_LINE_WAIT_MS, &bd.adm) && sync_request(&r) == UB_OK); zero(&bd.txn_now, sizeof bd.txn_now); zero(&bd.adm, sizeof bd.adm); ub_test_ctl_unlock();
  run_worker(); ub_test_tick(); CHECK(sync_now() == -6000);                                             /* and again: A (1 s), not B */
  ub_test_ctl_lock(); (void)sync_set(0); ub_test_ctl_unlock();                                                        /* another D: the anchor is not for it */
  r.seq = 903;
  ub_test_ctl_lock(); bd.txn_now.id = r.seq; bd.txn_now.op = r.op; CHECK(!ctl_bind(UB_LINE_WAIT_MS, &bd.adm) && sync_request(&r) == UB_OK); zero(&bd.txn_now, sizeof bd.txn_now); zero(&bd.adm, sizeof bd.adm); ub_test_ctl_unlock();
  run_worker(); ub_test_tick(); CHECK(sync_now() == -2000);                                             /* from 7 s: B again */
  /* OK (COMMIT) while a line question is out is refused (its answer
   * would change D); an answer for an edit that ended meanwhile, or for an engine session a
   * RELOAD of the same file replaced, is not applied (D unchanged, receipt STALE) */
  {struct ub_sub_req c; r.seq = 904; r.live.value = 1;
   ub_test_ctl_lock(); bd.txn_now.id = r.seq; bd.txn_now.op = r.op; CHECK(!ctl_bind(UB_LINE_WAIT_MS, &bd.adm) && sync_request(&r) == UB_OK); zero(&bd.txn_now, sizeof bd.txn_now); zero(&bd.adm, sizeof bd.adm);
   memset(&c, 0, sizeof c); c.seq = 905; c.op = UB_SUB_EDIT_COMMIT; c.live.value = (uint32_t)sync_now();
   CHECK(post_commit(&c) == UB_BUSY); ub_test_ctl_unlock();   /* the admission's keep-it refusal (ctl_admit post) */
   run_worker(); ub_test_tick(); CHECK(line_receipt(904) == UB_BUS_O_APPLIED);}
  {int32_t d0 = sync_now(); r.seq = 906; r.live.value = (uint32_t)-1;
   ub_test_ctl_lock(); bd.txn_now.id = r.seq; bd.txn_now.op = r.op; CHECK(!ctl_bind(UB_LINE_WAIT_MS, &bd.adm) && sync_request(&r) == UB_OK); zero(&bd.txn_now, sizeof bd.txn_now); zero(&bd.adm, sizeof bd.adm); ub_test_ctl_unlock();
   run_worker(); ub_test_ctl_lock(); bd.brightness.id = 78; ub_test_ctl_unlock();                                       /* Cancel, a new BEGIN: same D */
   ub_test_tick(); CHECK(sync_now() == d0 && line_receipt(906) == UB_BUS_O_STALE);
   r.seq = 907; ub_test_ctl_lock(); bd.txn_now.id = r.seq; bd.txn_now.op = r.op; CHECK(!ctl_bind(UB_LINE_WAIT_MS, &bd.adm) && sync_request(&r) == UB_OK); zero(&bd.txn_now, sizeof bd.txn_now); zero(&bd.adm, sizeof bd.adm); ub_test_ctl_unlock();
   run_worker();                                                                                         /* answered by this session */
   {struct ub_sub_state st2; CHECK(req(UB_SUB_RELOAD, 0, &st2) == UB_OK && pgs_on());}          /* the same file again: a new session */
   ub_test_tick(); CHECK(sync_now() == d0 && line_receipt(907) == UB_BUS_O_STALE);}
  ub_test_ctl_lock(); bd.brightness.phase = UB_SUB_PHASE_NONE; bd.brightness.param = UB_LIVE_BRIGHTNESS; (void)sync_set(0); ub_test_ctl_unlock();
  cases++;
 }
 ub_pgs_set_sync_ms(0); ub_pgs_sync_owned = 0;   /* the rest uses the record's seconds */
 /* the whole record at Open (selector 0) carries the sync too */
 { int32_t s5[5] = {0, 0, 0, 0, 0}; CHECK(ub_hook_set_attr(s5) == 0); }
 at(10500); CHECK(screen_blank()); cases++;
 /* The firmware's Draw without a precise clock: whole seconds go to the worker. */
 ck.precision_valid = 0; ck.precision_drawn = 0;
 CHECK(ub_hook_draw(5) == 0); ub_test_clock_pump(); run_worker(); CHECK(screen_is(&sup1080, 450000, 255, 1)); cases++;
 /* A misbehaving UFS_Seek (lands elsewhere): detected, reopen instead. */
 seek_mode = 2;
 at(1300); CHECK(screen_is(&sup1080, 117000, 255, 1));
 at(8100); at(1100); CHECK(screen_is(&sup1080, 99000, 255, 1) && ub_pgs_sess.play_f.seek == -1); cases++;
 seek_mode = 1; ub_pgs_sess.play_f.seek = 0;
 at(9000); at(1000); CHECK(screen_is(&sup1080, 90000, 255, 1)); seek_mode = 0; cases++;
 /* RELOAD keeps the display state and restarts the session. */
 CHECK(req(UB_SUB_RELOAD, 0, &st) == UB_OK && pgs_on()); at(1500); CHECK(screen_is(&sup1080, 135000, 255, 1)); cases++;
 /* 720p canvas: scaled to the full screen. */
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/MOVIE720.SUP", &st) == UB_OK);
 /* line now is offered only once the index is ready (minor 7) */
 CHECK(!lines_ready() && !(st.sync_caps & UB_STATUS_SYNC_LINES));
 { struct ub_sub_req l; memset(&l, 0, sizeof l); l.seq = 880; l.op = UB_SUB_EDIT_LINE; l.live.value = 1;
   ub_test_ctl_lock(); bd.brightness.param = UB_LIVE_SYNC; bd.brightness.phase = UB_SUB_PHASE_PREVIEW; CHECK(post_line(&l) == UB_NO_ENGINE);   /* the cue index is the admission's (post_line) */
   bd.brightness.phase = UB_SUB_PHASE_NONE; bd.brightness.param = UB_LIVE_BRIGHTNESS; ub_test_ctl_unlock(); }
 run_worker(); CHECK(x_close_calls == 0 && screen_blank()); at(2500); CHECK(screen_is(&sup720, 225000, 255, 1));
 /* a session failed for good (TEXT/PGS ub_engine_now.failed), the owner's rule: the
  * same file reopened silently once, D and the display kept; the retry's own failure ends in
  * the recovery state (kept over a LIST), never a second retry; choosing the file again ends it (none while
  * playback ends: subtitle_model_test, lifecycle_test LT13) */
 { uint32_t g, s1, s2; int32_t d0 = sync_now(); struct ub_sub_state s3;
   ub_test_tick(); CHECK(!bd.cand.phase);                                   /* the file read: its candidate settled */
   pthread_mutex_lock(&ub_pgs_ctl.lock); g = ub_pgs_ctl.failed_gen; s1 = ub_pgs_ctl.gen; pthread_mutex_unlock(&ub_pgs_ctl.lock);
   pthread_mutex_lock(&ub_pgs_ctl.lock); ub_pgs_ctl.failed_gen = s1; pthread_mutex_unlock(&ub_pgs_ctl.lock);
   copy(bd.state.message, "kept", sizeof bd.state.message);
   ub_test_tick(); s2 = ub_pgs_ctl.gen;
   CHECK(s2 != s1 && pgs_on() && !bd.state.recover_engine && !strcmp(bd.state.message, "kept") && sync_now() == d0 && pres_shown_now());   /* retried once */
   run_worker(); at(2500); CHECK(screen_is(&sup720, 225000, 255, 1));                                     /* shows again */
   pthread_mutex_lock(&ub_pgs_ctl.lock); ub_pgs_ctl.failed_gen = s2; pthread_mutex_unlock(&ub_pgs_ctl.lock);   /* the retry fails too */
   ub_test_tick(); CHECK(ub_pgs_ctl.gen == s2 && bd.state.recover_engine == UB_RECOVER_PGS && bd.state.recover_session == s2 && strstr(bd.state.message, "choose the file again") != 0);
   ub_test_tick(); CHECK(ub_pgs_ctl.gen == s2 && bd.state.recover_engine == UB_RECOVER_PGS);                 /* no second retry */
   CHECK(req(UB_SUB_Q_LIST, "/mnt/usb/sub", &s3) == UB_OK); ub_test_tick(); CHECK(bd.state.recover_engine == UB_RECOVER_PGS);   /* kept over a LIST */
   pthread_mutex_lock(&ub_pgs_ctl.lock); ub_pgs_ctl.failed_gen = g; pthread_mutex_unlock(&ub_pgs_ctl.lock);
   CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/MOVIE720.SUP", &s3) == UB_OK); ub_test_tick();
   CHECK(bd.state.recover_engine == UB_RECOVER_PGS && s3.subtitle_state == UB_SUBTITLE_PENDING);            /* accepted, not read yet */
   run_worker(); ub_test_tick();                                                                         /* read: its receipt */
   CHECK(bd.state.recover_engine == UB_RECOVER_NONE && !bd.state.recover_session && bd.state.subtitle_state == UB_SUBTITLE_NORMAL);   /* chosen again */
   run_worker(); at(2500); }
 /* (a candidate's failure while the playback ends leaves the loaded byte stock
  * samples at 1) is lifecycle_test LT13: an ending is the life record's, not a flag the
  * controller's tick reads */
 { struct ub_sub_state s4;
   CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/MOVIE720.SUP", &s4) == UB_OK); ub_test_tick();
   CHECK(bd.cand.phase && loaded_value == 1 && pgs_on());                                                   /* being read */
   run_worker(); ub_test_tick(); CHECK(!bd.cand.phase && pgs_on() && loaded_value == 1);                    /* read: settled */
   run_worker(); at(2500); cases++; }
 CHECK(lines_ready()); { struct ub_sub_state s2; ub_test_refresh(&s2); CHECK(s2.sync_caps & UB_STATUS_SYNC_LINES); } cases++;
 /* Back to SRT, with the settings of now: OPTIONS Sync, Size and Position changed while PGS held the
  * subtitle */
 { int32_t sy[5] = {4, 0, 0, 0, 3}, sz[5] = {3, 0, 0, 2, 0}, ps[5] = {2, 0, 5, 0, 0};
   player_change(sy); player_change(sz); player_change(ps); CHECK(fe.attrs_calls == 0); }
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/sub.srt", &st) == UB_OK);
 CHECK(!pgs_on() && fe.want && fe.starts == 2);
 run_worker(); CHECK(screen_blank() && ucdd_maps == ucdd_unmaps + 1); cases++;   /* PGS detached: cleared, the window kept until idle (T8) */
 /* another file: D back to 0 (not the memory's file); D is no record field */
 CHECK(fe.attrs[4] == 0 && sync_now() == 0 && fe.sync_ms == 0 && fe.attrs[3] == 2 && fe.attrs[2] == 5); cases++;
 { int32_t back[5] = {4, 0, 0, 0, 0}, sz0[5] = {3, 0, 0, 0, 0}, ps0[5] = {2, 0, 0, 0, 0}; player_change(back); player_change(sz0); player_change(ps0); fe.attrs_calls = 0; }
 run_worker(); CHECK(ub_pgs_sess.gen == 0 && open_handles == 0); cases++;   /* worker freed the session */
 /* The firmware's Set_Attr/Set_DisplayMode reach the SRT engine now. */
 { int32_t s5[5] = {0}; CHECK(ub_hook_set_attr(s5) == 0 && fe.attrs_calls == 1 && ub_hook_set_display(0) == 0 && fe_shown()); }
 cases++;
 /* .sup again, then the firmware's Close: window down; the loaded byte is stock's to clear (F1). */
 CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/movie.sup", &st) == UB_OK && fe.stops == 2); at(1500); CHECK(mapped);
 ub_test_tick(); CHECK(bd.state.subtitle_state == UB_SUBTITLE_NORMAL);   /* read: the choice the next Open shows */
 CHECK(ub_hook_close() == 0 && fe.stops == 2 && loaded_value == 1 && !pgs_on() && screen_blank()); loaded_value = 0;
 CHECK(x_close_calls == ucdd_maps && ucdd_unmaps == ucdd_maps); run_worker(); CHECK(open_handles == 0); cases++;
 /* Next playback: the firmware opens sub.srt; the explicit .sup choice wins
  * and PGS starts; display follows the firmware's Set_DisplayMode. */
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && pgs_on() && fe.starts == 2); loaded_value = 1;
 at(1500); CHECK(screen_blank() && !mapped);
 CHECK(ub_hook_set_display(0) == 0); run_worker(); at(1500); CHECK(screen_is(&sup1080, 135000, 255, 1)); cases++;   /* the lane's sample after On */
 /* Session end without Close also takes the window down. */
 ub_original_session_end = 0;
 CHECK(ub_hook_session_end(0) == 0 && !pgs_on() && screen_blank()); run_worker(); CHECK(open_handles == 0); cases++;
 /* (E1-E3, C1-C3): SessionEnd ends the playback at the
  * presenter before the stock original runs; the original's nested Close settles that END once (it waits for
  * its confirmation: cleared, unmapped, synced, released); SessionEnd asks no second END and does not wait
  * again; the hooks return stock values (Close 0, SessionEnd the original's) */
 {
  struct ub_pres_health h1;
  CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && pgs_on()); loaded_value = 1;
  CHECK(ub_hook_set_display(0) == 0); at(1500); CHECK(mapped && screen_is(&sup1080, 135000, 255, 1));
  nested_end0 = pres_health().end_seq;
  ub_original_session_end = nested_original;
  CHECK(ub_hook_session_end(0) == 7);
  ub_original_session_end = 0;
  h1 = pres_health();
  CHECK(nested_seen_end && nested_close_rc == 0 && nested_confirmed && h1.end_seq == nested_end1 && h1.end_done_seq == h1.end_seq);   /* one END */
  CHECK(h1.state == UB_P_IDLE && !h1.fault_seq && !mapped && screen_blank() && x_close_calls == ucdd_maps && !pgs_on());
  run_worker(); CHECK(open_handles == 0); cases++;
 }
 /* an Open (another playback) whose chosen .sup cannot be read while PGS shows:
  * the Open fails (3) and PGS stops; its binding is detached by the playback it was attached for (play_gen
  * has already moved on), so its set does not stay up with no SELECT following */
 {
  struct ub_pres_health h;
  CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && pgs_on()); loaded_value = 1;
  CHECK(ub_hook_set_display(0) == 0); at(1500); CHECK(mapped && screen_is(&sup1080, 135000, 255, 1) && pres_health().bind_id);
  f_read_fail_path = "/mnt/usb/sub/movie.sup"; f_read_fail_at = 0;
  CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 3 && !pgs_on());
  f_read_fail_path = 0;
  run_worker(); h = pres_health();
  CHECK(!h.bind_id && !bd.pres_bound && screen_blank() && (h.state == UB_P_IDLE || h.state == UB_P_ACTIVE));
  CHECK(ub_hook_session_end(0) == 0); run_worker(); cases++;
 }
 /* STOP on a BD-J title is no playback end. Stock apl_meda_bdplay 1.82/1.85
  * switches the display from its play-state change 0x15c8c: Off when it enters state 4 or 6 (0x15d84 ->
  * the wrapper 0x14370(0) -> Set_DisplayMode(1)), On when it enters state 7 (0x15dce -> 0x14370(b5) ->
  * Set_DisplayMode(0)), both only while play_dat b5 and loaded 0x434e8 are set; neither Close nor SessionEnd
  * runs. The P1 run's hooks at STOP (console): On, then Off twice, the media time back to the start, the
  * player stopped; the film again later (same process, no Open): On. The binding, the engine and the
  * viewer's intent stay; the firmware's On brings the subtitles back when the intent is On, and not when the
  * viewer chose Off (the OPTIONS toggle 0x18544, its Set_DisplayMode inside ub_hook_srt_toggle). */
 {
  struct ub_pres_health h0, h;
  CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && pgs_on()); loaded_value = 1;
  CHECK(ub_hook_set_display(0) == 0); at(5500); CHECK(mapped && screen_is(&sup1080, 495000, 255, 1));   /* set B up */
  h0 = pres_health(); CHECK(h0.bind_id && h0.vis == UB_PV_SHOWING);
  CHECK(ub_hook_set_display(0) == 0 && ub_hook_set_display(1) == 0 && ub_hook_set_display(1) == 0);   /* STOP */
  at(0); at(1500);                                /* back at the start; nothing while the firmware has it Off */
  h = pres_health();
  CHECK(screen_blank() && !mapped && h.vis == UB_PV_VIEWER_HIDDEN && h.bind_id == h0.bind_id && h.end_seq == h0.end_seq);
  CHECK(pgs_on() && loaded_value == 1 && atomic_read(&bd.preferred_enabled) && playdat_byte(5) == 1 && !own_display_on());
  CHECK(ub_hook_set_display(0) == 0); at(1500);  /* the film again from its start: the firmware's On, set 0 (not B) */
  h = pres_health();
  CHECK(mapped && screen_is(&sup1080, 135000, 255, 1) && h.vis == UB_PV_SHOWING && h.bind_id == h0.bind_id && h.end_seq == h0.end_seq);
  cases++;
  /* the viewer's Off from OPTIONS, then STOP and the film again: the firmware's On does not show it */
  ub_original_srt_toggle = viewer_toggle_off;
  CHECK(ub_hook_srt_toggle(0) == 0); run_worker();
  ub_original_srt_toggle = 0;
  CHECK(screen_blank() && !mapped && !atomic_read(&bd.preferred_enabled));
  CHECK(ub_hook_set_display(0) == 0 && ub_hook_set_display(1) == 0 && ub_hook_set_display(1) == 0);
  at(0); CHECK(ub_hook_set_display(0) == 0); at(1500);
  h = pres_health();
  CHECK(screen_blank() && !mapped && h.vis == UB_PV_VIEWER_HIDDEN && h.bind_id == h0.bind_id && h.end_seq == h0.end_seq);
  CHECK(ub_hook_session_end(0) == 0); run_worker(); cases++;
 }
 cases += reshow_replay();                       /* a clear due while hidden goes first at On */
 /* The log names the window, buffer and sets. */
 {
  static char text[1 << 20]; CHECK(ub_test_log_channel(UB_LOG_FILE, "pgs", text, sizeof text) > 0);   /* PGS's channel of the one RAM log */
  CHECK(strstr(text, "XdxSetWindowBuffer 1920x1080 pitch 7680") && strstr(text, "index: 6 display sets") &&
        strstr(text, "ufs seek gave wrong data") && strstr(text, "seek: set") &&
        strstr(text, "present: binding") && strstr(text, "present: END"));
 }
 cases++;
 /* Real-disc samples (UB820_PGS_SAMPLES, colon-separated; skipped when
  * unset or absent): played through PGS mode, the whole screen buffer
  * compared with an independent decode at every display set, then one
  * seek back to the middle. */
 {
  const char *list = getenv("UB820_PGS_SAMPLES");
  char *copy = list ? strdup(list) : 0, *tok, *save = 0;
  unsigned samples = 0;
  for (tok = copy ? strtok_r(copy, ":", &save) : 0; tok; tok = strtok_r(0, ":", &save)) {
   FILE *sf = fopen(tok, "rb");
   struct tbuf sup = {0};
   uint8_t chunk[65536];
   size_t got, o;
   uint32_t pts[4096];
   unsigned sets = 0, k;
   if (!sf) { printf("sample %s absent, skipped\n", tok); continue; }
   while ((got = fread(chunk, 1, sizeof chunk, sf)) > 0) tb_put(&sup, chunk, got);
   fclose(sf);
   for (o = 0; o + 13 <= sup.n && sets < 4096; o += 13 + ((size_t)sup.p[o + 11] << 8 | sup.p[o + 12]))
    if (sup.p[o + 10] == 0x16) pts[sets++] = (uint32_t)sup.p[o + 2] << 24 | (uint32_t)sup.p[o + 3] << 16 | (uint32_t)sup.p[o + 4] << 8 | sup.p[o + 5];
   add_file("/mnt/usb/sub/sample.sup", sup.p, sup.n);
   loaded_value = 1; new_playback();
   if (!pgs_on()) CHECK(!ub_hook_open("/mnt/usb/sub/sub.srt"));
   bd.state.count = 1; bd.state.items[0].kind = UB_KIND_FILE; snprintf(bd.state.items[0].path, sizeof bd.state.items[0].path, "/mnt/usb/sub/sample.sup");
   CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/sample.sup", &st) == UB_OK);
   at(0);
   CHECK(ub_pgs_sess.index_done && ub_pgs_sess.n == sets);
   for (k = 0; k < sets; k++) {
    uint64_t ms = (uint64_t)pts[k] / 90 + 10;   /* 10 ms after the set's PTS */
    at(ms);
    CHECK(screen_is(&sup, (uint32_t)(ms * 90), 255, 1));
   }
   at((uint64_t)pts[sets / 2] / 90 + 10);
   CHECK(screen_is(&sup, pts[sets / 2] + 900, 255, 1));
   printf("sample %s: %u display sets shown through PGS mode, screen equal to the reference at each\n", strrchr(tok, '/') ? strrchr(tok, '/') + 1 : tok, sets);
   CHECK(ub_hook_close() == 0); run_worker();
   nfiles--;                                    /* the buffer is freed below */
   tb_free(&sup);
   samples++;
  }
  free(copy);
  if (!samples) printf("real-disc samples skipped (set UB820_PGS_SAMPLES)\n");
 }
 timing_test();
 timing_vsync_test();
 vsync_prior_test();
 clock_hold_test();
 vsync_equivalence();
 grid_rate_change_test();
 recovery_test();
 content_test();
 pr18b_equivalence();
 pr16_slots();
 pres_presenter(0);                            /* backend.c the controller again, for the cases below */
 device_log_replay();
 cases++;
 /* Line now on a PGS index that goes back in PTS (5 s, then 3 s, then 8 s): which picture
  * shows when cannot be told, so it is declined */
 {
  static struct tbuf back;
  struct tds ds = {0};
  struct ub_line_ans a;
  static struct timg *im;   /* kept (reachable), as the other fixtures */
  im = img_text(600, 70, 7);
  uint32_t order[3] = {450000, 270000, 720000};
  unsigned k;
  ds.w = 1920; ds.h = 1080; ds.nwin = 1; ds.win[0] = (struct twin){0, 400, 900, 1100, 120}; ds.npal = npal; ds.pal = PAL;
  for (k = 0; k < 3; k++) {
   ds.pts = order[k]; ds.state = PGS_STATE_EPOCH_START; ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 0, .x = 560, .y = 910};
   ds.has_pds = 1; ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, im, 0}; t_ds(&back, &ds);
  }
  add_file("/mnt/usb/sub/back.sup", back.p, back.n);
  loaded_value = 1; new_playback();
  CHECK(!ub_hook_open("/mnt/usb/sub/sub.srt"));
  CHECK(req(UB_SUB_Q_LIST, "/mnt/usb/sub", &st) == UB_OK);
  bd.state.count = 1; bd.state.items[0].kind = UB_KIND_FILE; snprintf(bd.state.items[0].path, sizeof bd.state.items[0].path, "/mnt/usb/sub/back.sup");
  CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/back.sup", &st) == UB_OK);
  at(6000);
  CHECK(ub_pgs_sess.index_done && ub_pgs_sess.n == 3 && ub_pgs_sess.scanner.pts_backwards > 0);
  {   /* the core does not offer Last/Next line on such an index */
   struct ub_engine_now en;
   ub_pgs_engine_now(&en);
   CHECK(en.active && !en.line_ready);
  }
  ub_pgs_line_ask(901, +1, 0, -1); run_worker(); CHECK(ub_pgs_line_answer(901, &a) && !a.ok);
  ub_pgs_line_ask(902, -1, 0, -1); run_worker(); CHECK(ub_pgs_line_answer(902, &a) && !a.ok);
  free(im->px); free(im);   /* the SUP holds its own copy */
  cases++;
 }
 /* Line now on a feature-length index (3000 sets: a picture every 2 s, its
  * clear 1.5 s later, 100 minutes): a press reads no file (the canvas sizes
  * are in the index) and its work is bounded by the index, not by reads
  * through the playback handle on the presenting worker */
 {
  static struct tbuf film;
  struct tds ds = {0};
  struct ub_line_ans a;
  static struct timg *im;
  unsigned k, n = 1500;
  unsigned long reads0, steps0;
  im = img_text(64, 8, 11);
  ds.w = 1920; ds.h = 1080; ds.nwin = 1; ds.win[0] = (struct twin){0, 400, 900, 1100, 120}; ds.npal = npal; ds.pal = PAL;
  for (k = 0; k < n; k++) {
   ds.pts = (uint32_t)(k * 2000u + 1000u) * 90u; ds.state = PGS_STATE_EPOCH_START; ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 0, .x = 560, .y = 910};
   ds.has_pds = 1; ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, im, 0}; t_ds(&film, &ds);
   ds.pts += 1500u * 90u; ds.state = PGS_STATE_NORMAL; ds.ncomp = 0; ds.has_pds = 0; ds.nobj = 0; t_ds(&film, &ds);
  }
  add_file("/mnt/usb/sub/film.sup", film.p, film.n);
  loaded_value = 1; new_playback();
  CHECK(!ub_hook_open("/mnt/usb/sub/sub.srt"));
  CHECK(req(UB_SUB_Q_LIST, "/mnt/usb/sub", &st) == UB_OK);
  bd.state.count = 1; bd.state.items[0].kind = UB_KIND_FILE; snprintf(bd.state.items[0].path, sizeof bd.state.items[0].path, "/mnt/usb/sub/film.sup");
  CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/film.sup", &st) == UB_OK);
  for (k = 0; k < 400 && !(ub_pgs_sess.gen == ub_pgs_ctl.gen && ub_pgs_sess.index_done); k++) run_worker();
  CHECK(ub_pgs_sess.index_ok && ub_pgs_sess.n == 2 * n);
  at(3000000);                                   /* 50 min in */
  reads0 = f_reads; steps0 = ub_pgs_line_steps;
  ub_pgs_line_ask(960, -1, 0, -1); run_worker();
  CHECK(ub_pgs_line_answer(960, &a) && a.ok && f_reads == reads0 && ub_pgs_line_steps - steps0 <= 3u * 2u * n);
  printf("pgs line now on a %u-set index: answered with no file read and %lu size lookups (in memory)\n", 2 * n, ub_pgs_line_steps - steps0);
  CHECK(ub_hook_close() == 0); run_worker();
  free(im->px); free(im);
  cases++;
 }
 /* the index keeps each set's canvas size from the PCS the scanner reads:
  * sets of ~100 KB cross the 64 KiB scan cache, and indexing still makes no
  * seek and reads the file about once */
 {
  static struct tbuf large;
  struct tds ds = {0};
  struct ub_line_ans a;
  static struct timg noisy;
  uint32_t seed = 7;
  unsigned k, n = 20;
  size_t px;
  noisy.w = 640; noisy.h = 160; noisy.px = malloc((size_t)noisy.w * noisy.h);
  for (px = 0; px < (size_t)noisy.w * noisy.h; px++) { seed = seed * 1103515245u + 12345u; noisy.px[px] = (uint8_t)(1 + (seed >> 16) % (unsigned)(npal - 1)); }
  ds.w = 1920; ds.h = 1080; ds.nwin = 1; ds.win[0] = (struct twin){0, 400, 880, 1100, 200}; ds.npal = npal; ds.pal = PAL;
  for (k = 0; k < n; k++) {
   ds.pts = (uint32_t)(k * 3000u + 1000u) * 90u; ds.state = PGS_STATE_EPOCH_START; ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 0, .x = 560, .y = 900};
   ds.has_pds = 1; ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, &noisy, 0}; t_ds(&large, &ds);
   ds.pts += 2000u * 90u; ds.state = PGS_STATE_NORMAL; ds.ncomp = 0; ds.has_pds = 0; ds.nobj = 0; t_ds(&large, &ds);
  }
  CHECK(large.n / n > 64u * 1024u);                  /* every picture set crosses the scan cache */
  add_file("/mnt/usb/sub/large.sup", large.p, large.n);
  loaded_value = 1; new_playback();
  CHECK(!ub_hook_open("/mnt/usb/sub/sub.srt"));
  CHECK(req(UB_SUB_Q_LIST, "/mnt/usb/sub", &st) == UB_OK);
  bd.state.count = 1; bd.state.items[0].kind = UB_KIND_FILE; snprintf(bd.state.items[0].path, sizeof bd.state.items[0].path, "/mnt/usb/sub/large.sup");
  CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/large.sup", &st) == UB_OK);
  for (k = 0; k < 400 && !(ub_pgs_sess.gen == ub_pgs_ctl.gen && ub_pgs_sess.index_done); k++) run_worker();
  CHECK(ub_pgs_sess.index_ok && ub_pgs_sess.n == 2 * n);
  CHECK(ub_pgs_sess.scan_f.seeks == 0 && ub_pgs_sess.scan_f.bytes <= large.n + 64u * 1024u);
  for (k = 0; k < 2 * n; k++) CHECK(ub_pgs_sess.wh[k] == (1920u << 16 | 1080u));
  at(30000);
  ub_pgs_line_ask(961, -1, 0, -1); run_worker(); CHECK(ub_pgs_line_answer(961, &a) && a.ok);
  printf("pgs index of %u sets of %lu KB: no seek, %llu bytes read for %lu, canvas sizes kept from the scan\n", 2 * n,
         (unsigned long)(large.n / n / 1024), (unsigned long long)ub_pgs_sess.scan_f.bytes, (unsigned long)large.n);
  CHECK(ub_hook_close() == 0); run_worker();
  free(noisy.px);
  cases++;
 }
 /* a palette-flagged set with a new canvas size replaces the picture (as the decoder does):
  * the picture's interval ends there; a same-size palette set keeps it */
 {
  static struct tbuf pal;
  static struct timg *im;
  struct tds ds = {0};
  int64_t st0, en0;
  im = img_text(600, 70, 9);
  ds.w = 1920; ds.h = 1080; ds.nwin = 1; ds.win[0] = (struct twin){0, 400, 900, 1100, 120}; ds.npal = npal; ds.pal = PAL;
  ds.pts = 90000; ds.state = PGS_STATE_EPOCH_START; ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 0, .x = 560, .y = 910};
  ds.has_pds = 1; ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, im, 0}; t_ds(&pal, &ds);
  ds.pts = 180000; ds.state = 0; ds.pal_update = 1; ds.pal_id = 0; ds.pds_id = 1; ds.pal = PAL2; ds.nobj = 0; ds.nwin = -1; t_ds(&pal, &ds);   /* same size */
  ds.w = 1280; ds.h = 720; ds.pts = 360000; t_ds(&pal, &ds);                                                                                       /* new size */
  add_file("/mnt/usb/sub/pal.sup", pal.p, pal.n);
  CHECK(!ub_hook_open("/mnt/usb/sub/sub.srt"));
  CHECK(req(UB_SUB_Q_LIST, "/mnt/usb/sub", &st) == UB_OK);
  bd.state.count = 1; bd.state.items[0].kind = UB_KIND_FILE; snprintf(bd.state.items[0].path, sizeof bd.state.items[0].path, "/mnt/usb/sub/pal.sup");
  CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/pal.sup", &st) == UB_OK);
  at(1500);
  CHECK(ub_pgs_sess.index_done && ub_pgs_sess.n == 3);
  CHECK(ub_pgs_line_get(&ub_pgs_sess, 0, &st0, &en0) == 1 && st0 == 90000 && en0 == 360000);
  CHECK(!ub_pgs_line_get(&ub_pgs_sess, 1, &st0, &en0) && !ub_pgs_line_get(&ub_pgs_sess, 2, &st0, &en0));
  free(im->px); free(im);
  cases++;
 }
 /* Cost per display set in sequential playback (decode, LUT8 -> ARGB of the
  * old and new areas, present): 1100x110 two-line subtitles shown and cleared. */
 {
  struct tbuf longsup = {0};
  struct tds ds = {0};
  struct timg *im[4];
  struct timespec t0, t1;
  unsigned k, sets = PGS_BENCH_SETS;
  double ms;
  for (k = 0; k < 4; k++) im[k] = img_text(1100, 110, 40 + k);
  ds.w = 1920; ds.h = 1080; ds.nwin = 1; ds.win[0] = (struct twin){0, 410, 900, 1100, 110}; ds.npal = npal; ds.pal = PAL;
  for (k = 0; k < sets / 2; k++) {
   ds.pts = 90000u * 4 * k + 90000; ds.state = PGS_STATE_EPOCH_START; ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 0, .x = 410, .y = 900};
   ds.has_pds = 1; ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, im[k & 3], 0}; t_ds(&longsup, &ds);
   ds.pts += 90000u * 3; ds.state = 0; ds.ncomp = 0; ds.nobj = 0; ds.has_pds = 0; t_ds(&longsup, &ds);
  }
  add_file("/mnt/usb/sub/long.sup", longsup.p, longsup.n);
  loaded_value = 1; new_playback();
  CHECK(!ub_hook_open("/mnt/usb/sub/sub.srt"));   /* PGS or, after the samples, SRT: SELECT below decides */
  CHECK(req(UB_SUB_Q_LIST, "/mnt/usb/sub", &st) == UB_OK);
  bd.state.count = 1; bd.state.items[0].kind = UB_KIND_FILE; snprintf(bd.state.items[0].path, sizeof bd.state.items[0].path, "/mnt/usb/sub/long.sup");
  CHECK(req(UB_SUB_SELECT, "/mnt/usb/sub/long.sup", &st) == UB_OK);
  at(0);
  CHECK(ub_pgs_sess.index_done && ub_pgs_sess.n == sets);
  clock_gettime(CLOCK_MONOTONIC, &t0);
  for (k = 0; k < sets; k++) at((uint64_t)(k / 2) * 4000 + 1000 + (k & 1) * 3000 + 10);
  clock_gettime(CLOCK_MONOTONIC, &t1);
  ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
  CHECK(screen_blank() && ub_pgs_src.cur == (long)sets - 1);
  printf("pgs mode playback: %u display sets (%.1f MB file), %.3f ms per set (decode + expand + present), index read %llu bytes\n",
         sets, longsup.n / 1048576.0, ms / sets, (unsigned long long)ub_pgs_sess.scan_f.bytes);
  CHECK(ub_hook_close() == 0);
  run_worker();
  for (k = 0; k < 4; k++) { free(im[k]->px); free(im[k]); }
  tb_free(&longsup);
 }
 cases++;
 sol7_publication_test(); cases++;
 g7c_begin_failures(); cases++;
 unlink(play_path); unlink(lock_path); unlink(log_path); unlink(UB_SUB_SELECTION_FILE); rmdir(dir);
 pr16_threads();                 /* last: its threads stay */
 printf("subtitle_pgs_test passed: %u cases; SRT<->SUP switch, schedule, seeks, palette update, sync, display, level, scaling, hooks, bad seek, release, G7c (a session that cannot begin holds no file)\n", cases);
 return 0;
}
