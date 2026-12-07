/* sub_clock.h against stage 1's own estimator (pgs_mode.h ub_pgs_clock,
 * frozen): the same sample streams go into both and every estimate, stamp,
 * playing flag, extrapolated media time and due time must be identical.
 * Streams: 24p and 59.94 Hz media clocks stepping once per output frame,
 * samples every 15-30 ms whose queries take 0-80 ms (read anywhere in them),
 * repeated and older stamps, pauses (imprecise samples), stalls, seeks back
 * and forward, a clock not shared with the stamps.
 *
 * The clock thread's writer (media_clock.h) against TEXT's own clock feed as it was before the one writer
 * (frozen below): the same lane samples and whole-second Draw times, with D = 0 and +-1500 ms, give the same
 * estimate, playing and paused state and the same seeks. Then the published snapshot:
 * the flags, a reader of another playback, a writer stopped in the middle of a write (the reader keeps its
 * previous copy, never one of another playback) and the Draw mailbox's torn write. */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#define UB_PGS_NO_THREAD 1
#define UB_LOG_FILE "/dev/null"
#include "features/subtitles/engines/pgs_mode.h"
#include "platform/log/line.c"   /* the engines' channels (a .c of the test's own, as bdplay_units.h) */
#include "lib/pgs/pgs.c"
#include "hosts/bdplay/sub_clock.h"
#include "hosts/bdplay/media_clock.h"
#include <assert.h>

#define CHECK(c) do { if (!(c)) { printf("sub_clock_test FAILED: %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
static uint64_t sim_ms;
static uint64_t sim_now(void) { return sim_ms; }
static uint32_t rng = 12345;
static uint32_t rnd(uint32_t n) { rng = rng * 1103515245u + 12345u; return (rng >> 8) % n; }

static struct ub_sub_clock c;
static unsigned compared, played, windowed;
static void both(uint64_t ticks, uint64_t stamp, int precise) {
 int r = ub_sc_sample(&c, ticks, stamp, precise, sim_ms);
 (void)r;
 ub_pgs_clock(ticks, stamp, precise);
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 CHECK(c.valid == ub_pgs_ctl.clock_valid);
 CHECK(c.ticks == ub_pgs_ctl.clock_ticks && c.stamp == ub_pgs_ctl.clock_stamp);
 CHECK(c.playing == ub_pgs_ctl.clock_playing && c.nlow == ub_pgs_ctl.clock_nlow);
 CHECK(c.arrived == ub_pgs_ctl.clock_arrived && c.raw == ub_pgs_ctl.clock_raw);
 /* the worker's view at a few later moments: playing after the stall check, media time, due */
 for (unsigned k = 0; k < 3; k++) {
  uint64_t now = sim_ms + rnd(300);
  int playing = ub_pgs_ctl.clock_playing;
  if (playing && (now > ub_pgs_ctl.clock_arrived + UB_PGS_STALE_MS || now > ub_pgs_ctl.clock_stamp + UB_PGS_EXTRAPOLATE_MS)) playing = 0;
  CHECK(playing == ub_sc_playing(&c, now));
  CHECK(ub_pgs_media_pts(ub_pgs_ctl.clock_ticks, ub_pgs_ctl.clock_stamp, playing, 0, now) == ub_sc_pts90(&c, now));
  {
   uint32_t pts = (uint32_t)(ub_pgs_ctl.clock_ticks * 2u) + rnd(900000) - 300000;
   CHECK(ub_pgs_due(pts, ub_pgs_ctl.clock_ticks, ub_pgs_ctl.clock_stamp, 0) == ub_sc_due_ms(&c, pts));
  }
 }
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 compared++; played += c.playing != 0; windowed += c.nlow > 8;
}
/* media time t0 + elapsed, stepped per output frame (period_us), read at a
 * random point in a query of 0..max_q ms; the stamp is the query's middle */
