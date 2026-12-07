/* Classic parity test (ARM, qemu-arm): the fw2311 backend with the player's own
 * libfreetype.so.6.3.22 and F015T from the firmware must reproduce the native ESL
 * capture bit for bit.
 *   subtext_classic_test <libfreetype.so.6.3.22> <f015003t.ttf> [ub820_subcap_native.raw]
 * The capture holds film dialogue, so it stays outside the repository (like the PGS
 * real-disc samples); without it the golden comparison is skipped and only the
 * self-checks run. Also checks the version gate and the surface guards. */
#include "lib/subtext/src/st_internal.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static void *resolve(void *ctx, const char *name) { return dlsym(ctx, name); }
static void fake_version(void *lib, int *a, int *b, int *c) { (void)lib; *a = 2; *b = 13; *c = 3; }
static void *ctx_real;
static void *resolve_wrong_version(void *ctx, const char *name) {
 (void)ctx;
 if (!strcmp(name, "FT_Library_Version")) return (void *)fake_version;
 return dlsym(ctx_real, name);
}

static double now_ms(void) {
 struct timespec t;
 clock_gettime(CLOCK_MONOTONIC, &t);
 return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static int golden(const char *path, uint32_t *px, int32_t w, int32_t h) {
 FILE *f = fopen(path, "rb");
 unsigned char hdr[32];
 uint32_t gw, gh, pitch, fmt;
 int32_t y, diff = 0, first = -1;
 unsigned char *row;
 if (!f) return -1;
 if (fread(hdr, 1, 32, f) != 32 || memcmp(hdr, "UBCAP1", 6)) { fclose(f); return -2; }
 memcpy(&gw, hdr + 8, 4); memcpy(&gh, hdr + 12, 4); memcpy(&pitch, hdr + 16, 4); memcpy(&fmt, hdr + 20, 4);
 if ((int32_t)gw != w || (int32_t)gh != h || fmt || pitch < gw * 4 || pitch > 1u << 16) { fclose(f); return -3; }
 row = malloc(pitch);
 for (y = 0; y < h; y++) {
  int32_t x;
  if (fread(row, 1, pitch, f) != pitch) { diff = -4; break; }
  for (x = 0; x < w; x++) {
   uint32_t g;
   memcpy(&g, row + (size_t)x * 4, 4);
   if (g != px[(size_t)y * (size_t)w + (size_t)x]) { if (first < 0) first = y * w + x; diff++; }
  }
 }
 free(row); fclose(f);
 if (diff > 0) printf("classic golden: %d pixels differ, first at x=%d y=%d\n", diff, first % w, first / w);
 return diff;
}

int main(int argc, char **argv) {
 struct st_heap heap = {8u << 20, 0, 0};
 struct st_fw *fw = 0;
 struct st_gcache cache;
 struct st_font font;
 struct st_fchain fc;
 static const struct st_classic_paint paint = {217u * 0x010101u, 0};   /* text_level 217, black outline */
 uint32_t ppem = 0;
 void *lib;
 if (argc < 3) { printf("usage: subtext_classic_test libfreetype font [golden]\n"); return 2; }
 lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
 if (!lib) { printf("subtext_classic_test FAILED: %s\n", dlerror()); return 1; }
 ctx_real = lib;
 CHECK(st_classic_ppem(0, 122, &ppem) == 0 && ppem == 63);
 CHECK(st_classic_ppem(1, 122, &ppem) == 0 && ppem == 56);
 CHECK(st_fw_open(&heap, resolve_wrong_version, lib, argv[2], &fw) == UB_ST_EBACKEND && !fw && heap.used == 0);
 CHECK(st_fw_open(&heap, resolve, lib, "/nonexistent.ttf", &fw) == UB_ST_ENOFONT && heap.used == 0);
 {
  int orc = st_fw_open(&heap, resolve, lib, argv[2], &fw);
  if (orc) { printf("subtext_classic_test FAILED: fw2311 open %d (%s)\n", orc, argv[2]); return 1; }
 }
 {
  int a, b, c;
  st_fw_version(fw, &a, &b, &c);
  CHECK(a == 2 && b == 3 && c == 11);
 }
 CHECK(st_fw_set_ppem(fw, 63) == 0);
 CHECK(st_gcache_init(&cache, &heap, 1u << 20) == 0);
 font.id = 1; font.backend = UB_ST_BACKEND_FW2311; font.ops = &st_fw_ops; font.face = fw;
 fc.n = 1; fc.f[0] = &font;   /* Classic alone: native */
 {
  /* Cue at 00:21:46.21 of the capture: text level 217 (the player's brightness),
   * Normal size, font_percent 122. Baselines 119 and 187 are measured from the capture;
   * their derivation from size/position/bottom_align is open item G2 of the spec. */
  static const char l1[] = "To moja pierwsza kradzie\xC5\xBC.", l2[] = "Nie psuj mi debiutu.";
  const struct st_classic_line lines[2] = {{(const uint8_t *)l1, sizeof l1 - 1, 119, 0}, {(const uint8_t *)l2, sizeof l2 - 1, 187, 0}};
  uint32_t *px = calloc((size_t)ST_CLASSIC_WINDOW_W * ST_CLASSIC_WINDOW_H, 4);
  struct ub_st_surface s = {sizeof s, (uint8_t *)px, ST_CLASSIC_WINDOW_W * 4, ST_CLASSIC_WINDOW_W, ST_CLASSIC_WINDOW_H, UB_ST_FORMAT_ARGB32};
  struct ub_st_surface bad = s;
  struct ub_st_rect bb;
  int32_t i;
  uint32_t colours[17], ncol = 0;
  CHECK(st_classic_draw(&cache, &fc, 63, lines, 2, &paint, 0, 0, &s, 0, &bb) == 0);
  CHECK(bb.x == 373 && bb.y == 73 && bb.w == 748 && bb.h == 128);
  for (i = 0; i < ST_CLASSIC_WINDOW_W * ST_CLASSIC_WINDOW_H; i++) {
   uint32_t v = px[i], k;
   if (!v) continue;
   CHECK((v >> 24) == 0xFF);
   for (k = 0; k < ncol && colours[k] != v; k++) {}
   if (k == ncol) { if (ncol < 17) colours[ncol++] = v; else { fails++; break; } }
  }
  CHECK(ncol == 16);   /* black + 15 grey levels, as the capture */
  if (argc > 3) {
   int d = golden(argv[3], px, ST_CLASSIC_WINDOW_W, ST_CLASSIC_WINDOW_H);
   if (d == -1) printf("classic golden: skipped (no capture at %s)\n", argv[3]);
   else { CHECK(d == 0); if (!d) printf("classic golden: bit-exact (1498x408)\n"); }
  } else printf("classic golden: skipped (no capture given)\n");
  bad.pixels = (uint8_t *)px + 1; CHECK(st_classic_draw(&cache, &fc, 63, lines, 2, &paint, 0, 0, &bad, 0, &bb) == UB_ST_EALIGN);
  bad = s; bad.stride = 100; CHECK(st_classic_draw(&cache, &fc, 63, lines, 2, &paint, 0, 0, &bad, 0, &bb) == UB_ST_EINVAL);
  bad = s; bad.stride = ST_CLASSIC_WINDOW_W * 4 + 2; CHECK(st_classic_draw(&cache, &fc, 63, lines, 2, &paint, 0, 0, &bad, 0, &bb) == UB_ST_EALIGN);
  /* size field and stride*height bounds (32-bit size_t wrap) */
  /* NULL guards */
  CHECK(st_classic_draw(&cache, &fc, 63, lines, 2, &paint, 0, 0, &s, 0, 0) == 0);
  CHECK(st_classic_draw(&cache, &fc, 63, 0, 2, &paint, 0, 0, &s, 0, &bb) == UB_ST_EINVAL);
  {
   const struct st_classic_line nul = {0, 3, 100, 0};
   CHECK(st_classic_draw(&cache, &fc, 63, &nul, 1, &paint, 0, 0, &s, 0, &bb) == UB_ST_EINVAL);
  }
  bad = s; bad.size = 4; CHECK(st_classic_draw(&cache, &fc, 63, lines, 2, &paint, 0, 0, &bad, 0, &bb) == UB_ST_EINVAL);
  bad = s; bad.stride = 0x40000000; bad.height = 10; CHECK(st_classic_draw(&cache, &fc, 63, lines, 2, &paint, 0, 0, &bad, 0, &bb) == UB_ST_EINVAL);
  bad = s; bad.width = 4096; bad.height = 4096; bad.stride = 4096 * 4 + 4; CHECK(st_surface_check(&bad) == UB_ST_EINVAL);
  bad = s; bad.width = 4096; bad.height = 4096; bad.stride = 4096 * 4; CHECK(st_surface_check(&bad) == 0);
  {  /* each glyph is rasterised once, later draws come from the cache */
   uint32_t misses = cache.misses;
   CHECK(st_classic_draw(&cache, &fc, 63, lines, 2, &paint, 0, 0, &s, 0, &bb) == 0 && cache.misses == misses && cache.hits > 0);
   /* the window drawn into a full screen at its native place gives the same pixels there */
   {
    uint32_t *scr = calloc((size_t)1920 * 1080, 4);
    struct ub_st_surface full = {sizeof full, (uint8_t *)scr, 1920 * 4, 1920, 1080, UB_ST_FORMAT_ARGB32};
    int32_t y, same = 1;
    CHECK(st_classic_draw(&cache, &fc, 63, lines, 2, &paint, 211, 779, &full, 0, &bb) == 0 && bb.x == 211 + 373 && bb.y == 779 + 73);
    for (y = 0; y < 1080 - 779 && same; y++)   /* the window bottom is below the screen there */
     same = !memcmp(scr + (size_t)(779 + y) * 1920 + 211, px + (size_t)y * ST_CLASSIC_WINDOW_W, ST_CLASSIC_WINDOW_W * 4);
    CHECK(same);
    free(scr);
   }
  }
  {  /* Classic budget proxy (qemu-arm; the device numbers come from probes/ubsubtext_bench):
      * the 2-line golden cue, layout + draw, cold (empty cache) and cached */
   static const struct st_classic_attrs a = {0, -15, 0, 122, 1};
   static const char cue[] = "To moja pierwsza kradzie\xC5\xBC.\nNie psuj mi debiutu.";
   struct st_classic_frame f;
   double t0, cold = 0, warm = 1e9;
   int i;
   for (i = 0; i < 6; i++) {
    struct st_gcache fresh;
    CHECK(st_gcache_init(&fresh, &heap, 1u << 20) == 0);
    memset(px, 0, (size_t)ST_CLASSIC_WINDOW_W * ST_CLASSIC_WINDOW_H * 4);
    t0 = now_ms();
    CHECK(st_classic_layout(&heap, &fresh, &fc, (const uint8_t *)cue, sizeof cue - 1, &a, &f) == 0 &&
          st_classic_draw(&fresh, &fc, f.ppem, f.line, f.n, &paint, 0, 0, &s, 0, &bb) == 0);
    t0 = now_ms() - t0;
    if (i) cold += t0 / 5;                /* the first run also faults pages in */
    st_classic_frame_release(&heap, &f);
    st_gcache_release(&fresh);
   }
   for (i = 0; i < 20; i++) {
    memset(px, 0, (size_t)ST_CLASSIC_WINDOW_W * ST_CLASSIC_WINDOW_H * 4);
    t0 = now_ms();
    CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)cue, sizeof cue - 1, &a, &f) == 0 &&
          st_classic_draw(&cache, &fc, f.ppem, f.line, f.n, &paint, 0, 0, &s, 0, &bb) == 0);
    t0 = now_ms() - t0;
    if (t0 < warm) warm = t0;
    st_classic_frame_release(&heap, &f);
   }
   if (argc > 3) { int d = golden(argv[3], px, ST_CLASSIC_WINDOW_W, ST_CLASSIC_WINDOW_H); CHECK(d == 0 || d == -1); }
   printf("classic timing: cue of 2 lines / 46 glyphs, cold %.2f ms, cached %.2f ms (this machine)\n", cold, warm);
  }
  free(px);
 }
 st_gcache_release(&cache);
 st_fw_close(fw);
 CHECK(heap.used == 0);
 if (fails) { printf("subtext_classic_test FAILED (%d)\n", fails); return 1; }
 printf("subtext_classic_test passed\n");
 return 0;
}
