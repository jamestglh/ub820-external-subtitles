/* libubsubtext: the engine and the ABI 1 function table (ub_subtext.h). The only exported symbol is ub_subtext_get_api.
 *
 * Every entry checks its handles and the size field of every structure it is given,
 * writes its outputs only after its inputs are known good (outputs are cleared first
 * where the header says so), and allocates only from the engine heap. A style Classic
 * draws (classic_style) is drawn bit-exact by st_classic.c; every other style by the
 * styled path (st_styled.c) on the bundled FreeType, which falls
 * back to Classic when its font cannot be used. */
#include "st_internal.h"
#include "lib/subtext/include/ub_subtext_sniff.h"
#include <string.h>

#define ST_MAX_FONTS 16
#define ST_MAX_FALLBACKS 8

struct st_efont {
 struct st_font f;               /* f.id == 0: free slot */
 char family[ST_FAMILY_MAX];
 uint32_t refs;
 uint32_t weight, italic;        /* the face's own (bundled FreeType): synthetic styles add only what it lacks */
 struct st_fw *fw;
 struct st_ftface *ftf;
};
struct ub_st_engine {
 struct st_heap heap;            /* first: the engine block itself is charged to it */
 struct ub_st_host host;
 struct ub_st_limits lim;
 struct st_gcache cache;
 struct st_ft *ft;               /* bundled FreeType, created on first use */
 struct st_efont font[ST_MAX_FONTS];
 uint32_t next_font, fallback[ST_MAX_FALLBACKS], fallbacks, next_subs, backend_classic;
 uint32_t styled_layouts, styled_fallbacks, said;   /* said: fail-safe reasons already logged */
 struct { uint32_t generation, style, cue, pos; } warm;   /* style: fingerprint of the style warmed */
};
struct ub_st_style {
 struct ub_st_engine *e;
 struct st_style_vals v;
 struct ub_st_native_attrs a;
 uint32_t profile;
 int preset_known;
};
/* the canvas of a layout (ABI 1.1 options; the screen by default) */
struct st_canvas { int32_t w, h; struct ub_st_rect pic; uint32_t scale_q16, flags; };
/* the cues a layout shows, in key order (copied after the layout block): what layout_restyle
 * lays out again under the new style's rules */
struct st_lcues { uint32_t n, off[ST_STYLED_CUES], len[ST_STYLED_CUES]; uint8_t *text; };
struct ub_st_layout {
 struct ub_st_engine *e;
 struct st_efont *font[ST_STYLED_FONTS];   /* pinned (refs) while the layout lives; Classic: [0] */
 uint32_t nfonts;
 struct st_styled *sty;          /* the styled path; NULL: Classic (f, paint) */
 struct st_classic_frame f;
 struct st_classic_paint paint;
 struct st_canvas cv;            /* what it was made for (layout_restyle) */
 struct st_style_vals v;
 struct ub_st_native_attrs a;
 struct st_lcues cues;
};

static void say(struct ub_st_engine *e, int level, const char *line) { if (e->host.log) e->host.log(e->host.ctx, level, line); }

/* ---------------------------------------------------------------- engine */
static int engine_create(const struct ub_st_host *host, const struct ub_st_limits *lim, struct ub_st_engine **out) {
 struct st_heap boot;
 struct ub_st_engine *e;
 struct ub_st_limits L;
 int rc;
 if (!out) return UB_ST_EINVAL;
 *out = 0;
 if ((host && host->size < offsetof(struct ub_st_host, resolve)) || (lim && lim->size < offsetof(struct ub_st_limits, max_font_bytes)))
  return UB_ST_EINVAL;
 memset(&L, 0, sizeof L);
 if (lim) memcpy(&L, lim, lim->size < sizeof L ? lim->size : sizeof L);
 L.size = sizeof L;
 if (!L.heap_bytes) L.heap_bytes = 8u << 20;
 if (!L.glyph_cache_bytes) L.glyph_cache_bytes = 1u << 20;
 if (!L.max_file_bytes) L.max_file_bytes = 4u << 20;
 if (!L.max_cues) L.max_cues = 200000;
 if (!L.max_font_bytes) L.max_font_bytes = 4u << 20;
 if (!L.freetype_bytes) L.freetype_bytes = 2u << 20;
 if (L.heap_bytes < (256u << 10) || L.heap_bytes > (1u << 30) || L.glyph_cache_bytes > L.heap_bytes / 2 || L.freetype_bytes > L.heap_bytes ||
     L.max_font_bytes > L.heap_bytes || L.max_file_bytes > L.heap_bytes)
  return UB_ST_EINVAL;
 boot.cap = L.heap_bytes; boot.used = boot.peak = 0;
 if (!(e = st_alloc(&boot, sizeof *e))) return UB_ST_ENOMEM;
 e->heap = boot;
 if (host) memcpy(&e->host, host, host->size < sizeof e->host ? host->size : sizeof e->host);
 e->host.size = sizeof e->host;
 e->lim = L;
 e->next_font = 1; e->next_subs = 1;
 if ((rc = st_gcache_init(&e->cache, &e->heap, L.glyph_cache_bytes))) { struct st_heap h = e->heap; st_free(&h, e); return rc; }
 *out = e;
 return 0;
}

static void font_release(struct ub_st_engine *e, struct st_efont *f) {
 st_gcache_drop_font(&e->cache, f->f.id);
 if (f->fw) st_fw_close(f->fw);
 if (f->ftf) st_ft_face_close(f->ftf);
 memset(f, 0, sizeof *f);
}

static void engine_destroy(struct ub_st_engine *e) {
 struct st_heap h;
 uint32_t i;
 if (!e) return;
 for (i = 0; i < ST_MAX_FONTS; i++) if (e->font[i].f.id) font_release(e, &e->font[i]);
 st_gcache_release(&e->cache);
 st_ft_close(e->ft);
 h = e->heap;
 st_free(&h, e);
}

static int engine_stats(struct ub_st_engine *e, struct ub_st_stats *s) {
 uint32_t size, i;
 if (!e || !s || s->size < offsetof(struct ub_st_stats, freetype_used)) return UB_ST_EINVAL;
 size = s->size < sizeof *s ? s->size : (uint32_t)sizeof *s;
 {
  struct ub_st_stats t;
  memset(&t, 0, sizeof t);
  t.size = size;
  t.heap_used = e->heap.used; t.heap_peak = e->heap.peak; t.cache_used = e->cache.bytes;
  t.cache_hits = e->cache.hits; t.cache_misses = e->cache.misses; t.backend_classic = e->backend_classic;
  t.freetype_used = st_ft_memory_used(e->ft); t.cache_evictions = e->cache.evictions;
  t.styled_layouts = e->styled_layouts; t.styled_fallbacks = e->styled_fallbacks;
  for (i = 0; i < ST_MAX_FONTS; i++) t.fonts += e->font[i].f.id != 0;
  memcpy(s, &t, size);
 }
 return 0;
}

/* ----------------------------------------------------------------- fonts */
static int opts_ok(const struct ub_st_font_opts *o) {
 return !o || (o->size >= offsetof(struct ub_st_font_opts, family) && o->backend <= UB_ST_BACKEND_AUTO_CLASSIC && !(o->flags & ~UB_ST_FONT_BORROW));
}
static struct st_efont *slot_new(struct ub_st_engine *e) {
 uint32_t i;
 for (i = 0; i < ST_MAX_FONTS; i++) if (!e->font[i].f.id) return &e->font[i];
 return 0;
}
static struct st_efont *font_by_id(struct ub_st_engine *e, uint32_t id) {
 uint32_t i;
 if (!id) return 0;
 for (i = 0; i < ST_MAX_FONTS; i++) if (e->font[i].f.id == id) return &e->font[i];
 return 0;
}
static void set_family(struct st_efont *f, const struct ub_st_font_opts *o) {
 const char *s = o && o->size >= sizeof *o ? o->family : 0;
 size_t n = s ? strlen(s) : 0;
 if (n >= sizeof f->family) n = 0;               /* a name that long is not a style family */
 memcpy(f->family, s ? s : "", n); f->family[n] = 0;
}
static int ensure_ft(struct ub_st_engine *e) {
 return e->ft ? 0 : st_ft_open(&e->heap, e->lim.freetype_bytes, &e->ft);
}
static int finish_font(struct ub_st_engine *e, struct st_efont *f, uint32_t backend, const struct ub_st_font_opts *o, uint32_t *id) {
 f->f.id = e->next_font++;
 f->f.backend = backend;
 f->f.ops = backend == UB_ST_BACKEND_FW2311 ? &st_fw_ops : &st_ft_ops;
 f->f.face = backend == UB_ST_BACKEND_FW2311 ? (void *)f->fw : (void *)f->ftf;
 f->weight = 400; f->italic = 0;
 if (f->ftf) {
  struct ub_st_font_info info;
  memset(&info, 0, sizeof info); info.size = sizeof info;
  if (!st_ft_face_info(f->ftf, &info)) { f->weight = info.weight ? info.weight : 400; f->italic = info.flags & 1u; }
 }
 set_family(f, o);
 *id = f->f.id;
 return 0;
}

