/* libubsubtext styled path (ABI 1.1) through its table only.
 *
 * Host (static link, ASan/UBSan + alignment):  subtext_styled_test <f015003t.ttf> <CJK .otf>
 * ARM under qemu-arm, through the shared object next to the player's FreeType (as
 * subtext_api_test):  subtext_styled_test <f015003t.ttf> <CJK .otf> <libubsubtext.so> <libfreetype.so.6.3.22>
 *
 * Checks: straight-alpha output of premultiplied composition, placement (anchors, {\anN},
 * margins, picture), wrap / max_width / max_lines / spacing, effect regions, synthetic
 * styles, layout options (canvas, picture, scale), layout_restyle = a fresh layout bit for
 * bit, style_changes, the profile chain SDR / HDR / DV with styled keys, the native
 * geometry, stacked cues, warming, the fail-safe to Classic with broken fonts, and a
 * checksum of one styled frame (printed; run_tests compares host and ARM, and the device
 * bench prints the same). The font is a firmware file outside the repository. */
#include "lib/subtext/include/ub_subtext.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef SUBTEXT_SO
#include <dlfcn.h>
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)
static const struct ub_subtext_api *A;
static const struct ub_st_native_attrs NATIVE = {sizeof(struct ub_st_native_attrs), 0, -15, 122, 1, 217, 0};
static const char CUE[] = "To moja pierwsza kradzie\xC5\xBC.\nNie psuj mi debiutu.";
static const char LONG[] = "Bardzo d\xC5\x82uga pojedyncza linia, kt\xC3\xB3ra sprawdza, czy i gdzie silnik \xC5\x82" "amie tekst w wielu liniach napis\xC3\xB3w.";

static uint8_t *slurp(const char *path, uint32_t *n) {
 FILE *f = fopen(path, "rb");
 uint8_t *b;
 long len;
 if (!f) return 0;
 fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
 if (len <= 0 || len > (64L << 20)) { fclose(f); return 0; }
 b = malloc((size_t)len);
 if (fread(b, 1, (size_t)len, f) != (size_t)len) { free(b); fclose(f); return 0; }
 fclose(f);
 *n = (uint32_t)len;
 return b;
}
static void *resolve(void *ctx, const char *name) {
 (void)ctx;
#ifdef SUBTEXT_SO
 return dlsym(RTLD_DEFAULT, name);
#else
 (void)name; return 0;
#endif
}

static void log_line(void *ctx, int level, const char *line) { (void)ctx; printf("subtext_styled log %d: %s\n", level, line); }
static struct ub_st_engine *E;
static uint32_t *px;                       /* a 3840 x 2160 canvas */
static struct ub_st_style *style(const char *cfg, uint32_t profile, const struct ub_st_native_attrs *a) {
 struct ub_st_style_doc *d = 0;
 struct ub_st_style *s = 0;
 CHECK(A->style_doc_parse(E, cfg, (uint32_t)strlen(cfg), &d, 0) == 0);
 CHECK(A->style_resolve(E, d, profile, a ? a : &NATIVE, &s) == 0 && s);
 A->style_doc_free(d);
 return s;
}
static struct ub_st_stats stats(void) {
 struct ub_st_stats st;
 memset(&st, 0, sizeof st); st.size = sizeof st;
 CHECK(A->engine_stats(E, &st) == 0);
 return st;
}
/* layout (with options or not) and a CLEAR render into px (w x h); returns the region */
static struct ub_st_rect draw_l(struct ub_st_layout *l, int32_t w, int32_t h) {
 struct ub_st_surface sf = {sizeof sf, 0, w * 4, w, h, UB_ST_FORMAT_ARGB32};
 struct ub_st_render_opts ro = {sizeof ro, 0, 0, UB_ST_RENDER_CLEAR};
 struct ub_st_rect r[2], q;
 uint32_t n = 0, m = 0;
 memset(&q, 0, sizeof q);
 sf.pixels = (uint8_t *)px;
 memset(px, 0, (size_t)w * (size_t)h * 4);
 CHECK(A->layout_regions(l, r, 2, &n) == 0);
 CHECK(A->frame_render(E, l, &sf, &ro, &q, 1, &m) == 0);
 CHECK(n == m && (!n || (q.x == r[0].x && q.y == r[0].y && q.w == r[0].w && q.h == r[0].h)));   /* the layout predicts the render */
 return q;
}
static struct ub_st_rect draw(const struct ub_st_style *s, const char *text, const struct ub_st_layout_opts *o) {
 struct ub_st_layout *l = 0;
 struct ub_st_rect q;
 memset(&q, 0, sizeof q);
 CHECK(A->text_layout_ex(E, s, text, o, &l) == 0 && l);
 if (l) { q = draw_l(l, o && o->canvas_w ? o->canvas_w : 1920, o && o->canvas_h ? o->canvas_h : 1080); A->layout_free(l); }
 return q;
}
static uint32_t at(int32_t w, int32_t x, int32_t y) { return px[(size_t)y * (size_t)w + (size_t)x]; }
static uint32_t fnv(int32_t w, int32_t h) {
 const uint8_t *p = (const uint8_t *)px;
 uint32_t hsh = 2166136261u;
 size_t i;
 for (i = 0; i < (size_t)w * (size_t)h * 4u; i++) { hsh ^= p[i]; hsh *= 16777619u; }
 return hsh;
}

static void test_alpha(void) {
 static const char plain[] = "[style]\nlayout.geometry = canvas\nfont.size_mode = fixed\nfont.size = 60px\noutline.enabled = off\n";
 struct ub_st_style *s = style(plain, UB_ST_PROFILE_SDR, 0), *h = 0, *o = 0, *b = 0;
 struct ub_st_rect r = draw(s, CUE, 0);
 int32_t x, y;
 uint32_t white = 0, edge = 0, wrong = 0, amax = 0;
 char cfg[512];
 for (y = r.y; y < r.y + r.h; y++)
  for (x = r.x; x < r.x + r.w; x++) {
   uint32_t v = at(1920, x, y);
   if (!v) continue;
   if (v == 0xFFD9D9D9u) white++;                 /* text.color white at the player's level 217 */
   else if ((v & 0xFFFFFFu) == 0xD9D9D9u) edge++;    /* straight alpha: the colour stays, alpha falls */
   else wrong++;
  }
 CHECK(white > 1000 && edge > 300 && !wrong);
 /* half opacity: alpha 128 at full coverage, the colour unchanged */
 snprintf(cfg, sizeof cfg, "%stext.opacity = 50%%\n", plain);
 h = style(cfg, UB_ST_PROFILE_SDR, 0);
 r = draw(h, CUE, 0);
 for (y = r.y, wrong = 0; y < r.y + r.h; y++)
  for (x = r.x; x < r.x + r.w; x++) {
   uint32_t v = at(1920, x, y);
   if (v >> 24 > amax) amax = v >> 24;
   wrong += v && (v & 0xFFFFFFu) != 0xD9D9D9u;
  }
 CHECK(amax == 128 && !wrong);
 /* white over a black outline: opaque greys between them, never a colour outside */
 snprintf(cfg, sizeof cfg, "[style]\nlayout.geometry = canvas\nfont.size_mode = fixed\nfont.size = 60px\noutline.width = 3px\ntext.brightness = 100%%\n");
 o = style(cfg, UB_ST_PROFILE_SDR, 0);
 r = draw(o, CUE, 0);
 for (y = r.y, wrong = 0, edge = 0; y < r.y + r.h; y++)
  for (x = r.x; x < r.x + r.w; x++) {
   uint32_t v = at(1920, x, y), c = v & 0xFF;
   if (v >> 24 == 255) { wrong += (v >> 8 & 0xFF) != c || (v >> 16 & 0xFF) != c; edge += c > 0 && c < 255; }
   else wrong += v && (v & 0xFFFFFFu) != 0;    /* the outline's edge: black at partial alpha */
  }
 CHECK(!wrong && edge > 100);
 /* BLEND_OVER on an opaque plate = the CLEAR result composed over it */
 {
  struct ub_st_layout *l = 0;
  uint32_t *ref, k, bad = 0;
  struct ub_st_surface sf = {sizeof sf, (uint8_t *)px, 1920 * 4, 1920, 1080, UB_ST_FORMAT_ARGB32};
  struct ub_st_render_opts ro = {sizeof ro, 0, 0, UB_ST_RENDER_BLEND_OVER};
  struct ub_st_rect q;
  uint32_t m;
  b = style("[style]\nlayout.geometry = canvas\nfont.size_mode = fixed\nfont.size = 60px\noutline.width = 2px\noutline.opacity = 60%\n"
            "shadow.enabled = on\nshadow.opacity = 50%\ntext.opacity = 80%\n", UB_ST_PROFILE_SDR, 0);
  CHECK(A->text_layout(E, b, CUE, &l) == 0);
  r = draw_l(l, 1920, 1080);
  ref = malloc((size_t)r.w * (size_t)r.h * 4 + 4);
  for (y = 0; y < r.h; y++) memcpy(ref + (size_t)y * (size_t)r.w, px + (size_t)(r.y + y) * 1920 + r.x, (size_t)r.w * 4);
  for (k = 0; k < 1920u * 1080u; k++) px[k] = 0xFF2040A0u;
  CHECK(A->frame_render(E, l, &sf, &ro, &q, 1, &m) == 0 && m == 1);
  for (y = 0; y < r.h; y++)
   for (x = 0; x < r.w; x++) {
    uint32_t s0 = ref[(size_t)y * (size_t)r.w + (size_t)x], d = at(1920, r.x + x, r.y + y), a = s0 >> 24, c;
    for (c = 0; c < 24; c += 8) {   /* straight src over opaque dst: s a + d (1 - a) */
     double want = ((s0 >> c & 255) * a + (0xFF2040A0u >> c & 255) * (255.0 - a)) / 255.0;
     bad += (d >> 24) != 255 || (double)(d >> c & 255) < want - 1.01 || (double)(d >> c & 255) > want + 1.01;
    }
   }
  CHECK(!bad);
  A->layout_free(l);
  free(ref);
 }
 A->style_free(s); A->style_free(h); A->style_free(o); A->style_free(b);
}

