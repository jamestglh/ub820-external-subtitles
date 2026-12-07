/* libpgs host/ARM test: reference-model comparisons, golden checksums,
 * streaming equivalence, index/seek, malformed input and mutation fuzzing.
 * Optional: PGS_PNG_DIR (compile-time define or environment) receives PNGs. */
#include "lib/pgs/pgs.h"
#include "pgs_encoder.h"
#include "pgs_png.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifndef PGS_FUZZ_ITERS
#define PGS_FUZZ_ITERS 4000
#endif
#ifndef PGS_PREFIX_STEP
#define PGS_PREFIX_STEP 1
#endif
#ifndef PGS_PERF_SETS
#define PGS_PERF_SETS 1500
#endif

static const char *NAME = "pgs_test";
#define CHECK(c) do { if (!(c)) { printf("%s FAILED: %s:%d: %s\n", NAME, __FILE__, __LINE__, #c); exit(1); } } while (0)

#define W 1920
#define H 1080
#define STRIDE (W + 64)
#define GUARD 0xa5

/* ------------------------------------------------------------ utilities */
static uint32_t rng_state = 0x12345678u;
static uint32_t rnd(void) {
 uint32_t x = rng_state;
 x ^= x << 13; x ^= x >> 17; x ^= x << 5;
 return rng_state = x;
}
static uint64_t fnv(uint64_t h, const void *p, size_t n) {
 const uint8_t *b = p;
 while (n--) { h ^= *b++; h *= 0x100000001b3ull; }
 return h;
}
#define FNV0 0xcbf29ce484222325ull

static struct timg *img_new(uint16_t w, uint16_t h) {
 struct timg *i = malloc(sizeof *i);
 CHECK(i);
 i->w = w; i->h = h;
 i->px = calloc((size_t)w * h, 1);
 CHECK(i->px);
 return i;
}
static void img_free(struct timg *i) { if (i) { free(i->px); free(i); } }
static uint32_t hash3(uint32_t a, uint32_t b, uint32_t c) {
 uint32_t h = a * 0x9e3779b1u ^ b * 0x85ebca77u ^ c * 0xc2b2ae3du;
 h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12;
 return h;
}
/* Subtitle-like: transparent background, glyph blocks with outline and
 * anti-aliased edges; long runs, short runs and single pixels. */
static struct timg *img_text(uint16_t w, uint16_t h, uint32_t seed) {
 struct timg *i = img_new(w, h);
 unsigned x, y;
 for (y = 0; y < h; y++)
  for (x = 0; x < w; x++) {
   uint32_t cell = hash3(x / 9, y / 13, seed), v = 0;
   if (y > h / 8u && y < h - h / 8u && x > w / 16u && x < w - w / 16u && (cell & 3)) {
    unsigned lx = x % 9, ly = y % 13;
    if (lx == 0 || ly == 0) v = 2;
    else if (lx == 1 || ly == 1) v = 3 + (hash3(x, y, seed) & 3);
    else v = 1;
   }
   if (!(hash3(x, y, seed ^ 0x55) % 97)) v = 7 + hash3(y, x, seed) % 240;
   i->px[(size_t)y * w + x] = (uint8_t)v;
  }
 return i;
}
static struct timg *img_noise(uint16_t w, uint16_t h, uint32_t seed) {
 struct timg *i = img_new(w, h);
 size_t k;
 for (k = 0; k < (size_t)w * h; k++) i->px[k] = (uint8_t)(1 + hash3((uint32_t)k, seed, 7) % 255);
 return i;
}

static struct tpal P0[256], P1[256];
static int P0n, P1n;
static void palettes_init(void) {
 int i;
 P0n = 0;
 P0[P0n++] = (struct tpal){0, 16, 128, 128, 0};
 P0[P0n++] = (struct tpal){1, 235, 128, 128, 255};
 P0[P0n++] = (struct tpal){2, 16, 128, 128, 255};
 P0[P0n++] = (struct tpal){3, 126, 128, 128, 128};
 P0[P0n++] = (struct tpal){4, 210, 146, 16, 255};
 P0[P0n++] = (struct tpal){5, 41, 110, 240, 200};
 P0[P0n++] = (struct tpal){6, 63, 240, 102, 255};
 for (i = 7; i < 255; i++)
  P0[P0n++] = (struct tpal){(uint8_t)i, (uint8_t)(16 + i * 219 / 255), (uint8_t)(128 + (i * 37) % 60 - 30),
                            (uint8_t)(128 - (i * 53) % 60 + 30), (uint8_t)i};
 P0[P0n++] = (struct tpal){255, 235, 128, 128, 255};   /* must still come out transparent */
 P1n = P0n;
 for (i = 0; i < P0n; i++) { P1[i] = P0[i]; P1[i].a = P0[i].a / 2; }
}
static void ref_palette(struct pgs_ycbcra *out, const struct tpal *p, int n) {
 int i;
 for (i = 0; i < 256; i++) out[i] = (struct pgs_ycbcra){16, 128, 128, 0};
 for (i = 0; i < n; i++) out[p[i].idx] = (struct pgs_ycbcra){p[i].y, p[i].cb, p[i].cr, p[i].a};
 out[255] = (struct pgs_ycbcra){16, 128, 128, 0};
}

/* Reference compositor: per canvas pixel, independent of the decoder's
 * run-based clipping. */
static void ref_canvas(uint8_t *out, unsigned cw, unsigned ch, const struct twin *win, int nwin,
                       const struct tcomp *comp, const struct timg *const *imgs, int n) {
 int i, k;
 memset(out, 0xff, (size_t)W * H);
 for (i = 0; i < n; i++) {
  const struct tcomp *c = &comp[i];
  const struct timg *im = imgs[i];
  long wx0 = 0, wy0 = 0, wx1 = cw, wy1 = ch;
  unsigned X, Y;
  if (!im) continue;
  for (k = 0; k < nwin; k++)
   if (win[k].id == c->win) {
    wx0 = win[k].x; wy0 = win[k].y; wx1 = (long)win[k].x + win[k].w; wy1 = (long)win[k].y + win[k].h;
    break;
   }
  for (Y = 0; Y < ch; Y++)
   for (X = 0; X < cw; X++) {
    long ox, oy;
    if ((long)X < wx0 || (long)X >= wx1 || (long)Y < wy0 || (long)Y >= wy1) continue;
    ox = (long)X - c->x + (c->cropped ? c->cx : 0);
    oy = (long)Y - c->y + (c->cropped ? c->cy : 0);
    if (c->cropped && (ox < c->cx || ox >= (long)c->cx + c->cw || oy < c->cy || oy >= (long)c->cy + c->ch)) continue;
    if (ox < 0 || oy < 0 || ox >= im->w || oy >= im->h) continue;
    out[(size_t)Y * W + X] = im->px[(size_t)oy * im->w + ox];
   }
 }
}

/* ------------------------------------------------------------- harness */
struct harness {
 struct pgs_reader rd;
 struct pgs_decoder dec;
 uint8_t *canvas, *arena;
 size_t arena_size;
};
static struct harness *h_new(size_t arena_size, unsigned options) {
 struct harness *h = malloc(sizeof *h);
 CHECK(h);
 h->canvas = malloc((size_t)STRIDE * H);   /* exact size: ASan catches row overruns */
 h->arena = malloc(arena_size);
 CHECK(h->canvas && h->arena);
 memset(h->canvas, GUARD, (size_t)STRIDE * H);
 h->arena_size = arena_size;
 pgs_reader_init(&h->rd, 0);
 CHECK(pgs_decoder_init(&h->dec, h->canvas, (size_t)STRIDE * H, STRIDE, h->arena, arena_size, options) == PGS_OK);
 return h;
}
static void h_free(struct harness *h) { free(h->canvas); free(h->arena); free(h); }
static void h_guard(const struct harness *h) {
 unsigned y, x;
 for (y = 0; y < H; y++)
  for (x = W; x < STRIDE; x++) CHECK(h->canvas[(size_t)y * STRIDE + x] == GUARD);
}
static int canvas_equal(const struct harness *h, const uint8_t *ref) {
 unsigned y;
 for (y = 0; y < H; y++)
  if (memcmp(h->canvas + (size_t)y * STRIDE, ref + (size_t)y * W, W)) return 0;
 return 1;
}
static void frame_invariants(const struct harness *h, const struct pgs_frame *f) {
 unsigned i;
 CHECK(f->pixels == h->canvas && f->stride == STRIDE);
 CHECK(f->width <= W && f->height <= H);
 CHECK(f->dirty_count <= PGS_MAX_DIRTY && f->object_count <= 2 && f->window_count <= 2);
 for (i = 0; i < f->dirty_count; i++)
  CHECK(f->dirty[i].w && f->dirty[i].h && (unsigned)f->dirty[i].x + f->dirty[i].w <= W &&
        (unsigned)f->dirty[i].y + f->dirty[i].h <= H);
 for (i = 0; i < f->object_count; i++)
  if (f->objects[i].drawn) CHECK((unsigned)f->objects[i].area.x + f->objects[i].area.w <= f->width &&
                                 (unsigned)f->objects[i].area.y + f->objects[i].area.h <= f->height);
 CHECK(f->palette[255].a == 0);
}
static uint64_t frame_digest(const struct pgs_frame *f) {
 uint64_t d = FNV0;
 unsigned y;
 uint8_t meta[12];
 for (y = 0; y < f->height; y++) d = fnv(d, f->pixels + (size_t)y * f->stride, f->width);
 d = fnv(d, f->palette, sizeof f->palette);
 d = fnv(d, f->dirty, sizeof f->dirty[0] * f->dirty_count);
 meta[0] = f->pixels_changed; meta[1] = f->palette_changed; meta[2] = f->size_changed; meta[3] = f->empty;
 meta[4] = f->forced; meta[5] = f->composition_state; meta[6] = f->palette_id; meta[7] = f->dirty_count;
 meta[8] = f->pts >> 24; meta[9] = f->pts >> 16; meta[10] = f->pts >> 8; meta[11] = f->pts;
 return fnv(d, meta, sizeof meta);
}
/* ARGB of the visible canvas: the golden value; optionally a PNG. */
static uint64_t frame_argb(const struct pgs_frame *f, const char *png_name) {
 uint32_t pal[256], *img = malloc((size_t)f->width * f->height * 4 + 4);
 uint64_t d = FNV0;
 unsigned x, y;
 const char *dir = getenv("PGS_PNG_DIR");
#ifdef PGS_PNG_DIR
 if (!dir) dir = PGS_PNG_DIR;
#endif
 CHECK(img);
 pgs_palette_to_argb32(f->palette, pal, pgs_matrix_for_size(f->width, f->height));
 for (y = 0; y < f->height; y++)
  for (x = 0; x < f->width; x++) {
   uint32_t p = pal[f->pixels[(size_t)y * f->stride + x]];
   uint8_t b[4] = {p >> 24, p >> 16, p >> 8, p};
   img[(size_t)y * f->width + x] = p;
   d = fnv(d, b, 4);
  }
 if (dir && png_name) {
  char path[512];
  mkdir(dir, 0755);
  snprintf(path, sizeof path, "%s/%s.png", dir, png_name);
  CHECK(!png_write_argb(path, img, f->width, f->height));
 }
 free(img);
 return d;
}

