/* Classic: the native ESL text look, pixel for pixel. */
#include "st_internal.h"
#include <string.h>

int st_surface_check(const struct ub_st_surface *s) {
 if (!s || s->size < sizeof *s || !s->pixels || s->format != UB_ST_FORMAT_ARGB32) return UB_ST_EINVAL;
 if (((uintptr_t)s->pixels & 3u) || (s->stride & 3)) return UB_ST_EALIGN;
 if (s->width <= 0 || s->height <= 0 || s->width > 4096 || s->height > 4096) return UB_ST_EINVAL;
 /* stride * height must fit a 32-bit size_t with room: at most 64 MiB (a 4096 x 4096 x 4 surface) */
 if ((int64_t)s->stride < (int64_t)s->width * 4 || (uint64_t)s->stride * (uint64_t)s->height > (64u << 20)) return UB_ST_EINVAL;
 return 0;
}

/* esl_tst_conv_fontsizeESL2Val (apl_meda_bdplay 0x210b8): Normal 52, Small 46, Large 72.
 * libtiwin TiSetFontSize scales it in float32 and truncates (vcvt.s32.f32), so the same
 * arithmetic is used here: 52 * 1.22f -> 63, 72 * 1.22f -> 87, 46 * 1.22f -> 56. */
int st_classic_ppem(int32_t size_step, int32_t font_percent, uint32_t *ppem) {
 static const uint32_t base[3] = {52, 46, 72};
 float scale;
 if (size_step < 0 || size_step > 2) size_step = 0;   /* native: unknown type -> Normal */
 if (font_percent < 10 || font_percent > 400) return UB_ST_EINVAL;
 scale = (float)font_percent / 100.0f;
 *ppem = (uint32_t)((float)base[size_step] * scale);
 return 0;
}

/* Where native puts the 1498x408 window on the 1920x1080 screen (apl_meda_bdplay 1.82):
 * - esl_tst_PreDisplay creates it at (194, 644) (0x1e254, XCreateSimpleWindow);
 * - esl_tst_set_disp_info stores disp_window_xpos = (1920 - 1498) / 2 = 211 in the layout
 *   table 0x45974 word 2 (0x20c70, 0x2093c);
 * - esl_tst_UpdateDisplayText, when attrs[0] is 0 or 2, moves it to (xpos, 644 + 9 * attrs[2])
 *   and stores that y in word 3 (0x1f690..0x1f75c);
 * - 0x1894c stores attrs[2] = -(OPTIONS position), so a menu value of -15 moves the
 *   window 135 px down (on the player: attrs [0,0,15,0,0], layout table x 211, y 779).
 * The menu value lives in a signed byte (play_dat byte 0), so it is clamped to -128..127:
 * every value the player can hold gives the native position, and the product cannot
 * overflow. attrs[0] (the "id") is 0 on every stock path; for other values the window is
 * never moved and stays where it was created. */
void st_classic_window(const struct st_classic_attrs *a, int32_t *x, int32_t *y) {
 int32_t pos = a->position < -128 ? -128 : a->position > 127 ? 127 : a->position;
 if (a->mode == 0 || a->mode == 2) { *x = (1920 - ST_CLASSIC_WINDOW_W) / 2; *y = 644 - 9 * pos; }
 else { *x = 194; *y = 644; }
}


/* centring of a line: floor((window - advance) / 2), as native (spec G1) */
static int32_t line_x0(int32_t width) {
 return ST_CLASSIC_WINDOW_W - width >= 0 ? (ST_CLASSIC_WINDOW_W - width) / 2 : -((width - ST_CLASSIC_WINDOW_W + 1) / 2);
}

/* One call of the native wrap, esl_tst_conv_string (apl_meda_bdplay 0x1f1f0): copy
 * characters while the advance sum of the line so far, the current character included,
 * stays within the 1498 px window; remember the last space that fitted (one at the start
 * of the line counts too). On overflow:
 * - at a space: the line ends before it and the space is consumed;
 * - after a remembered space: the line ends at that space, which is consumed;
 * - with no space yet (a long word, CJK, a URL): the line ends before the overflowing
 *   character, which starts the next line.
 * A line break ends the line and is consumed. Native would loop on a first character
 * wider than the whole window; here that character is taken alone so the layout always
 * advances (no font reaches 1498 px per glyph at the native sizes). A line also ends
 * before its ST_CLASSIC_LINE_GLYPHS-th character (only zero-width marks get there). */
/* Compatibility equivalents, tried only when no font of the chain has the code point
 * (on a TV, U+30FB in "東京・大阪" was a box; neither F015T nor the ROM's
 * ZYXiHei GB18030 has it, both have U+00B7). Short on purpose: forms that read the same,
 * nothing that changes meaning. */