static int font_add_path(struct ub_st_engine *e, const char *path, const struct ub_st_font_opts *o, uint32_t *id) {
 struct st_efont *f;
 uint32_t backend = o ? o->backend : UB_ST_BACKEND_AUTO, face = o ? o->face_index : 0, n;
 uint8_t *data;
 int rc;
 if (id) *id = 0;
 if (!e || !path || !id || !opts_ok(o) || (o && o->flags)) return UB_ST_EINVAL;   /* BORROW: memory only */
 if (!(f = slot_new(e))) return UB_ST_ELIMIT;
 if (backend == UB_ST_BACKEND_FW2311 || backend == UB_ST_BACKEND_AUTO_CLASSIC) {
  rc = e->host.resolve && !face ? st_fw_open(&e->heap, e->host.resolve, e->host.ctx, path, &f->fw) : UB_ST_EBACKEND;
  if (!rc) return finish_font(e, f, UB_ST_BACKEND_FW2311, o, id);
  if (backend == UB_ST_BACKEND_FW2311) return rc;
 }
 if ((rc = ensure_ft(e))) return rc;
 if ((rc = st_read_file(&e->heap, path, e->lim.max_font_bytes, &data, &n))) return rc;
 if ((rc = st_ft_face_adopt(e->ft, data, n, face, &f->ftf))) return rc;
 return finish_font(e, f, UB_ST_BACKEND_FT213, o, id);
}

static int font_add_memory(struct ub_st_engine *e, const void *data, uint32_t n, const struct ub_st_font_opts *o, uint32_t *id) {
 struct st_efont *f;
 int rc;
 if (id) *id = 0;
 if (!e || !data || !id || !opts_ok(o)) return UB_ST_EINVAL;
 if (o && o->backend == UB_ST_BACKEND_FW2311) return UB_ST_EBACKEND;   /* the player's FreeType opens paths only */
 if (n > e->lim.max_font_bytes) return UB_ST_ELIMIT;
 if (!(f = slot_new(e))) return UB_ST_ELIMIT;
 if ((rc = ensure_ft(e))) return rc;
 rc = o && (o->flags & UB_ST_FONT_BORROW) ? st_ft_face_borrow(e->ft, data, n, o->face_index, &f->ftf)
                                         : st_ft_face_open(e->ft, data, n, o ? o->face_index : 0, &f->ftf);
 if (rc) return rc;
 return finish_font(e, f, UB_ST_BACKEND_FT213, o, id);
}

static int font_remove(struct ub_st_engine *e, uint32_t id) {
 struct st_efont *f;
 uint32_t i, k;
 if (!e || !(f = font_by_id(e, id))) return UB_ST_EINVAL;
 if (f->refs) return UB_ST_EBUSY;
 for (i = k = 0; i < e->fallbacks; i++) if (e->fallback[i] != id) e->fallback[k++] = e->fallback[i];
 e->fallbacks = k;
 font_release(e, f);
 return 0;
}

static int font_set_fallbacks(struct ub_st_engine *e, const uint32_t *ids, uint32_t n) {
 uint32_t i;
 if (!e || n > ST_MAX_FALLBACKS || (n && !ids)) return UB_ST_EINVAL;
 for (i = 0; i < n; i++) if (!font_by_id(e, ids[i])) return UB_ST_EINVAL;
 if (n) memcpy(e->fallback, ids, n * sizeof *ids);
 e->fallbacks = n;
 return 0;
}

static int font_query_info(struct ub_st_engine *e, uint32_t id, struct ub_st_font_info *info) {
 static const uint16_t pl[18] = {0x105, 0x107, 0x119, 0x142, 0x144, 0xF3, 0x15B, 0x17A, 0x17C,
                                 0x104, 0x106, 0x118, 0x141, 0x143, 0xD3, 0x15A, 0x179, 0x17B};
 struct st_efont *f;
 int a = 0, b = 0, c = 0, rc;
 uint32_t size, i;
 if (!e || !info || info->size < sizeof *info || !(f = font_by_id(e, id))) return UB_ST_EINVAL;
 if (f->ftf) {
  if ((rc = st_ft_face_info(f->ftf, info))) return rc;
  st_ft_version(e->ft, &a, &b, &c);
 } else {
  size = info->size;
  memset(info, 0, sizeof *info);
  info->size = size;
  memcpy(info->family, f->family, sizeof f->family < sizeof info->family ? sizeof f->family : sizeof info->family);
  info->family[sizeof info->family - 1] = 0;
  info->weight = info->wght_min = info->wght_max = 400;
  for (i = 0; i < 18; i++) if (f->f.ops->has_glyph(f->f.face, pl[i])) info->polish_mask |= 1u << i;
  info->backend = UB_ST_BACKEND_FW2311;
  st_fw_version(f->fw, &a, &b, &c);
 }
 info->backend_version = (uint32_t)a << 16 | (uint32_t)b << 8 | (uint32_t)c;
 return 0;
}

/* ----------------------------------------------------------------- style */
static int style_doc_parse(struct ub_st_engine *e, const char *text, uint32_t n, struct ub_st_style_doc **doc, struct ub_st_diag *d) {
 if (doc) *doc = 0;
 if (!e || !doc || (d && d->size < sizeof *d)) return UB_ST_EINVAL;
 return st_doc_parse(&e->heap, text, n, doc, d);
}

static int style_resolve(struct ub_st_engine *e, const struct ub_st_style_doc *doc, uint32_t profile,
                         const struct ub_st_native_attrs *a, struct ub_st_style **out) {
 struct ub_st_style *s;
 if (out) *out = 0;
 if (!e || !out || profile >= UB_ST_PROFILES || !a || a->size < sizeof *a) return UB_ST_EINVAL;
 if (a->size_step < 0 || a->size_step > 2 || a->font_percent < 10 || a->font_percent > 400 || a->text_level < 0 ||
     a->text_level > 255)
  return UB_ST_EINVAL;
 if (!(s = st_alloc(&e->heap, sizeof *s))) return UB_ST_ENOMEM;
 s->e = e; s->profile = profile; s->a = *a;
 st_doc_effective(doc, profile, &s->v, &s->preset_known);
 if (!s->preset_known) say(e, 1, "subtext: unknown preset in subtitle_style.cfg, Classic used");
 *out = s;
 return 0;
}
static void style_free(struct ub_st_style *s) { if (s) st_free(&s->e->heap, s); }

