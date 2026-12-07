/* The subtitle presentation contract: types shared by the sources (TEXT, PGS stage 1), the presenter of
 * apl_meda_bdplay (DAVEX on UCDD 0x333) and an experimental presenter in apl_bdv (IOSDC on plane 0x10).
 * Types only: no platform call, no lock, no state (shared by the presenter
 * and the engines).
 *
 *   ub_source   what changes when, and the pixels of a frame; called only on the presenter's thread
 *   ub_clock    media time and the output, read from snapshots that one writer publishes
 *   ub_present  a backend: DAVEX (bdplay) or IOSDC (apl_bdv)
 *
 * Every operations table starts with `size` (bytes the provider filled); tables only grow at the end,
 * and a caller checks UB_OPS_HAS before it uses an operation added later.
 *
 * Interface rules:
 *   - the presenter owns clearing and the transparent value (0x00000000 on ARGB32, index 0xFF on LUT8);
 *     sources draw with flags 0;
 *   - surface lifetime: begin() hands out one surface, then exactly one submit() or abort();
 *   - no source operation blocks or takes any lock but its own engine's, briefly, never across a call
 *     back into the presenter;
 *   - a source frees frame memory only in its own FREE slots; release() returns every slot the presenter
 *     holds, after which the presenter never touches the source's memory again;
 *   - palettes carry their colorimetry; HDR handling belongs to the backend. */
#ifndef UB_SUB_PRESENT_H
#define UB_SUB_PRESENT_H
#include <stddef.h>
#include <stdint.h>

#define UB_CANVAS_W 1920u
#define UB_CANVAS_H 1080u
#define UB_MAX_RECTS 4u
#define UB_TRANSPARENT_LUT8 0xFFu

struct ub_rect {uint16_t x,y,w,h;};

enum ub_format {UB_FORMAT_ARGB32=0,UB_FORMAT_LUT8=1};
/* A surface the presenter hands out in begin(): the back buffer, already cleared over the dirty
 * rectangles. */
struct ub_surface {uint8_t *pixels;uint32_t stride,width,height;enum ub_format format;};

enum ub_colorimetry {UB_BT709=0,UB_BT601=1};
/* 256 entries, each 0xAAYYCbCr as the IOSDC CLUT stores it ([Cr, Cb, Y, A] bytes). */
struct ub_palette {uint32_t ycbcra[256];enum ub_colorimetry colorimetry;uint8_t level,transparent_index;};

struct ub_present_caps {
 uint32_t size;
 uint32_t formats;            /* bit per enum ub_format */
 uint32_t buffers;            /* 2 for both backends */
 uint32_t max_rects;
 uint32_t timing;             /* UB_TIMING_* */
 uint32_t palette_only;       /* 1: a palette can change without pixels */
 uint8_t transparent_index;
};
enum {UB_TIMING_SEND=0,       /* DAVEX: the presenter sends; the X server presents */
      UB_TIMING_LATCH=1};     /* IOSDC: a latched flip at a known vsync */

struct ub_present_ops {
 uint32_t size;
 int (*caps)(void *p,struct ub_present_caps *out);
 int (*open)(void *p);
 int (*close)(void *p);
 int (*begin)(void *p,const struct ub_rect *dirty,unsigned n,struct ub_surface *out);
 int (*set_palette)(void *p,const struct ub_palette *pal);
 int (*submit)(void *p,const struct ub_rect *r,unsigned n,int64_t target_frame,int palette_only,uint32_t image_id);
 int (*landed)(void *p,int *stage,int64_t *frame,int64_t *mono_us);
 int (*show)(void *p,int on);
 int (*abort)(void *p);
};
enum {UB_LANDED_NONE=0,UB_LANDED_ACCEPTED=1,UB_LANDED_CONSUMED=2,UB_LANDED_VISIBLE=3};

enum ub_play_state {UB_STOP=0,UB_PLAY=1,UB_PAUSE=2,UB_STILL=3};
struct ub_clock_now {int64_t title90;enum ub_play_state state;uint32_t age_ms;int64_t mono_us;};

