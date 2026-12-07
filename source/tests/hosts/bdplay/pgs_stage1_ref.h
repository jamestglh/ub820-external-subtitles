/* PGS stage 1 exactly as before the one presenter: the worker, its screen
 * (the DAVEX window over UCDD 0x333 and its X path), its control block and clock estimator, and the
 * vsync grid and lead it planned with (vsync_grid.h inline). Test-only reference: the stage-1 timing is
 * fixed, so whatever replaces this path must make the same commits on the
 * same fake platform and clock (subtitle_pgs_test: reference_equivalence).
 * Do not edit.
 *
 * Mechanical copy of pgs_mode.h and vsync_grid.h of that time, identifiers renamed ub_pgs_ -> sr_pgs_,
 * UB_PGS_ -> SR_PGS_, ub_scr_ -> sr_scr_, ub_vsg -> sr_vsg, UB_VSG_ -> SR_VSG_, ub_vs_ -> sr_vs_
 * (comments too). Left out, none of them on the commit path: the clock recording (an experiment), the
 * line-now index queries and their fields in the control block (the initializer is designated instead),
 * the synchronous probe of a path, the engine-now snapshot and the worker thread (the reference is
 * stepped inline: sr_pgs_service). Its log goes to SR_PGS_LOG. Shares only libpgs, the sync arithmetic
 * of sub_sync.h, precision_wake.h, payload_time.h and the presentation types of sub_present.h. */
#ifndef UB_PGS_STAGE1_REF_H
#define UB_PGS_STAGE1_REF_H
#ifndef UB_HOST_TEST
#error "pgs_stage1_ref.h is a test-only reference"
#endif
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
#include "platform/os/precision_wake.h"
#include "platform/os/payload_time.h"
#include "features/subtitles/model/sub_present.h"

#define SR_PGS_SCREEN_W 1920u
#define SR_PGS_SCREEN_H 1080u
#define SR_PGS_PITCH (SR_PGS_SCREEN_W * 4u)
#define SR_PGS_BUFFER_BYTES (SR_PGS_PITCH * SR_PGS_SCREEN_H)
#define SR_PGS_UCDD_ID 0x333u
#define SR_PGS_ARENA (4u << 20)
#define SR_PGS_CACHE 65536u
#define SR_PGS_SKIP_LIMIT (1u << 20)     /* forward gaps read through, not sought */
#define SR_PGS_MAX_ENTRIES 131072u
#define SR_PGS_SCAN_SLICE (512u << 10)   /* index bytes per worker step */
/* Timing (see sr_pgs_service). The measured device cost of a presentation is
 * mostly X round trips (XdxUpdateWindow + XSync about 25-40 ms; mapping the
 * window adds about 40 ms), not pixel work (decode 0-3 ms). */
#define SR_PGS_LEAD_START 35u            /* ms, until measured */
#define SR_PGS_LEAD_MAX 150u
#define SR_PGS_EARLY_PTS (200u * 90u)    /* a set this close ahead of the clock is still current */
/* At most this far past the latest sample's stamp. Samples are stamped
 * mid-query in apl_bdv and reach this worker later (up to 78 ms);
 * with 60 ms the media time stopped advancing before a planned wake on the
 * player and every commit waited for the next sample (sets went out
 * ~35 ms before due whatever their plan). */
#define SR_PGS_EXTRAPOLATE_MS 250u
/* No sample arrived for this long: a stall, nothing is done early. Counted
 * from the arrival, not the stamp: one query can take ~80 ms. A pause is
 * flagged by the source, so this only bounds an unflagged stall. */
#define SR_PGS_STALE_MS 120u
#define SR_PGS_PREMAP_MS 1500u           /* map the window this long before a set with content */
#define SR_PGS_UNMAP_IDLE_MS 3000u       /* unmap when nothing is due for this long */
#define SR_PGS_PATH_BYTES 256u
#ifndef SR_PGS_LOG
#define SR_PGS_LOG "/tmp/ub820_pgs_ref.log"
#endif
#define SR_PGS_LOG_MAX 262144

/* Everything outside libc that PGS mode calls. Bound to the firmware's own
 * libufs / libX11 / libXdavex / libucdd exports in the payload; a test binds
 * fakes. Signatures as used by apl_meda_bdplay 1.82 (see README.md). */
struct sr_pgs_platform {
 int (*ufs_init)(void);
 int (*ufs_open)(const char *, uint32_t, uint32_t, uint32_t *);
 int (*ufs_read)(uint32_t, void *, uint64_t, uint64_t *);
 int (*ufs_seek)(uint32_t, int64_t, int, int64_t *);   /* optional; verified at run time */
 int (*ufs_close)(uint32_t);
 void *(*x_open)(const char *);
 unsigned long (*x_root)(void *);
 unsigned long (*x_create)(void *, unsigned long, int, int, unsigned, unsigned, unsigned,
                           unsigned long, unsigned long);
 int (*x_layer)(void *, unsigned long, int);
 int (*x_buffer)(void *, unsigned long, int, uint32_t, int, int, int);
 int (*x_update)(void *, unsigned long, void *, int);
 int (*x_map)(void *, unsigned long);
 int (*x_unmap)(void *, unsigned long);
 int (*x_destroy)(void *, unsigned long);
 int (*x_sync)(void *, int);
 int (*x_close)(void *);
 void *(*x_handler)(void *);
 int (*ucdd_map)(uint32_t);
 int (*ucdd_info)(uint32_t, void *);
 int (*ucdd_unmap)(uint32_t);
 uint8_t *(*buffer)(uint32_t address);   /* CPU pointer of the UCDD buffer */
 int (*x_flush)(void *);                 /* optional: send without waiting */
 int (*moc_get)(void *pairs, int count); /* optional: MOC monitor attributes ({u16 key, s16 value}), 0 = ok:
                                          * the host's output-profile observer calls it, never PGS */
 int (*output)(struct ub_output_snap *out); /* optional: the observer's snapshot (0 stable copy, -1 none) */
 int (*clock)(struct ub_clock_snap *io);   /* optional: the clock thread's snapshot for the current playback
                                           * (media_clock.h ub_mc_read: 0 new copy, 1 *io kept, -1 none) */
};
static const struct sr_pgs_platform *sr_pgs_pf;

