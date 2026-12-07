/* Classic layout against native captures (ARM, qemu-arm, firmware FreeType).
 *   subtext_layout_test <libfreetype.so.6.3.22> <f015003t.ttf> [<native-layout-test dir>]
 * The capture set (TEST-native-layout.srt + captures/<settings>/<cue start>.raw from
 * ubsubcap) stays outside the repository. Each capture is the native 1498x408 window
 * for one cue at known player settings; the cue text comes from our own SRT parser,
 * the layout from st_classic_layout and the pixels from st_classic_draw. Every
 * capture must match bit for bit. Without the directory, only built-in checks run. */
#include "lib/subtext/src/st_internal.h"
#include <dirent.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/subtext/include/ub_subtext_sniff.h"
/* SRT in UTF-8, built and indexed: the library's two steps (st_subs_build, st_subs_index) */
static int st_srt_parse(struct st_heap *h, const uint8_t *utf8, uint32_t n, const struct st_parse_limits *lim, struct ub_st_subs *out) {
 int rc = st_subs_build(h, UB_ST_FORMAT_SRT, utf8, n, UB_ST_ENC_UTF8, lim, out);
 if (!rc && (rc = st_subs_index(out))) st_subs_release(out);
 return rc;
}
static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)
static void *resolve(void *ctx, const char *name) { return dlsym(ctx, name); }

static uint8_t *slurp(const char *path, uint32_t *n) {
 FILE *f = fopen(path, "rb");
 uint8_t *b;
 long len;
 if (!f) return 0;
 fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
 if (len < 0 || len > (64L << 20)) { fclose(f); return 0; }
 b = malloc((size_t)len + 1);
 if (fread(b, 1, (size_t)len, f) != (size_t)len) { free(b); fclose(f); return 0; }
 fclose(f);
 *n = (uint32_t)len;
 return b;
}

/* the settings of each capture folder */
static const struct { const char *dir; struct st_classic_attrs a; const char *srt; } SETS[] = {
 {"default", {0, -15, 0, 122, 1}, "TEST-native-layout.srt"}, {"normal-pos0", {0, 0, 0, 122, 1}, "TEST-native-layout.srt"},
 {"large", {0, -15, 2, 122, 1}, "TEST-native-layout.srt"}, {"small-pos-15", {0, -15, 1, 122, 1}, "TEST-native-layout.srt"},
 {"normal-pos-15-bottom0", {0, -15, 0, 122, 0}, "TEST-native-layout.srt"},
 /* wrap edge cases, to be captured: Normal, menu position 0 */
 {"wrap-normal-pos0", {0, 0, 0, 122, 1}, "TEST-native-wrap.srt"}};

static int compare(const char *path, const uint32_t *px) {
 uint32_t n = 0, w, h, pitch, y, x, diff = 0;
 uint8_t *d = slurp(path, &n);
 if (!d) return -1;
 if (n < 32 || memcmp(d, "UBCAP1", 6)) { free(d); return -2; }
 memcpy(&w, d + 8, 4); memcpy(&h, d + 12, 4); memcpy(&pitch, d + 16, 4);
 if (w != ST_CLASSIC_WINDOW_W || h != ST_CLASSIC_WINDOW_H || pitch < w * 4 || 32 + (uint64_t)pitch * h > n) { free(d); return -3; }
 for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
  uint32_t v;
  memcpy(&v, d + 32 + (size_t)y * pitch + (size_t)x * 4, 4);
  diff += v != px[(size_t)y * w + x];
 }
 free(d);
 return (int)diff;
}

/* Every capture of one settings folder: cue text from our SRT parser, layout, draw, and
 * the pixels must match the native window bit for bit; the layout's own bbox must equal
 * the box of the pixels the draw wrote. Returns the number of captures checked, -1
 * without the set's SRT. */