static const uint16_t ST_COMPAT[][2] = {
 {0x30FB, 0x00B7},   /* KATAKANA MIDDLE DOT -> MIDDLE DOT */
 {0xFF65, 0x30FB},   /* HALFWIDTH KATAKANA MIDDLE DOT -> its fullwidth form (then MIDDLE DOT) */
 {0x2027, 0x00B7},   /* HYPHENATION POINT -> MIDDLE DOT */
 {0x3000, 0x0020},   /* IDEOGRAPHIC SPACE -> SPACE */
 {0x301C, 0xFF5E},   /* WAVE DASH -> FULLWIDTH TILDE (then TILDE) */
 {0xFF61, 0x3002},   /* HALFWIDTH IDEOGRAPHIC FULL STOP -> IDEOGRAPHIC FULL STOP */
 {0xFF62, 0x300C},   /* HALFWIDTH LEFT CORNER BRACKET -> LEFT CORNER BRACKET */
 {0xFF63, 0x300D},   /* HALFWIDTH RIGHT CORNER BRACKET -> RIGHT CORNER BRACKET */
 {0xFF64, 0x3001},   /* HALFWIDTH IDEOGRAPHIC COMMA -> IDEOGRAPHIC COMMA */
 {0x3002, 0x002E},   /* IDEOGRAPHIC FULL STOP -> FULL STOP */
 {0x3001, 0x002C},   /* IDEOGRAPHIC COMMA -> COMMA */
};
uint32_t st_compat_sub(uint32_t cp) {
 uint32_t k;
 if (cp >= 0xFF01 && cp <= 0xFF5E) return cp - 0xFEE0;   /* FULLWIDTH ! .. ~ -> ASCII */
 for (k = 0; k < sizeof ST_COMPAT / sizeof ST_COMPAT[0]; k++) if (ST_COMPAT[k][0] == cp) return ST_COMPAT[k][1];
 return 0;
}
static const struct st_font *chain_has(const struct st_fchain *c, uint32_t cp) {
 uint32_t k;
 for (k = 0; k < c->n; k++) if (c->f[k]->ops->has_glyph(c->f[k]->face, cp)) return c->f[k];
 return 0;
}
const struct st_font *st_fchain_pick(const struct st_fchain *c, uint32_t *cp) {
 const struct st_font *f;
 uint32_t k, alt = *cp;
 if (c->f[0]->ops->has_glyph(c->f[0]->face, *cp)) return c->f[0];
 if (c->n > 1 && (f = chain_has(c, *cp))) return f;
 for (k = 0; k < 3 && (alt = st_compat_sub(alt)); k++)
  if ((f = chain_has(c, alt))) { *cp = alt; return f; }
 return c->f[0];                                          /* nothing has it: Classic's .notdef, as native */
}
static int fchain_ok(const struct st_fchain *c) {
 uint32_t k;
 if (!c || !c->n || c->n > ST_CLASSIC_FONTS) return 0;
 for (k = 0; k < c->n; k++) if (!c->f[k] || !c->f[k]->ops) return 0;
 return 1;
}
static int wrap_line(struct st_gcache *c, const struct st_fchain *fonts, uint32_t ppem, const uint8_t *t, uint32_t n,
                     uint32_t *pos, struct st_classic_line *l) {
 uint32_t p = *pos, keep = 0, sp_keep = 0, sp_at = 0, count = 0;
 int32_t width = 0, sp_width = 0;
 int have_sp = 0, rc;
 while (p < n && t[p] != '\n') {
  uint32_t next = p, cp = st_utf8_next(t, n, &next);
  const struct st_glyph *g;
  if (next <= p || count++ == ST_CLASSIC_LINE_GLYPHS - 1) break;   /* next <= p: never with decoded UTF-8 */
  {
   const struct st_font *gf = st_fchain_pick(fonts, &cp);   /* cp may become its equivalent */
   if ((rc = st_gcache_get(c, gf, cp, ppem, ST_GLYPH_HINT_NATIVE, &g))) return rc;
  }
  if (width + g->advance > ST_CLASSIC_WRAP_W) {
   if (have_sp && t[p] != ' ') { keep = sp_keep; width = sp_width; p = sp_at; }
   else if (!keep && t[p] != ' ') { keep = next - p; width += g->advance; p = next; }   /* progress */
   break;
  }
  if (t[p] == ' ') { have_sp = 1; sp_keep = keep; sp_width = width; sp_at = p; }
  keep += next - p; width += g->advance; p = next;
 }
 l->utf8 = t + *pos; l->bytes = keep; l->width = width; l->baseline = 0;
 if (p < n && (t[p] == '\n' || t[p] == ' ')) p++;
 *pos = p;
 return 0;
}

