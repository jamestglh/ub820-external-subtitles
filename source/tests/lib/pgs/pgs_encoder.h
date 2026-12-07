/* Minimal PGS (.sup) writer for libpgs tests: builds display sets from
 * LUT8 images. Test-only; independent of the decoder in lib/pgs. */
#ifndef UB_TEST_PGS_ENCODER_H
#define UB_TEST_PGS_ENCODER_H
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct tbuf { uint8_t *p; size_t n, cap; };
static void tb_put(struct tbuf *b, const void *src, size_t n) {
 if (b->n + n > b->cap) {
  size_t cap = b->cap ? b->cap : 4096;
  while (cap < b->n + n) cap *= 2;
  b->p = realloc(b->p, cap);
  assert(b->p);
  b->cap = cap;
 }
 if (n) memcpy(b->p + b->n, src, n);
 b->n += n;
}
static void tb_u8(struct tbuf *b, unsigned v) { uint8_t c = (uint8_t)v; tb_put(b, &c, 1); }
static void tb_u16(struct tbuf *b, unsigned v) { tb_u8(b, v >> 8); tb_u8(b, v); }
static void tb_u24(struct tbuf *b, uint32_t v) { tb_u8(b, v >> 16); tb_u8(b, v >> 8); tb_u8(b, v); }
static void tb_u32(struct tbuf *b, uint32_t v) { tb_u16(b, v >> 16); tb_u16(b, v & 0xffff); }
static void tb_free(struct tbuf *b) { free(b->p); b->p = 0; b->n = b->cap = 0; }

static void t_segment(struct tbuf *out, uint8_t type, uint32_t pts, const uint8_t *payload, size_t len) {
 assert(len <= 65535);
 tb_put(out, "PG", 2);
 tb_u32(out, pts);
 tb_u32(out, pts ? pts - 1 : 0);   /* DTS is not used by the decoder */
 tb_u8(out, type);
 tb_u16(out, (unsigned)len);
 tb_put(out, payload, len);
}

struct timg { uint16_t w, h; uint8_t *px; };

enum { T_RLE_CANONICAL = 0, T_RLE_LONG = 1 };
static void t_run(struct tbuf *o, uint8_t color, unsigned len, int variant) {
 while (len) {
  unsigned l = len > 16383 ? 16383 : len;
  if (color && l <= 2 && variant == T_RLE_CANONICAL) { while (l--) { tb_u8(o, color); len--; } continue; }
  if (!color) {
   if (l <= 63 && variant == T_RLE_CANONICAL) { tb_u8(o, 0); tb_u8(o, l); }
   else { tb_u8(o, 0); tb_u8(o, 0x40 | (l >> 8)); tb_u8(o, l & 0xff); }
  } else if (l <= 63 && variant == T_RLE_CANONICAL) { tb_u8(o, 0); tb_u8(o, 0x80 | l); tb_u8(o, color); }
  else { tb_u8(o, 0); tb_u8(o, 0xc0 | (l >> 8)); tb_u8(o, l & 0xff); tb_u8(o, color); }
  len -= l;
 }
}
static void t_rle(const struct timg *img, struct tbuf *o, int variant) {
 unsigned x, y;
 for (y = 0; y < img->h; y++) {
  const uint8_t *row = img->px + (size_t)y * img->w;
  for (x = 0; x < img->w;) {
   unsigned e = x + 1;
   while (e < img->w && row[e] == row[x]) e++;
   t_run(o, row[x], e - x, variant);
   x = e;
  }
  tb_u8(o, 0); tb_u8(o, 0);
 }
}