/* ------------------------------------------------------------- subtitles */
static int subs_parse(struct ub_st_engine *e, const void *bytes, uint32_t n, const struct ub_st_parse_opts *o,
                      struct ub_st_subs **out, struct ub_st_parse_report *rep) {
 struct st_parse_limits lim;
 struct ub_st_subs *s;
 uint32_t enc, conf, bom, format;
 int rc;
 if (out) *out = 0;
 uint32_t forced = o && o->size >= offsetof(struct ub_st_parse_opts, encoding) + sizeof o->encoding ? o->encoding : 0;
 if (!e || !out || (n && !bytes) || (o && o->size < offsetof(struct ub_st_parse_opts, encoding)) || (rep && rep->size < offsetof(struct ub_st_parse_report, format))) return UB_ST_EINVAL;
 if (o && o->format > UB_ST_FORMAT_TMPLAYER) return UB_ST_ENOTIMPL;
 if (forced >= UB_ST_ENC_COUNT) return UB_ST_EINVAL;
 if (n > e->lim.max_file_bytes) return UB_ST_ELIMIT;
 enc = st_detect(bytes, n, o ? o->charcode : 0, &conf, &bom);
 if (forced) {                       /* the caller's choice; only a BOM of that encoding is skipped */
  if (enc != forced) bom = 0;
  enc = forced; conf = 100;
 }
 if (rep) { rep->encoding = enc; rep->confidence = conf; rep->bom = bom; }   /* also when the parse then fails */
 if (enc == UB_ST_ENC_UNSUPPORTED) return UB_ST_EFORMAT;
 /* Memory (a 4 MiB file on the 24 MiB heap the player gives, with its fonts, glyph cache,
  * the slots' layouts and, during a re-read, the old cues): the file is read in place a
  * line at a time, never decoded as a whole; the cue array and the text are as large as
  * the parse's first pass found them (st_subs_build); the sort is in place. */
 if (!(s = st_alloc(&e->heap, sizeof *s))) return UB_ST_ENOMEM;
 lim.max_cues = e->lim.max_cues; lim.max_cue_bytes = 4096; lim.max_lines = ST_CLASSIC_MAX_LINES; lim.max_line_bytes = 8192;
 /* the format: the caller's, else the file's (ub_st_sniff: the recogniser a listing uses
  * too); a file it does not recognise is read as SRT, what every .srt always was */
 format = o && o->format ? o->format : n ? ub_st_sniff((const uint8_t *)bytes, n, 1) : UB_ST_FORMAT_NONE;
 if (format == UB_ST_FORMAT_NONE) format = UB_ST_FORMAT_SRT;
 rc = st_subs_build(&e->heap, format, (const uint8_t *)bytes + bom, n - bom, enc, &lim, s);
 if (!rc && (rc = st_subs_index(s))) st_subs_release(s);
 if (rc) { st_free(&e->heap, s); return rc; }
 s->report.encoding = enc; s->report.confidence = conf; s->report.bom = bom; s->report.format = format;
 s->generation = e->next_subs++;
 if (!e->next_subs) e->next_subs = 1;
 if (rep) { uint32_t size = rep->size < sizeof *rep ? rep->size : (uint32_t)sizeof *rep; memcpy(rep, &s->report, size); rep->size = size; }
 *out = s;
 return 0;
}
static void subs_free(struct ub_st_subs *s) {
 struct st_heap *h;
 if (!s) return;
 h = s->heap;
 st_subs_release(s);
 st_free(h, s);
}
static int subs_at(const struct ub_st_subs *s, int64_t t, struct ub_st_frame_key *key, int64_t *next) {
 uint32_t size;
 if (!s || !key || key->size < sizeof *key) return UB_ST_EINVAL;
 size = key->size;
 memset(key, 0, sizeof *key);
 key->size = size;
 key->n = st_subs_at(s, t, key->cue, 8, next);
 key->generation = s->generation;
 return 0;
}
static int subs_cue(const struct ub_st_subs *s, uint32_t i, struct ub_st_cue_view *v) {
 if (!s || !v || v->size < sizeof *v || i >= s->n) return UB_ST_EINVAL;
 v->start90k = s->cue[i].start90k; v->end90k = s->cue[i].end90k;
 v->utf8 = (const char *)s->text + s->cue[i].text; v->bytes = s->cue[i].bytes;
 v->number = s->cue[i].number; v->order = s->cue[i].order;
 return 0;
}

/* ---------------------------------------------------------------- layout */
/* Classic draws a style only when every value it would show differently is the Classic
 * preset's: anything else is not implemented and refused, never approximated.
 * Rule per key, so a key added later is refused until someone decides otherwise:
 * - what Classic draws may differ: font family, text colour, brightness, outline colour,
 *   the backend;
 * - settings of a feature that is off cannot show: shadow.* and box.* while disabled,
 *   font.size with the native size, anchor, margins and width under the native geometry;
 * - every other key must have its Classic value. */
static int classic_inert(const struct st_style_vals *v, uint32_t k) {
 if (k == ST_K_RULES_OVERLAP) return 1;   /* every look stacks overlapping cues: the key changes nothing */
 if (k >= ST_K_SHADOW_COLOR && k <= ST_K_SHADOW_BLUR) return !v->v[ST_K_SHADOW_ENABLED];
 if (k >= ST_K_BOX_MODE && k <= ST_K_BOX_RADIUS) return !v->v[ST_K_BOX_ENABLED];
 if (k == ST_K_FONT_SIZE) return v->v[ST_K_FONT_SIZE_MODE] == 0;
 if (k == ST_K_LAYOUT_ANCHOR || k == ST_K_LAYOUT_MARGIN_L || k == ST_K_LAYOUT_MARGIN_R || k == ST_K_LAYOUT_MARGIN_V ||
     k == ST_K_LAYOUT_MAX_WIDTH)
  return v->v[ST_K_LAYOUT_GEOMETRY] == 0;
 return 0;
}
static int classic_style(const struct ub_st_style *s) {
 struct st_style_vals c;
 uint32_t k;
 st_style_preset_vals(0, &c);
 for (k = 0; k < ST_STYLE_KEYS; k++) {
  if (k == ST_K_FONT_FAMILY || k == ST_K_TEXT_COLOR || k == ST_K_TEXT_BRIGHTNESS || k == ST_K_OUTLINE_COLOR ||
      k == ST_K_RENDER_BACKEND || classic_inert(&s->v, k))
   continue;
  if (s->v.v[k] != c.v[k]) return 0;
 }
 return 1;
}
/* The font of a Classic style: its family, from the backend the style asks for
 * (auto_classic: the player's own FreeType when the host gave it, else the bundled one). */
static struct st_efont *style_font(struct ub_st_engine *e, const struct ub_st_style *s) {
 static const uint32_t order[4][2] = {{UB_ST_BACKEND_FT213, UB_ST_BACKEND_FW2311}, {UB_ST_BACKEND_FW2311, 0},
                                      {UB_ST_BACKEND_FT213, 0}, {UB_ST_BACKEND_FW2311, UB_ST_BACKEND_FT213}};
 uint32_t pass, i, want = (uint32_t)s->v.v[ST_K_RENDER_BACKEND];
 for (pass = 0; pass < 2; pass++) {
  if (!order[want][pass]) break;
  for (i = 0; i < ST_MAX_FONTS; i++)
   if (e->font[i].f.id && e->font[i].f.backend == order[want][pass] && !strcmp(e->font[i].family, s->v.family)) return &e->font[i];
 }
 return 0;
}
/* The fonts of a styled layout, always on the bundled FreeType (no bytecode interpreter,
 * capped memory). [0]: the style's family, else the first of the fallback chain, else any
 * bundled font; then the fallback chain in order, for characters [0] lacks. 0: none, and
 * the caller shows Classic. */
static uint32_t styled_fonts(struct ub_st_engine *e, const struct ub_st_style *s, struct st_efont **list) {
 uint32_t i, k, n = 0, j;
 for (i = 0; i < ST_MAX_FONTS && !n; i++)
  if (e->font[i].f.id && e->font[i].f.backend == UB_ST_BACKEND_FT213 && !strcmp(e->font[i].family, s->v.family)) list[n++] = &e->font[i];
 for (k = 0; k < e->fallbacks && n < ST_STYLED_FONTS; k++)
  for (i = 0; i < ST_MAX_FONTS; i++)
   if (e->font[i].f.id && e->font[i].f.id == e->fallback[k] && e->font[i].f.backend == UB_ST_BACKEND_FT213) {
    for (j = 0; j < n && list[j] != &e->font[i]; j++) {}
    if (j == n) list[n++] = &e->font[i];
   }
 for (i = 0; i < ST_MAX_FONTS && !n; i++)
  if (e->font[i].f.id && e->font[i].f.backend == UB_ST_BACKEND_FT213) list[n++] = &e->font[i];
 return n;
}
static uint32_t level_of(const struct ub_st_style *s) {
 int32_t b = s->v.v[ST_K_TEXT_BRIGHTNESS];
 return b < 0 ? (uint32_t)s->a.text_level : (uint32_t)(b * 255 + 50) / 100;
}

