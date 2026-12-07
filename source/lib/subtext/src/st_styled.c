/* Styled rendering: layout on a canvas, glyph and outline masks from
 * the glyph cache, composition in premultiplied ARGB, kept and output in straight alpha.
 *
 * Layout: each cue's tags -> items (code point, font, flags, colour, 26.6 advance,
 * kerning, letter spacing) -> lines (greedy or balanced wrap at the block width, hard
 * break of words longer than a line, max_lines per cue) -> block placed by anchor and
 * margins in the picture, lines aligned inside it; or, with the native geometry, in the
 * player's window on the Classic slots. A character the style's font lacks comes from the
 * next font of the list that has it; when none has it the layout fails (EBACKEND) and the
 * caller shows Classic. Composition, once per layout (kept for later renders): box ->
 * shadow -> outline -> fill, each "over" the one before, one pass per row over coverage
 * planes; the outline is the max of the glyphs' cached outline masks (exact: dilation
 * commutes with max), the shadow the blurred, offset alpha of the text.
 *
 * Glyph cache epochs belong to the caller: one st_gcache_begin per public call, so every
 * glyph of a layout stays pinned from its layout to its composition. */
#include "st_internal.h"
#include <string.h>

/* a placed glyph: pen (26.6) and baseline in the canvas; font: index in the layout's font
 * list; rgb: the span's own colour (ST_SG_OWN set) or 0 (the style's fill), so a paint
 * change needs no new layout */
struct st_sglyph { uint32_t cp, font, flags, rgb; int32_t x26, y; };
#define ST_SG_OWN 0x01000000u
struct st_sline { uint32_t first, count; int32_t width26, x, baseline; };
/* The coverage planes of a composition, over the region: F the default-colour fill, G the
 * own-colour fill (tags), O the outline, S the shadow (moved, blurred, at 1/scale). They
 * depend on the glyphs and on the keys in `key` only, not on colours, so a layout made
 * with UB_ST_LAYOUT_KEEP_PLANES keeps them and a colour change recomposes from them.
 * Shared (refs) between a layout and its restyles; never changed once made. */
struct st_planes {
 uint32_t refs;
 struct ub_st_rect region;
 uint32_t key[10];
 int32_t sw, sh, scale;
 uint8_t *F, *G, *O, *S;
};
struct st_styled {
 struct st_heap *heap;
 struct st_planes *pl;                  /* kept planes (UB_ST_LAYOUT_KEEP_PLANES), or NULL */
 struct st_styled_params p;
 const struct st_font *font[ST_STYLED_FONTS];   /* [0]: the style's; kept alive by the caller */
 uint32_t nfonts;
 struct st_sglyph *g;
 uint32_t ng, nl;
 struct st_sline line[ST_CLASSIC_MAX_LINES];
 struct ub_st_rect block, region;       /* canvas pixels; region covers every layer */
 uint32_t *px;                          /* the composed region, straight ARGB; NULL until composed */
};

static int32_t mul_div(int32_t a, int32_t b, int32_t c) { return c ? (int32_t)(((int64_t)a * b + (c > 0 ? c / 2 : 0)) / c) : 0; }
static void runion(struct ub_st_rect *r, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {   /* x1, y1 exclusive */
 if (x1 <= x0 || y1 <= y0) return;
 if (!r->w) { r->x = x0; r->y = y0; r->w = x1 - x0; r->h = y1 - y0; return; }
 if (x0 < r->x) { r->w += r->x - x0; r->x = x0; }
 if (y0 < r->y) { r->h += r->y - y0; r->y = y0; }
 if (x1 > r->x + r->w) r->w = x1 - r->x;
 if (y1 > r->y + r->h) r->h = y1 - r->y;
}
static int has_outline(const struct st_styled_params *p) { return (p->outline_r8 || p->soft_r8) && (p->outline >> 24); }

/* ------------------------------------------------------------- characters */
/* blanks a line may break at (no-break spaces are not among them) */
int st_styled_is_blank(uint32_t cp) {
 return cp == ' ' || cp == '\t' || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A && cp != 0x2007) || cp == 0x205F || cp == 0x3000;
}
/* Which font of the list draws cp: its index, with *cp possibly replaced; -1: draw nothing
 * (controls, zero-width and format characters). A blank the fonts lack (a tab, an
 * ideographic space) is drawn as a space, another character as its well-known equivalent
 * when a font has that (st_compat_sub); one no font has, and no equivalent, as the first
 * font's box (its.notdef) inside the look: the cue keeps its style. */
int st_styled_pick(const struct st_font *const *fonts, uint32_t nfonts, uint32_t *cp) {
 uint32_t c = *cp, k;
 if ((c < 0x20 && c != '\t') || (c >= 0x7F && c < 0xA0) || c == 0xAD || (c >= 0x200B && c <= 0x200F) || (c >= 0x2028 && c <= 0x202E) ||
     (c >= 0x2060 && c <= 0x206F) || c == 0xFEFF || (c >= 0xFE00 && c <= 0xFE0F))
  return -1;
 for (k = 0; k < nfonts; k++) if (fonts[k]->ops->has_glyph(fonts[k]->face, c)) return (int)k;
 if (st_styled_is_blank(c) || c == 0xA0 || c == 0x2007 || c == 0x202F) {
  for (k = 0; k < nfonts; k++) if (fonts[k]->ops->has_glyph(fonts[k]->face, ' ')) { *cp = ' '; return (int)k; }
 }
 {  /* a well-known equivalent some font has (st_compat_sub) */
  uint32_t alt = c, step;
  for (step = 0; step < 3 && (alt = st_compat_sub(alt)); step++)
   for (k = 0; k < nfonts; k++) if (fonts[k]->ops->has_glyph(fonts[k]->face, alt)) { *cp = alt; return (int)k; }
 }
 return 0;                                   /* the box, in the look */
}

/* ------------------------------------------------------------------ layout */
struct item { uint32_t cp, font, flags, rgb; int32_t adv26, kern26; uint8_t space, brk; };

/* A glyph of a layout. Inside one cache epoch it is the entry the layout used; across
 * epochs (a restyle) rendering it again gives the same result, or fails (ENOMEM, the
 * caller's to handle: never a silently missing letter). Only a derived outline mask the
 * cache cannot hold (ELIMIT) or the font cannot give (EBACKEND) is left out (empty) rather
 * than failing the cue. */