static void test_place(void) {
 static const char base[] = "[style]\nlayout.geometry = canvas\nfont.size_mode = fixed\nfont.size = 50px\nlayout.margin_l = 100px\n"
                            "layout.margin_r = 100px\nlayout.margin_v = 40px\n";
 char cfg[512];
 struct ub_st_rect r[10];
 int k;
 for (k = 1; k <= 9; k++) {
  struct ub_st_style *s;
  snprintf(cfg, sizeof cfg, "%slayout.anchor = %d\n", base, k);
  s = style(cfg, UB_ST_PROFILE_SDR, 0);
  r[k] = draw(s, "Kotwica", 0);
  A->style_free(s);
 }
 /* columns: left edge at the margin, right edge at 1920 - margin, centre in between (the
  * outline of 1 px and the side bearing allow a few px) */
 CHECK(abs(r[1].x - 100) <= 6 && abs(r[7].x - 100) <= 6 && abs(r[3].x + r[3].w - 1820) <= 6 && abs(r[9].x + r[9].w - 1820) <= 6);
 CHECK(abs(r[2].x + r[2].w / 2 - 960) <= 4 && abs(r[5].x + r[5].w / 2 - 960) <= 4);
 /* rows: top at the margin, bottom at 1080 - margin (descender room), middle centred */
 CHECK(r[7].y >= 40 && r[7].y <= 60 && r[1].y + r[1].h <= 1040 + 4 && r[1].y + r[1].h >= 1040 - 16 && abs(r[5].y + r[5].h / 2 - 540) <= 8);
 /* {\an8} from the file moves a bottom style to the top; strip ignores it */
 {
  struct ub_st_style *s = style(base, UB_ST_PROFILE_SDR, 0), *t;
  struct ub_st_rect q = draw(s, "{\\an8}Kotwica", 0);
  CHECK(q.y < 100);
  snprintf(cfg, sizeof cfg, "%stext_rules.tags = strip\n", base);
  t = style(cfg, UB_ST_PROFILE_SDR, 0);
  q = draw(t, "{\\an8}Kotwica", 0);
  CHECK(q.y > 900);
  A->style_free(s); A->style_free(t);
 }
 /* alignment inside the block: left-aligned lines share the block's left edge */
 {
  struct ub_st_style *s;
  struct ub_st_layout *l = 0;
  snprintf(cfg, sizeof cfg, "%slayout.align = left\n", base);
  s = style(cfg, UB_ST_PROFILE_SDR, 0);
  CHECK(A->text_layout(E, s, "Kr\xC3\xB3tka\nDu\xC5\xBC" "o d\xC5\x82u\xC5\xBCsza linia", &l) == 0);
  if (l) {
   struct ub_st_rect q = draw_l(l, 1920, 1080);
   int32_t y, x, first[2] = {-1, -1}, mid = q.y + q.h / 2;
   for (y = q.y; y < q.y + q.h; y++)
    for (x = q.x; x < q.x + q.w; x++)
     if (at(1920, x, y) >> 24 > 128) { int i = y >= mid; if (first[i] < 0 || x < first[i]) first[i] = x; break; }
   CHECK(first[0] >= 0 && first[1] >= 0 && abs(first[0] - first[1]) <= 3);
   A->layout_free(l);
  }
  A->style_free(s);
 }
}

static void test_wrap(void) {
 static const char base[] = "[style]\nlayout.geometry = canvas\nfont.size_mode = fixed\nfont.size = 48px\n";
 char cfg[512];
 struct ub_st_style *s;
 struct ub_st_rect one, many, two, bal, greedy;
 s = style(base, UB_ST_PROFILE_SDR, 0); one = draw(s, "Jedna", 0); A->style_free(s);
 snprintf(cfg, sizeof cfg, "%slayout.max_width = 600px\n", base);
 s = style(cfg, UB_ST_PROFILE_SDR, 0); many = draw(s, LONG, 0); A->style_free(s);
 CHECK(many.w <= 600 + 8 && many.h > 3 * one.h);                       /* at least 4 lines within 600 px */
 snprintf(cfg, sizeof cfg, "%slayout.max_width = 600px\nlayout.max_lines = 2\n", base);
 s = style(cfg, UB_ST_PROFILE_SDR, 0); two = draw(s, LONG, 0); A->style_free(s);
 CHECK(two.h < many.h && two.h > one.h && two.h < 3 * one.h);         /* the first two lines only */
 snprintf(cfg, sizeof cfg, "%slayout.max_width = 1400px\nlayout.wrap = greedy\n", base);
 s = style(cfg, UB_ST_PROFILE_SDR, 0); greedy = draw(s, LONG, 0); A->style_free(s);
 snprintf(cfg, sizeof cfg, "%slayout.max_width = 1400px\nlayout.wrap = balanced\n", base);
 s = style(cfg, UB_ST_PROFILE_SDR, 0); bal = draw(s, LONG, 0); A->style_free(s);
 CHECK(bal.h == greedy.h && bal.w < greedy.w - 100);                   /* as many lines, narrower */
 /* a word longer than the line is cut, never overflowing */
 snprintf(cfg, sizeof cfg, "%slayout.max_width = 200px\n", base);
 s = style(cfg, UB_ST_PROFILE_SDR, 0); two = draw(s, "Konstantynopolita\xC5\x84" "czykowianeczka", 0); A->style_free(s);
 CHECK(two.w <= 200 + 8 && two.h > 2 * one.h);
 /* letter spacing widens, line spacing heightens */
 {
  struct ub_st_rect a, b;
  s = style(base, UB_ST_PROFILE_SDR, 0); a = draw(s, CUE, 0); A->style_free(s);
  snprintf(cfg, sizeof cfg, "%slayout.letter_spacing = 4px\n", base);
  s = style(cfg, UB_ST_PROFILE_SDR, 0); b = draw(s, CUE, 0); A->style_free(s);
  CHECK(b.w >= a.w + 4 * 20 && b.h == a.h);
  snprintf(cfg, sizeof cfg, "%slayout.line_spacing = 200%%\n", base);
  s = style(cfg, UB_ST_PROFILE_SDR, 0); b = draw(s, CUE, 0); A->style_free(s);
  CHECK(b.w == a.w && b.h >= a.h + 40);
 }
}