struct tcomp { uint16_t obj, x, y; uint8_t win, forced, cropped; uint16_t cx, cy, cw, ch; };
struct twin { uint8_t id; uint16_t x, y, w, h; };
struct tpal { uint8_t idx, y, cr, cb, a; };
struct tobj { uint16_t id; uint8_t version; const struct timg *img; int variant; };
struct tds {
 uint32_t pts;
 uint16_t w, h, number;
 uint8_t state, pal_update, pal_id;
 int ncomp; struct tcomp comp[4];
 int nwin; struct twin win[3];          /* nwin < 0: no WDS */
 int has_pds; uint8_t pds_id; int npal; const struct tpal *pal;
 int nobj; struct tobj obj[4];
 int no_end;
};

/* Encoded ODS fragments of one object. */
static void t_ods(struct tbuf *out, uint32_t pts, const struct tobj *ob) {
 struct tbuf rle = {0}, seg = {0};
 size_t pos = 0;
 int first = 1;
 t_rle(ob->img, &rle, ob->variant);
 assert(rle.n + 4 <= 0xffffff);
 do {
  size_t room = first ? 65535 - 11 : 65535 - 4, take = rle.n - pos < room ? rle.n - pos : room;
  int last = pos + take == rle.n;
  seg.n = 0;
  tb_u16(&seg, ob->id);
  tb_u8(&seg, ob->version);
  tb_u8(&seg, (first ? 0x80 : 0) | (last ? 0x40 : 0));
  if (first) { tb_u24(&seg, (uint32_t)rle.n + 4); tb_u16(&seg, ob->img->w); tb_u16(&seg, ob->img->h); }
  tb_put(&seg, rle.p + pos, take);
  t_segment(out, 0x15, pts, seg.p, seg.n);
  pos += take;
  first = 0;
 } while (pos < rle.n);
 tb_free(&rle);
 tb_free(&seg);
}

static size_t t_ds(struct tbuf *out, const struct tds *ds) {
 struct tbuf s = {0};
 size_t start = out->n;
 int i;
 tb_u16(&s, ds->w); tb_u16(&s, ds->h); tb_u8(&s, 0x10);
 tb_u16(&s, ds->number); tb_u8(&s, ds->state);
 tb_u8(&s, ds->pal_update ? 0x80 : 0); tb_u8(&s, ds->pal_id); tb_u8(&s, ds->ncomp);
 for (i = 0; i < ds->ncomp; i++) {
  const struct tcomp *c = &ds->comp[i];
  tb_u16(&s, c->obj); tb_u8(&s, c->win);
  tb_u8(&s, (c->cropped ? 0x80 : 0) | (c->forced ? 0x40 : 0));
  tb_u16(&s, c->x); tb_u16(&s, c->y);
  if (c->cropped) { tb_u16(&s, c->cx); tb_u16(&s, c->cy); tb_u16(&s, c->cw); tb_u16(&s, c->ch); }
 }
 t_segment(out, 0x16, ds->pts, s.p, s.n);
 if (ds->nwin >= 0) {
  s.n = 0;
  tb_u8(&s, ds->nwin);
  for (i = 0; i < ds->nwin; i++) {
   tb_u8(&s, ds->win[i].id);
   tb_u16(&s, ds->win[i].x); tb_u16(&s, ds->win[i].y);
   tb_u16(&s, ds->win[i].w); tb_u16(&s, ds->win[i].h);
  }
  t_segment(out, 0x17, ds->pts, s.p, s.n);
 }
 if (ds->has_pds) {
  s.n = 0;
  tb_u8(&s, ds->pds_id); tb_u8(&s, 0);
  for (i = 0; i < ds->npal; i++) {
   tb_u8(&s, ds->pal[i].idx); tb_u8(&s, ds->pal[i].y); tb_u8(&s, ds->pal[i].cr);
   tb_u8(&s, ds->pal[i].cb); tb_u8(&s, ds->pal[i].a);
  }
  t_segment(out, 0x14, ds->pts, s.p, s.n);
 }
 for (i = 0; i < ds->nobj; i++) t_ods(out, ds->pts, &ds->obj[i]);
 if (!ds->no_end) t_segment(out, 0x80, ds->pts, 0, 0);
 tb_free(&s);
 return start;
}
#endif
