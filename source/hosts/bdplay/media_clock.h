/* The one media clock of apl_meda_bdplay with Helper. Stock firmware
 * has only the whole-second play time its ESL Draw receives; with Helper the clock lane also brings 45 kHz
 * samples from apl_bdv (platform/bus/clock/).
 *
 * One writer: the clock thread (hosts/bdplay/clock.c, the only unit that includes this header) owns struct ub_mc: the estimator (sub_clock.h,
 * unchanged math), the admission rules for its two inputs and seek detection. It publishes one struct
 * ub_clock_snap (features/subtitles/model/sub_present.h) through the single-writer sequence lock of
 * platform/os/seqlock.h. Readers (TEXT through its platform, later every source through ub_clock_ops.snapshot) copy it
 * with ub_mc_read and never write it.
 *
 * Inputs and their rules (the rules TEXT applied to its own copy before, now applied once):
 *   - a clock-lane sample (ub_mc_input, coarse 0): precise unless the source reported its PCE pause; a
 *     repeated or older stamp changes nothing (sub_clock.h). Pause by the samples: the PCE pause flag, or
 *     precise samples standing still twice in a row; a stall (samples late) is not a pause;
 *   - a whole-second Draw time (coarse 1): used only when no lane sample arrived for UB_MC_COARSE_HOLD_MS, so
 *     it never rewinds a held precise position. The Draw hook hands it over through a 3-word mailbox (the
 *     same sequence lock; the stock Draw caller is the only writer) and wakes the clock thread.
 * A seek is a jump of media time against the expected course (text_sched.h's ub_ts_jumped; on whole seconds
 * only beyond UB_MC_COARSE_JUMP90): gen + 1. A new playback (ub_mc_reset) is gen + 1 and a new play_gen.
 *
 * Pure apart from the published words: no lock, no platform call, no division helper. */
#ifndef UB_MEDIA_CLOCK_H
#define UB_MEDIA_CLOCK_H
#include <stdint.h>
#include <string.h>
#include "hosts/bdplay/sub_clock.h"
#include "platform/os/seqlock.h"
#include "features/subtitles/model/sub_present.h"
#include "features/subtitles/engines/text_sched.h"
#include "features/subtitles/engines/clock_rec.h"

#define UB_MC_COARSE_HOLD_MS 1500u   /* a whole-second time is not used within this long of a lane sample */
#define UB_MC_COARSE_JUMP90 135000   /* a jump seen on whole seconds must also exceed 1.5 s */
#define UB_MC_SNAP_WORDS (sizeof(struct ub_clock_snap) / 4u)

/* The writer's state (the clock thread only; tests reset it with ub_mc_reset). */
struct ub_mc {
 struct ub_sub_clock est;
 uint32_t gen, play_gen;
 uint64_t last_lane_ms;      /* arrival of the last lane sample (paused or not), 0 none */
 int explicit_pause;         /* the last lane sample carried the source's pause */
 unsigned still;             /* precise samples in a row that did not move */
 int precise_anchor;         /* the estimate's anchor came from a lane sample */
 int64_t jump_pts, jump_us;  /* the last observation for seek detection (90 kHz media time, us) */
 int jump_playing, jump_valid;
 uint64_t run_ms;            /* the stamp the current run of continuous playback started at, 0 none */
 struct ub_clock_snap last;  /* the last published snapshot */
 int published;
};

/* The published snapshot and the Draw mailbox ({play_gen, seconds, low 32 bits of the monotonic ms}). */
static struct { uint32_t seq; uint32_t w[UB_MC_SNAP_WORDS]; } ub_mc_pub;
static struct { uint32_t seq; uint32_t w[3]; } ub_mc_draw_box;

/* A new playback (or the process start): nothing known, gen + 1. */
static inline void ub_mc_reset(struct ub_mc *m, uint32_t play_gen) {
 uint32_t gen = m->gen + 1u;
 struct ub_clock_snap last = m->last;
 int published = m->published;
 memset(m, 0, sizeof *m);
 ub_sc_reset(&m->est);
 m->gen = gen ? gen : 1u; m->play_gen = play_gen;
 m->last = last; m->published = published;
}

#define UB_MC_MOVED 1   /* the estimate or its stamp changed */
#define UB_MC_RAW 2     /* the raw media time changed */
#define UB_MC_JUMP 4    /* a seek: gen + 1 */
/* One input at monotonic ms now. ticks: 45 kHz media time read at stamp. precise: a lane sample without the
 * source's pause. coarse: a whole-second Draw time. Returns UB_MC_* bits, 0 when nothing changed. */
static inline int ub_mc_input(struct ub_mc *m, uint64_t ticks, uint64_t stamp, int precise, int coarse, uint64_t now) {
 int r, out;
 if (coarse && m->last_lane_ms && now - m->last_lane_ms < UB_MC_COARSE_HOLD_MS) return 0;
 r = ub_sc_sample(&m->est, ticks, stamp, precise && !coarse, now);
 out = r & (UB_MC_MOVED | UB_MC_RAW);
 if (!coarse) {
  m->last_lane_ms = now;
  if (!precise) { m->explicit_pause = 1; m->still = 0; }
  else { m->explicit_pause = 0; m->still = m->est.playing ? 0 : m->still + 1; }
 }
 if (r & 1) {
  int64_t pts = ub_sc_pts90(&m->est, now), us = (int64_t)now * 1000;
  int playing = ub_sc_playing(&m->est, now);
  m->precise_anchor = !coarse;
  if (m->jump_valid && ub_ts_jumped(m->jump_pts, m->jump_us, m->jump_playing, pts, us) &&
      (precise || pts < m->jump_pts - UB_MC_COARSE_JUMP90 || pts > m->jump_pts + UB_MC_COARSE_JUMP90)) {
   if (!++m->gen) m->gen = 1;
   out |= UB_MC_JUMP;
  }
  m->jump_pts = pts; m->jump_us = us; m->jump_playing = playing; m->jump_valid = 1;
 }
 if (!m->est.valid || !m->est.playing) m->run_ms = 0;
 else if (!m->run_ms) m->run_ms = m->est.stamp ? m->est.stamp : 1;
 return out;
}