/* ---- the canvas (ABI 1.1 layout options) ---- */
static int canvas_of(const struct ub_st_layout_opts *o, struct st_canvas *c) {
 c->w = 1920; c->h = 1080; c->scale_q16 = 65536; c->flags = 0;
 memset(&c->pic, 0, sizeof c->pic);
 if (o) {
  if (o->size < sizeof *o || (o->flags & ~UB_ST_LAYOUT_KEEP_PLANES) || o->canvas_w < 0 || o->canvas_h < 0 || o->canvas_w > 8192 || o->canvas_h > 8192 ||
      (!o->canvas_w) != (!o->canvas_h) || o->scale_q16 > (16u << 16) || (o->scale_q16 && o->scale_q16 < (1u << 12)))
   return UB_ST_EINVAL;
  if (o->canvas_w) { c->w = o->canvas_w; c->h = o->canvas_h; }
  c->flags = o->flags;
  if (o->scale_q16) c->scale_q16 = o->scale_q16;
  if (o->picture.w || o->picture.h) {
   if (o->picture.w <= 0 || o->picture.h <= 0 || o->picture.x < 0 || o->picture.y < 0 || o->picture.w > c->w - o->picture.x ||
       o->picture.h > c->h - o->picture.y)
    return UB_ST_EINVAL;
   c->pic = o->picture;
  }
 }
 if (!c->pic.w) { c->pic.w = c->w; c->pic.h = c->h; }
 return 0;
}
static int default_canvas(const struct st_canvas *c) {
 return c->w == 1920 && c->h == 1080 && c->scale_q16 == 65536 && !c->pic.x && !c->pic.y && c->pic.w == 1920 && c->pic.h == 1080;
}
/* a style length (1/64 px at 1080 lines) on canvas c, in units of 2^(shift - 6) px (shift
 * 6: px, 3: 1/8 px, 0: 1/64 px): times canvas_h / 1080 and the scale, rounded half away from 0 */
static int32_t px_q(const struct st_canvas *c, int64_t q6, int shift) {
 int64_t v = q6 * c->h * (int64_t)c->scale_q16, d = (int64_t)1080 << (16 + shift);
 return (int32_t)(v >= 0 ? (v + d / 2) / d : -((-v + d / 2) / d));
}
static int32_t px_of(const struct st_canvas *c, int32_t q6) { return px_q(c, q6, 6); }
static int32_t len_of(const struct st_canvas *c, int32_t v, int32_t ref) {   /* LEN: px (even) or permille of ref (odd) */
 return v & 1 ? (int32_t)(((int64_t)(v >> 1) * ref + 500) / 1000) : px_of(c, v / 2);
}
static int32_t clamp(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }
static uint32_t argb_of(uint32_t rgb, int32_t pct, uint32_t level) {
 uint32_t a = (uint32_t)(pct * 255 + 50) / 100, r = ((rgb >> 16 & 255) * level + 127) / 255, g = ((rgb >> 8 & 255) * level + 127) / 255,
          b = ((rgb & 255) * level + 127) / 255;
 return a << 24 | r << 16 | g << 8 | b;
}
/* The 45 keys (and the player's attributes) as the parameters of one styled layout on
 * canvas c, with font f (its own weight and slant: synthetic bold for 200 units above it,
 * slant only for an upright face). The brightness scales text and outline (as native
 * scales its grey text), not the shadow or the box. */
static void styled_params(const struct ub_st_style *s, const struct st_canvas *c, const struct st_efont *f, struct st_styled_params *p) {
 const int32_t *v = s->v.v;
 uint32_t level = level_of(s), ppem = 0;
 int32_t q;
 memset(p, 0, sizeof *p);
 p->canvas_w = c->w; p->canvas_h = c->h; p->pic = c->pic;
 p->keep_planes = (c->flags & UB_ST_LAYOUT_KEEP_PLANES) != 0;
 if (v[ST_K_FONT_SIZE_MODE] == 0) {   /* native: the Classic size of the player's settings */
  if (st_classic_ppem(s->a.size_step, s->a.font_percent, &ppem)) ppem = 63;
  q = px_of(c, (int32_t)ppem * 64);
 } else q = px_of(c, v[ST_K_FONT_SIZE]);
 p->ppem = (uint32_t)clamp(q, 4, 512);
 p->gflags = (v[ST_K_RENDER_HINTING] == 0 ? ST_GLYPH_HINT_NATIVE : v[ST_K_RENDER_HINTING] == 1 ? ST_GLYPH_HINT_LIGHT : ST_GLYPH_HINT_NONE) |
             ST_GLYPH_PLAIN | (v[ST_K_FONT_SYNTH_BOLD] || v[ST_K_FONT_WEIGHT] >= (int32_t)(f ? f->weight : 400) + 200 ? ST_GLYPH_BOLD : 0) |
             (v[ST_K_FONT_ITALIC] && !(f && f->italic) ? ST_GLYPH_OBLIQUE : 0);
 if (v[ST_K_OUTLINE_ENABLED]) {   /* 1/8 px of this canvas; every outline.mode is the exact disc dilation */
  p->outline_r8 = (uint32_t)clamp(px_q(c, v[ST_K_OUTLINE_WIDTH], 3), 0, 255);
  p->soft_r8 = (uint32_t)clamp(px_q(c, v[ST_K_OUTLINE_SOFTNESS], 3), 0, 255);
 }
 p->anchor = v[ST_K_LAYOUT_ANCHOR]; p->align = v[ST_K_LAYOUT_ALIGN];
 p->wrap = v[ST_K_LAYOUT_WRAP] == 1;
 p->max_lines = v[ST_K_LAYOUT_MAX_LINES]; p->line_pct = v[ST_K_LAYOUT_LINE_SPACING];
 p->letter26 = px_q(c, v[ST_K_LAYOUT_LETTER_SPACING], 0);   /* 1/64 px is 26.6 */
 p->tags_styled = v[ST_K_RULES_TAGS] == 1;
 if (v[ST_K_LAYOUT_GEOMETRY] == 0) {   /* native-classic: the player's window on the canvas */
  struct st_classic_attrs a;
  int32_t wx, wy;
  a.mode = 0; a.position = s->a.position; a.size_step = s->a.size_step; a.font_percent = s->a.font_percent;
  a.bottom_align = s->a.bottom_align;
  st_classic_window(&a, &wx, &wy);
  p->win_x = (int32_t)((int64_t)wx * c->w / 1920); p->win_y = (int32_t)((int64_t)wy * c->h / 1080);
  p->win_w = (int32_t)((int64_t)ST_CLASSIC_WINDOW_W * c->w / 1920); p->win_h = (int32_t)((int64_t)ST_CLASSIC_WINDOW_H * c->h / 1080);
  if (p->win_w < 16) p->win_w = 16;
  if (p->win_h < 1) p->win_h = 1;
  p->size_step = s->a.size_step; p->bottom_align = s->a.bottom_align;
  p->anchor = 2;
 } else {
  p->honour_an = v[ST_K_RULES_TAGS] != 2;
  p->margin_l = len_of(c, v[ST_K_LAYOUT_MARGIN_L], c->pic.w); p->margin_r = len_of(c, v[ST_K_LAYOUT_MARGIN_R], c->pic.w);
  p->margin_v = len_of(c, v[ST_K_LAYOUT_MARGIN_V], c->pic.h);
  p->max_w = len_of(c, v[ST_K_LAYOUT_MAX_WIDTH], c->pic.w);
  if (p->max_w <= 0 || p->max_w > c->pic.w - p->margin_l - p->margin_r) p->max_w = c->pic.w - p->margin_l - p->margin_r;
  if (p->max_w < 16) p->max_w = 16;
 }
 p->level = level;
 p->fill = argb_of((uint32_t)v[ST_K_TEXT_COLOR], v[ST_K_TEXT_OPACITY], level);
 p->outline = argb_of((uint32_t)v[ST_K_OUTLINE_COLOR], v[ST_K_OUTLINE_OPACITY], level);
 p->shadow_on = v[ST_K_SHADOW_ENABLED];
 if (p->shadow_on) {
  p->shadow = argb_of((uint32_t)v[ST_K_SHADOW_COLOR], v[ST_K_SHADOW_OPACITY], 255);
  p->shadow_dx = px_of(c, v[ST_K_SHADOW_DX]); p->shadow_dy = px_of(c, v[ST_K_SHADOW_DY]);
  p->shadow_blur = clamp(px_of(c, v[ST_K_SHADOW_BLUR]), 0, 64);
 }
 p->box_on = v[ST_K_BOX_ENABLED];
 if (p->box_on) {
  p->box = argb_of((uint32_t)v[ST_K_BOX_COLOR], v[ST_K_BOX_OPACITY], 255);
  p->box_block = v[ST_K_BOX_MODE] == 1;
  p->pad_x = px_of(c, v[ST_K_BOX_PADDING_X]); p->pad_y = px_of(c, v[ST_K_BOX_PADDING_Y]); p->radius = px_of(c, v[ST_K_BOX_RADIUS]);
 }
}