/* ---- appended: one clock estimator, one output-profile observer ---- */

/* A copy of the clock's published snapshot. Every field a u32 (the publisher's
 * seqlock copies u32 words); 64-bit values as lo/hi halves. */
struct ub_clock_snap {
 uint32_t gen;                /* +1 on invalidation: playback change, seek jump, precision off/on */
 uint32_t play_gen;           /* the playback generation the anchor belongs to; a reader
                               * never uses a copy of another playback, its own cached one included */
 uint32_t flags;              /* UB_CLK_* below, each fact on its own */
 uint32_t ticks_lo, ticks_hi; /* the estimate, 45 kHz media time ... */
 uint32_t stamp_lo, stamp_hi; /* ... at this monotonic ms */
 uint32_t arrived_lo, arrived_hi;   /* monotonic ms the newest sample arrived */
 uint32_t run_lo, run_hi;     /* monotonic ms the current run of continuous playback started */
 uint32_t reserved;           /* 0 */
};
#define UB_CLK_VALID   0x01u  /* an estimate exists */
#define UB_CLK_PRECISE 0x02u  /* provenance: anchored on a 45 kHz clock-lane sample (else whole-second Draw) */
#define UB_CLK_FRESH   0x04u  /* at publication: arrival age < 120 ms and stamp age < 250 ms */
#define UB_CLK_PLAYING 0x08u  /* motion: precise samples advancing at about real time */
#define UB_CLK_PAUSED  0x10u  /* explicit pause: the source's PCE pause, or precise samples standing still twice */
#define UB_CLK_STALE_MS 120u        /* = UB_SC_STALE_MS (hosts/bdplay/sub_clock.h) */
#define UB_CLK_EXTRAPOLATE_MS 250u  /* = UB_SC_EXTRAPOLATE_MS */

static inline uint64_t ub_clk_u64(uint32_t lo, uint32_t hi) { return (uint64_t)hi << 32 | lo; }
/* ub_sc_playing on a snapshot: motion, and neither the sample nor the estimate too old at now. */
static inline int ub_clk_playing(const struct ub_clock_snap *s, uint64_t now_ms) {
 return (s->flags & (UB_CLK_VALID | UB_CLK_PLAYING)) == (UB_CLK_VALID | UB_CLK_PLAYING) &&
        now_ms <= ub_clk_u64(s->arrived_lo, s->arrived_hi) + UB_CLK_STALE_MS &&
        now_ms <= ub_clk_u64(s->stamp_lo, s->stamp_hi) + UB_CLK_EXTRAPOLATE_MS;
}
/* ub_sc_pts90 on a snapshot: media time at now as 90 kHz, extrapolated while playing. */
static inline int64_t ub_clk_pts90(const struct ub_clock_snap *s, uint64_t now_ms) {
 uint64_t stamp = ub_clk_u64(s->stamp_lo, s->stamp_hi);
 int64_t pts = (int64_t)(ub_clk_u64(s->ticks_lo, s->ticks_hi) * 2u);
 if (ub_clk_playing(s, now_ms) && now_ms > stamp)
  pts += (int64_t)((now_ms - stamp > UB_CLK_EXTRAPOLATE_MS ? UB_CLK_EXTRAPOLATE_MS : now_ms - stamp) * 90u);
 return pts;
}
/* The one implementation of the estimator's arithmetic: hosts/bdplay/sub_clock.h's ub_sc_pts90/ub_sc_due_ms
 * become wrappers of these (hosts may include features). */
