/* libubsubtext internal interfaces (not ABI). Byte-oriented readers only, no
 * structure casts over input data, every size checked before use. */
#ifndef UB_ST_INTERNAL_H
#define UB_ST_INTERNAL_H
#include <stddef.h>
#include <stdint.h>
#include "lib/subtext/include/ub_subtext.h"
#include "lib/subtext/include/ub_subtext_schema.h"

/* ---------------------------------------------------------------- heap */
/* Every allocation of the library goes through one accounted heap with a hard cap. */
struct st_heap { uint32_t cap, used, peak; };
#define ST_HEAP_HDR 16u                 /* bytes each block costs beyond its size (st_heap.c) */
void *st_alloc(struct st_heap *h, size_t n);           /* zeroed; NULL when over the cap */
void st_free(struct st_heap *h, void *p);
void *st_realloc(struct st_heap *h, void *p, size_t n);
size_t st_block_size(const void *p);                    /* bytes requested for a live block */
/* Whole file into a heap block, at most max_bytes (fopen/fread only: GLIBC_2.4). */
int st_read_file(struct st_heap *h, const char *path, uint32_t max_bytes, uint8_t **data, uint32_t *n);

/* ----------------------------------------------------------- encodings */
/* Detect the encoding of a subtitle file: BOM (UTF-32 too), BOM-less UTF-16, strict UTF-8
 * (pure ASCII included), then 8-bit: charcode 1 forces GB2312, charcode 0 scores
 * every 8-bit code page by the languages it serves (st_enc.c: CP1250, ISO-8859-2,
 * CP1252, CP1251, ISO-8859-15, CP1254, ISO-8859-9, CP1257, ISO-8859-13, KOI8-R,
 * ISO-8859-5, CP1253, ISO-8859-7, CP1255, CP1256; ties to the earlier). *bom = BOM
 * bytes to skip. */
uint32_t st_detect(const uint8_t *in, uint32_t n, int32_t charcode, uint32_t *confidence, uint32_t *bom);
/* Decode to UTF-8. out needs st_decode_bound(n) bytes. Invalid input becomes U+FFFD
 * (counted in *replaced). NUL code points are dropped. Returns UTF-8 bytes written. */
uint32_t st_decode_bound(uint32_t n);
/* The same decoding one code point at a time (the parsers read a file this way, a line at a
 * time, and never hold a decoded copy of it): st_decoder_next while pos < n returns the
 * next code point, 0 for a NUL (which st_decode drops), and always advances. */
struct st_decoder { const uint8_t *in; uint32_t n, pos, enc; const uint16_t *tab; uint32_t replaced; };
void st_decoder_init(struct st_decoder *d, const uint8_t *in, uint32_t n, uint32_t enc);
uint32_t st_decoder_next(struct st_decoder *d);
uint32_t st_utf8_put(uint8_t *out, uint32_t cp);       /* 1..4 bytes written */
/* 1: enc is one of the 8-bit code pages st_decode reads through a table */
int st_enc_is_8bit(uint32_t enc);
/* GB2312 by the strong test (st_enc.c): detection reads it so, the chooser never asks */
int st_gb2312_strong(const uint8_t *in, uint32_t n);
/* the encoding chooser (ABI 1.5 enc_choice); scratch from h (about 40 KiB) */
int st_enc_choice(struct st_heap *h, const uint8_t *in, uint32_t n, int32_t charcode, struct ub_st_enc_choice *r);
uint32_t st_decode(const uint8_t *in, uint32_t n, uint32_t enc, uint8_t *out, uint32_t *replaced);
/* Next code point of valid UTF-8 (as produced by st_decode); 0 at end. */
uint32_t st_utf8_next(const uint8_t *s, uint32_t n, uint32_t *pos);