/* ---- what separates two styles (the key classes) ---- */
static uint32_t key_class(uint32_t k) {
 switch (k) {
 case ST_K_OUTLINE_ENABLED: case ST_K_OUTLINE_MODE: case ST_K_OUTLINE_WIDTH: case ST_K_OUTLINE_SOFTNESS:
  return UB_ST_CHANGE_MASKS;
 case ST_K_SHADOW_ENABLED: case ST_K_SHADOW_DX: case ST_K_SHADOW_DY: case ST_K_SHADOW_BLUR:
 case ST_K_BOX_ENABLED: case ST_K_BOX_MODE: case ST_K_BOX_PADDING_X: case ST_K_BOX_PADDING_Y: case ST_K_BOX_RADIUS:
  return UB_ST_CHANGE_EFFECTS;
 case ST_K_TEXT_COLOR: case ST_K_TEXT_OPACITY: case ST_K_TEXT_BRIGHTNESS: case ST_K_OUTLINE_COLOR: case ST_K_OUTLINE_OPACITY:
 case ST_K_SHADOW_COLOR: case ST_K_SHADOW_OPACITY: case ST_K_BOX_COLOR: case ST_K_BOX_OPACITY:
  return UB_ST_CHANGE_PAINT;
 case ST_K_RULES_OVERLAP:   /* every look stacks overlapping cues: the key changes nothing, no class */
  return 0;
 default:   /* font.*, layout.*, render.*, text_rules.*, and any key added later until classified */
  return UB_ST_CHANGE_LAYOUT;
 }
}
static uint32_t changes(const struct st_style_vals *va, const struct ub_st_native_attrs *aa, const struct ub_st_style *b) {
 uint32_t k, m = 0;
 for (k = 0; k < ST_STYLE_KEYS; k++) if (va->v[k] != b->v.v[k]) m |= key_class(k);
 if (strcmp(va->family, b->v.family)) m |= UB_ST_CHANGE_LAYOUT;
 if (aa->size_step != b->a.size_step || aa->font_percent != b->a.font_percent || aa->position != b->a.position ||
     aa->bottom_align != b->a.bottom_align || aa->charcode != b->a.charcode)
  m |= UB_ST_CHANGE_LAYOUT;
 if (aa->text_level != b->a.text_level && (va->v[ST_K_TEXT_BRIGHTNESS] < 0 || b->v.v[ST_K_TEXT_BRIGHTNESS] < 0)) m |= UB_ST_CHANGE_PAINT;
 return m;
}
static int style_changes(const struct ub_st_style *a, const struct ub_st_style *b, uint32_t *classes) {
 if (classes) *classes = 0;
 if (!a || !b || !classes || a->e != b->e) return UB_ST_EINVAL;
 *classes = changes(&a->v, &a->a, b);
 /* Classic draws by other rules: crossing between Classic and styled is a new layout */
 if (classic_style(a) != classic_style(b)) *classes |= UB_ST_CHANGE_LAYOUT;
 return 0;
}

/* ---- layouts ---- */
/* the cues to lay out, in key order (the earliest-starting first) */
struct cue_list { const uint8_t *text[ST_STYLED_CUES]; uint32_t len[ST_STYLED_CUES]; uint32_t n; };

/* a layout block with its own copy of the cues (tags kept), for layout_restyle */
static struct ub_st_layout *layout_new(struct ub_st_engine *e, const struct ub_st_style *s, const struct cue_list *q,
                                       const struct st_canvas *c) {
 struct ub_st_layout *l;
 size_t total = 0, at = 0;
 uint32_t k;
 for (k = 0; k < q->n; k++) total += q->len[k];
 if (!(l = st_alloc(&e->heap, sizeof *l + total + 1u))) return 0;
 memset(l, 0, sizeof *l);
 l->e = e; l->cv = *c; l->v = s->v; l->a = s->a;
 l->cues.text = (uint8_t *)(l + 1); l->cues.n = q->n;
 for (k = 0; k < q->n; k++) {
  l->cues.off[k] = (uint32_t)at; l->cues.len[k] = q->len[k];
  if (q->len[k]) memcpy(l->cues.text + at, q->text[k], q->len[k]);
  at += q->len[k];
 }
 l->cues.text[at] = 0;
 return l;
}
static void cues_of(const struct ub_st_layout *l, struct cue_list *q) {
 uint32_t k;
 q->n = l->cues.n;
 for (k = 0; k < q->n; k++) { q->text[k] = l->cues.text + l->cues.off[k]; q->len[k] = l->cues.len[k]; }
}
static void pin(struct ub_st_layout *l, struct st_efont *const *f, uint32_t n) {
 uint32_t k;
 for (k = 0; k < n; k++) { l->font[k] = f[k]; f[k]->refs++; }
 l->nfonts = n;
}
/* Classic's fonts: the style's own, then the fallback chain's fonts on its backend. 0: no font. */
static uint32_t classic_fonts(struct ub_st_engine *e, const struct ub_st_style *s, struct st_efont **list) {
 uint32_t i, k, j, n = 0;
 if (!(list[0] = style_font(e, s))) return 0;
 n = 1;
 for (k = 0; k < e->fallbacks && n < ST_CLASSIC_FONTS; k++)
  for (i = 0; i < ST_MAX_FONTS; i++)
   if (e->font[i].f.id && e->font[i].f.id == e->fallback[k] && e->font[i].f.backend == list[0]->f.backend) {
    for (j = 0; j < n && list[j] != &e->font[i]; j++) {}
    if (j == n) list[n++] = &e->font[i];
   }
 return n;
}
static void layout_chain(const struct ub_st_layout *l, struct st_fchain *c) {
 uint32_t k;
 c->n = l->nfonts < ST_CLASSIC_FONTS ? l->nfonts : ST_CLASSIC_FONTS;
 for (k = 0; k < c->n; k++) c->f[k] = &l->font[k]->f;
}
/* Classic shows every visible cue of the layout (a Helper choice; stock ESL showed only
 * the earliest, ub_esl_psr_data_putData 0x23da8): one cue is native Classic bit for bit; more
 * are stacked as the lines of one cue, the earliest-starting at the bottom (the slot rule's
 * last lines) and each later one above it, as text_rules.overlap = stack places them. At most
 * ST_CLASSIC_MAX_LINES lines: a later cue that does not fit whole is left out until an
 * earlier one ends (the earliest always shows, its first lines as one cue would). */
