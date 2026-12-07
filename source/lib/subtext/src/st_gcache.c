/* Glyph cache shared by every backend (st_internal.h). */
#include "st_internal.h"
#include <string.h>

static uint32_t hash(uint32_t font, uint32_t cp, uint32_t ppem, uint32_t flags) {
 uint32_t h = cp * 0x9E3779B1u ^ font * 0x85EBCA77u ^ (ppem << 8 | flags) * 0xC2B2AE3Du;
 h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12;
 return h;
}

int st_gcache_init(struct st_gcache *c, struct st_heap *h, uint32_t limit) {
 uint32_t b = 64;
 if (!c) return UB_ST_EINVAL;
 memset(c, 0, sizeof *c);
 if (!h || limit < 4096) return UB_ST_EINVAL;
 while (b < 4096 && b < limit / 2048) b <<= 1;     /* about one bucket per two average glyphs */
 c->bucket = st_alloc(h, (size_t)b * sizeof *c->bucket);
 if (!c->bucket) return UB_ST_ENOMEM;
 c->heap = h; c->buckets = b; c->limit = limit; c->epoch = 1; c->fast_spans = ST_GCACHE_FAST_SPANS;
 return 0;
}

static void unlink_lru(struct st_gcache *c, struct st_glyph *g) {
 if (g->lprev) g->lprev->lnext = g->lnext; else c->mru = g->lnext;
 if (g->lnext) g->lnext->lprev = g->lprev; else c->lru = g->lprev;
 g->lprev = g->lnext = 0;
}
static void push_mru(struct st_gcache *c, struct st_glyph *g) {
 g->lprev = 0; g->lnext = c->mru;
 if (c->mru) c->mru->lprev = g; else c->lru = g;
 c->mru = g;
}
static void destroy(struct st_gcache *c, struct st_glyph *g) {
 struct st_glyph **pp = &c->bucket[hash(g->font, g->cp, g->ppem, g->flags) & (c->buckets - 1)];
 while (*pp && *pp != g) pp = &(*pp)->hnext;
 if (*pp) *pp = g->hnext;
 unlink_lru(c, g);
 c->bytes -= g->bytes; c->count--;
 st_free(c->heap, g);
}
/* Evicts unpinned entries from the cold end until need more bytes fit the limit. */
static void trim(struct st_gcache *c, uint32_t need) {
 while (c->lru && c->lru->pin != c->epoch && (uint64_t)c->bytes + need > c->limit) { destroy(c, c->lru); c->evictions++; }
}

/* Evicts unpinned entries until the shared heap has room for a block of need bytes: the
 * cache may be under its own limit while other users (FreeType, subtitles, styles) hold
 * the rest of the heap. */
static void evict_for_heap(struct st_gcache *c, size_t need) {
 while (c->lru && c->lru->pin != c->epoch && (size_t)(c->heap->cap - c->heap->used) < need + ST_HEAP_HDR) {
  destroy(c, c->lru);
  c->evictions++;
 }
}

/* The kept span buffer of the fast path, at least bytes (0 when the heap cannot give it). */
static uint32_t *span_buffer(struct st_gcache *c, size_t bytes) {
 void *p;
 if (bytes <= c->spans_bytes) return c->spans;
 if (!(p = st_realloc(c->heap, c->spans, bytes))) {
  evict_for_heap(c, bytes);
  if (!(p = st_realloc(c->heap, c->spans, bytes))) return 0;
 }
 c->spans = p; c->spans_bytes = bytes;
 return c->spans;
}

void st_gcache_begin(struct st_gcache *c) {
 if (!c || !c->bucket) return;
 if (++c->epoch == 0) c->epoch = 1;                 /* 0 marks never pinned */
 trim(c, 0);
}

static int valid(const struct st_raster *r) {
 if (r->width < 0 || r->rows < 0 || r->width > ST_RASTER_MAX || r->rows > ST_RASTER_MAX) return 0;
 if (r->width && r->rows && (!r->buffer || r->pitch < r->width || r->pitch > 4 * ST_RASTER_MAX)) return 0;
 if (r->advance < -ST_RASTER_MAX || r->advance > 2 * ST_RASTER_MAX) return 0;
 return r->left >= -4 * ST_RASTER_MAX && r->left <= 4 * ST_RASTER_MAX && r->top >= -4 * ST_RASTER_MAX && r->top <= 4 * ST_RASTER_MAX;
}

