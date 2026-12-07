/* TEXT mode of the apl_meda_bdplay payload: SRT cues rendered by
 * libubsubtext (Classic = the native look bit for bit; other styles per ABI
 * 1.1), scheduled by text_sched.h (prepared ahead, shown at display time on
 * the shared media clock), shown by the one presenter (hosts/bdplay/present/)
 * through TEXT's source operations (text_source.h).
 *
 * Modes (handoff from the helper, modules.cfg text_renderer):
 *   SHADOW  retired (a handoff naming it is invalid);
 *   OWN     the firmware's ESL engine is never opened (Helper's hooks answer for
 *           it) and the presenter shows the cues on DAVEX layer 0; a failure
 *           (library, file, style) reports back, and the controller
 *           (controller.c) reopens the same file once, else refuses it.
 * Stock firmware has no TEXT: its ESL drew whole seconds and is off without
 * ENABLE_BD_SRT_TEXT; nothing ever hands the drawing back to it.
 *
 * Threads:
 *   producer  (resident once started, created lazily) the only caller of the
 *             engine: loads the library (dlopen from this thread, never from a
 *             native hook), reads the file through libufs,
 *             parses, resolves the style, prepares links into handoff slots and
 *             warms glyphs in between, also while the viewer has subtitles Off;
 *   presenter the one presenter of apl_meda_bdplay runs TEXT's source
 *             operations: the choice of slot, merged clears, the per-commit log,
 *             the counters and the summaries; it alone owns the window.
 * Setters (hooks, controller) only store values under ub_text_ctl.lock and wake
 * the producer and the presenter. A stop retires the session under the lock;
 * the controller ends or detaches its binding and the presenter clears.
 *
 * Payload rules: no ELF constructors, no division helper, time through
 * payload_time.h (via pgs_mode.h's hooks, which tests replace). */
#ifndef UB_TEXT_MODE_H
#define UB_TEXT_MODE_H
#include "platform/os/linux44.h"
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <errno.h>
#include <sys/syscall.h>
#include "features/subtitles/engines/text_handoff.h"   /* the bootstrap pair: the library and the handoff */
#include "features/subtitles/model/set_attr_record.h"
#include "features/subtitles/model/sub_sync.h"
#include "features/subtitles/model/subtitle_ops.h"   /* enum ub_content, the encoding record (ENC_OFFER) */
#include "features/subtitles/model/encodings.h"      /* which encodings are Unicode: the one table */
#include "text_sched.h"
#include "platform/os/sha256.h"
#include "platform/os/private_record.h"   /* the handoff record, a process's birth */
#include <signal.h>
#include "lib/subtext/include/ub_subtext.h"
#include "lib/subtext/include/ub_subtext_looks.h"
#include "lib/subtext/include/ub_subtext_sniff.h"   /* UB_ST_FORMAT_*: what the file was read as */

/* The player's ROM fonts the looks name (ub_subtext_looks.h); a test points
 * UB_TEXT_FONT_DIR at a copy. */
#ifndef UB_TEXT_FONT_DIR
#define UB_TEXT_FONT_DIR "/usr/local/fonts"
#endif
#define UB_TEXT_PATH_MAX 256u
#define UB_TEXT_LATE_MS 50            /* shown this long after due: late (more than a 24p frame) */
#define UB_TEXT_SUMMARY_MS 60000u
#define UB_TEXT_PREMAP_MS 1500        /* = UB_PGS_PREMAP_MS */
/* The window stays mapped this long with nothing shown: a catch-up after a
 * seek into an unmapped window paid the map (a 60 Hz soak on the player: commit
 * p50 124 ms after a 3 s gap, 33 ms mapped); a film's gaps are rarely longer. */
#define UB_TEXT_UNMAP_IDLE_MS 30000
/* A clear this close before the next cue is not sent on its own: the next
 * cue's commit clears it (two commits in a row queued behind each other at
 * the server: 71 of 315 cue changes in a soak came within 50 ms). The old
 * cue shows at most this much longer: two frames of the fastest output the
 * player has (60 Hz), so never more than two frames at any output rate, and
 * no read of the shared vsync grid (not under the ownership guard; an inherited
 * 24p lock after a rate change). A deliberate two-frame
 * gap at 24p (83 ms) stays. */
#define UB_TEXT_MERGE_US (2 * 1000000 / 60)
#define UB_TEXT_MAX_FILE (4u << 20)
#define UB_TEXT_NO_SLOT (-1000)
#define UB_TEXT_EPOCH_GONE (-1001)
#define UB_TEXT_LIB_TRIES 2           /* a failing library is tried in two sessions, then never again (design 2.4) */

/* Beyond pgs_mode.h's platform (UFS, the host's snapshots): the loader, struct ub_text_platform (engines.h). */
static const struct ub_text_platform *ub_text_pf;

/* TEXT's log: channel "text" of the one RAM log, its legacy formatter kept byte for byte (at most 447 bytes
 * with the newline), as ub_pgs_log. */
static void ub_text_log(const char *fmt, ...) {
 char line[448];
 int n;
 va_list ap;
 n = snprintf(line, sizeof line, "%llu ", (unsigned long long)ub_pgs_ms());
 if (n < 0) return;
 va_start(ap, fmt);
 n += vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, ap);
 va_end(ap);
 if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
 line[n++] = '\n';
 (void)ub_log_channel("text", line, (size_t)n);
}

/* mode, owner and size of an open file without the time64 stat family the
 * build's glibc 2.39 headers would emit (the player's glibc 2.20 lacks it):
 * fstat64 itself (platform/os/linux44.h), as private_record.h. */
static int ub_text_fileinfo(int fd, unsigned *mode, unsigned *uid, int64_t *size) {
 struct ub_kstat64 k;
 if (ub_k_fstat(fd, &k)) return -1;
 *mode = k.mode; *uid = k.uid; *size = k.size;
 return 0;
}
/* Monotonic microseconds (payload_time.h; a test's simulated ms through pgs_mode.h's hook). */
static uint64_t ub_text_us(void) {
 uint64_t t;
 if (ub_pgs_now_hook) return ub_pgs_now_hook() * 1000u;
 return ub_payload_now_us(&t) ? 0 : t;
}
/* 64-bit microseconds to milliseconds without __aeabi_uldivmod (rare calls). */
static int64_t ub_text_us_ms(int64_t us) {
 uint64_t n = us < 0 ? (uint64_t)-us : (uint64_t)us, q = 0, r = 0;
 int i;
 for (i = 63; i >= 0; i--) { r = (r << 1) | ((n >> i) & 1u); if (r >= 1000u) { r -= 1000u; q |= (uint64_t)1 << i; } }
 return us < 0 ? -(int64_t)q : (int64_t)q;
}
/* TEXT's session state (ub_text_ctl.state; ub_engine_now reads it). */
enum {
 UB_TEXT_STATE_OFF = 0,      /* no TEXT session */
 UB_TEXT_STATE_LOADING = 1,  /* library, file or style on their way */
 UB_TEXT_STATE_READY = 2,    /* cues scheduled */
 UB_TEXT_STATE_FAILED = 3    /* this session failed; the controller decides what follows */
};
/* Why a TEXT session failed. TEXT reports; the
 * controller (controller.c) decides what follows:
 *   LIBRARY  the library did not load (after two failed sessions not tried again until bdplay restarts)
 *   HANDOFF  no valid handoff record from the helper
 *   FILE     the file cannot be read through UFS
 *   SIZE     the file is over 4 MiB
 *   PARSE    the parser refused the file (encoding not supported, no cues...)
 *   STYLE    not even Classic could be resolved (a look's own error is shown as
 *            Classic inside TEXT, never a failure)
 *   WINDOW   the DAVEX window or buffer could not be opened
 *   MEMORY   no memory for the file or its parse (appended)
 * The core reads them as UB_ENGINE_FAIL_* (sub_sync.h, ub_text_engine_now). */
enum { UB_TEXT_FAIL_NONE = 0, UB_TEXT_FAIL_LIBRARY, UB_TEXT_FAIL_HANDOFF, UB_TEXT_FAIL_FILE, UB_TEXT_FAIL_SIZE,
       UB_TEXT_FAIL_PARSE, UB_TEXT_FAIL_STYLE, UB_TEXT_FAIL_WINDOW,
       UB_TEXT_FAIL_MEMORY };   /* appended: no memory for the file or its parse (was FILE / PARSE) */
/* The presenter-side counters of TEXT (the source's, text_source.h), published under the control lock
 * after each landed commit and at the source's release, for the summary. */
struct ub_text_stats {
 uint32_t commits, clears, merged, late, dropped, discarded, superseded, stale, over_budget, fault_shows;
 uint32_t display_p50, display_p95, display_max, prepare_p50, prepare_max, cold_max;   /* us */
 int32_t due_min, due_max;                                                              /* ms, shown - due */
};
/* ------------------------------------------------------------- control */
static struct {
 pthread_mutex_t lock;
 uint32_t gen;               /* session: +1 on start and stop */
 uint32_t epoch;             /* +1 with gen, on a seek, a sync or charcode change */
 uint32_t style_gen;         /* +1 on a size, position or level change */
 int want, mode, level;
 int32_t sync_ms;            /* D (sub_sync.h): subtitle time = media time + D */
 uint32_t sync_gen;          /* +1 on every change of D (and start) */
 int sync_owned;             /* D has an owner (ms calls): the record's seconds are not D */
 int32_t attrs[5];           /* the native Set_Attr record: {id, charcode, -position, size, sync} */
 char path[UB_TEXT_PATH_MAX];
 /* the media clock: this engine's copy of the clock thread's snapshot (the platform's clock reader,
  * refreshed at the start of every section that reads it); clk_gen/clk_play: the snapshot generation
  * and playback last seen, 0 none (a new gen of the same playback is a seek: a new epoch) */
 struct ub_clock_snap clock;
 uint32_t clk_gen, clk_play;
 int clk_jumped;             /* a seek seen; logged by the clock thread's notification */
 /* producer -> controller */
 uint32_t state, failed_gen;
 char reason[64];
 int fail_code;              /* UB_TEXT_FAIL_* with reason */
 uint32_t ready_gen;         /* the session whose file was read and accepted (ub_engine_now.ready) */
 struct ub_line_req line_req;   /* "line now" (sub_sync.h): asked by the D owner, served by the producer */
 struct ub_line_ans line_ans;
 uint32_t encoding, bom;     /* the current file's encoding class as parsed (UB_ST_ENC_*), its BOM */
 uint32_t confidence;        /* the detection's confidence 0..100 (0: a tie between code pages) */
 /* the encoding chooser (SET_ENCODING, subtitle_ops.h), per file: the file's key, the choice in
  * force for it (0: Auto; from the stick's memory or the viewer), the question answered,
  * one request at a time (ub_text_choose_encoding) and its outcome */
 unsigned char key[32];
 uint32_t key_gen;           /* the session whose file the key is (0: none read yet) */
 uint32_t chosen, remembered, answered;
 uint32_t ch_ticket, ch_enc, ch_flags, ch_gen, ch_pending;
 uint32_t ch_play_gen;        /* the playback the pending request was admitted in (its completion is GONE once it ended) */
 /* the stick's memory for the next session's file, as the controller's STORE_GET found it:
  * preset until a start takes it, then the session's (sess_preset_gen: the session it belongs to) */
 struct { unsigned char key[32]; uint32_t valid, have, enc; } preset, sess_preset;
 uint32_t sess_preset_gen;
 uint32_t out_ticket;
 int out_result;
 uint32_t cues;
 /* what of this session's file will not show as written (UB_LOST_*, sub_sync.h): the parse's part (lost_parse,
  * with the cues it goes with) and the fonts' part (lost_fonts, from subs_check against the style at load) */
 uint32_t lost_parse, lost_fonts;
 uint32_t heap_used, heap_peak, cache_used;
 /* the environment step's facts (ub_text_env_step, run by the controller once a second) */
 int out_profile;            /* UB_PROFILE_* of the HDMI output (the observer's HdrInfo), -1 unknown */
 uint32_t look_epoch, look_generation;   /* the STYLE pair the producer installed last (0 0: none yet) */
 int bright;                /* a live GREEN edit's percent for the output's profile, -1 none */
 int green_committed;        /* that edit was committed: the next saved look carries it */
 int green_scope;            /* the scope the edit shows in (fixed at its first preview) */
 struct ub_text_stats stats;      /* the TEXT source's counters, as it last published them (text_source.h) */
} ub_text_ctl = {.lock = PTHREAD_MUTEX_INITIALIZER, .out_profile = -1, .bright = -1};
/* The newest STYLE pair the controller handed (ub_text_style): one engage generation's
 * look document and Classic's size, keyed by (engage epoch, generation), behind a lock of its own (a leaf, never
 * nested with another): the controller writes it whole, the producer copies it whole when its seq moved (its
 * installed copy is ub_text_p.look). Two buffers at most, whatever the number of generations handed meanwhile. */
static struct {
 pthread_mutex_t lock;
 uint32_t seq;                   /* the hand-overs so far (0: none yet) */
 uint32_t epoch, generation, n;
 int32_t font_percent;           /* Classic's size of the pair (90..150; another value: the handoff's) */
 char look[UB_ENGINES_LOOK_MAX]; /* n bytes; n 0: no look (Classic) */
} ub_text_style_in = {.lock = PTHREAD_MUTEX_INITIALIZER};
static struct ub_precision_wake ub_text_wake_prod = {-1, 0};
/* The host's wake of the one presenter (ub_pres_wake): a published slot or preview picture, a new epoch,
 * D, style or level. */
static void (*ub_text_src_wake_presenter)(void);
static void ub_text_wake_presenter(void) { if (ub_text_src_wake_presenter) ub_text_src_wake_presenter(); }
static void ub_text_kick(void) { ub_precision_wake_signal(&ub_text_wake_prod); ub_text_wake_presenter(); }
/* The host's post to the controller (engines.h bind_host): an eventfd signal only, from any thread, never a call into
 * the controller's code; what TEXT has for it the controller reads on its own turn. */
static void (*ub_text_post_host)(void);
static void ub_text_post(void) { void (*p)(void) = __atomic_load_n(&ub_text_post_host, __ATOMIC_ACQUIRE); if (p) p(); }

static struct ub_ts_queue ub_text_q;
static uint32_t ub_text_dropped_late;                 /* producer: results too late to hand over (atomic) */
static uint8_t *ub_text_pixels[UB_TS_SLOTS];          /* slot pixels (producer allocates in BUSY, frees in FREE) */
static uint32_t ub_text_stride[UB_TS_SLOTS];
static struct ub_rect ub_text_box[UB_TS_SLOTS];       /* canvas rectangle the slot's pixels cover */

/* The clock thread's snapshot into this engine's copy (ub_text_ctl.lock held). Pause, motion and seek
 * detection are the clock thread's (media_clock.h); a new snapshot generation of the same playback is a
 * seek: a new epoch, so nothing planned from the old position is shown. */
static void ub_text_clk_locked(void) {
 struct ub_clock_snap *c = &ub_text_ctl.clock;
 if (!ub_pgs_pf || !ub_pgs_pf->clock || ub_pgs_pf->clock(c) < 0) { memset(c, 0, sizeof *c); return; }
 if (ub_text_ctl.clk_gen && c->gen != ub_text_ctl.clk_gen && c->play_gen == ub_text_ctl.clk_play) {
  ub_text_ctl.epoch++; ub_text_ctl.clk_jumped = 1;
 }
 ub_text_ctl.clk_gen = c->gen; ub_text_ctl.clk_play = c->play_gen;
 UB_CLOCK_REC(UB_CREC_EVAL_TEXT, c, sizeof *c, ub_pgs_ms());
}
static int ub_text_clk_valid_locked(void) { return (ub_text_ctl.clock.flags & UB_CLK_VALID) != 0; }
/* Subtitle time = media time + D (sub_sync.h, as PGS and the ring). */
static int64_t ub_text_sub_now_locked(uint64_t now_ms) { return ub_sync_sub90(ub_clk_pts90(&ub_text_ctl.clock, now_ms), ub_text_ctl.sync_ms); }
/* D's owner: once a caller sets D in ms (ub_text_set_sync_ms), the old
 * whole-second sync of the Set_Attr record (attrs[4]) and of ub_text_start
 * is not D any more (own engines never take attrs[4]); until then it is D = 1000 * seconds, as before. */
/* (the flag is ub_text_ctl.sync_owned, under the lock with D) */

static void ub_text_failed_locked(int code, const char *why) {
 ub_text_ctl.state = UB_TEXT_STATE_FAILED;
 ub_text_ctl.failed_gen = ub_text_ctl.gen;
 ub_text_ctl.fail_code = code;
 snprintf(ub_text_ctl.reason, sizeof ub_text_ctl.reason, "%s", why);
}

static void *ub_text_producer(void *unused);
#ifdef UB_TEXT_NO_THREAD
static int ub_text_threads_start(void) { return 0; }
#else
/* The producer is started once and only once (a failed second start must never let a retry create a
 * second producer). Only the controller's thread starts it, so starts never race. 0: it runs. */
static uint32_t ub_text_running;
static int ub_text_threads_start(void) {
 pthread_t tid;
 if (__atomic_load_n(&ub_text_running, __ATOMIC_ACQUIRE)) return 0;
 if (ub_payload_thread_start(&tid, ub_text_producer, 0)) return -1;
 pthread_detach(tid);
 __atomic_store_n(&ub_text_running, 1u, __ATOMIC_RELEASE);
 return 0;
}
#endif

/* Starts (or restarts) a TEXT session on path. attrs: the native record in
 * effect now (0: unknown, Classic defaults). 0 started, -1 not possible. */
