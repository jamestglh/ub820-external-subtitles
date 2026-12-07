/* libpgs on real-disc .sup samples (not in the repository).
 *
 *   UB820_PGS_SAMPLES   colon-separated .sup paths; absent: the test skips
 *   UB820_PGS_SAMPLE_OUT  optional folder for PNG crops and a text report
 *
 * Per file: an independent segment walk (headers, sizes, coverage of every
 * byte, PCS/END pairing, PTS), the scanner's index against it, a decode in
 * random chunks with every frame checked (PTS and order against the walk,
 * every changed canvas pixel inside the reported dirty rectangles, object
 * areas inside the canvas), the decoder's counters, and a digest of all
 * frames for comparing libpgs versions. Sample files are untrusted input. */
#include "lib/pgs/pgs.h"
#include "pgs_png.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int failures;
#define EXPECT(c, ...) do { if (!(c)) { failures++; printf("  FAIL %s:%d: %s: ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint64_t fnv(uint64_t h, const void *p, size_t n) {
 const uint8_t *b = p;
 while (n--) { h ^= *b++; h *= 0x100000001b3ull; }
 return h;
}
static uint8_t *load(const char *path, size_t *n) {
 FILE *f = fopen(path, "rb");
 uint8_t *d;
 long len;
 if (!f) return 0;
 fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
 if (len <= 0 || len > (256l << 20)) { fclose(f); return 0; }
 d = malloc((size_t)len);
 if (!d || fread(d, 1, (size_t)len, f) != (size_t)len) { fclose(f); free(d); return 0; }
 fclose(f);
 *n = (size_t)len;
 return d;
}

struct walk { unsigned seg[256], sets, ends, bad; uint32_t pts[65536]; uint64_t off[65536]; int covered; };
/* Independent of libpgs: 13-byte headers back to back. */
static void segment_walk(const uint8_t *d, size_t n, struct walk *w) {
 size_t o = 0;
 int open = 0;
 memset(w, 0, sizeof *w);
 while (o + 13 <= n) {
  unsigned type = d[o + 10], size = (unsigned)d[o + 11] << 8 | d[o + 12];
  if (d[o] != 'P' || d[o + 1] != 'G') { w->bad++; break; }
  w->seg[type]++;
  if (type == 0x16) {
   if (w->sets < 65536) { w->pts[w->sets] = (uint32_t)d[o + 2] << 24 | (uint32_t)d[o + 3] << 16 | (uint32_t)d[o + 4] << 8 | d[o + 5]; w->off[w->sets] = o; }
   w->sets++; open = 1;
  }
  if (type == 0x80 && open) { w->ends++; open = 0; }
  o += 13 + size;
 }
 w->covered = o == n;
}

static const char *out_dir;
static FILE *report;
/* Opaque PNG of the objects' bounding box over mid grey (palette colours and
 * anti-aliasing are what the check is about). */
static void png_crop(const char *name, unsigned frame, const struct pgs_frame *f) {
 uint32_t pal[256], *img;
 unsigned x0 = f->width, y0 = f->height, x1 = 0, y1 = 0, i, x, y, w, h;
 char path[600];
 for (i = 0; i < f->object_count; i++) {
  const struct pgs_rect *a = &f->objects[i].area;
  if (!f->objects[i].drawn) continue;
  if (a->x < x0) x0 = a->x;
  if (a->y < y0) y0 = a->y;
  if ((unsigned)a->x + a->w > x1) x1 = a->x + a->w;
  if ((unsigned)a->y + a->h > y1) y1 = a->y + a->h;
 }
 if (x0 >= x1 || y0 >= y1) return;
 x0 = x0 > 16 ? x0 - 16 : 0; y0 = y0 > 16 ? y0 - 16 : 0;
 x1 = x1 + 16 < f->width ? x1 + 16 : f->width; y1 = y1 + 16 < f->height ? y1 + 16 : f->height;
 w = x1 - x0; h = y1 - y0;
 img = malloc((size_t)w * h * 4);
 if (!img) return;
 pgs_palette_to_argb32(f->palette, pal, pgs_matrix_for_size(f->width, f->height));
 for (y = 0; y < h; y++)
  for (x = 0; x < w; x++) {
   uint32_t p = pal[f->pixels[(size_t)(y0 + y) * f->stride + x0 + x]], a = p >> 24, out = 0xff000000u, c;
   for (c = 0; c < 24; c += 8) out |= ((((p >> c) & 255) * a + 0x60 * (255 - a) + 127) / 255) << c;
   img[(size_t)y * w + x] = out;
  }
 snprintf(path, sizeof path, "%s/%s_%03u_pts%u.png", out_dir, name, frame, f->pts);
 if (png_write_argb(path, img, w, h)) printf("  cannot write %s\n", path);
 free(img);
}