static int glyph(struct st_gcache *c, const struct st_styled *s, const struct st_sglyph *sg, uint32_t flags, const struct st_glyph **g) {
 int rc = st_gcache_get(c, s->font[sg->font], sg->cp, s->p.ppem, flags, g);
 if ((rc == UB_ST_EBACKEND || rc == UB_ST_ELIMIT) && flags >> ST_GLYPH_OUTLINE_SHIFT) {
  static const struct st_glyph none;
  *g = &none;
  return 0;
 }
 return rc;
}

/* Lines of items[0..n) for the block width w26 (26.6); returns how many there are, stores
 * at most cap. A line ends at a line break (consumed), at a blank that does not fit or the
 * last blank before the width is exceeded (the blanks there are consumed), or before the
 * first character that does not fit when the line has no blank (a word longer than the
 * line is cut). Trailing blanks and the letter spacing after the last glyph (trail) take
 * no width. */
static uint32_t wrap(const struct item *it, uint32_t n, int32_t w26, int32_t trail, struct st_sline *ln, uint32_t cap) {
 uint32_t i = 0, k = 0;
 while (i < n) {
  uint32_t start = i, end, last_sp = 0, j;
  int32_t width = 0, sum = 0;
  int have_sp = 0;
  for (;;) {
   int32_t add;
   if (i >= n || it[i].brk) { end = i; if (i < n) i++; break; }
   add = it[i].adv26 + (i > start ? it[i].kern26 : 0);
   if (width + add - trail > w26 && i > start) {
    if (it[i].space) end = i;
    else if (have_sp) { end = last_sp; i = last_sp + 1; }
    else end = i;
    while (i < n && it[i].space) i++;
    break;
   }
   if (it[i].space && i > start) { have_sp = 1; last_sp = i; }
   width += add; i++;
  }
  while (end > start && it[end - 1].space) end--;
  if (k < cap) {
   for (j = start; j < end; j++) sum += it[j].adv26 + (j > start ? it[j].kern26 : 0);
   ln[k].first = start; ln[k].count = end - start; ln[k].width26 = end > start ? sum - trail : 0; ln[k].x = 0; ln[k].baseline = 0;
  }
  k++;
 }
 return k;
}

static uint32_t scale_rgb(uint32_t rgb, uint32_t level) {   /* each channel times level / 255 */
 uint32_t r = ((rgb >> 16 & 255) * level + 127) / 255, g = ((rgb >> 8 & 255) * level + 127) / 255, b = ((rgb & 255) * level + 127) / 255;
 return r << 16 | g << 8 | b;
}
static uint32_t fill_of(const struct st_styled_params *p, const struct st_sglyph *g) {   /* straight ARGB of a glyph */
 return g->rgb & ST_SG_OWN ? (p->fill & 0xFF000000u) | scale_rgb(g->rgb & 0xFFFFFFu, p->level) : p->fill;
}

/* the items of one cue (tags already parsed) appended at it[*ni] */
static int cue_items(struct st_gcache *c, const struct st_font *const *fonts, uint32_t nfonts, const struct st_rich *rich,
                     const struct st_styled_params *p, struct item *it, uint32_t *ni) {
 uint32_t pos = 0, sp = 0, first = *ni;
 while (pos < rich->bytes) {
  uint32_t at = pos, cp = st_utf8_next(rich->text, rich->bytes, &pos), fl = p->gflags, rgb = 0, orig = cp;
  const struct st_glyph *g;
  struct item *t = &it[*ni];
  int fi, rc;
  if (!cp) break;
  while (sp + 1 < rich->spans && at >= rich->span[sp].start + rich->span[sp].bytes) sp++;
  if (p->tags_styled && rich->spans) {
   const struct st_span *spn = &rich->span[sp];
   if (spn->flags & ST_SPAN_BOLD) fl |= ST_GLYPH_BOLD;
   if (spn->flags & ST_SPAN_ITALIC) fl |= ST_GLYPH_OBLIQUE;
   if (spn->flags & ST_SPAN_COLOR) rgb = ST_SG_OWN | (spn->rgb & 0xFFFFFFu);
  }
  memset(t, 0, sizeof *t);
  if (cp == '\n') { t->brk = 1; (*ni)++; continue; }
  if ((fi = st_styled_pick(fonts, nfonts, &cp)) < 0) continue;
  t->cp = cp; t->font = (uint32_t)fi; t->flags = fl; t->rgb = rgb;
  if ((rc = st_gcache_get(c, fonts[fi], cp, p->ppem, fl, &g))) return rc;
  t->adv26 = (g->advance26_6 ? g->advance26_6 : g->advance * 64) + p->letter26;
  t->space = (uint8_t)st_styled_is_blank(orig);
  if (*ni > first && !it[*ni - 1].brk && it[*ni - 1].font == t->font && fonts[fi]->ops->kern)
   t->kern26 = fonts[fi]->ops->kern(fonts[fi]->face, it[*ni - 1].cp, cp, p->ppem);
  (*ni)++;
 }
 return 0;
}

/* The lines of one cue's items: wrapped at w26 (balanced: the narrowest width giving as
 * many lines), at most cap, trailing empty lines dropped; returns how many are stored. */
static uint32_t cue_lines(const struct item *it, uint32_t n, int32_t w26, const struct st_styled_params *p, uint32_t cap,
                          struct st_sline *ln) {
 uint32_t nl = wrap(it, n, w26, p->letter26, ln, cap);
 if (p->wrap == 1 && nl > 1) {
  int32_t lo = w26 / (int32_t)nl, hi = w26;
  while (hi - lo > 64) {
   int32_t mid = lo + (hi - lo) / 2;
   if (wrap(it, n, mid, p->letter26, ln, 0) <= nl) hi = mid; else lo = mid;
  }
  nl = wrap(it, n, hi, p->letter26, ln, cap);
 }
 if (nl > cap) nl = cap;
 while (nl && !ln[nl - 1].count) nl--;
 return nl;
}