static int ub_text_start_d(const char *path, int mode, unsigned level, int32_t sync_ms, const int32_t *attrs, int legacy) {
 sync_ms = ub_sync_clamp_ms(sync_ms);
 if (!ub_pgs_pf || !ub_text_pf || mode != UB_TEXT_OWN) return -1;   /* shadow is retired */
 if (ub_text_wake_prod.fd < 0) ub_precision_wake_init(&ub_text_wake_prod);
 /* the producer first: a session is published only when it can run */
 if (ub_text_threads_start()) { ub_text_log("TEXT producer could not start"); return -1; }
 /* own -> own (another file, RELOAD): the new session retires the old one in the same section (its
  * slots are never READY again); the controller binds the new one and the presenter switches */
 pthread_mutex_lock(&ub_text_ctl.lock);
 snprintf(ub_text_ctl.path, sizeof ub_text_ctl.path, "%s", path);
 if (!++ub_text_ctl.gen) ub_text_ctl.gen = 1;
 ub_text_ctl.epoch++; ub_text_ctl.style_gen++;
 ub_text_ctl.want = 1; ub_text_ctl.mode = mode;
 ub_text_ctl.level = level > 255 ? 255 : (int)level;
 if (!legacy) ub_text_ctl.sync_owned = 1;   /* a start in ms is D's owner's */
 if (!legacy || !ub_text_ctl.sync_owned) ub_text_ctl.sync_ms = sync_ms;
 if (!++ub_text_ctl.sync_gen) ub_text_ctl.sync_gen = 1;
 sync_ms = ub_text_ctl.sync_ms;
 if (attrs) memcpy(ub_text_ctl.attrs, attrs, sizeof ub_text_ctl.attrs); else memset(ub_text_ctl.attrs, 0, sizeof ub_text_ctl.attrs);
 ub_text_ctl.attrs[0] = UB_ATTR_WHOLE;   /* a whole record (play_dat) */
 memset(&ub_text_ctl.clock, 0, sizeof ub_text_ctl.clock); ub_text_ctl.clk_gen = ub_text_ctl.clk_play = 0; ub_text_ctl.clk_jumped = 0;
 ub_text_ctl.bright = -1; ub_text_ctl.green_committed = 0;   /* no GREEN edit outlives its session */
 ub_text_ctl.sess_preset = ub_text_ctl.preset; ub_text_ctl.sess_preset_gen = ub_text_ctl.gen;   /* this start's stored choice */
 memset(&ub_text_ctl.preset, 0, sizeof ub_text_ctl.preset);
 ub_text_ctl.state = UB_TEXT_STATE_LOADING; ub_text_ctl.reason[0] = 0; ub_text_ctl.failed_gen = 0;
 ub_text_ctl.fail_code = UB_TEXT_FAIL_NONE; ub_text_ctl.encoding = ub_text_ctl.bom = ub_text_ctl.confidence = 0;
 memset(&ub_text_ctl.stats, 0, sizeof ub_text_ctl.stats);   /* the new session's counters */
 __atomic_store_n(&ub_text_dropped_late, 0, __ATOMIC_RELAXED);
 pthread_mutex_unlock(&ub_text_ctl.lock);
 ub_text_log("start %s level=%u sync=%d ms", path, level, (int)sync_ms);
 ub_text_kick();
 return 0;
}
/* The whole-second form: D = 1000 * sync_s until D has an owner, then the
 * owner's D is kept. Unused: nothing calls it; it stays harmless until it
 * is removed. */
__attribute__((unused)) static int ub_text_start(const char *path, int mode, unsigned level, int sync_s, const int32_t *attrs) {
 int32_t a[5];
 if (attrs) { memcpy(a, attrs, sizeof a); a[4] = sync_s; attrs = a; }   /* the record keeps its own seconds */
 return ub_text_start_d(path, mode, level, ub_sync_from_seconds(sync_s), attrs, 1);
}
/* UB_TEXT_FAIL_* as the common UB_ENGINE_FAIL_* (sub_sync.h): HANDOFF is the library's. */
static int ub_text_engine_fail(int code) {
 switch (code) {
 case UB_TEXT_FAIL_NONE: return UB_ENGINE_FAIL_NONE;
 case UB_TEXT_FAIL_FILE: return UB_ENGINE_FAIL_FILE;
 case UB_TEXT_FAIL_SIZE: return UB_ENGINE_FAIL_SIZE;
 case UB_TEXT_FAIL_PARSE: return UB_ENGINE_FAIL_PARSE;
 case UB_TEXT_FAIL_MEMORY: return UB_ENGINE_FAIL_MEMORY;
 case UB_TEXT_FAIL_STYLE: return UB_ENGINE_FAIL_STYLE;
 case UB_TEXT_FAIL_WINDOW: return UB_ENGINE_FAIL_WINDOW;
 default: return UB_ENGINE_FAIL_LIBRARY;   /* LIBRARY, HANDOFF */
 }
}
/* The session and D in one snapshot (sub_sync.h struct ub_engine_now; the
 * Helper core's line_engine_now instead of reading ub_text_ctl). */
__attribute__((unused)) static void ub_text_engine_now(struct ub_engine_now *n) {
 pthread_mutex_lock(&ub_text_ctl.lock);
 n->session = ub_text_ctl.gen; n->sync_gen = ub_text_ctl.sync_gen; n->sync_ms = ub_text_ctl.sync_ms;
 n->active = ub_text_ctl.want; n->owned = ub_text_ctl.sync_owned != 0;
 n->line_ready = ub_text_ctl.want && ub_text_ctl.state == UB_TEXT_STATE_READY && ub_text_ctl.cues > 0;   /* a file with no cue offers no line */
 n->failed = ub_text_ctl.want && ub_text_ctl.state == UB_TEXT_STATE_FAILED;
 n->ready = ub_text_ctl.want && ub_text_ctl.ready_gen == ub_text_ctl.gen;   /* stays through a later window failure */
 n->cues = n->ready ? ub_text_ctl.cues : 0;
 n->fail_code = n->failed ? ub_text_engine_fail(ub_text_ctl.fail_code) : UB_ENGINE_FAIL_NONE;
 n->usable = n->cues;   /* every parsed cue shows */
 n->lost = n->ready ? ub_text_ctl.lost_parse | ub_text_ctl.lost_fonts : 0;
 /* PARTIAL: subtitles, but something of the file will not show as written */
 n->content = !n->ready ? UB_CONTENT_UNKNOWN : !n->cues ? UB_CONTENT_EMPTY : n->lost ? UB_CONTENT_PARTIAL : UB_CONTENT_COMPLETE;
 pthread_mutex_unlock(&ub_text_ctl.lock);
}
/* D in ms from its owner */
__attribute__((unused)) static int ub_text_start_ms(const char *path, int mode, unsigned level, int32_t sync_ms, const int32_t *attrs) {
 return ub_text_start_d(path, mode, level, sync_ms, attrs, 0);
}
/* D in ms from its owner (clamped to +-5 min): a change is a new epoch, so
 * nothing planned for the old D is shown. */
/* The encoding chooser, per file (the core's op 13): read the file with key `key` again
 * with enc (UB_ST_ENC_*, 0 = Auto), flags UB_ENC_SET_ASKED for the answer to the question.
 * -1: key is not the current session's file (the core answers STALE), or enc unknown;
 * else 0 and *ticket, followed by ub_text_choice_outcome. Auto as the answer ("Not now")
 * is no re-read: applied at once, the question answered. One request at a time: a newer
 * one makes the older one's outcome "gone". The choice is that file's only; the next file
 * reads its stored entry or detects. */
#define UB_TEXT_CHOICE_PENDING 0
#define UB_TEXT_CHOICE_APPLIED 1
#define UB_TEXT_CHOICE_REFUSED (-1)
#define UB_TEXT_CHOICE_GONE (-2)
_Static_assert(UB_TEXT_CHOICE_PENDING == UB_ENGINE_CHOICE_PENDING && UB_TEXT_CHOICE_APPLIED == UB_ENGINE_CHOICE_APPLIED &&
               UB_TEXT_CHOICE_REFUSED == UB_ENGINE_CHOICE_REFUSED && UB_TEXT_CHOICE_GONE == UB_ENGINE_CHOICE_GONE, "the engines' choice outcomes");
static void ub_text_choice_publish_locked(void);
static int ub_text_choice_done_locked(uint32_t ticket, int result, uint32_t enc);
static void ub_text_enc_remember(const unsigned char key[32], uint32_t enc);
/* session: the TEXT session (ub_text_ctl.gen) of the offer the choice answers, or 0 for any; a
 * choice for an older session of the same file is refused here, under the control lock. play_gen: the playback the
 * controller admitted it in (the platform's live() decides its completion) */
__attribute__((unused)) static int ub_text_choose_encoding(const unsigned char key[32], uint32_t enc, uint32_t flags, uint32_t session, uint32_t play_gen, uint32_t *ticket) {
 int now = 0;
 if (!key || !ticket || enc >= UB_ST_ENC_COUNT) return -1;
 pthread_mutex_lock(&ub_text_ctl.lock);
 if (!ub_text_ctl.want || ub_text_ctl.key_gen != ub_text_ctl.gen || (session && session != ub_text_ctl.gen) ||
     memcmp(key, ub_text_ctl.key, sizeof ub_text_ctl.key)) {
  pthread_mutex_unlock(&ub_text_ctl.lock);
  return -1;
 }
 if (!++ub_text_ctl.ch_ticket) ub_text_ctl.ch_ticket = 1;
 *ticket = ub_text_ctl.ch_ticket;
 if (!enc && (flags & UB_ENC_SET_ASKED)) {   /* "Not now": Auto stays, no re-read */
  ub_text_ctl.chosen = 0; ub_text_ctl.answered = 1; ub_text_ctl.remembered = 0; ub_text_ctl.ch_pending = 0;
  ub_text_enc_remember(ub_text_ctl.key, 0);
  ub_text_ctl.out_ticket = *ticket; ub_text_ctl.out_result = UB_TEXT_CHOICE_APPLIED;
  now = 1;
 } else {
  ub_text_ctl.ch_enc = enc; ub_text_ctl.ch_flags = flags; ub_text_ctl.ch_gen = ub_text_ctl.gen; ub_text_ctl.ch_pending = 1;
  ub_text_ctl.ch_play_gen = play_gen;
 }
 if (now) ub_text_choice_publish_locked();
 pthread_mutex_unlock(&ub_text_ctl.lock);
 if (!now) ub_text_kick();
 return 0;
}
/* The core gives up on ticket (its own deadline): it ends as GONE, and a re-read still
 * running for it installs nothing and remembers nothing. */
__attribute__((unused)) static void ub_text_choice_cancel(uint32_t ticket) {
 pthread_mutex_lock(&ub_text_ctl.lock);
 ub_text_choice_done_locked(ticket, UB_TEXT_CHOICE_GONE, 0);
 pthread_mutex_unlock(&ub_text_ctl.lock);
}
/* The outcome of ticket: UB_TEXT_CHOICE_PENDING, APPLIED (the new reading is in effect,
 * the record republished), REFUSED (that reading failed; the old text stays exactly) or
 * GONE (the session ended, another file came, or a newer request). */
__attribute__((unused)) static int ub_text_choice_outcome(uint32_t ticket) {
 int r;
 pthread_mutex_lock(&ub_text_ctl.lock);
 if (ticket && ticket == ub_text_ctl.out_ticket) r = ub_text_ctl.out_result;
 else if (ticket && ticket == ub_text_ctl.ch_ticket && ub_text_ctl.ch_pending && ub_text_ctl.ch_gen == ub_text_ctl.gen && ub_text_ctl.want) r = UB_TEXT_CHOICE_PENDING;
 else r = UB_TEXT_CHOICE_GONE;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 return r;
}
/* The current file as TEXT read it, for the core's status (a manual choice is offered
 * when the confidence is low): its encoding (UB_ST_ENC_*, 0 none yet), the detection's
 * confidence (0..100), its BOM and the choice in force for this file (0: Auto). */
__attribute__((unused)) static void ub_text_encoding_now(uint32_t *enc, uint32_t *conf, uint32_t *bom, uint32_t *forced) {
 pthread_mutex_lock(&ub_text_ctl.lock);
 *enc = ub_text_ctl.encoding; *conf = ub_text_ctl.confidence; *bom = ub_text_ctl.bom; *forced = ub_text_ctl.key_gen == ub_text_ctl.gen ? ub_text_ctl.chosen : 0;
 pthread_mutex_unlock(&ub_text_ctl.lock);
}
__attribute__((unused)) static void ub_text_set_sync_ms(int64_t ms) {   /* the D owner's call (controller.c) */
 int32_t d = ub_sync_clamp_ms(ms);
 int changed;
 pthread_mutex_lock(&ub_text_ctl.lock);
 ub_text_ctl.sync_owned = 1;
 changed = d != ub_text_ctl.sync_ms;
 if (changed) { ub_text_ctl.sync_ms = d; ub_text_ctl.epoch++; if (!++ub_text_ctl.sync_gen) ub_text_ctl.sync_gen = 1; }
 pthread_mutex_unlock(&ub_text_ctl.lock);
 if (changed) ub_text_kick();
}
/* Ends the session (any thread: the player's Close, Open, a new selection): retired under the control lock, so
 * nothing of it is published after this (text_sched.h). Nothing here touches the screen: the controller
 * detaches or ends the binding, and the presenter clears. */
static void ub_text_stop(const char *why) {
 int had;
 pthread_mutex_lock(&ub_text_ctl.lock);
 had = ub_text_ctl.want;
 if (!++ub_text_ctl.gen) ub_text_ctl.gen = 1;
 ub_text_ctl.epoch++;
 ub_text_ctl.want = 0;
 memset(&ub_text_ctl.clock, 0, sizeof ub_text_ctl.clock); ub_text_ctl.clk_gen = ub_text_ctl.clk_play = 0; ub_text_ctl.clk_jumped = 0;
 ub_text_ctl.bright = -1; ub_text_ctl.green_committed = 0;
 if (ub_text_ctl.state != UB_TEXT_STATE_FAILED) ub_text_ctl.state = UB_TEXT_STATE_OFF;
 ub_text_ctl.encoding = ub_text_ctl.bom = ub_text_ctl.confidence = 0;   /* no file: no encoding class */
 pthread_mutex_unlock(&ub_text_ctl.lock);
 if (had) ub_text_log("stop (%s)", why);
 ub_text_kick();
}
static void ub_text_set_level(unsigned level) {
 pthread_mutex_lock(&ub_text_ctl.lock);
 if (level > 255) level = 255;
 if (ub_text_ctl.level != (int)level) { ub_text_ctl.level = (int)level; ub_text_ctl.style_gen++; }
 pthread_mutex_unlock(&ub_text_ctl.lock);
 ub_text_kick();
}
/* The native Set_Attr record: charcode (attrs[1]) is a new parse, sync
 * (attrs[4]) a new epoch, position/size (attrs[2], attrs[3]) a new style. */
/* A Set_Attr record from the player: only the field it carries changes
 * (set_attr_record.h; a whole record at Open). The kept record stays whole
 * (selector 0): a restarted session gets every field. */
static void ub_text_set_attrs(const int32_t *rec) {
 int32_t a[5];
 if (!rec) return;
 pthread_mutex_lock(&ub_text_ctl.lock);
 memcpy(a, ub_text_ctl.attrs, sizeof a);
 if (ub_attr_merge(a, rec)) { pthread_mutex_unlock(&ub_text_ctl.lock); return; }
 {   /* the record's seconds are D only until D has an owner */
  int32_t d = ub_text_ctl.sync_owned ? ub_text_ctl.sync_ms : ub_sync_from_seconds(a[4]);
  if (a[1] != ub_text_ctl.attrs[1] || d != ub_text_ctl.sync_ms) ub_text_ctl.epoch++;
  if (d != ub_text_ctl.sync_ms && !++ub_text_ctl.sync_gen) ub_text_ctl.sync_gen = 1;
  ub_text_ctl.sync_ms = d;
 }
 if (a[2] != ub_text_ctl.attrs[2] || a[3] != ub_text_ctl.attrs[3]) ub_text_ctl.style_gen++;
 memcpy(ub_text_ctl.attrs, a, sizeof ub_text_ctl.attrs);
 pthread_mutex_unlock(&ub_text_ctl.lock);
 ub_text_kick();
}
/* Paused by the samples (the clock thread's PAUSED: the source's pause, or precise samples standing still
 * twice); a stall is not a pause. Reads the copy the section refreshed. */
static int ub_text_paused_locked(void) {
 return (ub_text_ctl.clock.flags & (UB_CLK_VALID | UB_CLK_PAUSED)) == (UB_CLK_VALID | UB_CLK_PAUSED);
}
/* The clock thread published a new snapshot (its thread): the seek check runs now,
 * and the producer and presenter look again. */
static void ub_text_clock_moved(void) {
 int jumped;
 pthread_mutex_lock(&ub_text_ctl.lock);
 if (!ub_text_ctl.want) { pthread_mutex_unlock(&ub_text_ctl.lock); return; }
 ub_text_clk_locked();
 jumped = ub_text_ctl.clk_jumped; ub_text_ctl.clk_jumped = 0;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 if (jumped) ub_text_log("seek: the clock jumped; new epoch");
 ub_text_kick();
}
static unsigned ub_text_level(void) {
 unsigned l;
 pthread_mutex_lock(&ub_text_ctl.lock);
 l = (unsigned)ub_text_ctl.level;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 return l;
}

/* The clock as ub_clock (sub_present.h): media time, playing state; frame_of
 * on DAVEX's grid (own mode) or just the due time. */
static int ub_text_clock_now(void *c, struct ub_clock_now *out) {
 uint64_t now = ub_pgs_ms();
 int rc;
 (void)c;
 pthread_mutex_lock(&ub_text_ctl.lock);
 ub_text_clk_locked();
 out->title90 = ub_clk_pts90(&ub_text_ctl.clock, now);
 out->state = !ub_text_clk_valid_locked() ? UB_STOP : ub_clk_playing(&ub_text_ctl.clock, now) ? UB_PLAY : UB_PAUSE;
 {uint64_t arrived = ub_clk_u64(ub_text_ctl.clock.arrived_lo, ub_text_ctl.clock.arrived_hi);
  out->age_ms = ub_text_clk_valid_locked() && now >= arrived ? (uint32_t)(now - arrived) : 0xffffffffu;}
 out->mono_us = (int64_t)now * 1000;
 rc = ub_text_clk_valid_locked() ? 0 : -1;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 return rc;
}
/* the due time only: the vsync plan is the presenter's alone (its runtime's state is its thread's) */
static int ub_text_clock_frame_of(void *c, int64_t title90, int64_t *frame, int64_t *mono_us) {
 int64_t due;
 (void)c;
 pthread_mutex_lock(&ub_text_ctl.lock);
 ub_text_clk_locked();
 due = ub_clk_due_ms(&ub_text_ctl.clock, title90);
 pthread_mutex_unlock(&ub_text_ctl.lock);
 *frame = -1; *mono_us = due * 1000;
 return -1;
}
static int ub_text_clock_next_vsync(void *c, int64_t after, int64_t *mono_us, uint32_t *period_us) {
 (void)c;
 return ub_pgs_pf && ub_pgs_pf->next_vsync ? ub_pgs_pf->next_vsync(after, mono_us, period_us) : -1;   /* the presenter's grid */
}
static int ub_text_clock_profile(void *c, int *profile, int *rate_mhz) {
 static const int rates[5] = {0, 50000, 59940, 23976, 24000};
 int code = ub_pgs_moc_now();
 (void)c;
 *profile = UB_PROFILE_SDR;   /* HdrInfo (MOC 0x104) is not read yet: the style is resolved for SDR */
 *rate_mhz = code > 0 && code < 5 ? rates[code] : 0;
 return 0;
}
/* the clock thread's snapshot and the observer's, as the platform hands them over */
static int ub_text_clock_snapshot(void *c, struct ub_clock_snap *out) {
 int rc;
 (void)c;
 pthread_mutex_lock(&ub_text_ctl.lock);
 ub_text_clk_locked();
 *out = ub_text_ctl.clock;
 rc = ub_text_clk_valid_locked() ? 0 : -1;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 return rc;
}
static int ub_text_clock_output(void *c, struct ub_output_snap *out) {
 (void)c;
 return ub_pgs_pf && ub_pgs_pf->output && !ub_pgs_pf->output(out) ? 0 : -1;
}
static const struct ub_clock_ops ub_text_clock_ops = {
 .size = sizeof(struct ub_clock_ops), .now = ub_text_clock_now, .frame_of = ub_text_clock_frame_of,
 .next_vsync = ub_text_clock_next_vsync, .output_profile = ub_text_clock_profile,
 .snapshot = ub_text_clock_snapshot, .output = ub_text_clock_output
};