/* ----------------------------------------------------------- subtitles */
struct st_cue { int64_t start90k, end90k; uint32_t text, bytes, number, order; };
struct ub_st_subs {
 struct st_heap *heap;
 struct st_cue *cue;        /* sorted by start (stable on file order) */
 int64_t *max_end;          /* max_end[i] = max(cue[0..i].end90k) */
 uint32_t n;
 uint8_t *text;             /* UTF-8, tags kept as in the file, lines joined by '\n' */
 uint32_t text_bytes;
 struct ub_st_parse_report report;
 uint32_t generation;       /* unique and non-zero per parsed file (ub_st_frame_key) */
};
struct st_parse_limits { uint32_t max_cues, max_cue_bytes, max_lines, max_line_bytes; };
/* The cues of in[0..n) (encoding enc, no BOM) in a grammar (UB_ST_FORMAT_SRT, _TMPLAYER), in file order and not yet
 * indexed: two passes, each decoding the file a line at a time (16 KiB of line buffers),
 * the cue array and the text exactly as large as the first pass found them; the report's
 * replaced is the decoding's. On failure out holds nothing. */
int st_subs_build(struct st_heap *h, uint32_t format, const uint8_t *in, uint32_t n, uint32_t enc, const struct st_parse_limits *lim,
                  struct ub_st_subs *out);
/* Sorts the cues by start (file order for equal starts) in place and adds max_end; on
 * failure the caller releases. */
int st_subs_index(struct ub_st_subs *s);
#ifdef UB_HOST_TEST
/* tests: called between the two passes with the cue count and the report the fill pass must reach */
extern void (*st_test_between_passes)(uint32_t *cues, struct ub_st_parse_report *seen);
#endif
void st_subs_release(struct ub_st_subs *s);
/* Active cues at t (start <= t < end), in start order (file order for equal starts): with
 * more than cap, the cap that started first; *next = next change (start of a later cue or
 * end of an active one), INT64_MAX when none. */
uint32_t st_subs_at(const struct ub_st_subs *s, int64_t t90k, uint32_t *out, uint32_t cap, int64_t *next);

/* ----------------------------------------------------------------- tags */
#define ST_SPAN_ITALIC 1u
#define ST_SPAN_BOLD 2u
#define ST_SPAN_UNDERLINE 4u
#define ST_SPAN_STRIKE 8u
#define ST_SPAN_COLOR 16u
struct st_span { uint32_t start, bytes, flags, rgb; };
struct st_rich {               /* one cue after tag parsing */
 uint8_t *text; uint32_t bytes;   /* tag-free UTF-8, lines separated by '\n' */
 struct st_span *span; uint32_t spans;
 int32_t anchor;                  /* 0 = style default, 1..9 from {\anN} */
};
/* Parses <i> <b> <u> <s> <font color=...> and {\anN} {\i1} {\b1}... into spans;
 * well-formed unknown <...> tags are removed, malformed ones stay literal. */
int st_tags_parse(struct st_heap *h, const uint8_t *s, uint32_t n, struct st_rich *out);
void st_rich_release(struct st_heap *h, struct st_rich *r);

/* ---------------------------------------------------------------- style */
/* st_style.c: keys of subtitle_style.cfg, values, presets. */
/* The keys and value types come from the one schema the Subtitle Configurator shares. */
enum { ST_V_ENUM = UB_ST_T_ENUM, ST_V_INT = UB_ST_T_INT, ST_V_PX = UB_ST_T_PX, ST_V_PCT = UB_ST_T_PCT, ST_V_COLOR = UB_ST_T_COLOR,
       ST_V_BOOL = UB_ST_T_BOOL, ST_V_FAMILY = UB_ST_T_FAMILY, ST_V_BRIGHT = UB_ST_T_BRIGHT, ST_V_LEN = UB_ST_T_LEN };
#define ST_K_ID(ID, name, type, min, max, enums, def) ST_K_##ID = UB_ST_K_##ID,
enum { UB_ST_SCHEMA(ST_K_ID) ST_STYLE_KEYS = UB_ST_KEYS };   /* key ids, in st_style_keys order */
#undef ST_K_ID
#define ST_FAMILY_MAX 48
struct st_style_key { const char *name; uint8_t type; int32_t min, max; const char *enums; int32_t def; };
extern const struct st_style_key st_style_keys[ST_STYLE_KEYS];
/* Values of every key: enum index, int, px in 1/64, percent, 0xRRGGBB, bool, brightness
 * (-1 = native, else percent), len (px in 1/64 times 2, or permille times 2 plus 1). */