static void stream(uint64_t start_ms, uint64_t dur_ms, uint32_t period_us, unsigned max_q, int64_t media0_ms, int pauses, int seeks) {
 uint64_t t = start_ms;
 int64_t media = media0_ms;
 int paused = 0;
 while (t < start_ms + dur_ms) {
  unsigned gap = 15 + rnd(16), q = max_q ? rnd(max_q + 1) : 0, at = q ? rnd(q + 1) : 0;
  uint64_t read = t + at, frames = read * 1000u / period_us;   /* frame index of the read */
  int64_t m;
  t += gap;
  if (!paused) media += gap;
  if (pauses && !rnd(150)) paused = !paused;
  if (seeks && !rnd(200)) media += rnd(2) ? 60000 : -30000;
  if (media < 0) media = 0;
  m = (int64_t)frames * period_us / 1000 + (media - (int64_t)t);   /* stepped */
  if (m < 0) m = 0;
  sim_ms = t + q;                                                    /* arrival */
  both((uint64_t)m * 45u, t + q / 2, !paused);
  if (!rnd(10)) both((uint64_t)m * 45u, t + q / 2, !paused);         /* the backend hands it over again */
  if (!rnd(40)) { sim_ms += 1; both((uint64_t)m * 45u, t + q / 2 - 5, 1); }   /* an older stamp */
  if (!rnd(97)) { t += 200 + rnd(400); }                             /* a stall */
 }
}
/* ---- TEXT's clock feed before the one writer (text_mode.h ub_text_clock_feed, frozen; D = d_ms) ---- */
static struct {
 struct ub_sub_clock clock;
 int64_t jump_sub, jump_us; int jump_playing, jump_valid;
 uint64_t last_precise_ms; int explicit_pause; unsigned still;
 unsigned epochs; int32_t d_ms;
} old;
static void old_feed(uint64_t ticks, uint64_t stamp, int precise, int coarse, uint64_t now) {
 int r;
 if (coarse && old.last_precise_ms && now - old.last_precise_ms < 1500u) return;
 r = ub_sc_sample(&old.clock, ticks, stamp, precise && !coarse, now);
 if (!coarse) {
  old.last_precise_ms = now;
  if (!precise) { old.explicit_pause = 1; old.still = 0; }
  else { old.explicit_pause = 0; old.still = old.clock.playing ? 0 : old.still + 1; }
 }
 if (r & 1) {
  int64_t sub = ub_sync_sub90(ub_sc_pts90(&old.clock, now), old.d_ms), us = (int64_t)now * 1000;
  int playing = ub_sc_playing(&old.clock, now);
  if (old.jump_valid && ub_ts_jumped(old.jump_sub, old.jump_us, old.jump_playing, sub, us) &&
      (precise || sub < old.jump_sub - 135000 || sub > old.jump_sub + 135000)) old.epochs++;
  old.jump_sub = sub; old.jump_us = us; old.jump_playing = playing; old.jump_valid = 1;
 }
}
static struct ub_mc mc;
static unsigned mc_jumps, w_compared, w_coarse, w_paused, w_seeks;
static void both_w(uint64_t ticks, uint64_t stamp, int precise, int coarse) {
 struct ub_clock_snap s;
 int r = ub_mc_input(&mc, ticks, stamp, precise, coarse, sim_ms);
 old_feed(ticks, stamp, precise, coarse, sim_ms);
 if (r & UB_MC_JUMP) mc_jumps++;
 (void)ub_mc_publish(&mc, sim_ms);
 CHECK(mc_jumps == old.epochs);
 CHECK(!ub_mc_read(&s, mc.play_gen));
 CHECK(!!(s.flags & UB_CLK_VALID) == !!old.clock.valid);
 if (old.clock.valid) {
  CHECK(ub_clk_u64(s.ticks_lo, s.ticks_hi) == old.clock.ticks && ub_clk_u64(s.stamp_lo, s.stamp_hi) == old.clock.stamp);
  CHECK(!!(s.flags & UB_CLK_PLAYING) == !!old.clock.playing);
  CHECK(!!(s.flags & UB_CLK_PAUSED) == (old.explicit_pause || old.still >= 2));
  for (unsigned k = 0; k < 3; k++) {
   uint64_t now = sim_ms + rnd(300);
   int64_t pts = (int64_t)(old.clock.ticks * 2u) + rnd(900000) - 300000;
   CHECK(ub_clk_playing(&s, now) == ub_sc_playing(&old.clock, now));
   CHECK(ub_clk_pts90(&s, now) == ub_sc_pts90(&old.clock, now));
   CHECK(ub_clk_due_ms(&s, pts) == ub_sc_due_ms(&old.clock, pts));
  }
  w_paused += (s.flags & UB_CLK_PAUSED) != 0;
 }
 w_compared++; w_coarse += coarse != 0;
}
/* lane samples every 15-30 ms (paused ones imprecise), gaps without the lane (precision off, a stalled
 * lane) where only the Draw's whole seconds come, seeks of both sizes */