/* ----------------------------------------------------------- the engine */
/* Written by the producer only; read by the controller (preflight) through
 * atomics. failures: sessions whose library load failed (a success does not
 * count). */
static struct {
 const struct ub_subtext_api *api;
 struct ub_st_engine *e;
 uint32_t failures;
 uint32_t loaded;
 char sha256[65];                /* the digest of the loaded library (pinned for the process) */
} ub_text_lib;
static void ub_text_host_log(void *ctx, int level, const char *line) { (void)ctx; (void)level; ub_text_log("engine: %s", line); }
static uint64_t ub_text_host_now(void *ctx) { (void)ctx; return ub_text_us(); }
static void *ub_text_host_resolve(void *ctx, const char *symbol) { (void)ctx; return ub_text_pf && ub_text_pf->dl_sym ? ub_text_pf->dl_sym(0, symbol) : 0; }

/* One validator for the helper's record, used by the preflight and by the
 * session start alike: shape, mode, terminated strings, and a
 * library inside UB_TEXT_DIR named libubsubtext-*.so without "..". */
static int ub_text_handoff_ok(const struct ub_text_handoff *ho) {
 static const char prefix[] = UB_TEXT_DIR "/" UB_TEXT_LIB_PREFIX;
 size_t n;
 if (ho->magic != UB_TEXT_HANDOFF_MAGIC || ho->version != UB_TEXT_HANDOFF_VERSION || ho->size != sizeof *ho) return 0;
 if (ho->mode != UB_TEXT_OWN) return 0;   /* the helper writes own; SHADOW and NATIVE are retired */
 if (!memchr(ho->library, 0, sizeof ho->library) || !memchr(ho->sha256, 0, sizeof ho->sha256) || !memchr(ho->style, 0, sizeof ho->style)) return 0;
 n = strlen(ho->library);
 if (strncmp(ho->library, prefix, sizeof prefix - 1) || n < sizeof prefix + 3 || strcmp(ho->library + n - 3, ".so") ||
     strstr(ho->library, "/..") || strchr(ho->library + sizeof prefix - 1, '/')) return 0;
 if (strlen(ho->sha256) != 64 || !ho->library_bytes) return 0;
 return 1;
}
static int ub_text_handoff_read(struct ub_text_handoff *ho) {
 return !ub_br_private_read(UB_TEXT_HANDOFF, ho, sizeof *ho) && ub_text_handoff_ok(ho);
}
/* Opens the library the handoff names and checks it on that descriptor: a
 * regular file owned by us, not group/other writable, of that size, whose
 * SHA-256 matches. The caller loads it through /proc/self/fd/<fd> while the
 * descriptor is open, so the object loaded is the object hashed.
 * >= 0: the descriptor; < 0 why. */
static int ub_text_verify(const char *path, uint32_t bytes, const char *sha) {
 struct ub_sha256 h;
 unsigned char buf[4096];
 char got[65];
 uint64_t total = 0;
 unsigned mode, uid;
 int64_t size;
 ssize_t n;
 int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
 if (fd < 0) return -1;
 if (ub_text_fileinfo(fd, &mode, &uid, &size) || !S_ISREG(mode) || size != (int64_t)bytes || uid != (unsigned)geteuid() || (mode & 022)) { close(fd); return -2; }
 ub_sha256_init(&h);
 while ((n = read(fd, buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR)) if (n > 0) { ub_sha256_feed(&h, buf, (size_t)n); total += (uint64_t)n; }
 if (n < 0 || total != bytes) { close(fd); return -3; }
 ub_sha256_end(&h, got);
 if (strcmp(got, sha)) { close(fd); return -4; }
 return fd;
}
/* Loads libubsubtext once per process (never unloaded: RTLD_NODELETE) and
 * makes the engine with the Classic font. 0 ready. A later handoff naming
 * another build is served by the loaded one (logged once): the library is
 * pinned for the life of the process. */
/* The fonts that come with Helper (engage's style owner, style_owner.h): the helper puts each at
 * UB_ST_BUNDLED_FONT_PREFIX<file> once its SHA-256 matched, possibly after this
 * engine loaded (one every 10 s from its start). The engine's thread registers
 * each one present under its family (FT213); the environment pass looks for
 * the ones not yet there and asks for a restyle when one appears, which also
 * draws the room's preview again (its key carries the fonts registered). A file
 * never changes once there, so a font that failed is not tried again. */
#define UB_TEXT_BUNDLED(family, file, name, sha) {family, file},
static const struct { const char *family, *file; } ub_text_bundled[UB_ST_BUNDLED_FONTS] = { UB_ST_BUNDLED_FONT_LIST(UB_TEXT_BUNDLED) };
#undef UB_TEXT_BUNDLED
static uint32_t ub_text_fonts_tried, ub_text_fonts_have;   /* bit i: ub_text_bundled[i]; the producer writes, others read (atomic) */
/* the helper's copy is there: a regular file (never a FIFO waited on) */
static int ub_text_bundled_present(unsigned i, char *path, size_t cap) {
 unsigned mode, uid;
 int64_t size;
 int fd, ok;
 snprintf(path, cap, "%s%s", UB_ST_BUNDLED_FONT_PREFIX, ub_text_bundled[i].file);
 if ((fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)) < 0) return 0;
 ok = !ub_text_fileinfo(fd, &mode, &uid, &size) && S_ISREG(mode) && size > 0;
 close(fd);
 return ok;
}
/* Engine thread: register the bundled fonts present and not yet tried; 1 when one
 * was added. */
static int ub_text_fonts_add(void) {
 uint32_t tried = __atomic_load_n(&ub_text_fonts_tried, __ATOMIC_ACQUIRE), have = __atomic_load_n(&ub_text_fonts_have, __ATOMIC_ACQUIRE), i;
 int added = 0;
 char path[256];
 if (!ub_text_lib.api || !ub_text_lib.e) return 0;
 for (i = 0; i < UB_ST_BUNDLED_FONTS; i++) {
  struct ub_st_font_opts fo;
  uint32_t id = 0;
  int rc;
  if (tried >> i & 1u || !ub_text_bundled_present(i, path, sizeof path)) continue;
  memset(&fo, 0, sizeof fo);
  fo.size = sizeof fo; fo.backend = UB_ST_BACKEND_FT213; fo.family = ub_text_bundled[i].family;
  rc = ub_text_lib.api->font_add_path(ub_text_lib.e, path, &fo, &id);
  tried |= 1u << i;
  if (rc) { ub_text_log("font %s (%s) not loaded: %d; its looks draw as an unknown family", ub_text_bundled[i].family, path, rc); continue; }
  have |= 1u << i; added = 1;
  ub_text_log("font %s registered", ub_text_bundled[i].family);
 }
 __atomic_store_n(&ub_text_fonts_have, have, __ATOMIC_RELEASE);
 __atomic_store_n(&ub_text_fonts_tried, tried, __ATOMIC_RELEASE);
 return added;
}
/* Environment pass: a bundled font that arrived and is not yet tried; 1 once per
 * font (the restyle then registers it). */
static int ub_text_fonts_arrived(void) {
 static uint32_t asked;
 uint32_t tried, i;
 int any = 0;
 char path[256];
 if (!__atomic_load_n(&ub_text_lib.loaded, __ATOMIC_ACQUIRE)) { asked = 0; return 0; }
 tried = __atomic_load_n(&ub_text_fonts_tried, __ATOMIC_ACQUIRE);
 asked &= ~tried;
 for (i = 0; i < UB_ST_BUNDLED_FONTS; i++)
  if (!(tried >> i & 1u) && !(asked >> i & 1u) && ub_text_bundled_present(i, path, sizeof path)) { asked |= 1u << i; any = 1; }
 return any;
}
/* The ROM's CJK fallback font (UB_ST_ROM_FALLBACK_FILE) mapped read-only once per
 * process: the bundled FreeType reads it in place (font_add_memory keeps the caller's
 * bytes), so its 2.4 MB never enter the engine heap; pages come from the ROM file as
 * glyphs are drawn. NULL: not there. */
static const void *ub_text_cjk_map;
static uint32_t ub_text_cjk_bytes;
static const void *ub_text_cjk_mapped(const char *path, uint32_t *n) {
 unsigned mode, uid;
 int64_t size;
 void *m;
 int fd;
 if (ub_text_cjk_map) { *n = ub_text_cjk_bytes; return ub_text_cjk_map; }
 if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0) return 0;
 if (ub_text_fileinfo(fd, &mode, &uid, &size) || !S_ISREG(mode) || size <= 0 || size > (16 << 20)) { close(fd); return 0; }
 m = mmap(0, (size_t)size, PROT_READ, MAP_PRIVATE, fd, 0);
 close(fd);
 if (m == MAP_FAILED) return 0;
 ub_text_cjk_map = m; ub_text_cjk_bytes = (uint32_t)size;
 *n = ub_text_cjk_bytes;
 return m;
}
static int ub_text_load_try(const struct ub_text_handoff *ho, char *why, size_t cap) {
 const struct ub_subtext_api *(*get)(uint32_t);
 struct ub_st_host host;
 struct ub_st_limits lim;
 struct ub_st_font_opts fo;
 uint32_t font = 0;
 char fdpath[32];
 void *h;
 uint64_t t0 = ub_text_us(), t1;
 int rc, fd;
 if (!ub_text_pf->dl_open || !ub_text_pf->dl_sym) { snprintf(why, cap, "no loader"); return -1; }
 if ((fd = ub_text_verify(ho->library, ho->library_bytes, ho->sha256)) < 0) { snprintf(why, cap, "library check failed (%d)", fd); return -1; }
 t1 = ub_text_us();
 snprintf(fdpath, sizeof fdpath, "/proc/self/fd/%d", fd);
 h = ub_text_pf->dl_open(fdpath);
 close(fd);
 if (!h) { snprintf(why, cap, "dlopen: %.48s", ub_text_pf->dl_error ? ub_text_pf->dl_error() : "?"); return -1; }
 *(void **)(void *)&get = ub_text_pf->dl_sym(h, "ub_subtext_get_api");
 if (!get || !(ub_text_lib.api = get(UB_SUBTEXT_ABI)) || ub_text_lib.api->size < offsetof(struct ub_subtext_api, text_layout) + sizeof ub_text_lib.api->text_layout) {
  snprintf(why, cap, "library ABI %u not offered", UB_SUBTEXT_ABI); ub_text_lib.api = 0; return -1;
 }
 memset(&host, 0, sizeof host);
 host.size = sizeof host; host.log = ub_text_host_log; host.now_us = ub_text_host_now; host.resolve = ub_text_host_resolve;
 memset(&lim, 0, sizeof lim);
 /* 24 MiB: the looks' boxes and shadows on 1080p, the shown cue plus three ahead and a
  * preview (a cap, not a reservation: the heap grows as used) */
 lim.size = sizeof lim; lim.max_file_bytes = UB_TEXT_MAX_FILE; lim.heap_bytes = 24u << 20;
 if ((rc = ub_text_lib.api->engine_create(&host, &lim, &ub_text_lib.e))) { snprintf(why, cap, "engine_create %d", rc); ub_text_lib.api = 0; return -1; }
 {
  /* Classic: rom:F015T on the player's FreeType 2.3.11 (fw2311, bit for bit as native);
   * the looks: every ROM font on the bundled 2.13.3, F015T too (styled draws only
   * ft213 fonts). The first fails the load; a missing other one only costs its looks
   * (the engine shows them as Classic). */
#define UB_TEXT_FONT(family, file, name) {family, file},
  static const struct { const char *family, *file; } rom[UB_ST_ROM_FONTS] = { UB_ST_ROM_FONT_LIST(UB_TEXT_FONT) };
#undef UB_TEXT_FONT
  uint32_t ids[UB_ST_ROM_FONTS + 1], chain[3], nchain = 0, nids = 0, i;
  char fp[160];
  for (i = 0; i <= UB_ST_ROM_FONTS; i++) {
   uint32_t id = 0;
   unsigned k = i ? i - 1 : 0;
   memset(&fo, 0, sizeof fo);
   fo.size = sizeof fo; fo.backend = i ? UB_ST_BACKEND_FT213 : UB_ST_BACKEND_AUTO_CLASSIC; fo.family = rom[k].family;
   snprintf(fp, sizeof fp, "%s%s", UB_TEXT_FONT_DIR, strrchr(rom[k].file, '/'));
   rc = ub_text_lib.api->font_add_path(ub_text_lib.e, fp, &fo, &id);
   if (rc && !i) { snprintf(why, cap, "Classic font %d", rc); ub_text_lib.api->engine_destroy(ub_text_lib.e); ub_text_lib.e = 0; ub_text_lib.api = 0; return -1; }
   if (rc) { ub_text_log("ROM font %s (%s) not loaded: %d; its looks show as Classic", rom[k].family, fp, rc); continue; }
   if (!i) font = id; else ids[nids++] = id;
  }
  /* the fallback chain, glyph by glyph for what a look's font lacks: F015T, then the
   * ROM's ZYXiHei (CJK, kana), on the bundled FreeType from the mapping for the looks
   * and on the player's by path for Classic (the engine gives each layout the
   * fallbacks on its own font's backend) */
  if (nids) chain[nchain++] = ids[0];
  {
   const void *m;
   uint32_t n = 0, id = 0;
   snprintf(fp, sizeof fp, "%s%s", UB_TEXT_FONT_DIR, strrchr(UB_ST_ROM_FALLBACK_FILE, '/'));
   memset(&fo, 0, sizeof fo); fo.size = sizeof fo; fo.family = UB_ST_ROM_FALLBACK_FAMILY;
   fo.backend = UB_ST_BACKEND_FT213; fo.flags = UB_ST_FONT_BORROW;   /* in place: the mapping lives as long as the process */
   if (!(m = ub_text_cjk_mapped(fp, &n))) ub_text_log("CJK fallback %s not mapped; CJK shows as each font's missing glyph", fp);
   else if ((rc = ub_text_lib.api->font_add_memory(ub_text_lib.e, m, n, &fo, &id))) ub_text_log("CJK fallback for the looks not loaded: %d", rc);
   else chain[nchain++] = id;
   fo.backend = UB_ST_BACKEND_FW2311; fo.flags = 0; id = 0;
   if (!(rc = ub_text_lib.api->font_add_path(ub_text_lib.e, fp, &fo, &id))) chain[nchain++] = id;
   else if (rc != UB_ST_EBACKEND) ub_text_log("CJK fallback for Classic not loaded: %d", rc);   /* EBACKEND: no player FreeType (hosts) */
  }
  if (nchain) (void)ub_text_lib.api->font_set_fallbacks(ub_text_lib.e, chain, nchain);
 }
 {
  struct ub_st_font_info fi;
  memset(&fi, 0, sizeof fi); fi.size = sizeof fi;
  (void)ub_text_lib.api->font_query_info(ub_text_lib.e, font, &fi);
  ub_text_log("subtext loaded: %s, api %u bytes, abi %u; check %llu ms, dlopen + engine %llu ms; Classic on %s FreeType %u.%u.%u",
              ub_text_lib.api->version, ub_text_lib.api->size, ub_text_lib.api->abi, (unsigned long long)ub_text_us_ms((int64_t)(t1 - t0)),
              (unsigned long long)ub_text_us_ms((int64_t)(ub_text_us() - t1)), fi.backend == UB_ST_BACKEND_FW2311 ? "fw2311" : "ft213",
              fi.backend_version >> 16, (fi.backend_version >> 8) & 255u, fi.backend_version & 255u);
 }
 __atomic_store_n(&ub_text_fonts_tried, 0, __ATOMIC_RELEASE); __atomic_store_n(&ub_text_fonts_have, 0, __ATOMIC_RELEASE);
 (void)ub_text_fonts_add();     /* the ones the helper has copied by now; later ones on arrival */
 memcpy(ub_text_lib.sha256, ho->sha256, sizeof ub_text_lib.sha256);
 __atomic_store_n(&ub_text_lib.loaded, 1, __ATOMIC_RELEASE);
 return 0;
}
static int ub_text_load(const struct ub_text_handoff *ho, char *why, size_t cap) {
 static int told;
 if (__atomic_load_n(&ub_text_lib.loaded, __ATOMIC_ACQUIRE)) {
  if (strcmp(ub_text_lib.sha256, ho->sha256) && !told++) ub_text_log("the handoff names another library build; the one loaded stays for this process");
  return 0;
 }
 if (__atomic_load_n(&ub_text_lib.failures, __ATOMIC_ACQUIRE) >= UB_TEXT_LIB_TRIES) { snprintf(why, cap, "library failed twice; not tried again until bdplay restarts"); return -1; }
 if (!ub_text_load_try(ho, why, cap)) return 0;
 __atomic_add_fetch(&ub_text_lib.failures, 1, __ATOMIC_ACQ_REL);
 return -1;
}

/* --------------------------------------------------------------- producer */
static struct ub_text_prod {
 uint32_t gen, epoch, style_gen;
 int active, failed, mode;
 int fail_code;                    /* UB_TEXT_FAIL_* of a failed start (a new reading reopens PARSE) */
 struct ub_st_subs *subs;
 struct ub_st_style *style;
 struct ub_st_style_doc *doc;     /* unused: the look is resolved from look[] each time */
 char look[UB_ENGINES_LOOK_MAX];  /* the installed STYLE pair's look (look_n 0: none, Classic) */
 uint32_t look_n, look_seq;       /* its bytes; the hand-over it came with (ub_text_style_in.seq) */
 uint32_t look_epoch, look_generation;
 int32_t look_fp;                 /* the pair's Classic size (90..150, else the handoff's) */
 uint32_t profile;                /* UB_ST_PROFILE_* the style was resolved for */
 struct ub_st_layout *layout[UB_TS_SLOTS];
 int32_t charcode;
 uint32_t forced;                 /* the encoding the file was last read with (0: detected) */
 uint32_t next_enc;               /* how a session start reads its file: UB_TEXT_ENC_LOOKUP, or a choice */
 int reopen;                       /* the start below is the same session again with another reading */
 uint32_t next_ticket;            /* the choice that start serves (0: none) */
 unsigned char ch_key[32];        /* the digest a ticket's re-read found */
 struct ub_ts_plan plan;
 int warm_more;
 int warm_set;                    /* the typical glyph set still to warm (load, restyle) */
 uint32_t warm_sets;              /* times it was warmed (log, tests) */
 struct ub_st_subs *charset;      /* that set as a one-cue file, both plain and italic */
 uint32_t misses_seen;
 struct ub_text_handoff ho;
} ub_text_p;

static void ub_text_free_slot_memory(void) {          /* FREE slots: their layout and pixels are the producer's to release */
 unsigned i;
 for (i = 0; i < UB_TS_SLOTS; i++)
  if (ub_ts_state(&ub_text_q.slot[i]) == UB_TS_FREE) {
   if (ub_text_p.layout[i]) { ub_text_lib.api->layout_free(ub_text_p.layout[i]); ub_text_p.layout[i] = 0; }
   if (ub_text_pixels[i]) { free(ub_text_pixels[i]); ub_text_pixels[i] = 0; ub_text_stride[i] = 0; }
  }
}
/* The glyphs most cues use, warmed in the producer's idle time at load and
 * after a restyle (a 60 Hz soak on the player: catch-ups after a seek prepared cold):
 * Latin, the Polish letters, digits and punctuation, plain and italic. */
