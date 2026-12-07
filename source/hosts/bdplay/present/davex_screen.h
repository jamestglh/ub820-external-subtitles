/* The DAVEX window of apl_meda_bdplay with Helper: one full-screen 1920x1080 layer-0 window on display
 * :0.9 whose buffer is UCDD 0x333 (the native subtitle buffer, 1920x1080x4 bytes), created the way stock
 * esl_tst_PreDisplay (0x1e254, 1.82 = 1.85) creates its 1498x408 one. Stock firmware reaches UCDD_*, Xdx*
 * and the window calls only through the five ESL entry points, and with Helper their originals are never
 * called, so this window is the only one on UCDD 0x333 while Helper runs.
 *
 * Primitives only: open, close (release), map or unmap with its XSync, clear and the X error counter.
 * They hold no lock and take no decision; the window's one owner calls them on its own thread and keeps
 * the state (struct ub_pres_screen). The buffer is written only, never read (UCDD 0x333 reads run at
 * about 36 MB/s on the player). */
#ifndef UB_DAVEX_SCREEN_H
#define UB_DAVEX_SCREEN_H
#include <stdint.h>
#include <string.h>
#include "features/subtitles/model/sub_present.h"

#define UB_DVX_PITCH (UB_CANVAS_W * 4u)
#define UB_DVX_BUFFER_BYTES (UB_DVX_PITCH * UB_CANVAS_H)
#define UB_DVX_UCDD_ID 0x333u

/* The X11, Xdx and UCDD entry points the window needs: bound to apl_meda_bdplay's own libX11,
 * libXdavex and libucdd imports in the payload, fakes in host tests. Signatures as stock 1.82 calls them. */
struct ub_dvx_x {
 void *(*x_open)(const char *);                               /* XOpenDisplay */
 unsigned long (*x_root)(void *);                             /* XDefaultRootWindow */
 unsigned long (*x_create)(void *, unsigned long, int, int, unsigned, unsigned, unsigned,
                           unsigned long, unsigned long);     /* XCreateSimpleWindow */
 int (*x_layer)(void *, unsigned long, int);                  /* XdxSetLayer */
 int (*x_buffer)(void *, unsigned long, int, uint32_t, int, int, int);   /* XdxSetWindowBuffer */
 int (*x_update)(void *, unsigned long, void *, int);         /* XdxUpdateWindow (one XRectangle) */
 int (*x_map)(void *, unsigned long);
 int (*x_unmap)(void *, unsigned long);
 int (*x_destroy)(void *, unsigned long);
 int (*x_sync)(void *, int);
 int (*x_close)(void *);                                      /* XCloseDisplay */
 void *(*x_handler)(void *);                                  /* XSetErrorHandler */
 int (*ucdd_map)(uint32_t);
 int (*ucdd_info)(uint32_t, void *);
 int (*ucdd_unmap)(uint32_t);
 uint8_t *(*buffer)(uint32_t address);                        /* CPU pointer of the UCDD buffer */
 int (*x_flush)(void *);                                      /* optional: send without waiting */
};
typedef void (*ub_dvx_log_fn)(const char *fmt, ...);

/* The window: owned by one thread, no lock. */
struct ub_pres_screen {
 void *dpy;
 unsigned long win;
 uint8_t *buf;
 uint32_t address;
 int ucdd, mapped;
};

/* Every X protocol error of this process's display connections: the handler counts them and keeps the
 * last one's error and request codes (stock ESL installs its own handler on each Open; without one,
 * Xlib's default exits the process on any error). Xlib hands the handler an XErrorEvent, laid out as
 * below on every ABI (XID and serial are unsigned long); on the player _XError (libX11 1.82 and 1.85,
 * 0x296183d8) fills error_code at byte 16 and request_code at 17. */
struct ub_x_error_event {
 int type;
 void *display;
 unsigned long resourceid, serial;
 unsigned char error_code, request_code, minor_code;
};
static volatile uint32_t ub_dvx_x_errors;
static volatile uint32_t ub_dvx_x_last;   /* error_code | request_code << 8 of the last error */
static int ub_dvx_x_error(void *dpy, void *event) {
 const struct ub_x_error_event *e = (const struct ub_x_error_event *)event;
 (void)dpy;
 if (e) __atomic_store_n(&ub_dvx_x_last, (uint32_t)e->error_code | (uint32_t)e->request_code << 8, __ATOMIC_RELAXED);
 __atomic_add_fetch(&ub_dvx_x_errors, 1, __ATOMIC_RELAXED);
 return 0;
}