static void test_effects(void) {
 static const char base[] = "[style]\nlayout.geometry = canvas\nfont.size_mode = fixed\nfont.size = 50px\noutline.enabled = off\n";
 char cfg[512];
 struct ub_st_style *s;
 struct ub_st_rect a, b;
 s = style(base, UB_ST_PROFILE_SDR, 0); a = draw(s, "Efekty", 0); A->style_free(s);
 snprintf(cfg, sizeof cfg, "%soutline.enabled = on\noutline.width = 4px\n", base);
 s = style(cfg, UB_ST_PROFILE_SDR, 0); b = draw(s, "Efekty", 0); A->style_free(s);
 CHECK(b.x >= a.x - 5 && b.x <= a.x - 3 && b.w >= a.w + 6 && b.w <= a.w + 10);
 snprintf(cfg, sizeof cfg, "%sshadow.enabled = on\nshadow.dx = 10px\nshadow.dy = 6px\nshadow.blur = 0px\n", base);
 s = style(cfg, UB_ST_PROFILE_SDR, 0); b = draw(s, "Efekty", 0); A->style_free(s);
 CHECK(b.x == a.x && b.y == a.y && b.w == a.w + 10 && b.h == a.h + 6);
 snprintf(cfg, sizeof cfg, "%sshadow.enabled = on\nshadow.dx = 0px\nshadow.dy = 0px\nshadow.blur = 4px\n", base);
 s = style(cfg, UB_ST_PROFILE_SDR, 0); b = draw(s, "Efekty", 0); A->style_free(s);
 CHECK(b.x == a.x - 12 && b.w == a.w + 24);
 snprintf(cfg, sizeof cfg, "%sbox.enabled = on\nbox.padding_x = 20px\nbox.padding_y = 10px\nbox.radius = 6px\nbox.opacity = 100%%\n", base);
 s = style(cfg, UB_ST_PROFILE_SDR, 0); b = draw(s, "Efekty", 0); A->style_free(s);
 CHECK(b.w >= a.w + 40 && b.h >= a.h + 20);
 CHECK(at(1920, b.x + b.w / 2, b.y + 2) == 0xFF000000u && (at(1920, b.x, b.y) >> 24) < 255);   /* opaque box, rounded corner */
 /* synthetic bold and slant: wider ink; weight 700 is the same bold */
 {
  struct ub_st_rect bold, w700, it;
  snprintf(cfg, sizeof cfg, "%sfont.synthetic_bold = on\n", base);
  s = style(cfg, UB_ST_PROFILE_SDR, 0); bold = draw(s, "Efekty", 0); A->style_free(s);
  snprintf(cfg, sizeof cfg, "%sfont.weight = 700\n", base);
  s = style(cfg, UB_ST_PROFILE_SDR, 0); w700 = draw(s, "Efekty", 0); A->style_free(s);
  snprintf(cfg, sizeof cfg, "%sfont.italic = on\n", base);
  s = style(cfg, UB_ST_PROFILE_SDR, 0); it = draw(s, "Efekty", 0); A->style_free(s);
  CHECK(bold.w > a.w && bold.w == w700.w && bold.h == w700.h && it.w > a.w);
 }
 /* tags with text_rules.tags = styled: <b> and <font color> */
 {
  struct ub_st_rect t;
  int32_t y, x;
  uint32_t yellow = 0;
  snprintf(cfg, sizeof cfg, "%stext_rules.tags = styled\ntext.brightness = 100%%\n", base);
  s = style(cfg, UB_ST_PROFILE_SDR, 0); t = draw(s, "<b>Efekty</b> <font color=\"#FFFF00\">kolor</font>", 0); A->style_free(s);
  for (y = t.y; y < t.y + t.h; y++) for (x = t.x; x < t.x + t.w; x++) yellow += at(1920, x, y) == 0xFFFFFF00u;
  CHECK(yellow > 200);
 }
}

/* restyles equal fresh layouts, with and without kept planes (o: NULL or KEEP_PLANES) */
static void test_restyle(const struct ub_st_layout_opts *o) {
 static const char *const v[][2] = {
  {"text.color = #FFE070\noutline.color = #102040\n", "8"},        /* PAINT */
  {"outline.width = 5px\noutline.softness = 1px\n", "2"},           /* MASKS */
  {"shadow.blur = 6px\nshadow.dx = -3px\nbox.enabled = on\n", "4"}, /* EFFECTS */
  {"font.size = 40px\n", "1"},                                       /* LAYOUT */
  {"text.brightness = 50%\nbox.padding_x = 30px\n", "12"},
  {"text.opacity = 70%\noutline.opacity = 80%\n", "8"}};                 /* PAINT that changes the shadow's source */
 static const char base[] = "[style]\nlayout.geometry = canvas\nfont.size_mode = fixed\nfont.size = 50px\noutline.width = 2px\n"
                            "shadow.enabled = on\nbox.color = #203040\n";
 char cfg[512];
 struct ub_st_style *s0 = style(base, UB_ST_PROFILE_SDR, 0);
 struct ub_st_layout *l0 = 0;
 uint32_t i, cls;
 CHECK(A->text_layout_ex(E, s0, CUE, o, &l0) == 0);
 CHECK(A->style_changes(s0, s0, &cls) == 0 && cls == 0);
 for (i = 0; l0 && i < sizeof v / sizeof v[0]; i++) {
  struct ub_st_style *s1;
  struct ub_st_layout *a = 0, *b = 0;
  struct ub_st_rect ra, rb;
  uint32_t *keep = malloc((size_t)1920 * 1080 * 4), before;
  snprintf(cfg, sizeof cfg, "%s%s", base, v[i][0]);
  s1 = style(cfg, UB_ST_PROFILE_SDR, 0);
  CHECK(A->style_changes(s0, s1, &cls) == 0 && cls == (uint32_t)atoi(v[i][1]));
  before = stats().cache_misses;
  CHECK(A->layout_restyle(E, l0, s1, &a) == 0 && a);
  if (cls == 8) CHECK(stats().cache_misses == before);                /* a colour: no new glyph or mask */
  CHECK(A->text_layout_ex(E, s1, CUE, o, &b) == 0 && b);
  if (a && b) {
   ra = draw_l(a, 1920, 1080); memcpy(keep, px, (size_t)1920 * 1080 * 4);
   rb = draw_l(b, 1920, 1080);
   CHECK(ra.x == rb.x && ra.y == rb.y && ra.w == rb.w && ra.h == rb.h && !memcmp(keep, px, (size_t)1920 * 1080 * 4));
  }
  A->layout_free(a); A->layout_free(b); A->style_free(s1);
  free(keep);
 }
 /* the old layout stays valid; restyling into Classic and back */
 {
  struct ub_st_style *c = style("[style]\n", UB_ST_PROFILE_SDR, 0);
  struct ub_st_layout *a = 0, *b = 0;
  CHECK(A->style_changes(s0, c, &cls) == 0 && (cls & UB_ST_CHANGE_LAYOUT));
  CHECK(A->layout_restyle(E, l0, c, &a) == 0 && a && A->layout_restyle(E, a, s0, &b) == 0 && b);
  if (b) { struct ub_st_rect q = draw_l(b, 1920, 1080); CHECK(q.w > 0); }
  A->layout_free(a); A->layout_free(b); A->style_free(c);
 }
 if (l0) { struct ub_st_rect q = draw_l(l0, 1920, 1080); CHECK(q.w > 0); }
 CHECK(A->layout_restyle(E, l0, 0, 0) == UB_ST_EINVAL && A->style_changes(s0, 0, &cls) == UB_ST_EINVAL);
 A->layout_free(l0); A->style_free(s0);
}