typedef void (*frame_cb)(struct harness *, const struct pgs_frame *, int, void *);
enum { FEED_WHOLE, FEED_BYTES, FEED_RANDOM };
/* Returns the number of frames. */
static int decode(struct harness *h, const uint8_t *data, size_t n, int mode, frame_cb cb, void *ctx) {
 int frames = 0;
 size_t pos = 0;
 while (pos < n) {
  size_t chunk = mode == FEED_WHOLE ? n - pos : mode == FEED_BYTES ? 1 : 1 + rnd() % 70000;
  const uint8_t *p;
  size_t left;
  struct pgs_segment seg;
  if (chunk > n - pos) chunk = n - pos;
  p = data + pos;
  left = chunk;
  while (pgs_reader_next(&h->rd, &p, &left, &seg) == 1) {
   int r = pgs_decoder_segment(&h->dec, &seg);
   CHECK(r == PGS_OK || r == PGS_FRAME || r == PGS_IGNORED);
   if (r == PGS_FRAME) {
    const struct pgs_frame *f = pgs_decoder_frame(&h->dec);
    frame_invariants(h, f);
    if (cb) cb(h, f, frames, ctx);
    frames++;
   }
  }
  CHECK(left == 0);
  pos += chunk;
 }
 h_guard(h);
 return frames;
}

static struct pgs_scanner last_scan;
/* Index a buffer the way a device would index a file: header reads + seeks. */
static size_t scan(const uint8_t *data, size_t n, struct pgs_index_entry *out, size_t max, uint64_t *bytes_read) {
 struct pgs_scanner s;
 uint64_t off;
 uint32_t want;
 size_t count = 0, guard = 0;
 pgs_scan_init(&s, 0);
 if (bytes_read) *bytes_read = 0;
 while ((want = pgs_scan_want(&s, &off)) != 0) {
  size_t got = off >= n ? 0 : (n - off < want ? n - off : want);
  struct pgs_index_entry e;
  int r = pgs_scan_feed(&s, data + (off >= n ? n : off), got, &e);
  CHECK(r == 0 || r == 1);
  if (bytes_read) *bytes_read += got;
  if (r == 1) {
   CHECK(e.offset < n || n == 0);
   if (count) CHECK(e.offset > out[count - 1].offset);
   if (count < max) out[count] = e;
   count++;
  }
  CHECK(++guard < 100000000u);
 }
 last_scan = s;
 return count;
}

/* LT19: how the scan ended, the sticky damage and the usable count. A set is usable when
 * it is complete (END seen) and draws an object: clears and object-less palette updates are not. */
static void scan_ends(const struct tbuf *b, size_t n, uint8_t end, uint8_t damaged, uint32_t usable, size_t entries, const char *what) {
 struct pgs_index_entry idx[16];
 size_t got = scan(b->p, n, idx, 16, 0);
 if (last_scan.end != end || last_scan.damaged != damaged || last_scan.usable != usable || got != entries) {
  printf("%s FAILED: scan end %s: end %u damaged %u usable %u entries %u, want %u %u %u %u\n", NAME, what,
         last_scan.end, last_scan.damaged, (unsigned)last_scan.usable, (unsigned)got, end, damaged, (unsigned)usable, (unsigned)entries);
  exit(1);
 }
}
static void seg_raw(struct tbuf *b, uint8_t type, const uint8_t *p, size_t n);
static void pcs_raw(struct tbuf *b, uint16_t w, uint16_t h, uint8_t state, uint8_t count, const uint8_t *objs, size_t on);
static void test_scan_ends(void) {
 struct timg *a = img_text(300, 40, 7);
 struct tbuf s = {0}, g = {0}, junk = {0};
 struct tds ds = {0};
 size_t set1, set2, clear, pal;
 uint8_t garbage[40];
 memset(garbage, 'x', sizeof garbage);   /* no "PG" anywhere: the scanner finds no header in it */
 ds.pts = 90000; ds.w = W; ds.h = H; ds.state = PGS_STATE_EPOCH_START;
 ds.nwin = 1; ds.win[0] = (struct twin){0, 660, 900, 300, 40};
 ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 0, .x = 660, .y = 900, .win = 0};
 ds.has_pds = 1; ds.npal = P0n; ds.pal = P0;
 ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, a, T_RLE_CANONICAL};
 t_ds(&s, &ds); set1 = s.n;                          /* set 1: draws A */
 ds.pts = 180000; ds.number = 1; ds.state = PGS_STATE_NORMAL; ds.ncomp = 0; ds.has_pds = 0; ds.nobj = 0;
 t_ds(&s, &ds); clear = s.n;                         /* set 2: a clear */
 ds.pts = 270000; ds.number = 2; ds.pal_update = 1; ds.has_pds = 1; ds.nwin = -1;
 t_ds(&s, &ds); pal = s.n;                           /* set 3: a palette update with no object */
 ds.pts = 360000; ds.number = 3; ds.pal_update = 0; ds.state = PGS_STATE_ACQUISITION; ds.nwin = 1; ds.ncomp = 1; ds.nobj = 1;
 t_ds(&s, &ds); set2 = s.n;                          /* set 4: draws A again */
 (void)clear; (void)pal;
 scan_ends(&s, s.n, PGS_END_CLEAN, 0, 2, 4, "complete");
 scan_ends(&s, 0, PGS_END_CLEAN, 0, 0, 0, "zero bytes");
 scan_ends(&s, set1, PGS_END_CLEAN, 0, 1, 1, "one set");
 scan_ends(&s, s.n - 5, PGS_END_TRUNCATED, 1, 1, 4, "cut in the last END header");
 scan_ends(&s, 13 + 5, PGS_END_TRUNCATED, 1, 0, 1, "cut in the first PCS");
 scan_ends(&s, 13 + 19 + 13 + 4, PGS_END_TRUNCATED, 1, 0, 1, "cut in a segment body (claims past the end)");
 scan_ends(&s, set1 + 13 + 19 + 13 + 4, PGS_END_TRUNCATED, 1, 1, 2, "a valid set, then a cut");
 {   /* the clear-only and palette-only files: clean, nothing usable */
  struct tbuf c = {0};
  tb_put(&c, s.p + set1, clear - set1);
  scan_ends(&c, c.n, PGS_END_CLEAN, 0, 0, 1, "clear only");
  c.n = 0; tb_put(&c, s.p + clear, pal - clear);
  scan_ends(&c, c.n, PGS_END_CLEAN, 0, 0, 1, "palette update only");
  tb_free(&c);
 }
 /* resync: garbage between sets is damage, sticky through a later complete set; at the end it is RESYNC */
 tb_put(&g, s.p, set1); tb_put(&g, garbage, sizeof garbage); tb_put(&g, s.p + pal, set2 - pal);
 scan_ends(&g, g.n, PGS_END_CLEAN, 1, 2, 2, "resynchronised, then complete");
 tb_put(&junk, s.p, set1); tb_put(&junk, garbage, sizeof garbage);
 scan_ends(&junk, junk.n, PGS_END_RESYNC, 1, 1, 1, "garbage to the end");
 {   /* a segment whose body is skipped, last in the file: its last byte decides (complete CLEAN, cut TRUNCATED) */
  struct tbuf t = {0};
  uint8_t pds[1 + 2 * 5] = {0, 0};
  tb_put(&t, s.p, s.n); t_segment(&t, 0x14, 99, pds, sizeof pds);
  scan_ends(&t, t.n, PGS_END_CLEAN, 0, 2, 4, "a complete skipped segment after the last END");
  scan_ends(&t, t.n - 3, PGS_END_TRUNCATED, 0, 2, 4, "that segment's body cut");
  tb_free(&t);
 }
 {   /* PCS records the decoder rejects are damage and never usable: an object count without its descriptor
      * bytes, a zero-length PCS */
  struct tbuf t = {0};
  pcs_raw(&t, W, H, 0x80, 1, 0, 0); seg_raw(&t, 0x80, 0, 0);
  scan_ends(&t, t.n, PGS_END_CLEAN, 1, 0, 0, "a PCS counting an object it does not describe");
  t.n = 0; seg_raw(&t, 0x16, 0, 0); seg_raw(&t, 0x80, 0, 0);
  scan_ends(&t, t.n, PGS_END_CLEAN, 1, 0, 0, "a zero-length PCS");
  t.n = 0; tb_put(&t, s.p, set1); pcs_raw(&t, W, H, 0x80, 1, 0, 0); seg_raw(&t, 0x80, 0, 0); tb_put(&t, s.p + pal, set2 - pal);
  scan_ends(&t, t.n, PGS_END_CLEAN, 1, 2, 2, "a rejected PCS between valid sets (recovered after it)");
  tb_free(&t);
 }
 tb_free(&s); tb_free(&g); tb_free(&junk); img_free(a);
}

/* --------------------------------------------------------- scenarios */
struct expect {
 int n;
 uint8_t *ref[8];
 struct pgs_ycbcra pal[8][256];
 uint64_t golden[8];
 const char *name;
 uint64_t got[8];
 uint64_t digest[8];
 struct pgs_frame meta[8];
};
static void expect_cb(struct harness *h, const struct pgs_frame *f, int i, void *ctx) {
 struct expect *e = ctx;
 char png[64];
 (void)h;
 CHECK(i < e->n);
 if (e->ref[i]) CHECK(canvas_equal(h, e->ref[i]));
 CHECK(!memcmp(f->palette, e->pal[i], sizeof f->palette));
 snprintf(png, sizeof png, "%s_%d", e->name, i);
 e->got[i] = frame_argb(f, png);
 e->digest[i] = frame_digest(f);
 memcpy(&e->meta[i], f, sizeof *f);
}
static void expect_free(struct expect *e) {
 int i;
 for (i = 0; i < 8; i++) free(e->ref[i]);
}
static uint8_t *ref_new(void) { uint8_t *r = malloc((size_t)W * H); CHECK(r); return r; }
static int golden_misses;
static void golden(const struct expect *e) {
 int i;
 for (i = 0; i < e->n; i++)
  if (e->golden[i] != e->got[i]) {
   printf("golden %s_%d: expected 0x%016llxull got 0x%016llxull\n", e->name, i,
          (unsigned long long)e->golden[i], (unsigned long long)e->got[i]);
   golden_misses++;
  }
}
/* Decode the same stream whole, byte by byte and in random chunks. */
static void run_expect(const struct tbuf *s, struct expect *e, size_t arena, unsigned opts) {
 int mode;
 uint64_t first[8];
 for (mode = FEED_WHOLE; mode <= FEED_RANDOM; mode++) {
  struct harness *h = h_new(arena, opts);
  int frames = decode(h, s->p, s->n, mode, expect_cb, e), i;
  CHECK(frames == e->n);
  CHECK(h->rd.resync_bytes == 0);
  for (i = 0; i < e->n; i++) {
   if (mode == FEED_WHOLE) first[i] = e->digest[i];
   else CHECK(first[i] == e->digest[i]);
  }
  h_free(h);
 }
}

static struct tbuf S4;
static size_t S4_off[5];