static int classic_text(struct ub_st_engine *e, const struct ub_st_layout *l, uint32_t m, uint8_t **text, uint32_t *n) {
 uint32_t k, at = 0;
 *text = 0; *n = 0;
 if (m < 2) { *text = l->cues.n ? l->cues.text + l->cues.off[0] : l->cues.text; *n = l->cues.n ? l->cues.len[0] : 0; return 0; }
 for (k = 0; k < m; k++) *n += l->cues.len[k] + (k ? 1u : 0u);
 if (!(*text = st_alloc(&e->heap, *n ? *n : 1u))) return UB_ST_ENOMEM;
 for (k = m; k-- > 0;) {                          /* the latest first (top), the earliest last (bottom) */
  memcpy(*text + at, l->cues.text + l->cues.off[k], l->cues.len[k]); at += l->cues.len[k];
  if (k) (*text)[at++] = '\n';
 }
 return 0;
}
static int layout_classic(struct ub_st_engine *e, const struct ub_st_style *s, struct ub_st_layout *l) {
 struct st_efont *f[ST_CLASSIC_FONTS];
 struct st_fchain fc = {{0}, 0};
 struct st_classic_attrs a;
 uint32_t level, c, rgb, n, k, m, len;
 uint8_t *text;
 int rc;
 if (!(n = classic_fonts(e, s, f))) return UB_ST_ENOFONT;
 for (k = 0, fc.n = n; k < n; k++) fc.f[k] = &f[k]->f;
 a.mode = 0; a.position = s->a.position; a.size_step = s->a.size_step; a.font_percent = s->a.font_percent;
 a.bottom_align = s->a.bottom_align;
 for (m = l->cues.n;; m--) {                      /* the latest cues out while the stack is cut */
  if ((rc = classic_text(e, l, m, &text, &len))) return rc;
  rc = st_classic_layout(&e->heap, &e->cache, &fc, text, len, &a, &l->f);
  if (m > 1) st_free(&e->heap, text);
  if (rc || m <= 1 || !l->f.cut) break;
  st_classic_frame_release(&e->heap, &l->f);
 }
 if (rc) return rc;
 /* colour: each channel of text.color at the level (native: white, i.e. the grey level) */
 level = level_of(s); rgb = (uint32_t)s->v.v[ST_K_TEXT_COLOR];
 for (c = 0, l->paint.fill = 0; c < 3; c++) l->paint.fill |= ((rgb >> (8 * c) & 0xFF) * level / 255u) << (8 * c);
 l->paint.outline = (uint32_t)s->v.v[ST_K_OUTLINE_COLOR];
 pin(l, f, n);
 e->backend_classic = f[0]->f.backend;
 return 0;
}
/* A styled layout of l's cues, all of them stacked (text_rules.overlap no longer changes
 * that), composed now so frame_render is a copy. */
static int layout_styled(struct ub_st_engine *e, const struct ub_st_style *s, struct ub_st_layout *l) {
 struct st_efont *f[ST_STYLED_FONTS];
 const struct st_font *fl[ST_STYLED_FONTS];
 struct st_styled_cues sc;
 struct st_styled_params p;
 uint32_t n = styled_fonts(e, s, f), k;
 int rc;
 if (!n) return UB_ST_ENOFONT;
 for (k = 0; k < n; k++) fl[k] = &f[k]->f;
 sc.n = l->cues.n;
 for (k = 0; k < sc.n; k++) { sc.text[k] = l->cues.text + l->cues.off[k]; sc.bytes[k] = l->cues.len[k]; }
 styled_params(s, &l->cv, f[0], &p);
 st_gcache_begin(&e->cache);                 /* one epoch: every glyph stays pinned until composed */
 if ((rc = st_styled_layout(&e->heap, &e->cache, fl, n, &sc, &p, &l->sty))) return rc;
 if ((rc = st_styled_compose(l->sty, &e->cache))) { st_styled_free(l->sty); l->sty = 0; return rc; }
 pin(l, f, n);
 e->styled_layouts++;
 return 0;
}
/* Cues with style s on canvas c: Classic when Classic draws the style (screen canvas only),
 * else the styled path. On the screen a styled layout that cannot be made (no bundled
 * font, a character no font of the list has, the memory or cache limits) is shown as
 * Classic with the player's own settings: counted, and each reason logged once. */
static int layout_text(struct ub_st_engine *e, const struct ub_st_style *s, const struct cue_list *q, const struct st_canvas *c,
                       struct ub_st_layout **out) {
 static const char *const why[3] = {"subtext: no bundled-FreeType font for the style; Classic shown (logged once)",
                                    "subtext: a glyph the style's fonts could not draw; such cues are shown as Classic (logged once)",
                                    "subtext: a styled cue over the heap or cache limits; Classic shown (logged once)"};
 struct ub_st_layout *l;
 int rc, classic = classic_style(s);
 uint32_t reason;
 if (classic && !default_canvas(c)) return UB_ST_ENOTIMPL;
 if (!(l = layout_new(e, s, q, c))) return UB_ST_ENOMEM;
 if (classic) rc = layout_classic(e, s, l);
 else if ((rc = layout_styled(e, s, l)) && default_canvas(c) &&
          (rc == UB_ST_ENOFONT || rc == UB_ST_EBACKEND || rc == UB_ST_ENOMEM || rc == UB_ST_ELIMIT)) {
  struct ub_st_style native = *s;
  reason = rc == UB_ST_ENOFONT ? 0u : rc == UB_ST_EBACKEND ? 1u : 2u;
  st_style_preset_vals(0, &native.v);
  if (!(rc = layout_classic(e, &native, l))) {
   e->styled_fallbacks++;
   if (!(e->said & 1u << reason)) { e->said |= 1u << reason; say(e, 1, why[reason]); }
  }
 }
 if (rc) { st_free(&e->heap, l); return rc; }
 *out = l;
 return 0;
}

static int frame_layout_ex(struct ub_st_engine *e, const struct ub_st_style *s, const struct ub_st_subs *subs,
                           const struct ub_st_frame_key *key, const struct ub_st_layout_opts *o, struct ub_st_layout **out) {
 struct st_canvas c;
 struct cue_list q;
 uint32_t i;
 int rc;
 if (out) *out = 0;
 if (!e || !s || s->e != e || !subs || !key || key->size < sizeof *key || !out || key->generation != subs->generation || key->n > 8)
  return UB_ST_EINVAL;
 for (i = 0; i < key->n; i++) if (key->cue[i] >= subs->n) return UB_ST_EINVAL;
 if ((rc = canvas_of(o, &c))) return rc;
 /* every visible cue (up to 8, the earliest-starting), stacked in every look: the earliest
  * nearest the anchor's edge */
 q.n = key->n;
 for (i = 0; i < key->n; i++) { q.text[i] = subs->text + subs->cue[key->cue[i]].text; q.len[i] = subs->cue[key->cue[i]].bytes; }
 return layout_text(e, s, &q, &c, out);
}
static int frame_layout(struct ub_st_engine *e, const struct ub_st_style *s, const struct ub_st_subs *subs,
                        const struct ub_st_frame_key *key, struct ub_st_layout **out) {
 return frame_layout_ex(e, s, subs, key, 0, out);
}
static int text_layout_ex(struct ub_st_engine *e, const struct ub_st_style *s, const char *utf8, const struct ub_st_layout_opts *o,
                          struct ub_st_layout **out) {
 struct st_canvas c;
 struct cue_list q;
 size_t n;
 int rc;
 if (out) *out = 0;
 if (!e || !s || s->e != e || !utf8 || !out) return UB_ST_EINVAL;
 n = strlen(utf8);
 if (n > 4096) return UB_ST_ELIMIT;
 if ((rc = canvas_of(o, &c))) return rc;
 q.n = 1; q.text[0] = (const uint8_t *)utf8; q.len[0] = (uint32_t)n;
 return layout_text(e, s, &q, &c, out);
}
static int text_layout(struct ub_st_engine *e, const struct ub_st_style *s, const char *utf8, struct ub_st_layout **out) {
 return text_layout_ex(e, s, utf8, 0, out);
}