static const char ub_text_charset_srt[] =
 "1\n00:00:00,000 --> 00:00:01,000\n"
 "ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz 0123456789\n"
 "\xc4\x84\xc4\x86\xc4\x98\xc5\x81\xc5\x83\xc3\x93\xc5\x9a\xc5\xb9\xc5\xbb \xc4\x85\xc4\x87\xc4\x99\xc5\x82\xc5\x84\xc3\xb3\xc5\x9b\xc5\xba\xc5\xbc"
 " .,;:!?'\"-()[]%&/\xe2\x80\x93\xe2\x80\x94\xe2\x80\xa6\xe2\x80\x9e\xe2\x80\x9d\n"
 "<i>ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz 0123456789 "
 "\xc4\x85\xc4\x87\xc4\x99\xc5\x82\xc5\x84\xc3\xb3\xc5\x9b\xc5\xba\xc5\xbc .,;:!?-</i>\n";
static void ub_text_warm_arm(void) {
 const struct ub_subtext_api *A = ub_text_lib.api;
 if (!A || !ub_text_lib.e) return;
 if (!ub_text_p.charset) {
  struct ub_st_parse_opts po = {sizeof po, 0, 1, 0};
  if (A->subs_parse(ub_text_lib.e, ub_text_charset_srt, sizeof ub_text_charset_srt - 1, &po, &ub_text_p.charset, 0)) ub_text_p.charset = 0;
 }
 ub_text_p.warm_set = ub_text_p.charset != 0;
 ub_text_p.warm_more = 1;
}
static void ub_text_session_free(void) {
 const struct ub_subtext_api *A = ub_text_lib.api;
 if (A) {
  ub_text_free_slot_memory();
  if (ub_text_p.style) A->style_free(ub_text_p.style);
  if (ub_text_p.doc) A->style_doc_free(ub_text_p.doc);
  if (ub_text_p.subs) A->subs_free(ub_text_p.subs);
  if (ub_text_p.charset) A->subs_free(ub_text_p.charset);
 }
 ub_text_p.style = 0; ub_text_p.doc = 0; ub_text_p.subs = 0; ub_text_p.charset = 0; ub_text_p.active = 0; ub_text_p.warm_set = 0;
}
/* The subtitle file through libufs (bdplay never reads /mnt/usb with POSIX). */
/* -3: the file is larger than max (never a silent prefix). */
static int ub_text_read_file(const char *path, uint8_t **out, uint32_t *n) {
 const uint32_t max = UB_TEXT_MAX_FILE;
 struct ub_pgs_file f;
 uint8_t *buf = 0;
 uint32_t cap = 0, used = 0;
 memset(&f, 0, sizeof f);
 *out = 0; *n = 0;
 if (ub_pgs_pf->ufs_init) ub_pgs_pf->ufs_init();
 if (ub_pgs_file_open(&f, path)) { ub_pgs_file_close(&f); return -1; }
 for (;;) {
  long got;
  if (used == cap) {
   uint8_t *p;
   if (cap >= max) {                /* full: one byte more means the file is too large (never a silent prefix) */
    uint8_t extra;
    got = ub_pgs_file_read(&f, used, &extra, 1);
    if (got) { free(buf); ub_pgs_file_close(&f); return got < 0 ? -1 : -3; }
    break;
   }
   cap = cap ? (cap * 2 > max ? max : cap * 2) : (max < 65536 ? max : 65536);
   if (!(p = realloc(buf, cap))) { free(buf); ub_pgs_file_close(&f); return -2; }
   buf = p;
  }
  {
   uint32_t want = cap - used;
   got = ub_pgs_file_read(&f, used, buf + used, want);
   if (got < 0) { free(buf); ub_pgs_file_close(&f); return -1; }
   used += (uint32_t)got;
   if ((uint32_t)got < want) break;   /* short only at the end of the file */
  }
 }
 ub_pgs_file_close(&f);
 *out = buf; *n = used;
 return 0;
}
/* The Set_Attr record as the engine's native attributes (the one mapping, for
 * every style the presenter shows). */
static void ub_text_attrs_native(struct ub_st_native_attrs *na, const int32_t attrs[5], int32_t font_percent, int level) {
 int32_t pos = attrs[2] < -127 ? -127 : attrs[2] > 128 ? 128 : attrs[2];   /* clamped before negating (INT32_MIN) */
 memset(na, 0, sizeof *na);
 na->size = sizeof *na;
 na->size_step = attrs[3] >= 0 && attrs[3] <= 2 ? attrs[3] : 0;
 na->position = -pos;
 na->font_percent = font_percent >= 10 && font_percent <= 400 ? font_percent : 122;
 na->text_level = level;
 na->charcode = attrs[1] == 1 ? 1 : 0;
}
static void ub_text_native_attrs(struct ub_st_native_attrs *na, const int32_t attrs[5], int level) {
 ub_text_attrs_native(na, attrs, ub_text_p.ho.font_percent ? ub_text_p.ho.font_percent : 122, level);
 /* the room's Classic size, once saved: the installed pair's (producer thread, like every caller) */
 if (ub_text_p.look_fp >= 90 && ub_text_p.look_fp <= 150) na->font_percent = ub_text_p.look_fp;
 na->bottom_align = ub_text_p.ho.bottom_align;
}
/* The STYLE pair from the controller (controller thread): the newest one replaces the inbox
 * whole, the producer installs it at its next step (ub_text_look_adopt). A committed GREEN edit is in the newer
 * look (engage's style owner applied it before that generation); an edit still in preview stays on top of it. */
static void ub_text_style(const struct ub_text_style *s) {
 uint32_t n = s->look ? s->look_n : 0;
 if (n > sizeof ub_text_style_in.look) { ub_text_log("style: generation %u's look is %u bytes, above %u: not taken", s->generation, n, (unsigned)sizeof ub_text_style_in.look); return; }
 pthread_mutex_lock(&ub_text_style_in.lock);
 if (n) memcpy(ub_text_style_in.look, s->look, n);
 ub_text_style_in.n = n; ub_text_style_in.font_percent = s->font_percent;
 ub_text_style_in.epoch = s->epoch; ub_text_style_in.generation = s->generation;
 if (!++ub_text_style_in.seq) ub_text_style_in.seq = 1;
 pthread_mutex_unlock(&ub_text_style_in.lock);
 pthread_mutex_lock(&ub_text_ctl.lock);
 ub_text_ctl.style_gen++;
 if (ub_text_ctl.green_committed) { ub_text_ctl.bright = -1; ub_text_ctl.green_committed = 0; }
 pthread_mutex_unlock(&ub_text_ctl.lock);
 ub_text_kick();
}
/* The producer installs the newest pair the controller handed, when it is not the one installed: the look and
 * Classic's size of one generation together. None handed yet: Classic. */
static void ub_text_look_adopt(void) {
 int moved;
 pthread_mutex_lock(&ub_text_style_in.lock);
 moved = ub_text_style_in.seq != ub_text_p.look_seq;
 if (moved) {
  memcpy(ub_text_p.look, ub_text_style_in.look, ub_text_style_in.n);
  ub_text_p.look_n = ub_text_style_in.n; ub_text_p.look_fp = ub_text_style_in.font_percent; ub_text_p.look_seq = ub_text_style_in.seq;
  ub_text_p.look_epoch = ub_text_style_in.epoch; ub_text_p.look_generation = ub_text_style_in.generation;
 }
 pthread_mutex_unlock(&ub_text_style_in.lock);
 if (!moved) return;
 pthread_mutex_lock(&ub_text_ctl.lock);
 ub_text_ctl.look_epoch = ub_text_p.look_epoch; ub_text_ctl.look_generation = ub_text_p.look_generation;
 pthread_mutex_unlock(&ub_text_ctl.lock);
}
/* UB_PROFILE_* (sub_present.h) -> UB_ST_PROFILE_* / the scope GREEN edits */
static uint32_t ub_text_st_profile(int out) { return out == UB_PROFILE_HDR ? UB_ST_PROFILE_HDR : out == UB_PROFILE_DV ? UB_ST_PROFILE_DV : UB_ST_PROFILE_SDR; }
static uint32_t ub_text_green_scope(int out) { return out == UB_PROFILE_HDR ? UB_ST_SCOPE_HDR : out == UB_PROFILE_DV ? UB_ST_SCOPE_DV : UB_ST_SCOPE_BASE; }
/* A style from the look text with the player's attributes, for a profile; a
 * GREEN edit in progress (bright >= 0) sets text.brightness in the scope GREEN
 * saves to (style_brightness.h), so the edit shows as it will be saved. */
static int ub_text_style_from(const char *look, uint32_t n, uint32_t profile, int green_scope, int bright, const struct ub_st_native_attrs *na,
                              struct ub_st_style **out) {
 const struct ub_subtext_api *A = ub_text_lib.api;
 struct ub_st_style_doc *d = 0;
 struct ub_st_diag diag;
 int rc;
 memset(&diag, 0, sizeof diag); diag.size = sizeof diag;
 if (n || bright >= 0) {
  if ((rc = A->style_doc_parse(ub_text_lib.e, look, n, &d, &diag))) {
   ub_text_log("the look: line %u %s (%s); Classic", diag.line, diag.key, diag.reason);
   d = 0;
   if (bright >= 0) (void)A->style_doc_parse(ub_text_lib.e, "", 0, &d, 0);
  }
  if (d && bright >= 0) {
   char v[8];
   snprintf(v, sizeof v, "%d%%", bright > 100 ? 100 : bright);
   (void)A->style_set(d, (uint32_t)green_scope, "text.brightness", v);
  }
 }
 rc = A->style_resolve(ub_text_lib.e, d, profile, na, out);
 if (d) A->style_doc_free(d);
 return rc;
}
static int ub_text_resolve(const int32_t attrs[5], int level) {
 struct ub_st_native_attrs na;
 struct ub_st_style *s = 0;
 int rc, out, bright;
 pthread_mutex_lock(&ub_text_ctl.lock);
 int scope;
 out = ub_text_ctl.out_profile; bright = ub_text_ctl.bright; scope = ub_text_ctl.green_scope;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 ub_text_native_attrs(&na, attrs, level);
 ub_text_p.profile = ub_text_st_profile(out);
 if ((rc = ub_text_style_from(ub_text_p.look, ub_text_p.look_n, ub_text_p.profile, bright >= 0 ? scope : (int)ub_text_green_scope(out), bright, &na, &s))) return rc;
 if (ub_text_p.style) ub_text_lib.api->style_free(ub_text_p.style);
 ub_text_p.style = s;
 ub_text_p.warm_more = 1;
 return 0;
}
/* Nothing but blanks, line ends and NULs (UTF-16's and UTF-32's other bytes) after a
 * leading BOM (UTF-8, UTF-16 or UTF-32): a valid file without subtitles (READY, 0 cues),
 * unlike text with no timing line (PARSE). A BOM's bytes anywhere else are text. */
static int ub_text_blank(const uint8_t *p, uint32_t n) {
 uint32_t i = 0;
 if (n >= 4 && ((p[0] == 0xFF && p[1] == 0xFE && !p[2] && !p[3]) || (!p[0] && !p[1] && p[2] == 0xFE && p[3] == 0xFF))) i = 4;
 else if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) i = 3;
 else if (n >= 2 && ((p[0] == 0xFF && p[1] == 0xFE) || (p[0] == 0xFE && p[1] == 0xFF))) i = 2;
 for (; i < n; i++)
  if (p[i] != 0x20 && p[i] != 0x09 && p[i] != 0x0D && p[i] != 0x0A && p[i]) return 0;
 return 1;
}
/* The stored choice for a file's key, at a session's first reading: this process's own answers first (an answer
 * newer than the stick's memory), then the one the controller found on engage before this start
 * (enc_preset) when its key is this file's; 1 and *enc (0 for "auto"), 0 none (detection). */
static struct { unsigned char key[32]; uint32_t enc, used; } ub_text_enc_mem[16];
static uint32_t ub_text_enc_mem_clock;
static void ub_text_enc_remember(const unsigned char key[32], uint32_t enc) {
 uint32_t k, slot = 0;
 for (k = 0; k < 16; k++) {
  if (ub_text_enc_mem[k].used && !memcmp(ub_text_enc_mem[k].key, key, 32)) { slot = k; break; }
  if (ub_text_enc_mem[k].used < ub_text_enc_mem[slot].used) slot = k;
 }
 memcpy(ub_text_enc_mem[slot].key, key, 32); ub_text_enc_mem[slot].enc = enc; ub_text_enc_mem[slot].used = ++ub_text_enc_mem_clock;
}
static int ub_text_enc_stored(const unsigned char key[32], uint32_t *enc) {
 uint32_t k;
 int have = 0, mismatch = 0;
 for (k = 0; k < 16; k++) if (ub_text_enc_mem[k].used && !memcmp(ub_text_enc_mem[k].key, key, 32)) { *enc = ub_text_enc_mem[k].enc; return 1; }
 pthread_mutex_lock(&ub_text_ctl.lock);
 if (ub_text_ctl.sess_preset.valid && ub_text_ctl.sess_preset_gen == ub_text_p.gen) {
  if (memcmp(ub_text_ctl.sess_preset.key, key, 32)) mismatch = 1;
  else if (ub_text_ctl.sess_preset.have && ub_text_ctl.sess_preset.enc < UB_ST_ENC_COUNT) { *enc = ub_text_ctl.sess_preset.enc; have = 1; }
 }
 pthread_mutex_unlock(&ub_text_ctl.lock);
 if (mismatch) ub_text_log("encoding: the file changed since its probe; its stored choice is not used (detection)");
 return have;
}
/* The io thread's key of a file (engines.h file_key): SHA-256 of all of its bytes, as ub_text_parse computes it. */
__attribute__((unused)) static int ub_text_file_key(const char *path, unsigned char key[32]) {
 struct ub_sha256 h;
 char hex[65];
 uint8_t *data;
 uint32_t n, k;
 if (!ub_pgs_pf || ub_text_read_file(path, &data, &n)) return -1;
 ub_sha256_init(&h); ub_sha256_feed(&h, data, n); ub_sha256_end(&h, hex);
 free(data);
 for (k = 0; k < 32; k++) key[k] = (unsigned char)(h.h[k / 4] >> (24 - 8 * (k % 4)));
 return 0;
}
/* The controller, right before a start (engines.h enc_preset): what the next session's first reading takes. */
__attribute__((unused)) static void ub_text_enc_preset(const unsigned char *key, int have, uint32_t enc) {
 pthread_mutex_lock(&ub_text_ctl.lock);
 memset(&ub_text_ctl.preset, 0, sizeof ub_text_ctl.preset);
 if (key) { memcpy(ub_text_ctl.preset.key, key, 32); ub_text_ctl.preset.valid = 1; ub_text_ctl.preset.have = have != 0; ub_text_ctl.preset.enc = enc; }
 pthread_mutex_unlock(&ub_text_ctl.lock);
}
/* The record of the current file (subtitle_ops.h, the ENC_OFFER topic's body), kept in RAM under the control lock:
 * the controller copies the latest one (ub_text_choice_now) and publishes it on bdplay.sock (the ENC_OFFER
 * topic). The readings and the ask rule are the library's (enc_choice, once per
 * file); ASK also needs no stored entry and no answer yet. */
static struct ub_enc_choice ub_text_choice_rec;
static int ub_text_choice_ask;      /* the library's ask rule for this file (the stored entry and the answer aside) */
static struct ub_enc_choice ub_text_choice_out;   /* the latest record (seq 0: none yet) */
static uint32_t ub_text_choice_seq;
static void ub_text_choice_publish_locked(void) {
 struct ub_enc_choice *r = &ub_text_choice_rec;
 if (ub_text_ctl.key_gen != ub_text_ctl.gen || !ub_text_ctl.key_gen) return;
 if (!++ub_text_choice_seq) ub_text_choice_seq = 1;
 r->seq = ub_text_choice_seq;
 r->session = ub_text_ctl.gen;
 memcpy(r->key, ub_text_ctl.key, sizeof r->key);
 snprintf(r->path, sizeof r->path, "%s", ub_text_ctl.path);
 r->chosen = ub_text_ctl.chosen;
 r->flags &= ~(uint32_t)(UB_ENC_REMEMBERED | UB_ENC_ASK);
 if (ub_text_ctl.remembered) r->flags |= UB_ENC_REMEMBERED;
 if (ub_text_choice_ask && !ub_text_ctl.remembered && !ub_text_ctl.answered) r->flags |= UB_ENC_ASK;
 ub_text_choice_out = *r;
}
/* The latest record's seq (0: none in this process yet), copied into out only when it is not seen already (the
 * controller's thread, every pass; one control-lock hold). */
__attribute__((unused)) static uint32_t ub_text_choice_now(struct ub_enc_choice *out, uint32_t seen) {
 uint32_t q;
 pthread_mutex_lock(&ub_text_ctl.lock);
 q = ub_text_choice_out.seq;
 if (q && q != seen) *out = ub_text_choice_out;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 return q;
}
_Static_assert(UB_ST_CHOICE_SAMPLE == UB_ENC_SAMPLE && UB_ST_CHOICE_CANDS == UB_ENC_CANDS && (unsigned)UB_ST_CHOICE_ASK == (unsigned)UB_ENC_ASK &&
               (unsigned)UB_ST_CHOICE_UNICODE == (unsigned)UB_ENC_UNICODE && (unsigned)UB_ST_CHOICE_NO_LINE == (unsigned)UB_ENC_NO_LINE && (unsigned)UB_ST_CHOICE_NO_GLYPHS == (unsigned)UB_ENC_NO_GLYPHS &&
               UB_ST_CHOICE_ASK_BELOW == UB_ENC_ASK_BELOW, "the library's chooser and subtitle_ops.h agree");
#define UB_TEXT_ENC_LOOKUP 0xFFFFFFFFu   /* ub_text_parse: the stored entry for the file, else detection */
#ifdef UB_HOST_TEST
static void (*ub_text_reparse_hook)(void);   /* tests: between a ticket's first check and its parse */
#endif
/* Whether ticket's re-read may still go on (control lock held): the request current and pending, this session, and
 * the file the same bytes (its digest) as when it was asked. No liveness here: a pre-parse early-out only; whether the
 * reading installs is decided by ub_text_choice_done_locked's outcome (one liveness read). */
static int ub_text_choice_valid_locked(uint32_t ticket, const unsigned char key[32]) {
 return ticket == ub_text_ctl.ch_ticket && ub_text_ctl.ch_pending && ub_text_ctl.ch_gen == ub_text_ctl.gen &&
        ub_text_ctl.gen == ub_text_p.gen && ub_text_ctl.key_gen == ub_text_ctl.gen && !memcmp(ub_text_ctl.key, key, 32);
}
/* Reads and parses the file. ticket (0: none): a viewer's choice; the new cues, the
 * encoding and the remembered choice are installed only when, after the parse, the outcome
 * ub_text_choice_done_locked returns for it is APPLIED (the ticket still valid and its playback
 * live: one read decides both); else nothing is installed and the result is -2. 0 installed,
 * -1 failed (*code), -2 overtaken or its playback ended. */