/* ------------------------------------------- rectangle sets in the buffer */
static int ub_dvx_overlap(struct ub_rect a, struct ub_rect b) {
 return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}
static struct ub_rect ub_dvx_union(struct ub_rect a, struct ub_rect b) {
 uint32_t x0 = a.x < b.x ? a.x : b.x, y0 = a.y < b.y ? a.y : b.y;
 uint32_t x1 = (uint32_t)a.x + a.w > (uint32_t)b.x + b.w ? (uint32_t)a.x + a.w : (uint32_t)b.x + b.w;
 uint32_t y1 = (uint32_t)a.y + a.h > (uint32_t)b.y + b.h ? (uint32_t)a.y + a.h : (uint32_t)b.y + b.h;
 struct ub_rect r = {(uint16_t)x0, (uint16_t)y0, (uint16_t)(x1 - x0), (uint16_t)(y1 - y0)};
 return r;
}
/* Adds r to a set of at most cap rectangles: overlapping ones merge (no
 * pixel is sent twice); a full set merges r into its first. */
static unsigned ub_dvx_rects_add(struct ub_rect *list, unsigned n, unsigned cap, struct ub_rect r) {
 unsigned i;
 int merged = 1;
 if (!r.w || !r.h) return n;
 for (i = 0; i < n; i++) if (ub_dvx_overlap(list[i], r)) { list[i] = ub_dvx_union(list[i], r); break; }
 if (i == n) { if (n < cap) { list[n++] = r; return n; } list[0] = ub_dvx_union(list[0], r); }
 while (merged) {               /* a merge can make two others overlap */
  unsigned a, b;
  merged = 0;
  for (a = 0; a < n && !merged; a++)
   for (b = a + 1; b < n && !merged; b++)
    if (ub_dvx_overlap(list[a], list[b])) { list[a] = ub_dvx_union(list[a], list[b]); list[b] = list[--n]; merged = 1; }
 }
 return n;
}
/* r clipped to the canvas; 0 when nothing is left. */
static int ub_dvx_clip(struct ub_rect *r) {
 if (r->x >= UB_CANVAS_W || r->y >= UB_CANVAS_H || !r->w || !r->h) return 0;
 if ((uint32_t)r->x + r->w > UB_CANVAS_W) r->w = (uint16_t)(UB_CANVAS_W - r->x);
 if ((uint32_t)r->y + r->h > UB_CANVAS_H) r->h = (uint16_t)(UB_CANVAS_H - r->y);
 return 1;
}
static void ub_dvx_zero(uint8_t *buf, uint32_t stride, struct ub_rect r) {
 uint32_t y;
 for (y = r.y; y < (uint32_t)r.y + r.h; y++) memset(buf + (size_t)y * stride + (size_t)r.x * 4u, 0, (size_t)r.w * 4u);
}


static void ub_dvx_win_fill(struct ub_pres_screen *s, struct ub_rect r) {
 uint32_t y;
 for (y = r.y; y < (uint32_t)r.y + r.h && y < UB_CANVAS_H; y++) {
  uint32_t *p = (uint32_t *)(void *)(s->buf + (size_t)y * UB_DVX_PITCH);
  uint32_t x;
  for (x = r.x; x < (uint32_t)r.x + r.w && x < UB_CANVAS_W; x++) p[x] = 0;
 }
}
static void ub_dvx_win_clear(struct ub_pres_screen *s) {
 struct ub_rect all = {0, 0, UB_CANVAS_W, UB_CANVAS_H};
 ub_dvx_win_fill(s, all);
}
static void ub_dvx_win_sync(struct ub_pres_screen *s, const struct ub_dvx_x *x) { if (s->dpy && x->x_sync) x->x_sync(s->dpy, 0); }

/* Opens the window over UCDD 0x333, cleared and not mapped, with one XSync. 0, or -1 with nothing left
 * open (no latch: the caller keeps its own). */