static void test_opts(void) {
 static const char cfg[] = "[style]\nlayout.geometry = canvas\nfont.size_mode = fixed\nfont.size = 50px\noutline.width = 2px\n";
 struct ub_st_style *s = style(cfg, UB_ST_PROFILE_SDR, 0), *c = style("[style]\n", UB_ST_PROFILE_SDR, 0);
 struct ub_st_layout_opts o;
 struct ub_st_layout *l = 0;
 struct ub_st_rect hd, uhd, sd, lb, half;
 memset(&o, 0, sizeof o); o.size = sizeof o;
 hd = draw(s, CUE, 0);
 o.canvas_w = 3840; o.canvas_h = 2160; uhd = draw(s, CUE, &o);
 /* hinting rounds advances per size: proportional within 2 % */
 CHECK(abs(uhd.x - 2 * hd.x) <= hd.w / 50 + 4 && abs(uhd.w - 2 * hd.w) <= hd.w / 25 + 8 && abs(uhd.h - 2 * hd.h) <= 8);
 o.canvas_w = 1280; o.canvas_h = 720; sd = draw(s, CUE, &o);
 CHECK(abs(sd.w * 3 - hd.w * 2) <= hd.w / 10 && abs((sd.y + sd.h) * 3 - (hd.y + hd.h) * 2) <= 12);
 o.canvas_w = 0; o.canvas_h = 0; o.picture.x = 0; o.picture.y = 138; o.picture.w = 1920; o.picture.h = 804;   /* scope 2.39:1 */
 lb = draw(s, CUE, &o);
 CHECK(lb.w == hd.w && lb.y + lb.h <= 138 + 804 && lb.y + lb.h > 138 + 804 - 80);
 memset(&o.picture, 0, sizeof o.picture); o.scale_q16 = 32768;   /* a half-size thumbnail look */
 half = draw(s, CUE, &o);
 CHECK(abs(half.w * 2 - hd.w) <= 12);
 /* refused options */
 o.scale_q16 = 0; o.flags = 2; CHECK(A->text_layout_ex(E, s, CUE, &o, &l) == UB_ST_EINVAL && !l); o.flags = 0;
 o.size = 8; CHECK(A->text_layout_ex(E, s, CUE, &o, &l) == UB_ST_EINVAL); o.size = sizeof o;
 o.canvas_w = 100; CHECK(A->text_layout_ex(E, s, CUE, &o, &l) == UB_ST_EINVAL); o.canvas_w = 0;
 o.picture.x = 100; o.picture.w = 1900; o.picture.h = 10; CHECK(A->text_layout_ex(E, s, CUE, &o, &l) == UB_ST_EINVAL);
 memset(&o.picture, 0, sizeof o.picture);
 o.scale_q16 = 100; CHECK(A->text_layout_ex(E, s, CUE, &o, &l) == UB_ST_EINVAL); o.scale_q16 = 0;
 /* Classic draws the screen only */
 o.canvas_w = 1280; o.canvas_h = 720; CHECK(A->text_layout_ex(E, c, CUE, &o, &l) == UB_ST_ENOTIMPL && !l);
 CHECK(A->text_layout_ex(E, c, CUE, 0, &l) == 0 && l);
 A->layout_free(l);
 A->style_free(s); A->style_free(c);
}

/* styled keys through the profile chain: preset -> [style] -> [style.hdr] / [style.dv] */
static void test_profiles(void) {
 static const char cfg[] = "[style]\nlayout.geometry = canvas\nfont.size_mode = fixed\nfont.size = 50px\noutline.enabled = off\n"
                           "[style.hdr]\ntext.brightness = 60%\n[style.dv]\nshadow.enabled = on\nshadow.blur = 0px\n";
 struct ub_st_style *sdr = style(cfg, UB_ST_PROFILE_SDR, 0), *hdr = style(cfg, UB_ST_PROFILE_HDR, 0), *dv = style(cfg, UB_ST_PROFILE_DV, 0);
 uint32_t cls;
 struct ub_st_rect a, b;
 CHECK(A->style_changes(sdr, hdr, &cls) == 0 && cls == UB_ST_CHANGE_PAINT);
 CHECK(A->style_changes(sdr, dv, &cls) == 0 && cls == UB_ST_CHANGE_EFFECTS);
 a = draw(sdr, "Profil", 0);
 CHECK(at(1920, a.x + a.w / 2, a.y + a.h / 2) >> 24 == 0 || (at(1920, a.x + a.w / 2, a.y + a.h / 2) & 0xFFFFFF) == 0xD9D9D9);
 {
  int32_t x, y;
  uint32_t full = 0, other = 0;
  b = draw(hdr, "Profil", 0);
  for (y = b.y; y < b.y + b.h; y++) for (x = b.x; x < b.x + b.w; x++) { uint32_t v = at(1920, x, y); full += v == 0xFF999999u; other += v && (v & 0xFFFFFF) != 0x999999; }
  CHECK(b.x == a.x && b.w == a.w && full > 100 && !other);   /* 60 %: level 153 */
 }
 b = draw(dv, "Profil", 0);
 CHECK(b.w == a.w + 2 && b.h == a.h + 2);                     /* the default 2 px shadow */
 A->style_free(sdr); A->style_free(hdr); A->style_free(dv);
}

/* the native geometry with one styled key: where Classic puts the text */
static void test_native(void) {
 struct ub_st_style *c = style("[style]\n", UB_ST_PROFILE_SDR, 0), *s = style("[style]\nshadow.enabled = on\nshadow.blur = 0px\n", UB_ST_PROFILE_SDR, 0);
 struct ub_st_layout *l = 0;
 struct ub_st_rect rc, rs, r1;
 struct ub_st_native_attrs big = NATIVE;
 uint32_t n;
 CHECK(A->text_layout(E, c, CUE, &l) == 0 && A->layout_regions(l, &rc, 1, &n) == 0 && n == 1);
 A->layout_free(l); l = 0;
 rs = draw(s, CUE, 0);
 CHECK(abs(rs.y - rc.y) <= 4 && abs(rs.y + rs.h - 2 - (rc.y + rc.h)) <= 4 && abs(rs.x + rs.w / 2 - (rc.x + rc.w / 2)) <= 6);
 r1 = draw(s, "Jedna linia", 0);
 CHECK(r1.y > rs.y + 30);                                     /* one line: slot 1, as native */
 A->style_free(s);
 big.size_step = 2; big.position = 0;                         /* Large, menu position 0: the window at y 644 */
 s = style("[style]\nshadow.enabled = on\n", UB_ST_PROFILE_SDR, &big);
 r1 = draw(s, CUE, 0);
 CHECK(r1.y > 644 && r1.y < 644 + 200);
 A->style_free(s); A->style_free(c);
}

/* stacked cues (every look stacks, D8: text_rules.overlap = stack or not, the same picture),
 * and warming the styled glyphs and masks */
static void test_subs(void) {
 static const char srt[] = "1\n00:00:01,000 --> 00:00:05,000\nPierwszy\n\n2\n00:00:02,000 --> 00:00:04,000\nDrugi\n\n";
 struct ub_st_subs *subs = 0;
 struct ub_st_frame_key key;
 struct ub_st_style *one = style("[style]\nlayout.geometry = canvas\noutline.width = 2px\n", UB_ST_PROFILE_SDR, 0);
 struct ub_st_style *stk = style("[style]\nlayout.geometry = canvas\noutline.width = 2px\ntext_rules.overlap = stack\n", UB_ST_PROFILE_SDR, 0);
 struct ub_st_layout *a = 0, *b = 0;
 struct ub_st_rect ra = {0, 0, 0, 0}, rb;
 int64_t next;
 uint32_t before;
 memset(&key, 0, sizeof key); key.size = sizeof key;
 CHECK(A->subs_parse(E, srt, sizeof srt - 1, 0, &subs, 0) == 0);
 CHECK(A->subs_at(subs, 3 * 90000, &key, &next) == 0 && key.n == 2);
 CHECK(A->frame_layout_ex(E, one, subs, &key, 0, &a) == 0 && A->frame_layout_ex(E, stk, subs, &key, 0, &b) == 0);
 if (a && b) { ra = draw_l(a, 1920, 1080); rb = draw_l(b, 1920, 1080); CHECK(rb.h == ra.h && rb.y == ra.y && rb.x == ra.x && rb.w == ra.w); }
 A->layout_free(a); A->layout_free(b); a = 0;
 key.n = 1;                                                      /* the earliest alone: lower, at the same edge */
 CHECK(A->frame_layout_ex(E, one, subs, &key, 0, &a) == 0);
 if (a) { struct ub_st_rect rc = draw_l(a, 1920, 1080); CHECK(ra.h > rc.h + 30 && ra.y + ra.h == rc.y + rc.h); A->layout_free(a); }
 key.n = 2;
 CHECK(A->warm_glyphs(E, stk, subs, 0) == 0);
 before = stats().cache_misses;
 CHECK(A->frame_layout_ex(E, stk, subs, &key, 0, &a) == 0);
 if (a) { draw_l(a, 1920, 1080); A->layout_free(a); }
 CHECK(stats().cache_misses == before);                        /* everything was warmed */
 A->style_free(one); A->style_free(stk);
 A->subs_free(subs);
}