/* The snapshot of the writer's state at monotonic ms now (FRESH is judged at now). */
static inline void ub_mc_snap(const struct ub_mc *m, uint64_t now, struct ub_clock_snap *s) {
 ub_sc_anchor(&m->est, s);
 s->gen = m->gen; s->play_gen = m->play_gen;
 if (!m->est.valid) { s->flags = 0; return; }
 if (m->precise_anchor) s->flags |= UB_CLK_PRECISE;
 if (now < m->est.arrived + UB_SC_STALE_MS && now < m->est.stamp + UB_SC_EXTRAPOLATE_MS) s->flags |= UB_CLK_FRESH;
 if (m->explicit_pause || m->still >= 2) s->flags |= UB_CLK_PAUSED;
 s->run_lo = (uint32_t)m->run_ms; s->run_hi = (uint32_t)(m->run_ms >> 32);
}
/* Publishes the snapshot at now if it differs from the last one. 1 published, 0 unchanged. */
static inline int ub_mc_publish(struct ub_mc *m, uint64_t now) {
 struct ub_clock_snap s;
 uint32_t w[UB_MC_SNAP_WORDS];
 ub_mc_snap(m, now, &s);
 if (m->published && !memcmp(&s, &m->last, sizeof s)) return 0;
 memcpy(w, &s, sizeof w);
 ub_seq_write(&ub_mc_pub.seq, ub_mc_pub.w, w, UB_MC_SNAP_WORDS);
 m->last = s; m->published = 1;
 return 1;
}

/* A reader's copy for the playback play_gen. *io holds the reader's previous stable copy (all zero at
 * first). 0: a new stable copy in *io; 1: the writer was busy for every try, *io (of play_gen) kept;
 * -1: nothing for play_gen (none published, another playback's copy, or no previous copy to keep): *io
 * zeroed. A copy of another playback is never returned, the reader's own previous one included. */
static inline int ub_mc_read(struct ub_clock_snap *io, uint32_t play_gen) {
 uint32_t w[UB_MC_SNAP_WORDS];
 int rc = ub_seq_read(&ub_mc_pub.seq, ub_mc_pub.w, w, UB_MC_SNAP_WORDS, 0);
 if (!rc) {
  struct ub_clock_snap s;
  memcpy(&s, w, sizeof s);
  if (s.play_gen == play_gen) { *io = s; return 0; }
 } else if (rc == -2 && io->play_gen == play_gen && (io->flags & UB_CLK_VALID)) return 1;
 memset(io, 0, sizeof *io);
 return -1;
}

/* The clock thread's record of an accepted lane sample for the clock recording (clock_rec.h UB_CLOCK_REC,
 * experiment clock_rec): the 64-byte ub_pc_record rebuilt from the accepted state, once per new sample. */
#ifdef UB_EXPERIMENT_CLOCK_REC
#include "platform/bus/clock/precision_clock.h"
static void ub_mc_rec_lane(const struct ub_pc_state *st, uint64_t nonce, uint64_t now) {
 static uint32_t sequence; static uint64_t mono, last_nonce;
 struct ub_pc_record r;
 if (!st->have_packet || (st->sequence == sequence && st->monotonic_ms == mono && nonce == last_nonce)) return;
 ub_pc_pack(&r, st->pid, st->instance, st->sequence, nonce, 0, st->monotonic_ms, st->ticks, st->valid);
 if (st->paused) r.flags |= UB_PC_PAUSED;
 r.native_generation = st->native_generation;
 UB_CLOCK_REC(UB_CREC_LANE, &r, sizeof r, now);
 sequence = st->sequence; mono = st->monotonic_ms; last_nonce = nonce;
}
#else
#define ub_mc_rec_lane(st, nonce, now) ((void)sizeof(st), (void)sizeof(nonce), (void)sizeof(now))
#endif

/* The Draw hook (the stock Draw caller, one thread): hands over its whole second. */
static inline void ub_mc_draw_post(uint32_t play_gen, uint32_t seconds, uint32_t mono_lo) {
 uint32_t w[3] = {play_gen, seconds, mono_lo};
 ub_seq_write(&ub_mc_draw_box.seq, ub_mc_draw_box.w, w, 3);
}
/* The clock thread: 1 a post newer than *seen ({play_gen, seconds, mono_lo} in out), else 0. A post being
 * written is taken at the wake its writer sends after it. */
static inline int ub_mc_draw_take(uint32_t *seen, uint32_t out[3]) {
 uint32_t seq;
 if (ub_seq_read(&ub_mc_draw_box.seq, ub_mc_draw_box.w, out, 3, &seq) || seq == *seen) return 0;
 *seen = seq;
 return 1;
}
#endif