static void stream_w(uint64_t start_ms, uint64_t dur_ms, int64_t media0_ms, int32_t d_ms) {
 uint64_t t = start_ms, next_draw = start_ms, lane_off_until = 0;
 int64_t media = media0_ms;
 int paused = 0;
 old.d_ms = d_ms;
 while (t < start_ms + dur_ms) {
  unsigned gap = 15 + rnd(16), q = rnd(60);
  t += gap;
  if (!paused) media += gap;
  if (!rnd(150)) paused = !paused;
  if (!rnd(250)) { media += rnd(2) ? 60000 : -30000; w_seeks++; }
  if (!rnd(300)) media += rnd(2) ? 800 : -700;                   /* a small jump: within the Draw's tolerance */
  if (!rnd(120)) lane_off_until = t + 1000 + rnd(3000);           /* no lane for a while */
  if (media < 0) media = 0;
  while (next_draw <= t) {                                         /* the firmware's Draw, once a second */
   sim_ms = next_draw;
   both_w((uint64_t)(media / 1000) * 45000u, next_draw, 0, 1);
   next_draw += 1000;
  }
  if (t < lane_off_until) continue;
  sim_ms = t + q;
  both_w((uint64_t)media * 45u, t + q / 2, !paused, 0);
  if (!rnd(10)) both_w((uint64_t)media * 45u, t + q / 2, !paused, 0);   /* handed over again */
 }
}
static void writer_cases(void) {
 struct ub_clock_snap s, keep;
 uint32_t d[3], seen = 0;
 memset(&mc, 0, sizeof mc); memset(&old, 0, sizeof old);
 ub_sc_reset(&old.clock); ub_mc_reset(&mc, 7);
 sim_ms = 1000000;
 CHECK(ub_mc_read(&s, 7) == -1);                                   /* nothing published yet */
 stream_w(1000000, 200000, 3000000, 0);
 stream_w(1300000, 200000, 6000000, 1500);
 stream_w(1600000, 200000, 9000000, -1500);
 CHECK(w_coarse > 100 && w_paused > 100 && w_seeks > 5 && mc_jumps >= 5);
 /* FRESH is judged at publication */
 ub_mc_reset(&mc, 8); sim_ms = 2000000;
 (void)ub_mc_input(&mc, 45000000, 1999990, 1, 0, sim_ms); (void)ub_mc_publish(&mc, sim_ms);
 CHECK(!ub_mc_read(&s, 8) && (s.flags & (UB_CLK_VALID | UB_CLK_PRECISE | UB_CLK_FRESH)) == (UB_CLK_VALID | UB_CLK_PRECISE | UB_CLK_FRESH));
 CHECK(ub_mc_publish(&mc, sim_ms + 200) && !ub_mc_read(&s, 8) && !(s.flags & UB_CLK_FRESH));
 CHECK(!ub_mc_publish(&mc, sim_ms + 300));                         /* unchanged: nothing written */
 /* a reader of another playback gets nothing, not even its own older copy */
 keep = s;
 CHECK(ub_mc_read(&s, 9) == -1 && !s.flags && !s.gen);
 /* the writer stopped between the halves of a write: 3 tries, then the reader's previous copy of its own
  * playback; another playback's previous copy is never returned */
 s = keep;
 ub_seq_write_begin(&ub_mc_pub.seq);
 CHECK(ub_mc_read(&s, 8) == 1 && !memcmp(&s, &keep, sizeof s));
 CHECK(ub_mc_read(&s, 9) == -1 && !s.flags);
 memset(&s, 0, sizeof s); CHECK(ub_mc_read(&s, 8) == -1);         /* no previous copy to keep */
 ub_seq_write_end(&ub_mc_pub.seq);
 CHECK(!ub_mc_read(&s, 8) && !memcmp(&s, &keep, sizeof s));
 /* a new playback: gen + 1, nothing valid */
 ub_mc_reset(&mc, 9);
 CHECK(ub_mc_publish(&mc, sim_ms) && !ub_mc_read(&s, 9) && !(s.flags & UB_CLK_VALID) && s.gen == keep.gen + 1);
 /* the Draw mailbox: one post taken once; a post in the middle of its write is taken after it */
 CHECK(!ub_mc_draw_take(&seen, d));
 ub_mc_draw_post(9, 1234, 777);
 CHECK(ub_mc_draw_take(&seen, d) && d[0] == 9 && d[1] == 1234 && d[2] == 777);
 CHECK(!ub_mc_draw_take(&seen, d));
 ub_seq_write_begin(&ub_mc_draw_box.seq);
 ub_mc_draw_box.w[1] = 1235;
 CHECK(!ub_mc_draw_take(&seen, d));
 ub_mc_draw_box.w[2] = 1777;
 ub_seq_write_end(&ub_mc_draw_box.seq);
 CHECK(ub_mc_draw_take(&seen, d) && d[1] == 1235 && d[2] == 1777);
}
int main(void) {
 ub_pgs_now_hook = sim_now;
 ub_sc_reset(&c);
 pthread_mutex_lock(&ub_pgs_ctl.lock); ub_pgs_ctl.clock_valid = 0; ub_pgs_ctl.clock_late_min = 0xffffffffu; pthread_mutex_unlock(&ub_pgs_ctl.lock);
 stream(10000, 60000, 41708, 80, 5000000, 0, 0);   /* 24p, queries up to 80 ms */
 stream(80000, 60000, 16683, 80, 9000000, 0, 0);   /* 59.94 Hz */
 stream(150000, 120000, 41708, 30, 1000000, 1, 1); /* pauses and seeks */
 stream(300000, 60000, 16683, 0, 7000000, 1, 1);
 /* a test clock not shared with the stamps (arrival before the stamp) */
 sim_ms = 5;
 both(45000, 900000, 1); both(45900, 900020, 1);
 /* session restart: both reset */
 ub_sc_reset(&c);
 pthread_mutex_lock(&ub_pgs_ctl.lock); ub_pgs_ctl.clock_valid = 0; pthread_mutex_unlock(&ub_pgs_ctl.lock);
 sim_ms = 400000;
 stream(400000, 30000, 41708, 80, 100000, 0, 0);
 CHECK(played > compared / 2 && windowed > compared / 3);
 writer_cases();
 printf("sub_clock_test passed: %u samples (%u playing, %u with a lower-bound window), sub_clock.h identical to stage 1's ub_pgs_clock (estimate, stamp, playing, window, media time, due); the clock thread's writer identical to TEXT's former feed over %u inputs (%u whole seconds, %u paused, %u seeks, D 0 and +-1500 ms); snapshot flags, another playback's reader, a stopped writer, the Draw mailbox (PR19)\n", compared, played, windowed, w_compared, w_coarse, w_paused, mc_jumps);
 return 0;
}