static void layout_free(struct ub_st_layout *l) {
 struct ub_st_engine *e;
 uint32_t k;
 if (!l) return;
 e = l->e;
 for (k = 0; k < l->nfonts; k++) l->font[k]->refs--;
 if (l->sty) st_styled_free(l->sty);
 else st_classic_frame_release(&e->heap, &l->f);
 st_free(&e->heap, l);
}

/* A new layout of l's cues with style s: when only MASKS / EFFECTS / PAINT separate the
 * styles, the styled lines and glyph places are kept (no shaping, no new coverage; masks
 * only when MASKS changed) and only the region and the composition are made again; else
 * the cues are laid out afresh under s's rules (which cues, their order, Classic). */
static int layout_restyle(struct ub_st_engine *e, const struct ub_st_layout *l, const struct ub_st_style *s, struct ub_st_layout **out) {
 struct ub_st_layout *n;
 struct st_styled_params p;
 struct cue_list q;
 int rc;
 if (out) *out = 0;
 if (!e || !l || l->e != e || !s || s->e != e || !out) return UB_ST_EINVAL;
 cues_of(l, &q);
 if (!l->sty || classic_style(s) || (changes(&l->v, &l->a, s) & UB_ST_CHANGE_LAYOUT)) return layout_text(e, s, &q, &l->cv, out);
 if (!(n = layout_new(e, s, &q, &l->cv))) return UB_ST_ENOMEM;
 styled_params(s, &l->cv, l->font[0], &p);
 st_gcache_begin(&e->cache);
 if ((rc = st_styled_clone(l->sty, &n->sty)) || (rc = st_styled_repaint(n->sty, &p, &e->cache)) ||
     (rc = st_styled_compose(n->sty, &e->cache))) {
  st_styled_free(n->sty); st_free(&e->heap, n);
  return rc;
 }
 pin(n, l->font, l->nfonts);
 e->styled_layouts++;
 *out = n;
 return 0;
}

static int layout_regions(const struct ub_st_layout *l, struct ub_st_rect *r, uint32_t cap, uint32_t *n) {
 struct ub_st_rect q;
 if (n) *n = 0;
 if (!l || !n || (cap && !r)) return UB_ST_EINVAL;
 if (l->sty) q = *st_styled_regions(l->sty);
 else { q = l->f.bbox; q.x += l->f.win_x; q.y += l->f.win_y; }
 if (!q.w) return 0;
 if (!cap) return UB_ST_ELIMIT;
 r[0] = q;
 *n = 1;
 return 0;
}

/* whether region q (canvas pixels) meets dst with canvas point (ox, oy) at dst (0, 0) */
static int meets(const struct ub_st_rect *q, int32_t ox, int32_t oy, const struct ub_st_surface *dst) {
 int64_t x0 = (int64_t)q->x - ox, y0 = (int64_t)q->y - oy;
 return q->w > 0 && q->h > 0 && x0 < dst->width && y0 < dst->height && x0 + q->w > 0 && y0 + q->h > 0;
}
static int frame_render(struct ub_st_engine *e, const struct ub_st_layout *l, struct ub_st_surface *dst,
                        const struct ub_st_render_opts *o, struct ub_st_rect *regions, uint32_t cap, uint32_t *n) {
 int32_t ox = 0, oy = 0;
 uint32_t flags = 0;
 struct ub_st_rect bb;
 int rc;
 if (n) *n = 0;
 if (!e || !l || l->e != e || !n || (cap && !regions) || (o && o->size < sizeof *o)) return UB_ST_EINVAL;
 if ((rc = st_surface_check(dst))) return rc;
 if (o) { ox = o->dst_origin_x; oy = o->dst_origin_y; flags = o->flags; }
 if (flags & ~(UB_ST_RENDER_CLEAR | UB_ST_RENDER_BLEND_OVER)) return UB_ST_EINVAL;
 if (ox < -8192 || ox > 8192 || oy < -8192 || oy > 8192) return UB_ST_EINVAL;
 if (l->sty) {
  if (!cap && meets(st_styled_regions(l->sty), ox, oy, dst)) return UB_ST_ELIMIT;   /* refused before any pixel changes */
  rc = st_styled_render(l->sty, &e->cache, dst, ox, oy, flags, &bb);   /* composed at layout: a copy */
 } else {
  /* CLEAR: the layout region only (Classic writes opaque pixels inside it), row by row
   * with the drawing; Classic pixels are opaque, so BLEND_OVER equals a plain write */
  struct ub_st_rect clr;
  if (!cap) {   /* refused before any pixel changes, when some would */
   struct ub_st_rect q = l->f.bbox;
   q.x += l->f.win_x; q.y += l->f.win_y;
   if (meets(&q, ox, oy, dst)) return UB_ST_ELIMIT;
  }
  clr.x = l->f.win_x + l->f.bbox.x - ox; clr.y = l->f.win_y + l->f.bbox.y - oy; clr.w = l->f.bbox.w; clr.h = l->f.bbox.h;
  struct st_fchain fc;
  layout_chain(l, &fc);
  rc = st_classic_draw(&e->cache, &fc, l->f.ppem, l->f.line, l->f.n, &l->paint, l->f.win_x - ox, l->f.win_y - oy, dst,
                       (flags & UB_ST_RENDER_CLEAR) && l->f.bbox.w ? &clr : 0, &bb);
 }
 if (rc) return rc;
 if (bb.w) {
  regions[0] = bb; regions[0].x += ox; regions[0].y += oy;
  *n = 1;
 }
 return 0;
}

/* Renders the glyphs of the file ahead of time, a slice per call: returns 1 while there
 * is more to do, 0 when done (or when the cache is nearly full: warming must not evict
 * what it warmed). The cursor survives between calls for the same file. Without a host
 * clock the whole file is warmed in one call. A styled style warms, for the screen, what
 * its layouts ask for: each cue after its tags, with the span's bold and slant, from the
 * font of the list that has the character, and the outline masks; a styled style without
 * a bundled font warms Classic, which its layouts then show. */