struct st_style_vals { int32_t v[ST_STYLE_KEYS]; char family[ST_FAMILY_MAX]; };
int st_style_key_find(const char *name, uint32_t len);            /* key id or -1 */
int st_style_preset_find(const char *name, uint32_t len);         /* preset id or -1 (0: classic) */
void st_style_preset_vals(int preset, struct st_style_vals *out);
int st_style_value_parse(uint32_t key, const char *text, uint32_t len, int32_t *v, char family[ST_FAMILY_MAX]);
int st_style_value_format(uint32_t key, int32_t v, const char *family, char *out, uint32_t cap);
/* st_cfg.c: the subtitle_style.cfg document (struct ub_st_style_doc). */
int st_doc_new(struct st_heap *h, struct ub_st_style_doc **out);
int st_doc_parse(struct st_heap *h, const char *text, uint32_t n, struct ub_st_style_doc **out, struct ub_st_diag *diag);
int st_doc_serialize(const struct ub_st_style_doc *d, char *out, uint32_t cap, uint32_t *used);
void st_doc_free(struct ub_st_style_doc *d);
int st_doc_set(struct ub_st_style_doc *d, uint32_t scope, const char *key, const char *value);
int st_doc_get(const struct ub_st_style_doc *d, uint32_t scope, const char *key, char *out, uint32_t cap, uint32_t *from);
int st_doc_unset(struct ub_st_style_doc *d, uint32_t scope, const char *key);
int st_doc_reset(struct ub_st_style_doc *d, uint32_t scope);
void st_doc_effective(const struct ub_st_style_doc *d, uint32_t profile, struct st_style_vals *v, int *preset_known);

/* --------------------------------------------------------- glyph sources */
/* 26.6 fixed point to whole pixels, rounded half away from zero, sign-safe. */
static inline int32_t st_round26_6(int32_t v) {   /* in 64 bits: defined for the whole int32 range */
 int64_t x = v;
 return (int32_t)(x >= 0 ? (x + 32) / 64 : -((32 - x) / 64));
}
/* One rendered glyph as a backend delivers it: 8-bit coverage rows of pitch bytes (top
 * row first), bitmap origin (left, top) relative to the pen and baseline, advance in
 * whole pixels (rounded hinted advance, as native) and in 26.6. The buffer belongs to
 * the backend and is valid until its next call. */
struct st_raster { const uint8_t *buffer; int32_t pitch, width, rows, left, top, advance, advance26_6; };
#define ST_RASTER_MAX 1024              /* width and rows of one glyph bitmap */
/* Load flags of a glyph request (part of the cache key). */
#define ST_GLYPH_HINT_NATIVE 0u         /* the backend's native hinting (fw2311: as libtiwin) */
#define ST_GLYPH_HINT_LIGHT 1u          /* ft213: light autohint (vertical only) */
#define ST_GLYPH_HINT_NONE 2u           /* ft213: unhinted outlines */
#define ST_GLYPH_HINT_MASK 3u
#define ST_GLYPH_BOLD 4u                /* ft213: synthetic bold (outline emboldened by ppem / 24) */
#define ST_GLYPH_OBLIQUE 8u             /* ft213: synthetic italic (shear 0.2) */
#define ST_GLYPH_PLAIN 16u              /* cache: no Classic span tables (styled entries) */
/* An outline mask instead of coverage: radius and softness in 1/8 px in the high bits; the
 * cache derives it from the coverage entry with the low 16 bits of the same flags. */
#define ST_GLYPH_OUTLINE_SHIFT 16
#define ST_GLYPH_SOFT_SHIFT 24
#define ST_GLYPH_EFFECT(r8, s8) ((uint32_t)(r8) << ST_GLYPH_OUTLINE_SHIFT | (uint32_t)(s8) << ST_GLYPH_SOFT_SHIFT)
/* A font as the glyph cache sees it: an engine-wide id (never reused while the engine
 * lives, so stale cache entries cannot alias a new font) and its backend. */
struct st_face_ops {
 int (*raster)(void *face, uint32_t cp, uint32_t ppem, uint32_t flags, struct st_raster *out);
 uint32_t (*has_glyph)(void *face, uint32_t cp);   /* glyph index, 0 = none */
 /* optional (NULL: the em is used): line metrics in px; pair kerning in 26.6 */
 int (*metrics)(void *face, uint32_t ppem, int32_t *ascender, int32_t *descender, int32_t *height);
 int32_t (*kern)(void *face, uint32_t left_cp, uint32_t right_cp, uint32_t ppem);
};
struct st_font { uint32_t id, backend; const struct st_face_ops *ops; void *face; };

