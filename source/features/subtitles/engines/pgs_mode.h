/* PGS (.sup) mode of the apl_meda_bdplay payload (stage 1): the PGS source of the one presenter.
 *
 * While a .sup is selected the native ESL engine stays closed (its parser reads only text formats) and
 * this code prepares the subtitle pictures; the one presenter (hosts/bdplay/present/)
 * shows them:
 *  - the file is read through libufs, like the native SRT parser, with a 64 KB read cache per handle and
 *    no whole-file load;
 *  - a header-only index (libpgs scanner) is built incrementally by the PGS decode thread, which also
 *    decodes the display sets the presenter-side asks for (libpgs) into two LUT8 frame slots and handles
 *    seeks by restarting from the nearest epoch start / acquisition point (pgs_source.h);
 *  - the presenter-side operations (pgs_source.h) choose the set by stage 1's frozen rules and expand
 *    LUT8 to ARGB32 into the presenter's surface; the presenter alone calls X, DAVEX and UCDD 0x333.
 *
 * Threads: the decode thread owns the file, index and decoder; the index grows and is freed under
 * ub_pgs_ctl.lock, which the presenter-side operations take briefly to read it. Setters only store values
 * and wake the decode thread and the presenter. No libc division helpers (payload links -nostdlib).
 *
 * Memory per session (decode thread, freed at stop): canvas 2 025 KB, object arena 4 096 KB, segment
 * reader 64 KB, two 64 KB file caches, the index at 24 B per display set (at most UB_PGS_MAX_ENTRIES),
 * two frame slots of the composition's drawn area (typically < 200 KB). About 6.3 MB + index + slots.
 */
#ifndef UB_PGS_MODE_H
#define UB_PGS_MODE_H
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <unistd.h>
#include "lib/pgs/pgs.h"
#include "features/subtitles/model/sub_sync.h"
#include "features/subtitles/model/subtitle_ops.h"   /* enum ub_content */
#include "platform/os/precision_wake.h"
#include "platform/os/payload_time.h"
#include "platform/os/payload_thread.h"
#include "platform/log/log.h"   /* ub_log_channel: the engines' channels of the one RAM log */
#include "features/subtitles/model/sub_present.h"
#include "features/subtitles/engines/engines.h"   /* the platforms, struct sub_engine, the facade (engines.c) */
#include "features/subtitles/engines/clock_rec.h"   /* UB_CLOCK_REC: the clock recording (experiment clock_rec) */

#define UB_PGS_SCREEN_W UB_CANVAS_W
#define UB_PGS_SCREEN_H UB_CANVAS_H
#define UB_PGS_PITCH (UB_CANVAS_W * 4u)
#define UB_PGS_ARENA (4u << 20)
#define UB_PGS_CACHE 65536u
#define UB_PGS_SKIP_LIMIT (1u << 20)     /* forward gaps read through, not sought */
#define UB_PGS_MAX_ENTRIES 131072u
#define UB_PGS_SCAN_SLICE (512u << 10)   /* index bytes per worker step */
#define UB_PGS_EARLY_PTS (200u * 90u)    /* a set this close ahead of the clock is still current */
/* At most this far past the latest sample's stamp. Samples are stamped
 * mid-query in apl_bdv and reach this worker later (measured: up to 78 ms);
 * with 60 ms the media time stopped advancing before a planned wake on the
 * player and every commit waited for the next sample (measured: sets went out
 * ~35 ms before due whatever their plan). */
#define UB_PGS_EXTRAPOLATE_MS 250u
/* No sample arrived for this long: a stall, nothing is done early. Counted
 * from the arrival, not the stamp: one query can take ~80 ms. A pause is
 * flagged by the source, so this only bounds an unflagged stall. */
#define UB_PGS_STALE_MS 120u
#define UB_PGS_PREMAP_MS 1500u           /* map the window this long before a set with content */
#define UB_PGS_UNMAP_IDLE_MS 3000u       /* unmap when nothing is due for this long */
#define UB_PGS_PATH_BYTES 256u

/* Everything outside libc that PGS mode calls: struct ub_pgs_platform (engines.h). */
static const struct ub_pgs_platform *ub_pgs_pf;

/* ------------------------------------------------------------- utilities */
static uint32_t ub_pgs_udiv(uint32_t n, uint32_t d) {   /* d != 0; no __aeabi_uidiv */
 uint32_t q = 0, r = 0;
 int i;
 for (i = 31; i >= 0; i--) {
  r = (r << 1) | ((n >> i) & 1u);
  if (r >= d) { r -= d; q |= 1u << i; }
 }
 return q;
}
/* Monotonic ms (the precise clock's samples carry the same clock). A test
 * may replace it with a simulated clock. */
static uint64_t (*ub_pgs_now_hook)(void);
static void (*ub_pgs_sleep_hook)(unsigned ms);
static void (*ub_pgs_compose_hook)(void);   /* a test charges simulated compose time here */
static void ub_pgs_sleep_ms(unsigned ms) { if (ub_pgs_sleep_hook) ub_pgs_sleep_hook(ms); else if (ms) usleep(ms * 1000u); }
static uint64_t ub_pgs_ms(void) {
 uint64_t t = 0;
 if (ub_pgs_now_hook) return ub_pgs_now_hook();
 (void)ub_payload_now_ms(&t);
 return t;
}
static int ub_pgs_sup_name(const char *s) {
 size_t n = strnlen(s, UB_PGS_PATH_BYTES);
 return n > 4 && n < UB_PGS_PATH_BYTES && s[n - 4] == '.' && (s[n - 3] | 32) == 's' &&
        (s[n - 2] | 32) == 'u' && (s[n - 1] | 32) == 'p';
}

/* PGS's log: channel "pgs" of the one RAM log (platform/log/log.h). The legacy
 * formatter is kept byte for byte (monotonic ms, the body, at most 383 bytes with its newline), so a byte
 * demux of the channel gives back the legacy /tmp/ub820_pgs.log format (its log analysers read it);
 * the primitive gives every physical line its envelope and appends it with one write(), no lock. */
static void ub_pgs_log(const char *fmt, ...) {
 char line[384];
 int n;
 va_list ap;
 uint64_t now = ub_pgs_ms();
 n = snprintf(line, sizeof line, "%llu ", (unsigned long long)now);   /* monotonic ms */
 if (n < 0) return;
 va_start(ap, fmt);
 n += vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, ap);
 va_end(ap);
 if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
 line[n++] = '\n';
 (void)ub_log_channel("pgs", line, (size_t)n);
}

/* ------------------------------------------------------------------ file */
struct ub_pgs_file {
 char path[UB_PGS_PATH_BYTES];
 uint32_t handle;
 int open;
 int seek;              /* 0 untried, 1 a sought read was verified, -1 not used */
 int unverified;        /* a UFS_Seek positioned the handle; no header checked since */
 uint64_t pos;          /* file position of the handle */
 uint8_t *cache;
 uint64_t cache_off;
 uint32_t cache_len;
 uint64_t bytes, reopens, seeks;
};