/* Counts the runs of row[0..w) (non-zero bytes, minus those where own[x - 1] is set
 * when own is given) and, when span is given, appends them to it; returns the new count. */
static uint32_t row_runs(const uint8_t *row, const uint8_t *own, int32_t w, uint16_t *span, uint32_t n) {
 int32_t x = 0;
 while (x < w) {
  int32_t x0;
  while (x < w && !(row[x] && !(own && x > 0 && x <= w - 2 && own[x - 1]))) x++;
  if (x == w) break;
  x0 = x;
  while (x < w && row[x] && !(own && x > 0 && x <= w - 2 && own[x - 1])) x++;
  if (span) { span[2 * n] = (uint16_t)x0; span[2 * n + 1] = (uint16_t)(x - x0); }
  n++;
 }
 return n;
}

/* Enters raster r as the entry of (font, cp, ppem, flags) in bucket slot. */
static int insert(struct st_gcache *c, struct st_glyph **slot, uint32_t font, uint32_t cp, uint32_t ppem, uint32_t flags,
                  const struct st_raster *rp, const struct st_glyph **out) {
 struct st_glyph *g;
 struct st_raster r = *rp;
 size_t px, words = 0, mw, mh;
 uint32_t bytes, nc = 0, nr = 0;
 int32_t y, x, w, h, ix0 = 0, iy0 = 0, ix1 = -1, iy1 = -1;
 uint8_t *vis = 0, *mask = 0;
 void *work = 0;
 uint32_t *fast = 0;
 const uint16_t *fast_c = 0, *fast_r = 0;
 if (!valid(&r)) return UB_ST_EBACKEND;
 w = r.width; h = r.rows;
 px = (size_t)w * (size_t)h;
 if (!w || !h) { px = 0; w = h = 0; }
 mw = (size_t)w + 2; mh = (size_t)h + 2;
 if (px > c->limit / 2) return UB_ST_ELIMIT;
 if (px && ((flags & ST_GLYPH_PLAIN) || flags >> ST_GLYPH_OUTLINE_SHIFT)) {   /* styled entries: no Classic tables */
  ix0 = iy0 = 0; ix1 = w - 1; iy1 = h - 1;
 } else if (px) {
  /* the working block: visible flags and the classic4 mask (about 2 x px), made room
   * for by evicting unpinned glyphs when the heap is short */
  size_t work_bytes = px + mw * mh;
  if (!(work = st_alloc(c->heap, work_bytes))) {
   evict_for_heap(c, work_bytes);
   if (!(work = st_alloc(c->heap, work_bytes))) return UB_ST_ENOMEM;
  }
  vis = (uint8_t *)work; mask = vis + px;
  /* pass 1: visible pixels (coverage >= 16), their box, the cross dilation */
  for (y = 0; y < h; y++) {
   const uint8_t *src = r.buffer + (size_t)y * (size_t)r.pitch;
   uint8_t *v = vis + (size_t)y * (size_t)w, *o = mask + (size_t)(y + 1) * mw + 1;
   for (x = 0; x < w; x++)
    if (src[x] >= 16) {
     v[x] = 1;
     o[x - 1] = o[x + 1] = o[(ptrdiff_t)x - (ptrdiff_t)mw] = o[x + (ptrdiff_t)mw] = 1;
     if (ix1 < ix0) { ix0 = ix1 = x; iy0 = iy1 = y; continue; }
     if (x < ix0) ix0 = x;
     if (x > ix1) ix1 = x;
     iy1 = y;
    }
  }
  /* pass 2: the runs; outline pixels the glyph covers itself are left out: native draws
   * all outlines of a line before all its centres, so such a pixel always ends with a
   * centre colour (this glyph's or a later one's); same pixels, outline writes on the edge */
  if (ix1 >= ix0) {
   /* Fast path: one scan into the cache's span buffer, sized for the
    * worst case of this glyph (a run per two pixels), then copied into the entry. The
    * buffer is kept between glyphs and grows to at most ST_GCACHE_FAST_SPANS; a bigger
    * glyph, or a heap that cannot spare it, takes the count-then-fill path. */
   size_t idxn = (size_t)h + 1 + mh + 1, sc = (size_t)h * (((size_t)w + 1) / 2), sr = mh * ((mw + 1) / 2);
   size_t fast_bytes = (idxn + sc + sr) * 4u, my;
   if (fast_bytes <= c->fast_spans && (fast = span_buffer(c, fast_bytes)) != 0) {
    uint32_t *cidx = fast, *ridx = fast + h + 1;
    uint16_t *tc = (uint16_t *)(void *)(fast + idxn), *tr = tc + 2 * sc;
    for (my = 0; my < mh; my++) {
     const uint8_t *own = my >= 1 && my <= (size_t)h ? vis + (my - 1) * (size_t)w : 0;
     ridx[my] = nr;
     nr = row_runs(mask + my * mw, own, (int32_t)mw, tr, nr);
     if (own) { cidx[my - 1] = nc; nc = row_runs(own, 0, w, tc, nc); }
    }
    ridx[mh] = nr; cidx[h] = nc;
    fast_c = tc; fast_r = tr;
   } else {
    fast = 0;
    for (my = 0; my < mh; my++) {   /* counted here, written straight into the entry below */
     const uint8_t *own = my >= 1 && my <= (size_t)h ? vis + (my - 1) * (size_t)w : 0;
     nr = row_runs(mask + my * mw, own, (int32_t)mw, 0, nr);
     if (own) nc = row_runs(own, 0, w, 0, nc);
    }
   }
   words = idxn + nc + nr;
  }
 }
 {  /* the whole entry (header, tables, coverage, heap block header) may take at most half
     the cache, so one glyph never flushes it or holds it above the limit alone */
  size_t total = sizeof *g + words * 4u + px + ST_HEAP_HDR;
  if (total > c->limit / 2) { st_free(c->heap, work); return UB_ST_ELIMIT; }
  bytes = (uint32_t)total;
 }
 trim(c, bytes);
 g = st_alloc(c->heap, sizeof *g + words * 4u + px);
 if (!g) {   /* the cache is within its limit, the heap is short: unpinned glyphs give way */
  evict_for_heap(c, sizeof *g + words * 4u + px);
  if (!(g = st_alloc(c->heap, sizeof *g + words * 4u + px))) { st_free(c->heap, work); return UB_ST_ENOMEM; }
 }
 g->font = font; g->cp = cp; g->ppem = ppem; g->flags = flags; g->pin = c->epoch; g->bytes = bytes;
 g->advance = r.advance; g->advance26_6 = r.advance26_6; g->left = r.left; g->top = r.top;
 g->width = w; g->rows = h;
 g->ink_x0 = ix0; g->ink_y0 = iy0; g->ink_x1 = ix1; g->ink_y1 = iy1;
 {
  uint8_t *bits = (uint8_t *)(g->tail + words);
  for (y = 0; y < h; y++) memcpy(bits + (size_t)y * (size_t)w, r.buffer + (size_t)y * (size_t)r.pitch, (size_t)w);
  g->bits = bits;
 }
 if (words && fast) {
  uint32_t *cidx = g->tail, *ridx = cidx + h + 1;
  uint16_t *cspan = (uint16_t *)(void *)(ridx + mh + 1), *rspan = cspan + 2 * nc;
  memcpy(cidx, fast, ((size_t)h + 1 + mh + 1) * 4u);
  memcpy(cspan, fast_c, (size_t)nc * 4u); memcpy(rspan, fast_r, (size_t)nr * 4u);
  g->cidx = cidx; g->ridx = ridx; g->cspan = cspan; g->rspan = rspan;
 } else if (words) {
  uint32_t *cidx = g->tail, *ridx = cidx + h + 1, kc = 0, kr = 0;
  uint16_t *cspan = (uint16_t *)(void *)(ridx + mh + 1), *rspan = cspan + 2 * nc;
  size_t my;
  for (my = 0; my < mh; my++) {
   const uint8_t *own = my >= 1 && my <= (size_t)h ? vis + (my - 1) * (size_t)w : 0;
   ridx[my] = kr;
   kr = row_runs(mask + my * mw, own, (int32_t)mw, rspan, kr);
   if (own) { cidx[my - 1] = kc; kc = row_runs(own, 0, w, cspan, kc); }
  }
  ridx[mh] = kr; cidx[h] = kc;
  g->cidx = cidx; g->ridx = ridx; g->cspan = cspan; g->rspan = rspan;
 }
 st_free(c->heap, work);
 g->hnext = *slot; *slot = g;
 push_mru(c, g);
 c->bytes += bytes; c->count++;
 *out = g;
 return 0;
}