/* ------------------------------------------------- firmware FreeType 2.3.11 */
/* Classic glyphs come from the player's own FreeType (the library native ESL uses),
 * reached through a symbol resolver (dlsym(RTLD_DEFAULT) in the player, a dlopen'ed
 * firmware library in tests). No FreeType header is included. */
typedef void *(*st_resolver)(void *ctx, const char *name);
struct st_fw;
int st_fw_open(struct st_heap *h, st_resolver resolve, void *ctx, const char *font_path, struct st_fw **out);
int st_fw_set_ppem(struct st_fw *fw, uint32_t ppem);   /* no-op when already at ppem */
/* Glyph of code point cp at the current size, rendered as native libtiwin does
 * (FT_LOAD_NO_BITMAP, i.e. hinted, normal render); the buffer is valid until the next call. */
int st_fw_glyph(struct st_fw *fw, uint32_t cp, struct st_raster *g);
void st_fw_close(struct st_fw *fw);
struct st_heap *st_fw_heap(struct st_fw *fw);
int st_fw_version(struct st_fw *fw, int *major, int *minor, int *patch);
extern const struct st_face_ops st_fw_ops;            /* face = struct st_fw * */

/* ------------------------------------------- bundled FreeType 2.13.3 (ft213) */
/* st_ft213.c: FreeType compiled into the library (no bytecode interpreter, outline
 * fonts only), allocating through a capped FT_Memory on the engine heap, faces only
 * from memory. Every symbol stays inside libubsubtext. */
struct st_ft;
struct st_ftface;
int st_ft_open(struct st_heap *h, uint32_t memory_cap, struct st_ft **out);
void st_ft_close(struct st_ft *ft);
int st_ft_version(struct st_ft *ft, int *major, int *minor, int *patch);
uint32_t st_ft_memory_used(const struct st_ft *ft);
int st_ft_face_open(struct st_ft *ft, const void *data, uint32_t n, uint32_t face_index, struct st_ftface **out);   /* copies */
/* Takes data (an st_alloc block of the same heap) in every case, also on failure. */
int st_ft_face_adopt(struct st_ft *ft, uint8_t *data, uint32_t n, uint32_t face_index, struct st_ftface **out);
/* the caller's bytes in place (UB_ST_FONT_BORROW): they outlive the face, never freed here */
int st_ft_face_borrow(struct st_ft *ft, const void *data, uint32_t n, uint32_t face_index, struct st_ftface **out);
void st_ft_face_close(struct st_ftface *f);
int st_ft_face_info(struct st_ftface *f, struct ub_st_font_info *info);
int32_t st_ft_kern(struct st_ftface *f, uint32_t left_cp, uint32_t right_cp, uint32_t ppem);   /* 26.6 */
/* Line metrics at ppem in whole pixels: ascender (above the baseline), descender (below,
 * positive) and the face's line height. */
int st_ft_metrics(struct st_ftface *f, uint32_t ppem, int32_t *ascender, int32_t *descender, int32_t *height);
extern const struct st_face_ops st_ft_ops;            /* face = struct st_ftface * */

/* ------------------------------------------------------------ mask effects */
/* st_effects.c: dst (dw x dh, zeroed) = src placed at (pad, pad), dilated by a disc of
 * radius r8 / 8 px (r8 <= 512, pad >= ceil(r8 / 8)); tmp of ST_DILATE_TMP(dw, r8) bytes. */
#define ST_DILATE_TMP(dw, r8) (2u * (uint32_t)(dw) + 2u * (((uint32_t)(r8) + 7u) / 8u))
void st_effect_dilate(const uint8_t *src, int32_t sw, int32_t sh, uint32_t r8, uint8_t *dst, int32_t dw, int32_t dh,
                      int32_t pad, uint8_t *tmp);
/* In place box blurs (zeros outside the plane), one pass of radius r[i] <= 64 (window
 * 2 r + 1; 0: none) in each direction per entry; tmp: ST_BLUR_TMP(w, h) bytes, 2-byte
 * aligned. st_effect_box_radii: the radii of 3 passes whose variance is closest to var_q8
 * / 256 px^2 (Kovesi's widths; 3 passes are close to a Gaussian). */