static void test_basic(void) {
 struct timg *a = img_text(600, 80, 1);
 struct tbuf s = {0};
 struct expect e = {0};
 struct tds ds = {0};
 ds.pts = 90000; ds.w = W; ds.h = H; ds.state = PGS_STATE_EPOCH_START;
 ds.nwin = 1; ds.win[0] = (struct twin){0, 660, 900, 600, 80};
 ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 0, .x = 660, .y = 900, .win = 0};
 ds.has_pds = 1; ds.npal = P0n; ds.pal = P0;
 ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, a, T_RLE_CANONICAL};
 t_ds(&s, &ds);
 ds.pts = 270000; ds.number = 1; ds.state = PGS_STATE_NORMAL; ds.ncomp = 0; ds.has_pds = 0; ds.nobj = 0;
 t_ds(&s, &ds);
 e.n = 2; e.name = "basic";
 e.ref[0] = ref_new();
 { const struct timg *im[1] = {a}; struct tcomp c = {.obj = 0, .x = 660, .y = 900, .win = 0};
   struct twin w = {0, 660, 900, 600, 80}; ref_canvas(e.ref[0], W, H, &w, 1, &c, im, 1); }
 e.ref[1] = ref_new(); ref_canvas(e.ref[1], W, H, 0, 0, 0, 0, 0);
 ref_palette(e.pal[0], P0, P0n); ref_palette(e.pal[1], P0, P0n);
 e.golden[0] = 0x6a472ae7615b2abeull; e.golden[1] = 0x97d30483e5dd6325ull;
 run_expect(&s, &e, PGS_RECOMMENDED_ARENA, 0);
 golden(&e);
 CHECK(e.meta[0].size_changed && e.meta[0].dirty_count == 1 && e.meta[0].dirty[0].w == W && e.meta[0].dirty[0].h == H);
 CHECK(e.meta[0].pixels_changed && e.meta[0].palette_changed && !e.meta[0].empty && e.meta[0].pts == 90000);
 CHECK(e.meta[0].composition_state == PGS_STATE_EPOCH_START && e.meta[0].object_count == 1);
 CHECK(e.meta[0].frame_rate == 0x10);   /* the encoder writes 23.976 */
 CHECK(e.meta[0].objects[0].drawn && e.meta[0].objects[0].area.x == 660 && e.meta[0].objects[0].area.w == 600);
 CHECK(e.meta[1].empty && !e.meta[1].size_changed && e.meta[1].pixels_changed && !e.meta[1].palette_changed);
 CHECK(e.meta[1].dirty_count == 1 && e.meta[1].dirty[0].x == 660 && e.meta[1].dirty[0].y == 900 &&
       e.meta[1].dirty[0].w == 600 && e.meta[1].dirty[0].h == 80);
 expect_free(&e);
 tb_free(&s);
 img_free(a);
 /* Every prefix of a small two-set stream decodes without overrun; a frame
  * appears exactly when its END segment is complete. */
 {
  struct timg *small = img_text(120, 24, 2);
  struct tbuf t = {0};
  struct tds d2 = {0};
  struct harness *h = h_new(PGS_MIN_ARENA, 0);
  size_t cut, end1;
  d2.pts = 1; d2.w = W; d2.h = H; d2.state = PGS_STATE_EPOCH_START;
  d2.nwin = 1; d2.win[0] = (struct twin){0, 10, 10, 120, 24};
  d2.ncomp = 1; d2.comp[0] = (struct tcomp){.obj = 0, .x = 10, .y = 10};
  d2.has_pds = 1; d2.npal = 8; d2.pal = P0;
  d2.nobj = 1; d2.obj[0] = (struct tobj){0, 0, small, 0};
  t_ds(&t, &d2);
  end1 = t.n;
  d2.pts = 2; d2.state = PGS_STATE_NORMAL; d2.ncomp = 0; d2.nobj = 0; d2.has_pds = 0;
  t_ds(&t, &d2);
  for (cut = 0; cut <= t.n; cut += PGS_PREFIX_STEP) {
   int frames;
   pgs_reader_init(&h->rd, 0);
   pgs_decoder_reset(&h->dec);
   frames = decode(h, t.p, cut, FEED_WHOLE, 0, 0);
   CHECK(frames == (cut >= t.n ? 2 : cut >= end1 ? 1 : 0));
  }
  h_free(h);
  tb_free(&t);
  img_free(small);
 }
}

static void test_two_objects(void) {
 struct timg *a = img_text(400, 60, 2), *b = img_text(800, 100, 3);
 struct tbuf s = {0};
 struct expect e = {0}, ef = {0};
 struct tds ds = {0};
 struct tcomp c0 = {.obj = 1, .x = 760, .y = 100, .win = 0};
 struct tcomp c1 = {.obj = 2, .x = 560, .y = 880, .win = 1, .forced = 1, .cropped = 1, .cx = 100, .cy = 10, .cw = 500, .ch = 70};
 struct twin w0 = {0, 760, 100, 400, 60}, w1 = {1, 560, 880, 500, 70};
 ds.pts = 1000; ds.w = W; ds.h = H; ds.state = PGS_STATE_EPOCH_START;
 ds.nwin = 2; ds.win[0] = w0; ds.win[1] = w1;
 ds.ncomp = 2; ds.comp[0] = c0; ds.comp[1] = c1;
 ds.has_pds = 1; ds.npal = P0n; ds.pal = P0;
 ds.nobj = 2; ds.obj[0] = (struct tobj){1, 0, a, T_RLE_CANONICAL}; ds.obj[1] = (struct tobj){2, 0, b, T_RLE_LONG};
 t_ds(&s, &ds);
 /* Normal case: object 1 moves to a new window; no ODS, no PDS. */
 ds.pts = 5000; ds.number = 1; ds.state = PGS_STATE_NORMAL; ds.has_pds = 0; ds.nobj = 0;
 ds.nwin = 1; ds.win[0] = (struct twin){0, 100, 100, 400, 60};
 ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 1, .x = 100, .y = 100, .win = 0};
 t_ds(&s, &ds);
 e.n = 2; e.name = "two_objects";
 {
  const struct timg *im[2] = {a, b};
  struct tcomp cs[2] = {c0, c1};
  struct twin ws[2] = {w0, w1};
  struct twin wn = {0, 100, 100, 400, 60};
  struct tcomp cn = {.obj = 1, .x = 100, .y = 100, .win = 0};
  e.ref[0] = ref_new(); ref_canvas(e.ref[0], W, H, ws, 2, cs, im, 2);
  e.ref[1] = ref_new(); ref_canvas(e.ref[1], W, H, &wn, 1, &cn, im, 1);
  ef.ref[0] = ref_new(); { const struct timg *only[2] = {0, b}; ref_canvas(ef.ref[0], W, H, ws, 2, cs, only, 2); }
  ef.ref[1] = ref_new(); ref_canvas(ef.ref[1], W, H, 0, 0, 0, 0, 0);
 }
 ref_palette(e.pal[0], P0, P0n); ref_palette(e.pal[1], P0, P0n);
 memcpy(ef.pal, e.pal, sizeof e.pal);
 e.golden[0] = 0xb763a5f8419031f2ull; e.golden[1] = 0x4552448858b3816dull;
 run_expect(&s, &e, PGS_RECOMMENDED_ARENA, 0);
 golden(&e);
 CHECK(e.meta[0].forced && e.meta[0].object_count == 2);
 CHECK(e.meta[0].objects[1].forced && e.meta[0].objects[1].cropped && !e.meta[0].objects[0].forced);
 CHECK(e.meta[0].objects[1].area.x == 560 && e.meta[0].objects[1].area.y == 880 &&
       e.meta[0].objects[1].area.w == 500 && e.meta[0].objects[1].area.h == 70);
 CHECK(e.meta[0].objects[0].area.x == 760 && e.meta[0].objects[0].area.w == 400 && e.meta[0].objects[0].area.h == 60);
 CHECK(!e.meta[1].forced && e.meta[1].dirty_count == 3 && e.meta[1].window_count == 1);
 /* Forced-only: the unforced object is skipped, the clear frame stays clear. */
 ef.n = 2; ef.name = "two_objects_forced";
 ef.golden[0] = 0xd5d112d1b73770caull; ef.golden[1] = 0x97d30483e5dd6325ull;
 run_expect(&s, &ef, PGS_RECOMMENDED_ARENA, PGS_OPT_FORCED_ONLY);
 golden(&ef);
 CHECK(!ef.meta[0].objects[0].drawn && ef.meta[0].objects[1].drawn && ef.meta[1].empty);
 expect_free(&e); expect_free(&ef);
 tb_free(&s);
 img_free(a); img_free(b);
}

static void test_multi_fragment(void) {
 struct timg *n = img_noise(1920, 300, 4), *t = img_text(1000, 200, 9);
 struct tbuf s = {0};
 struct expect e = {0};
 struct tds ds = {0};
 size_t k, ods = 0;
 ds.pts = 10; ds.w = W; ds.h = H; ds.state = PGS_STATE_EPOCH_START;
 ds.nwin = 1; ds.win[0] = (struct twin){0, 0, 700, 1920, 300};
 ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 0, .x = 0, .y = 700, .win = 0};
 ds.has_pds = 1; ds.npal = P0n; ds.pal = P0;
 ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, n, T_RLE_CANONICAL};
 t_ds(&s, &ds);
 ds.pts = 20; ds.number = 1;
 ds.win[0] = (struct twin){0, 460, 100, 1000, 200};
 ds.comp[0] = (struct tcomp){.obj = 0, .x = 460, .y = 100, .win = 0};
 ds.obj[0] = (struct tobj){0, 1, t, T_RLE_LONG};
 t_ds(&s, &ds);
 for (k = 0; k + 13 <= s.n;) {
  CHECK(s.p[k] == 'P' && s.p[k + 1] == 'G');
  if (s.p[k + 10] == 0x15) ods++;
  k += 13 + ((size_t)s.p[k + 11] << 8 | s.p[k + 12]);
 }
 CHECK(ods >= 10);
 e.n = 2; e.name = "multi_fragment";
 {
  const struct timg *i0[1] = {n}, *i1[1] = {t};
  struct twin w0 = {0, 0, 700, 1920, 300}, w1 = {0, 460, 100, 1000, 200};
  struct tcomp c0 = {.obj = 0, .x = 0, .y = 700}, c1 = {.obj = 0, .x = 460, .y = 100};
  e.ref[0] = ref_new(); ref_canvas(e.ref[0], W, H, &w0, 1, &c0, i0, 1);
  e.ref[1] = ref_new(); ref_canvas(e.ref[1], W, H, &w1, 1, &c1, i1, 1);
 }
 ref_palette(e.pal[0], P0, P0n); ref_palette(e.pal[1], P0, P0n);
 e.golden[0] = 0x8f963d4c09d491f5ull; e.golden[1] = 0x85d3471fc98f6207ull;
 run_expect(&s, &e, PGS_RECOMMENDED_ARENA, 0);
 golden(&e);
 expect_free(&e);
 tb_free(&s);
 img_free(n); img_free(t);
}

static struct timg *S4a, *S4c;
static void build_s4(void) {
 struct tds ds = {0};
 S4a = img_text(500, 70, 5);
 S4c = img_text(700, 90, 6);
 ds.w = W; ds.h = H;
 ds.nwin = 1; ds.win[0] = (struct twin){0, 200, 800, 800, 200};
 ds.ncomp = 1;
 /* 0: epoch start */
 ds.pts = 1000; ds.state = PGS_STATE_EPOCH_START; ds.comp[0] = (struct tcomp){.obj = 0, .x = 200, .y = 800};
 ds.has_pds = 1; ds.npal = P0n; ds.pal = P0;
 ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, S4a, T_RLE_CANONICAL};
 S4_off[0] = t_ds(&S4, &ds);
 /* 1: normal, object 0 replaced and moved */
 ds.pts = 2000; ds.number = 1; ds.state = PGS_STATE_NORMAL; ds.has_pds = 0;
 ds.comp[0] = (struct tcomp){.obj = 0, .x = 300, .y = 850};
 ds.obj[0] = (struct tobj){0, 1, S4c, T_RLE_CANONICAL};
 S4_off[1] = t_ds(&S4, &ds);
 /* 2: palette-only update to palette 1, no WDS */
 ds.pts = 3000; ds.number = 2; ds.pal_update = 1; ds.pal_id = 1; ds.nwin = -1;
 ds.has_pds = 1; ds.pds_id = 1; ds.npal = P1n; ds.pal = P1; ds.nobj = 0;
 S4_off[2] = t_ds(&S4, &ds);
 /* 3: acquisition point repeating everything */
 ds.pts = 4000; ds.number = 3; ds.pal_update = 0; ds.state = PGS_STATE_ACQUISITION; ds.nwin = 1;
 ds.nobj = 1; ds.obj[0] = (struct tobj){0, 2, S4c, T_RLE_CANONICAL};
 S4_off[3] = t_ds(&S4, &ds);
 /* 4: clear */
 ds.pts = 5000; ds.number = 4; ds.state = PGS_STATE_NORMAL; ds.ncomp = 0; ds.has_pds = 0; ds.nobj = 0;
 S4_off[4] = t_ds(&S4, &ds);
}