/* ------------------------------------------------------------- utilities */
static uint32_t sr_pgs_udiv(uint32_t n, uint32_t d) {   /* d != 0; no __aeabi_uidiv */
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
static uint64_t (*sr_pgs_now_hook)(void);
static void (*sr_pgs_sleep_hook)(unsigned ms);
static void (*sr_pgs_compose_hook)(void);   /* a test charges simulated compose time here */
static void sr_pgs_sleep_ms(unsigned ms) { if (sr_pgs_sleep_hook) sr_pgs_sleep_hook(ms); else if (ms) usleep(ms * 1000u); }
static uint64_t sr_pgs_ms(void) {
 uint64_t t = 0;
 if (sr_pgs_now_hook) return sr_pgs_now_hook();
 (void)ub_payload_now_ms(&t);
 return t;
}
static int sr_pgs_sup_name(const char *s) {
 size_t n = strnlen(s, SR_PGS_PATH_BYTES);
 return n > 4 && n < SR_PGS_PATH_BYTES && s[n - 4] == '.' && (s[n - 3] | 32) == 's' &&
        (s[n - 2] | 32) == 'u' && (s[n - 1] | 32) == 'p';
}
static pthread_mutex_t sr_pgs_log_lock = PTHREAD_MUTEX_INITIALIZER;
static void sr_pgs_log(const char *fmt, ...) {
 char line[384];
 int n, fd;
 va_list ap;
 uint64_t now = sr_pgs_ms();
 n = snprintf(line, sizeof line, "%llu ", (unsigned long long)now);   /* monotonic ms */
 if (n < 0) return;
 va_start(ap, fmt);
 n += vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, ap);
 va_end(ap);
 if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
 line[n++] = '\n';
 pthread_mutex_lock(&sr_pgs_log_lock);
 fd = open(SR_PGS_LOG, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
 if (fd >= 0) {
  off_t size = lseek(fd, 0, SEEK_END);
  if (size > SR_PGS_LOG_MAX) { close(fd); fd = open(SR_PGS_LOG, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600); }
  if (fd >= 0) { ssize_t w = write(fd, line, (size_t)n); (void)w; close(fd); }
 }
 pthread_mutex_unlock(&sr_pgs_log_lock);
}

/* ------------------------------------------------------------------ file */
struct sr_pgs_file {
 char path[SR_PGS_PATH_BYTES];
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

static int sr_pgs_file_open(struct sr_pgs_file *f, const char *path) {
 const struct sr_pgs_platform *pf = sr_pgs_pf;
 if (!pf || !pf->ufs_open || !pf->ufs_read || !pf->ufs_close) return -1;
 if (!f->cache && !(f->cache = malloc(SR_PGS_CACHE))) return -1;
 if (f->path != path) snprintf(f->path, sizeof f->path, "%s", path);
 f->handle = 0;
 if (pf->ufs_open(f->path, 0, 0, &f->handle)) { f->open = 0; return -1; }
 f->open = 1;
 f->pos = 0;
 f->unverified = 0;
 f->cache_len = 0;
 return 0;
}
static void sr_pgs_file_close(struct sr_pgs_file *f) {
 if (f->open && sr_pgs_pf && sr_pgs_pf->ufs_close) sr_pgs_pf->ufs_close(f->handle);
 f->open = 0;
 free(f->cache);
 f->cache = 0;
 f->cache_len = 0;
}
/* Raw read at the handle's position into dst; returns bytes read, -1 error. */
static long sr_pgs_file_raw(struct sr_pgs_file *f, uint8_t *dst, uint32_t n) {
 uint64_t got = 0;
 if (sr_pgs_pf->ufs_read(f->handle, dst, n, &got) || got > n) return -1;
 f->pos += got;
 f->bytes += got;
 return (long)got;
}
/* Puts the handle at off: reads through short forward gaps, else UFS_Seek
 * (until a sought read fails verification), else reopen and read through. */
static int sr_pgs_file_position(struct sr_pgs_file *f, uint64_t off) {
 if (off == f->pos) return 0;
 if (off < f->pos || off - f->pos > SR_PGS_SKIP_LIMIT) {
  if (f->seek >= 0 && sr_pgs_pf->ufs_seek) {
   int64_t np = -1;
   int rc = sr_pgs_pf->ufs_seek(f->handle, (int64_t)off, 0, &np);
   f->seeks++;
   if (!rc && np == (int64_t)off) { f->pos = off; f->unverified = 1; return 0; }
   f->seek = -1;
   sr_pgs_log("ufs seek to %llu not usable (rc %d, pos %lld); reopening instead", (unsigned long long)off, rc, (long long)np);
  }
  if (f->open) sr_pgs_pf->ufs_close(f->handle);
  f->open = 0;
  f->unverified = 0;
  f->reopens++;
  if (sr_pgs_pf->ufs_open(f->path, 0, 0, &f->handle)) return -1;
  f->open = 1;
  f->pos = 0;
 }
 while (f->pos < off) {
  uint64_t left = off - f->pos;
  long r = sr_pgs_file_raw(f, f->cache, left > SR_PGS_CACHE ? SR_PGS_CACHE : (uint32_t)left);
  f->cache_len = 0;
  if (r <= 0) return -1;
 }
 return 0;
}
/* Copies up to n bytes from off; returns the count (short only at end of
 * file) or -1. Data is served from the cache when it holds it. */
static long sr_pgs_file_read(struct sr_pgs_file *f, uint64_t off, uint8_t *dst, uint32_t n) {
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
  if (sr_pgs_file_position(f, at)) return -1;
  {
   long r = sr_pgs_file_raw(f, f->cache, SR_PGS_CACHE);
   if (r < 0) return -1;
   f->cache_off = at;
   f->cache_len = (uint32_t)r;
   if (!r) break;
  }
 }
 return (long)done;
}

/* ---------------------------------------------------------------- screen */
struct sr_pgs_screen {
 void *dpy;
 unsigned long win;
 uint8_t *buf;
 uint32_t address;
 int ucdd, mapped;
 struct pgs_rect shown[PGS_MAX_COMP_OBJECTS];
 unsigned shown_n;
 struct pgs_rect pend[2 * PGS_MAX_COMP_OBJECTS];   /* written but not sent (a commit dropped for a new D), SR_PGS_RECTS at most */
 unsigned pend_n;
 uint16_t map_w, map_h;                 /* canvas size the tables were made for */
 uint64_t written_ms;                   /* last commit: pixels written, updates not yet sent */
 uint16_t col[SR_PGS_SCREEN_W], row[SR_PGS_SCREEN_H];
 uint32_t owner, tickets;               /* the owner's ticket (0: no window); the ticket counter
                                           */
};
static struct sr_pgs_screen sr_pgs_scr;
static uint32_t sr_pgs_scr_live;        /* atomic: the owner's ticket while its session is live, 0 once its Stop revoked it */
static uint32_t sr_pgs_tkt;             /* atomic: PGS's ticket (the engine's, kept across a restart) */
static pthread_mutex_t sr_pgs_screen_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile uint32_t sr_pgs_x_errors;
static int sr_pgs_x_error(void *dpy, void *event) { (void)dpy; (void)event; __atomic_add_fetch(&sr_pgs_x_errors, 1, __ATOMIC_RELAXED); return 0; }

static void sr_pgs_screen_fill(struct sr_pgs_screen *s, struct pgs_rect r) {
 uint32_t y;
 for (y = r.y; y < (uint32_t)r.y + r.h && y < SR_PGS_SCREEN_H; y++) {
  uint32_t *p = (uint32_t *)(void *)(s->buf + (size_t)y * SR_PGS_PITCH);
  uint32_t x;
  for (x = r.x; x < (uint32_t)r.x + r.w && x < SR_PGS_SCREEN_W; x++) p[x] = 0;
 }
}
static void sr_pgs_screen_clear_all(struct sr_pgs_screen *s) {
 struct pgs_rect all = {0, 0, SR_PGS_SCREEN_W, SR_PGS_SCREEN_H};
 sr_pgs_screen_fill(s, all);
}

/* screen_lock held. Creates the window over UCDD 0x333 (not yet mapped). */
static int sr_pgs_screen_open(struct sr_pgs_screen *s) {
 const struct sr_pgs_platform *pf = sr_pgs_pf;
 uint32_t info[16];
 int rc;
 if (s->dpy) return 0;
 if (!pf || !pf->x_open || !pf->x_create || !pf->x_buffer || !pf->ucdd_map || !pf->ucdd_info || !pf->buffer) return -1;
 /* Native ESL installs its handler on each Open; without one, Xlib's default
  * exits the process on any X error. Ours only counts. */
 if (pf->x_handler) pf->x_handler((void *)sr_pgs_x_error);
 s->dpy = pf->x_open(":0.9");
 if (!s->dpy) { sr_pgs_log("XOpenDisplay(:0.9) failed"); return -1; }
 s->win = pf->x_create(s->dpy, pf->x_root(s->dpy), 0, 0, SR_PGS_SCREEN_W, SR_PGS_SCREEN_H, 0, 0, 0xffffff00ul);
 if (!s->win) { sr_pgs_log("XCreateSimpleWindow 1920x1080 failed"); goto fail; }
 pf->x_layer(s->dpy, s->win, 0);
 if ((rc = pf->ucdd_map(SR_PGS_UCDD_ID)) != 0) { sr_pgs_log("UCDD_Map_Mem(0x333) failed %d", rc); goto fail; }
 s->ucdd = 1;
 memset(info, 0, sizeof info);
 if ((rc = pf->ucdd_info(SR_PGS_UCDD_ID, info)) != 0 || info[1] == 3) {
  sr_pgs_log("UCDD_Get_MemInfo(0x333) failed %d type %u", rc, info[1]);
  goto fail;
 }
 sr_pgs_log("UCDD 0x333 P=%08x V=%08x S=%u", info[2], info[3], info[4]);
 /* The buffer address is what native passes both to XdxSetWindowBuffer and,
  * through its identity memtrans check, to TiCreatePixmap. */
 if (info[4] < SR_PGS_BUFFER_BYTES || (info[2] & 3u)) {
  sr_pgs_log("UCDD 0x333 is smaller than 1920x1080x4; PGS needs the full buffer");
  goto fail;
 }
 s->address = info[2];
 s->buf = pf->buffer(info[2]);
 if (!s->buf) { sr_pgs_log("UCDD 0x333 address %08x unusable", info[2]); goto fail; }
 rc = pf->x_buffer(s->dpy, s->win, 0, s->address, (int)SR_PGS_PITCH, (int)SR_PGS_SCREEN_W, (int)SR_PGS_SCREEN_H);
 sr_pgs_log("XdxSetWindowBuffer 1920x1080 pitch 7680 -> %d", rc);
 sr_pgs_screen_clear_all(s);
 s->mapped = 0;
 s->shown_n = 0;
 if (pf->x_sync) pf->x_sync(s->dpy, 0);
 return 0;
fail:                                   /* no latch here: the engine that claimed keeps its own (PGS: its session) */
 if (s->win && pf->x_destroy) pf->x_destroy(s->dpy, s->win);
 s->win = 0;
 if (s->ucdd && pf->ucdd_unmap) pf->ucdd_unmap(SR_PGS_UCDD_ID);
 s->ucdd = 0;
 if (pf->x_close) pf->x_close(s->dpy);
 s->dpy = 0;
 s->buf = 0;
 return -1;
}

/* screen_lock held. Clears the whole buffer (the native window later starts
 * at its first byte), unmaps and releases everything. */
static void sr_pgs_screen_close(struct sr_pgs_screen *s) {
 const struct sr_pgs_platform *pf = sr_pgs_pf;
 s->owner = 0; s->pend_n = 0;           /* nobody owns it; no damage survives the window */
 if (!s->dpy) return;
 if (s->buf) sr_pgs_screen_clear_all(s);
 if (s->mapped && pf->x_unmap) pf->x_unmap(s->dpy, s->win);
 if (pf->x_destroy) pf->x_destroy(s->dpy, s->win);
 if (pf->x_sync) pf->x_sync(s->dpy, 0);
 if (pf->x_close) pf->x_close(s->dpy);
 if (s->ucdd && pf->ucdd_unmap) pf->ucdd_unmap(SR_PGS_UCDD_ID);
 memset(s->shown, 0, sizeof s->shown);
 s->shown_n = 0;
 s->dpy = 0; s->win = 0; s->buf = 0; s->ucdd = 0; s->mapped = 0;
 s->map_w = s->map_h = 0;
}
/* The window's owner, sr_pgs_screen_lock
 * held. A claim is the only way to open: ours already -> 0; owned by a live
 * ticket -> -EBUSY (that engine closes it first); an orphan (its owner
 * stopped) is closed; then it is opened under a new ticket. */
static int sr_scr_claim(uint32_t *tkt, int (*hold)(void *), void (*release)(void *), void *ctx) {
 struct sr_pgs_screen *s = &sr_pgs_scr;
 uint32_t t = __atomic_load_n(tkt, __ATOMIC_ACQUIRE);
 if (t && s->dpy && s->owner == t) return 0;
 if (s->dpy && s->owner && __atomic_load_n(&sr_pgs_scr_live, __ATOMIC_ACQUIRE) == s->owner) return -EBUSY;
 if (s->dpy) sr_pgs_screen_close(s);
 if (sr_pgs_screen_open(s)) return -1;   /* its XSync outside any control lock */
 /* set up: the session revalidated under its control lock, and the ticket
  * published under it, so a Stop during the opening XSync either revokes
  * this ticket or makes the candidate go */
 if (hold && !hold(ctx)) { sr_pgs_screen_close(s); return -EPIPE; }
 if (!++s->tickets) s->tickets = 1;
 s->owner = s->tickets;
 __atomic_store_n(tkt, s->owner, __ATOMIC_RELEASE);
 __atomic_store_n(&sr_pgs_scr_live, s->owner, __ATOMIC_RELEASE);
 if (release) release(ctx);
 return 0;
}
/* The owner's Stop, first (its control lock held): no publication after this. */
static void sr_scr_revoke(uint32_t tkt) {
 if (tkt) __atomic_compare_exchange_n(&sr_pgs_scr_live, &tkt, 0u, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
/* The owner's close (screen lock held): only its own window. */
static void sr_scr_close(uint32_t *tkt) {
 uint32_t t = __atomic_load_n(tkt, __ATOMIC_ACQUIRE);
 if (t && sr_pgs_scr.owner == t) sr_pgs_screen_close(&sr_pgs_scr);
 sr_scr_revoke(t);                       /* its live ticket goes with it */
 __atomic_store_n(tkt, 0u, __ATOMIC_RELEASE);
}
/* The ticket owns the window and is live (screen lock held). */
static int sr_scr_mine(uint32_t tkt) {
 return tkt && sr_pgs_scr.dpy && sr_pgs_scr.owner == tkt && __atomic_load_n(&sr_pgs_scr_live, __ATOMIC_ACQUIRE) == tkt;
}

/* Canvas -> screen tables for nearest-neighbour scaling of SD/720p canvases. */
static void sr_pgs_screen_tables(struct sr_pgs_screen *s, uint16_t w, uint16_t h) {
 uint32_t i;
 if (s->map_w == w && s->map_h == h) return;
 for (i = 0; i < SR_PGS_SCREEN_W; i++) s->col[i] = (uint16_t)sr_pgs_udiv(i * w, SR_PGS_SCREEN_W);
 for (i = 0; i < SR_PGS_SCREEN_H; i++) s->row[i] = (uint16_t)sr_pgs_udiv(i * h, SR_PGS_SCREEN_H);
 s->map_w = w;
 s->map_h = h;
}
static struct pgs_rect sr_pgs_to_screen(uint16_t cw, uint16_t ch, struct pgs_rect r) {
 struct pgs_rect o;
 uint32_t x0, y0, x1, y1;
 if (cw == SR_PGS_SCREEN_W && ch == SR_PGS_SCREEN_H) return r;
 x0 = sr_pgs_udiv((uint32_t)r.x * SR_PGS_SCREEN_W, cw);
 y0 = sr_pgs_udiv((uint32_t)r.y * SR_PGS_SCREEN_H, ch);
 x1 = sr_pgs_udiv(((uint32_t)r.x + r.w) * SR_PGS_SCREEN_W + cw - 1, cw);
 y1 = sr_pgs_udiv(((uint32_t)r.y + r.h) * SR_PGS_SCREEN_H + ch - 1, ch);
 if (x1 > SR_PGS_SCREEN_W) x1 = SR_PGS_SCREEN_W;
 if (y1 > SR_PGS_SCREEN_H) y1 = SR_PGS_SCREEN_H;
 o.x = (uint16_t)x0; o.y = (uint16_t)y0; o.w = (uint16_t)(x1 - x0); o.h = (uint16_t)(y1 - y0);
 return o;
}
/* Straight-alpha ARGB with the text level applied to the colour, not the alpha. */
static void sr_pgs_palette(const struct pgs_frame *f, unsigned level, uint32_t argb[256]) {
 unsigned i;
 pgs_palette_to_argb32(f->palette, argb, pgs_matrix_for_size(f->width, f->height));
 if (level >= 255) return;
 for (i = 0; i < 256; i++) {
  uint32_t p = argb[i], k = level * 257u, r = (p >> 16) & 255u, g = (p >> 8) & 255u, b = p & 255u;
  r = (r * k + 32768u) >> 16; g = (g * k + 32768u) >> 16; b = (b * k + 32768u) >> 16;
  argb[i] = (p & 0xff000000u) | (r << 16) | (g << 8) | b;
 }
}
static void sr_pgs_expand(struct sr_pgs_screen *s, const struct pgs_frame *f, const uint32_t *argb,
                          struct pgs_rect r) {
 uint32_t x, y;
 int same = f->width == SR_PGS_SCREEN_W && f->height == SR_PGS_SCREEN_H;
 if (!same) sr_pgs_screen_tables(s, f->width, f->height);
 for (y = r.y; y < (uint32_t)r.y + r.h && y < SR_PGS_SCREEN_H; y++) {
  uint32_t *dst = (uint32_t *)(void *)(s->buf + (size_t)y * SR_PGS_PITCH);
  uint32_t cy = same ? y : s->row[y];
  const uint8_t *src;
  if (cy >= f->height) continue;
  src = f->pixels + (size_t)cy * f->stride;
  if (same)
   for (x = r.x; x < (uint32_t)r.x + r.w && x < SR_PGS_SCREEN_W; x++) dst[x] = argb[src[x]];
  else
   for (x = r.x; x < (uint32_t)r.x + r.w && x < SR_PGS_SCREEN_W; x++) {
    uint32_t cx = s->col[x];
    dst[x] = cx < f->width ? argb[src[cx]] : 0;
   }
 }
}
static struct pgs_rect sr_pgs_union(struct pgs_rect a, struct pgs_rect b) {
 uint32_t x0, y0, x1, y1;
 if (!a.w || !a.h) return b;
 if (!b.w || !b.h) return a;
 x0 = a.x < b.x ? a.x : b.x; y0 = a.y < b.y ? a.y : b.y;
 x1 = (uint32_t)a.x + a.w > (uint32_t)b.x + b.w ? (uint32_t)a.x + a.w : (uint32_t)b.x + b.w;
 y1 = (uint32_t)a.y + a.h > (uint32_t)b.y + b.h ? (uint32_t)a.y + a.h : (uint32_t)b.y + b.h;
 a.x = (uint16_t)x0; a.y = (uint16_t)y0; a.w = (uint16_t)(x1 - x0); a.h = (uint16_t)(y1 - y0);
 return a;
}

/* At most SR_PGS_RECTS rectangles; overlapping ones are merged so no pixel is
 * sent twice; a full list takes the new one into its first rectangle (never
 * past the end: a dropped commit can leave four pending). */
#define SR_PGS_RECTS (2u * PGS_MAX_COMP_OBJECTS)
static int sr_pgs_rect_overlap(struct pgs_rect a, struct pgs_rect b) { return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h; }
static unsigned sr_pgs_rects_add(struct pgs_rect *list, unsigned n, struct pgs_rect r) {
 unsigned i;
 int merged = 1;
 if (!r.w || !r.h) return n;
 for (i = 0; i < n; i++) if (sr_pgs_rect_overlap(list[i], r)) { list[i] = sr_pgs_union(list[i], r); break; }
 if (i == n) { if (n < SR_PGS_RECTS) { list[n++] = r; return n; } list[0] = sr_pgs_union(list[0], r); }
 while (merged) {               /* a merge can make two others overlap */
  unsigned a, b;
  merged = 0;
  for (a = 0; a < n && !merged; a++)
   for (b = a + 1; b < n && !merged; b++)
    if (sr_pgs_rect_overlap(list[a], list[b])) { list[a] = sr_pgs_union(list[a], list[b]); list[b] = list[--n]; merged = 1; }
 }
 return n;
}

/* screen_lock held. Writes frame f (or nothing when f is 0) into the buffer:
 * the areas shown before are cleared, the new object areas expanded. Then
 * one XdxUpdateWindow per changed area and a flush (the request is on its
 * way when this returns). The caller syncs. The window is mapped here only
 * if the scheduler did not map it ahead. Returns the number of areas sent. */
static int sr_pgs_commit_lock(uint32_t gen, uint32_t sync_gen);
static void sr_pgs_commit_unlock(uint32_t gen);
static int sr_pgs_screen_commit(struct sr_pgs_screen *s, const struct pgs_frame *f, unsigned level, int64_t send_at, uint32_t gen, uint32_t sync_gen) {
 const struct sr_pgs_platform *pf = sr_pgs_pf;
 struct pgs_rect next[PGS_MAX_COMP_OBJECTS], send[2 * PGS_MAX_COMP_OBJECTS];
 unsigned n = 0, k = 0, i;
 uint32_t argb[256];
 if (f && !f->empty)
  for (i = 0; i < f->object_count && i < PGS_MAX_COMP_OBJECTS; i++)
   if (f->objects[i].drawn) next[n++] = sr_pgs_to_screen(f->width, f->height, f->objects[i].area);
 if (!n && !s->shown_n && !s->pend_n) return 0;
 if (!s->dpy) { s->shown_n = 0; s->pend_n = 0; return 0; }   /* no window (never opened here: a claim is the only opener) */
 for (i = 0; i < s->pend_n; i++) k = sr_pgs_rects_add(send, k, s->pend[i]);
 s->pend_n = 0;
 for (i = 0; i < s->shown_n; i++) { sr_pgs_screen_fill(s, s->shown[i]); k = sr_pgs_rects_add(send, k, s->shown[i]); }
 if (n) {
  sr_pgs_palette(f, level, argb);
  for (i = 0; i < n; i++) { sr_pgs_expand(s, f, argb, next[i]); k = sr_pgs_rects_add(send, k, next[i]); }
 }
 for (i = 0; i < n; i++) s->shown[i] = next[i];
 s->shown_n = n;
 if (sr_pgs_compose_hook) sr_pgs_compose_hook();
 /* Vsync aim: the pixels are written ahead, the update goes out just after
  * the vsync before the target one (the server shows the window buffer on
  * an update, as native Present after Render). Compose time then never
  * eats the frame the server has for the update, even at 60 Hz. */
 s->written_ms = sr_pgs_ms();
 if (send_at > (int64_t)s->written_ms) sr_pgs_sleep_ms((unsigned)(send_at - (int64_t)s->written_ms));
 /* a D change (or a stop) while composing or waiting: this frame was planned
  * for the old D and is not sent; its regions go with the next update */
 /* the control lock from this check to the flush: a new D (or a stop) is
  * published either before (this frame is dropped) or after it went out,
  * never in between; composing, the wait and the
  * XSync stay outside it */
 if (!sr_pgs_commit_lock(gen, sync_gen)) {
  for (i = 0; i < k; i++) s->pend_n = sr_pgs_rects_add(s->pend, s->pend_n, send[i]);
  return -2;
 }
 if (n && !s->mapped && pf->x_map) { pf->x_map(s->dpy, s->win); s->mapped = 1; }
 for (i = 0; i < k && pf->x_update; i++) {
  struct { int16_t x, y; uint16_t w, h; } rect;   /* XRectangle, as 0x21828 builds it */
  rect.x = (int16_t)send[i].x; rect.y = (int16_t)send[i].y; rect.w = send[i].w; rect.h = send[i].h;
  pf->x_update(s->dpy, s->win, &rect, 0);
 }
 if (pf->x_flush) pf->x_flush(s->dpy);
 sr_pgs_commit_unlock(gen);
 return (int)k;
}
static void sr_pgs_screen_sync(struct sr_pgs_screen *s) {
 if (s->dpy && sr_pgs_pf->x_sync) sr_pgs_pf->x_sync(s->dpy, 0);
}
/* screen_lock held. Map (transparent until something is drawn) or unmap. */
static void sr_pgs_screen_map(struct sr_pgs_screen *s, int on) {
 const struct sr_pgs_platform *pf = sr_pgs_pf;
 if (!s->dpy || s->mapped == !!on) return;
 if (on && pf->x_map) pf->x_map(s->dpy, s->win);
 if (!on && pf->x_unmap) pf->x_unmap(s->dpy, s->win);
 s->mapped = !!on;
 sr_pgs_screen_sync(s);
}

/* --------------------------------------------------------------- control */
enum { SR_PGS_IDLE, SR_PGS_INDEXING, SR_PGS_READY, SR_PGS_FAILED };
static struct {
 pthread_mutex_t lock;
 uint32_t gen;            /* session generation; changes on start and stop */
 uint32_t seq;            /* any change the worker should look at */
 int want;
 char path[SR_PGS_PATH_BYTES];
 int display, level;
 int32_t sync_ms;                 /* D (sub_sync.h): subtitle PTS = media PTS + D */
 int clock_valid;
 uint64_t clock_ticks;    /* 45 kHz media time ... */
 uint64_t clock_stamp;    /* ... read at this monotonic ms */
 int clock_playing;       /* precise samples advancing at about real time */
 uint32_t redraw;
 /* worker -> backend */
 int state;
 uint32_t sets, shown_pts;
 /* the native sample itself (clock_ticks above is the estimate) */
 uint64_t clock_raw;      /* 45 kHz value of the latest sample */
 uint64_t clock_raw_at;   /* monotonic ms of the sample where it last changed */
 uint64_t clock_arrived;  /* monotonic ms the latest new sample arrived */
 uint32_t clock_raw_half; /* arrival - stamp of the sample where the value last changed (its query, at most) */
 uint32_t clock_late_min, clock_late_max;   /* ms from a sample's stamp to its arrival, since the last timed commit */
 int64_t clock_low[256];  /* lower bounds of (media - monotonic) in 45 kHz ticks, newest samples */
 unsigned clock_nlow, clock_ilow;
 uint32_t sync_gen;       /* +1 on every change of D (and start): a frame planned for another D is not sent */
 int line_ready;          /* the index is complete and in PTS order: line now can work (sr_pgs_engine_now) */
 uint32_t failed_gen;     /* the session that failed for good (its window or its file; 0 none): sr_pgs_engine_now */
 int fail_code;           /* UB_ENGINE_FAIL_* of failed_gen (sub_sync.h) */
 uint32_t ready_gen;      /* the session whose file was opened and accepted (ub_engine_now.ready) */
} sr_pgs_ctl = {.lock = PTHREAD_MUTEX_INITIALIZER, .level = 255, .clock_late_min = 0xffffffffu};
static struct ub_precision_wake sr_pgs_wake = {-1, 0};
static volatile uint32_t sr_pgs_thread_state;   /* 0 none, 1 starting, 2 running */

static void sr_pgs_changed_locked(void) { sr_pgs_ctl.seq++; }
static void sr_pgs_kick(void) { ub_precision_wake_signal(&sr_pgs_wake); }
/* The publication lock: a new session, a stop and a new D are published
 * under it (then under the control lock), and a commit holds it from its
 * check to its flush, so none of them falls between. The clock and the display state keep the control lock alone and
 * never wait for an X send. Order: screen lock, publication lock, control
 * lock; stop drops it before it takes the screen lock. */
static pthread_mutex_t sr_pgs_pub_lock = PTHREAD_MUTEX_INITIALIZER;
/* A commit planned for session gen and D generation sync_gen may go out: 1
 * with the publication lock held until sr_pgs_commit_unlock (map, updates,
 * flush: short X requests, no wait), 0 without it. gen 0: no check. */
static int sr_pgs_commit_lock(uint32_t gen, uint32_t sync_gen) {
 int ok;
 if (!gen) return 1;
 pthread_mutex_lock(&sr_pgs_pub_lock);
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 ok = sr_pgs_ctl.gen == gen && sr_pgs_ctl.want && sr_pgs_ctl.sync_gen == sync_gen;
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 if (!ok) pthread_mutex_unlock(&sr_pgs_pub_lock);
 return ok;
}
static void sr_pgs_commit_unlock(uint32_t gen) { if (gen) pthread_mutex_unlock(&sr_pgs_pub_lock); }

static void sr_pgs_set_display(int on) {
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 if (sr_pgs_ctl.display != !!on) { sr_pgs_ctl.display = !!on; sr_pgs_changed_locked(); }
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 sr_pgs_kick();
}
static void sr_pgs_set_level(unsigned level) {
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 if (level > 255) level = 255;
 if (sr_pgs_ctl.level != (int)level) { sr_pgs_ctl.level = (int)level; sr_pgs_changed_locked(); }
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 sr_pgs_kick();
}
/* D's owner: once D is set in ms, the whole-second calls (the Set_Attr
 * record's attrs[4]) are not D any more. */
static uint32_t sr_pgs_sync_owned;   /* under sr_pgs_ctl.lock */
/* D in ms (clamped to +-5 min). A change is a new D generation: the worker
 * chooses the set anew without the early-show tolerance, and a negative
 * subtitle time clears the screen. */
/* lock held: D changes (a new D generation, never 0) */
static void sr_pgs_sync_locked(int32_t d) {
 if (sr_pgs_ctl.sync_ms == d) return;
 sr_pgs_ctl.sync_ms = d;
 if (!++sr_pgs_ctl.sync_gen) sr_pgs_ctl.sync_gen = 1;
 sr_pgs_changed_locked();
}
__attribute__((unused)) static void sr_pgs_set_sync_ms(int64_t ms) {   /* the D owner's call (backend.c) */
 pthread_mutex_lock(&sr_pgs_pub_lock);
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 sr_pgs_sync_owned = 1;
 sr_pgs_sync_locked(ub_sync_clamp_ms(ms));
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 pthread_mutex_unlock(&sr_pgs_pub_lock);
 sr_pgs_kick();
}
/* the whole-second form (D = 1000 * seconds) until D has an owner */
/* Retired whole-second entry: see ub_text_start. */
__attribute__((unused)) static void sr_pgs_set_sync(int seconds) {
 pthread_mutex_lock(&sr_pgs_pub_lock);
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 if (!sr_pgs_sync_owned) sr_pgs_sync_locked(ub_sync_from_seconds(seconds));
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 pthread_mutex_unlock(&sr_pgs_pub_lock);
 sr_pgs_kick();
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
 * The native time steps once per output frame (at 24p: every commit
 * started 33-39 ms before its due time, one 41.7 ms frame after the step
 * before it plus delivery, whatever its plan). With samples every ~20 ms,
 * every other sample at 24p repeats the last value: that is not a stall
 * while it is within one frame (SR_PGS_CLOCK_HOLD_MS), so playback and the
 * worker's planned wake go on.
 *
 * The estimate. A stepped sample lies up to one step behind the true time,
 * and its stamp is the middle of a query that can take tens of ms: the read
 * happened anywhere in it, at the latest when the sample arrived (on the player:
 * 0-78 ms after the stamp). So ticks - arrival is a lower bound of the media
 * clock's offset, whatever the step and the query did, and the highest bound
 * of the newest SR_PGS_CLOCK_WINDOW samples is kept: it never runs ahead,
 * and it is tight as soon as one sample was read just after a step and came
 * back quickly (or at once, if the reply waits for the frame tick that
 * steps the clock). An upper bound (one step and a query earlier) would
 * close the estimate from the other side only if reads fell anywhere in the
 * query; if they fall on the tick, the middle of the two runs half a step
 * ahead, as the player shows. (The highest offset the stamps themselves
 * allow runs ~15 ms ahead: every set aimed ~20 ms, half a 24p frame, from
 * its due time.) A sample far behind the estimate (a seek
 * back, a slowdown), a stall or a pause starts the window afresh. */
#define SR_PGS_CLOCK_HOLD_MS 100u
#define SR_PGS_CLOCK_CARRY_MS 1000u   /* samples further apart than this start afresh */
#define SR_PGS_CLOCK_WINDOW 256u      /* samples whose bounds are kept (~6-10 s; 50 ppm drift < 0.5 ms) */
static void sr_pgs_clock(uint64_t ticks, uint64_t stamp, int precise) {
 int changed, fresh, was;
 uint64_t est = ticks;
 uint64_t arrived = sr_pgs_ms();
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 /* The backend hands its latest sample over again on every pass of its
  * loop: one already seen (or an older one) says nothing new. Taken as
  * fresh before, a repeated stamp stopped playback until the next new
  * sample, so every early commit waited for one (on the player: sample 0-3 ms old at
  * every commit, sent up to +26 ms from plan). */
 if (precise && sr_pgs_ctl.clock_valid && stamp <= sr_pgs_ctl.clock_stamp) {
  pthread_mutex_unlock(&sr_pgs_ctl.lock);
  return;
 }
 sr_pgs_ctl.clock_arrived = arrived;
 if (precise && arrived >= stamp && arrived - stamp < 10000) {
  uint32_t late = (uint32_t)(arrived - stamp);
  if (late < sr_pgs_ctl.clock_late_min) sr_pgs_ctl.clock_late_min = late;
  if (late > sr_pgs_ctl.clock_late_max) sr_pgs_ctl.clock_late_max = late;
 }
 /* read at the latest on arrival (a clock not shared with the stamp's, as
  * in a test, counts as read at the stamp) */
 if (arrived < stamp || arrived - stamp > SR_PGS_CLOCK_CARRY_MS) arrived = stamp;
 changed = !sr_pgs_ctl.clock_valid || sr_pgs_ctl.clock_raw != ticks;
 fresh = precise && sr_pgs_ctl.clock_valid && stamp > sr_pgs_ctl.clock_stamp;
 was = sr_pgs_ctl.clock_playing;
 if (!fresh) sr_pgs_ctl.clock_playing = 0;
 else {
  /* advancing at about real time, between stamps that are each up to half a
   * query from the read (on the player: queries up to ~80 ms) */
  uint64_t since = stamp - sr_pgs_ctl.clock_raw_at, real = since * 45u,
           slack = ((uint64_t)(arrived - stamp) + sr_pgs_ctl.clock_raw_half) * 45u;
  if (changed)
   sr_pgs_ctl.clock_playing = since <= SR_PGS_CLOCK_CARRY_MS && ticks > sr_pgs_ctl.clock_raw &&
    ticks - sr_pgs_ctl.clock_raw + slack >= real / 2 && ticks - sr_pgs_ctl.clock_raw <= real * 2 + 900 + 2 * slack;
  else if (since > SR_PGS_CLOCK_HOLD_MS) sr_pgs_ctl.clock_playing = 0;
  /* the window goes on only over continuous playback */
  if (!(was && sr_pgs_ctl.clock_playing && stamp - sr_pgs_ctl.clock_stamp <= SR_PGS_CLOCK_CARRY_MS &&
        ticks + SR_PGS_CLOCK_HOLD_MS * 45u >= sr_pgs_ctl.clock_ticks + (stamp - sr_pgs_ctl.clock_stamp) * 45u))
   sr_pgs_ctl.clock_nlow = 0;
  if (sr_pgs_ctl.clock_playing) {
   int64_t best = INT64_MIN;
   unsigned i;
   sr_pgs_ctl.clock_low[sr_pgs_ctl.clock_ilow] = (int64_t)ticks - (int64_t)arrived * 45;
   sr_pgs_ctl.clock_ilow = (sr_pgs_ctl.clock_ilow + 1) % SR_PGS_CLOCK_WINDOW;
   if (sr_pgs_ctl.clock_nlow < SR_PGS_CLOCK_WINDOW) sr_pgs_ctl.clock_nlow++;
   for (i = 0; i < sr_pgs_ctl.clock_nlow; i++) {
    int64_t l = sr_pgs_ctl.clock_low[(sr_pgs_ctl.clock_ilow + SR_PGS_CLOCK_WINDOW - 1 - i) % SR_PGS_CLOCK_WINDOW];
    if (l > best) best = l;
   }
   if (best + (int64_t)stamp * 45 > 0) est = (uint64_t)(best + (int64_t)stamp * 45);
  }
 }
 if (!fresh || !sr_pgs_ctl.clock_playing) sr_pgs_ctl.clock_nlow = 0;
 if (changed || !fresh) { sr_pgs_ctl.clock_raw_at = stamp; sr_pgs_ctl.clock_raw_half = (uint32_t)(arrived - stamp); }
 sr_pgs_ctl.clock_raw = ticks;
 if (!sr_pgs_ctl.clock_valid || est != sr_pgs_ctl.clock_ticks || sr_pgs_ctl.clock_stamp != stamp) {
  sr_pgs_ctl.clock_valid = 1;
  sr_pgs_ctl.clock_ticks = est;
  sr_pgs_ctl.clock_stamp = stamp;
  sr_pgs_changed_locked();
 }
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 if (changed) sr_pgs_kick();
}

/* ------------------------------------------------- firmware output rate */
/* MOC_HDMIOUT_FrameRate (key 0x9b): 1 50 Hz, 2 60 Hz (59.94 or 60), 3 23.976 Hz, 4 24.000 Hz (apl_dispsrv's own
 * log of it, switch at 0x19bdb2). Read by the host's output-profile observer on its own thread
 * (hosts/bdplay/output_observer.h), never here; PGS reads its snapshot through the platform. Only a prior:
 * completions must still fit it. */
#define SR_PGS_MOC_FRESH_MS 3000u
#define SR_PGS_NO_MOC_FILE "/tmp/ub820_pgs_nomoc"   /* present at the observer's start: FrameRate never read */
static const char *sr_pgs_moc_name(int code) {
 switch (code) {
 case 1: return "50 Hz"; case 2: return "60 Hz"; case 3: return "23.976 Hz"; case 4: return "24 Hz";
 default: return "unknown";
 }
}
/* Rates allowed by a FrameRate value: bit i = sr_vsg_rates[i] (vsync_grid.h); 0 = no prior. */
static unsigned sr_pgs_moc_mask(int code) {
 switch (code) {
 case 1: return 1u << 4; case 2: return 1u << 5 | 1u << 6; case 3: return 1u << 0; case 4: return 1u << 1;
 default: return 0;
 }
}
/* The current FrameRate value, 0 when unknown or older than SR_PGS_MOC_FRESH_MS (aged here, by the reader). */
static int sr_pgs_moc_now(void) {
 struct ub_output_snap o;
 if (!sr_pgs_pf || !sr_pgs_pf->output || sr_pgs_pf->output(&o) || !o.rate_valid || !o.rate_code ||
     (uint32_t)sr_pgs_ms() - o.rate_at_ms > SR_PGS_MOC_FRESH_MS) return 0;
 return (int)o.rate_code;
}

/* The reference runs inline on the test's thread: no worker thread. */
static int sr_pgs_thread_create(void) { return 0; }


/* Starts (or restarts) a session on path. display/level/sync are the values
 * in effect now. The worker opens, indexes and shows it. */
static int sr_pgs_start_d(const char *path, int display, unsigned level, int32_t sync_ms, int legacy) {
 if (!sr_pgs_pf) return -1;
 if (sr_pgs_wake.fd < 0) ub_precision_wake_init(&sr_pgs_wake);
 pthread_mutex_lock(&sr_pgs_pub_lock);
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 snprintf(sr_pgs_ctl.path, sizeof sr_pgs_ctl.path, "%s", path);
 if (!++sr_pgs_ctl.gen) sr_pgs_ctl.gen = 1;
 sr_pgs_ctl.want = 1;
 sr_pgs_ctl.display = !!display;
 sr_pgs_ctl.level = level > 255 ? 255 : (int)level;
 if (!legacy) sr_pgs_sync_owned = 1;        /* a start in ms is D's owner's */
 if (!legacy || !sr_pgs_sync_owned) sr_pgs_ctl.sync_ms = ub_sync_clamp_ms(sync_ms);
 if (!++sr_pgs_ctl.sync_gen) sr_pgs_ctl.sync_gen = 1;
 sr_pgs_ctl.clock_valid = 0;
 sr_pgs_ctl.state = SR_PGS_INDEXING;
 sr_pgs_ctl.line_ready = 0;
 sr_pgs_ctl.sets = 0;
 sr_pgs_changed_locked();
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 pthread_mutex_unlock(&sr_pgs_pub_lock);
 sr_pgs_log("start %s display=%d level=%u sync=%d ms", path, display, level, (int)ub_sync_clamp_ms(sync_ms));
 if (sr_pgs_thread_create()) { sr_pgs_log("worker thread could not start"); return -1; }
 sr_pgs_kick();
 return 0;
}
/* D in ms from its owner */
__attribute__((unused)) static int sr_pgs_start_ms(const char *path, int display, unsigned level, int32_t sync_ms) { return sr_pgs_start_d(path, display, level, sync_ms, 0); }
/* the whole-second form: D = 1000 * sync_s until D has an owner, then the owner's D */
__attribute__((unused)) static int sr_pgs_start(const char *path, int display, unsigned level, int sync_s) {   /* retired, as ub_text_start */ return sr_pgs_start_d(path, display, level, ub_sync_from_seconds(sync_s), 1); }
/* Ends the session and takes the window down before returning, from any
 * thread (native Close, Open, a new selection). The worker frees the file,
 * index and decoder memory on its next step. */
/* Stop in two halves (the tests put the first one inside an XSync): the
 * session ends and PGS's ticket is revoked under the control lock, then the
 * window it owns is closed under the screen lock. */
static int sr_pgs_stop_begin(void) {
 int had;
 pthread_mutex_lock(&sr_pgs_pub_lock);
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 had = sr_pgs_ctl.want;
 if (!++sr_pgs_ctl.gen) sr_pgs_ctl.gen = 1;
 sr_pgs_ctl.want = 0;
 sr_scr_revoke(__atomic_load_n(&sr_pgs_tkt, __ATOMIC_ACQUIRE));   /* nothing PGS publishes after this */
 sr_pgs_ctl.clock_valid = 0;
 sr_pgs_ctl.state = SR_PGS_IDLE;
 sr_pgs_ctl.line_ready = 0;
 sr_pgs_changed_locked();
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 pthread_mutex_unlock(&sr_pgs_pub_lock);   /* before the screen lock (the order above) */
 return had;
}
static void sr_pgs_stop_finish(int had, const char *why) {
 pthread_mutex_lock(&sr_pgs_screen_lock);
 sr_scr_close(&sr_pgs_tkt);                /* its own window only */
 pthread_mutex_unlock(&sr_pgs_screen_lock);
 if (had) sr_pgs_log("stop (%s)", why);
 sr_pgs_kick();
}
static void sr_pgs_stop(const char *why) { sr_pgs_stop_finish(sr_pgs_stop_begin(), why); }

/* ---------------------------------------------------------------- worker */
struct sr_pgs_session {
 uint32_t gen;
 int index_ok;                    /* the scan reached the end of the file (not a read error or a limit) */
 int index_unreadable;            /* a read error before any display set: FAIL_FILE for the session */
 int win_failed;                  /* this session's window could not be opened: not tried again (its own latch) */
 int32_t sync_gen_ms;             /* the D generation the set was last chosen with */
 int sync_fresh;                  /* D changed: choose without the early-show tolerance */
 struct sr_pgs_file scan_f, play_f;
 struct pgs_scanner scanner;
 int index_done;
 struct pgs_index_entry *idx;
 uint32_t *wh;                    /* each set's canvas size (PCS width << 16 | height; SR_PGS_WH_UNKNOWN), for line now */
 uint64_t pcs_at;                 /* the last PCS body the scanner read (its first 4 bytes: the canvas size) */
 uint32_t pcs_wh;
 size_t n, cap;
 struct pgs_reader *reader;
 struct pgs_decoder dec;
 uint8_t *canvas, *arena;
 long cur;                      /* last display set applied, -1 none */
 long staged;                   /* set fed except its END (composed at commit), -1 none */
 uint32_t lead_ms16;            /* expected commit latency, ms x 16 (moving average) */
 uint32_t compose_ms16;         /* decode END + expand before the update is sent, ms x 16 */
 uint64_t unmap_after;          /* nothing shown: unmap at this ms unless a set comes */
 int64_t wake_at;               /* ms the worker planned to wake for the staged set's commit */
 struct sr_pgs_commit { uint32_t set, pts; int64_t due, flush, done, target, plan; } commits[64];   /* target: vsync aimed at, 0 = unlocked; plan: send ms */
 int probed;                    /* vsync probe runs in this session */
 int unpaced_runs;              /* runs stopped because the server did not pace them */
 uint64_t probe_after;          /* no probe run before this ms */
 uint32_t ncommits;             /* total; commits[ncommits % 64] is the next */
 uint32_t shown_serial;
 int shown_display, shown_level;
 uint32_t shown_redraw;
 int have_shown, failed;
 uint64_t index_ms, index_started;
};
static struct sr_pgs_session sr_pgs_sess;

static void sr_pgs_session_end(struct sr_pgs_session *s) {
 if (s->gen && s->index_started)
  sr_pgs_log("session end: %lu sets indexed, %llu+%llu bytes read, %llu reopens, %llu seeks",
             (unsigned long)s->n, (unsigned long long)s->scan_f.bytes, (unsigned long long)s->play_f.bytes,
             (unsigned long long)(s->scan_f.reopens + s->play_f.reopens), (unsigned long long)(s->scan_f.seeks + s->play_f.seeks));
 sr_pgs_file_close(&s->scan_f);
 sr_pgs_file_close(&s->play_f);
 free(s->idx); free(s->wh); free(s->reader); free(s->canvas); free(s->arena);
 memset(s, 0, sizeof *s);
 s->cur = -1;
 s->staged = -1;
}
/* 0 (UB_ENGINE_FAIL_NONE): the file is open, starts with a PGS segment header
 * (or is empty: a valid file without subtitles) and the session's memory is
 * there; else why not (UB_ENGINE_FAIL_*, sub_sync.h). */
static int sr_pgs_session_begin(struct sr_pgs_session *s, uint32_t gen, const char *path) {
 uint64_t t0 = sr_pgs_ms();
 uint8_t magic[2];
 long got;
 sr_pgs_session_end(s);
 s->gen = gen;
 s->index_ok = 0;
 s->cur = -1;
 s->staged = -1;
 s->lead_ms16 = SR_PGS_LEAD_START * 16;
 s->compose_ms16 = 8 * 16;      /* the first compose is cold (11 ms on the player) */
 s->index_started = t0;
 if (sr_pgs_pf->ufs_init) sr_pgs_pf->ufs_init();
 s->canvas = malloc((size_t)PGS_MAX_WIDTH * PGS_MAX_HEIGHT);
 s->arena = malloc(SR_PGS_ARENA);
 s->reader = malloc(sizeof *s->reader);
 if (!s->canvas || !s->arena || !s->reader) { sr_pgs_log("not enough memory for PGS (6.2 MB)"); return UB_ENGINE_FAIL_MEMORY; }
 if (pgs_decoder_init(&s->dec, s->canvas, (size_t)PGS_MAX_WIDTH * PGS_MAX_HEIGHT, PGS_MAX_WIDTH,
                      s->arena, SR_PGS_ARENA, 0) != PGS_OK) return UB_ENGINE_FAIL_MEMORY;
 if (!sr_pgs_pf || !sr_pgs_pf->ufs_open || !sr_pgs_pf->ufs_read || !sr_pgs_pf->ufs_close) { sr_pgs_log("no file calls"); return UB_ENGINE_FAIL_LIBRARY; }
 if (sr_pgs_file_open(&s->scan_f, path) || sr_pgs_file_open(&s->play_f, path)) {
  sr_pgs_log("cannot open %s", path);
  return !s->scan_f.cache || (s->scan_f.open && !s->play_f.cache) ? UB_ENGINE_FAIL_MEMORY : UB_ENGINE_FAIL_FILE;
 }
 /* every display set starts with "PG"; a file that does not is not PGS (the
  * scanner would skip through all of it and index nothing) */
 got = sr_pgs_file_read(&s->scan_f, 0, magic, 2);
 if (got < 0) { sr_pgs_log("cannot read %s", path); return UB_ENGINE_FAIL_FILE; }
 if (got && (got != 2 || magic[0] != 'P' || magic[1] != 'G')) { sr_pgs_log("%s: no PGS segment header at 0", path); return UB_ENGINE_FAIL_PARSE; }
 pgs_scan_init(&s->scanner, 0);
 sr_pgs_log("opened %s", path);
 return UB_ENGINE_FAIL_NONE;
}

/* Index up to SR_PGS_SCAN_SLICE more bytes. */
#define SR_PGS_WH_UNKNOWN 0xffffffffu
/* The canvas size of a set just indexed: the first 4 bytes of its PCS body,
 * kept when the scanner read them (no read of its own). */
static uint32_t sr_pgs_index_wh(const struct sr_pgs_session *s, const struct pgs_index_entry *e) {
 return e->offset + PGS_HEADER_SIZE == s->pcs_at ? s->pcs_wh : SR_PGS_WH_UNKNOWN;
}
static void sr_pgs_index_step(struct sr_pgs_session *s) {
 uint8_t buf[PGS_SCAN_WINDOW];
 uint64_t start_bytes = s->scan_f.bytes;
 while (!s->index_done && s->scan_f.bytes - start_bytes < SR_PGS_SCAN_SLICE) {
  uint64_t off;
  uint32_t want = pgs_scan_want(&s->scanner, &off);
  struct pgs_index_entry e;
  long got;
  if (!want) { s->index_done = 1; s->index_ok = 1; break; }   /* the end of the file: a complete index */
  if (want > sizeof buf) want = sizeof buf;
  got = sr_pgs_file_read(&s->scan_f, off, buf, want);
  if (got < 0) {
   sr_pgs_log("read error while indexing at %llu", (unsigned long long)off);
   s->index_done = 1;
   s->index_unreadable = !s->n;      /* nothing usable: the session failed for its file */
   break;
  }
  if (off == s->scanner.pos + PGS_HEADER_SIZE && got >= 4) {   /* a PCS body: width and height first */
   s->pcs_at = off; s->pcs_wh = (uint32_t)buf[0] << 24 | (uint32_t)buf[1] << 16 | (uint32_t)buf[2] << 8 | buf[3];
  }
  if (pgs_scan_feed(&s->scanner, buf, (size_t)got, &e) == 1) {
   if (s->n == s->cap) {
    size_t cap = s->cap ? s->cap * 2 : 1024;
    struct pgs_index_entry *p;
    uint32_t *w;
    if (cap > SR_PGS_MAX_ENTRIES || !(p = realloc(s->idx, cap * sizeof *p))) {
     sr_pgs_log("index limit reached at %lu display sets", (unsigned long)s->n);
     s->index_done = 1;
     break;
    }
    s->idx = p;
    if (!(w = realloc(s->wh, cap * sizeof *w))) {
     sr_pgs_log("index limit reached at %lu display sets", (unsigned long)s->n);
     s->index_done = 1;
     break;
    }
    s->wh = w;
    s->cap = cap;
   }
   s->wh[s->n] = sr_pgs_index_wh(s, &e);
   s->idx[s->n++] = e;
  }
 }
 if (s->index_done) {
  s->index_ms = sr_pgs_ms() - s->index_started;
  sr_pgs_log("index: %lu display sets, %llu bytes read in %llu ms, resync %u, pts back %u",
             (unsigned long)s->n, (unsigned long long)s->scan_f.bytes, (unsigned long long)s->index_ms,
             s->scanner.resyncs, s->scanner.pts_backwards);
  sr_pgs_file_close(&s->scan_f);
 }
}

/* A sought position did not hold the data the index says is there: this
 * file layer does not seek the way whence 0 was assumed to. Stop seeking and
 * force a reopen, since the handle's real position is unknown. */
static void sr_pgs_file_distrust_seek(struct sr_pgs_file *f) {
 f->seek = -1;
 f->unverified = 0;
 f->cache_len = 0;
 f->pos = ~(uint64_t)0;
 sr_pgs_log("ufs seek gave wrong data; reading through from the start instead");
}

/* Feeds one display set to the decoder; with hold_end its END segment is
 * not fed, so nothing is composed yet (the picture and its palette stay as
 * they are) until sr_pgs_end(). 0 ok, -1 read error. */
static int sr_pgs_feed_set(struct sr_pgs_session *s, size_t i, int hold_end) {
 const struct pgs_index_entry *e = &s->idx[i];
 uint8_t buf[4096];
 uint64_t off = e->offset, end = e->offset + e->length;
 long got = sr_pgs_file_read(&s->play_f, off, buf, 2);
 if ((got != 2 || buf[0] != 'P' || buf[1] != 'G') && s->play_f.unverified) {
  sr_pgs_file_distrust_seek(&s->play_f);
  got = sr_pgs_file_read(&s->play_f, off, buf, 2);
 }
 if (got != 2 || buf[0] != 'P' || buf[1] != 'G') {
  sr_pgs_log("display set %lu: no segment header at %llu", (unsigned long)i, (unsigned long long)off);
  return -1;
 }
 if (s->play_f.unverified) { s->play_f.unverified = 0; if (!s->play_f.seek) { s->play_f.seek = 1; sr_pgs_log("ufs seek verified"); } }
 pgs_reader_init(s->reader, off);
 while (off < end) {
  uint32_t k = end - off > sizeof buf ? (uint32_t)sizeof buf : (uint32_t)(end - off);
  const uint8_t *p = buf;
  size_t left;
  struct pgs_segment seg;
  got = sr_pgs_file_read(&s->play_f, off, buf, k);
  if (got <= 0) return -1;
  left = (size_t)got;
  while (pgs_reader_next(s->reader, &p, &left, &seg) == 1)
   if (!hold_end || seg.type != PGS_SEG_END) (void)pgs_decoder_segment(&s->dec, &seg);
  off += (uint64_t)got;
 }
 return 0;
}
static int sr_pgs_feed(struct sr_pgs_session *s, size_t i) { return sr_pgs_feed_set(s, i, 0); }
/* Composes a staged set: the END segment it was held back from. */
static void sr_pgs_end(struct sr_pgs_session *s) {
 static const uint8_t none[1] = {0};
 struct pgs_segment end;
 memset(&end, 0, sizeof end);
 end.type = PGS_SEG_END;
 end.data = none;
 (void)pgs_decoder_segment(&s->dec, &end);
}

/* Brings the decoder to the display set due at pts. Returns 1 when the
 * decoder's picture changed. */
static int64_t sr_pgs_media_pts(uint64_t ticks, uint64_t stamp, int playing, int32_t sync_ms, uint64_t now);
static int sr_pgs_schedule(struct sr_pgs_session *s, uint32_t pts) {
 size_t start, want, i;
 uint64_t t0;
 if (!s->n) return 0;
 want = pgs_index_find(s->idx, s->n, pts, &start);
 if (want == s->n) {           /* before the first display set */
  if (s->cur < 0) return 0;
  pgs_decoder_reset(&s->dec);
  s->cur = -1;
  s->staged = -1;
  return 1;
 }
 if ((long)want == s->cur) return 0;
 /* A set committed ahead of its PTS (lead, vsync aim) is still current while
  * the clock has not reached it yet: not a backward seek. */
 if (!s->sync_fresh && s->cur >= 0 && (long)want < s->cur && s->idx[s->cur].pts > pts && s->idx[s->cur].pts - pts <= SR_PGS_EARLY_PTS) return 0;
 t0 = sr_pgs_ms();
 if (s->cur >= 0 && (long)want > s->cur && want - (size_t)s->cur <= 8) {
  start = (size_t)s->cur + 1;          /* normal playback: continue the epoch */
  if (s->staged == (long)start) { sr_pgs_end(s); start++; }   /* already fed but END */
 } else {
  pgs_decoder_reset(&s->dec);
  if (s->cur >= 0)
   sr_pgs_log("seek: pts %u -> set %lu (start %lu, %lu sets fed)", pts, (unsigned long)want, (unsigned long)start,
              (unsigned long)(want - start + 1));
 }
 s->staged = -1;
 for (i = start; i <= want; i++)
  if (sr_pgs_feed(s, i)) { sr_pgs_log("read error in display set %lu", (unsigned long)i); break; }
 s->cur = (long)want;
 sr_pgs_log("set %lu pts %u state %02x objects %u decoded in %llu ms", (unsigned long)want, s->idx[want].pts,
            s->idx[want].state, s->idx[want].objects, (unsigned long long)(sr_pgs_ms() - t0));
 return 1;
}

/* ------------------------------------------------------------------ vsync */
/* The grid is vsync_grid.h's (shared with TEXT, one owner, one mutex); the
 * lead below is stage 1's own and only the worker uses it. */
/* ---- vsync_grid.h of that time ---- */
/* The X server completes an update (XSync returns) on the output's vertical
 * refresh: on the player at 24p every completion lay on the 23.976 Hz
 * grid. That grid is learnt here from completion times: each completion is
 * given a vsync number by stepping from the one before with the current
 * period (so slow clock drift cannot mis-number it), and period and phase
 * are fitted by least squares for each nominal output rate. Locked when
 * every completion of a run ending at the newest one is within
 * SR_PGS_VS_TOLERANCE of the fit: older completions that do not fit (ones
 * the server did not pace while the output switched mode at title start)
 * are dropped instead of holding the lock back. The firmware's own
 * output rate (MOC FrameRate, read on its own thread, see below) narrows the
 * rates tried, so a few completions lock it; without it, or when the
 * completions do not fit it, all rates are tried from more completions. Two
 * completions off the grid in a row (output mode change), or a change of the
 * firmware's rate, start the learning again. Doubles on 32-bit offsets: VFP
 * instructions only, no libm, no 64-bit conversion or division helper. */
#define SR_PGS_VS_N 24
#define SR_PGS_VS_MIN 6
#define SR_PGS_VS_MIN_PRIOR 4        /* completions that lock the firmware's rate */
#define SR_PGS_VS_TOLERANCE 3.0      /* ms; completion times have 1 ms resolution */
#define SR_PGS_VS_LOCK_TOL 2.0       /* ms, to lock: trying many runs and rates must not find a grid by chance
                                        (player, 12 completions: worst 0.5 ms median, 1.9 ms max at 60 Hz) */
#define SR_PGS_VS_DROP_MORE 2        /* more completions for a lock that drops older ones */
#define SR_PGS_VS_GUARD 3            /* ms after the vsync before the target one */
#define SR_PGS_VS_PROBES 12
#define SR_PGS_VS_AMBIGUOUS 12       /* completions before a grid that also fits double rate locks */
#define SR_PGS_VS_SPAN_FIT 200       /* vsyncs of history before the period itself is fitted */
#define SR_PGS_VS_PACED 5            /* ms: a sync quicker than this was not paced by a vsync */
/* The lead: how long before its vsync an update must go out. The server
 * shows an update on the first vsync after it has processed it, ~13-20 ms
 * after the send on the player: at 24p that fits in the frame before
 * (lead = one period - 4 ms), at 60 Hz it does not (two periods - 4 ms),
 * at 50 Hz it straddles the vsync (1.5 periods). The lead is kept in half
 * periods and learnt from where updates sent on plan land. */
#define SR_PGS_VS_PHASE (1 + SR_PGS_VS_GUARD)   /* ms after a vsync, whole-period leads */
#define SR_PGS_VS_LAND_N 12
#define SR_PGS_VS_ON_PLAN 3          /* ms: an update sent this late is still on plan */
#define SR_PGS_VS_LEAD_MAX_MS 120
#define SR_PGS_VS_WAKE_MAX 250u      /* ms before due a vsync-aimed commit may start (lead + compose) */
#define SR_PGS_VS_LEAD_PROBES 12
#define SR_PGS_VS_LEAD_KNOWN 4       /* on-plan landings before the lead needs no probes */
#define SR_PGS_VS_PROBE_RUNS 4       /* probe runs per session without a lock */
#define SR_PGS_VS_PROBE_AGAIN_MS 3000u
#define SR_PGS_VS_UNPACED_AGAIN_MS 400u   /* after a run the server did not pace (mode switch) */
#define SR_PGS_VS_UNPACED_RUNS 10
#define SR_PGS_VS_RATES 7
static const double sr_vsg_rates[SR_PGS_VS_RATES] = {23.976, 24.0, 25.0, 29.97, 50.0, 59.94, 60.0};
static int sr_vsg_quiet;          /* a trial refit: no log */
static unsigned sr_vsg_only;      /* a trial refit: only these rates, whole history (bit i = rate i) */
static struct sr_vsg_state {
 int64_t obs[SR_PGS_VS_N];       /* completion ms, oldest first */
 unsigned n;
 int locked, misses, relearn;      /* relearn: lock lost, probe again (PGS reads it) */
 int64_t ref;                    /* times below are ms relative to this */
 double period, base;            /* vsync k at ref + base + k * period (ms) */
 double rate;                    /* nominal Hz of the lock, for the log */
 double hint;                    /* content rate from the stream's PCS (0 = none): breaks ties only */
 int firmware;                   /* MOC FrameRate last given to sr_vsg_firmware (0 none) */
 uint32_t gen;                   /* output generation: a new output rate (see above) */
 double gen_period;              /* the period that generation locked on (0: none yet) */
 uint32_t rev;                   /* plan revision: +1 on any event that invalidates a plan (see above) */
} sr_vsg;
static pthread_mutex_t sr_vsg_lock = PTHREAD_MUTEX_INITIALIZER;
static int sr_vsg_lost;              /* this observation lost the grid (lock lost or learning again) */

static int sr_vsg_round(double x) { return x >= 0 ? (int)(x + 0.5) : -(int)(-x + 0.5); }
/* Fits the observations from obs[first] on with nominal period c. 0 and
 * period, base (relative to obs[first]), worst on success (every gap
 * numbered, every completion within tol ms), -1 when they do not line up. */
static int sr_vsg_fit(unsigned first, double c, double tol, double *period, double *base, double *worst) {
 int k[SR_PGS_VS_N], pass;
 double t, T = c, b = 0;
 unsigned i, m = sr_vsg.n > first ? sr_vsg.n - first : 0;
 const int64_t *o = sr_vsg.obs + first;
 if (m < 2) return -1;
 for (pass = 0; pass < 2; pass++) {
  double sk = 0, st = 0, skk = 0, skt = 0, n = m, d;
  k[0] = 0;
  for (i = 1; i < m; i++) {
   double gap = (double)(int32_t)(o[i] - o[i - 1]);
   k[i] = k[i - 1] + sr_vsg_round(gap / T);
   if (k[i] <= k[i - 1] || gap > 3600000.0) return -1;
  }
  for (i = 0; i < m; i++) {
   t = (double)(int32_t)(o[i] - o[0]);
   sk += k[i]; st += t; skk += (double)k[i] * k[i]; skt += (double)k[i] * t;
  }
  /* Output rates are exact nominal values; with 1 ms timestamps a short
   * span would fit the period worse than that. Fit only the phase until
   * the history covers enough vsyncs for the period (drift) to be measured. */
  if (k[m - 1] < SR_PGS_VS_SPAN_FIT) { T = c; b = (st - c * sk) / n; break; }
  d = n * skk - sk * sk;
  if (d <= 0) return -1;
  T = (n * skt - sk * st) / d;
  b = (st - T * sk) / n;
  if (T < c * 0.995 || T > c * 1.005) return -1;
 }
 *worst = 0;
 for (i = 0; i < m; i++) {
  double r = (double)(int32_t)(o[i] - o[0]) - (b + T * k[i]);
  if (r < 0) r = -r;
  if (r > *worst) *worst = r;
 }
 if (*worst > tol) return -1;
 *period = T;
 *base = b;
 return 0;
}
static double sr_vsg_offset_l(int64_t t, int *k);
static void sr_vsg_refit(void) {
 double best = 1e9, period = 0, base = 0, rate = 0, worst = 0;
 unsigned i, first = 0, pass, mask, dropped;
 unsigned char fits[SR_PGS_VS_RATES];
 int was = sr_vsg.locked, code = sr_pgs_moc_now();
 /* a lock stays on its rate while that still fits: another rate's grid can
  * fit a few completions by chance (subtitles near whole seconds fit 60 Hz) */
 if (was && !sr_vsg_fit(0, 1000.0 / sr_vsg.rate, SR_PGS_VS_TOLERANCE, &period, &base, &best)) {
  /* the same lock refitted: a vsync predicted more than 1 ms elsewhere at the
   * newest completion is a phase discontinuity (plans made before are stale) */
  int64_t last = sr_vsg.obs[sr_vsg.n - 1];
  double old = sr_vsg_offset_l(last, 0), moved;
  sr_vsg.period = period; sr_vsg.base = base; sr_vsg.ref = sr_vsg.obs[0];
  moved = sr_vsg_offset_l(last, 0) - old;
  if (moved > 1.0 || moved < -1.0) sr_vsg.rev++;
  return;
 }
 sr_vsg.locked = 0;
 mask = sr_vsg_only ? 0 : sr_pgs_moc_mask(code);
 /* pass 0: the firmware's rate, from a few completions; pass 1: every rate */
 for (pass = mask ? 0 : 1; pass < 2 && !sr_vsg.locked; pass++) {
  unsigned need = pass ? SR_PGS_VS_MIN : SR_PGS_VS_MIN_PRIOR, allow = pass ? (sr_vsg_only ? sr_vsg_only : ~0u) : mask;
  /* the longest run ending at the newest completion that fits */
  for (first = 0; first + need + (first ? SR_PGS_VS_DROP_MORE : 0) <= sr_vsg.n && !sr_vsg.locked && (!sr_vsg_only || !first); first++) {
   best = 1e9; period = 0; base = 0; rate = 0;
   for (i = 0; i < SR_PGS_VS_RATES; i++) {
    double p, b, w, c = 1000.0 / sr_vsg_rates[i], raw;
    fits[i] = 0;
    if (!(allow >> i & 1u) || sr_vsg_fit(first, c, SR_PGS_VS_LOCK_TOL, &p, &b, &w)) continue;
    fits[i] = 1; raw = w;
    /* several nominal rates can fit a short span; the fit itself gives the
     * period, the nominal closest to it only names it */
    /* the stream's frame rate is only a hint (output can differ from
     * content): it settles near-equal fits such as 23.976 vs 24 */
    if (sr_vsg.hint == sr_vsg_rates[i]) w -= 0.5;
    if (w < best - 0.25 || (w < best + 0.25 && (p - c < 0 ? c - p : p - c) < (period - 1000.0 / rate < 0 ? 1000.0 / rate - period : period - 1000.0 / rate))) {
     best = w; period = p; base = b; rate = sr_vsg_rates[i]; worst = raw;
    }
   }
   /* Completions that all fall on every other vsync fit half the rate too
    * (59.94 Hz completions two vsyncs apart look like 29.97 Hz). Not locked
    * until a completion on an odd vsync or enough of them tell which. The
    * firmware's rate allows no such pair. */
   for (i = 0; pass && period > 0 && sr_vsg.n - first < SR_PGS_VS_AMBIGUOUS && i < SR_PGS_VS_RATES; i++)
    if (fits[i] && sr_vsg_rates[i] > rate * 1.99 && sr_vsg_rates[i] < rate * 2.01) period = 0;
   sr_vsg.locked = period > 0;
  }
 }
 if (!sr_vsg.locked) {
  if (was) {                      /* the grid is unknown again: so is the observer's lead; probe again */
   if (!sr_vsg_quiet) sr_pgs_log("vsync lock lost");
   if (sr_vsg.n > 1) { sr_vsg.obs[0] = sr_vsg.obs[sr_vsg.n - 1]; sr_vsg.n = 1; }   /* older: the old grid */
   if (!sr_vsg_quiet) sr_vsg_lost = 1;   /* the observer's lead too (a trial's is undone) */
   sr_vsg.relearn = 1; sr_vsg.rev++;
  }
  return;
 }
 dropped = first - 1;
 if (dropped) {                    /* older completions off this grid: gone */
  memmove(sr_vsg.obs, sr_vsg.obs + dropped, sizeof sr_vsg.obs[0] * (sr_vsg.n - dropped));
  sr_vsg.n -= dropped;
 }
 sr_vsg.period = period; sr_vsg.base = base; sr_vsg.rate = rate; sr_vsg.ref = sr_vsg.obs[0];
 sr_vsg.rev++;                     /* a new lock or a replacement fit: plans are stale */
 /* another output rate: a new generation, also when a lock is replaced by a
  * fit on another rate without being lost (59.94 -> 50 Hz at MOC code 2); not a relock on the same rate, nor 59.94 <-> 60 */
 if (sr_vsg.gen_period <= 0 || period < sr_vsg.gen_period * 0.995 || period > sr_vsg.gen_period * 1.005) {
  sr_vsg.gen++; sr_vsg.gen_period = period;
 }
 if (!was && !sr_vsg_quiet)
  sr_pgs_log("vsync locked: %d.%03d Hz grid, period %d us, from %u completions (worst %d us, %u older dropped), firmware rate %s%s",
             (int)rate, (int)((rate - (int)rate) * 1000 + 0.5), (int)(period * 1000 + 0.5),
             sr_vsg.n, (int)(worst * 1000 + 0.5), dropped, sr_pgs_moc_name(code),
             !mask ? "" : pass == 1 ? " (used)" : " (did not fit: all rates tried)");
}
/* Nearest vsync to ms t (locked only), as ms relative to t (lock held). */
static double sr_vsg_offset_l(int64_t t, int *k) {
 double rel = (double)(int32_t)(t - sr_vsg.ref);
 int n = sr_vsg_round((rel - sr_vsg.base) / sr_vsg.period);
 if (k) *k = n;
 return sr_vsg.base + n * sr_vsg.period - rel;
}
/* An update completion at ms t (lock held). */
static void sr_vsg_observe_l(int64_t t) {
 if (sr_vsg.n && t <= sr_vsg.obs[sr_vsg.n - 1]) return;
 if (sr_vsg.locked) {
  double r = sr_vsg_offset_l(t, 0);
  if (r < 0) r = -r;
  if (r > SR_PGS_VS_TOLERANCE + 1.0) {
   /* Off this grid. A neighbouring rate 0.1 % away (60 vs 59.94 Hz, 24 vs
    * 23.976) cannot be told apart over a short span: if it fits the whole
    * history with this completion, that is the grid, history kept. */
   if (sr_vsg.n >= SR_PGS_VS_MIN) {
    struct sr_vsg_state save = sr_vsg;
    unsigned i;
    if (sr_vsg.n == SR_PGS_VS_N) {
     memmove(sr_vsg.obs, sr_vsg.obs + 1, sizeof sr_vsg.obs[0] * (SR_PGS_VS_N - 1));
     sr_vsg.n--;
    }
    sr_vsg.obs[sr_vsg.n++] = t;
    sr_vsg.locked = 0;
    for (i = 0; i < SR_PGS_VS_RATES; i++)
     if (sr_vsg_rates[i] != save.rate && sr_vsg_rates[i] > save.rate * 0.998 && sr_vsg_rates[i] < save.rate * 1.002)
      sr_vsg_only |= 1u << i;
    if (sr_vsg_only) { sr_vsg_quiet = 1; sr_vsg_refit(); sr_vsg_quiet = 0; sr_vsg_only = 0; }
    if (sr_vsg.locked && sr_vsg.rate != save.rate) {
     sr_pgs_log("vsync: rate corrected from %d.%03d to %d.%03d Hz (period %d us)", (int)save.rate,
                (int)((save.rate - (int)save.rate) * 1000 + 0.5), (int)sr_vsg.rate,
                (int)((sr_vsg.rate - (int)sr_vsg.rate) * 1000 + 0.5), (int)(sr_vsg.period * 1000 + 0.5));
     sr_vsg.misses = 0;
     return;
    }
    sr_vsg = save;              /* no other rate fits: as it was */
   }
   if (++sr_vsg.misses >= 2) {   /* the grid changed: learn again from here */
    sr_pgs_log("vsync: completions left the %d Hz grid; learning again", (int)(sr_vsg.rate + 0.5));
    sr_vsg.n = 0; sr_vsg.locked = 0; sr_vsg.misses = 0; sr_vsg.relearn = 1; sr_vsg.rev++;
    sr_vsg_lost = 1;
   } else return;                   /* one stray completion is not kept */
  } else sr_vsg.misses = 0;
 }
 if (sr_vsg.n == SR_PGS_VS_N) {
  memmove(sr_vsg.obs, sr_vsg.obs + 1, sizeof sr_vsg.obs[0] * (SR_PGS_VS_N - 1));
  sr_vsg.n--;
 }
 sr_vsg.obs[sr_vsg.n++] = t;
 sr_vsg_refit();
}
/* The firmware's output rate (MOC FrameRate), as the PGS worker reads it each
 * step. A change from one known rate to another is an output mode switch:
 * the grid is learnt again from the completions after it (a new generation,
 * so every engine's lead too). A lock that disagrees with the firmware is
 * kept (completions decide) and logged once. Returns 1 when the grid was
 * reset. Lock held. */
static int sr_vsg_firmware_l(int code) {
 int old = sr_vsg.firmware;
 unsigned i;
 if (!code || code == old) return 0;
 sr_vsg.firmware = code;
 if (old && sr_pgs_moc_mask(old) && sr_pgs_moc_mask(code) && (sr_vsg.locked || sr_vsg.n)) {
  sr_pgs_log("vsync: firmware output rate changed from %s to %s; learning again", sr_pgs_moc_name(old), sr_pgs_moc_name(code));
  sr_vsg.n = 0; sr_vsg.locked = 0; sr_vsg.misses = 0; sr_vsg.relearn = 1;
  sr_vsg.gen++; sr_vsg.gen_period = 0; sr_vsg.rev++;
  return 1;
 }
 for (i = 0; sr_vsg.locked && sr_pgs_moc_mask(code) && i < SR_PGS_VS_RATES; i++)
  if (sr_vsg_rates[i] == sr_vsg.rate && !(sr_pgs_moc_mask(code) >> i & 1u))
   sr_pgs_log("vsync: the firmware says %s, completions are on the %d.%03d Hz grid (kept)", sr_pgs_moc_name(code),
              (int)sr_vsg.rate, (int)((sr_vsg.rate - (int)sr_vsg.rate) * 1000 + 0.5));
 return 0;
}

/* ---------------------------------------------------------------- the API */
/* One consistent snapshot of the grid. */
struct sr_vsg_view {
 int locked;
 int64_t ref;
 double period, base, rate;
 uint32_t gen, rev;
};
static void sr_vsg_view(struct sr_vsg_view *v) {
 pthread_mutex_lock(&sr_vsg_lock);
 v->locked = sr_vsg.locked; v->ref = sr_vsg.ref; v->period = sr_vsg.period; v->base = sr_vsg.base;
 v->rate = sr_vsg.rate; v->gen = sr_vsg.gen; v->rev = sr_vsg.rev;
 pthread_mutex_unlock(&sr_vsg_lock);
}
/* Nearest vsync to ms t on a locked snapshot, as ms relative to t. */
static double sr_vsg_offset(const struct sr_vsg_view *v, int64_t t, int *k) {
 double rel = (double)(int32_t)(t - v->ref);
 int n = sr_vsg_round((rel - v->base) / v->period);
 if (k) *k = n;
 return v->base + n * v->period - rel;
}
#define SR_VSG_LOST 1
/* An update completion at ms t (grid only). SR_VSG_LOST: this observation
 * lost the grid; the caller resets its own lead. */
static int sr_vsg_observe(int64_t t) {
 int lost;
 pthread_mutex_lock(&sr_vsg_lock);
 sr_vsg_lost = 0;
 sr_vsg_observe_l(t);
 lost = sr_vsg_lost;
 pthread_mutex_unlock(&sr_vsg_lock);
 return lost ? SR_VSG_LOST : 0;
}
/* The firmware's FrameRate code (0 unknown); 1 when the grid was reset. */
static int sr_vsg_firmware(int code) {
 int r;
 pthread_mutex_lock(&sr_vsg_lock);
 r = sr_vsg_firmware_l(code);
 pthread_mutex_unlock(&sr_vsg_lock);
 return r;
}
/* The stream's content rate (ties only). */
static void sr_vsg_set_hint(double hz) {
 pthread_mutex_lock(&sr_vsg_lock);
 sr_vsg.hint = hz;
 pthread_mutex_unlock(&sr_vsg_lock);
}
/* The lock was lost since the last sr_vsg_relearn_clear (PGS probes again). */
static int sr_vsg_relearn(void) {
 int r;
 pthread_mutex_lock(&sr_vsg_lock);
 r = sr_vsg.relearn;
 pthread_mutex_unlock(&sr_vsg_lock);
 return r;
}
static void sr_vsg_relearn_clear(void) {
 pthread_mutex_lock(&sr_vsg_lock);
 sr_vsg.relearn = 0;
 pthread_mutex_unlock(&sr_vsg_lock);
}
/* Forget everything (tests; a new generation, so every lead follows). */
__attribute__((unused)) static void sr_vsg_reset(void) {
 uint32_t gen, rev;
 pthread_mutex_lock(&sr_vsg_lock);
 gen = sr_vsg.gen; rev = sr_vsg.rev;
 memset(&sr_vsg, 0, sizeof sr_vsg);
 sr_vsg.gen = gen + 1; sr_vsg.rev = rev + 1;
 pthread_mutex_unlock(&sr_vsg_lock);
}

/* --------------------------------------------------------------- the lead */
/* One engine's lead: how long before its vsync an update goes out, in half
 * periods, learnt from where that engine's updates sent on plan land. Owned
 * by one engine and used under that engine's own serialisation (PGS: its
 * worker; TEXT: sr_pgs_screen_lock). */
struct sr_vs_lead {
 int half;                       /* lead in half periods (0 = default 2: one period) */
 int prev, ban;                  /* lead before the last change; one never to return to */
 signed char land[SR_PGS_VS_LAND_N];   /* vsyncs from the aimed one, since the last change */
 unsigned nland, seen;           /* seen: on-plan landings since the lock */
 uint32_t gen;                   /* the grid generation it was learnt on */
 unsigned moves, late, n, early; /* moves so far; the last move's vote (for the log) */
};
static void sr_vs_lead_reset(struct sr_vs_lead *l) {
 uint32_t gen = l->gen;
 unsigned moves = l->moves;
 memset(l, 0, sizeof *l);
 l->gen = gen; l->moves = moves;
}
/* Learnt on another output: start again. */
static void sr_vs_lead_follow(struct sr_vs_lead *l, const struct sr_vsg_view *v) {
 if (l->gen != v->gen) { sr_vs_lead_reset(l); l->gen = v->gen; }
}
static int sr_vs_half(const struct sr_vs_lead *l) { return l->half ? l->half : 2; }
/* ms before its vsync an update goes out (locked only) */
static double sr_vs_lead_ms(const struct sr_vs_lead *l, const struct sr_vsg_view *v) { return sr_vs_half(l) * v->period * 0.5 - SR_PGS_VS_PHASE; }
static int sr_vs_ceil(double x) { return x >= 0 ? (int)x + (x > (int)x) : -(int)(-x); }
/* When to start the commit of an update due at ms `due`: the lead before the
 * vsync nearest to `due` (by default just after the vsync before it, a whole
 * frame for the server). Returns the start ms and the target vsync (ms,
 * rounded up as completions are seen); -1 unlocked. */
static int sr_vs_plan(const struct sr_vs_lead *l, const struct sr_vsg_view *v, int64_t due, int64_t *start, int64_t *target, int *k) {
 double o;
 if (!v->locked) return -1;
 o = sr_vsg_offset(v, due, k);                 /* target vsync - due */
 *target = due + sr_vs_ceil(o);
 *start = due + sr_vs_ceil(o - sr_vs_half(l) * v->period * 0.5) + 1 + SR_PGS_VS_GUARD;
 return 0;
}
/* An update planned to go out at `plan` went out at `sent`, aimed at the
 * vsync at `target`, and completed at `done` (all ms). Only updates sent on
 * plan say anything about the lead. Nine in ten late (four at least; at
 * 50 Hz about half land late, and three of four can by chance): the lead grows by
 * whole periods (the same phase one vsync earlier, as proven by these
 * landings). One in four or more late and none early (the server's time
 * straddles the vsync): half a period. Mirrored for early. Turning back to
 * the lead just left goes half way instead, and the lead given up is not
 * tried again: no oscillation. stalls_aside (TEXT; stage 1 passes 0):
 * landings two or more vsyncs late are server stalls (a 60 Hz TEXT soak on the
 * player: bursts of 70-98 ms completions among 29-38 ms ones), not a lead one
 * frame short, and raise the lead only when they are 2/3 of a full window.
 * Returns 1 when the lead moved (l->late, n, early: the vote). */
static int sr_vs_landed(struct sr_vs_lead *l, const struct sr_vsg_view *v, int64_t plan, int64_t sent, int64_t target, int64_t done, int stalls_aside) {
 unsigned i, n, late = 0, early = 0, stalls = 0, eff;
 int m, h = sr_vs_half(l), move = 0, to, minlate = 3, minearly = 3;
 double r;
 if (!v->locked || sent < plan - 1 || sent > plan + SR_PGS_VS_ON_PLAN) return 0;
 r = sr_vsg_offset(v, done, 0);
 if (r < 0) r = -r;
 if (r > SR_PGS_VS_TOLERANCE + 1.0) return 0;  /* not on the grid: says nothing */
 m = sr_vsg_round((double)(int32_t)(done - target) / v->period);
 if (m > 3) m = 3;
 if (m < -3) m = -3;
 if (l->nland == SR_PGS_VS_LAND_N) {
  memmove(l->land, l->land + 1, SR_PGS_VS_LAND_N - 1);
  l->nland--;
 }
 l->land[l->nland++] = (signed char)m;
 l->seen++;
 n = l->nland;
 for (i = 0; i < n; i++) {
  int x = l->land[i];
  if (stalls_aside && x >= 2) { stalls++; continue; }
  if (x > 0) { late++; if (x < minlate) minlate = x; }
  if (x < 0) { early++; if (-x < minearly) minearly = -x; }
 }
 eff = n - stalls;   /* the landings that say something about the lead */
 if (stalls >= 2 * SR_PGS_VS_LAND_N / 3 && n == SR_PGS_VS_LAND_N) { late += stalls; minlate = 1; eff = n; }   /* stalls all the time: the lead after all */
 if (late >= 4 && 10 * late >= 9 * eff) move = 2 * minlate;
 else if (early >= 4 && 10 * early >= 9 * eff) move = -2 * minearly;
 else if (eff >= 6 && 4 * late >= eff && !early) move = 1;
 else if (eff >= 6 && 4 * early >= eff && !late) move = -1;
 if (!move) return 0;
 to = h + move;
 if (l->prev && (move > 0) == (l->prev > h) && (move > 0 ? to >= l->prev : to <= l->prev)) {
  /* back towards the lead just left: stop between the two */
  to = (h + l->prev) / 2 == h ? l->prev : (h + l->prev) / 2;
  l->ban = h;
 }
 if (to == l->ban || to < 1 || to * v->period * 0.5 - SR_PGS_VS_PHASE < 1.0 ||
     to * v->period * 0.5 - SR_PGS_VS_PHASE > SR_PGS_VS_LEAD_MAX_MS) { l->nland = 0; return 0; }
 l->prev = h; l->half = to; l->nland = 0;
 l->moves++; l->late = late; l->n = n; l->early = early;
 return 1;
}
/* ---- end of vsync_grid.h ---- */
static struct sr_vs_lead sr_pgs_lead;
/* An update completion at ms t: the grid learns it; a grid this observation
 * lost takes stage 1's lead with it (as before the extraction). */
static void sr_pgs_vs_observe(int64_t t) { if (sr_vsg_observe(t) & SR_VSG_LOST) sr_vs_lead_reset(&sr_pgs_lead); }
/* The firmware's output rate, each step: a mode switch relearns grid and lead. */
static void sr_pgs_vs_firmware(void) { if (sr_vsg_firmware(sr_pgs_moc_now())) sr_vs_lead_reset(&sr_pgs_lead); }
/* The grid now, with stage 1's lead following its generation. */
static void sr_pgs_vs_now(struct sr_vsg_view *v) { sr_vsg_view(v); sr_vs_lead_follow(&sr_pgs_lead, v); }
__attribute__((unused)) static int sr_pgs_vs_half(void) { struct sr_vsg_view v; sr_pgs_vs_now(&v); return sr_vs_half(&sr_pgs_lead); }
/* ms before its vsync an update goes out (locked only) */
static double sr_pgs_vs_lead(void) { struct sr_vsg_view v; sr_pgs_vs_now(&v); return sr_vs_lead_ms(&sr_pgs_lead, &v); }
static uint32_t sr_pgs_vs_plan_rev;   /* the grid revision of the last plan (the worker's) */
static int sr_pgs_vs_plan(int64_t due, int64_t *start, int64_t *target, int *k) {
 struct sr_vsg_view v;
 sr_pgs_vs_now(&v);
 sr_pgs_vs_plan_rev = v.rev;
 return sr_vs_plan(&sr_pgs_lead, &v, due, start, target, k);
}
static uint32_t sr_pgs_vs_rev(void) { struct sr_vsg_view v; sr_vsg_view(&v); return v.rev; }
/* The worker's session is still the wanted one. */
static int sr_pgs_current(uint32_t gen) {
 int c;
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 c = sr_pgs_ctl.gen == gen && sr_pgs_ctl.want;
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 return c;
}
/* The worker's session owns the screen (sr_pgs_screen_lock held): PGS's
 * ticket is the window's and live, and the session is current. */
static int sr_pgs_owns(uint32_t gen) { return sr_scr_mine(__atomic_load_n(&sr_pgs_tkt, __ATOMIC_ACQUIRE)) && sr_pgs_current(gen); }
/* The same, keeping the control lock on 1 (screen lock held): what PGS
 * publishes to the grid (votes, completions, the firmware code, the PCS
 * hint, a relearn clear) happens with the lock, so a Stop is either before
 * (nothing published) or after; never across an XSync. */
static int sr_pgs_hold(uint32_t gen) {
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 if (sr_pgs_ctl.gen == gen && sr_pgs_ctl.want && sr_scr_mine(__atomic_load_n(&sr_pgs_tkt, __ATOMIC_ACQUIRE))) return 1;
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 return 0;
}
static void sr_pgs_release(void) { pthread_mutex_unlock(&sr_pgs_ctl.lock); }
/* A send (a probe, a priming update) with the session checked and kept
 * through the update and flush (screen lock held): the publication lock, as
 * a commit holds it from its check to its flush, so a Stop (which takes it
 * first) is either before (nothing sent) or after; clock samples, which take
 * the control lock, are not held up. Never across the XSync. */
static int sr_pgs_send_hold(uint32_t gen) {
 pthread_mutex_lock(&sr_pgs_pub_lock);
 if (sr_pgs_owns(gen)) return 1;
 pthread_mutex_unlock(&sr_pgs_pub_lock);
 return 0;
}
static void sr_pgs_send_release(void) { pthread_mutex_unlock(&sr_pgs_pub_lock); }
/* sr_scr_claim's revalidation for the worker's session (ctx: its gen). */
static int sr_pgs_claim_hold(void *ctx) {
 uint32_t gen = (uint32_t)(uintptr_t)ctx;
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 if (sr_pgs_ctl.gen == gen && sr_pgs_ctl.want) return 1;
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 return 0;
}
static void sr_pgs_claim_release(void *ctx) { (void)ctx; pthread_mutex_unlock(&sr_pgs_ctl.lock); }
/* The stream's content rate, from the owner only. */
static void sr_pgs_hint(uint32_t gen, double hz) {
 pthread_mutex_lock(&sr_pgs_screen_lock);
 if (sr_pgs_hold(gen)) { sr_vsg_set_hint(hz); sr_pgs_release(); }
 pthread_mutex_unlock(&sr_pgs_screen_lock);
}
static void sr_pgs_vs_landed(int64_t plan, int64_t sent, int64_t target, int64_t done) {
 struct sr_vsg_view v;
 sr_pgs_vs_now(&v);
 if (sr_vs_landed(&sr_pgs_lead, &v, plan, sent, target, done, 0))
  sr_pgs_log("vsync lead: %u of %u updates landed late, %u early; now sent %d us before their vsync (%d.%d frames)",
             sr_pgs_lead.late, sr_pgs_lead.n, sr_pgs_lead.early, (int)(sr_vs_lead_ms(&sr_pgs_lead, &v) * 1000 + 0.5),
             sr_pgs_lead.half / 2, sr_pgs_lead.half & 1 ? 5 : 0);
}
static int sr_pgs_vs_locked(void) { struct sr_vsg_view v; sr_pgs_vs_now(&v); return v.locked; }
static double sr_pgs_vs_period(void) { struct sr_vsg_view v; sr_vsg_view(&v); return v.period; }

/* Media time as 90 kHz PTS (with the sync offset) at monotonic ms now. */
static int64_t sr_pgs_media_pts(uint64_t ticks, uint64_t stamp, int playing, int32_t sync_ms, uint64_t now) {
 int64_t pts = ub_sync_sub90((int64_t)(ticks * 2u), sync_ms);
 if (playing && now > stamp) pts += (int64_t)((now - stamp > SR_PGS_EXTRAPOLATE_MS ? SR_PGS_EXTRAPOLATE_MS : now - stamp) * 90u);
 return pts;
}
/* Monotonic ms at which media time reaches pts (while playing). */
static int64_t sr_pgs_due(uint32_t pts, uint64_t ticks, uint64_t stamp, int32_t sync_ms) {
 int64_t at = ub_sync_sub90((int64_t)(ticks * 2u), sync_ms), d = (int64_t)pts - at;
 if (d >= 0) return (int64_t)stamp + (d > 0xffffffffll ? 0x7fffffffll : (int64_t)sr_pgs_udiv((uint32_t)d, 90));
 return (int64_t)stamp - (-d > 0xffffffffll ? 0x7fffffffll : (int64_t)sr_pgs_udiv((uint32_t)-d, 90));
}

/* screen_lock not held. Maps or unmaps the window if the session is still
 * the current one with its display on; logs what it took. */
/* Mapping: an invisible 1x1 update and sync right after it, so the server's
 * work for the map lands there, ahead of time (on the player: the first set after a
 * re-map synced in 68 ms against 36 and slipped a frame). */
static void sr_pgs_map_now(uint32_t gen, int on, const char *why) {
 uint64_t m0 = sr_pgs_ms(), m1 = 0, w0 = 0;
 int current;
 pthread_mutex_lock(&sr_pgs_screen_lock);
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 current = sr_pgs_ctl.gen == gen && sr_pgs_ctl.want && sr_pgs_ctl.display;
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 current = current && sr_scr_mine(__atomic_load_n(&sr_pgs_tkt, __ATOMIC_ACQUIRE));   /* its own window only */
 if (current) sr_pgs_screen_map(&sr_pgs_scr, on);
 m1 = sr_pgs_ms();
 if (current && on && sr_pgs_scr.dpy && sr_pgs_scr.mapped && sr_pgs_pf->x_update && sr_pgs_pf->x_sync &&
     sr_pgs_send_hold(gen)) {              /* rechecked: a Stop inside the map's XSync sends no priming update */
  struct { int16_t x, y; uint16_t w, h; } r = {0, 0, 1, 1};
  w0 = sr_pgs_ms();
  sr_pgs_pf->x_update(sr_pgs_scr.dpy, sr_pgs_scr.win, &r, 0);
  if (sr_pgs_pf->x_flush) sr_pgs_pf->x_flush(sr_pgs_scr.dpy);
  sr_pgs_send_release();
  sr_pgs_pf->x_sync(sr_pgs_scr.dpy, 0);
 }
 pthread_mutex_unlock(&sr_pgs_screen_lock);
 if (current && w0)
  sr_pgs_log("%s window in %llu ms (%s), first update synced in %llu ms", "mapped", (unsigned long long)(m1 - m0), why,
             (unsigned long long)(sr_pgs_ms() - w0));
 else if (current) sr_pgs_log("%s window in %llu ms (%s)", on ? "mapped" : "unmapped", (unsigned long long)(m1 - m0), why);
}

/* Time to allow for composing before the update is sent: 1.5 x the moving
 * average + 2 ms (a large subtitle can take ~10 ms on the player). */
static int64_t sr_pgs_compose_est(const struct sr_pgs_session *s) {
 return (int64_t)((s->compose_ms16 * 3u) >> 5) + 2;
}
/* PCS frame_rate code -> content rate (Hz), a hint for the vsync fit. */
static double sr_pgs_content_rate(uint8_t code) {
 switch (code) {
 case 0x10: return 23.976; case 0x20: return 24.0; case 0x30: return 25.0;
 case 0x40: return 29.97; case 0x60: return 50.0; case 0x70: return 59.94;
 default: return 0;
 }
}

/* A few invisible updates of one transparent pixel (the window is mapped
 * and the area unchanged), each synced, to learn the vsync grid before the
 * first set when nothing has taught it yet; then a few sent exactly as a
 * set's commit would be, aimed at a vsync, to learn the lead. All done
 * before the commit of the next set (due at ms `due`) has to start. A sync
 * that returns at once was not paced by a vsync (on the player: 12 of them, 2 ms
 * each, while the output switched to 24p at the start): it teaches nothing,
 * and after three the run stops; the worker tries again soon. Returns 1
 * for such a run, else 0. */
static int sr_pgs_vs_probe(uint32_t gen, int64_t due) {
 const struct sr_pgs_platform *pf = sr_pgs_pf;
 int current, i, n = 0, nlead = 0, unpaced = 0;
 uint64_t p0 = sr_pgs_ms();
 pthread_mutex_lock(&sr_pgs_screen_lock);
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 current = sr_pgs_ctl.gen == gen && sr_pgs_ctl.want && sr_pgs_ctl.display;
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 current = current && sr_scr_mine(__atomic_load_n(&sr_pgs_tkt, __ATOMIC_ACQUIRE));   /* the owner teaches the grid */
 if (current && sr_pgs_scr.dpy && sr_pgs_scr.mapped && pf->x_update && pf->x_sync)
  for (i = 0; i < SR_PGS_VS_PROBES && !sr_pgs_vs_locked() && unpaced < 3 && (int64_t)sr_pgs_ms() + 150 < due; i++) {
   /* irregular gaps: a server that completes on vsync still lands on the
    * grid; one with a fixed latency then shows no false period. Spread over
    * a 24p frame, so completions do not all fall on every other vsync: with
    * the player's ~13-20 ms server time, 21-35 ms gaps give an odd number
    * of 50 or 60 Hz vsyncs, small ones mostly an even one. */
   static const unsigned char gap[SR_PGS_VS_PROBES] = {0, 29, 7, 21, 3, 35, 11, 17, 5, 25, 13, 2};
   struct { int16_t x, y; uint16_t w, h; } r = {0, 0, 1, 1};
   uint64_t sent;
   sr_pgs_sleep_ms(gap[i]);
   if (!sr_pgs_send_hold(gen)) break;      /* stopped meanwhile: no more probes */
   if (!n) sr_vsg_relearn_clear();         /* the first accepted send answers a relearn */
   sent = sr_pgs_ms();
   pf->x_update(sr_pgs_scr.dpy, sr_pgs_scr.win, &r, 0);
   if (pf->x_flush) pf->x_flush(sr_pgs_scr.dpy);
   sr_pgs_send_release();                  /* never across the XSync */
   pf->x_sync(sr_pgs_scr.dpy, 0);
   if (sr_pgs_ms() - sent < SR_PGS_VS_PACED) unpaced++;
   else if (sr_pgs_hold(gen)) { sr_pgs_vs_observe((int64_t)sr_pgs_ms()); sr_pgs_release(); }
   n++;
  }
 if (current && sr_pgs_scr.dpy && sr_pgs_scr.mapped && pf->x_update && pf->x_sync)
  for (i = 0; i < SR_PGS_VS_LEAD_PROBES && sr_pgs_vs_locked() && sr_pgs_lead.nland < 6; i++) {
   struct { int16_t x, y; uint16_t w, h; } r = {0, 0, 1, 1};
   int64_t now = (int64_t)sr_pgs_ms(), st, tg, sent;
   int kk;
   if (sr_pgs_vs_plan(now + (int64_t)sr_pgs_vs_lead() + (int64_t)sr_pgs_vs_period() + 2, &st, &tg, &kk) ||
       tg + 20 > due - (int64_t)sr_pgs_vs_lead() - (int64_t)sr_pgs_vs_period() - sr_pgs_compose_est(&sr_pgs_sess)) break;
   if (st > now) sr_pgs_sleep_ms((unsigned)(st - now));
   if (!sr_pgs_send_hold(gen)) break;
   if (!n && !nlead) sr_vsg_relearn_clear();
   sent = (int64_t)sr_pgs_ms();
   pf->x_update(sr_pgs_scr.dpy, sr_pgs_scr.win, &r, 0);
   if (pf->x_flush) pf->x_flush(sr_pgs_scr.dpy);
   sr_pgs_send_release();
   pf->x_sync(sr_pgs_scr.dpy, 0);
   now = (int64_t)sr_pgs_ms();
   if (now - sent < SR_PGS_VS_PACED) { unpaced++; break; }
   if (!sr_pgs_hold(gen)) break;           /* a Stop during the XSync: this completion teaches nothing */
   sr_pgs_vs_landed(st, sent, tg, now);
   sr_pgs_vs_observe(now);
   sr_pgs_release();
   nlead++;
  }
 pthread_mutex_unlock(&sr_pgs_screen_lock);
 if (n || nlead) sr_pgs_log("vsync probes: %d grid (%d not paced) + %d lead updates in %llu ms, %s %d us before their vsync",
                            n, unpaced, nlead, (unsigned long long)(sr_pgs_ms() - p0),
                            sr_pgs_vs_locked() ? "locked, updates go out" : "no grid found (lead timing stays), would be",
                            sr_pgs_vs_locked() ? (int)(sr_pgs_vs_lead() * 1000 + 0.5) : 0);
 return unpaced >= 3 && !sr_pgs_vs_locked();
}

/* One worker step: follow the control block, index, decode and present.
 * Returns the poll timeout the worker should use next (ms, -1 = wait).
 *
 * Timing while the precise clock plays: the next set is read and fed ahead
 * except its END (staged); the window is mapped ahead of a set with content
 * and unmapped only after a gap; the worker wakes at the set's due time minus
 * the measured commit latency (lead), composes, writes the changed areas,
 * flushes and syncs, so the sync completes at about the set's PTS. Paused,
 * seeking, or on whole-second times nothing is done early. */
/* The screen as the worker may use it: read under the lock. */
struct sr_pgs_scr_snap { int own, mapped; unsigned shown_n; };
static void sr_pgs_scr_snap(struct sr_pgs_scr_snap *c) {
 pthread_mutex_lock(&sr_pgs_screen_lock);
 c->own = sr_scr_mine(__atomic_load_n(&sr_pgs_tkt, __ATOMIC_ACQUIRE));
 c->mapped = sr_pgs_scr.mapped; c->shown_n = sr_pgs_scr.shown_n;
 pthread_mutex_unlock(&sr_pgs_screen_lock);
}
#ifdef UB_HOST_TEST
static void (*sr_pgs_step_hook)(void);
#endif
static int sr_pgs_service(void) {
 struct sr_pgs_session *s = &sr_pgs_sess;
 uint32_t gen, redraw;
 int want, display, level, clock_valid, playing, changed = 0, timed = 0, timeout;
 int32_t sync_ms;
 uint32_t sync_gen;
 uint64_t ticks, stamp, arrived, now, t0 = 0, synced = 0;
 int64_t due = 0, vs_target = 0, vs_send = 0;
 int vs_k = 0;
 uint32_t vs_rev = 0;
 char path[SR_PGS_PATH_BYTES];
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 gen = sr_pgs_ctl.gen; want = sr_pgs_ctl.want; display = sr_pgs_ctl.display; level = sr_pgs_ctl.level;
 sync_ms = sr_pgs_ctl.sync_ms; sync_gen = sr_pgs_ctl.sync_gen; clock_valid = sr_pgs_ctl.clock_valid; ticks = sr_pgs_ctl.clock_ticks;
 stamp = sr_pgs_ctl.clock_stamp; playing = sr_pgs_ctl.clock_playing; redraw = sr_pgs_ctl.redraw;
 arrived = sr_pgs_ctl.clock_arrived;
 memcpy(path, sr_pgs_ctl.path, sizeof path);
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
#ifdef UB_HOST_TEST
 if (sr_pgs_step_hook) sr_pgs_step_hook();   /* tests: a stop between this snapshot and the screen work */
#endif
 if (!want) { if (s->gen) sr_pgs_session_end(s); return -1; }
 if (s->gen != gen) {
  int fail = sr_pgs_session_begin(s, gen, path);
  if (fail) {
   s->failed = 1;
   /* a restart that failed (a file or memory) keeps no window: the old
    * session's cue goes (display Off or not), if this is still the session */
   pthread_mutex_lock(&sr_pgs_screen_lock);
   if (sr_pgs_current(gen)) sr_scr_close(&sr_pgs_tkt);
   pthread_mutex_unlock(&sr_pgs_screen_lock);
   pthread_mutex_lock(&sr_pgs_ctl.lock);
   if (sr_pgs_ctl.gen == gen) { sr_pgs_ctl.state = SR_PGS_FAILED; sr_pgs_ctl.failed_gen = gen; sr_pgs_ctl.fail_code = fail; }
   pthread_mutex_unlock(&sr_pgs_ctl.lock);
  } else {
   pthread_mutex_lock(&sr_pgs_ctl.lock);
   if (sr_pgs_ctl.gen == gen) sr_pgs_ctl.ready_gen = gen;   /* the readiness receipt: before the window and the index */
   pthread_mutex_unlock(&sr_pgs_ctl.lock);
  }
 }
 if (s->failed) return -1;
 /* The window and its buffer are set up at start, not at the first subtitle;
  * the session claims the screen (a new epoch) when it is not its own yet,
  * all under the screen lock (B1: no unlocked read of the screen) */
 if (display) {
  uint64_t o0 = sr_pgs_ms();
  int rc = 1;
  pthread_mutex_lock(&sr_pgs_screen_lock);
  if (!sr_scr_mine(__atomic_load_n(&sr_pgs_tkt, __ATOMIC_ACQUIRE)) && !s->win_failed && sr_pgs_current(gen)) {
   rc = sr_scr_claim(&sr_pgs_tkt, sr_pgs_claim_hold, sr_pgs_claim_release, (void *)(uintptr_t)gen);   /* the only opener */
   if (rc == -1) {                       /* this session's own latch: a later session, or TEXT, tries again */
    s->win_failed = 1;
    pthread_mutex_lock(&sr_pgs_ctl.lock);
    if (sr_pgs_ctl.gen == gen) { sr_pgs_ctl.state = SR_PGS_FAILED; sr_pgs_ctl.failed_gen = gen; sr_pgs_ctl.fail_code = UB_ENGINE_FAIL_WINDOW; }   /* not "enabled" */
    pthread_mutex_unlock(&sr_pgs_ctl.lock);
   }
  }
  pthread_mutex_unlock(&sr_pgs_screen_lock);
  if (!rc) sr_pgs_log("window ready in %llu ms", (unsigned long long)(sr_pgs_ms() - o0));
 }
 if (!s->index_done) {
  sr_pgs_index_step(s);
  if (s->index_unreadable) {
   s->failed = 1;
   pthread_mutex_lock(&sr_pgs_screen_lock);
   if (sr_pgs_current(gen)) sr_scr_close(&sr_pgs_tkt);
   pthread_mutex_unlock(&sr_pgs_screen_lock);
   pthread_mutex_lock(&sr_pgs_ctl.lock);
   if (sr_pgs_ctl.gen == gen) { sr_pgs_ctl.state = SR_PGS_FAILED; sr_pgs_ctl.failed_gen = gen; sr_pgs_ctl.fail_code = UB_ENGINE_FAIL_FILE; }
   pthread_mutex_unlock(&sr_pgs_ctl.lock);
   return -1;
  }
 }
 pthread_mutex_lock(&sr_pgs_screen_lock);
 if (sr_pgs_hold(gen)) { sr_pgs_vs_firmware(); sr_pgs_release(); }   /* only the screen's owner publishes to the grid */
 pthread_mutex_unlock(&sr_pgs_screen_lock);
 now = sr_pgs_ms();
 /* precise samples come every ~20-100 ms while playing: none for longer
  * means a stall, so nothing is extrapolated or done early */
 if (playing && (now > arrived + SR_PGS_STALE_MS || now > stamp + SR_PGS_EXTRAPOLATE_MS)) playing = 0;
 if (clock_valid) {
  uint32_t lead = playing ? s->lead_ms16 >> 4 : 0;
  int64_t pts;
  if (playing && s->staged >= 0 && s->staged == s->cur + 1 && (size_t)s->staged < s->n) {
   int64_t d = sr_pgs_due(s->idx[s->staged].pts, ticks, stamp, sync_ms), st;
   /* vsync lock: start just after the vsync before the target one */
   if (!sr_pgs_vs_plan(d, &st, &vs_target, &vs_k)) {
    vs_send = st; vs_rev = sr_pgs_vs_plan_rev;
    st -= sr_pgs_compose_est(s);   /* compose before the vsync, send after it */
    lead = d > st ? (d - st > SR_PGS_VS_WAKE_MAX ? SR_PGS_VS_WAKE_MAX : (uint32_t)(d - st)) : 0;
   }
  }
  int64_t sub_now = sr_pgs_media_pts(ticks, stamp, playing, sync_ms, now);
  /* a new D: the set chosen anew, on the subtitle time itself (no lead), and a
   * set sent early for the old D is not kept by the early-show tolerance */
  if (s->sync_gen_ms != (int32_t)sync_gen) { s->sync_gen_ms = (int32_t)sync_gen; s->sync_fresh = 1; }
  pts = s->sync_fresh ? sub_now : sub_now + (int64_t)lead * 90;
  if (sub_now < 0 && s->cur >= 0) {   /* the subtitle time before 0 (a negative D early on): nothing shown */
   pgs_decoder_reset(&s->dec);
   s->cur = -1; s->staged = -1; changed = 1; s->sync_fresh = 0;
  }
  if (sub_now >= 0) {
   uint32_t target = pts > 0xffffffffll ? 0xffffffffu : (uint32_t)pts;
   long before = s->cur;
   /* the staged set is exactly the one now due: a timed commit */
   timed = playing && s->staged >= 0 && s->staged == s->cur + 1 && (size_t)s->staged < s->n &&
           s->idx[s->staged].pts <= target && ((size_t)s->staged + 1 >= s->n || s->idx[s->staged + 1].pts > target);
   if (timed) due = sr_pgs_due(s->idx[s->staged].pts, ticks, stamp, sync_ms);
   t0 = sr_pgs_ms();
   changed = sr_pgs_schedule(s, target);
   s->sync_fresh = 0;
   timed = timed && changed && s->cur == before + 1;
  }
 }
 {
  const struct pgs_frame *f = pgs_decoder_frame(&s->dec);
  if (changed || !s->have_shown || f->serial != s->shown_serial || display != s->shown_display ||
      level != s->shown_level || redraw != s->shown_redraw) {
   int rc = 0, current;
   uint64_t p0 = sr_pgs_ms(), flushed = p0, done, written = 0;
   pthread_mutex_lock(&sr_pgs_screen_lock);
   /* not stopped meanwhile, and the window (if any) its own */
   current = sr_pgs_current(gen) && (!sr_pgs_scr.dpy || sr_scr_mine(__atomic_load_n(&sr_pgs_tkt, __ATOMIC_ACQUIRE)));
   /* the plan's target revalidated: another grid revision since the plan
    * (a firmware change, a relock, a phase jump) sends it untimed */
   if (current && vs_target && sr_pgs_vs_rev() != vs_rev) { vs_target = 0; vs_send = 0; }
   if (current) {
    rc = sr_pgs_screen_commit(&sr_pgs_scr, display && s->cur >= 0 ? f : 0, (unsigned)level, timed && vs_target ? vs_send : 0, gen, sync_gen);
    flushed = sr_pgs_ms();
    if (rc > 0) {
     sr_pgs_screen_sync(&sr_pgs_scr); synced = sr_pgs_ms();
     /* the owner publishes, under the screen lock: where a set sent on its
      * plan landed teaches the lead (only on the plan's own revision, and
      * before the grid moves on with this completion); every completion
      * paced by a vsync teaches the grid */
     if (sr_pgs_hold(gen)) {               /* rechecked after the XSync: a Stop during it wins */
      if (timed && vs_target && sr_pgs_vs_rev() == vs_rev) sr_pgs_vs_landed(vs_send, (int64_t)flushed, vs_target, (int64_t)synced);
      if (synced - flushed >= SR_PGS_VS_PACED) sr_pgs_vs_observe((int64_t)synced);
      sr_pgs_release();
     }
    }
    if (!display) sr_pgs_screen_map(&sr_pgs_scr, 0);
   }
   written = sr_pgs_scr.written_ms;           /* copied under the lock */
   pthread_mutex_unlock(&sr_pgs_screen_lock);
   done = sr_pgs_ms();
   if (current && timed) {
    struct sr_pgs_commit *c = &s->commits[s->ncommits++ & 63u];
    uint32_t took = (uint32_t)(done - t0);
    c->set = (uint32_t)s->cur; c->pts = s->idx[s->cur].pts; c->due = due; c->flush = (int64_t)flushed; c->done = (int64_t)done;
    c->target = vs_target; c->plan = vs_send;
    if (vs_target && written >= t0) {   /* what composing took, for the next start */
     uint32_t comp = (uint32_t)(written - t0);
     if (comp > 40) comp = 40;
     s->compose_ms16 = s->compose_ms16 - (s->compose_ms16 >> 2) + ((comp * 16u) >> 2);
    }
    if (vs_target) {
     uint32_t lmin, lmax;
     pthread_mutex_lock(&sr_pgs_ctl.lock);
     lmin = sr_pgs_ctl.clock_late_min; lmax = sr_pgs_ctl.clock_late_max;
     sr_pgs_ctl.clock_late_min = 0xffffffffu; sr_pgs_ctl.clock_late_max = 0;
     pthread_mutex_unlock(&sr_pgs_ctl.lock);
     sr_pgs_log("commit set %ld pts %u objects %u: due %lld, flush %+lld ms, done %+lld ms (compose %llu, sync %llu, vsync %+lld ms from due, landed %+lld ms from it, sent %+lld ms from plan, lead %d us, x errors %u; woke %+lld ms from plan, sample %llu ms old, samples arrive %u-%u ms after their stamp)",
                s->cur, c->pts, f->empty ? 0u : f->object_count, (long long)due, (long long)((int64_t)flushed - due),
                (long long)((int64_t)done - due), (unsigned long long)(written >= t0 ? written - t0 : p0 - t0),
                (unsigned long long)(done - flushed), (long long)(vs_target - due), (long long)((int64_t)done - vs_target),
                (long long)((int64_t)flushed - vs_send), sr_pgs_vs_locked() ? (int)(sr_pgs_vs_lead() * 1000 + 0.5) : 0,
                __atomic_load_n(&sr_pgs_x_errors, __ATOMIC_RELAXED), (long long)((int64_t)t0 - s->wake_at),
                (unsigned long long)(t0 > stamp ? t0 - stamp : 0), lmin == 0xffffffffu ? 0u : lmin, lmax);
    } else
     sr_pgs_log("commit set %ld pts %u objects %u: due %lld, flush %+lld ms, done %+lld ms (compose %llu, sync %llu, lead %u ms, no vsync lock, x errors %u)",
                s->cur, c->pts, f->empty ? 0u : f->object_count, (long long)due, (long long)((int64_t)flushed - due),
                (long long)((int64_t)done - due), (unsigned long long)(p0 - t0), (unsigned long long)(done - flushed),
                s->lead_ms16 >> 4, __atomic_load_n(&sr_pgs_x_errors, __ATOMIC_RELAXED));
    /* moving average of a commit's cost: the next one starts that much early */
    if (took > SR_PGS_LEAD_MAX) took = SR_PGS_LEAD_MAX;
    s->lead_ms16 = s->lead_ms16 - (s->lead_ms16 >> 2) + ((took * 16u) >> 2);
   } else if (current && (changed || display != s->shown_display || level != s->shown_level))
    sr_pgs_log("present set %ld display=%d level=%d objects=%u empty=%u rc=%d in %llu ms (%s, x errors %u)", s->cur,
               display, level, f->object_count, f->empty, rc, (unsigned long long)(done - p0),
               changed ? (playing ? "catch-up" : "not playing") : "redraw", __atomic_load_n(&sr_pgs_x_errors, __ATOMIC_RELAXED));
   if (sr_pgs_content_rate(f->frame_rate)) sr_pgs_hint(gen, sr_pgs_content_rate(f->frame_rate));
   if (rc != -2) {   /* a frame dropped for a new D: the next step sends the right one */
    s->have_shown = 1; s->shown_serial = f->serial; s->shown_display = display;
    s->shown_level = level; s->shown_redraw = redraw;
   } else { s->have_shown = 0; sr_pgs_log("frame for D generation %u dropped: D changed", sync_gen); }
  }
 }
 /* Prepare the next set and decide when to wake for it. */
 timeout = s->index_done ? 1000 : 0;
 if (clock_valid && s->staged < 0 && s->cur + 1 < (long)s->n) {
  uint64_t a0 = sr_pgs_ms();
  if (!sr_pgs_feed_set(s, (size_t)(s->cur + 1), 1)) {
   s->staged = s->cur + 1;
   if (sr_pgs_content_rate(s->dec.pcs.frame_rate)) sr_pgs_hint(gen, sr_pgs_content_rate(s->dec.pcs.frame_rate));
   sr_pgs_log("staged set %ld pts %u state %02x objects %u in %llu ms", s->staged, s->idx[s->staged].pts,
              s->idx[s->staged].state, s->idx[s->staged].objects, (unsigned long long)(sr_pgs_ms() - a0));
  }
 }
 now = sr_pgs_ms();
 {
  int has_next = s->staged >= 0 && s->staged == s->cur + 1;
  int next_content = has_next && !(s->idx[s->staged].flags & (PGS_IDX_EMPTY | PGS_IDX_PALETTE_UPDATE)) && s->idx[s->staged].objects;
  int64_t next_due = has_next && playing ? sr_pgs_due(s->idx[s->staged].pts, ticks, stamp, sync_ms) : 0;
  if (has_next && playing) {
   int64_t st, tg, wake;
   int kk;
   if (!sr_pgs_vs_plan(next_due, &st, &tg, &kk)) { wake = st - sr_pgs_compose_est(s) - (int64_t)now; s->wake_at = st - sr_pgs_compose_est(s); }
   else wake = next_due - (int64_t)(s->lead_ms16 >> 4) - (int64_t)now;
   int t = wake <= 0 ? 1 : wake > 1000 ? 1000 : (int)wake;
   if (timeout <= 0 || t < timeout) timeout = s->index_done ? t : 0;
  }
  struct sr_pgs_scr_snap sc;
  sr_pgs_scr_snap(&sc);
  if (display && sc.own) {
   /* map ahead of a set with content; unmap after a gap with nothing shown */
   int soon = next_content && playing && next_due - (int64_t)now < (int64_t)SR_PGS_PREMAP_MS;
   if (soon && !sc.mapped) {
    sr_pgs_map_now(gen, 1, "ahead of the next set");
    s->unmap_after = 0;
    sr_pgs_scr_snap(&sc);
   }
   else if (sc.shown_n || (next_content && playing && next_due - (int64_t)now < (int64_t)SR_PGS_UNMAP_IDLE_MS))
    s->unmap_after = 0;
   else if (sc.mapped) {
    if (!s->unmap_after) s->unmap_after = now + SR_PGS_UNMAP_IDLE_MS;
    if (now >= s->unmap_after) { sr_pgs_map_now(gen, 0, "nothing due"); s->unmap_after = 0; sr_pgs_scr_snap(&sc); }
    else if (timeout < 0 || (uint64_t)timeout > s->unmap_after - now) timeout = (int)(s->unmap_after - now);
   }
   /* no vsync grid yet (or it changed): a few invisible 1x1 updates teach it
    * while the window is mapped and the next set is not imminent; a run
    * that left it unlocked (or the lead unknown) is tried again later */
   if (sc.mapped && (!sr_pgs_vs_locked() || sr_pgs_lead.seen < SR_PGS_VS_LEAD_KNOWN) &&
       ((s->probed < SR_PGS_VS_PROBE_RUNS && sr_pgs_ms() >= s->probe_after) || sr_vsg_relearn()) &&
       has_next && playing && next_due - (int64_t)sr_pgs_ms() > 500) {
    s->probed++; s->probe_after = sr_pgs_ms() + SR_PGS_VS_PROBE_AGAIN_MS;
    if (sr_pgs_vs_probe(gen, next_due) && ++s->unpaced_runs <= SR_PGS_VS_UNPACED_RUNS) {
     s->probed--;                /* not paced yet: soon again, not counted */
     s->probe_after = sr_pgs_ms() + SR_PGS_VS_UNPACED_AGAIN_MS;
    }
   }
  }
 }
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 if (sr_pgs_ctl.gen == gen) {
  sr_pgs_ctl.state = sr_pgs_ctl.failed_gen == gen ? SR_PGS_FAILED : s->index_done ? SR_PGS_READY : SR_PGS_INDEXING;
  sr_pgs_ctl.line_ready = s->index_ok && s->n && !s->scanner.pts_backwards;   /* sr_pgs_line_serve would answer */
  sr_pgs_ctl.sets = (uint32_t)s->n;
  if (s->cur >= 0) sr_pgs_ctl.shown_pts = s->idx[s->cur].pts;
 }
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 return timeout;
}

static int sr_pgs_display_on(void) {
 int on;
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 on = sr_pgs_ctl.want && sr_pgs_ctl.display;
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 return on;
}
static unsigned sr_pgs_level(void) {
 unsigned level;
 pthread_mutex_lock(&sr_pgs_ctl.lock);
 level = (unsigned)sr_pgs_ctl.level;
 pthread_mutex_unlock(&sr_pgs_ctl.lock);
 return level;
}
#endif