#define ST_BLUR_TMP(w, h) (2u * ((size_t)(w) + 130u) + 2u * (size_t)(w) + (size_t)(w) * (size_t)(h))
void st_effect_blur(uint8_t *p, int32_t w, int32_t h, int32_t stride, const int32_t *r, int passes, void *tmp);
void st_effect_box_radii(int32_t var_q8, int32_t r[3]);
/* x / 255 rounded to nearest, exact for 0 <= x <= 65535 (all products of two bytes) */
#define ST_DIV255(x) (((x) + 128u + (((x) + 128u) >> 8)) >> 8)

/* ------------------------------------------------------------ glyph cache */
/* One cache for every backend: each glyph is rasterised once and
 * then served from memory. Key: font id, code point, ppem, load flags. Entry, one heap
 * block: metrics, the coverage bitmap packed (pitch = width), the box of its visible
 * pixels (coverage >= 16), and two span tables a renderer walks row by row instead of
 * testing every pixel:
 * - centre spans: per bitmap row, the runs of visible pixels;
 * - ring spans: per row of the (width + 2) x (rows + 2) frame one pixel up and left of
 *   the bitmap, the runs of the classic4 outline mask (pixels with a visible pixel at
 *   (+1,0)(-1,0)(0,+1)(0,-1): the union of native's four outline passes) minus the
 *   glyph's own visible pixels, which its centre pass overwrites in any case.
 * Spans of row r are cspan[2*i] (x), cspan[2*i+1] (length) for cidx[r] <= i < cidx[r+1]
 * (rspan/ridx alike). Least recently used entries are evicted down to the byte limit;
 * entries used since the last st_gcache_begin are pinned, so every glyph pointer of one
 * layout or one draw stays valid until the next begin (a single long line may then hold
 * the cache above its limit; the engine heap cap stays hard). */
struct st_glyph {
 struct st_glyph *hnext, *lprev, *lnext;
 uint32_t font, cp, ppem, flags;
 uint32_t pin, bytes;
 int32_t advance, advance26_6, left, top;
 int32_t width, rows;
 int32_t ink_x0, ink_y0, ink_x1, ink_y1;   /* coverage >= 16 inside the bitmap; empty: x1 < x0 */
 const uint32_t *cidx, *ridx;              /* rows + 1, rows + 3 entries; NULL without visible pixels */
 const uint16_t *cspan, *rspan;
 const uint8_t *bits;                      /* width * rows coverage */
 uint32_t tail[];                          /* storage of the tables and the bitmap */
};
struct st_gcache {
 struct st_heap *heap;
 struct st_glyph **bucket;
 uint32_t buckets;              /* power of two */
 struct st_glyph *mru, *lru;
 uint32_t bytes, limit, count, epoch;
 uint32_t hits, misses, evictions;
 void *scratch;                 /* per-draw working memory, kept and reused (st_gcache_scratch) */
 size_t scratch_bytes;
 uint32_t *spans;               /* span buffer of the one-scan insertion path, kept and reused */
 size_t spans_bytes, fast_spans; /* its size; the most it may grow to (tests set 0: count-then-fill) */
};
#define ST_GCACHE_FAST_SPANS (64u << 10)
int st_gcache_init(struct st_gcache *c, struct st_heap *h, uint32_t limit_bytes);
void st_gcache_release(struct st_gcache *c);
/* Starts one unit of work (a layout, a draw): earlier pins end, the cache is trimmed. */
void st_gcache_begin(struct st_gcache *c);
int st_gcache_get(struct st_gcache *c, const struct st_font *font, uint32_t cp, uint32_t ppem, uint32_t flags,
                  const struct st_glyph **out);
void st_gcache_drop_font(struct st_gcache *c, uint32_t font_id);
/* At least bytes of working memory owned by the cache, valid until the next call. */
void *st_gcache_scratch(struct st_gcache *c, size_t bytes);

/* ---------------------------------------------------------------- Classic */
/* Native ESL text look: pen at floor((W - advance)/2) per
 * line, rounded hinted advances, no kerning; four black passes at (+1,0)(-1,0)(0,+1)
 * (0,-1) for the whole line, then the centre pass; a pixel is written only where
 * coverage>>4 = k >= 1: black for outline passes, grey floor(level*k/15) for the
 * centre; alpha is always 0xFF (binary). */