static void test_updates_and_seek(void) {
 struct expect e = {0};
 struct twin w = {0, 200, 800, 800, 200};
 struct tcomp ca = {.obj = 0, .x = 200, .y = 800}, cc = {.obj = 0, .x = 300, .y = 850};
 const struct timg *ia[1] = {S4a}, *ic[1] = {S4c};
 struct pgs_index_entry idx[8];
 size_t n, start, k;
 uint64_t read_bytes;
 e.n = 5; e.name = "updates";
 e.ref[0] = ref_new(); ref_canvas(e.ref[0], W, H, &w, 1, &ca, ia, 1);
 e.ref[1] = ref_new(); ref_canvas(e.ref[1], W, H, &w, 1, &cc, ic, 1);
 e.ref[2] = ref_new(); memcpy(e.ref[2], e.ref[1], (size_t)W * H);
 e.ref[3] = ref_new(); memcpy(e.ref[3], e.ref[1], (size_t)W * H);
 e.ref[4] = ref_new(); ref_canvas(e.ref[4], W, H, 0, 0, 0, 0, 0);
 ref_palette(e.pal[0], P0, P0n); ref_palette(e.pal[1], P0, P0n);
 ref_palette(e.pal[2], P1, P1n); ref_palette(e.pal[3], P1, P1n); ref_palette(e.pal[4], P1, P1n);
 e.golden[0] = 0x7d9f445aaaf5889eull; e.golden[1] = 0x337383d7cf76ed6dull; e.golden[2] = 0x645e92a5b30e5c13ull; e.golden[3] = 0x645e92a5b30e5c13ull; e.golden[4] = 0x97d30483e5dd6325ull;
 run_expect(&S4, &e, PGS_RECOMMENDED_ARENA, 0);
 golden(&e);
 CHECK(e.meta[1].dirty_count == 2 && e.meta[1].pixels_changed);
 CHECK(!e.meta[2].pixels_changed && e.meta[2].palette_changed && e.meta[2].palette_id == 1);
 CHECK(e.meta[2].dirty_count == 1 && e.meta[2].dirty[0].x == 300 && e.meta[2].dirty[0].y == 850 &&
       e.meta[2].dirty[0].w == 700 && e.meta[2].dirty[0].h == 90);
 CHECK(e.meta[3].pixels_changed && !e.meta[3].palette_changed && e.meta[3].composition_state == PGS_STATE_ACQUISITION);
 CHECK(e.meta[4].empty);
 /* Index: offsets, lengths and flags; a header-only pass reads little. */
 n = scan(S4.p, S4.n, idx, 8, &read_bytes);
 CHECK(n == 5);
 for (k = 0; k < 5; k++) {
  CHECK(idx[k].offset == S4_off[k] && (idx[k].flags & PGS_IDX_COMPLETE));
  CHECK(idx[k].length == (k < 4 ? S4_off[k + 1] : S4.n) - S4_off[k]);
  CHECK(idx[k].pts == 1000 * (k + 1) && idx[k].composition_number == k);
 }
 CHECK(idx[0].flags & PGS_IDX_ENTRY_POINT && idx[3].flags & PGS_IDX_ENTRY_POINT);
 CHECK(!(idx[1].flags & PGS_IDX_ENTRY_POINT) && (idx[2].flags & PGS_IDX_PALETTE_UPDATE));
 CHECK(idx[4].flags & PGS_IDX_EMPTY && idx[0].objects == 1 && !(idx[0].flags & PGS_IDX_FORCED));
 CHECK(read_bytes < S4.n / 10 && last_scan.pts_backwards == 0);
 CHECK(pgs_index_find(idx, n, 999, &start) == n && start == n);
 CHECK(pgs_index_find(idx, n, 1000, &start) == 0 && start == 0);
 CHECK(pgs_index_find(idx, n, 3500, &start) == 2 && start == 0);
 CHECK(pgs_index_find(idx, n, 4500, &start) == 3 && start == 3);
 CHECK(pgs_index_find(idx, n, 0xffffffffu, &start) == 4 && start == 3);
 /* Seek: reset, feed from the acquisition point; same picture as playing through. */
 {
  struct harness *h = h_new(PGS_RECOMMENDED_ARENA, 0);
  const struct pgs_frame *f;
  int frames = decode(h, S4.p, S4_off[2], FEED_WHOLE, 0, 0);
  CHECK(frames == 2);
  f = pgs_decoder_reset(&h->dec);
  CHECK(f->empty && f->pixels_changed && f->dirty_count == 1 && f->dirty[0].x == 300);
  CHECK(canvas_equal(h, e.ref[4]));
  pgs_reader_init(&h->rd, S4_off[3]);
  frames = decode(h, S4.p + S4_off[3], S4_off[4] - S4_off[3], FEED_WHOLE, 0, 0);
  CHECK(frames == 1);
  f = pgs_decoder_frame(&h->dec);
  CHECK(canvas_equal(h, e.ref[3]) && !memcmp(f->palette, e.pal[3], sizeof f->palette));
  CHECK(frame_argb(f, 0) == e.got[3]);
  h_free(h);
 }
 expect_free(&e);
}

static void test_epoch_and_sizes(void) {
 struct timg *a = img_text(300, 50, 11), *sd = img_text(500, 60, 12), *hd = img_text(600, 80, 13);
 struct tbuf s = {0};
 struct tds ds = {0};
 struct expect e = {0};
 struct harness *h;
 size_t second;
 /* An epoch start forgets objects: id 5 is gone in the second epoch. */
 ds.pts = 100; ds.w = W; ds.h = H; ds.state = PGS_STATE_EPOCH_START;
 ds.nwin = 1; ds.win[0] = (struct twin){0, 100, 100, 300, 50};
 ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 5, .x = 100, .y = 100};
 ds.has_pds = 1; ds.npal = P0n; ds.pal = P0;
 ds.nobj = 1; ds.obj[0] = (struct tobj){5, 0, a, T_RLE_CANONICAL};
 t_ds(&s, &ds);
 ds.pts = 200; ds.nobj = 0; ds.has_pds = 0;
 second = t_ds(&s, &ds);
 h = h_new(PGS_RECOMMENDED_ARENA, 0);
 CHECK(decode(h, s.p, s.n, FEED_WHOLE, 0, 0) == 2);
 CHECK(h->dec.stats.objects_missing == 1 && pgs_decoder_frame(&h->dec)->empty);
 CHECK(h->dec.stats.palette_ff_opaque == 1);
 CHECK(pgs_decoder_frame(&h->dec)->palette[1].a == 0);   /* palettes reset too */
 h_free(h);
 {  /* PTS going backwards is counted by the scanner */
  struct tbuf r = {0};
  struct pgs_index_entry idx[4];
  tb_put(&r, s.p + second, s.n - second);
  tb_put(&r, s.p, second);
  CHECK(scan(r.p, r.n, idx, 4, 0) == 2 && last_scan.pts_backwards == 1 && idx[0].pts == 200);
  tb_free(&r);
 }
 tb_free(&s);
 /* palette_update_flag outside a Normal PCS is ignored: full composition. */
 {
  struct twin w = {0, 100, 100, 300, 50};
  struct tcomp c = {.obj = 5, .x = 100, .y = 100};
  const struct timg *im[1] = {sd};
  uint8_t *ref = ref_new();
  memset(&ds, 0, sizeof ds);
  ds.pts = 100; ds.w = W; ds.h = H; ds.state = PGS_STATE_EPOCH_START;
  ds.nwin = 1; ds.win[0] = w; ds.ncomp = 1; ds.comp[0] = c;
  ds.has_pds = 1; ds.npal = P0n; ds.pal = P0;
  ds.nobj = 1; ds.obj[0] = (struct tobj){5, 0, a, 0};
  t_ds(&s, &ds);
  ds.pts = 200; ds.state = PGS_STATE_ACQUISITION; ds.pal_update = 1;
  ds.obj[0] = (struct tobj){5, 1, sd, 0};
  t_ds(&s, &ds);
  h = h_new(PGS_RECOMMENDED_ARENA, 0);
  CHECK(decode(h, s.p, s.n, FEED_WHOLE, 0, 0) == 2);
  ref_canvas(ref, W, H, &w, 1, &c, im, 1);
  CHECK(canvas_equal(h, ref) && pgs_decoder_frame(&h->dec)->pixels_changed);
  h_free(h);
  tb_free(&s);
  free(ref);
 }
 /* 720x480 (BT.601) then 1280x720: size change clears and dirties everything. */
 memset(&ds, 0, sizeof ds);
 ds.pts = 100; ds.w = 720; ds.h = 480; ds.state = PGS_STATE_EPOCH_START;
 ds.nwin = 1; ds.win[0] = (struct twin){0, 100, 400, 500, 60};
 ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 0, .x = 100, .y = 400};
 ds.has_pds = 1; ds.npal = P0n; ds.pal = P0;
 ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, sd, T_RLE_CANONICAL};
 t_ds(&s, &ds);
 ds.pts = 200; ds.w = 1280; ds.h = 720; ds.win[0] = (struct twin){0, 300, 600, 600, 80};
 ds.comp[0] = (struct tcomp){.obj = 0, .x = 300, .y = 600}; ds.obj[0] = (struct tobj){0, 0, hd, T_RLE_CANONICAL};
 t_ds(&s, &ds);
 e.n = 2; e.name = "sizes";
 {
  const struct timg *i0[1] = {sd}, *i1[1] = {hd};
  struct twin w0 = {0, 100, 400, 500, 60}, w1 = {0, 300, 600, 600, 80};
  struct tcomp c0 = {.obj = 0, .x = 100, .y = 400}, c1 = {.obj = 0, .x = 300, .y = 600};
  e.ref[0] = ref_new(); ref_canvas(e.ref[0], 720, 480, &w0, 1, &c0, i0, 1);
  e.ref[1] = ref_new(); ref_canvas(e.ref[1], 1280, 720, &w1, 1, &c1, i1, 1);
 }
 ref_palette(e.pal[0], P0, P0n); ref_palette(e.pal[1], P0, P0n);
 e.golden[0] = 0x60f1f3a987258fdfull; e.golden[1] = 0x8c83421703c0f388ull;
 run_expect(&s, &e, PGS_RECOMMENDED_ARENA, 0);
 golden(&e);
 CHECK(e.meta[0].width == 720 && e.meta[0].height == 480 && pgs_matrix_for_size(720, 480) == PGS_MATRIX_BT601);
 CHECK(e.meta[1].size_changed && e.meta[1].dirty_count == 1 && e.meta[1].dirty[0].w == 1280 && e.meta[1].dirty[0].h == 720);
 expect_free(&e);
 tb_free(&s);
 img_free(a); img_free(sd); img_free(hd);
}