static void rect_union(struct ub_st_rect *r, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {   /* inclusive */
 if (x1 < x0 || y1 < y0) return;
 if (!r->w) { r->x = x0; r->y = y0; r->w = x1 - x0 + 1; r->h = y1 - y0 + 1; return; }
 if (x0 < r->x) { r->w += r->x - x0; r->x = x0; }
 if (y0 < r->y) { r->h += r->y - y0; r->y = y0; }
 if (x1 >= r->x + r->w) r->w = x1 - r->x + 1;
 if (y1 >= r->y + r->h) r->h = y1 - r->y + 1;
}

/* Slot baselines inside the window, measured bit-exact on device captures (Normal, Small,
 * Large at font_percent 122) and equal to the player's own table 0x45974 + 1 (0x207ec /
 * 0x20d1c compute it independently of font_percent). */
int32_t st_classic_baseline(int32_t size_step, int bottom_align, uint32_t k, uint32_t n) {
 static const int32_t slot_y[3][4] = {{119, 187, 255, 323}, {126, 187, 247, 307}, {92, 187, 281, 375}};
 const int32_t *sy = slot_y[size_step >= 0 && size_step <= 2 ? size_step : 0];
 int32_t slot;
 if (n == 1) slot = 1;
 else if (n == 2) slot = (int32_t)k + (bottom_align ? 0 : 1);
 else slot = (int32_t)k - (n > 4 ? (int32_t)n - 4 : 0);
 return slot >= 0 ? sy[slot] : sy[0] + slot * (sy[3] - sy[0]) / 3;
}

int st_classic_layout(struct st_heap *h, struct st_gcache *c, const struct st_fchain *fonts, const uint8_t *cue, uint32_t n,
                      const struct st_classic_attrs *a, struct st_classic_frame *f) {
 uint32_t k;
 int rc = 0;
 if (!f) return UB_ST_EINVAL;
 memset(f, 0, sizeof *f);                /* a given frame is empty on every failure */
 if (!h || !c || !fchain_ok(fonts) || !a || (n && !cue)) return UB_ST_EINVAL;
 /* the face size comes from the attributes here, never from the caller */
 if ((rc = st_classic_ppem(a->size_step, a->font_percent, &f->ppem))) { memset(f, 0, sizeof *f); return rc; }
 if ((rc = st_tags_parse(h, cue, n, &f->rich))) { memset(f, 0, sizeof *f); return rc; }
 st_gcache_begin(c);
 /* lines exactly as the native line loop (0x1f8a0..0x1f982): one wrap call per line
  * while text is left; a single trailing line break ends the text, an empty cue has no
  * line, "a\n\nb" keeps its empty middle line (it takes a slot, nothing is drawn) */
 {
  uint32_t p = 0;
  while (p < f->rich.bytes && f->n < ST_CLASSIC_MAX_LINES) {
   if ((rc = wrap_line(c, fonts, f->ppem, f->rich.text, f->rich.bytes, &p, &f->line[f->n]))) goto fail;
   f->n++;
  }
  f->cut = p < f->rich.bytes;
 }
 /* slots and baselines (window coordinates) */
 for (k = 0; k < f->n; k++) f->line[k].baseline = st_classic_baseline(a->size_step, a->bottom_align, k, f->n);
 /* the box of every pixel the draw will write: visible coverage of each glyph, grown by
  * the one-pixel outline passes (all glyphs were just cached, so this costs lookups only) */
 for (k = 0; k < f->n; k++) {
  const struct st_classic_line *l = &f->line[k];
  uint32_t p = 0, cp;
  int32_t pen = line_x0(l->width);
  while (p < l->bytes && (cp = st_utf8_next(l->utf8, l->bytes, &p)) != 0) {
   const struct st_glyph *g;
   const struct st_font *gf = st_fchain_pick(fonts, &cp);
   if ((rc = st_gcache_get(c, gf, cp, f->ppem, ST_GLYPH_HINT_NATIVE, &g))) goto fail;
   if (g->ink_x1 >= g->ink_x0) {
    int32_t gx = pen + g->left, gy = l->baseline - g->top;
    rect_union(&f->bbox, gx + g->ink_x0 - 1, gy + g->ink_y0 - 1, gx + g->ink_x1 + 1, gy + g->ink_y1 + 1);
   }
   pen += g->advance;
  }
 }
 st_classic_window(a, &f->win_x, &f->win_y);
 return 0;
fail:
 st_classic_frame_release(h, f);
 return rc;
}

void st_classic_frame_release(struct st_heap *h, struct st_classic_frame *f) {
 if (!f) return;
 st_rich_release(h, &f->rich);
 memset(f, 0, sizeof *f);
}

/* Drawing, row by row (budget of checkpoint 3: the device spent 4 ms on a cached Large
 * cue, mostly in passes over a region larger than the A53's cache). Native writes, for
 * each line in turn, the outline of every glyph (its four passes), then the centre of
 * every glyph. A pixel's final value depends only on the order of the writes that touch
 * it, so the same order applied one destination row at a time gives the same pixels:
 * for each row, clear it (when asked), then for each line covering it, the ring spans of
 * its glyphs, then their centre spans. Each row is then cleared and composed while it
 * is in the L1 cache, and only covered pixels are visited. */
struct dglyph { const struct st_glyph *g; int32_t x, y; };   /* bitmap origin in dst */
struct dline { uint32_t first, count; int32_t y0, y1; };     /* rows touched (ring), inclusive */

/* A row of the surface as 32-bit pixels: st_surface_check guarantees 4-byte alignment of
 * pixels and stride, and the library only ever writes whole pixels. */
static uint32_t *row32(const struct ub_st_surface *d, int32_t y) {
 return (uint32_t *)(void *)(d->pixels + (size_t)y * (size_t)d->stride);
}
static void span_fill(uint32_t *row, int32_t width, int32_t x, int32_t n, uint32_t v) {
 int32_t a = x < 0 ? 0 : x, b = x + n > width ? width : x + n;
 for (; a < b; a++) row[a] = v;
}
static void span_map(uint32_t *row, int32_t width, int32_t x, int32_t n, const uint8_t *cov, const uint32_t lut[16]) {
 int32_t a = x < 0 ? 0 : x, b = x + n > width ? width : x + n;
 for (; a < b; a++) row[a] = lut[cov[a - x] >> 4];   /* a >= x; cov >= 16 inside a span */
}

int st_classic_draw(struct st_gcache *c, const struct st_fchain *fonts, uint32_t ppem, const struct st_classic_line *lines,
                    uint32_t n, const struct st_classic_paint *paint, int32_t ox, int32_t oy, struct ub_st_surface *dst,
                    const struct ub_st_rect *clear, struct ub_st_rect *bbox) {
 struct dline L[ST_CLASSIC_MAX_LINES];
 struct dglyph *dg;
 uint32_t fill[16], li, k, total = 0, used = 0, outline;
 int32_t y0 = INT32_MAX, y1 = INT32_MIN, cx0 = 0, cx1 = 0, cy0 = 0, cy1 = -1, y;
 struct ub_st_rect local;
 int rc = st_surface_check(dst);
 if (!bbox) bbox = &local;              /* the caller may not want the box */
 memset(bbox, 0, sizeof *bbox);
 if (rc) return rc;
 if (!c || !fchain_ok(fonts) || !paint || n > ST_CLASSIC_MAX_LINES || (n && !lines) || ppem < 4 || ppem > 512) return UB_ST_EINVAL;
 if (ox < -(1 << 20) || ox > (1 << 20) || oy < -(1 << 20) || oy > (1 << 20)) return UB_ST_EINVAL;
 for (li = 0; li < n; li++) {   /* glyphs <= bytes, and a line stops at ST_CLASSIC_LINE_GLYPHS */
  if (lines[li].bytes && !lines[li].utf8) return UB_ST_EINVAL;
  total += lines[li].bytes < ST_CLASSIC_LINE_GLYPHS ? lines[li].bytes : ST_CLASSIC_LINE_GLYPHS;
 }
 /* the 16 written colours: outline solid, centre floor(channel * k / 15) per channel */
 for (k = 0; k < 16; k++) {
  uint32_t r = (paint->fill >> 16 & 0xFF) * k / 15u, g = (paint->fill >> 8 & 0xFF) * k / 15u, b = (paint->fill & 0xFF) * k / 15u;
  fill[k] = 0xFF000000u | r << 16 | g << 8 | b;
 }
 outline = 0xFF000000u | (paint->outline & 0xFFFFFFu);
 if (!(dg = st_gcache_scratch(c, (size_t)(total ? total : 1) * sizeof *dg))) return UB_ST_ENOMEM;   /* <= one glyph per byte */
 st_gcache_begin(c);
 /* place every glyph once (pinned until the next begin) and find the rows each line touches */
 for (li = 0; li < n; li++) {
  uint32_t pos = 0, cp, first = used, i;
  int32_t adv = 0, x0;
  L[li].first = used; L[li].y0 = INT32_MAX; L[li].y1 = INT32_MIN;
  while (pos < lines[li].bytes && (cp = st_utf8_next(lines[li].utf8, lines[li].bytes, &pos)) != 0) {
   if (used - first == ST_CLASSIC_LINE_GLYPHS) return UB_ST_ELIMIT;
   const struct st_font *gf = st_fchain_pick(fonts, &cp);
   if ((rc = st_gcache_get(c, gf, cp, ppem, ST_GLYPH_HINT_NATIVE, &dg[used].g))) return rc;
   dg[used].x = adv;                       /* the pen for now */
   adv += dg[used].g->advance;
   used++;
  }
  x0 = line_x0(adv);                       /* centring: floor((window - advance) / 2) */
  for (i = first; i < used; i++) {
   const struct st_glyph *g = dg[i].g;
   dg[i].x = ox + x0 + dg[i].x + g->left;
   dg[i].y = oy + lines[li].baseline - g->top;
   if (!g->cidx) continue;
   if (dg[i].y - 1 < L[li].y0) L[li].y0 = dg[i].y - 1;
   if (dg[i].y + g->rows > L[li].y1) L[li].y1 = dg[i].y + g->rows;
   {  /* the box of what this glyph writes, clipped: its visible pixels grown by the outline */
    int32_t bx0 = dg[i].x + g->ink_x0 - 1, by0 = dg[i].y + g->ink_y0 - 1, bx1 = dg[i].x + g->ink_x1 + 1, by1 = dg[i].y + g->ink_y1 + 1;
    if (bx0 < 0) bx0 = 0;
    if (by0 < 0) by0 = 0;
    if (bx1 >= dst->width) bx1 = dst->width - 1;
    if (by1 >= dst->height) by1 = dst->height - 1;
    rect_union(bbox, bx0, by0, bx1, by1);
   }
  }
  L[li].count = used - L[li].first;
  if (L[li].y0 < y0) y0 = L[li].y0;
  if (L[li].y1 > y1) y1 = L[li].y1;
 }
 if (clear && clear->w > 0 && clear->h > 0) {   /* the part of the clear rectangle inside dst, in 64 bits */
  int64_t xa = clear->x, xb = (int64_t)clear->x + clear->w, ya = clear->y, yb = (int64_t)clear->y + clear->h;
  if (xa < 0) xa = 0;
  if (ya < 0) ya = 0;
  if (xb > dst->width) xb = dst->width;
  if (yb > dst->height) yb = dst->height;
  if (xa < xb && ya < yb) { cx0 = (int32_t)xa; cx1 = (int32_t)xb; cy0 = (int32_t)ya; cy1 = (int32_t)yb - 1; }
  if (cy0 <= cy1) {   /* cleared pixels are written pixels: they belong to the box */
   if (cy0 < y0) y0 = cy0;
   if (cy1 > y1) y1 = cy1;
   rect_union(bbox, cx0, cy0, cx1 - 1, cy1);
  }
 }
 if (y0 < 0) y0 = 0;
 if (y1 >= dst->height) y1 = dst->height - 1;
 for (y = y0; y <= y1; y++) {
  uint32_t *row = row32(dst, y);
  if (y >= cy0 && y <= cy1) memset(row + cx0, 0, (size_t)(cx1 - cx0) * 4u);
  for (li = 0; li < n; li++) {
   uint32_t i, e = L[li].first + L[li].count;
   if (y < L[li].y0 || y > L[li].y1) continue;
   for (i = L[li].first; i < e; i++) {     /* the four outline passes of the line */
    const struct st_glyph *g = dg[i].g;
    int32_t r = y - (dg[i].y - 1);
    uint32_t s;
    if (!g->cidx || r < 0 || r >= g->rows + 2) continue;
    for (s = g->ridx[r]; s < g->ridx[r + 1]; s++) span_fill(row, dst->width, dg[i].x - 1 + g->rspan[2 * s], g->rspan[2 * s + 1], outline);
   }
   for (i = L[li].first; i < e; i++) {     /* then its centre pass */
    const struct st_glyph *g = dg[i].g;
    int32_t r = y - dg[i].y;
    uint32_t s;
    if (!g->cidx || r < 0 || r >= g->rows) continue;
    for (s = g->cidx[r]; s < g->cidx[r + 1]; s++) {
     int32_t sx = g->cspan[2 * s];
     span_map(row, dst->width, dg[i].x + sx, g->cspan[2 * s + 1], g->bits + (size_t)r * (size_t)g->width + (size_t)sx, fill);
    }
   }
  }
 }
 return 0;
}