#define ST_CLASSIC_WINDOW_W 1498
#define ST_CLASSIC_WINDOW_H 408
#define ST_CLASSIC_MAX_LINES UB_ST_CLASSIC_MAX_LINES
#define ST_CLASSIC_LINE_GLYPHS 512      /* characters per line */
struct st_classic_line { const uint8_t *utf8; uint32_t bytes; int32_t baseline, width; };   /* width: advance sum, px */
int st_classic_ppem(int32_t size_step, int32_t font_percent, uint32_t *ppem);
/* Native placement, from apl_meda_bdplay 1.82 and the device captures: tags are removed; lines are cut exactly as the native wrap and line
 * loop (0x1f1f0, 0x1f8a0; st_classic.c wrap_line): greedily at the last space when the
 * advance sum exceeds the 1498 px window, before the overflowing character when the
 * line has no space, at line breaks (one trailing break adds no line); lines take the
 * window's slots (1 line: slot 1; 2 lines: slots 0,1 with bottom_align, else 1,2; 3 and
 * 4 lines: from slot 0). Slot baselines (window y) per size: Normal 119/187/255/323,
 * Small 126/187/247/307, Large 92/187/281/375. More than 4 lines continue upwards at
 * the mean slot pitch (native would drop them). The window position: st_classic_window. */
/* mode: native attrs[0] (0 on every stock path); position: the OPTIONS menu value
 * (play_dat byte 0, as ub_st_native_attrs.position), positive = up. */
struct st_classic_attrs { int32_t mode, position, size_step, font_percent, bottom_align; };
/* Window origin on the 1920x1080 screen: (211, 644 - 9 * position), position clamped to
 * the signed byte the player stores; (194, 644) when mode is neither 0 nor 2. */
void st_classic_window(const struct st_classic_attrs *a, int32_t *x, int32_t *y);
/* Baseline (window y) of line k of n at a size step and bottom alignment (the slot rule above). */
int32_t st_classic_baseline(int32_t size_step, int bottom_align, uint32_t k, uint32_t n);
/* Coordinates of a frame are relative to the window origin (win_x, win_y): baselines,
 * pens and bbox may fall outside the 1498x408 window when a cue has more than 4 lines;
 * st_classic_draw translates by its (ox, oy) and clips only to the destination surface. */
struct st_classic_frame {
 struct st_classic_line line[ST_CLASSIC_MAX_LINES];
 uint32_t n;
 int cut;                       /* text was left after ST_CLASSIC_MAX_LINES lines */
 uint32_t ppem;                 /* face size of the layout (st_classic_ppem of the attributes) */
 int32_t win_x, win_y;          /* window origin on the 1920x1080 screen */
 struct ub_st_rect bbox;        /* every pixel the draw writes, window coordinates; w = 0: none */
 struct st_rich rich;           /* owns the tag-free text the lines point into */
};
#define ST_CLASSIC_WRAP_W 1498
/* The fonts Classic draws with: [0] its own (F015T, on the backend that draws Classic),
 * then fallbacks on the same backend, tried glyph by glyph for a code point [0] lacks (on
 * the player: the ROM's ZYXiHei for CJK and kana, opened in place). A code point no font
 * has stays [0]'s, as native draws it (its .notdef); a chain of one is native Classic. */
#define ST_CLASSIC_FONTS 4
struct st_fchain { const struct st_font *f[ST_CLASSIC_FONTS]; uint32_t n; };
const struct st_font *st_fchain_pick(const struct st_fchain *c, uint32_t *cp);   /* *cp: its equivalent when only that is drawn */
/* A well-known equivalent of cp to draw when no font of a chain has cp (st_classic.c's
 * table: KATAKANA MIDDLE DOT as MIDDLE DOT, fullwidth ASCII as ASCII, halfwidth CJK
 * punctuation as fullwidth...), 0: none. Applied again to its own result (at most 3
 * steps) until a font has one. */
uint32_t st_compat_sub(uint32_t cp);
int st_classic_layout(struct st_heap *h, struct st_gcache *c, const struct st_fchain *fonts, const uint8_t *cue, uint32_t n,
                      const struct st_classic_attrs *a, struct st_classic_frame *out);