static void test_clipping(void) {
 struct timg *a = img_text(400, 120, 21), *b = img_text(300, 50, 22);
 struct tbuf s = {0};
 struct tds ds = {0};
 struct expect e = {0};
 struct twin w = {0, 1700, 1000, 400, 200};
 struct tcomp c[2] = {{.obj = 0, .x = 1700, .y = 1000, .win = 0}, {.obj = 1, .x = 10, .y = 10, .win = 7}};
 const struct timg *im[2] = {a, b};
 ds.pts = 1; ds.w = W; ds.h = H; ds.state = PGS_STATE_EPOCH_START;
 ds.nwin = 1; ds.win[0] = w;
 ds.ncomp = 2; ds.comp[0] = c[0]; ds.comp[1] = c[1];
 ds.has_pds = 1; ds.npal = P0n; ds.pal = P0;
 ds.nobj = 2; ds.obj[0] = (struct tobj){0, 0, a, T_RLE_CANONICAL}; ds.obj[1] = (struct tobj){1, 0, b, T_RLE_CANONICAL};
 t_ds(&s, &ds);
 e.n = 1; e.name = "clipping";
 e.ref[0] = ref_new(); ref_canvas(e.ref[0], W, H, &w, 1, c, im, 2);
 ref_palette(e.pal[0], P0, P0n);
 e.golden[0] = 0x4fa0a2b54b27528full;
 run_expect(&s, &e, PGS_RECOMMENDED_ARENA, 0);
 golden(&e);
 CHECK(e.meta[0].objects[0].area.w == 220 && e.meta[0].objects[0].area.h == 80);
 CHECK(e.meta[0].objects[1].area.x == 10 && e.meta[0].objects[1].area.w == 300);
 expect_free(&e);
 tb_free(&s);
 img_free(a); img_free(b);
}

/* Small arena: compaction moves live objects; eviction frees unreferenced ones. */
static void test_arena(void) {
 struct timg *o[8];
 struct tbuf s = {0};
 struct tds ds = {0};
 struct harness *h;
 struct twin wa = {0, 0, 0, 250, 100}, wb = {1, 0, 200, 250, 100};
 uint8_t *ref = ref_new();
 int i;
 for (i = 0; i < 8; i++) o[i] = img_noise(250, 100, 100 + i);
 ds.w = W; ds.h = H; ds.nwin = 2; ds.win[0] = wa; ds.win[1] = wb;
 ds.has_pds = 1; ds.npal = P0n; ds.pal = P0;
 /* 0: objects 0 and 1 shown together (~50 KB of a 64 KB arena) */
 ds.pts = 1; ds.state = PGS_STATE_EPOCH_START; ds.ncomp = 2;
 ds.comp[0] = (struct tcomp){.obj = 0, .x = 0, .y = 0, .win = 0};
 ds.comp[1] = (struct tcomp){.obj = 1, .x = 0, .y = 200, .win = 1};
 ds.nobj = 2; ds.obj[0] = (struct tobj){0, 0, o[0], 0}; ds.obj[1] = (struct tobj){1, 0, o[1], 0};
 t_ds(&s, &ds);
 /* 1: object 0 replaced: needs compaction (object 1 moves down) */
 ds.pts = 2; ds.state = PGS_STATE_NORMAL; ds.has_pds = 0;
 ds.nobj = 1; ds.obj[0] = (struct tobj){0, 1, o[2], 0};
 t_ds(&s, &ds);
 /* 2..5: new ids one at a time: eviction of unreferenced objects */
 for (i = 0; i < 4; i++) {
  ds.pts = 3 + i; ds.ncomp = 1;
  ds.comp[0] = (struct tcomp){.obj = (uint16_t)(10 + i), .x = 0, .y = 0, .win = 0};
  ds.nobj = 1; ds.obj[0] = (struct tobj){(uint16_t)(10 + i), 0, o[3 + i], 0};
  t_ds(&s, &ds);
 }
 h = h_new(PGS_MIN_ARENA, 0);
 {
  const uint8_t *p = s.p;
  size_t left = s.n;
  struct pgs_segment seg;
  int frame = 0;
  while (pgs_reader_next(&h->rd, &p, &left, &seg) == 1)
   if (pgs_decoder_segment(&h->dec, &seg) == PGS_FRAME) {
    if (frame < 2) {
     const struct timg *im[2] = {frame ? o[2] : o[0], o[1]};
     struct twin ws[2] = {wa, wb};
     struct tcomp cs[2] = {{.obj = 0, .x = 0, .y = 0, .win = 0}, {.obj = 1, .x = 0, .y = 200, .win = 1}};
     ref_canvas(ref, W, H, ws, 2, cs, im, 2);
    } else {
     const struct timg *im[1] = {o[1 + frame]};
     struct tcomp c = {.obj = 0, .x = 0, .y = 0, .win = 0};
     ref_canvas(ref, W, H, &wa, 1, &c, im, 1);
    }
    CHECK(canvas_equal(h, ref));
    frame++;
   }
  CHECK(frame == 6);
 }
 CHECK(h->dec.stats.objects_evicted > 0 && h->dec.stats.objects_dropped == 0);
 CHECK(h->dec.arena_used <= h->dec.arena_cap);
 h_free(h);
 tb_free(&s);
 /* Eviction keeps objects the current composition still uses (object 0,
  * reused without a new ODS while new ids arrive). */
 {
  struct tcomp cs[2] = {{.obj = 0, .x = 0, .y = 0, .win = 0}, {.obj = 0, .x = 0, .y = 200, .win = 1}};
  struct twin ws[2] = {wa, wb};
  int frame = 0;
  memset(&ds, 0, sizeof ds);
  ds.w = W; ds.h = H; ds.nwin = 2; ds.win[0] = wa; ds.win[1] = wb;
  ds.has_pds = 1; ds.npal = P0n; ds.pal = P0;
  ds.pts = 1; ds.state = PGS_STATE_EPOCH_START; ds.ncomp = 1; ds.comp[0] = cs[0];
  ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, o[0], 0};
  t_ds(&s, &ds);
  ds.state = PGS_STATE_NORMAL; ds.has_pds = 0; ds.ncomp = 2;
  for (i = 1; i < 4; i++) {
   ds.pts = 1 + (uint32_t)i;
   cs[1].obj = (uint16_t)i; ds.comp[0] = cs[0]; ds.comp[1] = cs[1];
   ds.obj[0] = (struct tobj){(uint16_t)i, 0, o[i], 0};
   t_ds(&s, &ds);
  }
  h = h_new(PGS_MIN_ARENA, 0);
  {
   const uint8_t *p = s.p;
   size_t left = s.n;
   struct pgs_segment seg;
   while (pgs_reader_next(&h->rd, &p, &left, &seg) == 1)
    if (pgs_decoder_segment(&h->dec, &seg) == PGS_FRAME) {
     const struct timg *im[2] = {o[0], o[frame]};
     cs[1].obj = (uint16_t)frame;
     ref_canvas(ref, W, H, ws, 2, cs, im, frame ? 2 : 1);
     CHECK(canvas_equal(h, ref));
     frame++;
    }
  }
  CHECK(frame == 4 && h->dec.stats.objects_evicted > 0 && h->dec.stats.objects_dropped == 0);
  h_free(h);
  tb_free(&s);
 }
 /* An object larger than the whole arena is dropped, not truncated. */
 {
  struct timg *big = img_noise(700, 100, 99);
  memset(&ds, 0, sizeof ds);
  ds.w = W; ds.h = H; ds.pts = 1; ds.state = PGS_STATE_EPOCH_START;
  ds.nwin = 1; ds.win[0] = (struct twin){0, 0, 0, 700, 100};
  ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 0};
  ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, big, 0};
  t_ds(&s, &ds);
  h = h_new(PGS_MIN_ARENA, 0);
  CHECK(decode(h, s.p, s.n, FEED_RANDOM, 0, 0) == 1);
  CHECK(h->dec.stats.objects_dropped == 1 && pgs_decoder_frame(&h->dec)->empty);
  h_free(h);
  tb_free(&s);
  img_free(big);
 }
 for (i = 0; i < 8; i++) img_free(o[i]);
 free(ref);
}

/* ----------------------------------------------- hand-built segments */
static void seg_raw(struct tbuf *b, uint8_t type, const uint8_t *p, size_t n) { t_segment(b, type, 77, p, n); }
static void pcs_raw(struct tbuf *b, uint16_t w, uint16_t h, uint8_t state, uint8_t count, const uint8_t *objs, size_t on) {
 struct tbuf s = {0};
 tb_u16(&s, w); tb_u16(&s, h); tb_u8(&s, 0x10); tb_u16(&s, 0); tb_u8(&s, state); tb_u8(&s, 0); tb_u8(&s, 0);
 tb_u8(&s, count); tb_put(&s, objs, on);
 seg_raw(b, 0x16, s.p, s.n);
 tb_free(&s);
}
static void ods_raw(struct tbuf *b, uint16_t id, uint8_t seq, uint32_t dl, uint16_t w, uint16_t h, const uint8_t *rle, size_t n) {
 struct tbuf s = {0};
 tb_u16(&s, id); tb_u8(&s, 0); tb_u8(&s, seq);
 if (seq & 0x80) { tb_u24(&s, dl); tb_u16(&s, w); tb_u16(&s, h); }
 tb_put(&s, rle, n);
 seg_raw(b, 0x15, s.p, s.n);
 tb_free(&s);
}
static const uint8_t OBJ0_AT_10_20[8] = {0, 0, 0, 0, 0, 10, 0, 20};   /* object 0, window 0, (10,20) */
static const uint8_t WDS_ONE[10] = {1, 0, 0, 0, 0, 0, 0x07, 0x80, 0x04, 0x38};
static struct harness *decode_raw(const struct tbuf *b, int frames) {
 struct harness *h = h_new(PGS_RECOMMENDED_ARENA, 0);
 CHECK(decode(h, b->p, b->n, FEED_RANDOM, 0, 0) == frames);
 return h;
}
/* RLE codes written by hand from the format description. */
static void test_rle_vectors(void) {
 static const uint8_t rle[] = {
  0x01, 0x02, 0x00, 0x03, 0x00, 0x82, 0x05, 0x00, 0x00,   /* 1 2 0 0 0 5 5 . */
  0x00, 0x40, 0x08, 0x00, 0x00,                           /* eight 0s, long form */
  0x00, 0xc0, 0x04, 0x09, 0x00, 0x00                      /* four 9s, long form */
 };
 static const uint8_t want[3][8] = {{1, 2, 0, 0, 0, 5, 5, 0xff}, {0, 0, 0, 0, 0, 0, 0, 0}, {9, 9, 9, 9, 0xff, 0xff, 0xff, 0xff}};
 struct tbuf b = {0};
 struct harness *h;
 unsigned x, y;
 pcs_raw(&b, W, H, 0x80, 1, OBJ0_AT_10_20, 8);
 seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
 ods_raw(&b, 0, 0xc0, sizeof rle + 4, 8, 3, rle, sizeof rle);
 seg_raw(&b, 0x80, 0, 0);
 h = decode_raw(&b, 1);
 for (y = 0; y < 3; y++)
  for (x = 0; x < 8; x++) CHECK(h->canvas[(size_t)(20 + y) * STRIDE + 10 + x] == want[y][x]);
 CHECK(h->dec.stats.objects_decoded == 1 && h->dec.stats.rle_short == 0);
 h_free(h);
 tb_free(&b);
 /* Malformed RLE: each must leave the canvas clear, without reading past the data. */
 {
  static const struct { uint8_t data[8]; uint8_t n, valid; } cases[] = {
   {{0x00, 0x89, 0x07, 0x00, 0x00}, 5, 0},            /* 9-pixel run in an 8-pixel row */
   {{0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01}, 8, 1}, /* full row, no EOL: accepted */
   {{0x01, 0x00}, 2, 0},                              /* code cut after 0x00 */
   {{0x00, 0x40}, 2, 0},                              /* long length cut */
   {{0x00, 0xc0, 0x01}, 3, 0},                        /* colour cut */
   {{0x00, 0xc0, 0x09, 0x01}, 4, 0},                  /* 9 > 8, long form */
   {{0x00, 0xa1, 0x05, 0x00, 0x00}, 5, 0},            /* 33 > 8: every length bit counts */
   {{0x00, 0x60, 0x01, 0x00, 0x00}, 5, 0},            /* 0x2001 zeros, long form */
  };
  unsigned k;
  for (k = 0; k < sizeof cases / sizeof cases[0]; k++) {
   b.n = 0;
   pcs_raw(&b, W, H, 0x80, 1, OBJ0_AT_10_20, 8);
   seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
   ods_raw(&b, 0, 0xc0, cases[k].n + 4u, 8, 3, cases[k].data, cases[k].n);
   seg_raw(&b, 0x80, 0, 0);
   h = decode_raw(&b, 1);
   CHECK(h->dec.stats.objects_decoded == cases[k].valid && h->dec.stats.objects_invalid == !cases[k].valid);
   CHECK(pgs_decoder_frame(&h->dec)->empty == !cases[k].valid);
   h_free(h);
  }
 }
 /* Rows beyond the object height are ignored (counted), rows short are clear. */
 {
  static const uint8_t extra[] = {0x01, 0x00, 0x00, 0x02, 0x00, 0x00, 0x03, 0x00, 0x00, 0x04, 0x00, 0x00};
  b.n = 0;
  pcs_raw(&b, W, H, 0x80, 1, OBJ0_AT_10_20, 8);
  seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
  ods_raw(&b, 0, 0xc0, sizeof extra + 4, 8, 3, extra, sizeof extra);
  seg_raw(&b, 0x80, 0, 0);
  h = decode_raw(&b, 1);
  CHECK(h->dec.stats.rle_trailing == 1 && h->dec.stats.objects_decoded == 1);
  CHECK(h->canvas[(size_t)22 * STRIDE + 10] == 3 && h->canvas[(size_t)23 * STRIDE + 10] == 0xff);
  h_free(h);
  b.n = 0;
  pcs_raw(&b, W, H, 0x80, 1, OBJ0_AT_10_20, 8);
  seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
  ods_raw(&b, 0, 0xc0, 3 + 4, 8, 3, extra, 3);
  seg_raw(&b, 0x80, 0, 0);
  h = decode_raw(&b, 1);
  CHECK(h->dec.stats.rle_short == 1 && h->canvas[(size_t)20 * STRIDE + 10] == 1 && h->canvas[(size_t)21 * STRIDE + 10] == 0xff);
  h_free(h);
 }
 tb_free(&b);
}