static void one(const char *path) {
 size_t n = 0, i;
 uint8_t *d = load(path, &n), *canvas, *arena, *before;
 struct walk *w = malloc(sizeof *w);
 struct pgs_decoder dec;
 struct pgs_reader *rd = malloc(sizeof *rd);
 struct pgs_index_entry *idx;
 struct pgs_scanner sc;
 const char *name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
 unsigned frames = 0, shown = 0, max_colors = 0, png_frames = 0;
 uint64_t digest = 0xcbf29ce484222325ull;
 uint32_t seed = 12345;
 size_t entries = 0, pos = 0;
 if (!d || !w || !rd) { printf("%s: cannot read\n", path); failures++; return; }
 printf("%s: %zu bytes\n", name, n);
 segment_walk(d, n, w);
 printf("  walk: PCS %u WDS %u PDS %u ODS %u END %u, display sets %u, complete %u, every byte covered %s\n",
        w->seg[0x16], w->seg[0x17], w->seg[0x14], w->seg[0x15], w->seg[0x80], w->sets, w->ends, w->covered ? "yes" : "NO");
 EXPECT(w->covered && !w->bad, "segments do not tile the file");
 /* index */
 idx = malloc(sizeof *idx * (w->sets + 1));
 pgs_scan_init(&sc, 0);
 for (;;) {
  uint64_t off;
  uint32_t want = pgs_scan_want(&sc, &off);
  struct pgs_index_entry e;
  size_t got;
  if (!want) break;
  got = off >= n ? 0 : (n - off < want ? n - off : want);
  if (pgs_scan_feed(&sc, d + (off >= n ? n : off), got, &e) == 1 && entries <= w->sets) idx[entries++] = e;
 }
 EXPECT(entries == w->sets, "index %zu entries, walk %u", entries, w->sets);
 {
  uint64_t sum = 0;
  unsigned flagged = 0, entry_points = 0, forced = 0, palette = 0, empty = 0;
  for (i = 0; i < entries && i < w->sets; i++) {
   EXPECT(idx[i].pts == w->pts[i] && idx[i].offset == w->off[i], "entry %zu", i);
   sum += idx[i].length;
   flagged += !(idx[i].flags & PGS_IDX_COMPLETE);
   entry_points += !!(idx[i].flags & PGS_IDX_ENTRY_POINT);
   forced += !!(idx[i].flags & PGS_IDX_FORCED);
   palette += !!(idx[i].flags & PGS_IDX_PALETTE_UPDATE);
   empty += !!(idx[i].flags & PGS_IDX_EMPTY);
  }
  EXPECT(sum == n - (entries ? idx[0].offset : 0), "entry lengths %llu", (unsigned long long)sum);
  printf("  index: %zu entries, %u entry points, %u forced, %u palette-only, %u empty, %u incomplete, PTS %.3f-%.3f s, pts back %u, resync %u\n",
         entries, entry_points, forced, palette, empty, flagged, entries ? idx[0].pts / 90000.0 : 0,
         entries ? idx[entries - 1].pts / 90000.0 : 0, sc.pts_backwards, sc.resyncs);
 }
 /* decode in random chunks; check each frame against the walk and the canvas diff */
 canvas = malloc(1920 * 1080); arena = malloc(4u << 20); before = malloc(1920 * 1080);
 if (!canvas || !arena || !before || pgs_decoder_init(&dec, canvas, 1920 * 1080, 1920, arena, 4u << 20, 0)) { failures++; return; }
 memcpy(before, canvas, 1920 * 1080);
 pgs_reader_init(rd, 0);
 while (pos < n) {
  size_t chunk = 1 + (seed = seed * 1103515245u + 12345u) % 20000, left;
  const uint8_t *p = d + pos;
  struct pgs_segment seg;
  if (chunk > n - pos) chunk = n - pos;
  left = chunk;
  while (pgs_reader_next(rd, &p, &left, &seg) == 1) {
   int r = pgs_decoder_segment(&dec, &seg);
   if (r == PGS_FRAME) {
    const struct pgs_frame *f = pgs_decoder_frame(&dec);
    unsigned y, x, k, outside = 0, colors = 0;
    uint8_t used[256] = {0};
    EXPECT(frames < w->sets && f->pts == w->pts[frames], "frame %u pts %u", frames, f->pts);
    for (y = 0; y < 1080; y++)
     for (x = 0; x < 1920; x++) {
      size_t o = (size_t)y * 1920 + x;
      if (canvas[o] != before[o]) {
       int in = 0;
       for (k = 0; k < f->dirty_count; k++)
        if (x >= f->dirty[k].x && x < (unsigned)f->dirty[k].x + f->dirty[k].w && y >= f->dirty[k].y && y < (unsigned)f->dirty[k].y + f->dirty[k].h) in = 1;
       outside += !in;
      }
      if (!used[canvas[o]]) { used[canvas[o]] = 1; colors++; }
     }
    EXPECT(!outside, "frame %u: %u changed pixels outside dirty rectangles", frames, outside);
    for (k = 0; k < f->object_count; k++)
     if (f->objects[k].drawn) EXPECT((unsigned)f->objects[k].area.x + f->objects[k].area.w <= f->width &&
                                     (unsigned)f->objects[k].area.y + f->objects[k].area.h <= f->height, "frame %u area", frames);
    digest = fnv(digest, f->palette, sizeof f->palette);
    for (y = 0; y < f->height; y++) digest = fnv(digest, canvas + (size_t)y * 1920, f->width);
    digest = fnv(digest, f->dirty, sizeof f->dirty[0] * f->dirty_count);
    if (!f->empty) {
     shown++;
     if (out_dir && (shown == 1 || shown == 2 || shown == 10 || colors > max_colors)) {
      if (colors > max_colors) max_colors = colors;
      if (png_frames < 12) { png_crop(name, frames, f); png_frames++; }
     }
    }
    if (report) fprintf(report, "%s frame %u pts %u state %02x objects %u empty %u dirty %u palette_changed %u pixels_changed %u\n",
                        name, frames, f->pts, f->composition_state, f->object_count, f->empty, f->dirty_count, f->palette_changed, f->pixels_changed);
    memcpy(before, canvas, 1920 * 1080);
    frames++;
   }
  }
  pos += chunk;
 }
 EXPECT(frames == w->ends, "frames %u, complete display sets %u", frames, w->ends);
 {
  const struct pgs_stats *s = &dec.stats;
  printf("  decode: %u frames (%u with pixels), digest %016llx\n", frames, shown, (unsigned long long)digest);
  printf("  counters: segments %u ignored %u ds_incomplete %u ds_skipped %u canvas_rejected %u\n",
         s->segments, s->ignored_segments, s->ds_incomplete, s->ds_skipped, s->canvas_rejected);
  printf("  objects: decoded %u invalid %u missing %u dropped %u evicted %u orphan fragments %u",
         s->objects_decoded, s->objects_invalid, s->objects_missing, s->objects_dropped, s->objects_evicted, s->fragments_orphaned);
#ifndef PGS_SAMPLE_STAGE0
  printf(" short-declared %u", s->objects_short_declared);
#endif
  printf("\n  rle_short %u rle_trailing %u windows_missing %u comp_clamped %u windows_clamped %u PDS entries giving 0xff a visible colour %u\n",
         s->rle_short, s->rle_trailing, s->windows_missing, s->comp_objects_clamped, s->windows_clamped, s->palette_ff_opaque);
  EXPECT(!s->objects_invalid && !s->objects_dropped && !s->ds_skipped, "objects or sets rejected");
 }
 free(d); free(w); free(rd); free(idx); free(canvas); free(arena); free(before);
}

int main(int argc, char **argv) {
 const char *list = getenv("UB820_PGS_SAMPLES");
 char *copy, *tok, *save = 0;
 (void)argc; (void)argv;
 if (!list || !*list) { printf("pgs_sample_test skipped (set UB820_PGS_SAMPLES)\n"); return 0; }
 out_dir = getenv("UB820_PGS_SAMPLE_OUT");
 if (out_dir) {
  char path[600];
  mkdir(out_dir, 0755);
  snprintf(path, sizeof path, "%s/frames.txt", out_dir);
  report = fopen(path, "w");
 }
 copy = strdup(list);
 for (tok = strtok_r(copy, ":", &save); tok; tok = strtok_r(0, ":", &save)) {
  struct stat st;
  if (stat(tok, &st)) { printf("%s: absent, skipped\n", tok); continue; }
  one(tok);
 }
 free(copy);
 if (report) fclose(report);
 printf("pgs_sample_test %s (%d failed checks)\n", failures ? "FAILED" : "passed", failures);
 return failures ? 1 : 0;
}