/* The outline mask of a glyph (flags carry radius and softness, ST_GLYPH_EFFECT): the
 * glyph's own coverage entry (low flags) dilated by the disc, then softened by two box
 * blurs. *buf (heap) holds the result until the caller frees it. */
static int derive_outline(struct st_gcache *c, const struct st_font *font, uint32_t cp, uint32_t ppem, uint32_t flags,
                          struct st_raster *r, uint8_t **buf) {
 const struct st_glyph *b;
 uint32_t r8 = flags >> ST_GLYPH_OUTLINE_SHIFT & 0xFFu, s8 = flags >> ST_GLYPH_SOFT_SHIFT & 0xFFu;
 int32_t R = (int32_t)((r8 + 7) / 8), S = (int32_t)((s8 + 4) / 8), P, dw, dh;
 size_t plane, tmp;
 int rc;
 *buf = 0;
 memset(r, 0, sizeof *r);
 if ((rc = st_gcache_get(c, font, cp, ppem, (flags & 0xFFFFu) | ST_GLYPH_PLAIN, &b))) return rc;
 r->advance = b->advance; r->advance26_6 = b->advance26_6;
 if (!b->width || !b->rows) return 0;                        /* a space has no outline */
 P = R + 2 * S;
 dw = b->width + 2 * P; dh = b->rows + 2 * P;
 if (dw > ST_RASTER_MAX || dh > ST_RASTER_MAX) return UB_ST_ELIMIT;
 plane = (size_t)dw * (size_t)dh;
 tmp = ST_DILATE_TMP(dw, r8);
 if (S && ST_BLUR_TMP(dw, dh) > tmp) tmp = ST_BLUR_TMP(dw, dh);
 tmp += 4u;                                                   /* the blur's alignment */
 if (!(*buf = st_alloc(c->heap, plane + tmp))) { evict_for_heap(c, plane + tmp); if (!(*buf = st_alloc(c->heap, plane + tmp))) return UB_ST_ENOMEM; }
 st_effect_dilate(b->bits, b->width, b->rows, r8, *buf, dw, dh, P, *buf + plane);
 if (S) { int32_t rr[2]; rr[0] = rr[1] = S; st_effect_blur(*buf, dw, dh, dw, rr, 2, *buf + plane + (uintptr_t)(*buf + plane) % 2u); }
 r->buffer = *buf; r->pitch = dw; r->width = dw; r->rows = dh;
 r->left = b->left - P; r->top = b->top + P;
 return 0;
}