static int ub_pgs_file_open(struct ub_pgs_file *f, const char *path) {
 const struct ub_pgs_platform *pf = ub_pgs_pf;
 if (!pf || !pf->ufs_open || !pf->ufs_read || !pf->ufs_close) return -1;
 if (!f->cache && !(f->cache = malloc(UB_PGS_CACHE))) return -1;
 if (f->path != path) snprintf(f->path, sizeof f->path, "%s", path);
 f->handle = 0;
 if (pf->ufs_open(f->path, 0, 0, &f->handle)) { f->open = 0; return -1; }
 f->open = 1;
 f->pos = 0;
 f->unverified = 0;
 f->cache_len = 0;
 return 0;
}
static void ub_pgs_file_close(struct ub_pgs_file *f) {
 if (f->open && ub_pgs_pf && ub_pgs_pf->ufs_close) ub_pgs_pf->ufs_close(f->handle);
 f->open = 0;
 free(f->cache);
 f->cache = 0;
 f->cache_len = 0;
}
/* Raw read at the handle's position into dst; returns bytes read, -1 error. */
static long ub_pgs_file_raw(struct ub_pgs_file *f, uint8_t *dst, uint32_t n) {
 uint64_t got = 0;
 if (ub_pgs_pf->ufs_read(f->handle, dst, n, &got) || got > n) return -1;
 f->pos += got;
 f->bytes += got;
 return (long)got;
}
/* Puts the handle at off: reads through short forward gaps, else UFS_Seek
 * (until a sought read fails verification), else reopen and read through. */
static int ub_pgs_file_position(struct ub_pgs_file *f, uint64_t off) {
 if (off == f->pos) return 0;
 if (off < f->pos || off - f->pos > UB_PGS_SKIP_LIMIT) {
  if (f->seek >= 0 && ub_pgs_pf->ufs_seek) {
   int64_t np = -1;
   int rc = ub_pgs_pf->ufs_seek(f->handle, (int64_t)off, 0, &np);
   f->seeks++;
   if (!rc && np == (int64_t)off) { f->pos = off; f->unverified = 1; return 0; }
   f->seek = -1;
   ub_pgs_log("ufs seek to %llu not usable (rc %d, pos %lld); reopening instead", (unsigned long long)off, rc, (long long)np);
  }
  if (f->open) ub_pgs_pf->ufs_close(f->handle);
  f->open = 0;
  f->unverified = 0;
  f->reopens++;
  if (ub_pgs_pf->ufs_open(f->path, 0, 0, &f->handle)) return -1;
  f->open = 1;
  f->pos = 0;
 }
 while (f->pos < off) {
  uint64_t left = off - f->pos;
  long r = ub_pgs_file_raw(f, f->cache, left > UB_PGS_CACHE ? UB_PGS_CACHE : (uint32_t)left);
  f->cache_len = 0;
  if (r < 0) return -1;
  if (!r) return 1;   /* the file ends before off: reading there gives nothing (end of file, not an error) */
 }
 return 0;
}
/* Copies up to n bytes from off; returns the count (short only at end of
 * file) or -1. Data is served from the cache when it holds it. */
static long ub_pgs_file_read(struct ub_pgs_file *f, uint64_t off, uint8_t *dst, uint32_t n) {
 uint32_t done = 0;
 if (!f->open) return -1;
 while (done < n) {
  uint64_t at = off + done;
  if (f->cache_len && at >= f->cache_off && at < f->cache_off + f->cache_len) {
   uint32_t k = (uint32_t)(f->cache_off + f->cache_len - at);
   if (k > n - done) k = n - done;
   memcpy(dst + done, f->cache + (at - f->cache_off), k);
   done += k;
   continue;
  }
  {
   int rc = ub_pgs_file_position(f, at);
   if (rc < 0) return -1;
   if (rc > 0) break;
  }
  {
   long r = ub_pgs_file_raw(f, f->cache, UB_PGS_CACHE);
   if (r < 0) return -1;
   f->cache_off = at;
   f->cache_len = (uint32_t)r;
   if (!r) break;
  }
 }
 return (long)done;
}

/* ---------------------------------------------------------------- pixels */
/* Canvas -> screen tables for nearest-neighbour scaling of SD/720p canvases (the PGS source's draw). */
struct ub_pgs_scale {
 uint16_t map_w, map_h;                 /* canvas size the tables were made for */
 uint16_t col[UB_PGS_SCREEN_W], row[UB_PGS_SCREEN_H];
};
static struct ub_rect ub_pgs_rect(struct pgs_rect r) { struct ub_rect o = {r.x, r.y, r.w, r.h}; return o; }
static void ub_pgs_scale_tables(struct ub_pgs_scale *s, uint16_t w, uint16_t h) {
 uint32_t i;
 if (s->map_w == w && s->map_h == h) return;
 for (i = 0; i < UB_PGS_SCREEN_W; i++) s->col[i] = (uint16_t)ub_pgs_udiv(i * w, UB_PGS_SCREEN_W);
 for (i = 0; i < UB_PGS_SCREEN_H; i++) s->row[i] = (uint16_t)ub_pgs_udiv(i * h, UB_PGS_SCREEN_H);
 s->map_w = w;
 s->map_h = h;
}
static struct pgs_rect ub_pgs_to_screen(uint16_t cw, uint16_t ch, struct pgs_rect r) {
 struct pgs_rect o;
 uint32_t x0, y0, x1, y1;
 if (cw == UB_PGS_SCREEN_W && ch == UB_PGS_SCREEN_H) return r;
 x0 = ub_pgs_udiv((uint32_t)r.x * UB_PGS_SCREEN_W, cw);
 y0 = ub_pgs_udiv((uint32_t)r.y * UB_PGS_SCREEN_H, ch);
 x1 = ub_pgs_udiv(((uint32_t)r.x + r.w) * UB_PGS_SCREEN_W + cw - 1, cw);
 y1 = ub_pgs_udiv(((uint32_t)r.y + r.h) * UB_PGS_SCREEN_H + ch - 1, ch);
 if (x1 > UB_PGS_SCREEN_W) x1 = UB_PGS_SCREEN_W;
 if (y1 > UB_PGS_SCREEN_H) y1 = UB_PGS_SCREEN_H;
 o.x = (uint16_t)x0; o.y = (uint16_t)y0; o.w = (uint16_t)(x1 - x0); o.h = (uint16_t)(y1 - y0);
 return o;
}
/* Straight-alpha ARGB with the text level applied to the colour, not the alpha (the canvas size picks
 * the matrix). */
static void ub_pgs_palette_argb(const struct pgs_ycbcra *pal, uint16_t width, uint16_t height, unsigned level, uint32_t argb[256]) {
 unsigned i;
 pgs_palette_to_argb32(pal, argb, pgs_matrix_for_size(width, height));
 if (level >= 255) return;
 for (i = 0; i < 256; i++) {
  uint32_t p = argb[i], k = level * 257u, r = (p >> 16) & 255u, g = (p >> 8) & 255u, b = p & 255u;
  r = (r * k + 32768u) >> 16; g = (g * k + 32768u) >> 16; b = (b * k + 32768u) >> 16;
  argb[i] = (p & 0xff000000u) | (r << 16) | (g << 8) | b;
 }
}
/* LUT8 pixels of a canvas (width x height): px holds canvas area `at` (row pitch `stride`); everything else
 * of the canvas is PGS_CLEAR_INDEX, as the decoder keeps it outside drawn areas. */
struct ub_pgs_lut8 { const uint8_t *px; uint32_t stride; struct pgs_rect at; uint16_t width, height; };
/* Screen rectangle r of the 1920x1080 ARGB32 surface from the canvas: 1:1, or nearest neighbour through the
 * tables. */