static int capture_set(struct st_heap *heap, struct st_gcache *cache, const struct st_fchain *font, const char *root, uint32_t s) {
 static const struct st_parse_limits lim = {200000, 4096, 16, 8192};
 static const struct st_classic_paint paint = {217u * 0x010101u, 0};   /* the owner's text_level of the captures */
 char path[1024];
 uint32_t n = 0, bom, conf, rep, dn;
 uint8_t *srt, *dec;
 struct ub_st_subs subs;
 DIR *d;
 struct dirent *e;
 int checked = 0;
 snprintf(path, sizeof path, "%s/%s", root, SETS[s].srt);
 srt = slurp(path, &n);
 if (!srt) return -1;
 {
  uint32_t enc = st_detect(srt, n, 0, &conf, &bom);
  dec = malloc(st_decode_bound(n));
  dn = st_decode(srt + bom, n - bom, enc, dec, &rep);
  CHECK(enc == UB_ST_ENC_UTF8 && st_srt_parse(heap, dec, dn, &lim, &subs) == 0);
 }
 snprintf(path, sizeof path, "%s/captures/%s", root, SETS[s].dir);
 d = opendir(path);
 while (d && (e = readdir(d))) {
  unsigned hh, mm, ss, cc;
  size_t len = strlen(e->d_name);
  uint32_t act[8];
  int64_t t, nx;
  struct st_classic_frame f;
  uint32_t *px;
  struct ub_st_surface sf;
  struct ub_st_rect bb;
  int diff;
  char cap[1100];
  const struct st_cue *c;
  if (len != 13 || strcmp(e->d_name + 9, ".raw") || sscanf(e->d_name, "%2u%2u%2u_%2u", &hh, &mm, &ss, &cc) != 4) continue;
  t = (((int64_t)hh * 3600 + mm * 60 + ss) * 1000 + cc * 10) * 90 + 90;   /* 1 ms into the cue */
  if (st_subs_at(&subs, t, act, 8, &nx) != 1) { fails++; printf("FAIL no cue for %s\n", e->d_name); continue; }
  c = &subs.cue[act[0]];
  px = calloc((size_t)ST_CLASSIC_WINDOW_W * ST_CLASSIC_WINDOW_H, 4);
  sf.size = sizeof sf; sf.pixels = (uint8_t *)px; sf.stride = ST_CLASSIC_WINDOW_W * 4; sf.width = ST_CLASSIC_WINDOW_W;
  sf.height = ST_CLASSIC_WINDOW_H; sf.format = UB_ST_FORMAT_ARGB32;
  CHECK(st_classic_layout(heap, cache, font, subs.text + c->text, c->bytes, &SETS[s].a, &f) == 0);
  CHECK(st_classic_draw(cache, font, f.ppem, f.line, f.n, &paint, 0, 0, &sf, 0, &bb) == 0);
  /* inside the window the layout box is exact (it is not clipped there) */
  if (f.bbox.x >= 0 && f.bbox.y >= 0 && f.bbox.x + f.bbox.w <= ST_CLASSIC_WINDOW_W && f.bbox.y + f.bbox.h <= ST_CLASSIC_WINDOW_H)
   CHECK(bb.x == f.bbox.x && bb.y == f.bbox.y && bb.w == f.bbox.w && bb.h == f.bbox.h);
  snprintf(cap, sizeof cap, "%s/%s", path, e->d_name);
  diff = compare(cap, px);
  if (diff) { fails++; printf("FAIL %s/%s: %d pixels differ (%u lines)\n", SETS[s].dir, e->d_name, diff, f.n); }
  checked++;
  st_classic_frame_release(heap, &f);
  free(px);
 }
 if (d) closedir(d);
 st_subs_release(&subs);
 free(dec); free(srt);
 return checked;
}