/* Review C1: outside a palette-only update a PDS replaces the palette;
 * a palette-only update patches it. Review C2: more than 64 object ids in
 * one epoch reuse the least recently used unreferenced slot. */
static void test_review_critical(void) {
 static const uint8_t rle01[] = {0x00, 0x84, 0x00, 0x00, 0x84, 0x01, 0x00, 0x00};   /* 4x0 then 4x1 */
 static const uint8_t pds0[] = {0, 0, 0, 235, 128, 128, 255, 1, 81, 240, 90, 255};
 static const uint8_t pds1[] = {0, 1, 1, 210, 146, 16, 255};
 static const uint8_t pds2[] = {0, 2, 2, 41, 110, 240, 200};
 struct tbuf b = {0};
 struct harness *h;
 const struct pgs_frame *f;
 unsigned k;
 pcs_raw(&b, W, H, 0x80, 1, OBJ0_AT_10_20, 8);
 seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
 seg_raw(&b, 0x14, pds0, sizeof pds0);
 ods_raw(&b, 0, 0xc0, sizeof rle01 + 4, 8, 1, rle01, sizeof rle01);
 seg_raw(&b, 0x80, 0, 0);
 pcs_raw(&b, W, H, 0x00, 1, OBJ0_AT_10_20, 8);          /* Normal, PDS without entry 0 */
 seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
 seg_raw(&b, 0x14, pds1, sizeof pds1);
 seg_raw(&b, 0x80, 0, 0);
 {                                                       /* palette-only update of entry 2 */
  struct tbuf s = {0};
  tb_u16(&s, W); tb_u16(&s, H); tb_u8(&s, 0x10); tb_u16(&s, 2); tb_u8(&s, 0); tb_u8(&s, 0x80); tb_u8(&s, 0);
  tb_u8(&s, 1); tb_put(&s, OBJ0_AT_10_20, 8);
  seg_raw(&b, 0x16, s.p, s.n);
  tb_free(&s);
 }
 seg_raw(&b, 0x14, pds2, sizeof pds2);
 seg_raw(&b, 0x80, 0, 0);
 h = h_new(PGS_RECOMMENDED_ARENA, 0);
 {
  const uint8_t *p = b.p; size_t left = b.n; struct pgs_segment seg; int n = 0;
  while (pgs_reader_next(&h->rd, &p, &left, &seg) == 1)
   if (pgs_decoder_segment(&h->dec, &seg) == PGS_FRAME) {
    f = pgs_decoder_frame(&h->dec);
    if (n == 0) CHECK(f->palette[0].a == 255 && f->palette[1].y == 81);
    if (n == 1) CHECK(f->palette[0].a == 0 && f->palette[1].y == 210 && f->palette[1].a == 255 && f->pixels_changed);
    if (n == 2) CHECK(f->palette[0].a == 0 && f->palette[1].y == 210 && f->palette[2].y == 41 && !f->pixels_changed);
    n++;
   }
  CHECK(n == 3);
 }
 h_free(h);
 b.n = 0;
 for (k = 0; k < 70; k++) {
  uint8_t obj[8] = {(uint8_t)(k >> 8), (uint8_t)k, 0, 0, 0, 10, 0, 20};
  pcs_raw(&b, W, H, k ? 0x00 : 0x80, 1, obj, 8);
  if (!k) { seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE); seg_raw(&b, 0x14, pds0, sizeof pds0); }
  ods_raw(&b, (uint16_t)k, 0xc0, sizeof rle01 + 4, 8, 1, rle01, sizeof rle01);
  seg_raw(&b, 0x80, 0, 0);
 }
 h = h_new(PGS_RECOMMENDED_ARENA, 0);
 {
  const uint8_t *p = b.p; size_t left = b.n; struct pgs_segment seg; unsigned n = 0;
  while (pgs_reader_next(&h->rd, &p, &left, &seg) == 1)
   if (pgs_decoder_segment(&h->dec, &seg) == PGS_FRAME) {
    f = pgs_decoder_frame(&h->dec);
    CHECK(!f->empty && h->canvas[(size_t)20 * STRIDE + 14] == 1);
    n++;
   }
  CHECK(n == 70 && h->dec.stats.objects_dropped == 0 && h->dec.stats.objects_evicted == 6);
 }
 h_free(h);
 tb_free(&b);
}

/* Review M1-M5. */
static void test_review_major(void) {
 static const uint8_t rle8[] = {0x00, 0x88, 0x01, 0x00, 0x00};
 struct tbuf b = {0};
 struct harness *h;
 struct pgs_index_entry idx[8];
 size_t n;
 /* M1: a palette-only update with no composition objects is not a clear. */
 pcs_raw(&b, W, H, 0x80, 1, OBJ0_AT_10_20, 8);
 seg_raw(&b, 0x80, 0, 0);
 {
  struct tbuf s = {0};
  tb_u16(&s, W); tb_u16(&s, H); tb_u8(&s, 0x10); tb_u16(&s, 1); tb_u8(&s, 0); tb_u8(&s, 0x80); tb_u8(&s, 0); tb_u8(&s, 0);
  seg_raw(&b, 0x16, s.p, s.n); tb_free(&s);
 }
 seg_raw(&b, 0x80, 0, 0);
 pcs_raw(&b, W, H, 0x00, 0, 0, 0);
 seg_raw(&b, 0x80, 0, 0);
 n = scan(b.p, b.n, idx, 8, 0);
 CHECK(n == 3 && (idx[1].flags & PGS_IDX_PALETTE_UPDATE) && !(idx[1].flags & PGS_IDX_EMPTY) && (idx[2].flags & PGS_IDX_EMPTY));
 /* M3a: PCS segments the decoder skips are not index entries. */
 b.n = 0;
 { static const uint8_t five[5] = {7, 128, 4, 56, 16}; seg_raw(&b, 0x16, five, 5); }
 seg_raw(&b, 0x80, 0, 0);
 pcs_raw(&b, 1921, H, 0x80, 0, 0, 0);
 seg_raw(&b, 0x80, 0, 0);
 seg_raw(&b, 0x16, 0, 0);
 seg_raw(&b, 0x80, 0, 0);
 pcs_raw(&b, W, H, 0x80, 0, 0, 0);
 seg_raw(&b, 0x80, 0, 0);
 n = scan(b.p, b.n, idx, 8, 0);
 CHECK(n == 1 && idx[0].offset == b.n - 13 - 24 && last_scan.bad_pcs == 3 && (idx[0].flags & PGS_IDX_ENTRY_POINT));
 /* M3b: a truncated last segment does not stretch the entry past the file. */
 {
  static const uint8_t ods_head[] = {'P', 'G', 0, 0, 0, 77, 0, 0, 0, 0, 0x15, 0x03, 0xe8, 1, 2, 3, 4, 5};
  pcs_raw(&b, W, H, 0x80, 0, 0, 0);
  tb_put(&b, ods_head, sizeof ods_head);
  n = scan(b.p, b.n, idx, 8, 0);
  CHECK(n == 2 && idx[1].offset + idx[1].length <= b.n && idx[1].offset + idx[1].length >= b.n - 5 && !(idx[1].flags & PGS_IDX_COMPLETE));
 }
 /* M2: shrinking canvas: dirty covers the old size too. */
 b.n = 0;
 {
  uint8_t far[8] = {0, 0, 0, 0, 0x05, 0xdc, 0x03, 0x84};     /* object 0 at (1500,900) */
  uint8_t near[8] = {0, 0, 0, 0, 0, 100, 1, 144};            /* (100,400) */
  pcs_raw(&b, W, H, 0x80, 1, far, 8);
  seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
  ods_raw(&b, 0, 0xc0, sizeof rle8 + 4, 8, 1, rle8, sizeof rle8);
  seg_raw(&b, 0x80, 0, 0);
  pcs_raw(&b, 720, 480, 0x80, 1, near, 8);
  seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
  ods_raw(&b, 0, 0xc0, sizeof rle8 + 4, 8, 1, rle8, sizeof rle8);
  seg_raw(&b, 0x80, 0, 0);
  h = decode_raw(&b, 2);
  {
   const struct pgs_frame *f = pgs_decoder_frame(&h->dec);
   CHECK(f->size_changed && f->dirty_count == 1 && f->dirty[0].w == W && f->dirty[0].h == H && f->width == 720);
   CHECK(h->canvas[(size_t)900 * STRIDE + 1500] == 0xff && h->canvas[(size_t)400 * STRIDE + 100] == 1);
  }
  h_free(h);
 }
 /* M4: no data mid-segment (NULL, 0) is a plain "need more". */
 {
  struct pgs_reader *r = malloc(sizeof *r);
  static const uint8_t part[] = {'P', 'G', 0, 0, 0, 1, 0, 0, 0, 0, 0x14, 0, 10, 1, 2, 3, 4, 5};
  const uint8_t *p = part;
  size_t left = sizeof part;
  struct pgs_segment seg;
  CHECK(r);
  pgs_reader_init(r, 0);
  CHECK(pgs_reader_next(r, &p, &left, &seg) == 0 && left == 0);
  p = 0; left = 0;
  CHECK(pgs_reader_next(r, &p, &left, &seg) == 0 && p == 0);
  free(r);
 }
 /* M5: over-declared object_data_length with every row present is shown;
  * with a row missing it is not. */
 b.n = 0;
 pcs_raw(&b, W, H, 0x80, 1, OBJ0_AT_10_20, 8);
 seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
 ods_raw(&b, 0, 0xc0, sizeof rle8 + 4 + 4, 8, 1, rle8, sizeof rle8);
 seg_raw(&b, 0x80, 0, 0);
 h = decode_raw(&b, 1);
 CHECK(h->dec.stats.objects_decoded == 1 && h->dec.stats.objects_short_declared == 1 && !pgs_decoder_frame(&h->dec)->empty);
 h_free(h);
 b.n = 0;
 pcs_raw(&b, W, H, 0x80, 1, OBJ0_AT_10_20, 8);
 seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
 ods_raw(&b, 0, 0xc0, sizeof rle8 + 4 + 4, 8, 2, rle8, sizeof rle8);   /* height 2, one row sent */
 seg_raw(&b, 0x80, 0, 0);
 h = decode_raw(&b, 1);
 CHECK(h->dec.stats.objects_invalid == 1 && pgs_decoder_frame(&h->dec)->empty);
 h_free(h);
 tb_free(&b);
}