int st_styled_layout(struct st_heap *h, struct st_gcache *c, const struct st_font *const *fonts, uint32_t nfonts,
                     const struct st_styled_cues *cues, const struct st_styled_params *p, struct st_styled **out) {
 struct st_rich rich[ST_STYLED_CUES];
 struct st_sline all[ST_STYLED_CUES * ST_CLASSIC_MAX_LINES];
 struct st_styled *s = 0;
 struct item *it = 0;
 uint32_t ni = 0, k, nl = 0, nall = 0, nr = 0, order[ST_STYLED_CUES], items = 0, cap;
 int32_t asc = 0, desc = 0, lh = 0, w26, block_w26 = 0, block_h, bx, by, anchor;
 int rc = 0, up;
 if (out) *out = 0;
 if (!h || !c || !fonts || !nfonts || nfonts > ST_STYLED_FONTS || !cues || cues->n > ST_STYLED_CUES || !p || !out || p->ppem < 4 ||
     p->ppem > 512 || p->canvas_w <= 0 || p->canvas_h <= 0)
  return UB_ST_EINVAL;
 for (k = 0; k < cues->n; k++) if (cues->bytes[k] && !cues->text[k]) return UB_ST_EINVAL;
 /* every cue on its own: its tags, its spans, its anchor */
 for (nr = 0; nr < cues->n; nr++) {
  if ((rc = st_tags_parse(h, cues->text[nr], cues->bytes[nr], &rich[nr]))) goto fail;
  items += rich[nr].bytes + 1u;
 }
 if (!(s = st_alloc(h, sizeof *s)) || !(it = st_alloc(h, ((size_t)items + 1u) * sizeof *it))) { rc = UB_ST_ENOMEM; goto fail; }
 s->heap = h; s->p = *p; s->nfonts = nfonts;
 for (k = 0; k < nfonts; k++) s->font[k] = fonts[k];
 /* the anchor: the earliest cue's {\anN}, else the style's; stacked cues put the earliest
  * nearest the anchor's edge (bottom rows and the native window: later cues above) */
 anchor = p->honour_an && cues->n && rich[0].anchor ? rich[0].anchor : p->anchor;
 up = p->win_h > 0 || anchor <= 3;
 for (k = 0; k < cues->n; k++) order[k] = up ? cues->n - 1 - k : k;
 /* lines per cue: the block width, max_lines each; more than ST_CLASSIC_MAX_LINES in all
  * lose the lines farthest from the anchor's edge */
 w26 = (p->win_h > 0 ? p->win_w : p->max_w > 0 ? p->max_w : p->pic.w) * 64;
 cap = p->max_lines > 0 && p->max_lines < ST_CLASSIC_MAX_LINES ? (uint32_t)p->max_lines : ST_CLASSIC_MAX_LINES;
 for (k = 0; k < cues->n; k++) {
  uint32_t base = ni, j, n;
  if ((rc = cue_items(c, fonts, nfonts, &rich[order[k]], p, it, &ni))) goto fail;
  n = cue_lines(it + base, ni - base, w26, p, cap, all + nall);
  for (j = 0; j < n; j++) all[nall + j].first += base;
  nall += n;
 }
 {
  uint32_t skip = nall > ST_CLASSIC_MAX_LINES && up ? nall - ST_CLASSIC_MAX_LINES : 0, any = 0;
  nl = nall - skip > ST_CLASSIC_MAX_LINES ? ST_CLASSIC_MAX_LINES : nall - skip;
  memcpy(s->line, all + skip, (size_t)nl * sizeof *s->line);
  for (k = 0; k < nl; k++) any |= s->line[k].count;
  if (!any) nl = 0;                                  /* only blanks: nothing to show, no box */
 }
 /* metrics and the block */
 if (!fonts[0]->ops->metrics || fonts[0]->ops->metrics(fonts[0]->face, p->ppem, &asc, &desc, &lh)) {
  asc = (int32_t)p->ppem * 4 / 5; desc = (int32_t)p->ppem / 5; lh = asc + desc + (int32_t)p->ppem / 10;
 }
 lh = mul_div(lh, p->line_pct, 100);
 for (k = 0; k < nl; k++) if (s->line[k].width26 > block_w26) block_w26 = s->line[k].width26;
 block_h = nl ? asc + desc + (int32_t)(nl - 1) * lh : 0;
 if (p->win_h > 0) {   /* native-classic geometry: centred in the native window, Classic slots */
  int32_t bw = (block_w26 + 63) / 64, b0 = st_classic_baseline(p->size_step, p->bottom_align, 0, nl);
  s->block.x = p->win_x + (p->win_w - bw) / 2; s->block.w = bw;
  s->block.y = p->win_y + mul_div(b0, p->win_h, ST_CLASSIC_WINDOW_H) - asc; s->block.h = block_h;
  bx = s->block.x; by = s->block.y;
 } else {
  int32_t bw = (block_w26 + 63) / 64, l = p->pic.x + p->margin_l, r = p->pic.x + p->pic.w - p->margin_r;
  int32_t t = p->pic.y + p->margin_v, b = p->pic.y + p->pic.h - p->margin_v, col = (anchor - 1) % 3, row = (anchor - 1) / 3;
  bx = col == 0 ? l : col == 2 ? r - bw : l + (r - l - bw) / 2;
  by = row == 0 ? b - block_h : row == 2 ? t : t + (b - t - block_h) / 2;
  s->block.x = bx; s->block.y = by; s->block.w = bw; s->block.h = block_h;
 }
 /* glyphs at their places */
 {
  uint32_t total = 0, li;
  for (li = 0; li < nl; li++) total += s->line[li].count;
  if (total && !(s->g = st_alloc(h, (size_t)total * sizeof *s->g))) { rc = UB_ST_ENOMEM; goto fail; }
  for (li = 0; li < nl; li++) {
   struct st_sline *L = &s->line[li];
   int32_t lw = (L->width26 + 63) / 64, x26, j;
   L->x = p->align == 0 ? bx : p->align == 2 ? bx + s->block.w - lw : bx + (s->block.w - lw) / 2;
   if (p->win_h > 0) {   /* the slot pitch, scaled by line_spacing around the first line */
    int32_t b0 = st_classic_baseline(p->size_step, p->bottom_align, 0, nl), bk = st_classic_baseline(p->size_step, p->bottom_align, li, nl);
    L->baseline = by + asc + mul_div(mul_div(bk - b0, p->line_pct, 100), p->win_h, ST_CLASSIC_WINDOW_H);
   } else L->baseline = by + asc + (int32_t)li * lh;
   x26 = L->x * 64;
   for (j = 0; j < (int32_t)L->count; j++) {
    const struct item *t = &it[L->first + (uint32_t)j];
    struct st_sglyph *sg = &s->g[s->ng++];
    if (j) x26 += t->kern26;
    sg->cp = t->cp; sg->font = t->font; sg->flags = t->flags; sg->rgb = t->rgb; sg->x26 = x26; sg->y = L->baseline;
    x26 += t->adv26;
   }
   L->first = s->ng - L->count;
  }
 }
 if (p->win_h > 0 && nl) s->block.h = s->line[nl - 1].baseline + desc - s->block.y;
 s->nl = nl;
 st_free(h, it); it = 0;
 for (k = 0; k < nr; k++) st_rich_release(h, &rich[k]);
 if ((rc = st_styled_region(s, c))) { st_styled_free(s); return rc; }
 *out = s;
 return 0;
fail:
 st_free(h, it);
 if (s) { st_free(h, s->g); st_free(h, s); }
 for (k = 0; k < nr; k++) st_rich_release(h, &rich[k]);
 return rc;
}

