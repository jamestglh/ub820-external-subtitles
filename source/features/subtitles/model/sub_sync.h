/* The subtitle synchronization D, in ms, and its one transformation, for
 * every engine Helper drives: TEXT, PGS stage 1, the experimental apl_bdv ring.
 *
 *   subtitle time = title time + D
 *
 * D > 0 shows the subtitles earlier (as the native sync did), D < 0 later.
 * D is clamped to +-5 min (UB_SYNC_MAX_MS); the UI steps it by 10 ms. Times
 * are 90 kHz ticks. A change of D is a new epoch (TEXT) or generation (PGS,
 * the ring): what was planned for the old D is not current any more.
 *
 * The "line now" rule is here too: the
 * D, on the 10 ms grid, that puts the title time inside a chosen cue.
 *
 * Pure; no division helper on ARM (exact reciprocal multiplications). */
#ifndef UB_SUB_SYNC_H
#define UB_SUB_SYNC_H
#include <stdint.h>

#define UB_SYNC_MAX_MS 300000          /* +-5 min */
#define UB_SYNC_STEP_MS 10
#define UB_SYNC_TICKS_PER_MS 90

static inline int32_t ub_sync_clamp_ms(int64_t ms) {
 return ms > UB_SYNC_MAX_MS ? UB_SYNC_MAX_MS : ms < -UB_SYNC_MAX_MS ? -UB_SYNC_MAX_MS : (int32_t)ms;
}
/* D as 90 kHz ticks */
static inline int64_t ub_sync_ticks90(int32_t d_ms) { return (int64_t)d_ms * UB_SYNC_TICKS_PER_MS; }
static inline int64_t ub_sync_sub90(int64_t title90, int32_t d_ms) { return title90 + ub_sync_ticks90(d_ms); }
static inline int64_t ub_sync_title90(int64_t sub90, int32_t d_ms) { return sub90 - ub_sync_ticks90(d_ms); }
/* the old whole-second sync (play_dat b3, OPTIONS selector 4) as D */
static inline int32_t ub_sync_from_seconds(int32_t s) { return ub_sync_clamp_ms((int64_t)s * 1000); }

/* D with its generation: every change gets a new, nonzero generation. */
struct ub_sync { int32_t ms; uint32_t gen; };
/* 1 when D changed (and gen moved) */
static inline int ub_sync_set(struct ub_sync *s, int64_t ms) {
 int32_t v = ub_sync_clamp_ms(ms);
 if (s->gen && v == s->ms) return 0;
 s->ms = v;
 if (!++s->gen) s->gen = 1;
 return 1;
}

/* x / 90 and x / 10 for 0 <= x < 2^31, exact (checked exhaustively in sub_sync_test) */
static inline uint32_t ub_sync_div90(uint32_t x) { return (uint32_t)(((uint64_t)x * 0xB60B60B7ull) >> 38); }
static inline uint32_t ub_sync_div10(uint32_t x) { return (uint32_t)(((uint64_t)x * 0xCCCCCCCDull) >> 35); }

/* Line now: the D on the 10 ms grid nearest to "the title time at the cue's
 * start" that still lands inside [start90, end90) (end90 < 0: open), i.e. the
 * smallest grid D with title90 + D >= start90, so a paused picture is not left
 * just before the cue. 0 and *d_ms, or -1 (no such D within +-5 min, or the
 * cue too short to hold a grid point). */
static inline int ub_sync_for_cue(int64_t title90, int64_t start90, int64_t end90, int32_t *d_ms) {
 int64_t delta = start90 - title90, d;
 uint32_t a, ms;
 if (delta > (int64_t)UB_SYNC_MAX_MS * 90 || delta < -(int64_t)UB_SYNC_MAX_MS * 90) return -1;
 /* ceil(delta / 900) * 10 ms, for either sign */
 if (delta >= 0) { a = (uint32_t)delta; ms = ub_sync_div90(a + 899u); ms = ub_sync_div10(ms) * 10u; d = ms; }
 else { a = (uint32_t)-delta; ms = ub_sync_div90(a); ms = ub_sync_div10(ms) * 10u; d = -(int64_t)ms; }
 if (title90 + ub_sync_ticks90((int32_t)d) < start90) d += UB_SYNC_STEP_MS;   /* the negative branch truncated toward 0 */
 if (d > UB_SYNC_MAX_MS || d < -UB_SYNC_MAX_MS) return -1;
 if (end90 >= 0 && title90 + ub_sync_ticks90((int32_t)d) >= end90) return -1;
 *d_ms = (int32_t)d;
 return 0;
}
/* "Last line now" / "Next line now": with
 * s = title + D now, next is the earliest cue start after s, last the latest
 * start at or before s, or, for a repeated RED, the latest start strictly
 * before `anchor` (the start of the RED the D owner applied last in this D
 * generation; -1: none, a first RED); equal starts are one cue. get(ctx, i)
 * gives cue i's [start, end) (end < 0: open) or 0 for a cue that has no
 * picture (a clear, a palette-only set); cues may come in any order (the PGS
 * index can be non-monotonic), so the scan is linear. 0 and the cue, or -1. */