static void ub_pgs_expand_lut8(struct ub_pgs_scale *sc, uint8_t *buf, const struct ub_pgs_lut8 *l, const uint32_t *argb, struct pgs_rect r) {
 uint32_t x, y, ax0 = l->at.x, ax1 = (uint32_t)l->at.x + l->at.w, ay0 = l->at.y, ay1 = (uint32_t)l->at.y + l->at.h;
 uint32_t clear = argb[PGS_CLEAR_INDEX];
 int same = l->width == UB_PGS_SCREEN_W && l->height == UB_PGS_SCREEN_H;
 if (!same) ub_pgs_scale_tables(sc, l->width, l->height);
 for (y = r.y; y < (uint32_t)r.y + r.h && y < UB_PGS_SCREEN_H; y++) {
  uint32_t *dst = (uint32_t *)(void *)(buf + (size_t)y * UB_PGS_PITCH);
  uint32_t cy = same ? y : sc->row[y];
  const uint8_t *src;
  int in;
  if (cy >= l->height) continue;
  in = cy >= ay0 && cy < ay1;
  src = in ? l->px + (size_t)(cy - ay0) * l->stride : 0;
  if (same)
   for (x = r.x; x < (uint32_t)r.x + r.w && x < UB_PGS_SCREEN_W; x++) dst[x] = in && x >= ax0 && x < ax1 ? argb[src[x - ax0]] : clear;
  else
   for (x = r.x; x < (uint32_t)r.x + r.w && x < UB_PGS_SCREEN_W; x++) {
    uint32_t cx = sc->col[x];
    dst[x] = cx >= l->width ? 0 : in && cx >= ax0 && cx < ax1 ? argb[src[cx - ax0]] : clear;
   }
 }
}
static struct pgs_rect ub_pgs_union(struct pgs_rect a, struct pgs_rect b) {
 uint32_t x0, y0, x1, y1;
 if (!a.w || !a.h) return b;
 if (!b.w || !b.h) return a;
 x0 = a.x < b.x ? a.x : b.x; y0 = a.y < b.y ? a.y : b.y;
 x1 = (uint32_t)a.x + a.w > (uint32_t)b.x + b.w ? (uint32_t)a.x + a.w : (uint32_t)b.x + b.w;
 y1 = (uint32_t)a.y + a.h > (uint32_t)b.y + b.h ? (uint32_t)a.y + a.h : (uint32_t)b.y + b.h;
 a.x = (uint16_t)x0; a.y = (uint16_t)y0; a.w = (uint16_t)(x1 - x0); a.h = (uint16_t)(y1 - y0);
 return a;
}
/* --------------------------------------------------------------- control */
enum { UB_PGS_IDLE, UB_PGS_INDEXING, UB_PGS_READY, UB_PGS_FAILED };
static struct {
 pthread_mutex_t lock;
 uint32_t gen;            /* session generation; changes on start and stop */
 int want;
 char path[UB_PGS_PATH_BYTES];
 int level;
 int32_t sync_ms;                 /* D (sub_sync.h): subtitle PTS = media PTS + D */
 int clock_valid;
 uint64_t clock_ticks;    /* 45 kHz media time ... */
 uint64_t clock_stamp;    /* ... read at this monotonic ms */
 int clock_playing;       /* precise samples advancing at about real time */
 int clock_lane;          /* the latest sample came from the clock lane (not a whole-second Draw time) */
 int clock_paused;        /* ... and carried the source's pause (the snapshot's PRECISE, PAUSED) */
 /* decode thread -> backend */
 int state;
 uint32_t sets;
 /* the native sample itself (clock_ticks above is the estimate) */
 uint64_t clock_raw;      /* 45 kHz value of the latest sample */
 uint64_t clock_raw_at;   /* monotonic ms of the sample where it last changed */
 uint64_t clock_arrived;  /* monotonic ms the latest new sample arrived */
 uint32_t clock_raw_half; /* arrival - stamp of the sample where the value last changed (its query, at most) */
 uint32_t clock_late_min, clock_late_max;   /* ms from a sample's stamp to its arrival, since the last timed commit */
 int64_t clock_low[256];  /* lower bounds of (media - monotonic) in 45 kHz ticks, newest samples */
 unsigned clock_nlow, clock_ilow;
 /* "line now" (sub_sync.h): asked by the D owner, served by the decode thread (the index's owner) */
 struct ub_line_req line_req;
 struct ub_line_ans line_ans;
 uint32_t sync_gen;       /* +1 on every change of D (and start): a frame planned for another D is not sent */
 int line_ready;          /* the index is complete and in PTS order: line now can work (ub_pgs_engine_now) */
 uint32_t failed_gen;     /* the session that failed for good (its file; 0 none): ub_pgs_engine_now */
 int fail_code;           /* UB_ENGINE_FAIL_* of failed_gen (sub_sync.h) */
 uint32_t ready_gen;      /* the session whose file was opened and accepted (ub_engine_now.ready) */
 uint32_t content;        /* enum ub_content of the session's file; UNKNOWN while indexing */
 uint32_t usable;         /* display sets indexed that are complete and draw an object */
} ub_pgs_ctl = {.lock = PTHREAD_MUTEX_INITIALIZER, .level = 255, .clock_late_min = 0xffffffffu};
static struct ub_precision_wake ub_pgs_wake = {-1, 0};
static volatile uint32_t ub_pgs_thread_state;   /* 0 none, 1 starting, 2 running */
/* The host's wake of the one presenter (ub_pres_wake): a publication it waits for, a new D or level. */
static void (*ub_pgs_src_wake_presenter)(void);

/* the decode thread looks again */
static void ub_pgs_kick(void) { ub_precision_wake_signal(&ub_pgs_wake); }
/* a setter's change: the decode thread and the presenter look again */
static void ub_pgs_kick_all(void) { ub_pgs_kick(); if (ub_pgs_src_wake_presenter) ub_pgs_src_wake_presenter(); }
static void ub_pgs_set_level(unsigned level) {
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 if (level > 255) level = 255;
 ub_pgs_ctl.level = (int)level;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 ub_pgs_kick_all();
}
/* D's owner: once D is set in ms, the whole-second calls (the Set_Attr
 * record's attrs[4]) are not D any more. */
static uint32_t ub_pgs_sync_owned;   /* under ub_pgs_ctl.lock */
struct ub_engine_now;
__attribute__((unused)) static void ub_pgs_engine_now(struct ub_engine_now *n);
/* D in ms (clamped to +-5 min). A change is a new D generation: the PGS source chooses the set anew
 * without the early-show tolerance, a frame chosen for the old D is not sent (its still()), and a
 * negative subtitle time clears the screen. */