/* the line or block boxes (box effect), canvas pixels */
static uint32_t boxes(const struct st_styled *s, struct ub_st_rect *b) {
 const struct st_styled_params *p = &s->p;
 uint32_t k, n = 0;
 int32_t asc = s->nl ? s->line[0].baseline - s->block.y : 0;
 if (!p->box_on || !s->nl) return 0;
 if (p->box_block) {
  b[0].x = s->block.x - p->pad_x; b[0].y = s->block.y - p->pad_y; b[0].w = s->block.w + 2 * p->pad_x; b[0].h = s->block.h + 2 * p->pad_y;
  return 1;
 }
 for (k = 0; k < s->nl; k++) {
  int32_t lw = (s->line[k].width26 + 63) / 64, top = s->line[k].baseline - asc;
  int32_t hgt = k + 1 < s->nl ? s->line[k + 1].baseline - s->line[k].baseline : s->block.y + s->block.h - top;
  if (!s->line[k].count) continue;
  b[n].x = s->line[k].x - p->pad_x; b[n].y = top - p->pad_y; b[n].w = lw + 2 * p->pad_x; b[n].h = hgt + 2 * p->pad_y;
  n++;
 }
 return n;
}

int st_styled_region(struct st_styled *s, struct st_gcache *c) {
 const struct st_styled_params *p = &s->p;
 struct ub_st_rect r, b[ST_CLASSIC_MAX_LINES];
 uint32_t i, nb;
 int rc, outline = has_outline(p);
 memset(&r, 0, sizeof r);
 for (i = 0; i < s->ng; i++) {
  const struct st_glyph *g, *o;
  int32_t x = (s->g[i].x26 + 32) >> 6;
  if ((rc = glyph(c, s, &s->g[i], s->g[i].flags | ST_GLYPH_PLAIN, &g))) return rc;
  runion(&r, x + g->left, s->g[i].y - g->top, x + g->left + g->width, s->g[i].y - g->top + g->rows);
  if (outline) {
   if ((rc = glyph(c, s, &s->g[i], (s->g[i].flags | ST_GLYPH_PLAIN) | ST_GLYPH_EFFECT(p->outline_r8, p->soft_r8), &o))) return rc;
   runion(&r, x + o->left, s->g[i].y - o->top, x + o->left + o->width, s->g[i].y - o->top + o->rows);
  }
 }
 if (p->shadow_on && (p->shadow >> 24) && r.w) {   /* the text moved by the offset and grown by the blur (3 passes) */
  int32_t e = 3 * p->shadow_blur;
  runion(&r, r.x + p->shadow_dx - e, r.y + p->shadow_dy - e, r.x + r.w + p->shadow_dx + e, r.y + r.h + p->shadow_dy + e);
 }
 nb = (p->box >> 24) ? boxes(s, b) : 0;
 for (i = 0; i < nb; i++) runion(&r, b[i].x, b[i].y, b[i].x + b[i].w, b[i].y + b[i].h);
 if (r.w) {   /* clipped to the canvas */
  int32_t x0 = r.x < 0 ? 0 : r.x, y0 = r.y < 0 ? 0 : r.y;
  int32_t x1 = r.x + r.w > p->canvas_w ? p->canvas_w : r.x + r.w, y1 = r.y + r.h > p->canvas_h ? p->canvas_h : r.y + r.h;
  if (x1 <= x0 || y1 <= y0) memset(&r, 0, sizeof r);
  else { r.x = x0; r.y = y0; r.w = x1 - x0; r.h = y1 - y0; }
 }
 s->region = r;
 st_free(s->heap, s->px); s->px = 0;
 return 0;
}

static void planes_release(struct st_heap *h, struct st_planes *pl) { if (pl && !--pl->refs) st_free(h, pl); }
void st_styled_free(struct st_styled *s) {
 if (!s) return;
 planes_release(s->heap, s->pl);
 st_free(s->heap, s->px); st_free(s->heap, s->g); st_free(s->heap, s);
}
const struct ub_st_rect *st_styled_regions(const struct st_styled *s) { return &s->region; }

int st_styled_clone(const struct st_styled *s, struct st_styled **out) {
 struct st_styled *n;
 *out = 0;
 if (!(n = st_alloc(s->heap, sizeof *n))) return UB_ST_ENOMEM;
 *n = *s;
 n->g = 0; n->px = 0;
 if (s->ng && !(n->g = st_alloc(s->heap, (size_t)s->ng * sizeof *n->g))) { st_free(s->heap, n); return UB_ST_ENOMEM; }
 if (n->pl) n->pl->refs++;                    /* the planes are shared, never changed */
 if (s->ng) memcpy(n->g, s->g, (size_t)s->ng * sizeof *n->g);
 *out = n;
 return 0;
}

/* new paint, effect or mask values on the same lines and glyphs (layout_restyle, when
 * style_changes has no LAYOUT) */
int st_styled_repaint(struct st_styled *s, const struct st_styled_params *p, struct st_gcache *c) {
 s->p = *p;
 return st_styled_region(s, c);
}

/* -------------------------------------------------------------- composition */
/* While composing, pixels are premultiplied ARGB words with exact integer rounding
 * (ST_DIV255), so the host and the player give the same pixels; the composed region is
 * kept in straight alpha, the output format, so a render is a copy. */
static uint32_t premul(uint32_t argb, uint32_t cov) {   /* straight colour at coverage cov/255 -> premultiplied */
 uint32_t a = ST_DIV255((argb >> 24) * cov);
 return a << 24 | ST_DIV255((argb >> 16 & 255) * a) << 16 | ST_DIV255((argb >> 8 & 255) * a) << 8 | ST_DIV255((argb & 255) * a);
}
/* premultiplied src over dst, two channels per multiply; no channel can carry into the next
 * (src_c <= src_a and dst_c * (255 - src_a) / 255 <= 255 - src_a) */