/* the fail-safe: a styled style whose font is broken shows Classic, counted, never a crash */
static void test_hostile(const char *ttf) {
 uint32_t n = 0, it, id, shown = 0;
 uint8_t *data = slurp(ttf, &n), *m;
 struct ub_st_font_opts o = {sizeof o, UB_ST_BACKEND_FT213, 0, 0, "user:0123456789abcdef"};
 struct ub_st_style *s = style("[style]\nfont.family = user:0123456789abcdef\noutline.width = 3px\nshadow.enabled = on\n", UB_ST_PROFILE_SDR, 0);
 struct ub_st_stats st0 = stats(), st1;
 uint32_t seed = 777;
 CHECK(data != 0);
 if (!data) return;
 m = malloc(n);
 for (it = 0; it < 60; it++) {
  uint32_t len = n, flips = 1 + it % 32, f;
  memcpy(m, data, n);
  for (f = 0; f < flips; f++) { seed = seed * 1103515245u + 12345u; m[(seed >> 8) % n] ^= (uint8_t)(seed >> 3 | 1); }
  if (it % 4 == 3) len = 12 + (seed >> 4) % (n - 12);
  if (A->font_add_memory(E, m, len, &o, &id) == 0) {
   struct ub_st_layout *l = 0;
   int rc = A->text_layout(E, s, CUE, &l);
   CHECK(rc == 0 && l);
   if (l) { draw_l(l, 1920, 1080); shown++; A->layout_free(l); }
   CHECK(A->font_remove(E, id) == 0);
  }
 }
 st1 = stats();
 CHECK(st1.styled_layouts + st1.styled_fallbacks > st0.styled_layouts + st0.styled_fallbacks);
 printf("subtext_styled: %u of 60 corrupted user fonts shown (styled %u, Classic fail-safe %u), none crashed\n", shown,
        st1.styled_layouts - st0.styled_layouts, st1.styled_fallbacks - st0.styled_fallbacks);
 free(m); free(data);
 A->style_free(s);
}

static void test_misc(void) {
 struct ub_st_style *s = style("[style]\nlayout.geometry = canvas\noutline.width = 2px\nshadow.enabled = on\n", UB_ST_PROFILE_SDR, 0);
 struct ub_st_layout *l = 0;
 struct ub_st_rect r;
 uint32_t m = 9, k, any = 0;
 struct ub_st_surface sf = {sizeof sf, 0, 1920 * 4, 1920, 1080, UB_ST_FORMAT_ARGB32};
 struct ub_st_render_opts ro = {sizeof ro, 0, 0, UB_ST_RENDER_CLEAR};
 sf.pixels = (uint8_t *)px;
 CHECK(A->text_layout(E, s, "", &l) == 0 && l);                 /* nothing to draw */
 if (l) { CHECK(A->layout_regions(l, &r, 1, &m) == 0 && m == 0); A->layout_free(l); l = 0; }
 CHECK(A->text_layout(E, s, CUE, &l) == 0);
 memset(px, 0, (size_t)1920 * 1080 * 4);
 CHECK(A->frame_render(E, l, &sf, &ro, 0, 0, &m) == UB_ST_ELIMIT && m == 0);   /* no room for the region: nothing written */
 for (k = 0; k < 1920u * 1080u; k++) any |= px[k];
 CHECK(!any);
 {  /* CLEAR on a filled surface cut through the region: changes only inside the reported region */
  struct ub_st_rect lr, q;
  uint32_t n;
  CHECK(A->layout_regions(l, &lr, 1, &n) == 0 && n == 1);
  for (k = 0; k < 1920u * 1080u; k++) px[k] = 0x12345678u;
  sf.width = 300; sf.height = 100;
  ro.dst_origin_x = lr.x + lr.w - 150; ro.dst_origin_y = lr.y - 50;
  CHECK(A->frame_render(E, l, &sf, &ro, &q, 1, &m) == 0 && m == 1);
  for (k = 0, any = 0; k < 300u * 100u; k++) {
   int32_t x = (int32_t)(k % 300), y = (int32_t)(k / 300), cx = x + ro.dst_origin_x, cy = y + ro.dst_origin_y;
   if (px[(size_t)y * 1920 + (size_t)x] != 0x12345678u && (cx < q.x || cy < q.y || cx >= q.x + q.w || cy >= q.y + q.h)) any++;
  }
  CHECK(!any && q.x == ro.dst_origin_x && q.y == lr.y);
 }
 A->layout_free(l);
 A->style_free(s);
}

/* characters the font lacks (blanks, format characters, a fallback font, the
 * fail-safe), stacked layouts restyled, BLEND_OVER onto nothing, the default limits */