/* lock held: D changes (a new D generation, never 0) */
static void ub_pgs_sync_locked(int32_t d) {
 if (ub_pgs_ctl.sync_ms == d) return;
 ub_pgs_ctl.sync_ms = d;
 if (!++ub_pgs_ctl.sync_gen) ub_pgs_ctl.sync_gen = 1;
}
__attribute__((unused)) static void ub_pgs_set_sync_ms(int64_t ms) {   /* the D owner's call (controller.c) */
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 ub_pgs_sync_owned = 1;
 ub_pgs_sync_locked(ub_sync_clamp_ms(ms));
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 ub_pgs_kick_all();
}
/* the whole-second form (D = 1000 * seconds) until D has an owner */
/* Retired whole-second entry: see ub_text_start. */
__attribute__((unused)) static void ub_pgs_set_sync(int seconds) {
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 if (!ub_pgs_sync_owned) ub_pgs_sync_locked(ub_sync_from_seconds(seconds));
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 ub_pgs_kick_all();
}
/* A media time sample: 45 kHz ticks read at monotonic ms stamp (the middle
 * of the native query in apl_bdv). precise: from the 45 kHz clock and not
 * paused by the source's authoritative PCE state (a whole-second Draw time,
 * or a paused sample, is not). Playback is
 * assumed only while precise samples advance at roughly real time; the
 * worker then extrapolates a little past the latest sample and commits ahead
 * of a set's PTS by the measured presentation latency. A paused sample
 * stops that at once.
 *
 * The native time steps once per output frame (on the player at 24p: every commit
 * started 33-39 ms before its due time, one 41.7 ms frame after the step
 * before it plus delivery, whatever its plan). With samples every ~20 ms,
 * every other sample at 24p repeats the last value: that is not a stall
 * while it is within one frame (UB_PGS_CLOCK_HOLD_MS), so playback and the
 * worker's planned wake go on.
 *
 * The estimate. A stepped sample lies up to one step behind the true time,
 * and its stamp is the middle of a query that can take tens of ms: the read
 * happened anywhere in it, at the latest when the sample arrived (on the player:
 * 0-78 ms after the stamp). So ticks - arrival is a lower bound of the media
 * clock's offset, whatever the step and the query did, and the highest bound
 * of the newest UB_PGS_CLOCK_WINDOW samples is kept: it never runs ahead,
 * and it is tight as soon as one sample was read just after a step and came
 * back quickly (or at once, if the reply waits for the frame tick that
 * steps the clock). An upper bound (one step and a query earlier) would
 * close the estimate from the other side only if reads fell anywhere in the
 * query; if they fall on the tick, the middle of the two runs half a step
 * ahead, as the player shows. (The highest offset the stamps themselves
 * allow runs ~15 ms ahead: every set aimed ~20 ms, half a 24p frame, from
 * its due time.) A sample far behind the estimate (a seek
 * back, a slowdown), a stall or a pause starts the window afresh. */
#define UB_PGS_CLOCK_HOLD_MS 100u
#define UB_PGS_CLOCK_CARRY_MS 1000u   /* samples further apart than this start afresh */
#define UB_PGS_CLOCK_WINDOW 256u      /* samples whose bounds are kept (~6-10 s; 50 ppm drift < 0.5 ms) */
static void ub_pgs_clock_in(uint64_t ticks, uint64_t stamp, int precise, int coarse, uint32_t session) {
 int changed, fresh, was;
 uint64_t est = ticks;
 uint64_t arrived = ub_pgs_ms();
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 if (session && session != ub_pgs_ctl.gen) {   /* taken for another session (a restart, a new playback) */
  pthread_mutex_unlock(&ub_pgs_ctl.lock);
  return;
 }
 /* The backend hands its latest sample over again on every pass of its
  * loop: one already seen (or an older one) says nothing new. Taken as
  * fresh before, a repeated stamp stopped playback until the next new
  * sample, so every early commit waited for one (measured: sample 0-3 ms old
  * at every commit, sent up to +26 ms from plan). */
 if (precise && ub_pgs_ctl.clock_valid && stamp <= ub_pgs_ctl.clock_stamp) {
  pthread_mutex_unlock(&ub_pgs_ctl.lock);
  return;
 }
 ub_pgs_ctl.clock_arrived = arrived;
 ub_pgs_ctl.clock_lane = !coarse;            /* provenance only: the estimate below is unchanged */
 ub_pgs_ctl.clock_paused = !coarse && !precise;
 if (precise && arrived >= stamp && arrived - stamp < 10000) {
  uint32_t late = (uint32_t)(arrived - stamp);
  if (late < ub_pgs_ctl.clock_late_min) ub_pgs_ctl.clock_late_min = late;
  if (late > ub_pgs_ctl.clock_late_max) ub_pgs_ctl.clock_late_max = late;
 }
 /* read at the latest on arrival (a clock not shared with the stamp's, as
  * in a test, counts as read at the stamp) */
 if (arrived < stamp || arrived - stamp > UB_PGS_CLOCK_CARRY_MS) arrived = stamp;
 changed = !ub_pgs_ctl.clock_valid || ub_pgs_ctl.clock_raw != ticks;
 fresh = precise && ub_pgs_ctl.clock_valid && stamp > ub_pgs_ctl.clock_stamp;
 was = ub_pgs_ctl.clock_playing;
 if (!fresh) ub_pgs_ctl.clock_playing = 0;
 else {
  /* advancing at about real time, between stamps that are each up to half a
   * query from the read (on the player: queries up to ~80 ms) */
  uint64_t since = stamp - ub_pgs_ctl.clock_raw_at, real = since * 45u,
           slack = ((uint64_t)(arrived - stamp) + ub_pgs_ctl.clock_raw_half) * 45u;
  if (changed)
   ub_pgs_ctl.clock_playing = since <= UB_PGS_CLOCK_CARRY_MS && ticks > ub_pgs_ctl.clock_raw &&
    ticks - ub_pgs_ctl.clock_raw + slack >= real / 2 && ticks - ub_pgs_ctl.clock_raw <= real * 2 + 900 + 2 * slack;
  else if (since > UB_PGS_CLOCK_HOLD_MS) ub_pgs_ctl.clock_playing = 0;
  /* the window goes on only over continuous playback */
  if (!(was && ub_pgs_ctl.clock_playing && stamp - ub_pgs_ctl.clock_stamp <= UB_PGS_CLOCK_CARRY_MS &&
        ticks + UB_PGS_CLOCK_HOLD_MS * 45u >= ub_pgs_ctl.clock_ticks + (stamp - ub_pgs_ctl.clock_stamp) * 45u))
   ub_pgs_ctl.clock_nlow = 0;
  if (ub_pgs_ctl.clock_playing) {
   int64_t best = INT64_MIN;
   unsigned i;
   ub_pgs_ctl.clock_low[ub_pgs_ctl.clock_ilow] = (int64_t)ticks - (int64_t)arrived * 45;
   ub_pgs_ctl.clock_ilow = (ub_pgs_ctl.clock_ilow + 1) % UB_PGS_CLOCK_WINDOW;
   if (ub_pgs_ctl.clock_nlow < UB_PGS_CLOCK_WINDOW) ub_pgs_ctl.clock_nlow++;
   for (i = 0; i < ub_pgs_ctl.clock_nlow; i++) {
    int64_t l = ub_pgs_ctl.clock_low[(ub_pgs_ctl.clock_ilow + UB_PGS_CLOCK_WINDOW - 1 - i) % UB_PGS_CLOCK_WINDOW];
    if (l > best) best = l;
   }
   if (best + (int64_t)stamp * 45 > 0) est = (uint64_t)(best + (int64_t)stamp * 45);
  }
 }
 if (!fresh || !ub_pgs_ctl.clock_playing) ub_pgs_ctl.clock_nlow = 0;
 if (changed || !fresh) { ub_pgs_ctl.clock_raw_at = stamp; ub_pgs_ctl.clock_raw_half = (uint32_t)(arrived - stamp); }
 ub_pgs_ctl.clock_raw = ticks;
 if (!ub_pgs_ctl.clock_valid || est != ub_pgs_ctl.clock_ticks || ub_pgs_ctl.clock_stamp != stamp) {
  ub_pgs_ctl.clock_valid = 1;
  ub_pgs_ctl.clock_ticks = est;
  ub_pgs_ctl.clock_stamp = stamp;
 }
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
}