static uint32_t over(uint32_t s, uint32_t d) {
 uint32_t ia = 255u - (s >> 24), rb = (d & 0x00FF00FFu) * ia + 0x00800080u, ag = (d >> 8 & 0x00FF00FFu) * ia + 0x00800080u;
 rb = (rb + (rb >> 8 & 0x00FF00FFu)) >> 8 & 0x00FF00FFu;
 ag = (ag + (ag >> 8 & 0x00FF00FFu)) & 0xFF00FF00u;
 return s + (rb | ag);
}
/* premultiplied -> straight: c * 255 / a through inv[a] = 255 / a in Q16, rounded */
static uint32_t straight(uint32_t v, const uint32_t *inv) {
 uint32_t a = v >> 24, r, g, b;
 if (a == 255 || !a) return a ? v : 0;
 r = ((v >> 16 & 255) * inv[a] + 32768u) >> 16; g = ((v >> 8 & 255) * inv[a] + 32768u) >> 16; b = ((v & 255) * inv[a] + 32768u) >> 16;
 return a << 24 | (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
}
/* one layer alone in straight alpha: exactly its colour (no premultiplied round trip,
 * which loses the colour at small alpha) */
static uint32_t alone(uint32_t argb, uint32_t cov) {
 uint32_t a = ST_DIV255((argb >> 24) * cov);
 return a ? a << 24 | (argb & 0xFFFFFFu) : 0;
}
static void ramp(uint32_t argb, uint32_t *t) {           /* premultiplied colour per coverage */
 uint32_t k;
 for (k = 0; k < 256; k++) t[k] = premul(argb, k);
}

/* coverage of a rounded corner: pixel centre at (dx, dy) from the corner circle's centre
 * pixel, radius rad px; the distance in 1/16 px (integer square root), a one-pixel ramp */
static uint32_t corner_cov(int32_t dx, int32_t dy, int32_t rad) {
 uint32_t d2 = (uint32_t)(dx * dx + dy * dy) * 256u, d = 0, bit = 1u << 30;
 int32_t edge;
 while (bit > d2) bit >>= 2;
 while (bit) { if (d2 >= d + bit) { d2 -= d + bit; d = (d >> 1) + bit; } else d >>= 1; bit >>= 2; }
 edge = rad * 16 - (int32_t)d + 8;
 return edge <= 0 ? 0 : edge >= 16 ? 255 : (uint32_t)edge * 255u / 16u;
}
/* row y of the boxes' coverage (max over the boxes) into row[0 .. R->w) */
static void box_row(const struct ub_st_rect *bx, uint32_t nb, const struct ub_st_rect *R, int32_t y, int32_t radius, uint8_t *row) {
 uint32_t i;
 memset(row, 0, (size_t)R->w);
 for (i = 0; i < nb; i++) {
  const struct ub_st_rect *b = &bx[i];
  int32_t x, rad = radius, cy, x0 = b->x > R->x ? b->x : R->x, x1 = b->x + b->w < R->x + R->w ? b->x + b->w : R->x + R->w;
  if (y < b->y || y >= b->y + b->h || x1 <= x0) continue;
  if (rad > b->w / 2) rad = b->w / 2;
  if (rad > b->h / 2) rad = b->h / 2;
  if (rad > 2047) rad = 2047;                 /* corner_cov works in 32 bits; no visible difference */
  if (rad < 0) rad = 0;
  cy = y < b->y + rad ? b->y + rad : y >= b->y + b->h - rad ? b->y + b->h - rad - 1 : y;
  if (cy == y) { memset(row + (x0 - R->x), 255, (size_t)(x1 - x0)); continue; }   /* between the corners: full */
  for (x = x0; x < x1; x++) {
   int32_t cx = x < b->x + rad ? b->x + rad : x >= b->x + b->w - rad ? b->x + b->w - rad - 1 : x;
   uint32_t v = cx == x ? 255u : corner_cov(x - cx, y - cy, rad);
   if (v > row[x - R->x]) row[x - R->x] = (uint8_t)v;
  }
 }
}
/* a glyph mask placed at (gx, gy) of the region, merged by max into plane P (w x h) */
static void mask_max(uint8_t *P, int32_t w, int32_t h, const struct st_glyph *g, int32_t gx, int32_t gy) {
 int32_t yy, xx, xa = gx < 0 ? -gx : 0, xb = gx + g->width > w ? w - gx : g->width, n = xb - xa;
 if (n <= 0) return;
 for (yy = gy < 0 ? -gy : 0; yy < g->rows && gy + yy < h; yy++) {
  const uint8_t *src = g->bits + (size_t)yy * (size_t)g->width + xa;
  uint8_t *dst = P + (size_t)(gy + yy) * (size_t)w + (size_t)(gx + xa);   /* gx + xa >= 0 */
  for (xx = 0; xx < n; xx++) dst[xx] = src[xx] > dst[xx] ? src[xx] : dst[xx];
 }
}

/* The work of one composition, in one heap block. */
struct work {
 uint32_t fill[256], outline[256], shadow[256], box[256], inv[256];   /* premultiplied per coverage; 255 / a in Q16 */
 uint32_t fill_s[256], outline_s[256], shadow_s[256];                 /* one layer alone, straight: its colour, alpha * coverage */
 uint8_t fa[256], oa[256], sa[256], ba[256];   /* coverage times the fill / outline / shadow / box alpha */
 uint32_t under[256];                   /* premultiplied: the common colour of the layers under the fill, per alpha */
 uint16_t *v4;                          /* a shadow row at half resolution, 3 near + far, with a zero each side */
 void *blur;
 uint8_t *F, *G, *O, *S, *row, *srow, *brow, *zero;
 int32_t sw, sh, scale;
};
/* Row sy of the shadow's source moved right by dx into out[0 .. w + 1), zeros elsewhere:
 * the alpha of the text as it is composed, the fill (default and own colour) over the
 * outline, a_f + a_o (1 - a_f). Loops of independent iterations (NEON). */
static void shadow_source_row(const struct work *k, int32_t w, int32_t sy, int32_t dx, int opaque, uint8_t *out) {
 const uint8_t *f = k->F + (size_t)sy * (size_t)w, *g = k->G ? k->G + (size_t)sy * (size_t)w : k->zero,
               *o = k->O ? k->O + (size_t)sy * (size_t)w : k->zero;
 int32_t x, x0 = dx > 0 ? dx : 0, x1 = w + (dx < 0 ? dx : 0), n = x1 - x0;
 uint8_t *d;
 memset(out, 0, (size_t)w + 1u);
 if (n <= 0) return;
 d = out + x0;
 f += x0 - dx; g += x0 - dx; o += x0 - dx;
 if (opaque)
  for (x = 0; x < n; x++) { uint32_t a = f[x] > g[x] ? f[x] : g[x]; d[x] = (uint8_t)(a + ST_DIV255(o[x] * (255u - a))); }
 else
  for (x = 0; x < n; x++) { uint32_t a = k->fa[f[x] > g[x] ? f[x] : g[x]]; d[x] = (uint8_t)(a + ST_DIV255(k->oa[o[x]] * (255u - a))); }
}
/* The shadow plane S: the source moved by (dx, dy) and blurred. A blur of b px is three box
 * passes of variance b (b + 1) px^2 in all (sigma ~ b + 1/2). From b = 2 it is made at half
 * resolution (2x2 means, Kovesi radii for the variance left after the 2x2 mean and the
 * bilinear way back, (1/4 + 2/3) px^2): a quarter of the pixels, the same look. */
static void shadow_plane(const struct st_styled *s, struct work *k) {
 const struct st_styled_params *p = &s->p;
 int32_t w = s->region.w, h = s->region.h, dx = p->shadow_dx, dy = p->shadow_dy, x, y, r[3], b = p->shadow_blur;
 int opaque = (p->fill >> 24) == 255 && (!k->O || (p->outline >> 24) == 255);
 if (k->scale == 1) {
  for (y = 0; y < h; y++) {
   uint8_t *dst = k->S + (size_t)y * (size_t)w;
   int32_t sy = y - dy;
   if (sy < 0 || sy >= h) { memset(dst, 0, (size_t)w); continue; }
   shadow_source_row(k, w, sy, dx, opaque, k->srow);
   memcpy(dst, k->srow, (size_t)w);
  }
  if (b > 0) { st_effect_box_radii(256 * b * (b + 1), r); st_effect_blur(k->S, w, h, w, r, 3, k->blur); }
  return;
 }
 for (y = 0; y < k->sh; y++) {               /* scale 2: each half-resolution pixel is the mean of 2x2 */
  uint8_t *dst = k->S + (size_t)y * (size_t)k->sw;
  const uint8_t *a = k->zero, *c = k->zero;
  int32_t sy = 2 * y - dy;
  if (sy >= 0 && sy < h) { shadow_source_row(k, w, sy, dx, opaque, k->srow); a = k->srow; }
  if (sy + 1 >= 0 && sy + 1 < h && 2 * y + 1 < h) { shadow_source_row(k, w, sy + 1, dx, opaque, k->row); c = k->row; }
  if (a == k->zero && c == k->zero) { memset(dst, 0, (size_t)k->sw); continue; }
  for (x = 0; x < k->sw; x++) dst[x] = (uint8_t)((a[2 * x] + a[2 * x + 1] + c[2 * x] + c[2 * x + 1] + 2u) >> 2);
 }
 st_effect_box_radii((256 * b * (b + 1) - 235) / 4, r);
 st_effect_blur(k->S, k->sw, k->sh, k->sw, r, 3, k->blur);
}
/* row y of the shadow at full resolution (bilinear from half resolution: weights 9 3 3 1 / 16) */
static const uint8_t *shadow_row(const struct st_styled *s, struct work *k, int32_t y) {
 int32_t w = s->region.w, i, near = y >> 1, far = y & 1 ? near + 1 : near - 1;
 const uint8_t *a, *b;
 uint16_t *v;
 if (k->scale == 1) return k->S + (size_t)y * (size_t)w;
 v = k->v4 + 1;                              /* v[-1] and v[sw] are zero */
 a = k->S + (size_t)near * (size_t)k->sw;
 b = far >= 0 && far < k->sh ? k->S + (size_t)far * (size_t)k->sw : k->zero;
 for (i = 0; i < k->sw; i++) v[i] = (uint16_t)(3u * a[i] + b[i]);
 for (i = 0; i < k->sw; i++) {
  k->row[2 * i] = (uint8_t)((3u * v[i] + v[i - 1] + 8u) >> 4);
  if (2 * i + 1 < w) k->row[2 * i + 1] = (uint8_t)((3u * v[i] + v[i + 1] + 8u) >> 4);
 }
 return k->row;
}

/* the keys the planes depend on (besides the glyphs, which a restyle does not change) */
static void planes_key(const struct st_styled_params *p, uint32_t own, uint32_t *key) {
 int outline = has_outline(p), shadow = p->shadow_on && (p->shadow >> 24);
 key[0] = (uint32_t)outline; key[1] = outline ? p->outline_r8 : 0; key[2] = outline ? p->soft_r8 : 0;
 key[3] = own; key[4] = (uint32_t)shadow; key[5] = shadow ? (uint32_t)p->shadow_dx : 0; key[6] = shadow ? (uint32_t)p->shadow_dy : 0;
 key[7] = shadow ? (uint32_t)p->shadow_blur : 0;
 key[8] = shadow ? p->fill >> 24 : (p->fill >> 24 != 0);   /* the shadow's source uses the fill and outline alpha */
 key[9] = shadow && outline ? p->outline >> 24 : 0;
}
/* the planes for the current parameters: made into pl (one block) */
static int planes_make(struct st_styled *s, struct st_gcache *c, struct work *k, uint32_t own, const uint32_t *key,
                       struct st_planes **out) {
 const struct st_styled_params *p = &s->p;
 const struct ub_st_rect *R = &s->region;
 int32_t w = R->w, h = R->h;
 size_t npx = (size_t)w * (size_t)h;
 int outline = (int)key[0], shadow = (int)key[4], rc;
 uint32_t i, fa = p->fill >> 24;
 struct st_planes *pl;
 uint8_t *at;
 *out = 0;
 if (!(pl = st_alloc(s->heap, sizeof *pl + npx * (1u + (own ? 1u : 0u) + (outline ? 1u : 0u)) +
                                (shadow ? (size_t)k->sw * (size_t)k->sh : 0u))))
  return UB_ST_ENOMEM;
 pl->refs = 1; pl->region = *R; memcpy(pl->key, key, sizeof pl->key);
 pl->sw = k->sw; pl->sh = k->sh; pl->scale = k->scale;
 at = (uint8_t *)(pl + 1);
 pl->F = at; at += npx;
 pl->G = own ? at : 0; at += own ? npx : 0;
 pl->O = outline ? at : 0; at += outline ? npx : 0;
 pl->S = shadow ? at : 0;
 k->F = pl->F; k->G = pl->G; k->O = pl->O; k->S = pl->S;
 for (i = 0; i < s->ng; i++) {
  const struct st_glyph *g;
  int32_t gx = (s->g[i].x26 + 32) >> 6;
  if ((rc = glyph(c, s, &s->g[i], s->g[i].flags | ST_GLYPH_PLAIN, &g))) { st_free(s->heap, pl); return rc; }
  if (g->width && fa) mask_max(s->g[i].rgb & ST_SG_OWN ? pl->G : pl->F, w, h, g, gx + g->left - R->x, s->g[i].y - g->top - R->y);
  if (outline) {
   if ((rc = glyph(c, s, &s->g[i], (s->g[i].flags | ST_GLYPH_PLAIN) | ST_GLYPH_EFFECT(p->outline_r8, p->soft_r8), &g))) {
    st_free(s->heap, pl);
    return rc;
   }
   if (g->width) mask_max(pl->O, w, h, g, gx + g->left - R->x, s->g[i].y - g->top - R->y);
  }
 }
 if (shadow) shadow_plane(s, k);
 *out = pl;
 return 0;
}

/* The region in straight ARGB (kept in the layout until the region changes): box, shadow,
 * outline, fill, each "over" the one before, in one pass per row over coverage planes
 * (struct st_planes; the boxes' coverage is made row by row). Glyphs with their own colour
 * (tags) are drawn over the result one by one. Memory: 4 bytes per region pixel kept, and
 * while composing 1 (F) + 1 (O, with an outline) + 1 (G, with tag colours) + about 1/2
 * (the shadow at half resolution and its blur) more, which a layout made with
 * UB_ST_LAYOUT_KEEP_PLANES keeps (without the blur scratch) for its colour restyles. */
int st_styled_compose(struct st_styled *s, struct st_gcache *c) {
 const struct st_styled_params *p = &s->p;
 const struct ub_st_rect *R = &s->region;
 int32_t w = R->w, h = R->h, y, x;
 size_t npx = (size_t)w * (size_t)h, need;
 struct ub_st_rect bx[ST_CLASSIC_MAX_LINES];
 struct st_planes *pl = 0;
 struct work *k;
 uint8_t *at;
 uint32_t i, nb, own = 0, fa = p->fill >> 24, key[10];
 int rc = 0, outline = has_outline(p), has_shadow = p->shadow_on && (p->shadow >> 24), reuse;
 int has_box, uniform, under_one, fill_opaque = fa == 255, outline_opaque = (p->outline >> 24) == 255;
 uint32_t rgb, rgb_bs;
 if (s->px || !npx) return 0;
 nb = boxes(s, bx);
 has_box = nb && (p->box >> 24);
 /* layers of one colour (a black box, shadow and outline: the usual case) compose by alpha
  * alone, 1 - (1 - a1)(1 - a2)..., and only the fill mixes colours */
 rgb = (outline ? p->outline : has_shadow ? p->shadow : p->box) & 0xFFFFFFu;
 uniform = (!outline || !((p->outline ^ rgb) & 0xFFFFFFu)) && (!has_shadow || !((p->shadow ^ rgb) & 0xFFFFFFu)) &&
           (!has_box || !((p->box ^ rgb) & 0xFFFFFFu));
 /* else the box and the shadow alone may still share a colour (a coloured outline over a
  * black shadow and box): pixels with neither outline nor fill compose by alpha too */
 rgb_bs = (has_box ? p->box : p->shadow) & 0xFFFFFFu;
 under_one = !has_box || !has_shadow || !((p->box ^ p->shadow) & 0xFFFFFFu);
 for (i = 0; i < s->ng; i++) own |= s->g[i].rgb & ST_SG_OWN;
 own = own ? 1u : 0u;
 planes_key(p, own, key);
 reuse = s->pl && !memcmp(s->pl->key, key, sizeof key) && !memcmp(&s->pl->region, R, sizeof *R);
 if (s->pl && !reuse) { planes_release(s->heap, s->pl); s->pl = 0; }
 /* the work: tables, the uint16 row, the blur's scratch (only when the planes are made), rows */
 {
  int32_t scale = has_shadow && p->shadow_blur >= 2 ? 2 : 1, sw = (w + scale - 1) / scale, sh = (h + scale - 1) / scale;
  size_t blur = !reuse && has_shadow && p->shadow_blur > 0 ? ST_BLUR_TMP(sw, sh) : 0;
  size_t v4 = scale == 2 ? 2u * ((size_t)sw + 2u) : 0u;
  need = sizeof *k + v4 + (blur + 1u) / 2u * 2u + 4u * ((size_t)w + 1u);
  if (!(s->px = st_alloc(s->heap, npx * 4u))) return UB_ST_ENOMEM;
  if (!(k = st_alloc(s->heap, need))) { st_free(s->heap, s->px); s->px = 0; return UB_ST_ENOMEM; }
  k->scale = scale; k->sw = sw; k->sh = sh;
  k->v4 = v4 ? (uint16_t *)(void *)(k + 1) : 0;
  at = (uint8_t *)(void *)(k + 1) + v4;
  k->blur = blur ? at : 0; at += (blur + 1u) / 2u * 2u;
  k->row = at; at += (size_t)w + 1u; k->srow = at; at += (size_t)w + 1u; k->brow = at; at += (size_t)w + 1u;
  k->zero = at;                                 /* w + 1 bytes each; st_alloc zeroes */
 }
 /* tables */
 for (i = 0; i < 256; i++) {
  k->inv[i] = i ? (255u * 65536u + i / 2) / i : 0;
  k->fa[i] = (uint8_t)ST_DIV255(i * fa); k->oa[i] = (uint8_t)(outline ? ST_DIV255(i * (p->outline >> 24)) : 0);
  k->sa[i] = (uint8_t)(has_shadow ? ST_DIV255(i * (p->shadow >> 24)) : 0);
  k->ba[i] = (uint8_t)(has_box ? ST_DIV255(i * (p->box >> 24)) : 0);
  k->under[i] = premul(0xFF000000u | rgb, i);
 }
 ramp(p->fill, k->fill);
 if (outline) ramp(p->outline, k->outline);
 if (has_shadow) ramp(p->shadow, k->shadow);
 if (has_box) ramp(p->box, k->box);
 for (i = 0; i < 256; i++) {
  k->fill_s[i] = alone(p->fill, i); k->outline_s[i] = alone(p->outline, i); k->shadow_s[i] = alone(p->shadow, i);
 }
 /* coverage planes: kept ones when the keys they depend on are the same, else made now */
 if (reuse) { pl = s->pl; k->F = pl->F; k->G = pl->G; k->O = pl->O; k->S = pl->S; }
 else if ((rc = planes_make(s, c, k, own, key, &pl))) goto done;
 /* box, shadow, outline and fill, row by row */
 for (y = 0; y < h; y++) {
  const uint8_t *f = k->F + (size_t)y * (size_t)w, *o = k->O ? k->O + (size_t)y * (size_t)w : k->zero,
                *b = k->zero, *a = has_shadow ? shadow_row(s, k, y) : k->zero;
  uint32_t *out = s->px + (size_t)y * (size_t)w;
  if (has_box) { box_row(bx, nb, R, R->y + y, p->radius, k->brow); b = k->brow; }
  if (uniform)
   for (x = 0; x < w; x++) {
    uint32_t fv = f[x], al;
    if (fv == 255 && fill_opaque) { out[x] = p->fill; continue; }
    if (!(fv | b[x] | a[x] | o[x])) { out[x] = 0; continue; }
    al = k->ba[b[x]];
    al += ST_DIV255(k->sa[a[x]] * (255u - al));
    al += ST_DIV255(k->oa[o[x]] * (255u - al));
    if (!fv) out[x] = al ? al << 24 | rgb : 0;
    else if (!al) out[x] = k->fill_s[fv];
    else out[x] = straight(over(k->fill[fv], k->under[al]), k->inv);
   }
  else   /* layers of different colours; one alone (the common pixels) from a table */
   for (x = 0; x < w; x++) {
    uint32_t fv = f[x], ov = o[x], av = a[x], bv = b[x], v;
    if (!(fv | ov | av | bv)) { out[x] = 0; continue; }
    if (fv == 255 && fill_opaque) { out[x] = p->fill; continue; }
    if (ov == 255 && outline_opaque) {       /* the outline hides what is under it */
     out[x] = fv ? straight(over(k->fill[fv], k->outline[255]), k->inv) : p->outline;
     continue;
    }
    if (!k->fa[fv] && !k->oa[ov] && under_one) {   /* box and shadow only (in effect), one colour */
     uint32_t al = k->ba[bv];
     al += ST_DIV255(k->sa[av] * (255u - al));
     out[x] = al ? al << 24 | rgb_bs : 0;
     continue;
    }
    if (!bv) {
     if (!fv && !av) { out[x] = k->outline_s[ov]; continue; }
     if (!fv && !ov) { out[x] = k->shadow_s[av]; continue; }
     if (!ov && !av) { out[x] = k->fill_s[fv]; continue; }
    }
    v = bv ? k->box[bv] : 0;
    if (av) v = over(k->shadow[av], v);
    if (ov) v = over(k->outline[ov], v);
    if (fv) v = over(k->fill[fv], v);
    out[x] = straight(v, k->inv);
   }
 }
 /* own-colour glyphs over the result */
 for (i = 0; own && fa && i < s->ng; i++) {
  const struct st_glyph *g;
  uint32_t argb = fill_of(p, &s->g[i]);
  int32_t gx, gy, yy, xx, xa, xb;
  if (!(s->g[i].rgb & ST_SG_OWN)) continue;
  if ((rc = glyph(c, s, &s->g[i], s->g[i].flags | ST_GLYPH_PLAIN, &g))) goto done;
  gx = ((s->g[i].x26 + 32) >> 6) + g->left - R->x; gy = s->g[i].y - g->top - R->y;
  xa = gx < 0 ? -gx : 0; xb = gx + g->width > w ? w - gx : g->width;
  if (xb <= xa) continue;
  for (yy = gy < 0 ? -gy : 0; yy < g->rows && gy + yy < h; yy++) {
   const uint8_t *src = g->bits + (size_t)yy * (size_t)g->width + xa;
   uint32_t *row = s->px + (size_t)(gy + yy) * (size_t)w + (size_t)(gx + xa);
   for (xx = 0; xx < xb - xa; xx++)
    if (src[xx]) row[xx] = straight(over(premul(argb, src[xx]), premul(row[xx], 255)), k->inv);
  }
 }
done:
 st_free(s->heap, k);
 if (rc) { st_free(s->heap, s->px); s->px = 0; }
 if (pl && pl != s->pl) {                     /* newly made: kept on request, else freed */
  if (!rc && p->keep_planes) s->pl = pl;
  else planes_release(s->heap, pl);
 }
 return rc;
}

/* ------------------------------------------------------------------ output */
int st_styled_render(struct st_styled *s, struct st_gcache *c, struct ub_st_surface *dst, int32_t ox, int32_t oy, uint32_t flags,
                     struct ub_st_rect *bb) {
 const struct ub_st_rect *R = &s->region;
 int32_t x0, y0, x1, y1, y;
 int rc;
 memset(bb, 0, sizeof *bb);
 if (!R->w) return 0;
 if ((rc = st_styled_compose(s, c))) return rc;
 /* the region in dst coordinates, clipped */
 x0 = R->x - ox; y0 = R->y - oy; x1 = x0 + R->w; y1 = y0 + R->h;
 if (x0 < 0) x0 = 0;
 if (y0 < 0) y0 = 0;
 if (x1 > dst->width) x1 = dst->width;
 if (y1 > dst->height) y1 = dst->height;
 if (x0 >= x1 || y0 >= y1) return 0;
 for (y = y0; y < y1; y++) {
  uint32_t *out = (uint32_t *)(void *)(dst->pixels + (size_t)y * (size_t)dst->stride) + x0;
  const uint32_t *src = s->px + (size_t)(y + oy - R->y) * (size_t)R->w + (size_t)(x0 + ox - R->x);   /* >= 0: clipped */
  int32_t x, n = x1 - x0;
  if (!(flags & UB_ST_RENDER_BLEND_OVER)) {   /* CLEAR, or a cleared screen (flags 0): the region as it is */
   memcpy(out, src, (size_t)n * 4u);
   continue;
  }
  for (x = 0; x < n; x++) {   /* over the pixels there, straight alpha with wide sums (no 8-bit premultiplied step) */
   uint32_t v = src[x], d = out[x], sa = v >> 24, da = d >> 24, ia, a, den, cc, o = 0;
   if (flags & UB_ST_RENDER_CLEAR || !da) { out[x] = v; continue; }   /* over nothing: the pixel as it is */
   if (!sa) continue;
   ia = 255u - sa; a = sa + ST_DIV255(da * ia); den = 255u * a;
   for (cc = 0; cc < 24; cc += 8) {
    uint32_t q = ((v >> cc & 255) * sa * 255u + (d >> cc & 255) * da * ia + den / 2) / den;
    o |= (q > 255 ? 255 : q) << cc;
   }
   out[x] = a << 24 | o;
  }
 }
 bb->x = x0; bb->y = y0; bb->w = x1 - x0; bb->h = y1 - y0;
 return 0;
}