static inline uint32_t ub_clk_udiv(uint32_t n, uint32_t d) {   /* d != 0; no __aeabi_uidiv in payloads */
 uint32_t q = 0, r = 0;
 int i;
 for (i = 31; i >= 0; i--) { r = (r << 1) | ((n >> i) & 1u); if (r >= d) { r -= d; q |= 1u << i; } }
 return q;
}
/* ub_sc_due_ms on a snapshot: monotonic ms at which media time reaches pts90 at normal speed. */
static inline int64_t ub_clk_due_ms(const struct ub_clock_snap *s, int64_t pts90) {
 int64_t stamp = (int64_t)ub_clk_u64(s->stamp_lo, s->stamp_hi);
 int64_t d = pts90 - (int64_t)(ub_clk_u64(s->ticks_lo, s->ticks_hi) * 2u);
 if (d >= 0) return stamp + (d > 0xffffffffll ? 0x7fffffffll : (int64_t)ub_clk_udiv((uint32_t)d, 90));
 return stamp - (-d > 0xffffffffll ? 0x7fffffffll : (int64_t)ub_clk_udiv((uint32_t)-d, 90));
}

/* The output-profile observer's snapshot: two queries, two validities. */
struct ub_output_snap {
 uint32_t rev;                /* +1 on any change of a valid value or of a validity */
 uint32_t rate_code;          /* MOC FrameRate 0x9b: 1 50 Hz, 2 60 Hz, 3 23.976 Hz, 4 24 Hz; 0 unknown */
 uint32_t rate_valid;         /* 1: answered; a reader still ages it out with rate_at_ms (3000 ms) */
 uint32_t rate_at_ms;         /* low 32 bits of the monotonic ms of that answer */
 uint32_t hdr_profile;        /* UB_PROFILE_* of the last recognised HdrInfo 0x104 answer */
 uint32_t hdr_valid;          /* 1: a recognised profile, kept through up to 4 failures in a row; 0 after the
                               * 5th (asked every 30 s) or for an unrecognised value: readers render as SDR */
 uint32_t hdr_at_ms;
 uint32_t reserved;           /* 0 */
};
enum {UB_PROFILE_SDR=0,UB_PROFILE_HDR=1,UB_PROFILE_DV=2};

struct ub_clock_ops {
 uint32_t size;
 int (*now)(void *c,struct ub_clock_now *out);
 int (*frame_of)(void *c,int64_t title90,int64_t *frame,int64_t *mono_us);
 int (*next_vsync)(void *c,int64_t after_mono_us,int64_t *mono_us,uint32_t *period_us);
 int (*output_profile)(void *c,int *profile,int *rate_mhz);
 /* appended: the clock thread's snapshot (bounded seqlock read; 0 stable copy, 1 the reader's
  * previous stable copy after 3 failed tries, -1 none yet) */
 int (*snapshot)(void *c,struct ub_clock_snap *out);
 /* appended: the observer's snapshot, same return values */
 int (*output)(void *c,struct ub_output_snap *out);
};

/* ---- the source ---- */
enum ub_src_kind {UB_SRC_NONE=0,UB_SRC_TEXT=1,UB_SRC_PGS=2,UB_SRC_KINDS=3};
/* A frame tag, returned by prepare(): 0 = nothing on screen (a clear); otherwise 1 + the slot index of the
 * bound session (bits 0-7), plus UB_TAG_PREVIEW when the frame is the room's preview picture (shown even
 * while the viewer hid subtitles). Valid only for the binding prepare() was called on: the presenter never
 * calls an old binding again, and the source checks its full session at every slot boundary. */
#define UB_TAG_SLOT_MASK 0xffu
#define UB_TAG_PREVIEW   0x100u
/* The outcome of a commit, told to the source (shown()). */
enum ub_shown_result {UB_SHOWN_LANDED=1,   /* sent; XSync returned: the frame is on screen (or cleared) */
                      UB_SHOWN_ABANDONED=2,/* not sent: still() said no, a want changed, or a quiesce */
                      UB_SHOWN_FAILED=3};  /* the backend refused it */