/* A clock-lane sample: precise unless it carried the source's pause. */
__attribute__((unused)) static void ub_pgs_clock(uint64_t ticks, uint64_t stamp, int precise) { ub_pgs_clock_in(ticks, stamp, precise, 0, 0); }
/* the clock thread's sample for one session (the engine's vtable, engines.c) */
static void ub_pgs_clock_for(uint64_t ticks, uint64_t stamp, int precise, uint32_t session) { ub_pgs_clock_in(ticks, stamp, precise, 0, session ? session : ~0u); }
/* A whole-second Draw time: never precise. */
__attribute__((unused)) static void ub_pgs_clock_coarse(uint64_t ticks, uint64_t stamp) { ub_pgs_clock_in(ticks, stamp, 0, 1, 0); }
static void ub_pgs_clock_coarse_for(uint64_t ticks, uint64_t stamp, uint32_t session) { ub_pgs_clock_in(ticks, stamp, 0, 1, session ? session : ~0u); }

/* Opens path and checks that it starts with a PGS segment. Synchronous. */
static int ub_pgs_probe(const char *path) {
 struct ub_pgs_file f;
 uint8_t head[PGS_HEADER_SIZE];
 long n;
 memset(&f, 0, sizeof f);
 if (!ub_pgs_pf) return -1;
 if (ub_pgs_pf->ufs_init) ub_pgs_pf->ufs_init();   /* as each native ESL Open does */
 if (ub_pgs_file_open(&f, path)) { ub_pgs_file_close(&f); return -2; }
 n = ub_pgs_file_read(&f, 0, head, sizeof head);
 ub_pgs_file_close(&f);
 if (n == 0) return 0;   /* a zero-byte file: a valid file without subtitles */
 if (n != (long)sizeof head || head[0] != 'P' || head[1] != 'G') return -3;
 return 0;
}

/* ------------------------------------------------- firmware output rate */
/* MOC_HDMIOUT_FrameRate (key 0x9b): 1 50 Hz, 2 60 Hz (59.94 or 60), 3 23.976 Hz, 4 24.000 Hz (apl_dispsrv's own
 * log of it, switch at 0x19bdb2; names and grid rates: the host's hosts/bdplay/present/output_rate.h). Read by
 * the host's output-profile observer on its own thread (hosts/bdplay/output_observer.h), never here; PGS reads
 * its snapshot through the platform. Only a prior: completions must still fit it. */
#define UB_PGS_MOC_FRESH_MS 3000u
/* The current FrameRate value, 0 when unknown or older than UB_PGS_MOC_FRESH_MS (aged here, by the reader). */
static int ub_pgs_moc_now(void) {
 struct ub_output_snap o;
 const struct ub_pgs_platform *pf = __atomic_load_n(&ub_pgs_pf, __ATOMIC_ACQUIRE);   /* the presenter may ask before the bind */
 if (!pf || !pf->output || pf->output(&o) || !o.rate_valid || !o.rate_code ||
     (uint32_t)ub_pgs_ms() - o.rate_at_ms > UB_PGS_MOC_FRESH_MS) return 0;
 return (int)o.rate_code;
}