static int ub_text_parse(const char *path, int32_t charcode, uint32_t enc_req, uint32_t ticket, char *why, size_t cap, int *code) {
 struct ub_st_parse_opts po = {sizeof po, charcode == 1 ? 1 : 0, 0, 0};   /* format 0: SRT or TMPlayer by content */
 struct ub_st_parse_report rep;
 struct ub_st_subs *subs = 0;
 uint8_t *data;
 uint32_t n;
 uint64_t t0 = ub_text_us();
 int prose = 0;
 int rc = ub_text_read_file(path, &data, &n);
 /* this reading is attempted once, whatever comes of it: a failed change is not retried
  * on every wake; the old text stays until a reading succeeds */
 ub_text_p.charcode = charcode;
 if (!rc) {
  /* the file's key (SHA-256 of all of its bytes) and, for a first reading, its stored entry */
  struct ub_sha256 h;
  char hex[65];
  unsigned char key[32];
  uint32_t k, stored = 0;
  int have = 0, fresh = 0;
  ub_sha256_init(&h); ub_sha256_feed(&h, data, n); ub_sha256_end(&h, hex);
  for (k = 0; k < 32; k++) key[k] = (unsigned char)(h.h[k / 4] >> (24 - 8 * (k % 4)));   /* the digest's bytes (no sscanf: glibc 2.38's __isoc23 names) */
  if (enc_req == UB_TEXT_ENC_LOOKUP) have = ub_text_enc_stored(key, &stored);
  po.encoding = enc_req == UB_TEXT_ENC_LOOKUP ? (have ? stored : 0) : enc_req;
  if (ticket) {                      /* a choice for the file as it was asked: changed in place, or overtaken: gone */
   int valid;
   pthread_mutex_lock(&ub_text_ctl.lock);
   valid = ub_text_choice_valid_locked(ticket, key);
   if (!valid) ub_text_choice_done_locked(ticket, UB_TEXT_CHOICE_GONE, 0);
   pthread_mutex_unlock(&ub_text_ctl.lock);
   if (!valid) { free(data); snprintf(why, cap, "the choice was overtaken or the file changed"); return -2; }   /* forced unchanged */
   memcpy(ub_text_p.ch_key, key, sizeof key);
#ifdef UB_HOST_TEST
   if (ub_text_reparse_hook) { void (*hk)(void) = ub_text_reparse_hook; ub_text_reparse_hook = 0; hk(); }
#endif
  }
  pthread_mutex_lock(&ub_text_ctl.lock);
  if (!ticket && ub_text_ctl.gen == ub_text_p.gen && (ub_text_ctl.key_gen != ub_text_ctl.gen || memcmp(ub_text_ctl.key, key, sizeof key))) {
   memcpy(ub_text_ctl.key, key, sizeof key); ub_text_ctl.key_gen = ub_text_ctl.gen;   /* a new file: its own choice */
   ub_text_ctl.chosen = have ? stored : 0; ub_text_ctl.remembered = (uint32_t)have; ub_text_ctl.answered = 0;
   memset(&ub_text_choice_rec, 0, sizeof ub_text_choice_rec); ub_text_choice_ask = 0;
   fresh = 1;
  }
  pthread_mutex_unlock(&ub_text_ctl.lock);
  if (fresh && ub_text_lib.api->size >= offsetof(struct ub_subtext_api, enc_choice) + sizeof ub_text_lib.api->enc_choice) {
   /* the file's readings, once per file (the library's ranking, its lines, its ask rule) */
   static struct ub_st_enc_choice ch;
   memset(&ch, 0, sizeof ch); ch.size = sizeof ch;
   if (!ub_text_lib.api->enc_choice(ub_text_lib.e, data, n, charcode == 1 ? 1 : 0, &ch)) {
    struct ub_enc_choice *r = &ub_text_choice_rec;
    uint32_t c, cnt = ch.count < UB_ENC_CANDS ? ch.count : UB_ENC_CANDS;
    pthread_mutex_lock(&ub_text_ctl.lock);
    if (ub_text_ctl.key_gen == ub_text_ctl.gen && !memcmp(ub_text_ctl.key, key, sizeof key)) {
     r->detected = ch.detected; r->confidence = ch.confidence; r->count = cnt; r->asked = ch.asked; r->sample_line = ch.sample_line;
     r->flags = ch.flags & (UB_ENC_UNICODE | UB_ENC_NO_LINE | UB_ENC_NO_GLYPHS);
     for (c = 0; c < cnt; c++) {
      r->cand[c].enc = ch.cand[c].enc; r->cand[c].score = ch.cand[c].score;
      memcpy(r->cand[c].sample, ch.cand[c].sample, sizeof r->cand[c].sample);
      r->cand[c].sample[sizeof r->cand[c].sample - 1] = 0;
     }
     ub_text_choice_ask = (ch.flags & UB_ST_CHOICE_ASK) != 0;
    }
    pthread_mutex_unlock(&ub_text_ctl.lock);
   }
  }
 } else po.encoding = enc_req == UB_TEXT_ENC_LOOKUP ? 0 : enc_req;
 if (!ticket) ub_text_p.forced = po.encoding;   /* a choice's reading is in force only once its outcome is APPLIED */
 if (rc) { snprintf(why, cap, rc == -2 ? "no memory for the file" : rc == -3 ? "file over 4 MiB" : "cannot read the file"); *code = rc == -3 ? UB_TEXT_FAIL_SIZE : rc == -2 ? UB_TEXT_FAIL_MEMORY : UB_TEXT_FAIL_FILE; return -1; }
 memset(&rep, 0, sizeof rep); rep.size = sizeof rep;
 rc = ub_text_lib.api->subs_parse(ub_text_lib.e, data, n, &po, &subs, &rep);
 if (!rc && !rep.cues && !rep.skipped && !rep.empty && !ub_text_blank(data, n)) rc = UB_ST_EFORMAT, prose = 1;   /* text, but no timing line: not subtitles */
 free(data);
 if (rc) {
  if (subs) ub_text_lib.api->subs_free(subs);
  snprintf(why, cap, rc == UB_ST_ENOMEM ? "no memory to parse the file (%d)" : prose ? "not a subtitle file (parse %d)" : "parse %d", rc);
  *code = rc == UB_ST_ENOMEM ? UB_TEXT_FAIL_MEMORY : UB_TEXT_FAIL_PARSE;
  if (ticket) {
   pthread_mutex_lock(&ub_text_ctl.lock);
   ub_text_choice_done_locked(ticket, ub_text_choice_valid_locked(ticket, ub_text_p.ch_key) ? UB_TEXT_CHOICE_REFUSED : UB_TEXT_CHOICE_GONE, 0);
   pthread_mutex_unlock(&ub_text_ctl.lock);
  }
  return -1;
 }
 if (ticket) {                        /* installed only on the outcome it ends with (one liveness read) */
  int out;
  pthread_mutex_lock(&ub_text_ctl.lock);
  out = ub_text_choice_done_locked(ticket, ub_text_choice_valid_locked(ticket, ub_text_p.ch_key) ? UB_TEXT_CHOICE_APPLIED : UB_TEXT_CHOICE_GONE, po.encoding);
  if (out == UB_TEXT_CHOICE_APPLIED) ub_text_ctl.epoch++;   /* nothing planned from the old reading is shown */
  pthread_mutex_unlock(&ub_text_ctl.lock);
  if (out != UB_TEXT_CHOICE_APPLIED) { ub_text_lib.api->subs_free(subs); snprintf(why, cap, "the choice was overtaken or its playback ended"); return -2; }
  ub_text_p.forced = po.encoding;   /* APPLIED: the chosen reading is the one in force from now on */
 }
 if (ub_text_p.subs) ub_text_lib.api->subs_free(ub_text_p.subs);
 ub_text_p.subs = subs; ub_text_p.warm_more = 1;
 ub_text_log("parsed %s: %u bytes, %s, %u cues (%u skipped), encoding %u (%u%%), %u bytes replaced, in %llu ms",
             path, n, rep.format == UB_ST_FORMAT_TMPLAYER ? "TMPlayer" : "SRT", rep.cues, rep.skipped, rep.encoding, rep.confidence, rep.replaced,
             (unsigned long long)ub_text_us_ms((int64_t)(ub_text_us() - t0)));
 {   /* what of the file's content is lost in the parse: published with the cues it goes with */
  uint32_t lost = (rep.skipped ? UB_LOST_SKIPPED : 0u) | (rep.limit_hits ? UB_LOST_CUT : 0u) | (rep.replaced ? UB_LOST_REPLACED : 0u);
  /* bad_timing counts every timing-shaped line that does not parse, also dialogue such as
     "10:30 -> 11:30" that stays in its cue: a log figure, never a loss by itself */
  if (lost)
   ub_text_log("content lost in %s: %u cues or blocks that cannot show (%u lines shaped like timing do not parse), %u cut at a limit, %u bytes not valid in the encoding",
               path, rep.skipped, rep.bad_timing, rep.limit_hits, rep.replaced);
  else if (rep.bad_timing)
   ub_text_log("timing-shaped lines read as text in %s: %u", path, rep.bad_timing);
  /* ABI 1.7 (R-ORPH-T): text blocks in no cue without a timing-shaped line (a note, "1." numbers, a part marker):
     dropped, no cue lost, so never a loss shown; an older library leaves the field 0 */
  if (rep.orphan)
   ub_text_log("text in no cue in %s: %u blocks dropped (no timing line, no cue lost)", path, rep.orphan);
  pthread_mutex_lock(&ub_text_ctl.lock);
  ub_text_ctl.lost_parse = lost;
 }
 ub_text_ctl.cues = rep.cues;   /* the cues and the encoding they were read in, together */
 if (ub_text_ctl.gen == ub_text_p.gen) {   /* this session's file only */
  ub_text_ctl.encoding = rep.encoding; ub_text_ctl.bom = rep.bom; ub_text_ctl.confidence = rep.confidence;
  if (!ub_text_choice_rec.count) {         /* the record's readings: what this reading found */
   ub_text_choice_rec.detected = rep.encoding; ub_text_choice_rec.confidence = rep.confidence;
   ub_text_choice_rec.count = 1; ub_text_choice_rec.cand[0].enc = rep.encoding; ub_text_choice_rec.cand[0].score = 100;
   if (ub_enc_unicode(rep.encoding)) ub_text_choice_rec.flags |= UB_ENC_UNICODE;
  }
 }
 pthread_mutex_unlock(&ub_text_ctl.lock);
 return 0;
}
/* What of the file the style at load cannot show as written (subs_check): characters no font has, Hebrew and
 * Arabic laid out left to right; published as UB_LOST_NOFONT / UB_LOST_RTL with a log line. Not looked at again
 * on a restyle (the notice is the load's). An engine without the entry, or a failure: nothing claimed. */
static void ub_text_cover(const char *path) {
 const struct ub_subtext_api *A = ub_text_lib.api;
 struct ub_st_subs_check ck;
 uint32_t lost = 0;
 memset(&ck, 0, sizeof ck); ck.size = sizeof ck;
 if (A && ub_text_p.subs && ub_text_p.style && A->size >= offsetof(struct ub_subtext_api, subs_check) + sizeof A->subs_check &&
     !A->subs_check(ub_text_lib.e, ub_text_p.style, ub_text_p.subs, &ck)) {
  lost = (ck.nofont ? UB_LOST_NOFONT : 0u) | (ck.rtl ? UB_LOST_RTL : 0u);
  if (ck.nofont) ub_text_log("content lost in %s: %u characters in %u cues have no font (first U+%04X), shown as a box", path, ck.nofont, ck.nofont_cues, ck.first_nofont);
  if (ck.rtl) ub_text_log("content lost in %s: %u Hebrew or Arabic letters in %u cues, shown left to right", path, ck.rtl, ck.rtl_cues);
 }
 pthread_mutex_lock(&ub_text_ctl.lock);
 if (ub_text_ctl.gen == ub_text_p.gen) ub_text_ctl.lost_fonts = lost;
 pthread_mutex_unlock(&ub_text_ctl.lock);
}
/* Session start on the producer: library, style document, file, style. */
static int ub_text_session_begin(const char *path, const int32_t attrs[5], int level, char *why, size_t cap, int *code) {
 struct ub_text_handoff ho;
 if (!ub_text_handoff_read(&ho)) { snprintf(why, cap, "no valid handoff from the helper"); *code = UB_TEXT_FAIL_HANDOFF; return -1; }
 ub_text_p.ho = ho;
 if (ub_text_load(&ho, why, cap)) { *code = UB_TEXT_FAIL_LIBRARY; return -1; }
 ub_text_look_adopt();
 if (ub_text_parse(path, attrs[1], ub_text_p.next_enc, ub_text_p.next_ticket, why, cap, code)) return -1;
 if (ub_text_resolve(attrs, level)) {
  /* the saved look cannot be resolved: Classic inside TEXT, not a failure;
   * only Classic itself failing is one */
  ub_text_log("style: the saved look could not be resolved; Classic shown");
  ub_text_p.look_n = 0;
  if (ub_text_resolve(attrs, level)) { snprintf(why, cap, "style"); *code = UB_TEXT_FAIL_STYLE; return -1; }
 }
 ub_text_cover(path);
 return 0;
}
/* Lays out the link at sub time t and renders it into slot i's own pixels.
 * A restyle (from, fixed) re-renders exactly the cues of layout `from` for
 * its own link `fixed`, never whatever subs_at() finds now.
 * 0 ok (link set), else an engine error. */
static int ub_text_prepare(unsigned i, int64_t t, struct ub_ts_link *link, const struct ub_st_layout *from, const struct ub_ts_link *fixed) {
 const struct ub_subtext_api *A = ub_text_lib.api;
 struct ub_ts_slot *s = &ub_text_q.slot[i];
 struct ub_st_frame_key key;
 struct ub_st_layout *l = 0;
 struct ub_st_rect reg[UB_ST_MAX_REGIONS], box;
 uint32_t nreg = 0, k;
 int64_t next = UB_TS_FOREVER;
 int rc;
 memset(&key, 0, sizeof key); key.size = sizeof key;
 s->n = 0;
 if (from && fixed) {
  *link = *fixed;
  if (A->size < offsetof(struct ub_subtext_api, layout_restyle) + sizeof A->layout_restyle) return UB_ST_ENOTIMPL;
  rc = A->layout_restyle(ub_text_lib.e, from, ub_text_p.style, &l);
 } else {
  if ((rc = A->subs_at(ub_text_p.subs, t, &key, &next))) return rc;
  link->start = t; link->end = next;
  if (!key.n) return 0;          /* a gap: only clears */
  rc = A->frame_layout(ub_text_lib.e, ub_text_p.style, ub_text_p.subs, &key, &l);
 }
 if (rc) return rc;
 if ((rc = A->layout_regions(l, reg, UB_ST_MAX_REGIONS, &nreg)) || !nreg) { A->layout_free(l); return rc; }
 box = reg[0];
 for (k = 1; k < nreg; k++) {
  int32_t x1 = box.x + box.w > reg[k].x + reg[k].w ? box.x + box.w : reg[k].x + reg[k].w;
  int32_t y1 = box.y + box.h > reg[k].y + reg[k].h ? box.y + box.h : reg[k].y + reg[k].h;
  if (reg[k].x < box.x) box.x = reg[k].x;
  if (reg[k].y < box.y) box.y = reg[k].y;
  box.w = x1 - box.x; box.h = y1 - box.y;
 }
 if (box.x < 0) { box.w += box.x; box.x = 0; }
 if (box.y < 0) { box.h += box.y; box.y = 0; }
 if (box.x + box.w > (int32_t)UB_CANVAS_W) box.w = (int32_t)UB_CANVAS_W - box.x;
 if (box.y + box.h > (int32_t)UB_CANVAS_H) box.h = (int32_t)UB_CANVAS_H - box.y;
 if (box.w <= 0 || box.h <= 0) { A->layout_free(l); return 0; }
 {
  uint32_t stride = (uint32_t)box.w * 4u, need = stride * (uint32_t)box.h;
  struct ub_st_surface surf;
  struct ub_st_render_opts ro = {sizeof ro, box.x, box.y, UB_ST_RENDER_CLEAR};
  struct ub_st_rect out[UB_ST_MAX_REGIONS];
  uint32_t nout = 0;
  if (ub_text_stride[i] * (uint32_t)ub_text_box[i].h < need || !ub_text_pixels[i]) {
   free(ub_text_pixels[i]);
   if (!(ub_text_pixels[i] = malloc(need))) { ub_text_stride[i] = 0; A->layout_free(l); return UB_ST_ENOMEM; }
  }
  ub_text_stride[i] = stride;
  ub_text_box[i] = (struct ub_rect){(uint16_t)box.x, (uint16_t)box.y, (uint16_t)box.w, (uint16_t)box.h};
  surf.size = sizeof surf; surf.pixels = ub_text_pixels[i]; surf.stride = (int32_t)stride; surf.width = box.w; surf.height = box.h; surf.format = UB_ST_FORMAT_ARGB32;
  if ((rc = A->frame_render(ub_text_lib.e, l, &surf, &ro, out, UB_ST_MAX_REGIONS, &nout))) { A->layout_free(l); return rc; }
  /* the layout's regions (clipped): CLEAR wrote all of them */
  for (k = 0; k < nreg && s->n < UB_MAX_RECTS; k++) {
   int32_t x0 = reg[k].x < box.x ? box.x : reg[k].x, y0 = reg[k].y < box.y ? box.y : reg[k].y;
   int32_t x1 = reg[k].x + reg[k].w, y1 = reg[k].y + reg[k].h;
   if (x1 > box.x + box.w) x1 = box.x + box.w;
   if (y1 > box.y + box.h) y1 = box.y + box.h;
   if (x1 > x0 && y1 > y0) s->rect[s->n++] = (struct ub_rect){(uint16_t)x0, (uint16_t)y0, (uint16_t)(x1 - x0), (uint16_t)(y1 - y0)};
  }
 }
 if (ub_text_p.layout[i]) A->layout_free(ub_text_p.layout[i]);
 ub_text_p.layout[i] = l;
 return 0;
}
static uint32_t ub_text_misses(void) {
 struct ub_st_stats st;
 memset(&st, 0, sizeof st); st.size = sizeof st;
 if (ub_text_lib.api->engine_stats(ub_text_lib.e, &st)) return 0;
 pthread_mutex_lock(&ub_text_ctl.lock);
 ub_text_ctl.heap_used = st.heap_used; ub_text_ctl.heap_peak = st.heap_peak; ub_text_ctl.cache_used = st.cache_used;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 return st.cache_misses;
}
/* Prepares link at t into a free slot for epoch/style; hands it over if it is
 * still valid: same epoch and ending after now + T_commit while playing,
 * after now while paused (a paused clock can stay inside a short cue
 * indefinitely). from/fixed: a restyle of that layout for its
 * own link. */