struct ub_source_ops {
 uint32_t size;
 /* the next title time (90 kHz media time; D applied inside the source) at which the picture changes;
  * 0 and *pts90 set, or -1 none */
 int (*next_change)(void *s,int64_t after_pts90,int64_t *pts90);
 /* the frame that belongs on screen at pts90: returns its tag (> 0), 0 for nothing, < 0 not ready;
  * fills the rectangles that change */
 int (*prepare)(void *s,int64_t pts90,struct ub_rect *dirty,unsigned *n);
 /* the prepared frame's pixels into the surface (DAVEX: ARGB32) */
 int (*draw)(void *s,const struct ub_present_caps *caps,struct ub_surface *surface,struct ub_rect *out,unsigned *n);
 void (*on_seek)(void *s,int64_t pts90);
 void (*on_style_or_brightness)(void *s);
 int (*palette)(void *s,struct ub_palette *out);
 /* appended: the binding the presenter makes: from now on its presenter-side calls are for
  * engine session `session` only. The producer finishes a BUSY slot under its engine control lock: READY if
  * its session is still current, else FREE (retirement takes the same lock), so no slot of a retired session
  * becomes READY afterwards; prepare() frees READY slots of sessions older than the bound one (wrap-safe)
  * and keeps newer ones */
 void (*bind)(void *s,uint32_t session);
 /* appended: right before the send, 1 if the frame prepared as tag is still wanted by the source's own rules
  * for that commit (epoch and D generation; TEXT: paused versus stalled, its held clear's predicate; the
  * source keeps the commit's metadata, tag 0 included). A check: no lock is held after it returns. */
 int (*still)(void *s,int32_t tag);
 /* appended: the commit's outcome; the source moves its slots (READY -> SHOWN, the previous SHOWN -> FREE;
  * ABANDONED: back to READY, or FREE if its time passed; also used for the shown frame on SHOWING ->
  * VIEWER_HIDDEN). landed_ms: monotonic ms XSync returned (0 unless LANDED). */
 void (*shown)(void *s,int32_t tag,int result,int64_t landed_ms);
 /* appended: the presenter retires the bound session k: every READY or SHOWN slot of a session <= k
  * (wrap-safe) -> FREE; slots of newer sessions are kept. Called once per retirement. */
 void (*release)(void *s);
 /* appended: the stream's own frame rate for the grid's prior (PGS: from its PCS; 0 unknown) */
 int (*rate_hint)(void *s,uint32_t *mhz);
};

/* The caller may use operation `field` of table `t` (never null) only if the table is long enough to
 * hold it (tables grow at the end). */
#define UB_OPS_HAS(t,field) ((t)->size>=(uint32_t)((const char *)&(t)->field-(const char *)(t)+sizeof((t)->field))&&(t)->field)

/* ---- layout guards: the appended data structs are u32 words; the appended ops follow the old ones ---- */
_Static_assert(sizeof(struct ub_clock_snap) == 48, "ub_clock_snap: 12 u32 words");
_Static_assert(offsetof(struct ub_clock_snap, play_gen) == 4 && offsetof(struct ub_clock_snap, flags) == 8 &&
               offsetof(struct ub_clock_snap, ticks_lo) == 12 && offsetof(struct ub_clock_snap, stamp_lo) == 20 &&
               offsetof(struct ub_clock_snap, arrived_lo) == 28 && offsetof(struct ub_clock_snap, run_lo) == 36 &&
               offsetof(struct ub_clock_snap, reserved) == 44,
               "ub_clock_snap offsets");
_Static_assert(sizeof(struct ub_output_snap) == 32, "ub_output_snap: 8 u32 words");
_Static_assert(offsetof(struct ub_output_snap, hdr_profile) == 16, "ub_output_snap offsets");
_Static_assert(offsetof(struct ub_source_ops, bind) == offsetof(struct ub_source_ops, palette) + sizeof(void (*)(void)),
               "bind follows palette");
_Static_assert(offsetof(struct ub_source_ops, rate_hint) == offsetof(struct ub_source_ops, bind) + 4 * sizeof(void (*)(void)),
               "still, shown, release, rate_hint follow bind");
_Static_assert(offsetof(struct ub_clock_ops, snapshot) == offsetof(struct ub_clock_ops, output_profile) + sizeof(void (*)(void)),
               "snapshot follows output_profile");
_Static_assert(offsetof(struct ub_clock_ops, output) == offsetof(struct ub_clock_ops, snapshot) + sizeof(void (*)(void)),
               "output follows snapshot");
#endif