static void *ub_pgs_producer(void *unused);
#ifdef UB_PGS_NO_THREAD
static int ub_pgs_thread_create(void) { return 0; }
#else
static int ub_pgs_thread_create(void) {
 pthread_t tid;
 uint32_t expected = 0;
 if (!__atomic_compare_exchange_n(&ub_pgs_thread_state, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 0;
 if (ub_payload_thread_start(&tid, ub_pgs_producer, 0)) { __atomic_store_n(&ub_pgs_thread_state, 0, __ATOMIC_RELEASE); return -1; }
 pthread_detach(tid);
 __atomic_store_n(&ub_pgs_thread_state, 2, __ATOMIC_RELEASE);
 return 0;
}
#endif

/* Starts (or restarts) a session on path. level/sync are the values in effect now. The decode thread
 * opens and indexes it; the controller binds the session to the presenter. */
static int ub_pgs_start_d(const char *path, unsigned level, int32_t sync_ms, int legacy) {
 if (!ub_pgs_pf) return -1;
 if (ub_pgs_wake.fd < 0) ub_precision_wake_init(&ub_pgs_wake);
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 snprintf(ub_pgs_ctl.path, sizeof ub_pgs_ctl.path, "%s", path);
 if (!++ub_pgs_ctl.gen) ub_pgs_ctl.gen = 1;
 ub_pgs_ctl.want = 1;
 ub_pgs_ctl.level = level > 255 ? 255 : (int)level;
 if (!legacy) ub_pgs_sync_owned = 1;        /* a start in ms is D's owner's */
 if (!legacy || !ub_pgs_sync_owned) ub_pgs_ctl.sync_ms = ub_sync_clamp_ms(sync_ms);
 if (!++ub_pgs_ctl.sync_gen) ub_pgs_ctl.sync_gen = 1;
 ub_pgs_ctl.clock_valid = 0;
 ub_pgs_ctl.state = UB_PGS_INDEXING;
 ub_pgs_ctl.line_ready = 0;
 ub_pgs_ctl.sets = 0;
 ub_pgs_ctl.content = UB_CONTENT_UNKNOWN;
 ub_pgs_ctl.usable = 0;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 ub_pgs_log("start %s level=%u sync=%d ms", path, level, (int)ub_sync_clamp_ms(sync_ms));
 if (ub_pgs_thread_create()) { ub_pgs_log("decode thread could not start"); return -1; }
 ub_pgs_kick();
 return 0;
}
/* The session and D in one snapshot (sub_sync.h struct ub_engine_now). */
static void ub_pgs_engine_now(struct ub_engine_now *n) {
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 n->session = ub_pgs_ctl.gen; n->sync_gen = ub_pgs_ctl.sync_gen; n->sync_ms = ub_pgs_ctl.sync_ms;
 n->active = ub_pgs_ctl.want; n->owned = ub_pgs_sync_owned != 0;
 n->line_ready = ub_pgs_ctl.want && ub_pgs_ctl.line_ready && ub_pgs_ctl.failed_gen != ub_pgs_ctl.gen;
 n->failed = ub_pgs_ctl.want && ub_pgs_ctl.failed_gen == ub_pgs_ctl.gen;
 n->ready = ub_pgs_ctl.want && ub_pgs_ctl.ready_gen == ub_pgs_ctl.gen;   /* stays through a later failure */
 n->cues = n->ready ? ub_pgs_ctl.sets : 0;                               /* indexed so far */
 n->fail_code = n->failed ? ub_pgs_ctl.fail_code : UB_ENGINE_FAIL_NONE;
 n->content = n->ready ? ub_pgs_ctl.content : UB_CONTENT_UNKNOWN;
 n->lost = 0;                     /* TEXT's: a PGS file's loss is its content class */
 n->usable = n->ready ? ub_pgs_ctl.usable : 0;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
}
/* D in ms from its owner */
__attribute__((unused)) static int ub_pgs_start_ms(const char *path, unsigned level, int32_t sync_ms) { return ub_pgs_start_d(path, level, sync_ms, 0); }
/* the whole-second form: D = 1000 * sync_s until D has an owner, then the owner's D */
__attribute__((unused)) static int ub_pgs_start(const char *path, unsigned level, int sync_s) {   /* retired, as ub_text_start */ return ub_pgs_start_d(path, level, ub_sync_from_seconds(sync_s), 1); }
/* Ends the session (any thread: native Close, Open, a new selection): retired under the control lock,
 * so no frame of it is published after this (pgs_source.h). Nothing here touches the screen: the
 * controller detaches or ends the binding, and the presenter clears. The decode thread frees the file,
 * index, decoder and slot memory on its next step. */
static void ub_pgs_stop(const char *why) {
 int had;
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 had = ub_pgs_ctl.want;
 if (!++ub_pgs_ctl.gen) ub_pgs_ctl.gen = 1;
 ub_pgs_ctl.want = 0;
 ub_pgs_ctl.clock_valid = 0;
 ub_pgs_ctl.state = UB_PGS_IDLE;
 ub_pgs_ctl.line_ready = 0;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 if (had) ub_pgs_log("stop (%s)", why);
 ub_pgs_kick_all();
}

/* ------------------------------------------------------------ decode thread */
/* A timed commit as stage 1 keeps it (the PGS source's ring): target the vsync aimed at, 0 unlocked; plan
 * its send ms. */
struct ub_pgs_commit { uint32_t set, pts; int64_t due, flush, done, target, plan; };
struct ub_pgs_session {
 uint32_t gen;
 int index_ok;                    /* the scan reached the end of the file (not a read error or a limit) */
 int index_unreadable;            /* the session failed for its index: index_fail says why */
 int index_fail;                  /* UB_ENGINE_FAIL_*: FILE (read error before any usable set), MEMORY (no
                                   * memory before any usable set), PARSE (only resync, no set ever recognised) */
 int index_error;                 /* the scan stopped early: 1 read error, 2 the index cap, 3 no memory for it */
 uint32_t usable;                 /* sets indexed that are complete and draw an object (the scanner's rule) */
 uint32_t content;                /* enum ub_content: UNKNOWN until the index is done (EMPTY at once for 0 B) */
 struct ub_pgs_file scan_f, play_f;
 struct pgs_scanner scanner;
 int index_done;
 struct pgs_index_entry *idx;
 uint32_t *wh;                    /* each set's canvas size (PCS width << 16 | height; UB_PGS_WH_UNKNOWN), for line now */
 uint64_t pcs_at;                 /* the last PCS body the scanner read (its first 4 bytes: the canvas size) */
 uint32_t pcs_wh;
 size_t n, cap;
 struct pgs_reader *reader;
 struct pgs_decoder dec;
 uint8_t *canvas, *arena;
 int failed;
 uint64_t index_ms, index_started;
};
static struct ub_pgs_session ub_pgs_sess;

static void ub_pgs_session_end(struct ub_pgs_session *s) {
 if (s->gen && s->index_started)
  ub_pgs_log("session end: %lu sets indexed, %llu+%llu bytes read, %llu reopens, %llu seeks",
             (unsigned long)s->n, (unsigned long long)s->scan_f.bytes, (unsigned long long)s->play_f.bytes,
             (unsigned long long)(s->scan_f.reopens + s->play_f.reopens), (unsigned long long)(s->scan_f.seeks + s->play_f.seeks));
 ub_pgs_file_close(&s->scan_f);
 ub_pgs_file_close(&s->play_f);
 {
  void *mem[5] = {s->idx, s->wh, s->reader, s->canvas, s->arena};
  unsigned i;
  pthread_mutex_lock(&ub_pgs_ctl.lock);      /* the index and the session number: read there by the PGS source */
  memset(s, 0, sizeof *s);
  pthread_mutex_unlock(&ub_pgs_ctl.lock);
  for (i = 0; i < 5; i++) free(mem[i]);
 }
}
/* A session that could not begin holds no file: both handles closed (a no-op when not open), so a failed
 * session keeps no libufs handle while the thread waits for the next start. */
static int ub_pgs_begin_failed(struct ub_pgs_session *s, int why) {
 ub_pgs_file_close(&s->scan_f);
 ub_pgs_file_close(&s->play_f);
 return why;
}
/* 0 (UB_ENGINE_FAIL_NONE): the file is open, starts with a PGS segment header
 * (or is empty: a valid file without subtitles) and the session's memory is
 * there; else why not (UB_ENGINE_FAIL_*, sub_sync.h). */
static int ub_pgs_session_begin(struct ub_pgs_session *s, uint32_t gen, const char *path) {
 uint64_t t0 = ub_pgs_ms();
 uint8_t magic[2];
 long got;
 ub_pgs_session_end(s);
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 s->gen = gen;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 s->index_ok = 0;
 s->index_started = t0;
 if (ub_pgs_pf->ufs_init) ub_pgs_pf->ufs_init();
 s->canvas = malloc((size_t)PGS_MAX_WIDTH * PGS_MAX_HEIGHT);
 s->arena = malloc(UB_PGS_ARENA);
 s->reader = malloc(sizeof *s->reader);
 if (!s->canvas || !s->arena || !s->reader) { ub_pgs_log("not enough memory for PGS (6.2 MB)"); return ub_pgs_begin_failed(s, UB_ENGINE_FAIL_MEMORY); }
 if (pgs_decoder_init(&s->dec, s->canvas, (size_t)PGS_MAX_WIDTH * PGS_MAX_HEIGHT, PGS_MAX_WIDTH,
                      s->arena, UB_PGS_ARENA, 0) != PGS_OK) return ub_pgs_begin_failed(s, UB_ENGINE_FAIL_MEMORY);
 if (!ub_pgs_pf || !ub_pgs_pf->ufs_open || !ub_pgs_pf->ufs_read || !ub_pgs_pf->ufs_close) { ub_pgs_log("no file calls"); return ub_pgs_begin_failed(s, UB_ENGINE_FAIL_LIBRARY); }
 if (ub_pgs_file_open(&s->scan_f, path) || ub_pgs_file_open(&s->play_f, path)) {
  ub_pgs_log("cannot open %s", path);
  return ub_pgs_begin_failed(s, !s->scan_f.cache || (s->scan_f.open && !s->play_f.cache) ? UB_ENGINE_FAIL_MEMORY : UB_ENGINE_FAIL_FILE);
 }
 /* every display set starts with "PG"; a file that does not is not PGS (the
  * scanner would skip through all of it and index nothing) */
 got = ub_pgs_file_read(&s->scan_f, 0, magic, 2);
 if (got < 0) { ub_pgs_log("cannot read %s", path); return ub_pgs_begin_failed(s, UB_ENGINE_FAIL_FILE); }
 if (got && (got != 2 || magic[0] != 'P' || magic[1] != 'G')) { ub_pgs_log("%s: no PGS segment header at 0", path); return ub_pgs_begin_failed(s, UB_ENGINE_FAIL_PARSE); }
 pgs_scan_init(&s->scanner, 0);
 if (!got) {   /* a zero-byte file: known before the index, which ends at once (no second read) */
  struct pgs_index_entry none;
  s->content = UB_CONTENT_EMPTY;
  (void)pgs_scan_feed(&s->scanner, 0, 0, &none);
 }
 ub_pgs_log("opened %s", path);
 return UB_ENGINE_FAIL_NONE;
}

/* The file's content once its index is done, or why the session failed for it (a
 * failure only while nothing usable was indexed: what was indexed still plays). */
static void ub_pgs_index_classify(struct ub_pgs_session *s) {
 const struct pgs_scanner *sc = &s->scanner;
 if (s->index_error == 1 || s->index_error == 3) {   /* a read error, no memory: the rest of the file is unknown */
  if (!s->usable) { s->index_unreadable = 1; s->index_fail = s->index_error == 1 ? UB_ENGINE_FAIL_FILE : UB_ENGINE_FAIL_MEMORY; }
  s->content = s->index_error == 3 && s->usable ? UB_CONTENT_PARTIAL : UB_CONTENT_TRUNCATED;
 } else if (s->index_error == 2) s->content = s->usable ? UB_CONTENT_PARTIAL : UB_CONTENT_TRUNCATED;   /* the cap */
 else if (sc->end == PGS_END_RESYNC && !s->usable && !sc->entries) { s->index_unreadable = 1; s->index_fail = UB_ENGINE_FAIL_PARSE; }
 else if (sc->end != PGS_END_CLEAN || sc->damaged) s->content = UB_CONTENT_TRUNCATED;
 else s->content = s->usable ? UB_CONTENT_COMPLETE : UB_CONTENT_EMPTY;
}
/* Line now can work: a complete index in PTS order with a set (COMPLETE, not a cut file). */
static int ub_pgs_line_ok(const struct ub_pgs_session *s) {
 return s->index_ok && s->content == UB_CONTENT_COMPLETE && s->n && !s->scanner.pts_backwards;
}
/* Index up to UB_PGS_SCAN_SLICE more bytes. */
#define UB_PGS_WH_UNKNOWN 0xffffffffu
/* The canvas size of a set just indexed: the first 4 bytes of its PCS body,
 * kept when the scanner read them (no read of its own). */
static uint32_t ub_pgs_index_wh(const struct ub_pgs_session *s, const struct pgs_index_entry *e) {
 return e->offset + PGS_HEADER_SIZE == s->pcs_at ? s->pcs_wh : UB_PGS_WH_UNKNOWN;
}
static void ub_pgs_index_step(struct ub_pgs_session *s) {
 uint8_t buf[PGS_SCAN_WINDOW];
 uint64_t start_bytes = s->scan_f.bytes;
 while (!s->index_done && s->scan_f.bytes - start_bytes < UB_PGS_SCAN_SLICE) {
  uint64_t off;
  uint32_t want = pgs_scan_want(&s->scanner, &off);
  struct pgs_index_entry e;
  long got;
  if (!want) { s->index_done = 1; s->index_ok = 1; break; }   /* the end of the file: a complete index */
  if (want > sizeof buf) want = sizeof buf;
  got = ub_pgs_file_read(&s->scan_f, off, buf, want);
  if (got < 0) {
   ub_pgs_log("read error while indexing at %llu", (unsigned long long)off);
   s->index_done = 1;
   s->index_error = 1;
   break;
  }
  if (off == s->scanner.pos + PGS_HEADER_SIZE && got >= 4) {   /* a PCS body: width and height first */
   s->pcs_at = off; s->pcs_wh = (uint32_t)buf[0] << 24 | (uint32_t)buf[1] << 16 | (uint32_t)buf[2] << 8 | buf[3];
  }
  if (pgs_scan_feed(&s->scanner, buf, (size_t)got, &e) == 1) {
   int full = 0;
   /* the index grows under the control lock: the PGS source's presenter-side operations read it there */
   pthread_mutex_lock(&ub_pgs_ctl.lock);
   if (s->n == s->cap) {
    size_t cap = s->cap ? s->cap * 2 : 1024;
    struct pgs_index_entry *p;
    uint32_t *w;
    if (cap > UB_PGS_MAX_ENTRIES) full = 2;
    else if (!(p = realloc(s->idx, cap * sizeof *p))) full = 3;
    else {
     s->idx = p;
     if (!(w = realloc(s->wh, cap * sizeof *w))) full = 3;
     else { s->wh = w; s->cap = cap; }
    }
   }
   if (!full) {
    s->wh[s->n] = ub_pgs_index_wh(s, &e); s->idx[s->n++] = e;
    if ((e.flags & PGS_IDX_COMPLETE) && e.objects) s->usable++;
   }
   pthread_mutex_unlock(&ub_pgs_ctl.lock);
   if (full) {
    ub_pgs_log(full == 2 ? "index limit reached at %lu display sets" : "no memory for the index after %lu display sets",
               (unsigned long)s->n);
    s->index_done = 1;
    s->index_error = full;
    break;
   }
  }
 }
 if (s->index_done) {
  ub_pgs_index_classify(s);
  s->index_ms = ub_pgs_ms() - s->index_started;
  ub_pgs_log("index: %lu display sets, %llu bytes read in %llu ms, resync %u, pts back %u",
             (unsigned long)s->n, (unsigned long long)s->scan_f.bytes, (unsigned long long)s->index_ms,
             s->scanner.resyncs, s->scanner.pts_backwards);
  ub_pgs_file_close(&s->scan_f);
 }
}

/* A sought position did not hold the data the index says is there: this
 * file layer does not seek the way whence 0 was assumed to. Stop seeking and
 * force a reopen, since the handle's real position is unknown. */
static void ub_pgs_file_distrust_seek(struct ub_pgs_file *f) {
 f->seek = -1;
 f->unverified = 0;
 f->cache_len = 0;
 f->pos = ~(uint64_t)0;
 ub_pgs_log("ufs seek gave wrong data; reading through from the start instead");
}

/* Feeds one display set to the decoder (composed, its END included). 0 ok, -1 read error. */
static int ub_pgs_feed(struct ub_pgs_session *s, size_t i) {
 const struct pgs_index_entry *e = &s->idx[i];
 uint8_t buf[4096];
 uint64_t off = e->offset, end = e->offset + e->length;
 long got = ub_pgs_file_read(&s->play_f, off, buf, 2);
 if ((got != 2 || buf[0] != 'P' || buf[1] != 'G') && s->play_f.unverified) {
  ub_pgs_file_distrust_seek(&s->play_f);
  got = ub_pgs_file_read(&s->play_f, off, buf, 2);
 }
 if (got != 2 || buf[0] != 'P' || buf[1] != 'G') {
  ub_pgs_log("display set %lu: no segment header at %llu", (unsigned long)i, (unsigned long long)off);
  return -1;
 }
 if (s->play_f.unverified) { s->play_f.unverified = 0; if (!s->play_f.seek) { s->play_f.seek = 1; ub_pgs_log("ufs seek verified"); } }
 pgs_reader_init(s->reader, off);
 while (off < end) {
  uint32_t k = end - off > sizeof buf ? (uint32_t)sizeof buf : (uint32_t)(end - off);
  const uint8_t *p = buf;
  size_t left;
  struct pgs_segment seg;
  got = ub_pgs_file_read(&s->play_f, off, buf, k);
  if (got <= 0) return -1;
  left = (size_t)got;
  while (pgs_reader_next(s->reader, &p, &left, &seg) == 1)
   (void)pgs_decoder_segment(&s->dec, &seg);
  off += (uint64_t)got;
 }
 return 0;
}

static int64_t ub_pgs_media_pts(uint64_t ticks, uint64_t stamp, int playing, int32_t sync_ms, uint64_t now);
/* The canvas size a set's composition names (its PCS: width, height after
 * the 13-byte segment header). 0 and *wh, or -1 (unreadable). */
#ifdef UB_HOST_TEST
static unsigned long ub_pgs_line_steps;   /* the tests' bound on the work per press */
#endif
/* The canvas size of set i, from the index (memory only: a press reads no file). */
static int ub_pgs_line_size(struct ub_pgs_session *s, size_t i, uint32_t *wh) {
#ifdef UB_HOST_TEST
 ub_pgs_line_steps++;
#endif
 if (!s->wh || s->wh[i] == UB_PGS_WH_UNKNOWN) return -1;
 *wh = s->wh[i];
 return 0;
}
/* A later set replaces the picture of set i, as the decoder decides
 * (pgs.c): any set not flagged palette-only, and a palette-flagged one
 * whose canvas size differs (the decoder treats it as a new picture). 1, 0,
 * or -1 when that cannot be told (unreadable). */
static int ub_pgs_line_replaces(struct ub_pgs_session *s, size_t j, uint32_t wh_i) {
 uint32_t wh;
 if (!(s->idx[j].flags & PGS_IDX_PALETTE_UPDATE)) return 1;
 if (ub_pgs_line_size(s, j, &wh)) return -1;
 return wh != wh_i;
}
/* A set with a picture shows until the next later set that replaces or clears
 * it; equal PTS: the later set in the index is the one shown. An interval the
 * index cannot establish (a size unreadable) is not offered. */
static int ub_pgs_line_get(void *ctx, uint32_t i, int64_t *st, int64_t *en) {
 struct ub_pgs_session *s = (struct ub_pgs_session *)ctx;
 const struct pgs_index_entry *e = &s->idx[i];
 uint32_t wh;
 size_t j;
 int r;
 if (!(e->flags & PGS_IDX_COMPLETE) || (e->flags & (PGS_IDX_EMPTY | PGS_IDX_PALETTE_UPDATE))) return 0;
 if (ub_pgs_line_size(s, i, &wh)) return 0;
 for (j = (size_t)i + 1; j < s->n && s->idx[j].pts == e->pts; j++)
  if ((r = ub_pgs_line_replaces(s, j, wh)) != 0) return 0;   /* replaced at once (or unknown): not this one */
 *st = e->pts; *en = -1;
 for (; j < s->n; j++) {
  if ((r = ub_pgs_line_replaces(s, j, wh)) < 0) return 0;
  if (r) { *en = s->idx[j].pts; break; }
 }
 return 1;
}
#ifdef UB_HOST_TEST
static void (*ub_pgs_line_scan_hook)(void);   /* the tests' point between the scan and the publication */
#endif
static void ub_pgs_line_serve(struct ub_pgs_session *s) {
 struct ub_line_req q;
 struct ub_line_ans a;
 int64_t title = 0, comp, start = -1, end;
 int valid, playing, current;
 uint64_t ticks, stamp, now = ub_pgs_ms();
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 q = ub_pgs_ctl.line_req;
 current = ub_pgs_ctl.gen == q.session && ub_pgs_ctl.sync_gen == q.sync_gen;
 /* a stale request is answered "none" at once; a current one only from this session's index */
 if (!q.seq || ub_pgs_ctl.line_ans.seq == q.seq || (current && s->gen != q.session)) { pthread_mutex_unlock(&ub_pgs_ctl.lock); return; }
 valid = ub_pgs_ctl.clock_valid; ticks = ub_pgs_ctl.clock_ticks; stamp = ub_pgs_ctl.clock_stamp; playing = ub_pgs_ctl.clock_playing;
 a.base_ms = ub_pgs_ctl.sync_ms;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 a.seq = q.seq; a.ok = 0; a.d_ms = a.base_ms; a.session = q.session; a.sync_gen = q.sync_gen; a.start90 = -1;
 /* a backward PTS index cannot say which picture shows when: declined */
 if (current && valid && ub_pgs_line_ok(s)) {   /* a complete index in PTS order */
  title = ub_pgs_media_pts(ticks, stamp, playing, 0, now);
  comp = playing ? title - (int64_t)q.k_ms * UB_SYNC_TICKS_PER_MS : title;
  if (!ub_sync_line_pick(q.dir, ub_sync_sub90(comp, a.base_ms), q.dir < 0 ? q.anchor90 : -1, (uint32_t)s->n, ub_pgs_line_get, s, &start, &end) &&
      !ub_sync_for_cue_now(title, comp, start, end, &a.d_ms)) { a.ok = 1; a.start90 = start; }
 }
#ifdef UB_HOST_TEST
 if (ub_pgs_line_scan_hook) ub_pgs_line_scan_hook();
#endif
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 if (ub_pgs_ctl.gen != q.session || ub_pgs_ctl.sync_gen != q.sync_gen) { a.ok = 0; a.d_ms = a.base_ms; a.start90 = -1; }   /* superseded meanwhile */
 if (ub_pgs_ctl.line_req.seq == q.seq) ub_pgs_ctl.line_ans = a;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 ub_pgs_log("line now %s: %s (D %d -> %d ms)", q.dir < 0 ? "last" : "next", a.ok ? "found" : "none", (int)a.base_ms, (int)a.d_ms);
}
/* ------------------------------------------------------------------- clock */
/* Media time as 90 kHz PTS (with the sync offset) at monotonic ms now. */
static int64_t ub_pgs_media_pts(uint64_t ticks, uint64_t stamp, int playing, int32_t sync_ms, uint64_t now) {
 int64_t pts = ub_sync_sub90((int64_t)(ticks * 2u), sync_ms);
 if (playing && now > stamp) pts += (int64_t)((now - stamp > UB_PGS_EXTRAPOLATE_MS ? UB_PGS_EXTRAPOLATE_MS : now - stamp) * 90u);
 return pts;
}
/* Monotonic ms at which media time reaches pts (while playing). */
static int64_t ub_pgs_due(uint32_t pts, uint64_t ticks, uint64_t stamp, int32_t sync_ms) {
 int64_t at = ub_sync_sub90((int64_t)(ticks * 2u), sync_ms), d = (int64_t)pts - at;
 if (d >= 0) return (int64_t)stamp + (d > 0xffffffffll ? 0x7fffffffll : (int64_t)ub_pgs_udiv((uint32_t)d, 90));
 return (int64_t)stamp - (-d > 0xffffffffll ? 0x7fffffffll : (int64_t)ub_pgs_udiv((uint32_t)-d, 90));
}

/* "Last line now" / "Next line now" on the
 * decode thread: only sets with a real picture count (complete, not a clear, not a
 * palette-only update); a set shows until the next set's PTS. dir -1 last,
 * +1 next; k_ms off the title time while playing. Answered once (ok 0: no set,
 * no clock, no D within +-5 min that shows it). */
__attribute__((unused)) static void ub_pgs_line_ask(uint32_t seq, int dir, int32_t k_ms, int64_t anchor90) {
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 ub_pgs_ctl.line_req.seq = seq; ub_pgs_ctl.line_req.dir = dir; ub_pgs_ctl.line_req.k_ms = k_ms; ub_pgs_ctl.line_req.anchor90 = anchor90;
 ub_pgs_ctl.line_req.session = ub_pgs_ctl.gen; ub_pgs_ctl.line_req.sync_gen = ub_pgs_ctl.sync_gen;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 ub_pgs_kick();
}
__attribute__((unused)) static int ub_pgs_line_answer(uint32_t seq, struct ub_line_ans *out) {
 int got;
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 got = seq && ub_pgs_ctl.line_ans.seq == seq;
 if (got) *out = ub_pgs_ctl.line_ans;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 return got;
}
static unsigned ub_pgs_level(void) {
 unsigned level;
 pthread_mutex_lock(&ub_pgs_ctl.lock);
 level = (unsigned)ub_pgs_ctl.level;
 pthread_mutex_unlock(&ub_pgs_ctl.lock);
 return level;
}
#include "pgs_source.h"   /* the decode thread, its frame slots and the source operations of the one presenter */
#endif