static int ub_dvx_win_open(struct ub_pres_screen *s, const struct ub_dvx_x *x, ub_dvx_log_fn log) {
 uint32_t info[16];
 int rc;
 if (s->dpy) return 0;
 if (!x->x_open || !x->x_create || !x->x_buffer || !x->ucdd_map || !x->ucdd_info || !x->buffer) return -1;
 if (x->x_handler) x->x_handler((void *)ub_dvx_x_error);
 s->dpy = x->x_open(":0.9");
 if (!s->dpy) { log("XOpenDisplay(:0.9) failed"); return -1; }
 s->win = x->x_create(s->dpy, x->x_root(s->dpy), 0, 0, UB_CANVAS_W, UB_CANVAS_H, 0, 0, 0xffffff00ul);
 if (!s->win) { log("XCreateSimpleWindow 1920x1080 failed"); goto fail; }
 x->x_layer(s->dpy, s->win, 0);
 if ((rc = x->ucdd_map(UB_DVX_UCDD_ID)) != 0) { log("UCDD_Map_Mem(0x333) failed %d", rc); goto fail; }
 s->ucdd = 1;
 memset(info, 0, sizeof info);
 if ((rc = x->ucdd_info(UB_DVX_UCDD_ID, info)) != 0 || info[1] == 3) {
  log("UCDD_Get_MemInfo(0x333) failed %d type %u", rc, info[1]);
  goto fail;
 }
 log("UCDD 0x333 P=%08x V=%08x S=%u", info[2], info[3], info[4]);
 /* The buffer address is what native passes both to XdxSetWindowBuffer and,
  * through its identity memtrans check, to TiCreatePixmap. */
 if (info[4] < UB_DVX_BUFFER_BYTES || (info[2] & 3u)) {
  log("UCDD 0x333 is smaller than 1920x1080x4; PGS needs the full buffer");
  goto fail;
 }
 s->address = info[2];
 s->buf = x->buffer(info[2]);
 if (!s->buf) { log("UCDD 0x333 address %08x unusable", info[2]); goto fail; }
 rc = x->x_buffer(s->dpy, s->win, 0, s->address, (int)UB_DVX_PITCH, (int)UB_CANVAS_W, (int)UB_CANVAS_H);
 log("XdxSetWindowBuffer 1920x1080 pitch 7680 -> %d", rc);
 ub_dvx_win_clear(s);
 s->mapped = 0;
 if (x->x_sync) x->x_sync(s->dpy, 0);
 return 0;
fail:
 if (s->win && x->x_destroy) x->x_destroy(s->dpy, s->win);
 s->win = 0;
 if (s->ucdd && x->ucdd_unmap) x->ucdd_unmap(UB_DVX_UCDD_ID);
 s->ucdd = 0;
 if (x->x_close) x->x_close(s->dpy);
 s->dpy = 0;
 s->buf = 0;
 return -1;
}
/* Clears the whole buffer, unmaps and releases everything: destroy, XSync, XCloseDisplay,
 * UCDD_Unmap_Mem. Nothing of it is left. */
static void ub_dvx_win_close(struct ub_pres_screen *s, const struct ub_dvx_x *x) {
 if (!s->dpy) return;
 if (s->buf) ub_dvx_win_clear(s);
 if (s->mapped && x->x_unmap) x->x_unmap(s->dpy, s->win);
 if (x->x_destroy) x->x_destroy(s->dpy, s->win);
 if (x->x_sync) x->x_sync(s->dpy, 0);
 if (x->x_close) x->x_close(s->dpy);
 if (s->ucdd && x->ucdd_unmap) x->ucdd_unmap(UB_DVX_UCDD_ID);
 s->dpy = 0; s->win = 0; s->buf = 0; s->ucdd = 0; s->mapped = 0;
}
/* Map (transparent until something is drawn) or unmap, then XSync. */
static void ub_dvx_win_map(struct ub_pres_screen *s, const struct ub_dvx_x *x, int on) {
 if (!s->dpy || s->mapped == !!on) return;
 if (on && x->x_map) x->x_map(s->dpy, s->win);
 if (!on && x->x_unmap) x->x_unmap(s->dpy, s->win);
 s->mapped = !!on;
 ub_dvx_win_sync(s, x);
}
#endif