static void test_cp6(const char *ttf, const char *otf) {
 static const char base[] = "[style]\nlayout.geometry = canvas\nfont.size_mode = fixed\nfont.size = 50px\noutline.width = 2px\n";
 struct ub_st_style *s = style(base, UB_ST_PROFILE_SDR, 0);
 struct ub_st_rect a, b;
 struct ub_st_stats st0, st1;
 uint32_t *keep = malloc((size_t)1920 * 1080 * 4), id = 0;
 struct ub_st_font_opts o = {sizeof o, UB_ST_BACKEND_FT213, 0, 0, "rom:Iwata"};
 /* a tab is a blank; a zero-width space takes no room */
 a = draw(s, "Ala ma", 0); memcpy(keep, px, (size_t)1920 * 1080 * 4);
 b = draw(s, "Ala\tma", 0);
 CHECK(a.x == b.x && a.w == b.w && a.h == b.h && !memcmp(keep, px, (size_t)1920 * 1080 * 4));
 b = draw(s, "Ala \xE2\x80\x8Bma", 0);
 CHECK(a.x == b.x && a.w == b.w);
 /* a character none of the fonts has: the first font's box inside the look, the cue stays styled */
 st0 = stats();
 b = draw(s, "Ala \xE4\xB8\xAD ma", 0);
 st1 = stats();
 CHECK(st1.styled_fallbacks == st0.styled_fallbacks && st1.styled_layouts == st0.styled_layouts + 1 && b.w > a.w);
 /* with a CJK font in the fallback chain the same cue stays styled, the character from it */
 CHECK(A->font_add_path(E, otf, &o, &id) == 0 && A->font_set_fallbacks(E, &id, 1) == 0);
 st0 = stats();
 b = draw(s, "Ala \xE4\xB8\xAD ma", 0);
 st1 = stats();
 CHECK(st1.styled_layouts == st0.styled_layouts + 1 && st1.styled_fallbacks == st0.styled_fallbacks && b.w > a.w + 20);
 CHECK(A->font_remove(E, id) == 0);   /* also leaves the fallback chain */
 /* BLEND_OVER onto transparent pixels is the pixel itself (non-primary colours, soft edges) */
 {
  struct ub_st_style *c = style("[style]\nlayout.geometry = canvas\nfont.size_mode = fixed\nfont.size = 50px\noutline.width = 3px\n"
                                "outline.softness = 1px\noutline.color = #C08040\nshadow.enabled = on\nshadow.color = #40A0C0\nshadow.blur = 4px\n",
                                UB_ST_PROFILE_SDR, 0);
  struct ub_st_layout *l = 0;
  struct ub_st_surface sf = {sizeof sf, 0, 1920 * 4, 1920, 1080, UB_ST_FORMAT_ARGB32};
  struct ub_st_render_opts ro = {sizeof ro, 0, 0, UB_ST_RENDER_BLEND_OVER};
  struct ub_st_rect q;
  uint32_t m = 0;
  sf.pixels = (uint8_t *)px;
  CHECK(A->text_layout(E, c, CUE, &l) == 0);
  if (l) {
   draw_l(l, 1920, 1080); memcpy(keep, px, (size_t)1920 * 1080 * 4);
   memset(px, 0, (size_t)1920 * 1080 * 4);
   CHECK(A->frame_render(E, l, &sf, &ro, &q, 1, &m) == 0 && m == 1 && !memcmp(keep, px, (size_t)1920 * 1080 * 4));
   ro.flags = UB_ST_RENDER_BLEND_OVER | UB_ST_RENDER_CLEAR;
   CHECK(A->frame_render(E, l, &sf, &ro, &q, 1, &m) == 0 && !memcmp(keep, px, (size_t)1920 * 1080 * 4));
   A->layout_free(l);
  }
  A->style_free(c);
 }
 /* a stacked frame layout restyled equals the fresh frame layout: to Classic (one cue) and
  * to another anchor (the order follows the new edge) */
 {
  static const char srt[] = "1\n00:00:01,000 --> 00:00:05,000\nPierwszy\n\n2\n00:00:02,000 --> 00:00:04,000\nDrugi\n\n";
  struct ub_st_subs *subs = 0;
  struct ub_st_frame_key key;
  struct ub_st_style *stk = style("[style]\nlayout.geometry = canvas\noutline.width = 2px\ntext_rules.overlap = stack\n", UB_ST_PROFILE_SDR, 0);
  struct ub_st_style *top = style("[style]\nlayout.geometry = canvas\noutline.width = 2px\ntext_rules.overlap = stack\nlayout.anchor = 8\n", UB_ST_PROFILE_SDR, 0);
  struct ub_st_style *cls = style("[style]\n", UB_ST_PROFILE_SDR, 0);
  struct ub_st_layout *l = 0, *r = 0, *f = 0;
  int64_t next;
  memset(&key, 0, sizeof key); key.size = sizeof key;
  CHECK(A->subs_parse(E, srt, sizeof srt - 1, 0, &subs, 0) == 0 && A->subs_at(subs, 3 * 90000, &key, &next) == 0 && key.n == 2);
  CHECK(A->frame_layout(E, stk, subs, &key, &l) == 0);
  CHECK(A->layout_restyle(E, l, cls, &r) == 0 && A->frame_layout(E, cls, subs, &key, &f) == 0);
  if (r && f) { a = draw_l(r, 1920, 1080); memcpy(keep, px, (size_t)1920 * 1080 * 4); b = draw_l(f, 1920, 1080);
                CHECK(a.y == b.y && a.h == b.h && !memcmp(keep, px, (size_t)1920 * 1080 * 4)); }
  A->layout_free(r); A->layout_free(f); r = f = 0;
  CHECK(A->layout_restyle(E, l, top, &r) == 0 && A->frame_layout(E, top, subs, &key, &f) == 0);
  if (r && f) { a = draw_l(r, 1920, 1080); memcpy(keep, px, (size_t)1920 * 1080 * 4); b = draw_l(f, 1920, 1080);
                CHECK(a.y == b.y && a.h == b.h && a.y < 200 && !memcmp(keep, px, (size_t)1920 * 1080 * 4)); }
  A->layout_free(r); A->layout_free(f); A->layout_free(l);
  A->style_free(stk); A->style_free(top); A->style_free(cls);
  A->subs_free(subs);
 }
 /* the default limits (8 MiB heap, 1 MiB cache): Large with every effect and a block box,
  * the next cue laid out while the current one lives; never an error, at worst Classic */
 {
  struct ub_st_host host = {sizeof host, 0, 0, 0, resolve};
  struct ub_st_engine *e2 = 0, *keep_e = E;
  struct ub_st_font_opts fo = {sizeof fo, UB_ST_BACKEND_FT213, 0, 0, "rom:F015T"};
  struct ub_st_native_attrs big = NATIVE;
  struct ub_st_style *fx;
  struct ub_st_layout *l1 = 0, *l2 = 0;
  big.size_step = 2;
  CHECK(A->engine_create(&host, 0, &e2) == 0 && A->font_add_path(e2, ttf, &fo, &id) == 0);
  E = e2;
  fx = style("[style]\noutline.width = 4px\noutline.softness = 1px\nshadow.enabled = on\nshadow.dx = 4px\nshadow.dy = 4px\n"
             "shadow.blur = 8px\nbox.enabled = on\nbox.mode = block\nbox.radius = 8px\n", UB_ST_PROFILE_SDR, &big);
  CHECK(A->text_layout(E, fx, LONG, &l1) == 0 && l1 && A->text_layout(E, fx, CUE, &l2) == 0 && l2);
  st1 = stats();
  CHECK(st1.styled_layouts + st1.styled_fallbacks == 2);
  printf("subtext_styled: default limits, two Large full-effect layouts alive: styled %u, Classic %u, heap peak %u\n",
         st1.styled_layouts, st1.styled_fallbacks, st1.heap_peak);
  A->layout_free(l1); A->layout_free(l2); A->style_free(fx);
  A->engine_destroy(e2);
  E = keep_e;
 }
 free(keep);
 A->style_free(s);
}