/* Review minors m1, m3, m4, m5, n1. */
static void test_review_minor(void) {
 static const uint8_t rle8[] = {0x00, 0x88, 0x01, 0x00, 0x00};
 struct tbuf b = {0};
 struct harness *h;
 /* m1: a continuation with another object version is not spliced in. */
 pcs_raw(&b, W, H, 0x80, 1, OBJ0_AT_10_20, 8);
 seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
 ods_raw(&b, 0, 0x80, sizeof rle8 + 4, 8, 1, rle8, 3);
 {
  struct tbuf s = {0};
  tb_u16(&s, 0); tb_u8(&s, 1); tb_u8(&s, 0x40); tb_put(&s, rle8 + 3, 2);   /* version 1 */
  seg_raw(&b, 0x15, s.p, s.n); tb_free(&s);
 }
 seg_raw(&b, 0x80, 0, 0);
 h = decode_raw(&b, 1);
 CHECK(h->dec.stats.fragments_orphaned == 1 && h->dec.stats.objects_decoded == 0);
 h_free(h);
 /* m3: "PG" + END with a size inside garbage does not swallow a segment;
  * m4/m5: the clear after it is an empty->empty frame without pixel change. */
 b.n = 0;
 {
  static const uint8_t fake_end[] = {'P', 'G', 0, 0, 0, 0, 0, 0, 0, 0, 0x80, 0xff, 0xff};
  tb_put(&b, fake_end, sizeof fake_end);
 }
 pcs_raw(&b, W, H, 0x80, 0, 0, 0);
 seg_raw(&b, 0x80, 0, 0);
 pcs_raw(&b, W, H, 0x00, 0, 0, 0);
 { static const uint8_t no_windows[1] = {0}; seg_raw(&b, 0x17, no_windows, 1); }   /* n1: keeps the epoch's windows */
 seg_raw(&b, 0x80, 0, 0);
 h = decode_raw(&b, 2);
 CHECK(h->rd.resync_bytes == 13 && !pgs_decoder_frame(&h->dec)->pixels_changed && pgs_decoder_frame(&h->dec)->empty);
 {
  struct pgs_index_entry idx[4];
  CHECK(scan(b.p, b.n, idx, 4, 0) == 2 && idx[0].offset == 13);
 }
 CHECK(pgs_decoder_reset(&h->dec)->pts == 0);
 h_free(h);
 tb_free(&b);
}

static void test_malformed(void) {
 static const uint8_t rle8[] = {0x00, 0x88, 0x01, 0x00, 0x00};
 struct tbuf b = {0};
 struct harness *h;
 uint8_t objs[48];
 /* Canvas over 1920x1080 and zero sizes: display set skipped entirely. */
 pcs_raw(&b, 1921, 1080, 0x80, 0, 0, 0); seg_raw(&b, 0x80, 0, 0);
 pcs_raw(&b, 1920, 1081, 0x80, 0, 0, 0); seg_raw(&b, 0x80, 0, 0);
 pcs_raw(&b, 0, 1080, 0x80, 0, 0, 0);
 ods_raw(&b, 0, 0xc0, sizeof rle8 + 4, 8, 1, rle8, sizeof rle8);
 seg_raw(&b, 0x80, 0, 0);
 h = decode_raw(&b, 0);
 CHECK(h->dec.stats.canvas_rejected == 3 && h->dec.stats.ds_skipped == 3 && h->dec.stats.objects_decoded == 0);
 h_free(h);
 /* Segments outside a display set; END without PCS; unknown palette id. */
 b.n = 0;
 seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
 seg_raw(&b, 0x80, 0, 0);
 pcs_raw(&b, W, H, 0x80, 0, 0, 0);
 { uint8_t pds[7] = {8, 0, 1, 235, 128, 128, 255}; seg_raw(&b, 0x14, pds, sizeof pds); }
 seg_raw(&b, 0x80, 0, 0);
 h = decode_raw(&b, 1);
 CHECK(h->dec.stats.ignored_segments == 3);
 h_free(h);
 /* Object size limits: > 4 MB declared, zero and over-4096 dimensions. */
 b.n = 0;
 pcs_raw(&b, W, H, 0x80, 1, OBJ0_AT_10_20, 8);
 seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
 ods_raw(&b, 0, 0x80, PGS_MAX_OBJECT_DATA + 5, 8, 1, rle8, sizeof rle8);
 ods_raw(&b, 1, 0xc0, sizeof rle8 + 4, 0, 1, rle8, sizeof rle8);
 ods_raw(&b, 2, 0xc0, sizeof rle8 + 4, 4097, 1, rle8, sizeof rle8);
 ods_raw(&b, 3, 0xc0, 3, 8, 1, rle8, 0);
 seg_raw(&b, 0x80, 0, 0);
 h = decode_raw(&b, 1);
 CHECK(h->dec.stats.objects_invalid == 4 && pgs_decoder_frame(&h->dec)->empty);
 h_free(h);
 /* Fragments: more data than declared, less data than declared (accepted:
  * the one row is complete), orphan continuation, missing last
  * fragment. */
 b.n = 0;
 pcs_raw(&b, W, H, 0x80, 1, OBJ0_AT_10_20, 8);
 seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
 ods_raw(&b, 0, 0x80, sizeof rle8 + 4 - 2, 8, 1, rle8, 3);
 ods_raw(&b, 0, 0x40, 0, 0, 0, rle8 + 3, 2);         /* 2 bytes over */
 seg_raw(&b, 0x80, 0, 0);
 pcs_raw(&b, W, H, 0x80, 1, OBJ0_AT_10_20, 8);
 seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
 ods_raw(&b, 0, 0x80, sizeof rle8 + 4 + 1, 8, 1, rle8, 3);
 ods_raw(&b, 0, 0x40, 0, 0, 0, rle8 + 3, 2);         /* 1 byte short */
 ods_raw(&b, 9, 0x40, 0, 0, 0, rle8, 2);             /* orphan */
 seg_raw(&b, 0x80, 0, 0);
 pcs_raw(&b, W, H, 0x80, 1, OBJ0_AT_10_20, 8);
 seg_raw(&b, 0x17, WDS_ONE, sizeof WDS_ONE);
 ods_raw(&b, 0, 0x80, sizeof rle8 + 4, 8, 1, rle8, 3);   /* never finished */
 seg_raw(&b, 0x80, 0, 0);
 h = decode_raw(&b, 3);
 CHECK(h->dec.stats.objects_invalid == 2 && h->dec.stats.objects_decoded == 1 && h->dec.stats.objects_short_declared == 1);
 CHECK(h->dec.stats.fragments_orphaned == 1 && pgs_decoder_frame(&h->dec)->empty);
 h_free(h);
 /* PCS listing 3 objects (2 kept), cropped object truncated (DS dropped),
  * WDS with 3 windows (2 kept), DS without END followed by a new PCS. */
 b.n = 0;
 memset(objs, 0, sizeof objs);
 objs[8] = 0; objs[9] = 1; objs[16] = 0; objs[17] = 2;
 pcs_raw(&b, W, H, 0x80, 3, objs, 24);
 { uint8_t wds[28] = {3}; seg_raw(&b, 0x17, wds, sizeof wds); }
 seg_raw(&b, 0x80, 0, 0);
 objs[3] = 0x80;
 pcs_raw(&b, W, H, 0x00, 1, objs, 12);
 seg_raw(&b, 0x80, 0, 0);
 pcs_raw(&b, W, H, 0x00, 0, 0, 0);
 pcs_raw(&b, W, H, 0x00, 0, 0, 0);
 seg_raw(&b, 0x80, 0, 0);
 h = decode_raw(&b, 2);
 CHECK(h->dec.stats.comp_objects_clamped == 1 && h->dec.stats.windows_clamped == 1);
 CHECK(h->dec.stats.ds_incomplete == 1 && h->dec.stats.ds_skipped == 1);
 h_free(h);
 /* Garbage between and inside headers: the reader resynchronises. */
 {
  struct tbuf g = {0};
  size_t k, junk = 0;
  struct harness *hh;
  uint64_t clean[5];
  int i;
  for (k = 0; k < S4.n;) {
   size_t seg = 13 + ((size_t)S4.p[k + 11] << 8 | S4.p[k + 12]);
   static const uint8_t noise[] = {'P', 'P', 'G', 0x00, 'G', 'P', 'G', 1, 2, 3, 4, 5, 6, 7, 8, 0x99};
   tb_put(&g, noise, sizeof noise);
   junk += sizeof noise;
   tb_put(&g, S4.p + k, seg);
   k += seg;
  }
  hh = h_new(PGS_RECOMMENDED_ARENA, 0);
  {
   struct harness *ref = h_new(PGS_RECOMMENDED_ARENA, 0);
   const uint8_t *p = S4.p; size_t left = S4.n; struct pgs_segment seg; int f = 0;
   while (pgs_reader_next(&ref->rd, &p, &left, &seg) == 1)
    if (pgs_decoder_segment(&ref->dec, &seg) == PGS_FRAME) clean[f++] = frame_digest(pgs_decoder_frame(&ref->dec));
   h_free(ref);
  }
  {
   const uint8_t *p = g.p; size_t left = g.n; struct pgs_segment seg; int f = 0;
   while (pgs_reader_next(&hh->rd, &p, &left, &seg) == 1)
    if (pgs_decoder_segment(&hh->dec, &seg) == PGS_FRAME) { CHECK(f < 5 && clean[f] == frame_digest(pgs_decoder_frame(&hh->dec))); f++; }
   CHECK(f == 5 && hh->rd.resync_bytes == junk);
  }
  {
   struct pgs_index_entry idx[8];
   CHECK(scan(g.p, g.n, idx, 8, 0) == 5);
   for (i = 0; i < 5; i++) CHECK(idx[i].pts == 1000u * (i + 1) && (idx[i].flags & PGS_IDX_COMPLETE));
  }
  h_free(hh);
  tb_free(&g);
 }
 /* API misuse. */
 {
  struct pgs_decoder d;
  uint8_t small[16];
  struct pgs_segment seg = {0};
  struct pgs_reader *r = malloc(sizeof *r);
  const uint8_t *p = 0;
  size_t n = 1;
  CHECK(pgs_decoder_init(&d, small, sizeof small, W, small, sizeof small, 0) == PGS_ERR_ARG);
  CHECK(pgs_decoder_init(&d, small, (size_t)-1, W - 1, small, PGS_MIN_ARENA, 0) == PGS_ERR_ARG);
  CHECK(pgs_decoder_init(0, small, sizeof small, W, small, sizeof small, 0) == PGS_ERR_ARG);
  CHECK(r);
  pgs_reader_init(r, 0);
  CHECK(pgs_reader_next(r, &p, &n, &seg) == PGS_ERR_ARG);
  h = h_new(PGS_MIN_ARENA, 0);
  seg.size = 4; seg.data = 0; seg.type = 0x16;
  CHECK(pgs_decoder_segment(&h->dec, &seg) == PGS_ERR_ARG);
  seg.size = 0; seg.type = 0x42;
  CHECK(pgs_decoder_segment(&h->dec, &seg) == PGS_IGNORED);
  h_free(h);
  free(r);
 }
 tb_free(&b);
}