#ifdef UB_HOST_TEST
static void (*ub_text_publish_hook)(void);   /* the tests' point between a preparation and its publication */
#endif
static int ub_text_prepare_link(int64_t t, int64_t planned, uint32_t epoch, uint32_t style_gen, const struct ub_st_layout *from,
                                const struct ub_ts_link *fixed, int playing, int64_t *end) {
 int i = ub_ts_take(&ub_text_q), rc, valid;
 struct ub_ts_slot *s;
 struct ub_ts_link link;
 uint64_t t0 = ub_text_us(), t1;
 uint32_t m0 = ub_text_misses(), m1;
 int64_t now_sub;
 uint32_t cur_epoch;
 if (i < 0) return UB_TEXT_NO_SLOT;
 s = &ub_text_q.slot[i];
 rc = ub_text_prepare((unsigned)i, t, &link, from, fixed);
 t1 = ub_text_us(); m1 = ub_text_misses();
 if (rc) {
  ub_ts_set(s, UB_TS_FREE);
  ub_text_log("prepare at %lld failed: %d", (long long)t, rc);
  return rc;
 }
 if (end) *end = link.end;
 s->epoch = epoch; s->style_gen = style_gen; s->link = link; s->planned = planned; s->session = ub_text_p.gen;
 s->prep_us = (uint32_t)(t1 - t0); s->cold = ub_text_p.plan.cold; s->misses = m1 - m0;
 s->ready_us = t1;
 ub_ts_plan_measured(&ub_text_p.plan, s->prep_us, s->cold || s->misses);
 if (s->n) ub_text_p.plan.cold = 0;   /* the epoch's first cue keeps the cold start; an empty gap before it does not use it */
#ifdef UB_HOST_TEST
 if (ub_text_publish_hook) { void (*f)(void) = ub_text_publish_hook; ub_text_publish_hook = 0; f(); }
#endif
 /* published under the control lock: an epoch retired (a stop, a seek, a new D) under the same lock is
  * seen here and the slot goes FREE, or it comes after the slot is READY and the presenter's age-based
  * reaping frees it; a slot of a retired epoch never becomes READY afterwards */
 pthread_mutex_lock(&ub_text_ctl.lock);
 ub_text_clk_locked();
 now_sub = ub_text_sub_now_locked(ub_pgs_ms());
 cur_epoch = ub_text_ctl.epoch;
 valid = ub_ts_valid(epoch, cur_epoch, link.end, now_sub, playing ? (int64_t)(ub_text_p.plan.commit_us >> 10) * 90 + 90 : 0);
 if (valid) ub_ts_set(s, UB_TS_READY);
 pthread_mutex_unlock(&ub_text_ctl.lock);
 if (!valid) {
  ub_ts_set(s, UB_TS_FREE);
  /* another epoch meanwhile: not late, just obsolete; the caller stops and
   * plans again from the new one (the 60 Hz run counted six of these as
   * drops, prepared one after another against a stale snapshot) */
  if (epoch != cur_epoch) return UB_TEXT_EPOCH_GONE;
  /* finished after its link ended: dropped */
  if (s->n) { __atomic_add_fetch(&ub_text_dropped_late, 1, __ATOMIC_RELAXED); ub_text_log("dropped %lld..%lld: prepared %u us, too late", (long long)link.start, (long long)link.end, s->prep_us); }
  return 1;
 }
 if (s->n) ub_text_log("prepared %lld..%lld: %u regions (%ux%u) in %u us%s, %u cache misses",
                       (long long)link.start, link.end == UB_TS_FOREVER ? -1ll : (long long)link.end, s->n, ub_text_box[i].w, ub_text_box[i].h,
                       s->prep_us, from ? " (restyle)" : s->cold ? " (cold)" : "", s->misses);
 ub_text_wake_presenter();
 return 0;
}
/* Style changed: the shown link first, then the waiting ones by their start,
 * each only if its restyle still fits before its deadline. A waiting link that
 * already covers now is the cue of now off screen (the room's preview over it,
 * the viewer's Off): restyled as the shown one, so it comes back in the new look
 * (its deadline passed with its start; skipped, the old look would show until
 * the next cue). */
static void ub_text_restyle(uint32_t epoch, uint32_t style_gen, int64_t now_sub, int playing, int32_t sync_ms) {
 int done[UB_TS_SLOTS] = {0};
 for (;;) {
  int best = -1;
  unsigned i;
  for (i = 0; i < UB_TS_SLOTS; i++) {
   const struct ub_ts_slot *s = &ub_text_q.slot[i];
   uint32_t st = ub_ts_state(s);
   if (done[i] || (st != UB_TS_READY && st != UB_TS_SHOWN) || s->epoch != epoch || s->style_gen == style_gen || !s->n) continue;
   if (best < 0 || st == UB_TS_SHOWN || (ub_ts_state(&ub_text_q.slot[best]) != UB_TS_SHOWN && s->link.start < ub_text_q.slot[best].link.start)) best = (int)i;
  }
  if (best < 0) return;
  done[best] = 1;
  {
   const struct ub_ts_slot *s = &ub_text_q.slot[best];
   if (playing && ub_ts_state(s) != UB_TS_SHOWN && s->link.start > now_sub) {
    int64_t due_us;
    pthread_mutex_lock(&ub_text_ctl.lock);
    ub_text_clk_locked();
    due_us = ub_clk_due_ms(&ub_text_ctl.clock, s->link.start - ub_sync_ticks90(sync_ms)) * 1000;
    pthread_mutex_unlock(&ub_text_ctl.lock);
    if (ub_ts_deadline(&ub_text_p.plan, due_us) - (int64_t)ub_text_us() < (int64_t)ub_text_p.plan.prep_us) continue;   /* the old style goes out */
   }
   {
    /* a copy: the slot may be freed and taken again by this very call */
    struct ub_ts_link own = s->link;
    int64_t at = own.start > now_sub ? own.start : now_sub;
    if (own.end != UB_TS_FOREVER && own.end <= now_sub) continue;   /* ended: nothing to restyle */
    (void)ub_text_prepare_link(at, at, epoch, style_gen, ub_text_p.layout[best], &own, playing, 0);
   }
  }
 }
}
static void ub_text_preview_render(int64_t now_sub);
/* ---------------------------------------------------------------- line now */
/* "Last line now" / "Next line now" on the
 * producer, the owner of the cue index: dir -1 last, +1 next; k_ms is taken
 * off the title time while playing (the viewer's reaction and the key's way),
 * 0 while paused. Answered once with ok 0 when there is no cue, no clock, or
 * no D within +-5 min that shows the cue. */
/* anchor90: for a RED, the start of the RED the owner applied last in the
 * current D generation (-1: none) */
__attribute__((unused)) static void ub_text_line_ask(uint32_t seq, int dir, int32_t k_ms, int64_t anchor90) {
 pthread_mutex_lock(&ub_text_ctl.lock);
 ub_text_ctl.line_req.seq = seq; ub_text_ctl.line_req.dir = dir; ub_text_ctl.line_req.k_ms = k_ms; ub_text_ctl.line_req.anchor90 = anchor90;
 ub_text_ctl.line_req.session = ub_text_ctl.gen; ub_text_ctl.line_req.sync_gen = ub_text_ctl.sync_gen;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 ub_text_kick();
}
/* 1 with the answer to seq, 0 not answered (yet) */
__attribute__((unused)) static int ub_text_line_answer(uint32_t seq, struct ub_line_ans *out) {
 int got;
 pthread_mutex_lock(&ub_text_ctl.lock);
 got = seq && ub_text_ctl.line_ans.seq == seq;
 if (got) *out = ub_text_ctl.line_ans;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 return got;
}
static int ub_text_line_get(void *ctx, uint32_t i, int64_t *st, int64_t *en) {
 struct ub_st_cue_view v;
 (void)ctx;
 memset(&v, 0, sizeof v); v.size = sizeof v;
 if (ub_text_lib.api->subs_cue(ub_text_p.subs, i, &v)) return 0;
 *st = v.start90k; *en = v.end90k;
 return 1;
}
#ifdef UB_HOST_TEST
static void (*ub_line_scan_hook)(void);   /* the tests' point between the scan and the publication */
static void (*ub_text_submit_hook)(void); /* the tests' point between a commit's choice and its submit */
#endif
static void ub_text_line_serve(uint64_t now_ms) {
 struct ub_line_req q;
 struct ub_line_ans a;
 int64_t title = 0, comp, start = -1, end;
 int valid, playing, current;
 pthread_mutex_lock(&ub_text_ctl.lock);
 q = ub_text_ctl.line_req;
 current = ub_text_ctl.gen == q.session && ub_text_ctl.sync_gen == q.sync_gen;
 /* a stale request is answered "none" at once; a current one only from this
  * session's index (the producer may still hold the last one) */
 if (!q.seq || ub_text_ctl.line_ans.seq == q.seq || (current && ub_text_p.gen != q.session)) { pthread_mutex_unlock(&ub_text_ctl.lock); return; }
 ub_text_clk_locked();
 valid = ub_text_clk_valid_locked();
 if (valid) title = ub_clk_pts90(&ub_text_ctl.clock, now_ms);
 playing = !ub_text_paused_locked();
 a.base_ms = ub_text_ctl.sync_ms;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 a.seq = q.seq; a.ok = 0; a.d_ms = a.base_ms; a.session = q.session; a.sync_gen = q.sync_gen; a.start90 = -1;
 if (current && valid && ub_text_p.subs && ub_text_lib.api) {
  comp = playing ? title - (int64_t)q.k_ms * UB_SYNC_TICKS_PER_MS : title;
  if (!ub_sync_line_pick(q.dir, ub_sync_sub90(comp, a.base_ms), q.dir < 0 ? q.anchor90 : -1, ub_text_ctl.cues, ub_text_line_get, 0, &start, &end) &&
      !ub_sync_for_cue_now(title, comp, start, end, &a.d_ms)) { a.ok = 1; a.start90 = start; }
 }
#ifdef UB_HOST_TEST
 if (ub_line_scan_hook) ub_line_scan_hook();
#endif
 pthread_mutex_lock(&ub_text_ctl.lock);
 /* the session and D the answer was made for still in effect, else "none" */
 if (ub_text_ctl.gen != q.session || ub_text_ctl.sync_gen != q.sync_gen) { a.ok = 0; a.d_ms = a.base_ms; a.start90 = -1; }
 if (ub_text_ctl.line_req.seq == q.seq) ub_text_ctl.line_ans = a;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 ub_text_log("line now %s: %s (D %d -> %d ms)", q.dir < 0 ? "last" : "next", a.ok ? "found" : "none", (int)a.base_ms, (int)a.d_ms);
}
/* A request's end, once (control lock held), every ticketed completion through here: its outcome, returned, and on
 * APPLIED the choice in force for this file and the question answered (this process remembers it for the file). The
 * one liveness read of a completion: an APPLIED or a REFUSED of a playback that is not live any more (the request's
 * play_gen, the platform's live(): one load, no lock) ends GONE and nothing is remembered; GONE also for a ticket that is
 * not the pending one (a newer request took its place, or it ended). The caller installs only on a returned APPLIED. */
static int ub_text_choice_done_locked(uint32_t ticket, int result, uint32_t enc) {
 const struct ub_text_platform *pf = __atomic_load_n(&ub_text_pf, __ATOMIC_ACQUIRE);
 if (!ticket || ticket != ub_text_ctl.ch_ticket || !ub_text_ctl.ch_pending) return UB_TEXT_CHOICE_GONE;
 if (result != UB_TEXT_CHOICE_GONE && !(pf && pf->live && pf->live(ub_text_ctl.ch_play_gen))) result = UB_TEXT_CHOICE_GONE;
 ub_text_ctl.ch_pending = 0;
 ub_text_ctl.out_ticket = ticket; ub_text_ctl.out_result = result;
 if (result == UB_TEXT_CHOICE_APPLIED) {
  ub_text_ctl.chosen = enc; ub_text_ctl.answered = 1; ub_text_ctl.remembered = 0;
  ub_text_enc_remember(ub_text_ctl.key, enc);
 }
 return result;
}
/* The subtitle time at now_ms (-1: no valid clock) and whether it plays (control lock held, the copy refreshed).
 * Deadlines hold through a stall (the estimate and its stamp stay right); only a pause the samples state lets
 * the chain be finished at leisure. */
static int64_t ub_text_now_locked(uint64_t now_ms, int *playing) {
 *playing = !ub_text_paused_locked();
 return ub_text_clk_valid_locked() ? ub_text_sub_now_locked(now_ms) : -1;
}
/* One producer step; returns the poll timeout (ms, -1 = until woken). */
static int ub_text_produce(void) {
 uint32_t gen, epoch, style_gen;
 int want, mode, level, playing, timeout = -1, code = UB_TEXT_FAIL_NONE;
 uint32_t ch_ticket = 0, ch_enc = 0;
 int32_t sync_ms;
 int32_t attrs[5];
 char path[UB_TEXT_PATH_MAX], why[64];
 int64_t now_sub, now_us;
 uint64_t now_ms;
 pthread_mutex_lock(&ub_text_ctl.lock);
 ub_text_clk_locked();
 gen = ub_text_ctl.gen; epoch = ub_text_ctl.epoch; style_gen = ub_text_ctl.style_gen;
 want = ub_text_ctl.want; mode = ub_text_ctl.mode; level = ub_text_ctl.level; sync_ms = ub_text_ctl.sync_ms;
 memcpy(attrs, ub_text_ctl.attrs, sizeof attrs);
 memcpy(path, ub_text_ctl.path, sizeof path);
 if (ub_text_ctl.ch_pending && ub_text_ctl.ch_gen == ub_text_ctl.gen) { ch_ticket = ub_text_ctl.ch_ticket; ch_enc = ub_text_ctl.ch_enc; }
 now_ms = ub_pgs_ms();
 now_sub = ub_text_now_locked(now_ms, &playing);
 pthread_mutex_unlock(&ub_text_ctl.lock);
 now_us = (int64_t)ub_text_us();
 if (ub_text_lib.api) ub_text_free_slot_memory();
 if (!want) { if (ub_text_p.active) ub_text_session_free(); ub_text_p.gen = gen; return -1; }
 if (ub_text_p.gen == gen && ub_text_p.failed && ub_text_p.fail_code == UB_TEXT_FAIL_PARSE &&
     (attrs[1] != ub_text_p.charcode || ch_ticket)) {
  /* a file that did not parse, and now another reading (a chosen encoding, a charcode):
   * the same session starts again, once per reading */
  ub_text_p.next_enc = ch_ticket ? ch_enc : ub_text_p.forced; ub_text_p.next_ticket = ch_ticket; ub_text_p.reopen = 1;
  pthread_mutex_lock(&ub_text_ctl.lock);
  if (ub_text_ctl.gen == gen) {
   ub_text_ctl.state = UB_TEXT_STATE_LOADING; ub_text_ctl.failed_gen = 0;
   ub_text_ctl.fail_code = UB_TEXT_FAIL_NONE; ub_text_ctl.reason[0] = 0;
  }
  pthread_mutex_unlock(&ub_text_ctl.lock);
  ub_text_p.gen = 0;                 /* gen is never 0: the start below runs again */
  ub_text_log("a new reading for the file that did not parse: started again");
 }
 if (ub_text_p.gen != gen) {
  int reopen = ub_text_p.reopen && ch_ticket;   /* a chosen reading for a file that did not parse */
  ub_text_session_free();
  if (!ub_text_p.reopen) { ub_text_p.next_enc = UB_TEXT_ENC_LOOKUP; ub_text_p.next_ticket = 0; }   /* a new session: the stored entry or detection */
  ub_text_p.reopen = 0;
  ub_text_p.gen = gen; ub_text_p.mode = mode; ub_text_p.failed = 0; ub_text_p.fail_code = UB_TEXT_FAIL_NONE;
  why[0] = 0;
  if (ub_text_session_begin(path, attrs, level, why, sizeof why, &code)) {
   ub_text_p.failed = 1; ub_text_p.fail_code = code;
   ub_text_log("session failed (%d): %s", code, why);
   pthread_mutex_lock(&ub_text_ctl.lock);
   if (ub_text_ctl.gen == gen) ub_text_failed_locked(code, why);
   if (reopen) ub_text_choice_done_locked(ch_ticket, UB_TEXT_CHOICE_REFUSED, 0);   /* a step before the parse failed */
   ub_text_choice_publish_locked();
   pthread_mutex_unlock(&ub_text_ctl.lock);
   return -1;
  }
  ub_text_p.next_ticket = 0;
  pthread_mutex_lock(&ub_text_ctl.lock);
  ub_text_choice_publish_locked();
  pthread_mutex_unlock(&ub_text_ctl.lock);
  ch_ticket = 0;
  ub_text_p.active = 1;
  ub_text_warm_arm();
  ub_text_p.epoch = epoch - 1;       /* the plan starts below */
  ub_text_p.style_gen = style_gen;
  ub_text_p.plan.prep_us = 0;
  ub_text_p.plan.commit_us = 80000u;
  ub_text_p.plan.handoff_us = 0;     /* the copy into the slot is part of the preparation here */
  pthread_mutex_lock(&ub_text_ctl.lock);
  if (ub_text_ctl.gen == gen) { ub_text_ctl.state = UB_TEXT_STATE_READY; ub_text_ctl.ready_gen = gen; }
  /* the parse took its time (100-400 ms on the player): the plan starts from the clock after it, so a
   * cue that ended meanwhile is past, not prepared and dropped */
  ub_text_clk_locked(); now_sub = ub_text_now_locked(ub_pgs_ms(), &playing);
  pthread_mutex_unlock(&ub_text_ctl.lock);
 }
 if (ub_text_p.failed || !ub_text_p.active) return -1;
 ub_text_line_serve(now_ms);
 if (ch_ticket) {                    /* the viewer's choice for this file: read again that way */
  int rc2 = ub_text_parse(path, attrs[1], ch_enc, ch_ticket, why, sizeof why, &code);
  if (rc2) ub_text_log("re-read in encoding %u %s: %s; the old text stays", ch_enc, rc2 == -2 ? "dropped" : "failed", why);
  else ub_text_cover(path);                                 /* the new reading's characters */
  pthread_mutex_lock(&ub_text_ctl.lock);
  ub_text_choice_publish_locked();
  pthread_mutex_unlock(&ub_text_ctl.lock);
 } else if (attrs[1] != ub_text_p.charcode) {   /* a charcode change: the file again, in the reading in force */
  if (ub_text_parse(path, attrs[1], ub_text_p.forced, 0, why, sizeof why, &code)) ub_text_log("re-parse failed: %s; the old text stays", why);
  else ub_text_cover(path);
 }
 if (ub_text_p.style_gen != style_gen) {
  uint64_t r0 = ub_text_us();
  ub_text_look_adopt();                                     /* a new saved look (the room, GREEN) */
  (void)ub_text_fonts_add();                                /* a bundled font that arrived */
  if (!ub_text_resolve(attrs, level)) {
   ub_ts_plan_style(&ub_text_p.plan, 0);
   ub_text_p.style_gen = style_gen;
   if (ub_text_p.epoch == epoch) ub_text_restyle(epoch, style_gen, now_sub, playing, sync_ms);
   ub_text_warm_arm();   /* the new style's glyphs: the typical set, then the file */
   ub_text_log("style %u: resolved and restyled in %llu us", style_gen, (unsigned long long)(ub_text_us() - r0));
  } else ub_text_p.style_gen = style_gen;   /* the old style stays */
 }
 ub_text_preview_render(now_sub);             /* the room's picture first: the viewer waits for it */
 if (now_sub < 0) return -1;                  /* no clock yet: nothing to plan from */
 if (ub_text_p.epoch != epoch) {
  ub_ts_plan_reset(&ub_text_p.plan, epoch, now_sub, 0);
  ub_text_p.epoch = epoch;
 }
 for (unsigned guard = 0; guard < UB_TS_SLOTS * 2; guard++) {
  int64_t at, due_us, end = UB_TS_FOREVER;
  int current, d;
  struct ub_st_frame_key key;
  memset(&key, 0, sizeof key); key.size = sizeof key;
  if (ub_text_p.plan.chain != UB_TS_FOREVER && ub_text_lib.api->subs_at(ub_text_p.subs, ub_text_p.plan.chain, &key, &end)) break;
  if (ub_text_p.plan.chain != UB_TS_FOREVER && end != UB_TS_FOREVER && end <= now_sub) { ub_text_p.plan.chain = end; continue; }   /* past */
  current = ub_text_p.plan.chain <= now_sub;
  pthread_mutex_lock(&ub_text_ctl.lock);
  ub_text_clk_locked();
  due_us = ub_clk_due_ms(&ub_text_ctl.clock, (ub_text_p.plan.chain == UB_TS_FOREVER ? 0 : ub_text_p.plan.chain) - ub_sync_ticks90(sync_ms)) * 1000;
  pthread_mutex_unlock(&ub_text_ctl.lock);
  {
   int free_slot = 0;
   for (unsigned k = 0; k < UB_TS_SLOTS; k++) if (ub_ts_state(&ub_text_q.slot[k]) == UB_TS_FREE) free_slot = 1;
   d = ub_ts_decide(&ub_text_p.plan, now_us, due_us, playing, current, ub_ts_ahead(&ub_text_q), free_slot, &at);
  }
  if (d == UB_TS_PREPARE) {
   int64_t next_end = UB_TS_FOREVER;
   int rc = ub_text_prepare_link(current ? now_sub : ub_text_p.plan.chain, ub_text_p.plan.chain, epoch, style_gen, 0, 0, playing, &next_end);
   if (rc == UB_TEXT_NO_SLOT) break;
   if (rc == UB_TEXT_EPOCH_GONE) { timeout = 0; break; }   /* plan again from the new epoch */
   if (rc < 0) { ub_text_p.plan.chain = end; continue; }   /* skip a link the engine refuses */
   ub_text_p.plan.chain = next_end;
   now_us = (int64_t)ub_text_us();
   continue;
  }
  if (d == UB_TS_WAIT) {
   int64_t w = (at - now_us) >> 10;
   timeout = w <= 0 ? 1 : w > 1000 ? 1000 : (int)w;
  }
  /* idle until then: warm glyphs in slices that end before the next start,
   * the typical set first (a catch-up after a seek then finds most glyphs) */
  if (ub_text_p.warm_set && ub_text_p.style && ub_text_p.charset) {
   uint32_t budget = ub_ts_warm_budget(now_us, d == UB_TS_WAIT ? at : -1);
   if (budget) {
    int rc = ub_text_lib.api->warm_glyphs(ub_text_lib.e, ub_text_p.style, ub_text_p.charset, budget);
    ub_text_p.warm_set = rc == 1;
    if (!rc) ub_text_p.warm_sets++;   /* done (or the cache 90 % full: as warm as it gets) */
    else if (rc != 1) ub_text_log("glyph warm-up of the typical set failed (%d)", rc);
    timeout = 0;
   }
  } else if (ub_text_p.warm_more && ub_text_p.style) {
   uint32_t budget = ub_ts_warm_budget(now_us, d == UB_TS_WAIT ? at : -1);
   if (budget) {
    ub_text_p.warm_more = ub_text_lib.api->warm_glyphs(ub_text_lib.e, ub_text_p.style, ub_text_p.subs, budget) == 1;
    if (ub_text_p.warm_more) timeout = 0;
   }
  }
  break;
 }
 return timeout;
}
static void *ub_text_producer(void *unused) {
 (void)unused;
 for (;;) {
  uint32_t seen = ub_precision_wake_generation(&ub_text_wake_prod);
  int timeout = ub_text_produce(), fd = ub_precision_wake_fd(&ub_text_wake_prod);
  struct pollfd p;
  if (!timeout) continue;
  if (ub_precision_wake_generation(&ub_text_wake_prod) != seen) { ub_precision_wake_drain(&ub_text_wake_prod); continue; }
  if (fd >= 0) { p.fd = fd; p.events = POLLIN; p.revents = 0; (void)poll(&p, 1, timeout); ub_precision_wake_drain(&ub_text_wake_prod); }
  else usleep(20000);
 }
 return 0;
}