/* styled effects */
static uint64_t fake_us;
static uint64_t fake_clock(void *ctx) { (void)ctx; return fake_us += 100; }
static void test_cp6b(const char *ttf) {
 /* #6: the shadow is the alpha of the text as composed (fill over outline), not the larger
  * of the two: 50 % fill over a 50 % outline is about 192, and so is its shadow */
 {
  struct ub_st_style *s = style("[style]\nlayout.geometry = canvas\nfont.size_mode = fixed\nfont.size = 80px\noutline.width = 3px\n"
                                "text.opacity = 50%\noutline.opacity = 50%\noutline.color = #FF0000\nshadow.enabled = on\n"
                                "shadow.color = #00FF00\nshadow.opacity = 100%\nshadow.blur = 0px\nshadow.dx = 32px\nshadow.dy = 0px\n",
                                UB_ST_PROFILE_SDR, 0);
  struct ub_st_rect r = draw(s, "I", 0);   /* narrow: the shadow 32 px aside does not meet the text */
  uint32_t fg = 0, sh = 0;
  int32_t x, y;
  for (y = r.y; y < r.y + r.h; y++)
   for (x = r.x; x < r.x + r.w; x++) {
    uint32_t v = at(1920, x, y), a = v >> 24;
    if ((v & 0xFFFFFFu) == 0x00FF00u) { if (a > sh) sh = a; }
    else if (a > fg) fg = a;
   }
  if (fg < sh || fg - sh > 1) printf("FAIL shadow alpha %u under text alpha %u\n", sh, fg);
  CHECK(fg >= 190 && sh + 1 >= fg && sh <= fg + 1);
  A->style_free(s);
 }
 /* #10: with no room for regions (cap 0), a render that changes nothing (the surface does
  * not meet the region) succeeds, styled and Classic */
 {
  struct ub_st_style *s = style("[style]\nlayout.geometry = canvas\noutline.width = 2px\n", UB_ST_PROFILE_SDR, 0), *c = style("[style]\n", UB_ST_PROFILE_SDR, 0);
  struct ub_st_layout *l = 0, *lc = 0;
  struct ub_st_surface sf = {sizeof sf, 0, 64 * 4, 64, 64, UB_ST_FORMAT_ARGB32};
  struct ub_st_render_opts ro = {sizeof ro, 0, 0, UB_ST_RENDER_CLEAR};   /* the surface at the canvas' top left */
  uint32_t m = 7;
  sf.pixels = (uint8_t *)px;
  CHECK(A->text_layout(E, s, CUE, &l) == 0 && A->text_layout(E, c, CUE, &lc) == 0);
  CHECK(A->frame_render(E, l, &sf, &ro, 0, 0, &m) == 0 && m == 0);
  m = 7;
  CHECK(A->frame_render(E, lc, &sf, &ro, 0, 0, &m) == 0 && m == 0);
  A->layout_free(l); A->layout_free(lc); A->style_free(s); A->style_free(c);
 }
 /* #12: warming is per style: a style warmed after another one was warmed in part starts
  * from the beginning of the file, and its layouts then need nothing new */
 {
  static const char srt[] = "1\n00:00:01,000 --> 00:00:02,000\nAbc def\n\n2\n00:00:03,000 --> 00:00:04,000\nGhi jkl\n\n"
                             "3\n00:00:05,000 --> 00:00:06,000\nMno pqr stu\n\n4\n00:00:07,000 --> 00:00:08,000\nVwx yz\n\n";
  struct ub_st_host host = {sizeof host, 0, fake_clock, 0, resolve};
  struct ub_st_engine *e2 = 0, *keep_e = E;
  struct ub_st_font_opts fo = {sizeof fo, UB_ST_BACKEND_FT213, 0, 0, "rom:F015T"};
  struct ub_st_style *sa, *sb;
  struct ub_st_subs *subs = 0;
  struct ub_st_frame_key key;
  uint32_t id, before, k;
  int rc;
  CHECK(A->engine_create(&host, 0, &e2) == 0 && A->font_add_path(e2, ttf, &fo, &id) == 0);
  E = e2;
  sa = style("[style]\nlayout.geometry = canvas\noutline.width = 2px\n", UB_ST_PROFILE_SDR, 0);
  sb = style("[style]\nlayout.geometry = canvas\noutline.width = 5px\nfont.size_mode = fixed\nfont.size = 70px\n", UB_ST_PROFILE_SDR, 0);
  CHECK(A->subs_parse(E, srt, sizeof srt - 1, 0, &subs, 0) == 0);
  CHECK(A->warm_glyphs(E, sa, subs, 50) == 1);           /* A in part: a slice, more to do */
  for (k = 0; k < 1000 && (rc = A->warm_glyphs(E, sb, subs, 150)) == 1; k++) {}
  CHECK(rc == 0);
  before = stats().cache_misses;
  memset(&key, 0, sizeof key); key.size = sizeof key;
  for (k = 0; k < 4; k++) {
   struct ub_st_layout *l = 0;
   int64_t next;
   CHECK(A->subs_at(subs, (int64_t)(2 * k + 1) * 90000 + 45000, &key, &next) == 0 && key.n == 1);
   CHECK(A->frame_layout(E, sb, subs, &key, &l) == 0);
   A->layout_free(l);
  }
  if (stats().cache_misses != before) printf("FAIL style B warmed in part: %u misses\n", stats().cache_misses - before);
  CHECK(stats().cache_misses == before);
  A->subs_free(subs); A->style_free(sa); A->style_free(sb);
  A->engine_destroy(e2);
  E = keep_e;
 }
 /* an outline of effective alpha 0 does not change a box pixel's colour */
 {
  struct ub_st_style *s = style("[style]\nlayout.geometry = canvas\nfont.size_mode = fixed\nfont.size = 60px\noutline.width = 2px\n"
                                "outline.color = #FF0000\noutline.opacity = 1%\nbox.enabled = on\nbox.color = #404040\nbox.opacity = 1%\n"
                                "text.opacity = 0%\n", UB_ST_PROFILE_SDR, 0);
  struct ub_st_rect r = draw(s, CUE, 0);
  uint32_t wrong = 0;
  int32_t x, y;
  for (y = r.y; y < r.y + r.h; y++)
   for (x = r.x; x < r.x + r.w; x++) { uint32_t v = at(1920, x, y); wrong += v >> 24 == 3 && (v & 0xFFFFFFu) != 0x404040u; }
  if (wrong) printf("FAIL %u box pixels changed colour by an invisible outline\n", wrong);
  CHECK(!wrong);
  A->style_free(s);
 }
}

/* kept planes are shared by a colour restyle (it allocates the pixels, not new
 * planes), survive the original, and a restyle of the survivor equals a fresh layout */
static void test_kept_planes(void) {
 static const char base[] = "[style]\nlayout.geometry = canvas\noutline.width = 3px\nshadow.enabled = on\ntext_rules.tags = styled\n";
 static const char text[] = "Ala <font color=\"#40FF40\">ma</font> kota";
 char cfg[512];
 struct ub_st_layout_opts keep;
 struct ub_st_style *s0 = style(base, UB_ST_PROFILE_SDR, 0), *s1, *s2;
 struct ub_st_layout *l0 = 0, *a = 0, *b = 0, *f = 0;
 uint32_t h0, d_paint, d_masks, *mem = malloc((size_t)1920 * 1080 * 4);
 memset(&keep, 0, sizeof keep); keep.size = sizeof keep; keep.flags = UB_ST_LAYOUT_KEEP_PLANES;
 snprintf(cfg, sizeof cfg, "%stext.color = #FFE070\noutline.color = #102040\n", base); s1 = style(cfg, UB_ST_PROFILE_SDR, 0);
 snprintf(cfg, sizeof cfg, "%soutline.width = 4px\n", base); s2 = style(cfg, UB_ST_PROFILE_SDR, 0);
 CHECK(A->text_layout_ex(E, s0, text, &keep, &l0) == 0);
 h0 = stats().heap_used;
 CHECK(A->layout_restyle(E, l0, s1, &a) == 0);
 d_paint = stats().heap_used - h0;
 CHECK(A->layout_restyle(E, l0, s2, &b) == 0);
 d_masks = stats().heap_used - h0 - d_paint;
 if (!(d_paint * 3 < d_masks * 2)) printf("FAIL kept planes not shared: colour restyle %u bytes, outline restyle %u bytes\n", d_paint, d_masks);
 CHECK(d_paint * 3 < d_masks * 2);
 A->layout_free(b); b = 0;
 A->layout_free(l0); l0 = 0;                     /* the original first: the planes live on in a */
 CHECK(A->layout_restyle(E, a, s0, &b) == 0 && A->text_layout_ex(E, s0, text, &keep, &f) == 0);
 if (b && f) {
  struct ub_st_rect rb = draw_l(b, 1920, 1080), rf;
  memcpy(mem, px, (size_t)1920 * 1080 * 4);
  rf = draw_l(f, 1920, 1080);
  CHECK(rb.x == rf.x && rb.w == rf.w && rb.h == rf.h && !memcmp(mem, px, (size_t)1920 * 1080 * 4));
 }
 A->layout_free(a); A->layout_free(b); A->layout_free(f);
 A->style_free(s0); A->style_free(s1); A->style_free(s2);
 free(mem);
}

/* the checksum of one styled frame: the same style, font family and cue as ubsubtext_bench */
static void test_hash(void) {
 static const char typical[] = "[style]\nfont.family = bundled:F015T\noutline.width = 2px\nshadow.enabled = on\n";
 struct ub_st_style *s = style(typical, UB_ST_PROFILE_SDR, 0);
 draw(s, CUE, 0);
 printf("subtext_styled frame fnv1a %08x\n", fnv(1920, 1080));
 A->style_free(s);
}

#ifdef SUBTEXT_SO
#include <time.h>
static double ms_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
/* The styled budget under qemu-arm (the budget counts from the
 * moment of display; the next cue is laid out and composed ahead of time). Binding: the
 * render at display (a copy, flags 0) <= 3 ms on the A53; reported: the preparation
 * (layout + composition) and cold. Factors A53/qemu from probe 7 on the player (film
 * playing, load 14, the same library both ways): render at display 11.6-17.5 (a memory
 * copy: the A53's DDR), preparation 3.8-3.9, cold 2.7-3.5; the largest is used. The hard
 * check is opt-in (UB820_BUDGET_GUARD=1) as for Classic; otherwise a warning. */