void st_classic_frame_release(struct st_heap *h, struct st_classic_frame *f);
/* Colours of the four outline passes and of the centre pass: fill is the 0xRRGGBB of
 * the text at full coverage (native: the grey text_level, i.e. level * 0x010101). */
struct st_classic_paint { uint32_t fill, outline; };
/* Draws the lines with the window origin at (ox, oy) of dst, row by row; clear (dst
 * coordinates, may be NULL) is zeroed first, row by row with the drawing. *bbox (dst
 * coordinates) covers every pixel changed, cleared ones included (tight unless the
 * surface clips a glyph). */
int st_classic_draw(struct st_gcache *c, const struct st_fchain *fonts, uint32_t ppem, const struct st_classic_line *lines,
                    uint32_t n, const struct st_classic_paint *paint, int32_t ox, int32_t oy, struct ub_st_surface *dst,
                    const struct ub_st_rect *clear, struct ub_st_rect *bbox);
int st_surface_check(const struct ub_st_surface *s);


/* ------------------------------------------------------------------ styled */
/* st_styled.c: the resolved parameters of one styled layout. All
 * lengths are canvas pixels (the caller has scaled the style's 1080-line values). Colours
 * are straight 0xAARRGGBB, alpha = opacity; fill and outline already carry the brightness. */
struct st_styled_params {
 int32_t canvas_w, canvas_h;
 struct ub_st_rect pic;                 /* the picture inside the canvas (letterbox) */
 uint32_t ppem, gflags;                 /* coverage flags: hinting, bold, oblique */
 uint32_t outline_r8, soft_r8;          /* outline radius and softness, 1/8 px (0: none) */
 int32_t margin_l, margin_r, margin_v, max_w;
 int32_t anchor, align, wrap, max_lines, line_pct, letter26;
 int tags_styled, honour_an;
 /* native-classic geometry: the native window (canvas px; win_h > 0) and the Classic slot
  * rule (st_classic_baseline) instead of anchor, margins and max_width */
 int32_t win_x, win_y, win_w, win_h, size_step, bottom_align;
 uint32_t level;                        /* brightness 0..255 for span colours */
 uint32_t fill, outline, shadow, box;
 int32_t shadow_dx, shadow_dy, shadow_blur;
 int shadow_on, box_on, box_block;
 int32_t pad_x, pad_y, radius;
 int keep_planes;                       /* keep the coverage planes for colour restyles (UB_ST_LAYOUT_KEEP_PLANES) */
};
struct st_styled;
/* The fonts of a styled layout: [0] the style's, then the fallbacks tried, in order, for a
 * character it lacks. The cues of a frame in key order (the earliest-starting first); more
 * than one only when they are stacked (text_rules.overlap = stack). Glyph cache epochs are
 * the caller's (one st_gcache_begin per public call): the functions below do not open one. */
#define ST_STYLED_FONTS 8
#define ST_STYLED_CUES 8
struct st_styled_cues { const uint8_t *text[ST_STYLED_CUES]; uint32_t bytes[ST_STYLED_CUES]; uint32_t n; };
int st_styled_is_blank(uint32_t cp);
int st_styled_pick(const struct st_font *const *fonts, uint32_t nfonts, uint32_t *cp);   /* font index (0 with no font: its box); -1 none needed */
int st_styled_layout(struct st_heap *h, struct st_gcache *c, const struct st_font *const *fonts, uint32_t nfonts,
                     const struct st_styled_cues *cues, const struct st_styled_params *p, struct st_styled **out);
int st_styled_region(struct st_styled *s, struct st_gcache *c);
const struct ub_st_rect *st_styled_regions(const struct st_styled *s);   /* canvas pixels */
/* new paint / effect / mask parameters on the same layout (layout keys unchanged) */
int st_styled_repaint(struct st_styled *s, const struct st_styled_params *p, struct st_gcache *c);
int st_styled_clone(const struct st_styled *s, struct st_styled **out);   /* lines and glyphs, not the composition */
int st_styled_compose(struct st_styled *s, struct st_gcache *c);
/* the composed region into dst, canvas point (ox, oy) at dst pixel (0, 0); *bb in dst */
int st_styled_render(struct st_styled *s, struct st_gcache *c, struct ub_st_surface *dst, int32_t ox, int32_t oy, uint32_t flags,
                     struct ub_st_rect *bb);
void st_styled_free(struct st_styled *s);

#endif