int main(int argc, char **argv) {
 struct st_heap heap = {32u << 20, 0, 0};
 struct st_fw *fw = 0;
 struct st_gcache cache;
 struct st_font font;
 struct st_fchain fc;
 void *lib;
 uint32_t checked = 0;
 if (argc < 3) return 2;
 lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
 if (!lib || st_fw_open(&heap, resolve, lib, argv[2], &fw)) { printf("subtext_layout_test FAILED: firmware FreeType\n"); return 1; }
 if (st_gcache_init(&cache, &heap, 1u << 20)) { printf("subtext_layout_test FAILED: cache\n"); return 1; }
 font.id = 1; font.backend = UB_ST_BACKEND_FW2311; font.ops = &st_fw_ops; font.face = fw;
 fc.n = 1; fc.f[0] = &font;   /* Classic alone: native */
 {  /* no pointer is used before it is checked; a given frame is
     * always left empty on failure */
  static const struct st_classic_attrs a0 = {0, 0, 0, 122, 1};
  struct st_classic_frame f;
  uint32_t used = heap.used;
  CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)"x", 1, &a0, 0) == UB_ST_EINVAL);
  f.n = 7; CHECK(st_classic_layout(0, &cache, &fc, (const uint8_t *)"x", 1, &a0, &f) == UB_ST_EINVAL && f.n == 0);
  f.n = 7; CHECK(st_classic_layout(&heap, 0, &fc, (const uint8_t *)"x", 1, &a0, &f) == UB_ST_EINVAL && f.n == 0);
  f.n = 7; CHECK(st_classic_layout(&heap, &cache, 0, (const uint8_t *)"x", 1, &a0, &f) == UB_ST_EINVAL && f.n == 0);
  f.n = 7; CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)"x", 1, 0, &f) == UB_ST_EINVAL && f.n == 0);
  f.n = 7; CHECK(st_classic_layout(&heap, &cache, &fc, 0, 1, &a0, &f) == UB_ST_EINVAL && f.n == 0);
  CHECK(heap.used == used);
 }
 {  /* built-in checks of the placement rules */
  static const struct st_classic_attrs normal = {0, -15, 0, 122, 1}, normal0 = {0, -15, 0, 122, 0}, other = {1, 5, 0, 122, 1};
  struct st_classic_frame f;
  const char *two = "<i>Dwie</i> linie\ndruga";
  uint32_t ppem;
  CHECK(st_classic_ppem(2, 122, &ppem) == 0 && ppem == 87);
  CHECK(st_classic_ppem(1, 122, &ppem) == 0 && ppem == 56);
  CHECK(st_fw_set_ppem(fw, 63) == 0);
  CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)two, (uint32_t)strlen(two), &normal, &f) == 0);
  CHECK(f.n == 2 && f.line[0].baseline == 119 && f.line[1].baseline == 187 && f.line[0].bytes == 10 && !memcmp(f.line[0].utf8, "Dwie linie", 10));
  /* OPTIONS
   * position -15 is stored as attrs[2] = +15 and the window sits at y 779 = 644 + 9 * 15
   * (the 4th line of a 4-line cue is cut below the picture); the layout table 0x45974
   * gives the x of the moved window, 211 */
  CHECK(f.win_x == 211 && f.win_y == 779);
  st_classic_frame_release(&heap, &f);
  CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)two, (uint32_t)strlen(two), &normal0, &f) == 0 && f.line[0].baseline == 187 && f.line[1].baseline == 255);
  st_classic_frame_release(&heap, &f);
  CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)"x", 1, &other, &f) == 0 && f.n == 1 && f.line[0].baseline == 187 &&
        f.win_x == 194 && f.win_y == 644);   /* window never moved: where esl_tst_PreDisplay creates it */
  st_classic_frame_release(&heap, &f);
  {  /* the sign and the clamp of the menu position: up is positive, 9 px per step */
   static const struct { int32_t pos, y; } W[] = {{0, 644}, {10, 554}, {-15, 779}, {127, 644 - 9 * 127}, {-128, 644 + 9 * 128},
                                                 {1000, 644 - 9 * 127}, {-2147483647 - 1, 644 + 9 * 128}};
   uint32_t i;
   for (i = 0; i < sizeof W / sizeof W[0]; i++) {
    struct st_classic_attrs a = {0, W[i].pos, 0, 122, 1};
    CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)"x", 1, &a, &f) == 0 && f.win_x == 211 && f.win_y == W[i].y);
    st_classic_frame_release(&heap, &f);
    a.mode = 2;
    CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)"x", 1, &a, &f) == 0 && f.win_x == 211 && f.win_y == W[i].y);
    st_classic_frame_release(&heap, &f);
   }
  }
  {  /* the layout sizes the face from the attributes itself, whatever
      * size the backend was left at (the native wrap: Normal 3 lines, Large 4) */
   static const char lng[] = "Bardzo d\xC5\x82uga pojedyncza linia, kt\xC3\xB3ra sprawdza, czy i gdzie natywny silnik "
                             "\xC5\x82" "amie tekst, gdy nie mie\xC5\x9B" "ci si\xC4\x99 w oknie napis\xC3\xB3w odtwarzacza.  #1.5";
   static const struct st_classic_attrs large = {0, -15, 2, 122, 1};
   CHECK(st_fw_set_ppem(fw, 63) == 0);
   CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)lng, sizeof lng - 1, &large, &f) == 0 && f.n == 4);
   st_classic_frame_release(&heap, &f);
   CHECK(st_fw_set_ppem(fw, 87) == 0);
   CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)lng, sizeof lng - 1, &normal, &f) == 0 && f.n == 3);
   st_classic_frame_release(&heap, &f);
   CHECK(st_fw_set_ppem(fw, 63) == 0);
  }
  {  /* the native wrap (0x1f1f0) and line loop (0x1f8a0) */
   static const struct st_classic_attrs n0 = {0, 0, 0, 122, 1};
   struct st_raster g;
   int32_t aw, ai, as;
   uint32_t m, k, j, total;
   char buf[256];
   CHECK(st_fw_set_ppem(fw, 63) == 0);
   CHECK(st_fw_glyph(fw, 'W', &g) == 0); aw = g.advance;
   CHECK(st_fw_glyph(fw, 'i', &g) == 0); ai = g.advance;
   CHECK(st_fw_glyph(fw, ' ', &g) == 0); as = g.advance;
   CHECK(aw > 0 && ai > 0 && as > 0);
   m = (uint32_t)(ST_CLASSIC_WRAP_W / aw);   /* W per full line */
   /* an empty cue has no line */
   CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)"", 0, &n0, &f) == 0 && f.n == 0);
   st_classic_frame_release(&heap, &f);
   /* one trailing break (a tag or the text) adds no line: "Hello" stays on slot 1 */
   CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)"Hello<br/>", 10, &n0, &f) == 0 && f.n == 1 && f.line[0].bytes == 5 &&
         f.line[0].baseline == 187);
   st_classic_frame_release(&heap, &f);
   CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)"Hello\n", 6, &n0, &f) == 0 && f.n == 1 && f.line[0].baseline == 187);
   st_classic_frame_release(&heap, &f);
   /* inner and doubled breaks keep their empty lines, which take slots */
   CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)"a\n\nb", 4, &n0, &f) == 0 && f.n == 3 && f.line[1].bytes == 0 &&
         f.line[0].baseline == 119 && f.line[1].baseline == 187 && f.line[2].baseline == 255);
   st_classic_frame_release(&heap, &f);
   CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)"Hello\n\n", 7, &n0, &f) == 0 && f.n == 2 && f.line[1].bytes == 0);
   st_classic_frame_release(&heap, &f);
   /* a word longer than the window breaks before the overflowing character */
   memset(buf, 'W', 50);
   CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)buf, 50, &n0, &f) == 0 && f.n == (50 + m - 1) / m && f.line[0].bytes == m);
   for (k = 0, total = 0; k < f.n; k++) { CHECK(f.line[k].width <= ST_CLASSIC_WRAP_W); total += f.line[k].bytes; }
   CHECK(total == 50);
   st_classic_frame_release(&heap, &f);
   /* a space that is itself the overflowing character ends the line and is consumed */
   for (j = 0; j < 200 && !((int32_t)(m - 1) * aw + (int32_t)j * ai <= ST_CLASSIC_WRAP_W &&
                            (int32_t)(m - 1) * aw + (int32_t)j * ai + as > ST_CLASSIC_WRAP_W); j++) {}
   CHECK(j < 200 && m - 1 + j + 2 < sizeof buf);
   if (j < 200 && m - 1 + j + 2 < sizeof buf) {
    uint32_t len = 0;
    for (k = 0; k + 1 < m; k++) buf[len++] = 'W';
    for (k = 0; k < j; k++) buf[len++] = 'i';
    buf[len++] = ' '; buf[len++] = 'x';
    CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)buf, len, &n0, &f) == 0 && f.n == 2 && f.line[0].bytes == len - 2 &&
          f.line[1].bytes == 1 && f.line[1].utf8[0] == 'x');
    st_classic_frame_release(&heap, &f);
   }
   /* a space at the start of a line counts as a break point (native quirk: an empty line) */
   buf[0] = ' '; memset(buf + 1, 'W', 50);
   CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)buf, 51, &n0, &f) == 0 && f.n == 1 + (50 + m - 1) / m && f.line[0].bytes == 0 &&
         f.line[1].bytes == m);
   st_classic_frame_release(&heap, &f);
   /* overflow after a remembered space: the line ends at that space, which is consumed */
   memset(buf, 'W', m - 1); buf[m - 1] = ' '; buf[m] = 'W'; buf[m + 1] = 'W';
   CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)buf, m + 2, &n0, &f) == 0 && f.n == 2 && f.line[0].bytes == m - 1 &&
         f.line[1].bytes == 2 && f.line[1].utf8[0] == 'W');
   st_classic_frame_release(&heap, &f);
  }
  {  /* the player's own layout table (0x45974, 16 words, ubsubcap, Normal, menu -15):
      * window 1498x408 at (211, 779), wrap width 1498, slot tops 118/186/254/322 (our
      * baselines are one pixel lower: TiDrawStringUTF8), font size 52 */
   static const int32_t T[16] = {0, 0, 211, 779, 1498, 408, 1498, 118, 186, 254, 322, 52, 2, 4, 2, 4};
   static const char four[] = "a\nb\nc\nd";
   CHECK(T[4] == ST_CLASSIC_WINDOW_W && T[5] == ST_CLASSIC_WINDOW_H && T[6] == ST_CLASSIC_WRAP_W);
   CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)four, 7, &normal, &f) == 0 && f.n == 4 && f.win_x == T[2] && f.win_y == T[3]);
   CHECK(f.line[0].baseline == T[7] + 1 && f.line[1].baseline == T[8] + 1 && f.line[2].baseline == T[9] + 1 && f.line[3].baseline == T[10] + 1);
   st_classic_frame_release(&heap, &f);
  }
  {
   const char *six = "1\n2\n3\n4\n5\n6";
   CHECK(st_classic_layout(&heap, &cache, &fc, (const uint8_t *)six, 11, &normal, &f) == 0 && f.n == 6 && f.line[5].baseline == 323 && f.line[0].baseline == 323 - 5 * 68);
   st_classic_frame_release(&heap, &f);
  }
 }
 if (argc > 3) {
  uint32_t s, sets = 0;
  for (s = 0; s < sizeof SETS / sizeof SETS[0]; s++) {
   int r = capture_set(&heap, &cache, &fc, argv[3], s);
   if (r < 0) { printf("classic layout: skipped (no %s at %s)\n", SETS[s].srt, argv[3]); continue; }
   checked += (uint32_t)r; sets++;
  }
  printf("classic layout: %u native captures, %s\n", checked, fails ? "differences" : "all bit-exact");
 } else printf("classic layout: skipped (no capture set given)\n");
 st_gcache_release(&cache);
 st_fw_close(fw);
 CHECK(heap.used == 0);
 if (fails) { printf("subtext_layout_test FAILED (%d)\n", fails); return 1; }
 printf("subtext_layout_test passed\n");
 return 0;
}