/* a fingerprint of what a style asks warming for (its values and the player's attributes) */
static uint32_t style_print(const struct ub_st_style *s) {
 uint32_t h = 2166136261u, k;
 const int32_t a[6] = {s->a.size_step, s->a.position, s->a.font_percent, s->a.bottom_align, s->a.text_level, s->a.charcode};
 for (k = 0; k < ST_STYLE_KEYS; k++) { h ^= (uint32_t)s->v.v[k]; h *= 16777619u; }
 for (k = 0; k < 6; k++) { h ^= (uint32_t)a[k]; h *= 16777619u; }
 for (k = 0; k < ST_FAMILY_MAX && s->v.family[k]; k++) { h ^= (uint8_t)s->v.family[k]; h *= 16777619u; }
 return h;
}
static int warm_glyphs(struct ub_st_engine *e, const struct ub_st_style *s, const struct ub_st_subs *subs, uint32_t budget_us) {
 struct st_efont *f[ST_STYLED_FONTS];
 const struct st_font *fl[ST_STYLED_FONTS];
 struct st_styled_params p;
 struct st_fchain fc = {{0}, 0};
 struct ub_st_style native;
 uint32_t ppem, flags, nf = 0, k = 0, i, print;
 uint64_t t0, now;
 int rc, styled = !classic_style(s);
 if (!e || !s || s->e != e || !subs) return UB_ST_EINVAL;
 print = style_print(s);
 if (styled && !(nf = styled_fonts(e, s, f))) {
  native = *s; st_style_preset_vals(0, &native.v); s = &native; styled = 0;
 }
 if (styled) {
  struct st_canvas c;
  canvas_of(0, &c);
  styled_params(s, &c, f[0], &p);
  for (i = 0; i < nf; i++) fl[i] = &f[i]->f;
  ppem = p.ppem; flags = p.gflags;
 } else {
  if (!(nf = classic_fonts(e, s, f))) return UB_ST_ENOFONT;   /* with its fallbacks: the glyphs a draw takes */
  for (i = 0, fc.n = nf; i < nf; i++) fc.f[i] = &f[i]->f;
  if ((rc = st_classic_ppem(s->a.size_step, s->a.font_percent, &ppem))) return rc;
  flags = ST_GLYPH_HINT_NATIVE;
 }
 /* the cursor belongs to one file and one style: another one starts from the beginning */
 if (e->warm.generation != subs->generation || e->warm.style != print) {
  e->warm.generation = subs->generation; e->warm.style = print; e->warm.cue = 0; e->warm.pos = 0;
 }
 t0 = e->host.now_us ? e->host.now_us(e->host.ctx) : 0;
 while (e->warm.cue < subs->n) {
  const struct st_cue *c = &subs->cue[e->warm.cue];
  struct st_rich rich;
  const uint8_t *t = subs->text + c->text;
  uint32_t len = c->bytes, sp = 0;
  memset(&rich, 0, sizeof rich);
  if (styled) {                                /* the text after its tags, with its spans */
   if ((rc = st_tags_parse(&e->heap, t, len, &rich))) return rc;
   t = rich.text; len = rich.bytes;
  }
  rc = 0;
  while (e->warm.pos < len) {
   const struct st_glyph *g;
   uint32_t at = e->warm.pos, cp = st_utf8_next(t, len, &e->warm.pos), fl1 = flags;
   int fi = 0;
   if (!cp || cp == '\n') continue;
   if ((uint64_t)e->cache.bytes * 10 >= (uint64_t)e->cache.limit * 9) { rc = 2; break; }
   if (styled) {
    while (sp + 1 < rich.spans && at >= rich.span[sp].start + rich.span[sp].bytes) sp++;
    if (p.tags_styled && rich.spans) {
     if (rich.span[sp].flags & ST_SPAN_BOLD) fl1 |= ST_GLYPH_BOLD;
     if (rich.span[sp].flags & ST_SPAN_ITALIC) fl1 |= ST_GLYPH_OBLIQUE;
    }
    if ((fi = st_styled_pick(fl, nf, &cp)) < 0) continue;
   }
   st_gcache_begin(&e->cache);
   {
    const struct st_font *gf = styled ? &f[fi]->f : st_fchain_pick(&fc, &cp);   /* Classic: cp may become its equivalent */
    if ((rc = st_gcache_get(&e->cache, gf, cp, ppem, fl1, &g)) && rc != UB_ST_EBACKEND) break;
   }
   rc = 0;
   if (styled && (p.outline_r8 || p.soft_r8) && (p.outline >> 24) &&
       (rc = st_gcache_get(&e->cache, &f[fi]->f, cp, ppem, fl1 | ST_GLYPH_EFFECT(p.outline_r8, p.soft_r8), &g)) && rc != UB_ST_EBACKEND &&
       rc != UB_ST_ELIMIT)
    break;
   rc = 0;
   if (e->host.now_us && !(++k & 15) && (now = e->host.now_us(e->host.ctx)) - t0 >= budget_us) { rc = 1; break; }
  }
  st_rich_release(&e->heap, &rich);
  if (rc == 2) return 0;                       /* the cache is nearly full */
  if (rc) return rc;
  e->warm.cue++; e->warm.pos = 0;
 }
 return 0;
}

/* ABI 1.6: what of a file a style cannot show as written. A character is drawn when a font
 * of the style's list has it or an equivalent of it (st_compat_sub, as both paths take one):
 * Classic's chain for a style Classic draws, else the styled path's fonts (a box in the look
 * otherwise); controls, format characters and line breaks draw nothing and are not counted;
 * a blank is always drawn (as a space). Each code point is looked up once (a bitmap of the
 * BMP; beyond it each time). */
static int check_unseen(uint32_t c) {
 return c < 0x20 || (c >= 0x7F && c < 0xA0) || c == 0xAD || (c >= 0x200B && c <= 0x200F) || (c >= 0x2028 && c <= 0x202E) ||
        (c >= 0x2060 && c <= 0x206F) || c == 0xFEFF || (c >= 0xFE00 && c <= 0xFE0F);
}
static int check_rtl(uint32_t c) { return (c >= 0x590 && c <= 0x8FF) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFC); }
static int check_drawn(struct st_efont *const *f, uint32_t n, uint32_t cp) {
 uint32_t k, alt = cp, step;
 if (st_styled_is_blank(cp) || cp == 0xA0) return 1;
 for (k = 0; k < n; k++) if (f[k]->f.ops->has_glyph(f[k]->f.face, cp)) return 1;
 for (step = 0; step < 3 && (alt = st_compat_sub(alt)); step++)
  for (k = 0; k < n; k++) if (f[k]->f.ops->has_glyph(f[k]->f.face, alt)) return 1;
 return 0;
}
static int subs_check(struct ub_st_engine *e, const struct ub_st_style *s, const struct ub_st_subs *subs, struct ub_st_subs_check *out) {
 struct st_efont *f[ST_STYLED_FONTS];
 struct ub_st_subs_check r;
 uint8_t *memo;                                   /* [0, 8 KiB): looked up; [8 KiB, 16 KiB): not drawn */
 uint32_t n, i;
 if (!e || !s || s->e != e || !subs || !out || out->size < sizeof *out) return UB_ST_EINVAL;
 n = classic_style(s) ? 0 : styled_fonts(e, s, f);
 if (!n && !(n = classic_fonts(e, s, f))) return UB_ST_ENOFONT;   /* a look without a bundled font shows as Classic */
 if (!(memo = st_alloc(&e->heap, 16384))) return UB_ST_ENOMEM;
 memset(&r, 0, sizeof r); r.size = sizeof r;
 for (i = 0; i < subs->n; i++) {
  const uint8_t *t = subs->text + subs->cue[i].text;
  uint32_t len = subs->cue[i].bytes, pos = 0, cp, nofont = 0, rtl = 0;
  while (pos < len && (cp = st_utf8_next(t, len, &pos)) != 0) {
   int drawn;
   if (check_unseen(cp)) continue;
   if (check_rtl(cp)) { r.rtl++; rtl = 1; }
   if (cp < 0x10000) {
    uint32_t byte = cp >> 3, bit = 1u << (cp & 7);
    if (!(memo[byte] & bit)) { memo[byte] |= bit; if (!check_drawn(f, n, cp)) memo[8192 + byte] |= bit; }
    drawn = !(memo[8192 + byte] & bit);
   } else drawn = check_drawn(f, n, cp);
   if (!drawn) { r.nofont++; nofont = 1; if (!r.first_nofont) r.first_nofont = cp; }
  }
  r.nofont_cues += nofont; r.rtl_cues += rtl;
 }
 st_free(&e->heap, memo);
 memcpy(out, &r, sizeof r);
 return 0;
}

/* ABI 1.5: the encoding chooser */
static int enc_choice(struct ub_st_engine *e, const void *bytes, uint32_t n, int32_t charcode, struct ub_st_enc_choice *out) {
 if (!e || !out || (n && !bytes) || out->size < sizeof *out) return UB_ST_EINVAL;
 if (n > e->lim.max_file_bytes) return UB_ST_ELIMIT;
 return st_enc_choice(&e->heap, (const uint8_t *)bytes, n, charcode, out);
}
static const struct ub_subtext_api API = {
 sizeof(struct ub_subtext_api), UB_SUBTEXT_ABI,
 "libubsubtext 1.7 (ABI 1.7; FreeType 2.13.3 without bytecode interpreter; Classic on the player's FreeType 2.3.11)",
 engine_create, engine_destroy, engine_stats,
 font_add_path, font_add_memory, font_remove, font_set_fallbacks, font_query_info,
 style_doc_parse, st_doc_serialize, st_doc_free, st_doc_set, st_doc_get, st_doc_unset, st_doc_reset,
 style_resolve, style_free,
 subs_parse, subs_free, subs_at, subs_cue,
 frame_layout, layout_regions, frame_render, layout_free,
 warm_glyphs, text_layout,
 frame_layout_ex, text_layout_ex, layout_restyle, style_changes,
 0, 0,   /* retired: classic_lines, srt_export */
 enc_choice,
 subs_check,
};

const struct ub_subtext_api *ub_subtext_get_api(uint32_t abi) { return abi == UB_SUBTEXT_ABI ? &API : 0; }