static inline int ub_sync_line_pick(int dir, int64_t s90, int64_t anchor, uint32_t n, int (*get)(void *ctx, uint32_t i, int64_t *st, int64_t *en),
                                    void *ctx, int64_t *start, int64_t *end) {
 uint32_t i;
 int found = 0;
 int64_t best = 0, best_end = -1, st, en;
 for (i = 0; i < n; i++) {
  if (!get(ctx, i, &st, &en)) continue;
  if (dir > 0 ? st <= s90 : anchor >= 0 ? st >= anchor : st > s90) continue;
  if (!found || (dir > 0 ? st < best : st > best)) { best = st; best_end = en; found = 1; }
  else if (st == best && (en < 0 || (best_end >= 0 && en > best_end))) best_end = en;   /* equal starts: one cue, the longest */
 }
 if (!found) return -1;
 *start = best; *end = best_end;
 return 0;
}
/* The D that shows a cue picked at the compensated title time t_k (title minus
 * the reaction K while playing) and that still shows it at the actual title
 * time (a cue shorter than K has gone by then): 0 and *d_ms, or -1. */
static inline int ub_sync_for_cue_now(int64_t title90, int64_t comp90, int64_t start90, int64_t end90, int32_t *d_ms) {
 int32_t d;
 if (ub_sync_for_cue(comp90, start90, end90, &d)) return -1;
 if (end90 >= 0 && title90 + ub_sync_ticks90(d) >= end90) return -1;
 *d_ms = d;
 return 0;
}
/* A request from the UI (through the D owner) and the engine's answer. The
 * request names the session and D generation it was asked in (filled by the
 * engine's ask); the engine answers only from an index of that session and
 * only while that D is in effect, and the owner applies the answer only while
 * its own session and D generation are still those (a new file or a D change
 * meanwhile, even away and back: dropped). */
struct ub_line_req { uint32_t seq; int dir; int32_t k_ms; uint32_t session, sync_gen; int64_t anchor90; };
/* start90: the chosen cue's start, which the owner keeps as the next RED's
 * anchor once it applies d_ms */
struct ub_line_ans { uint32_t seq; int ok; int32_t d_ms, base_ms; uint32_t session, sync_gen; int64_t start90; };
/* One engine's session and D in one snapshot (the Helper core's
 * line_engine_now: ub_text_engine_now, ub_pgs_engine_now), instead of
 * reading the engines' control blocks. line_ready: Last/Next line now can
 * work (TEXT: cues scheduled; PGS: the index is complete and in PTS order).
 *
 * Readiness (the core's receipt), all of this session (`session`):
 *  ready     its file was read and accepted (TEXT: parsed and the style
 *            resolved; PGS: opened, a PGS header, its memory). Independent of
 *            display Off and of the window, and it stays set if the window
 *            fails later (then fail_code says WINDOW). PGS does not wait for
 *            the whole index: line_ready is that.
 *  cues      TEXT: the file's cues once ready (0: a valid file without
 *            subtitles); PGS: the display sets indexed so far (0 allowed
 *            while indexing). 0 while not ready.
 *  fail_code UB_ENGINE_FAIL_* while `failed`, else NONE. The engines only
 *            report it: the controller owns the single silent retry. */
enum ub_engine_fail {
 UB_ENGINE_FAIL_NONE = 0,
 UB_ENGINE_FAIL_FILE,      /* cannot open or read the file */
 UB_ENGINE_FAIL_SIZE,      /* the file is over the engine's limit (TEXT 4 MiB) */
 UB_ENGINE_FAIL_PARSE,     /* malformed or not subtitles (TEXT: no timing line in a non-blank file,
                            * an encoding it cannot read; PGS: no PGS segment header at 0) */
 UB_ENGINE_FAIL_MEMORY,    /* no memory for the file, the parse or the session */
 UB_ENGINE_FAIL_LIBRARY,   /* the handoff, the .so, its ABI, engine_create, the platform's file calls */
 UB_ENGINE_FAIL_STYLE,     /* not even Classic resolved (TEXT) */
 UB_ENGINE_FAIL_WINDOW,    /* the DAVEX window or buffer could not be opened */
 UB_ENGINE_FAIL_END        /* appended only above it; its readers list it */
};
struct ub_engine_now {
 uint32_t session, sync_gen;  /* the session (engine generation) and D's generation */
 int32_t sync_ms;             /* D */
 int active;                  /* a session is wanted */
 int owned;                   /* D has an owner (set in ms): the record's seconds are not D */
 int line_ready;
 int failed;                  /* this session failed for good (its window, its file): the core says Reload */
 int ready;                   /* see above */
 uint32_t cues;
 int fail_code;               /* UB_ENGINE_FAIL_* */
 /* appended, both of this session and 0 while not ready: */
 uint32_t content;            /* enum ub_content (subtitle_ops.h): TEXT EMPTY, COMPLETE or PARTIAL (cues, lost); PGS
                               * UNKNOWN while indexing, then EMPTY, COMPLETE, TRUNCATED or PARTIAL */
 uint32_t usable;             /* what the controller classifies by: TEXT its cues; PGS the indexed sets that
                               * are complete and draw an object (never cues, which counts every entry) */
 /* appended: what of the file's content will not show as written (UB_LOST_*), 0 while not
  * ready and for PGS; TEXT's content is then PARTIAL (it has cues) */
 uint32_t lost;
};
#define UB_LOST_SKIPPED  1u   /* cues or text that cannot show: end not after start, or text in no cue (a broken timing line after a blank) */
#define UB_LOST_CUT      2u   /* text over a limit (lines, bytes, cues): cut or dropped */
#define UB_LOST_REPLACED 4u   /* bytes not valid in the file's encoding, shown as U+FFFD */
#define UB_LOST_NOFONT   8u   /* characters no font of the look has, shown as a box */
#define UB_LOST_RTL      16u  /* Hebrew or Arabic, shown left to right (no bidi yet) */
#endif