int st_gcache_get(struct st_gcache *c, const struct st_font *font, uint32_t cp, uint32_t ppem, uint32_t flags,
                  const struct st_glyph **out) {
 struct st_glyph *g, **slot;
 struct st_raster r;
 uint8_t *buf = 0;
 int rc;
 if (out) *out = 0;
 if (!c || !c->bucket || !font || !font->ops || !out) return UB_ST_EINVAL;
 slot = &c->bucket[hash(font->id, cp, ppem, flags) & (c->buckets - 1)];
 for (g = *slot; g; g = g->hnext)
  if (g->cp == cp && g->font == font->id && g->ppem == ppem && g->flags == flags) {
   if (c->mru != g) { unlink_lru(c, g); push_mru(c, g); }
   g->pin = c->epoch; c->hits++;
   *out = g;
   return 0;
  }
 c->misses++;
 memset(&r, 0, sizeof r);
 if (flags >> ST_GLYPH_OUTLINE_SHIFT) rc = derive_outline(c, font, cp, ppem, flags, &r, &buf);
 else rc = font->ops->raster(font->face, cp, ppem, flags, &r);
 if (!rc) rc = insert(c, slot, font->id, cp, ppem, flags, &r, out);
 st_free(c->heap, buf);
 return rc;
}

void *st_gcache_scratch(struct st_gcache *c, size_t bytes) {
 if (!c || !c->heap) return 0;
 if (bytes > c->scratch_bytes) {
  void *p = st_realloc(c->heap, c->scratch, bytes);
  if (!p) return 0;
  c->scratch = p; c->scratch_bytes = bytes;
 }
 return c->scratch;
}

void st_gcache_drop_font(struct st_gcache *c, uint32_t font_id) {
 uint32_t i;
 if (!c || !c->bucket) return;
 for (i = 0; i < c->buckets; i++) {
  struct st_glyph *g = c->bucket[i], *next;
  for (; g; g = next) { next = g->hnext; if (g->font == font_id) destroy(c, g); }
 }
}

void st_gcache_release(struct st_gcache *c) {
 if (!c) return;
 while (c->lru) destroy(c, c->lru);
 st_free(c->heap, c->scratch);
 st_free(c->heap, c->spans);
 st_free(c->heap, c->bucket);
 memset(c, 0, sizeof *c);
}