/* Mutation fuzzing over valid streams: no crash, no overrun, invariants hold. */
static void test_fuzz(void) {
 struct tbuf base = {0}, m = {0};
 struct timg *a = img_text(300, 40, 31), *bimg = img_text(200, 30, 32);
 struct tds ds = {0};
 struct pgs_index_entry idx[64];
 struct harness *h = h_new(PGS_MIN_ARENA * 2, 0);
 int it;
 ds.w = W; ds.h = H; ds.pts = 1; ds.state = PGS_STATE_EPOCH_START;
 ds.nwin = 2; ds.win[0] = (struct twin){0, 100, 100, 300, 40}; ds.win[1] = (struct twin){1, 100, 900, 200, 30};
 ds.ncomp = 2; ds.comp[0] = (struct tcomp){.obj = 0, .x = 100, .y = 100, .win = 0};
 ds.comp[1] = (struct tcomp){.obj = 1, .x = 50, .y = 890, .win = 1, .cropped = 1, .cx = 20, .cy = 5, .cw = 150, .ch = 20, .forced = 1};
 ds.has_pds = 1; ds.npal = 12; ds.pal = P0;
 ds.nobj = 2; ds.obj[0] = (struct tobj){0, 0, a, 0}; ds.obj[1] = (struct tobj){1, 0, bimg, 1};
 t_ds(&base, &ds);
 ds.pts = 2; ds.state = 0; ds.pal_update = 1; ds.pal_id = 1; ds.pds_id = 1; ds.nobj = 0; ds.nwin = -1;
 t_ds(&base, &ds);
 ds.pts = 3; ds.pal_update = 0; ds.nwin = 1; ds.ncomp = 1; ds.has_pds = 0;
 t_ds(&base, &ds);
 tb_put(&base, S4.p, S4.n);
 for (it = 0; it < PGS_FUZZ_ITERS; it++) {
  int k, muts = 1 + rnd() % 8;
  m.n = 0;
  tb_put(&m, base.p, base.n);
  for (k = 0; k < muts; k++) {
   size_t at = m.n ? rnd() % m.n : 0;
   switch (rnd() % 7) {
   case 0: if (m.n) m.p[at] = (uint8_t)rnd(); break;
   case 1: if (m.n) m.p[at] ^= (uint8_t)(1u << (rnd() % 8)); break;
   case 2: if (m.n) m.p[at] = rnd() & 1 ? 0xff : 0x00; break;
   case 3: if (m.n > at + 2) { m.p[at] = 0xff; m.p[at + 1] = 0xff; } break;   /* sizes */
   case 4: m.n = at; break;                                                  /* truncate */
   case 5: { uint8_t junk[20]; unsigned j, n = 1 + rnd() % 20;
             for (j = 0; j < n; j++) junk[j] = (uint8_t)rnd();
             tb_put(&m, junk, n); memmove(m.p + at + n, m.p + at, m.n - n - at); memcpy(m.p + at, junk, n); } break;
   default: if (m.n > at + 13) { size_t len = rnd() % (m.n - at); memmove(m.p + at, m.p + at + len, m.n - at - len); m.n -= len; } break;
   }
  }
  if (!(it % 64)) {   /* fresh decoder now and then, otherwise keep state across inputs */
   h_free(h);
   h = h_new(PGS_MIN_ARENA * (1 + rnd() % 4), rnd() & 1 ? PGS_OPT_FORCED_ONLY : 0);
  }
  pgs_reader_init(&h->rd, 0);
  decode(h, m.p, m.n, FEED_RANDOM, 0, 0);
  CHECK(h->dec.arena_used <= h->dec.arena_cap);
  if (rnd() % 4 == 0) pgs_decoder_reset(&h->dec);
  scan(m.p, m.n, idx, 64, 0);
 }
 h_free(h);
 tb_free(&base); tb_free(&m);
 img_free(a); img_free(bimg);
}

static void test_colour(void) {
 struct pgs_ycbcra c;
 int y, cb, cr, mtx, worst = 0;
 c = (struct pgs_ycbcra){235, 128, 128, 255};
 CHECK(pgs_ycbcra_to_argb32(c, PGS_MATRIX_BT709) == 0xffffffffu);
 c = (struct pgs_ycbcra){16, 128, 128, 0x80};
 CHECK(pgs_ycbcra_to_argb32(c, PGS_MATRIX_BT709) == 0x80000000u);
 c = (struct pgs_ycbcra){0, 0, 0, 1};
 CHECK(pgs_ycbcra_to_argb32(c, PGS_MATRIX_BT601) >> 24 == 1);
 for (mtx = 0; mtx < 2; mtx++) {
  double kr = mtx ? 0.299 : 0.2126, kb = mtx ? 0.114 : 0.0722, kg = 1 - kr - kb;
  for (y = 0; y < 256; y += 5)
   for (cb = 0; cb < 256; cb += 7)
    for (cr = 0; cr < 256; cr += 3) {
     double Y = (y - 16) * 255.0 / 219, Cb = (cb - 128) * 255.0 / 224, Cr = (cr - 128) * 255.0 / 224;
     double r = Y + 2 * (1 - kr) * Cr, b = Y + 2 * (1 - kb) * Cb, g = Y - (2 * kb * (1 - kb) * Cb + 2 * kr * (1 - kr) * Cr) / kg;
     double ref[3] = {r, g, b};
     uint32_t p = pgs_ycbcra_to_argb32((struct pgs_ycbcra){(uint8_t)y, (uint8_t)cb, (uint8_t)cr, 0}, mtx);
     int got[3] = {(int)(p >> 16 & 255), (int)(p >> 8 & 255), (int)(p & 255)}, k;
     for (k = 0; k < 3; k++) {
      int want = ref[k] < 0 ? 0 : ref[k] > 255 ? 255 : (int)(ref[k] + 0.5), dlt = abs(want - got[k]);
      if (dlt > worst) worst = dlt;
     }
    }
 }
 CHECK(worst <= 1);
 c = (struct pgs_ycbcra){63, 102, 240, 255};   /* BT.709 red */
 { uint32_t p = pgs_ycbcra_to_argb32(c, PGS_MATRIX_BT709); CHECK((p >> 16 & 255) >= 253 && (p >> 8 & 255) <= 2 && (p & 255) <= 2); }
 CHECK(pgs_matrix_for_size(720, 576) == PGS_MATRIX_BT601 && pgs_matrix_for_size(1280, 720) == PGS_MATRIX_BT709);
}

/* A two-hour-like stream: indexing reads only headers; decode throughput. */
static void test_long_stream(void) {
 struct tbuf s = {0};
 struct tds ds = {0};
 struct timg *im[4];
 struct pgs_index_entry *idx = malloc(sizeof *idx * (2 * PGS_PERF_SETS + 8));
 struct harness *h = h_new(PGS_RECOMMENDED_ARENA, 0);
 uint64_t read_bytes;
 size_t n, k, start;
 clock_t t0, t1, t2;
 int i, frames;
 CHECK(idx);
 for (i = 0; i < 4; i++) im[i] = img_text(1100, 110, 40 + i);
 ds.w = W; ds.h = H; ds.has_pds = 1; ds.npal = P0n; ds.pal = P0;
 ds.nwin = 1; ds.win[0] = (struct twin){0, 410, 900, 1100, 110};
 for (i = 0; i < PGS_PERF_SETS; i++) {
  ds.pts = 90000u * 4 * (uint32_t)i + 90000; ds.number = (uint16_t)(2 * i); ds.state = PGS_STATE_EPOCH_START;
  ds.ncomp = 1; ds.comp[0] = (struct tcomp){.obj = 0, .x = 410, .y = 900};
  ds.nobj = 1; ds.obj[0] = (struct tobj){0, 0, im[i & 3], 0};
  t_ds(&s, &ds);
  ds.pts += 90000u * 3; ds.number++; ds.state = 0; ds.ncomp = 0; ds.nobj = 0; ds.has_pds = 0;
  t_ds(&s, &ds);
  ds.has_pds = 1;
 }
 t0 = clock();
 n = scan(s.p, s.n, idx, 2 * PGS_PERF_SETS + 8, &read_bytes);
 t1 = clock();
 CHECK(n == 2u * PGS_PERF_SETS);
 frames = decode(h, s.p, s.n, FEED_RANDOM, 0, 0);
 t2 = clock();
 CHECK(frames == 2 * PGS_PERF_SETS);
 for (k = 1; k < n; k++) CHECK(idx[k].pts > idx[k - 1].pts);
 k = pgs_index_find(idx, n, 90000u * 4 * (PGS_PERF_SETS / 2) + 90000 * 2, &start);
 CHECK(k == (size_t)PGS_PERF_SETS && start == k);
 printf("pgs long stream: %d display sets, %.1f MB, index read %.2f%% in %.0f ms, decode %.0f ms (%.2f ms/set)\n",
        2 * PGS_PERF_SETS, s.n / 1048576.0, 100.0 * read_bytes / s.n, 1000.0 * (t1 - t0) / CLOCKS_PER_SEC,
        1000.0 * (t2 - t1) / CLOCKS_PER_SEC, 1000.0 * (t2 - t1) / CLOCKS_PER_SEC / (2 * PGS_PERF_SETS));
 for (i = 0; i < 4; i++) img_free(im[i]);
 free(idx);
 h_free(h);
 tb_free(&s);
}

int main(int argc, char **argv) {
 const char *slash;
 (void)argc;
 if (argv[0] && (slash = strrchr(argv[0], '/'))) NAME = slash + 1;
 else if (argv[0]) NAME = argv[0];
 palettes_init();
 build_s4();
 test_colour();
 test_rle_vectors();
 test_basic();
 test_two_objects();
 test_multi_fragment();
 test_updates_and_seek();
 test_epoch_and_sizes();
 test_clipping();
 test_arena();
 test_malformed();
 test_review_critical();
 test_review_major();
 test_review_minor();
 test_fuzz();
 test_long_stream();
 test_scan_ends();
 tb_free(&S4);
 img_free(S4a); img_free(S4c);
 if (golden_misses) { printf("%s FAILED: %d golden checksum(s) differ\n", NAME, golden_misses); return 1; }
 printf("%s passed (%d fuzz iterations; sizeof decoder %u, reader %u, index entry %u)\n", NAME,
        PGS_FUZZ_ITERS, (unsigned)sizeof(struct pgs_decoder), (unsigned)sizeof(struct pgs_reader),
        (unsigned)sizeof(struct pgs_index_entry));
 return 0;
}
