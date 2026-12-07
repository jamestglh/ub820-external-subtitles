/* libpgs implementation. See pgs.h and README.md. */
#include "pgs.h"

/* ------------------------------------------------------------ helpers */
static uint16_t pgs_rd16(const uint8_t *p) { return (uint16_t)(((unsigned)p[0] << 8) | p[1]); }
static uint32_t pgs_rd24(const uint8_t *p) {
 return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}
static uint32_t pgs_rd32(const uint8_t *p) {
 return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
/* A header at h (13 bytes) that can start a segment. */
static int pgs_header_ok(const uint8_t *h);
static int pgs_known_type(uint8_t t) {
 return t == PGS_SEG_PDS || t == PGS_SEG_ODS || t == PGS_SEG_PCS || t == PGS_SEG_WDS || t == PGS_SEG_END;
}
static void pgs_zero(void *p, size_t n) {
 uint8_t *b = (uint8_t *)p;
 while (n--) *b++ = 0;
}
static void pgs_copy(uint8_t *dst, const uint8_t *src, size_t n) {
 while (n--) *dst++ = *src++;   /* forward: also safe for dst < src overlap */
}
static uint32_t pgs_min32(uint32_t a, uint32_t b) { return a < b ? a : b; }
static int32_t pgs_imax(int32_t a, int32_t b) { return a > b ? a : b; }
static int32_t pgs_imin(int32_t a, int32_t b) { return a < b ? a : b; }

/* ------------------------------------------------------------- reader */
PGS_API void pgs_reader_init(struct pgs_reader *r, uint64_t start_offset) {
 if (!r) return;
 r->pos = start_offset;
 r->seg_offset = 0;
 r->resync_bytes = 0;
 r->segments = 0;
 r->body_len = 0;
 r->hdr_len = 0;
 r->have_header = 0;
}

static int pgs_header_ok(const uint8_t *h) {
 return h[0] == 'P' && h[1] == 'G' && pgs_known_type(h[10]) && !(h[10] == PGS_SEG_END && (h[11] || h[12]));
}
/* Is hdr[0..k) a possible start of a segment header? */
static int pgs_header_prefix_ok(const uint8_t *h, unsigned k) {
 if (k >= 1 && h[0] != 'P') return 0;
 if (k >= 2 && h[1] != 'G') return 0;
 if (k >= 11 && !pgs_known_type(h[10])) return 0;
 if (k >= 13 && h[10] == PGS_SEG_END && (h[11] || h[12])) return 0;   /* END is always empty */
 return 1;
}

PGS_API int pgs_reader_next(struct pgs_reader *r, const uint8_t **data, size_t *len,
                            struct pgs_segment *seg) {
 const uint8_t *p;
 size_t n;
 uint32_t size, take;
 if (!r || !data || !len || !seg || (!*data && *len)) return PGS_ERR_ARG;
 p = *data;
 n = *len;
 if (!r->have_header) {
  while (r->hdr_len < PGS_HEADER_SIZE) {
   if (!n) { *data = p; *len = 0; return 0; }
   r->hdr[r->hdr_len++] = *p++;
   n--;
   r->pos++;
   while (r->hdr_len && !pgs_header_prefix_ok(r->hdr, r->hdr_len)) {
    unsigned i;
    for (i = 1; i < r->hdr_len; i++) r->hdr[i - 1] = r->hdr[i];
    r->hdr_len--;
    r->resync_bytes++;
   }
  }
  r->have_header = 1;
  r->body_len = 0;
  r->seg_offset = r->pos - PGS_HEADER_SIZE;
 }
 size = pgs_rd16(r->hdr + 11);
 take = size - r->body_len;
 if ((size_t)take > n) take = (uint32_t)n;
 if (take) {                     /* p may be NULL when n is 0 */
  pgs_copy(r->body + r->body_len, p, take);
  r->body_len += take;
  p += take;
  n -= take;
  r->pos += take;
 }
 *data = p;
 *len = n;
 if (r->body_len < size) return 0;
 seg->offset = r->seg_offset;
 seg->pts = pgs_rd32(r->hdr + 2);
 seg->dts = pgs_rd32(r->hdr + 6);
 seg->type = r->hdr[10];
 seg->size = (uint16_t)size;
 seg->data = r->body;
 r->have_header = 0;
 r->hdr_len = 0;
 r->segments++;
 return 1;
}

/* ------------------------------------------------------------ scanner */
enum { PGS_PH_HDR, PGS_PH_PCS, PGS_PH_RESYNC, PGS_PH_DONE, PGS_PH_VERIFY };
#define PGS_SCAN_PCS_BYTES 64u

PGS_API void pgs_scan_init(struct pgs_scanner *s, uint64_t start_offset) {
 if (!s) return;
 pgs_zero(s, sizeof *s);
 s->pos = start_offset;
 s->end_pos = start_offset;
 s->phase = PGS_PH_HDR;
 s->want = PGS_HEADER_SIZE;
}

PGS_API uint32_t pgs_scan_want(const struct pgs_scanner *s, uint64_t *offset) {
 if (!s || s->phase == PGS_PH_DONE) return 0;
 if (offset) *offset = s->phase == PGS_PH_VERIFY ? s->pos - 1 : s->pos + (s->phase == PGS_PH_PCS ? PGS_HEADER_SIZE : 0);
 return s->want;
}

static int pgs_scan_flush(struct pgs_scanner *s, uint64_t end, struct pgs_index_entry *out) {
 uint64_t length;
 if (!s->have_cur) return 0;
 /* a set without its END is damage; a complete one with an object draws (clears and object-less
  * palette updates draw nothing on their own) */
 if (!(s->cur.flags & PGS_IDX_COMPLETE)) s->damaged = 1;
 else if (s->cur.objects) s->usable++;
 length = end > s->cur.offset ? end - s->cur.offset : 0;
 s->cur.length = length > 0xffffffffu ? 0xffffffffu : (uint32_t)length;
 *out = s->cur;
 s->have_cur = 0;
 s->entries++;
 return 1;
}

static int pgs_scan_finish(struct pgs_scanner *s, uint64_t end, uint8_t how, struct pgs_index_entry *out) {
 if (end > s->seen_end) { end = s->seen_end; how = PGS_END_TRUNCATED; }   /* a skipped segment claims bytes past EOF */
 s->end = how;
 s->phase = PGS_PH_DONE;
 s->want = 0;
 return pgs_scan_flush(s, end, out);
}

PGS_API int pgs_scan_feed(struct pgs_scanner *s, const uint8_t *data, size_t len,
                          struct pgs_index_entry *out) {
 if (!s || !out || (!data && len)) return PGS_ERR_ARG;
 if (s->phase == PGS_PH_DONE) return 0;
 if (len > s->want) len = s->want;
 if (s->phase == PGS_PH_VERIFY) {   /* the last byte of a skipped segment: there, the file ended at a boundary */
  if (len) s->seen_end = s->pos;
  return pgs_scan_finish(s, s->pos, len ? PGS_END_CLEAN : PGS_END_TRUNCATED, out);
 }
 {
  uint64_t end = s->pos + (s->phase == PGS_PH_PCS ? PGS_HEADER_SIZE : 0) + len;
  if (len && end > s->seen_end) s->seen_end = end;
 }
 if (s->phase == PGS_PH_HDR) {
  uint8_t type;
  uint32_t size;
  int flushed = 0;
  if (!len && s->pos > s->seen_end) {
   /* the end of the file after a segment whose body was skipped, not read: its last byte decides whether the
    * file ended at a boundary (CLEAN) or inside that body (TRUNCATED) */
   s->phase = PGS_PH_VERIFY;
   s->want = 1;
   return 0;
  }
  if (len < PGS_HEADER_SIZE) return pgs_scan_finish(s, s->pos + len, len ? PGS_END_TRUNCATED : PGS_END_CLEAN, out);
  if (!pgs_header_ok(data)) {
   s->resyncs++;
   s->damaged = 1;
   s->phase = PGS_PH_RESYNC;
   s->pos += 1;
   s->resync_bytes += 1;
   s->want = PGS_SCAN_WINDOW;
   return 0;
  }
  s->segments++;
  type = data[10];
  size = pgs_rd16(data + 11);
  if (type == PGS_SEG_PCS) {
   uint32_t pts = pgs_rd32(data + 2);
   flushed = pgs_scan_flush(s, s->pos, out);
   pgs_zero(&s->cur, sizeof s->cur);
   s->cur.offset = s->pos;
   s->cur.pts = pts;
   s->have_cur = 1;
   if (s->last_pts_valid && pts < s->last_pts) s->pts_backwards++;
   s->last_pts = pts;
   s->last_pts_valid = 1;
   s->seg_size = size;
   s->want = pgs_min32(size, PGS_SCAN_PCS_BYTES);
   s->phase = PGS_PH_PCS;
   if (!s->want) {   /* empty PCS: nothing to read, no entry; the decoder skips the set: damage */
    s->bad_pcs++;
    s->damaged = 1;
    s->have_cur = 0;
    s->pos += PGS_HEADER_SIZE;
    s->end_pos = s->pos;
    s->phase = PGS_PH_HDR;
    s->want = PGS_HEADER_SIZE;
   }
   return flushed;
  }
  s->pos += PGS_HEADER_SIZE + size;
  s->end_pos = s->pos;
  if (type == PGS_SEG_END && s->have_cur) {
   s->cur.flags |= PGS_IDX_COMPLETE;
   return pgs_scan_flush(s, s->pos, out);
  }
  return 0;
 }
 if (s->phase == PGS_PH_PCS) {
  const uint8_t *p = data;
  uint32_t n = (uint32_t)len, o, i, count;
  if (len < s->want) return pgs_scan_finish(s, s->pos + PGS_HEADER_SIZE + len, PGS_END_TRUNCATED, out);
  int fits = 1;
  if (n >= 11) {   /* the decoder's rule (pgs_parse_pcs): every descriptor (8 bytes, 16 cropped) inside the PCS */
   for (i = 0, o = 11, count = p[10]; i < count; i++) {
    if (o + 8 > n || o + ((p[o + 3] & 0x80) ? 16u : 8u) > n) { fits = n < s->seg_size; break; }   /* past the bytes
                    * scanned: unknown, kept (a PCS of more than PGS_SCAN_PCS_BYTES); inside them: rejected */
    o += (p[o + 3] & 0x80) ? 16u : 8u;
   }
  }
  if (n >= 11 && fits && !(!pgs_rd16(p) || !pgs_rd16(p + 2) || pgs_rd16(p) > PGS_MAX_WIDTH ||
                   pgs_rd16(p + 2) > PGS_MAX_HEIGHT || p[9] >= PGS_MAX_PALETTES)) {
   s->cur.composition_number = pgs_rd16(p + 5);
   s->cur.state = (uint8_t)(p[7] & 0xc0);
   count = p[10];
   s->cur.objects = (uint8_t)count;
   if (s->cur.state != PGS_STATE_NORMAL) s->cur.flags |= PGS_IDX_ENTRY_POINT;
   else if (p[8] & 0x80) s->cur.flags |= PGS_IDX_PALETTE_UPDATE;
   if (!count && !(s->cur.flags & PGS_IDX_PALETTE_UPDATE)) s->cur.flags |= PGS_IDX_EMPTY;
   for (i = 0, o = 11; i < count && i < PGS_MAX_COMP_OBJECTS && o + 8 <= n; i++) {
    if (p[o + 3] & 0x40) s->cur.flags |= PGS_IDX_FORCED;
    o += (p[o + 3] & 0x80) ? 16 : 8;
   }
  } else {
   /* a PCS the decoder skips as a whole display set: not an index entry, and damage */
   s->bad_pcs++;
   s->damaged = 1;
   s->have_cur = 0;
  }
  s->pos += PGS_HEADER_SIZE + s->seg_size;
  s->end_pos = s->pos;
  s->phase = PGS_PH_HDR;
  s->want = PGS_HEADER_SIZE;
  return 0;
 }
 /* PGS_PH_RESYNC: data holds bytes from s->pos */
 {
  size_t i;
  for (i = 0; i + PGS_HEADER_SIZE <= len; i++) {
   if (pgs_header_ok(data + i)) {
    s->pos += i;
    s->resync_bytes += i;
    s->phase = PGS_PH_HDR;
    s->want = PGS_HEADER_SIZE;
    return 0;
   }
  }
  if (len < PGS_SCAN_WINDOW) {
   s->resync_bytes += len;
   return pgs_scan_finish(s, s->pos + len, PGS_END_RESYNC, out);
  }
  s->pos += len - (PGS_HEADER_SIZE - 1);
  s->resync_bytes += len - (PGS_HEADER_SIZE - 1);
  return 0;
 }
}

PGS_API size_t pgs_index_find(const struct pgs_index_entry *e, size_t n, uint32_t target,
                              size_t *start) {
 size_t lo = 0, hi = n, idx, k;
 if (start) *start = n;
 if (!e || !n) return n;
 while (lo < hi) {               /* first entry with pts > target */
  size_t mid = lo + (hi - lo) / 2;
  if (e[mid].pts <= target) lo = mid + 1;
  else hi = mid;
 }
 if (!lo) return n;
 idx = lo - 1;
 for (k = idx;; k--) {
  if (e[k].flags & PGS_IDX_ENTRY_POINT) break;
  if (!k) break;
 }
 if (start) *start = k;
 return idx;
}

/* ------------------------------------------------------------ decoder */
static void pgs_fill_rect(struct pgs_decoder *d, struct pgs_rect r) {
 uint32_t y, x, x1 = pgs_min32((uint32_t)r.x + r.w, PGS_MAX_WIDTH), y1 = pgs_min32((uint32_t)r.y + r.h, PGS_MAX_HEIGHT);
 for (y = r.y; y < y1; y++) {
  uint8_t *row = d->canvas + (size_t)y * d->stride;
  for (x = r.x; x < x1; x++) row[x] = PGS_CLEAR_INDEX;
 }
}

static void pgs_reset_palettes(struct pgs_decoder *d) {
 unsigned p, i;
 for (p = 0; p < PGS_MAX_PALETTES; p++)
  for (i = 0; i < 256; i++) {
   d->palettes[p][i].y = 16;
   d->palettes[p][i].cb = 128;
   d->palettes[p][i].cr = 128;
   d->palettes[p][i].a = 0;
  }
}

static void pgs_epoch_reset(struct pgs_decoder *d) {
 unsigned i;
 for (i = 0; i < PGS_MAX_OBJECTS; i++) d->objects[i].used = 0;
 d->arena_used = 0;
 d->ods_active = 0;
 d->window_count = 0;
 pgs_reset_palettes(d);
}

static void pgs_build_palette(const struct pgs_decoder *d, uint8_t id, struct pgs_ycbcra *out) {
 unsigned i;
 for (i = 0; i < 256; i++) out[i] = d->palettes[id][i];
 out[PGS_CLEAR_INDEX].y = 16;
 out[PGS_CLEAR_INDEX].cb = 128;
 out[PGS_CLEAR_INDEX].cr = 128;
 out[PGS_CLEAR_INDEX].a = 0;
}

static void pgs_set_frame_palette(struct pgs_decoder *d, uint8_t id) {
 struct pgs_ycbcra pal[256];
 unsigned i, changed = 0;
 pgs_build_palette(d, id, pal);
 for (i = 0; i < 256; i++) {
  struct pgs_ycbcra *o = &d->frame.palette[i];
  if (o->y != pal[i].y || o->cb != pal[i].cb || o->cr != pal[i].cr || o->a != pal[i].a) changed = 1;
  *o = pal[i];
 }
 d->frame.palette_changed = (uint8_t)changed;
 d->frame.palette_id = id;
}

PGS_API int pgs_decoder_init(struct pgs_decoder *d, uint8_t *canvas, size_t canvas_size,
                             uint32_t stride, uint8_t *arena, size_t arena_size,
                             unsigned options) {
 size_t need;
 unsigned y;
 if (!d || !canvas || !arena || stride < PGS_MAX_WIDTH || stride > (1u << 20)) return PGS_ERR_ARG;
 need = (size_t)stride * (PGS_MAX_HEIGHT - 1) + PGS_MAX_WIDTH;
 if (canvas_size < need || arena_size < PGS_MIN_ARENA) return PGS_ERR_ARG;
 pgs_zero(d, sizeof *d);
 d->canvas = canvas;
 d->stride = stride;
 d->canvas_rows = PGS_MAX_HEIGHT;
 d->arena = arena;
 d->arena_cap = arena_size > 0xffffffffu ? 0xffffffffu : (uint32_t)arena_size;
 d->options = options;
 for (y = 0; y < PGS_MAX_HEIGHT; y++) {
  uint8_t *row = canvas + (size_t)y * stride;
  unsigned x;
  for (x = 0; x < PGS_MAX_WIDTH; x++) row[x] = PGS_CLEAR_INDEX;
 }
 pgs_reset_palettes(d);
 d->frame.pixels = canvas;
 d->frame.stride = stride;
 d->frame.empty = 1;
 pgs_build_palette(d, 0, d->frame.palette);
 return PGS_OK;
}

PGS_API const struct pgs_frame *pgs_decoder_reset(struct pgs_decoder *d) {
 struct pgs_frame *f;
 unsigned i;
 if (!d || !d->canvas) return 0;
 f = &d->frame;
 f->dirty_count = 0;
 for (i = 0; i < d->prev_count; i++) {
  pgs_fill_rect(d, d->prev_area[i]);
  f->dirty[f->dirty_count++] = d->prev_area[i];
 }
 f->pixels_changed = (uint8_t)(d->prev_count != 0);
 f->size_changed = 0;
 f->empty = 1;
 f->forced = 0;
 f->object_count = 0;
 f->window_count = 0;
 f->composition_state = 0;
 f->composition_number = 0;
 f->pts = 0;
 f->serial++;
 d->prev_count = 0;
 d->in_ds = 0;
 d->skip_ds = 0;
 d->shown.count = 0;
 pgs_epoch_reset(d);
 pgs_set_frame_palette(d, 0);
 return f;
}

PGS_API const struct pgs_frame *pgs_decoder_frame(const struct pgs_decoder *d) {
 return d ? &d->frame : 0;
}

/* One RLE code at data[*i]. Returns 1 with a run (*run pixels of *color),
 * 0 for end of line, -1 when the code is cut off by the end of the data. */
static int pgs_rle_code(const uint8_t *data, uint32_t len, uint32_t *i, uint32_t *run, uint8_t *color) {
 uint8_t b = data[(*i)++], c;
 if (b) { *run = 1; *color = b; return 1; }
 if (*i >= len) return -1;
 c = data[(*i)++];
 if (!c) return 0;
 *run = c & 0x3fu;
 *color = 0;
 if (c & 0x40) { if (*i >= len) return -1; *run = (*run << 8) | data[(*i)++]; }
 if (c & 0x80) { if (*i >= len) return -1; *color = data[(*i)++]; }
 return 1;
}

/* Returns 1 when data decodes inside w x h. Short data (fewer rows, or a
 * short last row) is accepted; the missing pixels stay transparent. */
static int pgs_rle_validate(const uint8_t *data, uint32_t len, uint32_t w, uint32_t h,
                            struct pgs_stats *st, int *full) {
 uint32_t i = 0, x = 0, y = 0, run = 0;
 uint8_t color = 0;
 *full = 0;
 while (i < len) {
  int r;
  if (y >= h) { st->rle_trailing++; *full = 1; return 1; }
  r = pgs_rle_code(data, len, &i, &run, &color);
  if (r < 0) return 0;
  if (!r) { x = 0; y++; continue; }
  if (run > w - x) return 0;
  x += run;
 }
 if (x) y++;
 if (y < h) st->rle_short++;
 else *full = 1;
 return 1;
}

/* Draw the object-space rectangle [ox0,ox1)x[oy0,oy1) at canvas offset (dx,dy). */
static void pgs_rle_draw(struct pgs_decoder *d, const uint8_t *data, uint32_t len, uint32_t w,
                         int32_t ox0, int32_t oy0, int32_t ox1, int32_t oy1, int32_t dx, int32_t dy) {
 uint32_t i = 0, run = 0;
 int32_t x = 0, y = 0;
 uint8_t color = 0;
 while (i < len && y < oy1) {
  int32_t s, e;
  int r = pgs_rle_code(data, len, &i, &run, &color);
  if (r < 0) return;
  if (!r) { x = 0; y++; continue; }
  if (run > w - (uint32_t)x) return;   /* validated already; defence in depth */
  if (y >= oy0) {
   s = pgs_imax(x, ox0);
   e = pgs_imin(x + (int32_t)run, ox1);
   if (s < e) {
    int32_t cy = y + dy, cx;
    if (cy >= 0 && cy < (int32_t)PGS_MAX_HEIGHT) {
     uint8_t *row = d->canvas + (size_t)cy * d->stride;
     for (cx = s + dx; cx < e + dx; cx++)
      if (cx >= 0 && cx < (int32_t)PGS_MAX_WIDTH) row[cx] = color;
    }
   }
  }
  x += (int32_t)run;
 }
}

static int pgs_find_object(const struct pgs_decoder *d, uint16_t id) {
 unsigned i;
 for (i = 0; i < PGS_MAX_OBJECTS; i++)
  if (d->objects[i].used && d->objects[i].id == id) return (int)i;
 return -1;
}

static void pgs_compact(struct pgs_decoder *d) {
 uint8_t placed[PGS_MAX_OBJECTS];
 uint32_t cursor = 0;
 unsigned k, i;
 for (i = 0; i < PGS_MAX_OBJECTS; i++) placed[i] = 0;
 for (k = 0; k < PGS_MAX_OBJECTS; k++) {
  int best = -1;
  for (i = 0; i < PGS_MAX_OBJECTS; i++)
   if (d->objects[i].used && !placed[i] && (best < 0 || d->objects[i].off < d->objects[best].off)) best = (int)i;
  if (best < 0) break;
  placed[best] = 1;
  if (d->objects[best].off != cursor)
   pgs_copy(d->arena + cursor, d->arena + d->objects[best].off, d->objects[best].cap);
  d->objects[best].off = cursor;
  cursor += d->objects[best].cap;
 }
 d->arena_used = cursor;
}

/* Used by the display set being decoded (and, with shown, by the one on
 * screen, which a later Normal set may show again without a new ODS). */
static int pgs_referenced(const struct pgs_decoder *d, uint16_t id, int shown) {
 unsigned i;
 for (i = 0; i < d->pcs.count; i++)
  if (d->pcs.obj[i].object_id == id) return 1;
 for (i = 0; shown && i < d->shown.count; i++)
  if (d->shown.obj[i].object_id == id) return 1;
 return 0;
}

/* Frees the least recently used object no composition needs; failing that,
 * one only the picture on screen uses. Never one the current set uses. */
static int pgs_evict_one(struct pgs_decoder *d) {
 unsigned i;
 int best = -1, tier;
 for (tier = 1; tier >= 0 && best < 0; tier--)
  for (i = 0; i < PGS_MAX_OBJECTS; i++)
   if (d->objects[i].used && !pgs_referenced(d, d->objects[i].id, tier) &&
       (best < 0 || (int32_t)(d->objects[i].age - d->objects[best].age) < 0)) best = (int)i;
 if (best < 0) return -1;
 d->objects[best].used = 0;
 d->stats.objects_evicted++;
 return best;
}

static int pgs_alloc(struct pgs_decoder *d, uint32_t size, uint32_t *off) {
 if (d->arena_cap - d->arena_used >= size) { *off = d->arena_used; d->arena_used += size; return 1; }
 pgs_compact(d);
 while (d->arena_cap - d->arena_used < size) {
  if (pgs_evict_one(d) < 0) return 0;
  pgs_compact(d);
 }
 *off = d->arena_used;
 d->arena_used += size;
 return 1;
}

static void pgs_finish_object(struct pgs_decoder *d, int saw_last) {
 struct pgs_obj_slot *o = &d->objects[d->ods_slot];
 int ok, full = 0;
 d->ods_active = 0;
 o->complete = 1;
 /* Complete when every declared byte arrived; also when fewer arrived but
  * they hold every row (some tools over-declare object_data_length). More
  * bytes than declared, or no last-in-sequence fragment, is corruption. */
 ok = saw_last && !o->bad && o->len <= o->expect &&
      pgs_rle_validate(d->arena + o->off, o->len, o->w, o->h, &d->stats, &full) &&
      (o->len == o->expect || full);
 if (ok && o->len < o->expect) d->stats.objects_short_declared++;
 o->valid = (uint8_t)ok;
 if (ok) d->stats.objects_decoded++;
 else d->stats.objects_invalid++;
}

static void pgs_append(struct pgs_decoder *d, const uint8_t *p, uint32_t n) {
 struct pgs_obj_slot *o = &d->objects[d->ods_slot];
 uint32_t room = o->expect - o->len;
 if (n > room) { o->bad = 1; n = room; }
 pgs_copy(d->arena + o->off + o->len, p, n);
 o->len += n;
}

static int pgs_ignored(struct pgs_decoder *d) {
 d->stats.ignored_segments++;
 return PGS_IGNORED;
}

static int pgs_parse_pcs(struct pgs_decoder *d, const uint8_t *p, uint32_t n, uint32_t pts) {
 struct pgs_pcs pcs;
 uint32_t o, i, count;
 uint8_t stored = 0;
 if (d->in_ds) {
  d->stats.ds_incomplete++;
  if (d->ods_active) pgs_finish_object(d, 0);
 }
 d->in_ds = 0;
 d->skip_ds = 1;
 if (n < 11) return pgs_ignored(d);
 pgs_zero(&pcs, sizeof pcs);
 pcs.pts = pts;
 pcs.width = pgs_rd16(p);
 pcs.height = pgs_rd16(p + 2);
 pcs.frame_rate = p[4];
 pcs.number = pgs_rd16(p + 5);
 pcs.state = (uint8_t)(p[7] & 0xc0);
 pcs.palette_update = (uint8_t)((p[8] & 0x80) != 0);
 pcs.palette_id = p[9];
 count = p[10];
 if (!pcs.width || !pcs.height || pcs.width > PGS_MAX_WIDTH || pcs.height > PGS_MAX_HEIGHT) {
  d->stats.canvas_rejected++;
  return pgs_ignored(d);
 }
 if (pcs.palette_id >= PGS_MAX_PALETTES) return pgs_ignored(d);
 for (i = 0, o = 11; i < count; i++) {
  uint8_t flags;
  uint32_t need;
  if (o + 8 > n) return pgs_ignored(d);
  flags = p[o + 3];
  need = (flags & 0x80) ? 16u : 8u;
  if (o + need > n) return pgs_ignored(d);
  if (stored < PGS_MAX_COMP_OBJECTS) {
   struct pgs_comp *c = &pcs.obj[stored++];
   c->object_id = pgs_rd16(p + o);
   c->window_id = p[o + 2];
   c->flags = flags;
   c->x = pgs_rd16(p + o + 4);
   c->y = pgs_rd16(p + o + 6);
   if (flags & 0x80) {
    c->crop.x = pgs_rd16(p + o + 8);
    c->crop.y = pgs_rd16(p + o + 10);
    c->crop.w = pgs_rd16(p + o + 12);
    c->crop.h = pgs_rd16(p + o + 14);
   }
  } else d->stats.comp_objects_clamped++;
  o += need;
 }
 pcs.count = stored;
 if (pcs.state == PGS_STATE_EPOCH_START) pgs_epoch_reset(d);
 d->pcs = pcs;
 d->pds_seen = 0;
 d->in_ds = 1;
 d->skip_ds = 0;
 d->stats.display_sets++;
 return PGS_OK;
}

static int pgs_parse_wds(struct pgs_decoder *d, const uint8_t *p, uint32_t n) {
 uint32_t count, i;
 if (n < 1) return pgs_ignored(d);
 count = p[0];
 if (!count) return PGS_OK;     /* keeps the epoch's windows */
 if (1 + 9 * count > n) return pgs_ignored(d);
 if (count > PGS_MAX_WINDOWS) d->stats.windows_clamped++;
 d->window_count = 0;
 for (i = 0; i < count && i < PGS_MAX_WINDOWS; i++) {
  const uint8_t *w = p + 1 + 9 * i;
  struct pgs_window_info *win = &d->windows[d->window_count++];
  win->id = w[0];
  win->r.x = pgs_rd16(w + 1);
  win->r.y = pgs_rd16(w + 3);
  win->r.w = pgs_rd16(w + 5);
  win->r.h = pgs_rd16(w + 7);
 }
 return PGS_OK;
}

static int pgs_parse_pds(struct pgs_decoder *d, const uint8_t *p, uint32_t n) {
 uint32_t o;
 uint8_t id;
 if (n < 2) return pgs_ignored(d);
 id = p[0];
 if (id >= PGS_MAX_PALETTES) return pgs_ignored(d);
 /* Outside a palette-only update a PDS defines the whole palette: entries
  * it leaves out are transparent (encoders omit alpha-0 entries). Only the
  * first PDS for an id in a display set starts from scratch. */
 if (!(d->pcs.palette_update && d->pcs.state == PGS_STATE_NORMAL) && !(d->pds_seen & (1u << id))) {
  unsigned i;
  for (i = 0; i < 256; i++) {
   d->palettes[id][i].y = 16;
   d->palettes[id][i].cb = 128;
   d->palettes[id][i].cr = 128;
   d->palettes[id][i].a = 0;
  }
 }
 d->pds_seen = (uint8_t)(d->pds_seen | (1u << id));
 for (o = 2; o + 5 <= n; o += 5) {
  struct pgs_ycbcra *e = &d->palettes[id][p[o]];
  e->y = p[o + 1];
  e->cr = p[o + 2];
  e->cb = p[o + 3];
  e->a = p[o + 4];
  if (p[o] == PGS_CLEAR_INDEX && p[o + 4]) d->stats.palette_ff_opaque++;
 }
 return PGS_OK;
}

static void pgs_drop_object(struct pgs_decoder *d, uint16_t id) {
 int s = pgs_find_object(d, id);
 if (s >= 0) d->objects[s].used = 0;
}

static int pgs_parse_ods(struct pgs_decoder *d, const uint8_t *p, uint32_t n) {
 uint16_t id;
 uint8_t seq;
 if (n < 4) return pgs_ignored(d);
 id = pgs_rd16(p);
 seq = p[3];
 if (seq & 0x80) {
  uint32_t dl, w, h, rle, off, i;
  int slot;
  if (d->ods_active) pgs_finish_object(d, 0);
  if (n < 11) { pgs_drop_object(d, id); d->stats.objects_invalid++; return pgs_ignored(d); }
  dl = pgs_rd24(p + 4);
  w = pgs_rd16(p + 7);
  h = pgs_rd16(p + 9);
  if (dl < 4 || dl - 4 > PGS_MAX_OBJECT_DATA || !w || !h || w > PGS_MAX_OBJECT_DIM || h > PGS_MAX_OBJECT_DIM) {
   pgs_drop_object(d, id);
   d->stats.objects_invalid++;
   return pgs_ignored(d);
  }
  rle = dl - 4;
  slot = pgs_find_object(d, id);
  if (slot >= 0) d->objects[slot].used = 0;   /* replaced: old data is free */
  else
   for (i = 0; i < PGS_MAX_OBJECTS; i++)
    if (!d->objects[i].used) { slot = (int)i; break; }
  if (slot < 0) slot = pgs_evict_one(d);       /* all ids taken: reuse the oldest unused */
  if (slot < 0 || !pgs_alloc(d, rle, &off)) { d->stats.objects_dropped++; return pgs_ignored(d); }
  pgs_zero(&d->objects[slot], sizeof d->objects[slot]);
  d->objects[slot].used = 1;
  d->objects[slot].id = id;
  d->objects[slot].version = p[2];
  d->objects[slot].w = (uint16_t)w;
  d->objects[slot].h = (uint16_t)h;
  d->objects[slot].off = off;
  d->objects[slot].cap = rle;
  d->objects[slot].expect = rle;
  d->objects[slot].age = ++d->age;
  d->ods_active = 1;
  d->ods_slot = (uint8_t)slot;
  pgs_append(d, p + 11, n - 11);
 } else {
  if (!d->ods_active || d->objects[d->ods_slot].id != id || d->objects[d->ods_slot].version != p[2]) {
   d->stats.fragments_orphaned++;
   return pgs_ignored(d);
  }
  pgs_append(d, p + 4, n - 4);
 }
 if (seq & 0x40) pgs_finish_object(d, 1);
 return PGS_OK;
}

static void pgs_add_dirty(struct pgs_frame *f, struct pgs_rect r) {
 unsigned i, j;
 if (!r.w || !r.h) return;
 for (i = 0; i < f->dirty_count; i++) {
  struct pgs_rect q = f->dirty[i];
  if (r.x >= q.x && r.y >= q.y && (uint32_t)r.x + r.w <= (uint32_t)q.x + q.w &&
      (uint32_t)r.y + r.h <= (uint32_t)q.y + q.h) return;
 }
 for (i = j = 0; i < f->dirty_count; i++) {
  struct pgs_rect q = f->dirty[i];
  if (!(q.x >= r.x && q.y >= r.y && (uint32_t)q.x + q.w <= (uint32_t)r.x + r.w &&
        (uint32_t)q.y + q.h <= (uint32_t)r.y + r.h)) f->dirty[j++] = q;
 }
 f->dirty_count = (uint8_t)j;
 if (f->dirty_count < PGS_MAX_DIRTY) f->dirty[f->dirty_count++] = r;
}

/* Draw one composition object; returns the canvas area written. */
static struct pgs_rect pgs_draw(struct pgs_decoder *d, const struct pgs_comp *c,
                                struct pgs_object_info *info) {
 struct pgs_rect none = {0, 0, 0, 0}, area;
 struct pgs_obj_slot *o;
 int32_t cx0, cy0, cx1, cy1, dx, dy, kx0, ky0, kx1, ky1, ox0, oy0, ox1, oy1;
 unsigned i;
 int slot = pgs_find_object(d, c->object_id), have_window = 0;
 if ((d->options & PGS_OPT_FORCED_ONLY) && !(c->flags & 0x40)) return none;
 if (slot < 0) { d->stats.objects_missing++; return none; }
 o = &d->objects[slot];
 if (!o->complete || !o->valid) return none;
 cx0 = 0; cy0 = 0; cx1 = o->w; cy1 = o->h;
 dx = c->x; dy = c->y;
 if (c->flags & 0x80) {
  cx0 = c->crop.x; cy0 = c->crop.y;
  cx1 = pgs_imin((int32_t)c->crop.x + c->crop.w, o->w);
  cy1 = pgs_imin((int32_t)c->crop.y + c->crop.h, o->h);
  dx -= c->crop.x; dy -= c->crop.y;
 }
 kx0 = 0; ky0 = 0; kx1 = d->width; ky1 = d->height;
 for (i = 0; i < d->window_count; i++)
  if (d->windows[i].id == c->window_id) {
   const struct pgs_rect *w = &d->windows[i].r;
   kx0 = pgs_imax(kx0, w->x); ky0 = pgs_imax(ky0, w->y);
   kx1 = pgs_imin(kx1, (int32_t)w->x + w->w); ky1 = pgs_imin(ky1, (int32_t)w->y + w->h);
   have_window = 1;
   break;
  }
 if (!have_window) d->stats.windows_missing++;
 ox0 = pgs_imax(cx0, kx0 - dx); ox1 = pgs_imin(cx1, kx1 - dx);
 oy0 = pgs_imax(cy0, ky0 - dy); oy1 = pgs_imin(cy1, ky1 - dy);
 if (ox0 >= ox1 || oy0 >= oy1) return none;
 pgs_rle_draw(d, d->arena + o->off, o->len, o->w, ox0, oy0, ox1, oy1, dx, dy);
 area.x = (uint16_t)(ox0 + dx);
 area.y = (uint16_t)(oy0 + dy);
 area.w = (uint16_t)(ox1 - ox0);
 area.h = (uint16_t)(oy1 - oy0);
 o->age = ++d->age;
 info->drawn = 1;
 info->area = area;
 return area;
}

static int pgs_compose(struct pgs_decoder *d) {
 struct pgs_frame *f = &d->frame;
 const struct pgs_pcs *pcs = &d->pcs;
 unsigned i;
 int size_changed, palette_only;
 if (!d->in_ds) {
  if (d->skip_ds) { d->skip_ds = 0; d->stats.ds_skipped++; return PGS_IGNORED; }
  return pgs_ignored(d);
 }
 if (d->ods_active) pgs_finish_object(d, 0);
 d->in_ds = 0;
 size_changed = pcs->width != d->width || pcs->height != d->height;
 palette_only = pcs->palette_update && pcs->state == PGS_STATE_NORMAL && !size_changed;
 f->dirty_count = 0;
 if (palette_only) {
  for (i = 0; i < d->prev_count; i++) pgs_add_dirty(f, d->prev_area[i]);
  f->pixels_changed = 0;
  f->size_changed = 0;
 } else {
  struct pgs_rect area[PGS_MAX_COMP_OBJECTS];
  unsigned drawn = 0;
  uint16_t old_w = d->width, old_h = d->height;
  int had_area = d->prev_count != 0;
  if (size_changed) {
   struct pgs_rect all = {0, 0, PGS_MAX_WIDTH, PGS_MAX_HEIGHT};
   pgs_fill_rect(d, all);
  } else
   for (i = 0; i < d->prev_count; i++) {
    pgs_fill_rect(d, d->prev_area[i]);
    pgs_add_dirty(f, d->prev_area[i]);
   }
  d->width = pcs->width;
  d->height = pcs->height;
  f->object_count = pcs->count;
  for (i = 0; i < pcs->count; i++) {
   const struct pgs_comp *c = &pcs->obj[i];
   struct pgs_object_info *info = &f->objects[i];
   struct pgs_rect a;
   pgs_zero(info, sizeof *info);
   info->object_id = c->object_id;
   info->window_id = c->window_id;
   info->x = c->x;
   info->y = c->y;
   info->forced = (uint8_t)((c->flags & 0x40) != 0);
   info->cropped = (uint8_t)((c->flags & 0x80) != 0);
   info->crop = c->crop;
   a = pgs_draw(d, c, info);
   if (a.w && a.h) {
    area[drawn++] = a;
    if (!size_changed) pgs_add_dirty(f, a);
   }
  }
  if (size_changed) {
   /* both sizes: a smaller canvas leaves old pixels outside the new one */
   f->dirty[0].x = 0; f->dirty[0].y = 0;
   f->dirty[0].w = d->width > old_w ? d->width : old_w;
   f->dirty[0].h = d->height > old_h ? d->height : old_h;
   f->dirty_count = 1;
  }
  for (i = 0; i < drawn; i++) d->prev_area[i] = area[i];
  d->prev_count = (uint8_t)drawn;
  f->window_count = d->window_count;
  for (i = 0; i < d->window_count; i++) f->windows[i] = d->windows[i];
  /* empty -> empty changes no pixel */
  f->pixels_changed = (uint8_t)(size_changed || had_area || drawn);
  f->size_changed = (uint8_t)size_changed;
  d->shown = *pcs;
 }
 pgs_set_frame_palette(d, pcs->palette_id);
 f->forced = 0;
 for (i = 0; i < d->shown.count; i++)
  if (d->shown.obj[i].flags & 0x40) f->forced = 1;
 f->empty = (uint8_t)(d->prev_count == 0);
 f->pts = pcs->pts;
 f->width = d->width;
 f->height = d->height;
 f->composition_number = pcs->number;
 f->composition_state = pcs->state;
 f->frame_rate = pcs->frame_rate;
 f->serial++;
 d->stats.frames++;
 return PGS_FRAME;
}

PGS_API int pgs_decoder_segment(struct pgs_decoder *d, const struct pgs_segment *s) {
 if (!d || !d->canvas || !s || (!s->data && s->size)) return PGS_ERR_ARG;
 d->stats.segments++;
 if (s->type == PGS_SEG_PCS) return pgs_parse_pcs(d, s->data, s->size, s->pts);
 if (s->type == PGS_SEG_END) return pgs_compose(d);
 if (s->type != PGS_SEG_WDS && s->type != PGS_SEG_PDS && s->type != PGS_SEG_ODS) return pgs_ignored(d);
 if (d->skip_ds) return PGS_IGNORED;
 if (!d->in_ds) return pgs_ignored(d);
 if (s->type == PGS_SEG_WDS) return pgs_parse_wds(d, s->data, s->size);
 if (s->type == PGS_SEG_PDS) return pgs_parse_pds(d, s->data, s->size);
 return pgs_parse_ods(d, s->data, s->size);
}

/* ------------------------------------------------------------- colour */
/* 65536 * (255/219) and 65536 * (255/224) * matrix terms, rounded. */
static uint8_t pgs_clamp_fix(int32_t v) {
 if (v <= -32768) return 0;
 v = (v + 32768) >> 16;
 return (uint8_t)(v > 255 ? 255 : v);
}

PGS_API uint32_t pgs_ycbcra_to_argb32(struct pgs_ycbcra c, int matrix) {
 int32_t y = 76309 * ((int32_t)c.y - 16), cb = (int32_t)c.cb - 128, cr = (int32_t)c.cr - 128;
 int32_t rcr, gcb, gcr, bcb;
 if (matrix == PGS_MATRIX_BT601) { rcr = 104597; gcb = 25675; gcr = 53279; bcb = 132201; }
 else { rcr = 117489; gcb = 13975; gcr = 34925; bcb = 138438; }
 return ((uint32_t)c.a << 24) | ((uint32_t)pgs_clamp_fix(y + rcr * cr) << 16) |
        ((uint32_t)pgs_clamp_fix(y - gcb * cb - gcr * cr) << 8) | pgs_clamp_fix(y + bcb * cb);
}

PGS_API void pgs_palette_to_argb32(const struct pgs_ycbcra *palette, uint32_t *argb, int matrix) {
 unsigned i;
 if (!palette || !argb) return;
 for (i = 0; i < 256; i++) argb[i] = pgs_ycbcra_to_argb32(palette[i], matrix);
}

PGS_API int pgs_matrix_for_size(uint16_t width, uint16_t height) {
 (void)width;
 return height <= 576 ? PGS_MATRIX_BT601 : PGS_MATRIX_BT709;
}