/* ------------------------------------------------- the engine's environment */
/* One decimal integer at *c (spaces before it skipped, an optional sign),
 * *c moved past it; 0 when there is none or it does not end at a space, a
 * newline or the end. strtol/sscanf would bind glibc 2.38's __isoc23_* names
 * through the build's headers, which the player's glibc 2.20 lacks. */

/* A live GREEN edit (controller.c, the native brightness transaction): pct for
 * the output's profile while it lasts, -1 when it ends without a save (a
 * cancel). A save ends it through the look itself: engage's style owner writes
 * the percent into the look (style_brightness.h), whose new generation, handed
 * by the controller, replaces the edit (ub_text_style). */
static void ub_text_green(int pct) {
 int changed;
 pthread_mutex_lock(&ub_text_ctl.lock);
 changed = ub_text_ctl.bright != pct;
 /* the scope is the output's profile at the edit's first preview, kept for its
  * whole life and handed to the helper with the COMMIT */
 if (pct >= 0 && ub_text_ctl.bright < 0) ub_text_ctl.green_scope = (int)ub_text_green_scope(ub_text_ctl.out_profile);
 if (changed) { ub_text_ctl.bright = pct; ub_text_ctl.style_gen++; }
 if (pct < 0) ub_text_ctl.green_committed = 0;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 if (changed) ub_text_kick();
}
/* The edit was committed (controller.c, the COMMIT notice): its scope (UB_ST_SCOPE_*)
 * for the helper's look write; -1 when no TEXT edit is live. The edit stays shown
 * until a saved look's new generation carries it. */
static int ub_text_green_commit(void) {
 int scope = -1;
 pthread_mutex_lock(&ub_text_ctl.lock);
 if (ub_text_ctl.want && ub_text_ctl.bright >= 0) { ub_text_ctl.green_committed = 1; scope = ub_text_ctl.green_scope; }
 pthread_mutex_unlock(&ub_text_ctl.lock);
 return scope;
}
#define UB_TEXT_ENV_MS 1000u
/* One pass of the environment step, once a second on the controller (controller.c's worker; tests call it
 * directly): the HDMI output's profile as the host's observer last read it (MOC HdrInfo on the observer's own
 * thread, hosts/bdplay/output_observer.h: never here), a bundled font that arrived, and the room's view of this
 * engine (out: the controller publishes it as ROOM_ENGINE when it changed): the output's profile, what the film
 * shows, whether TEXT draws the room's previews, the STYLE pair it installed. The saved look comes from the
 * controller (ub_text_style), not from here. */
static void ub_text_env_step(struct ub_text_room_facts *out) {
 int o, pgs = 0, text, canvas, restyle = 0;
 /* the profile: the observer's last HdrInfo answer (unknown while it has none); a snapshot that could not
  * be read this time keeps the profile in force */
 {
  struct ub_output_snap os;
  if (ub_pgs_pf && ub_pgs_pf->output && !ub_pgs_pf->output(&os)) o = os.hdr_valid ? (int)os.hdr_profile : -1;
  else { pthread_mutex_lock(&ub_text_ctl.lock); o = ub_text_ctl.out_profile; pthread_mutex_unlock(&ub_text_ctl.lock); }
 }
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 pgs = ub_pgs_ctl.want;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 pthread_mutex_lock(&ub_text_ctl.lock);
 /* a restyle only when the profile the style is resolved for changes (ub_text_resolve: unknown is drawn as SDR) */
 if (o != ub_text_ctl.out_profile) {
  if (ub_text_st_profile(o) != ub_text_st_profile(ub_text_ctl.out_profile)) { ub_text_ctl.style_gen++; restyle = 1; }
  ub_text_ctl.out_profile = o;
 }
 if (ub_text_fonts_arrived()) { ub_text_ctl.style_gen++; restyle = 1; }   /* a bundled font is there: register, draw again */
 text = ub_text_ctl.want;
 canvas = ub_text_ctl.want && ub_text_ctl.mode == UB_TEXT_OWN && ub_text_ctl.state == UB_TEXT_STATE_READY;
 out->style_epoch = ub_text_ctl.look_epoch; out->style_generation = ub_text_ctl.look_generation;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 if (restyle) ub_text_kick();
 out->profile = (uint8_t)(o == UB_PROFILE_SDR ? UB_SUB_RP_SDR : o == UB_PROFILE_HDR ? UB_SUB_RP_HDR : o == UB_PROFILE_DV ? UB_SUB_RP_DV : UB_SUB_RP_UNKNOWN);
 out->subtitles = (uint8_t)(text ? UB_SUB_RS_TEXT : pgs ? UB_SUB_RS_PGS : UB_SUB_RS_OFF);
 out->canvas = (uint8_t)(canvas != 0);
}
/* The environment step is wanted once the helper's handoff asks for TEXT; called from the payload's first
 * hooks (no thread of its own: the controller runs the step, the observer reads MOC). */
static uint32_t ub_text_env_on;   /* atomic: 1 once the handoff named TEXT */
static void ub_text_env_start(void) {
 struct ub_text_handoff ho;
 if (__atomic_load_n(&ub_text_env_on, __ATOMIC_ACQUIRE) || !__atomic_load_n(&ub_text_pf, __ATOMIC_ACQUIRE) ||
     !__atomic_load_n(&ub_pgs_pf, __ATOMIC_ACQUIRE) || !ub_text_handoff_read(&ho)) return;   /* bootstrap may run before the bind */
 __atomic_store_n(&ub_text_env_on, 1, __ATOMIC_RELEASE);
}

/* --------------------------------------------------------- the room's preview */
/* While the Subtitle Configurator is open (its ROOM_PREVIEW on bdplay.sock, which the controller read and handed
 * here: ub_text_room), this engine draws the room's picture on the canvas it owns (TEXT
 * own: UCDD 0x333 through DAVEX): the plate, the frame's black bars, then the subtitle in the look the room shows,
 * laid out on the whole screen as in playback; the picture drawn is recorded for the controller, which publishes
 * ROOM_SHOWN. The presenter reads the request and draws; the producer, the engine's only caller, renders the
 * subtitle into a preview buffer. When the preview ends (ROOM_STOP, the room's session gone) the canvas is cleared
 * and the film's cue comes back. */
static const char *const ub_text_samples[][2] = {
 {"two", "It looks like we're on our own, then.\nNobody comes back before sunrise."},
 {"one", "Nobody comes back before sunrise."},
 {"three", "\xe2\x80\x94 Hear that? Someone's on the stairs.\n\xe2\x80\x94 Only the wind. Go to sleep,\nwe have a long road tomorrow."},
 {"italic", "<i>Far away, beyond the hills and forests,\nthere lived a little, stubborn witch.</i>"},
};
enum { UB_PV_FILM, UB_PV_NIGHT, UB_PV_SNOW, UB_PV_FOREST, UB_PV_BLACK, UB_PV_GREY, UB_PV_WHITE, UB_PV_RED, UB_PV_YELLOW, UB_PV_BLUE, UB_PV_TEST, UB_PV_PLATES };
_Static_assert(UB_PV_PLATES == UB_SUB_ROOM_PLATES, "the plates ROOM_PREVIEW names: TEXT draws each");
static const char *const ub_text_plates[UB_PV_PLATES] = {"film", "night", "snow", "forest", "black", "grey", "white", "red", "yellow", "blue", "test"};
/* The picture a request names: the controller's request number (bound when it admitted the ROOM_PREVIEW, never
 * repeated in this process, so neither a reused session number nor a restarted room's seq can name an older
 * picture), and for the film's own cue the film's epoch (a seek makes it another picture). owner and seq: the
 * bdplay.sock session and its preview seq, carried for ROOM_SHOWN, not part of the identity. */
struct ub_pv_key { uint32_t req, epoch, fonts, owner, seq; };   /* fonts: the bundled ones registered */
static int ub_pv_same(const struct ub_pv_key *a, const struct ub_pv_key *b) {
 return a->req == b->req && a->epoch == b->epoch && a->fonts == b->fonts;
}
/* Three buffers, each FREE, WRITING (the producer's), READY or READING (the
 * presenter's), changed only under the lock: the producer writes only a slot
 * it marked WRITING, the presenter reads only one it marked READING, so
 * neither ever touches a buffer the other uses. At most one is
 * READY (the newest finished picture of the request), one READING, one
 * WRITING. */
#define UB_PV_SLOTS 3
enum { UB_PV_S_FREE = 0, UB_PV_S_WRITING, UB_PV_S_READY, UB_PV_S_READING };
struct ub_pv_slot {
 int state;
 struct ub_pv_key key;
 uint8_t *pix;
 uint32_t stride, cap, prep_us;
 struct ub_rect box, rect[UB_MAX_RECTS];
 unsigned rn;
 int plate, frame;
};
static struct {
 pthread_mutex_t lock;
 /* presenter -> producer: the picture to render (have 0: none); its look is the request's (ub_text_room_in) */
 int have;
 struct ub_pv_key want;
 uint32_t profile;                /* UB_ST_PROFILE_* */
 int fp, pos, film, sample, plate, frame;
 struct ub_pv_slot slot[UB_PV_SLOTS];
} ub_text_pv = {.lock = PTHREAD_MUTEX_INITIALIZER};
/* The room's request as the controller admitted it (ub_text_room_take, the controller's thread), level-triggered: the
 * presenter reads it at every prepare, the producer copies its look when it renders; and the last picture drawn, for
 * the controller's ROOM_SHOWN (the presenter writes it, the controller reads it after TEXT's post). Its own lock, a
 * leaf never nested with ub_text_pv.lock or the control lock. */
static struct {
 pthread_mutex_t lock;
 int live;
 uint32_t req, owner, seq;
 int profile, plate, frame, sample, fp, pos;
 uint32_t n;
 char look[UB_ENGINES_LOOK_MAX];
 uint32_t shown_count, shown_req, shown_owner, shown_seq, shown_us;
} ub_text_room_in = {.lock = PTHREAD_MUTEX_INITIALIZER};

/* The room closed or a TEXT session changed: no request, no finished picture
 * (a WRITING slot is the producer's and ends as FREE when it sees no request). */
static void ub_text_preview_forget(void) {
 unsigned i;
 pthread_mutex_lock(&ub_text_pv.lock);
 ub_text_pv.have = 0;
 for (i = 0; i < UB_PV_SLOTS; i++) if (ub_text_pv.slot[i].state == UB_PV_S_READY) ub_text_pv.slot[i].state = UB_PV_S_FREE;
 pthread_mutex_unlock(&ub_text_pv.lock);
}
/* The producer's part: render the requested picture's subtitle (once per
 * request), on the whole screen, into a slot it marked WRITING. */
static void ub_text_preview_render(int64_t now_sub) {
 const struct ub_subtext_api *A = ub_text_lib.api;
 static char text[UB_ENGINES_LOOK_MAX];
 struct ub_st_native_attrs na;
 struct ub_st_style *s = 0;
 struct ub_st_layout *l = 0;
 struct ub_st_rect reg[UB_ST_MAX_REGIONS], box, out[UB_ST_MAX_REGIONS];
 struct ub_pv_slot *sl;
 struct ub_pv_key key;
 uint32_t n, profile, nreg = 0, nout = 0, k;
 int fp, pos, film, sample, slot = -1, rc, level, plate, frame, ok = 0;
 int32_t attrs[5];
 uint64_t t0 = ub_text_us();
 unsigned i;
 if (!A || !ub_text_lib.e) return;
 pthread_mutex_lock(&ub_text_pv.lock);
 if (!ub_text_pv.have) { pthread_mutex_unlock(&ub_text_pv.lock); return; }
 for (i = 0; i < UB_PV_SLOTS; i++)   /* done (READY/READING) or under way for this request: nothing to do */
  if (ub_text_pv.slot[i].state != UB_PV_S_FREE && ub_pv_same(&ub_text_pv.slot[i].key, &ub_text_pv.want)) { pthread_mutex_unlock(&ub_text_pv.lock); return; }
 for (i = 0; i < UB_PV_SLOTS && slot < 0; i++) if (ub_text_pv.slot[i].state == UB_PV_S_FREE) slot = (int)i;
 if (slot < 0) { pthread_mutex_unlock(&ub_text_pv.lock); return; }
 sl = &ub_text_pv.slot[slot];
 sl->state = UB_PV_S_WRITING;
 key = ub_text_pv.want;
 profile = ub_text_pv.profile; fp = ub_text_pv.fp; pos = ub_text_pv.pos; film = ub_text_pv.film; sample = ub_text_pv.sample;
 plate = ub_text_pv.plate; frame = ub_text_pv.frame;
 pthread_mutex_unlock(&ub_text_pv.lock);
 /* the request's look, while it is still the room's request (a newer one or the room's end: nothing to draw) */
 pthread_mutex_lock(&ub_text_room_in.lock);
 n = ub_text_room_in.live && ub_text_room_in.req == key.req ? ub_text_room_in.n : 0xffffffffu;
 if (n != 0xffffffffu) memcpy(text, ub_text_room_in.look, n);
 pthread_mutex_unlock(&ub_text_room_in.lock);
 if (n == 0xffffffffu) {
  pthread_mutex_lock(&ub_text_pv.lock); sl->state = UB_PV_S_FREE; pthread_mutex_unlock(&ub_text_pv.lock);
  return;
 }
 pthread_mutex_lock(&ub_text_ctl.lock);
 memcpy(attrs, ub_text_ctl.attrs, sizeof attrs);
 level = ub_text_ctl.level;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 ub_text_native_attrs(&na, attrs, level);
 if (fp >= 90 && fp <= 150) na.font_percent = fp;
 if (pos >= -32 && pos <= 32) na.position = pos;
 memset(&box, 0, sizeof box);
 if ((rc = ub_text_style_from(text, n, profile, UB_ST_SCOPE_BASE, -1, &na, &s))) { ub_text_log("preview %u: style %d", key.seq, rc); goto publish; }
 rc = UB_ST_EINVAL;
 if (film && ub_text_p.subs && now_sub >= 0) {   /* "film": the film's own cue now, else two lines */
  struct ub_st_frame_key fk;
  memset(&fk, 0, sizeof fk); fk.size = sizeof fk;
  if (!A->subs_at(ub_text_p.subs, now_sub, &fk, 0) && fk.n) rc = A->frame_layout(ub_text_lib.e, s, ub_text_p.subs, &fk, &l);
 }
 if (rc) rc = A->text_layout(ub_text_lib.e, s, ub_text_samples[sample][1], &l);
 A->style_free(s);
 if (rc) { ub_text_log("preview %u: layout %d", key.seq, rc); goto publish; }
 if (!A->layout_regions(l, reg, UB_ST_MAX_REGIONS, &nreg) && nreg) {
  box = reg[0];
  for (k = 1; k < nreg; k++) {
   int32_t x1 = box.x + box.w > reg[k].x + reg[k].w ? box.x + box.w : reg[k].x + reg[k].w;
   int32_t y1 = box.y + box.h > reg[k].y + reg[k].h ? box.y + box.h : reg[k].y + reg[k].h;
   if (reg[k].x < box.x) box.x = reg[k].x;
   if (reg[k].y < box.y) box.y = reg[k].y;
   box.w = x1 - box.x; box.h = y1 - box.y;
  }
  if (box.x < 0) { box.w += box.x; box.x = 0; }
  if (box.y < 0) { box.h += box.y; box.y = 0; }
  if (box.x + box.w > (int32_t)UB_CANVAS_W) box.w = (int32_t)UB_CANVAS_W - box.x;
  if (box.y + box.h > (int32_t)UB_CANVAS_H) box.h = (int32_t)UB_CANVAS_H - box.y;
 } else nreg = 0;
 ok = 1;
 if (box.w > 0 && box.h > 0) {
  uint32_t stride = (uint32_t)box.w * 4u, need = stride * (uint32_t)box.h;
  struct ub_st_surface surf;
  struct ub_st_render_opts ro = {sizeof ro, box.x, box.y, UB_ST_RENDER_CLEAR};
  if (sl->cap < need) {                 /* WRITING: only this thread touches it */
   free(sl->pix);
   sl->cap = 0;
   if (!(sl->pix = malloc(need))) ok = 0; else sl->cap = need;
  }
  if (ok) {
   surf.size = sizeof surf; surf.pixels = sl->pix; surf.stride = (int32_t)stride; surf.width = box.w; surf.height = box.h; surf.format = UB_ST_FORMAT_ARGB32;
   if (A->frame_render(ub_text_lib.e, l, &surf, &ro, out, UB_ST_MAX_REGIONS, &nout)) ok = 0;
   sl->stride = stride;
  }
 } else nreg = 0;
 A->layout_free(l);
publish:
 pthread_mutex_lock(&ub_text_pv.lock);
 sl->key = key; sl->plate = plate; sl->frame = frame;
 sl->box = (struct ub_rect){(uint16_t)box.x, (uint16_t)box.y, (uint16_t)box.w, (uint16_t)box.h};
 sl->rn = 0;
 for (k = 0; ok && k < nreg && sl->rn < UB_MAX_RECTS; k++) {
  int32_t x0 = reg[k].x < box.x ? box.x : reg[k].x, y0 = reg[k].y < box.y ? box.y : reg[k].y;
  int32_t x1 = reg[k].x + reg[k].w, y1 = reg[k].y + reg[k].h;
  if (x1 > box.x + box.w) x1 = box.x + box.w;
  if (y1 > box.y + box.h) y1 = box.y + box.h;
  if (x1 > x0 && y1 > y0) sl->rect[sl->rn++] = (struct ub_rect){(uint16_t)x0, (uint16_t)y0, (uint16_t)(x1 - x0), (uint16_t)(y1 - y0)};
 }
 sl->prep_us = (uint32_t)(ub_text_us() - t0);
 if (ub_text_pv.have && ub_pv_same(&key, &ub_text_pv.want)) {
  /* the newest picture of the request: any older finished one goes. A failed
   * render still answers (the plate without a subtitle), so the room never waits. */
  for (i = 0; i < UB_PV_SLOTS; i++) if ((int)i != slot && ub_text_pv.slot[i].state == UB_PV_S_READY) ub_text_pv.slot[i].state = UB_PV_S_FREE;
  sl->state = UB_PV_S_READY;
 } else sl->state = UB_PV_S_FREE;         /* superseded meanwhile: discarded */
 pthread_mutex_unlock(&ub_text_pv.lock);
 ub_text_wake_presenter();
}
/* A plate's colour at (x, y), opaque ARGB. The photographs the room names
 * (night, snow, forest) are not in the player: they are drawn as their mood
 * (gradients, a few lights). Never read back from the screen. */