static void test_budget(const char *ttf) {
 static const struct { const char *name, *cfg, *text; int32_t size_step; } C[] = {
  {"typical 2 lines, 61 glyphs", "[style]\nfont.family = bundled:F015T\noutline.width = 2px\nshadow.enabled = on\n",
   "Ju\xC5\xBC prawie sko\xC5\x84" "czy\xC5\x82" "am, ciiiii\xE2\x80\xA6\n"
   "Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 g\xC4\x99\xC5\x9Bl\xC4\x85 ja\xC5\xBA\xC5\x84 \xE2\x80\x94 \xE2\x80\x9E\xC4\x84\xC4\x86\xC4\x98\xC5\x81\xC5\x83\xC3\x93\xC5\x9A\xC5\xB9\xC5\xBB\xE2\x80\x9D", 0},
  {"Large, every effect, 4 lines", "[style]\nfont.family = bundled:F015T\noutline.width = 4px\noutline.softness = 1px\n"
   "shadow.enabled = on\nshadow.dx = 4px\nshadow.dy = 4px\nshadow.blur = 8px\nbox.enabled = on\nbox.radius = 8px\ntext_rules.tags = styled\n",
   "Bardzo d\xC5\x82uga pojedyncza linia, kt\xC3\xB3ra sprawdza, czy i gdzie natywny silnik \xC5\x82" "amie tekst, gdy nie mie\xC5\x9B"
   "ci si\xC4\x99 w oknie napis\xC3\xB3w odtwarzacza.", 2}};
 static const double DISPLAY = 18.0, PREPARE = 3.9, COLD = 3.5;
 const char *g = getenv("UB820_BUDGET_GUARD");
 int hard = g && !strcmp(g, "1");
 struct ub_st_engine *keep_e = E;
 uint32_t i, k, id;
 for (i = 0; i < sizeof C / sizeof C[0]; i++) {
  struct ub_st_native_attrs a = NATIVE;
  struct ub_st_surface sf = {sizeof sf, 0, 1920 * 4, 1920, 1080, UB_ST_FORMAT_ARGB32};
  struct ub_st_render_opts plain = {sizeof plain, 0, 0, 0};
  struct ub_st_rect r;
  double cold = 1e9, prep = 1e9, ds[12], disp, d75, t;
  uint32_t m, nd = 0;
  int over;
  sf.pixels = (uint8_t *)px;
  a.size_step = C[i].size_step;
  for (k = 0; k < 6; k++) {
   struct ub_st_engine *e = 0;
   struct ub_st_font_opts o = {sizeof o, UB_ST_BACKEND_FT213, 0, 0, "bundled:F015T"};
   struct ub_st_style *s;
   struct ub_st_layout *l = 0;
   CHECK(A->engine_create(0, 0, &e) == 0 && A->font_add_path(e, ttf, &o, &id) == 0);
   E = e;
   s = style(C[i].cfg, UB_ST_PROFILE_SDR, &a);
   t = ms_now(); CHECK(A->text_layout(E, s, C[i].text, &l) == 0); t = ms_now() - t;
   if (k && t < cold) cold = t;               /* the first run also faults the code in */
   A->layout_free(l);
   if (k + 1 == 6) {
    uint32_t j;
    for (j = 0; j < 12; j++) {
     l = 0;
     t = ms_now(); CHECK(A->text_layout(E, s, C[i].text, &l) == 0); t = ms_now() - t;
     if (t < prep) prep = t;
     m = 0;
     t = ms_now(); CHECK(l && A->frame_render(E, l, &sf, &plain, &r, 1, &m) == 0); t = ms_now() - t;
     CHECK(m == 1 && r.w > 300 && r.h > 50);  /* a real cue was drawn, not a no-op */
     ds[nd++] = t;
     A->layout_free(l);
    }
   }
   A->style_free(s);
   A->engine_destroy(e);
  }
  E = keep_e;
  {   /* the render at display: median and upper quartile of 12 (the quartile is judged) */
   uint32_t a1, b1;
   for (a1 = 1; a1 < nd; a1++) for (b1 = a1; b1 > 0 && ds[b1 - 1] > ds[b1]; b1--) { t = ds[b1]; ds[b1] = ds[b1 - 1]; ds[b1 - 1] = t; }
   disp = nd ? ds[nd / 2] : 1e9; d75 = nd ? ds[(nd * 3) / 4] : 1e9;
  }
  over = d75 * DISPLAY > 3.0;
  printf("styled budget guard: %s: qemu render at display %.3f ms (p75 %.3f), prepare %.2f ms, cold %.2f ms -> A53 about %.2f (p75 %.2f) "
         "/ %.1f / %.1f ms (budget: render at display 3; prepare and cold reported)%s\n", C[i].name, disp, d75, prep, cold, disp * DISPLAY,
         d75 * DISPLAY, prep * PREPARE, cold * COLD,
         over ? (hard ? " OVER" : " WARNING: over the predicted budget (set UB820_BUDGET_GUARD=1 to fail)") : "");
  if (hard) CHECK(!over);
 }
}
#endif

int main(int argc, char **argv) {
 struct ub_st_host host = {sizeof host, log_line, 0, 0, resolve};
 struct ub_st_limits lim;
 struct ub_st_font_opts o = {sizeof o, UB_ST_BACKEND_FT213, 0, 0, "rom:F015T"};
 uint32_t id;
 if (argc < 3) { printf("usage: subtext_styled_test <ttf> <otf> [so fwlib]\n"); return 2; }
#ifdef SUBTEXT_SO
 {
  void *so, *sym;
  const struct ub_subtext_api *(*get)(uint32_t);
  if (argc < 5 || !dlopen(argv[4], RTLD_NOW | RTLD_GLOBAL) || !(so = dlopen(argv[3], RTLD_NOW | RTLD_LOCAL)) || !(sym = dlsym(so, "ub_subtext_get_api"))) {
   printf("subtext_styled_test FAILED: %s\n", dlerror()); return 1;
  }
  memcpy(&get, &sym, sizeof get);
  A = get(UB_SUBTEXT_ABI);
 }
#else
 A = ub_subtext_get_api(UB_SUBTEXT_ABI);
#endif
 if (!A || A->size < sizeof *A) { printf("subtext_styled_test FAILED: no ABI 1.1 table\n"); return 1; }
 memset(&lim, 0, sizeof lim);
 lim.size = sizeof lim; lim.heap_bytes = 64u << 20; lim.freetype_bytes = 4u << 20; lim.glyph_cache_bytes = 4u << 20;
 CHECK(A->engine_create(&host, &lim, &E) == 0 && E);
 CHECK(A->font_add_path(E, argv[1], &o, &id) == 0);
 o.family = "bundled:F015T";
 CHECK(A->font_add_path(E, argv[1], &o, &id) == 0);
 px = malloc((size_t)3840 * 2160 * 4);
 if (!E || !px) return 1;
 test_alpha();
 test_place();
 test_wrap();
 test_effects();
 test_restyle(0);
 {
  struct ub_st_layout_opts keep;
  memset(&keep, 0, sizeof keep); keep.size = sizeof keep; keep.flags = UB_ST_LAYOUT_KEEP_PLANES;
  test_restyle(&keep);
 }
 test_opts();
 test_profiles();
 test_native();
 test_subs();
 test_hostile(argv[1]);
 test_misc();
 test_cp6(argv[1], argv[2]);
 test_cp6b(argv[1]);
 test_kept_planes();
 test_hash();
#ifdef SUBTEXT_SO
 test_budget(argv[1]);
#endif
 {
  struct ub_st_stats st = stats();
  CHECK(st.styled_layouts > 100);
  printf("subtext_styled: %u styled layouts, %u Classic fail-safes, heap peak %u, cache %u\n", st.styled_layouts, st.styled_fallbacks, st.heap_peak, st.cache_used);
 }
 A->engine_destroy(E);
 free(px);
 if (fails) { printf("subtext_styled_test FAILED (%d)\n", fails); return 1; }
 printf("subtext_styled_test passed\n");
 return 0;
}