static uint32_t ub_text_mix(uint32_t a, uint32_t b, uint32_t t256) {   /* a..b at t/256 */
 uint32_t r = (((a >> 16) & 255u) * (256u - t256) + ((b >> 16) & 255u) * t256) >> 8;
 uint32_t g = (((a >> 8) & 255u) * (256u - t256) + ((b >> 8) & 255u) * t256) >> 8;
 uint32_t bl = ((a & 255u) * (256u - t256) + (b & 255u) * t256) >> 8;
 return 0xff000000u | r << 16 | g << 8 | bl;
}
static uint32_t ub_text_plate_px(int plate, uint32_t x, uint32_t y) {
 uint32_t ty = (y * 243u) >> 10;              /* y * 256 / 1080 */
 switch (plate) {
 case UB_PV_NIGHT: {
  uint32_t h = (x >> 5) * 2654435761u ^ (y >> 5) * 2246822519u;
  if ((h >> 27) == 0 && ((x & 31u) - 14u) < 4u && ((y & 31u) - 14u) < 4u && y > 300) return 0xffffd27au;   /* windows */
  return ub_text_mix(0xff0b1430u, 0xff02040au, ty);
 }
 case UB_PV_SNOW: return ub_text_mix(0xffdde3eau, 0xfff7f9fbu, ty);
 case UB_PV_FOREST: return ub_text_mix(0xff2b4a26u, 0xff0e1f0du, ty) - (((x >> 4) & 1u) ? 0x00030503u : 0);
 case UB_PV_BLACK: return 0xff000000u;
 case UB_PV_GREY: return 0xff808080u;
 case UB_PV_WHITE: return 0xffffffffu;
 case UB_PV_RED: return 0xffc81e1eu;
 case UB_PV_YELLOW: return 0xfff0d23cu;
 case UB_PV_BLUE: return 0xff2850b4u;
 case UB_PV_TEST: {
  static const uint32_t bars[7] = {0xffc0c0c0u, 0xffc0c000u, 0xff00c0c0u, 0xff00c000u, 0xffc000c0u, 0xffc00000u, 0xff0000c0u};
  if (y < 720) return bars[(x * 15u) >> 12 > 6 ? 6 : (x * 15u) >> 12];   /* x * 7 / 1920 */
  { uint32_t g = (x * 136u) >> 10; return 0xff000000u | g << 16 | g << 8 | g; }   /* x * 255 / 1920 */
 }
 default: return 0;
 }
}
/* The frame's bars (black over the plate only): rows top/bottom or columns left/right; frames 16:9, 1.85:1,
 * 2.39:1, 4:3 (subtitle_ops.h UB_SUB_ROOM_FRAMES) */
static void ub_text_frame_bars(int frame, uint32_t *rows, uint32_t *cols) {
 *rows = frame == 1 ? 21u : frame == 2 ? 138u : 0u;
 *cols = frame == 3 ? 240u : 0u;
}
static struct {
 int active;
 struct ub_pv_key shown;          /* the last picture drawn (req 0: none) */
} ub_text_room;
/* The controller's request (its thread): r 0 ends the room (ROOM_STOP, the room's session
 * gone). The presenter is woken; it takes the request at its next prepare. */
static void ub_text_room_take(const struct ub_text_room_req *r) {
 uint32_t n = r && r->look ? r->look_n : 0;
 if (r && n > sizeof ub_text_room_in.look) { ub_text_log("preview %u: its look is %u bytes: not drawn", r->seq, n); r = 0; }
 pthread_mutex_lock(&ub_text_room_in.lock);
 if (!r) ub_text_room_in.live = 0;
 else {
  ub_text_room_in.live = 1; ub_text_room_in.req = r->req; ub_text_room_in.owner = r->owner; ub_text_room_in.seq = r->seq;
  ub_text_room_in.profile = r->profile == UB_SUB_RP_HDR ? UB_ST_PROFILE_HDR : r->profile == UB_SUB_RP_DV ? UB_ST_PROFILE_DV : UB_ST_PROFILE_SDR;
  ub_text_room_in.plate = r->plate < UB_PV_PLATES ? r->plate : UB_PV_FILM;
  ub_text_room_in.frame = r->frame < UB_SUB_ROOM_FRAMES ? r->frame : 0;
  ub_text_room_in.sample = r->sample < UB_SUB_ROOM_SAMPLES ? r->sample : 0;
  ub_text_room_in.fp = r->font_percent; ub_text_room_in.pos = r->position;
  if (n) memcpy(ub_text_room_in.look, r->look, n);
  ub_text_room_in.n = n;
 }
 pthread_mutex_unlock(&ub_text_room_in.lock);
 ub_text_wake_presenter();
}
/* The last picture drawn, for the controller's ROOM_SHOWN: its count moves with every one */
static void ub_text_room_shown(struct ub_text_room_shown *out) {
 pthread_mutex_lock(&ub_text_room_in.lock);
 out->count = ub_text_room_in.shown_count; out->req = ub_text_room_in.shown_req; out->owner = ub_text_room_in.shown_owner;
 out->seq = ub_text_room_in.shown_seq; out->render_us = ub_text_room_in.shown_us;
 pthread_mutex_unlock(&ub_text_room_in.lock);
}
/* The room's request when it is live (presenter thread): a new picture is handed to the producer. 1 while live. */
static int ub_text_preview_poll(uint64_t now_ms, uint32_t epoch) {
 struct ub_pv_key key;
 int profile, plate, frame, sample, fp, pos;
 (void)now_ms;
 pthread_mutex_lock(&ub_text_room_in.lock);
 if (!ub_text_room_in.live) { pthread_mutex_unlock(&ub_text_room_in.lock); return 0; }
 key.req = ub_text_room_in.req; key.owner = ub_text_room_in.owner; key.seq = ub_text_room_in.seq;
 profile = ub_text_room_in.profile; plate = ub_text_room_in.plate; frame = ub_text_room_in.frame; sample = ub_text_room_in.sample;
 fp = ub_text_room_in.fp; pos = ub_text_room_in.pos;
 pthread_mutex_unlock(&ub_text_room_in.lock);
 key.epoch = sample == UB_SUB_ROOM_SAMPLE_FILM ? epoch : 0;    /* the film's cue: another picture after a seek */
 key.fonts = __atomic_load_n(&ub_text_fonts_have, __ATOMIC_ACQUIRE);   /* a font that arrived: drawn again */
 pthread_mutex_lock(&ub_text_pv.lock);
 if (!ub_text_pv.have || !ub_pv_same(&key, &ub_text_pv.want)) {
  ub_text_pv.have = 1; ub_text_pv.want = key;
  ub_text_pv.profile = (uint32_t)profile; ub_text_pv.fp = fp; ub_text_pv.pos = pos;
  ub_text_pv.film = sample == UB_SUB_ROOM_SAMPLE_FILM; ub_text_pv.sample = sample == UB_SUB_ROOM_SAMPLE_FILM ? 0 : sample;
  ub_text_pv.plate = plate; ub_text_pv.frame = frame;
  pthread_mutex_unlock(&ub_text_pv.lock);
  ub_precision_wake_signal(&ub_text_wake_prod);
 } else pthread_mutex_unlock(&ub_text_pv.lock);
 return 1;
}

/* ------------------------------------------ the presenter side: what TEXT keeps of it (text_source.h) */
/* This thread's minor page faults so far (getrusage RUSAGE_THREAD by number:
 * no libc wrapper, so no time64 name on the ARM build; the kernel's struct is
 * longs on both ABIs, ru_minflt the ninth). 0 when unavailable. */
static unsigned long ub_text_minflt(void) {
 long ru[18];
 memset(ru, 0, sizeof ru);
 return syscall(SYS_getrusage, 1 /* RUSAGE_THREAD */, ru) ? 0ul : (unsigned long)ru[8];
}

static uint32_t ub_text_rss_kb(void) {
 char buf[64];
 int fd = open("/proc/self/statm", O_RDONLY | O_CLOEXEC);
 ssize_t n;
 uint32_t rss = 0;
 const char *c;
 if (fd < 0) return 0;
 n = read(fd, buf, sizeof buf - 1);
 close(fd);
 if (n <= 0) return 0;
 buf[n] = 0;
 for (c = buf; *c && *c != ' '; c++);   /* "size resident ..." in pages */
 if (*c != ' ') return 0;
 for (c++; *c >= '0' && *c <= '9'; c++) rss = rss * 10u + (uint32_t)(*c - '0');
 return rss * 4u;
}
/* The summary line from the same counters (own: a retired session's, else the published ones). */
static void ub_text_summary(const char *why, const struct ub_text_stats *own) {
 struct ub_text_stats k;
 uint32_t heap, peak, cache;
 pthread_mutex_lock(&ub_text_ctl.lock);
 heap = ub_text_ctl.heap_used; peak = ub_text_ctl.heap_peak; cache = ub_text_ctl.cache_used;
 k = own ? *own : ub_text_ctl.stats;
 pthread_mutex_unlock(&ub_text_ctl.lock);
 ub_text_log("summary (%s): %u commits, %u clears (%u more merged into the next cue), %u late, %u dropped, %u discarded, %u superseded, %u stale, %u over the 3 ms budget, %u with page faults; "
             "render at display p50 %u us p95 %u us max %u us; prepare p50 %u us max %u us; cold max %u us; shown-due %d..%d ms; "
             "heap %u (peak %u), cache %u, VmRSS %u kB",
             why, k.commits, k.clears, k.merged, k.late, k.dropped + __atomic_load_n(&ub_text_dropped_late, __ATOMIC_RELAXED),
             k.discarded, k.superseded, k.stale, k.over_budget, k.fault_shows,
             k.display_p50, k.display_p95, k.display_max, k.prepare_p50, k.prepare_max, k.cold_max, k.due_min, k.due_max,
             heap, peak, cache, ub_text_rss_kb());
}
/* Slot i's pixels into the surface over its regions (presenter side: a READY or SHOWN slot). */
static void ub_text_slot_copy(int i, const struct ub_surface *surf) {
 const struct ub_ts_slot *s = &ub_text_q.slot[i];
 unsigned k;
 for (k = 0; k < s->n; k++) {
  const struct ub_rect *r = &s->rect[k];
  const struct ub_rect *box = &ub_text_box[i];
  uint32_t y;
  for (y = 0; y < r->h; y++)
   memcpy(surf->pixels + (size_t)(r->y + y) * surf->stride + (size_t)r->x * 4u,
          ub_text_pixels[i] + (size_t)(r->y - box->y + y) * ub_text_stride[i] + (size_t)(r->x - box->x) * 4u, (size_t)r->w * 4u);
 }
}
/* Asks for a new epoch (a fresh plan from the present) unless one came
 * meanwhile. */
static void ub_text_replan(uint32_t epoch, const char *why) {
 int done = 0;
 pthread_mutex_lock(&ub_text_ctl.lock);
 if (ub_text_ctl.epoch == epoch) { ub_text_ctl.epoch++; done = 1; }
 pthread_mutex_unlock(&ub_text_ctl.lock);
 if (done) { ub_text_log("replan: %s", why); ub_text_kick(); }
}
/* A preview picture into the surface: its plate and bars over the whole screen (the film plate: none),
 * the subtitle over them, its straight alpha blended with the plate's known colour (never read back).
 * Returns the rectangles that changed: the whole screen, or the subtitle's regions on the film plate. */
static unsigned ub_text_preview_paint(const struct ub_pv_slot *sl, const struct ub_surface *surf, struct ub_rect *out) {
 uint32_t rows, cols, y, x;
 unsigned i;
 int plate = sl->plate;
 ub_text_frame_bars(sl->frame, &rows, &cols);
 if (plate != UB_PV_FILM)
  for (y = 0; y < UB_CANVAS_H; y++) {
   uint32_t *row = (uint32_t *)(void *)(surf->pixels + (size_t)y * surf->stride), c = ub_text_plate_px(plate, 0, y);
   int bar_row = y < rows || y >= UB_CANVAS_H - rows, per_px = plate == UB_PV_NIGHT || plate == UB_PV_TEST || plate == UB_PV_FOREST;
   for (x = 0; x < UB_CANVAS_W; x++) row[x] = bar_row || x < cols || x >= UB_CANVAS_W - cols ? 0xff000000u : per_px ? ub_text_plate_px(plate, x, y) : c;
  }
 for (i = 0; i < sl->rn; i++)
  for (y = sl->rect[i].y; y < (uint32_t)sl->rect[i].y + sl->rect[i].h; y++) {
   const uint32_t *src = (const uint32_t *)(const void *)(sl->pix + (size_t)(y - sl->box.y) * sl->stride + (size_t)(sl->rect[i].x - sl->box.x) * 4u);
   uint32_t *dst = (uint32_t *)(void *)(surf->pixels + (size_t)y * surf->stride + (size_t)sl->rect[i].x * 4u);
   for (x = 0; x < sl->rect[i].w; x++) {
    uint32_t sp = src[x], a = sp >> 24, px = sl->rect[i].x + x, bg, o, c;
    if (plate == UB_PV_FILM || a == 255u) { dst[x] = sp; continue; }
    bg = y < rows || y >= UB_CANVAS_H - rows || px < cols || px >= UB_CANVAS_W - cols ? 0xff000000u : ub_text_plate_px(plate, px, y);
    o = 0xff000000u;
    for (c = 0; c < 24; c += 8) {   /* (s a + b (255 - a)) / 255, exact, without division */
     uint32_t v = ((sp >> c) & 255u) * a + ((bg >> c) & 255u) * (255u - a);
     o |= ((v + 1u + (v >> 8)) >> 8) << c;
    }
    dst[x] = o;
   }
  }
 if (plate != UB_PV_FILM) { out[0] = (struct ub_rect){0, 0, UB_CANVAS_W, UB_CANVAS_H}; return 1; }
 for (i = 0; i < sl->rn; i++) out[i] = sl->rect[i];
 return sl->rn;
}
/* A clear due at `from` (slot w, a clear link, or -1: nothing prepared there)
 * is not sent on its own when the next cue starts within the merge gap
 * after it (UB_TEXT_MERGE_*): returns that cue's start, else -1. Used for
 * the planned commit and for the catch-up once the clock is past `from`
 * but the next cue's wake has not come (a gap longer than the lead). The cap
 * counts from `from` (the shown cue's end), never from a later clear: a
 * presenter late past a missed cue does not hold the old one longer. */
static int64_t ub_text_merge_to(uint32_t epoch, int w, int64_t from, int64_t t) {
 int64_t b2;
 int nx;
 if (w >= 0 && ub_text_q.slot[w].n) return -1;
 b2 = ub_ts_next_boundary(&ub_text_q, epoch, w, t);
 if (b2 == UB_TS_FOREVER) return -1;
 nx = ub_ts_pick(&ub_text_q, epoch, b2);
 return nx >= 0 && ub_text_q.slot[nx].n && (b2 - from) * 1000 <= UB_TEXT_MERGE_US * 90 ? b2 : -1;
}
/* A .srt the TEXT source can read: it opens through libufs. */
static int ub_text_probe(const char *path) {
 struct ub_pgs_file f;
 uint8_t head[4];
 long n;
 memset(&f, 0, sizeof f);
 if (!ub_pgs_pf) return -1;
 if (ub_pgs_pf->ufs_init) ub_pgs_pf->ufs_init();
 if (ub_pgs_file_open(&f, path)) { ub_pgs_file_close(&f); return -2; }
 n = ub_pgs_file_read(&f, 0, head, sizeof head);
 ub_pgs_file_close(&f);
 return n < 0 ? -3 : 0;   /* a zero-byte file too: the worker makes it a valid file without subtitles */
}
#include "text_source.h"   /* the same rules as the source operations of the one presenter */
#endif
