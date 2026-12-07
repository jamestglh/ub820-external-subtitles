/* libubsubtext public ABI, version 1.
 *
 * One exported symbol: ub_subtext_get_api(). Every public structure starts with
 * uint32_t size; fields are only ever appended. UB_SUBTEXT_ABI changes only for an
 * incompatible change. Functions return 0 or a negative UB_ST_E* code. An engine is
 * single-threaded: all calls on one engine come from one owner thread.
 *
 * Status: ABI 1 FROZEN. The layout of every
 * structure below and the order of the function table do not change any more; additions
 * go to the end of a structure (ABI 1.x) and are found through its size field: a caller
 * that needs an appended field checks size >= offsetof(struct, field) + sizeof(field),
 * also on the table (api->size). ABI 1.1 (checkpoint 6) appends the styled path's entries
 * and statistics; an ABI 1.0 caller sees the same behaviour except that styles Classic
 * does not draw are now drawn (styled) instead of refused with UB_ST_ENOTIMPL.
 */
#ifndef UB_SUBTEXT_H
#define UB_SUBTEXT_H
#include <stdint.h>

#define UB_SUBTEXT_ABI 1u

enum {
 UB_ST_OK = 0, UB_ST_EINVAL = -1, UB_ST_ENOMEM = -2, UB_ST_ELIMIT = -3, UB_ST_EFORMAT = -4,
 UB_ST_ENOFONT = -5, UB_ST_EBACKEND = -6, UB_ST_ENOTIMPL = -7, UB_ST_EALIGN = -8, UB_ST_EBUSY = -9
};

/* ---- host services and limits ---- */
struct ub_st_host {
 uint32_t size;
 void (*log)(void *ctx, int level, const char *line);   /* may be NULL */
 uint64_t (*now_us)(void *ctx);                         /* monotonic; may be NULL */
 void *ctx;
 /* The player's symbols for the fw2311 backend (dlsym(RTLD_DEFAULT, name) in the player);
  * NULL: fw2311 is unavailable. The library itself never calls dlopen/dlsym. */
 void *(*resolve)(void *ctx, const char *symbol);
};
struct ub_st_limits {
 uint32_t size;
 uint32_t heap_bytes;          /* everything the engine allocates, FreeType included */
 uint32_t glyph_cache_bytes;
 uint32_t max_file_bytes;      /* subtitle file */
 uint32_t max_cues;
 uint32_t max_font_bytes;      /* one font file (it is held in the heap) */
 uint32_t freetype_bytes;      /* cap of the bundled FreeType's own allocations (within heap_bytes) */
};
/* 0 in any field of ub_st_limits selects its default: heap 8 MiB, glyph cache 1 MiB,
 * subtitle file 4 MiB, 200000 cues, font file 4 MiB, FreeType 2 MiB. */

/* ---- surfaces and regions ---- */
#define UB_ST_FORMAT_ARGB32 0u  /* 0xAARRGGBB little endian, straight alpha (DAVEX format 0) */
struct ub_st_surface {
 uint32_t size;
 uint8_t *pixels;              /* 4-byte aligned */
 int32_t stride;               /* bytes, >= width*4, multiple of 4 */
 int32_t width, height;        /* <= 4096 */
 uint32_t format;
};
struct ub_st_rect { int32_t x, y, w, h; };
/* UB_ST_RENDER_CLEAR: the layout region (clipped to dst) is zeroed, then written; meant for
 * standalone callers whose buffer does not track what it showed (room preview, tests). A
 * screen layer that clears the regions it showed before (single-buffered, or per buffer
 * slot when double-buffered) renders with flags 0: clearing twice only costs memory
 * bandwidth (0.9 ms for a Large 4-line cue on the A53).
 * UB_ST_RENDER_BLEND_OVER: blended over existing pixels (room plates); Classic pixels are
 * opaque, so for Classic it equals a plain write.
 * Both together: clear first, then write. */
#define UB_ST_RENDER_CLEAR      1u
#define UB_ST_RENDER_BLEND_OVER 2u
struct ub_st_render_opts {
 uint32_t size;
 int32_t dst_origin_x, dst_origin_y;   /* screen point that maps to dst pixel (0,0) */
 uint32_t flags;
};
#define UB_ST_MAX_REGIONS 4u

/* ---- style scopes (subtitle_style.cfg sections) ----
 * PRESET: built-in preset values (read-only); BASE: [style] for every profile;
 * SDR/HDR/DV: [style.sdr] [style.hdr] [style.dv] overrides; ALL: every writable scope. */
enum { UB_ST_SCOPE_PRESET = 0, UB_ST_SCOPE_BASE = 1, UB_ST_SCOPE_SDR = 2, UB_ST_SCOPE_HDR = 3, UB_ST_SCOPE_DV = 4,
       UB_ST_SCOPE_ALL = 15 };

/* ---- profiles and native attributes ---- */
enum { UB_ST_PROFILE_SDR = 0, UB_ST_PROFILE_HDR = 1, UB_ST_PROFILE_DV = 2, UB_ST_PROFILES = 3 };
struct ub_st_native_attrs {   /* the player's own OPTIONS values, used by Classic */
 uint32_t size;
 int32_t size_step;            /* 0 Normal, 1 Small, 2 Large (play_dat byte 2) */
 /* The OPTIONS menu value as the user sees it (play_dat byte 0, signed): positive moves
  * the subtitles up, negative down, 9 px per step at 1080 lines; clamped to -128..127.
  * Native stores its negation (attrs[2]): menu -15 -> attrs[2] +15 -> window y 779
  * (= 644 + 9 * 15, measured on the player). */
 int32_t position;
 int32_t font_percent;         /* /tmp/ti_font_size, default 122 */
 int32_t bottom_align;         /* Helper row patch at 0x1f98e */
 int32_t text_level;           /* 0..255 fill grey level (brightness) */
 int32_t charcode;             /* play_dat: 0 UTF-8 (default, auto-detect), 1 GB2312 */
};

/* ---- fonts ---- */
enum { UB_ST_BACKEND_AUTO = 0, UB_ST_BACKEND_FW2311 = 1, UB_ST_BACKEND_FT213 = 2, UB_ST_BACKEND_AUTO_CLASSIC = 3 };
struct ub_st_font_opts {
 uint32_t size;
 uint32_t backend;             /* UB_ST_BACKEND_* */
 uint32_t face_index;          /* face within a .ttc collection */
 uint32_t flags;               /* UB_ST_FONT_*; 0 before ABI 1.4 (an older library refuses others: EINVAL) */
 const char *family;           /* the name styles use (font.family), e.g. "rom:F015T"; copied */
};
/* ABI 1.4: font_add_memory uses the caller's bytes in place instead of copying
 * them into the heap; they must stay readable and unchanged while the engine lives (a
 * read-only mapping of a ROM font file). Not for font_add_path (EINVAL). */
#define UB_ST_FONT_BORROW 1u
struct ub_st_font_info {
 uint32_t size;
 char family[64], style[64];
 uint16_t weight, flags;       /* flags: 1 italic, 2 variable, 4 CFF outlines */
 uint16_t wght_min, wght_max;
 uint32_t glyphs;
 uint32_t polish_mask;         /* bit i set: i-th of ąćęłńóśźżĄĆĘŁŃÓŚŹŻ present (18 bits) */
 uint32_t backend;
 uint32_t backend_version;     /* FreeType that serves the font, major << 16 | minor << 8 | patch,
                                  asked at run time (2.13.3 for ft213, 2.3.11 for fw2311) */
};

/* ---- parse results ---- */
/* UB_ST_ENC_UNSUPPORTED: no encoding the library reads (subs_parse then returns UB_ST_EFORMAT);
 * before ABI 1.6 a UTF-32 BOM gave it, from 1.6 UTF-32 is read (UTF32LE, UTF32BE, by BOM only) */
enum { UB_ST_ENC_UNSUPPORTED = 0, UB_ST_ENC_UTF8 = 1, UB_ST_ENC_UTF16LE, UB_ST_ENC_UTF16BE, UB_ST_ENC_CP1250, UB_ST_ENC_ISO8859_2,
       UB_ST_ENC_CP1252, UB_ST_ENC_CP1251, UB_ST_ENC_GB2312,
       /* ABI 1.4: detected and decoded too; CP1255 and CP1256 decode, but Hebrew and
        * Arabic are laid out left to right until the engine has bidi */
       UB_ST_ENC_CP1253, UB_ST_ENC_CP1254, UB_ST_ENC_CP1257, UB_ST_ENC_ISO8859_5, UB_ST_ENC_ISO8859_7,
       UB_ST_ENC_ISO8859_9, UB_ST_ENC_ISO8859_13, UB_ST_ENC_ISO8859_15, UB_ST_ENC_KOI8R, UB_ST_ENC_CP1255,
       UB_ST_ENC_CP1256,
       /* ABI 1.6: detected by their BOM and decoded */
       UB_ST_ENC_UTF32LE, UB_ST_ENC_UTF32BE, UB_ST_ENC_COUNT };
/* encoding (ABI 1.4, appended): a UB_ST_ENC_* the caller chose (a manual override), used
 * instead of detection (a BOM of that encoding is still skipped); 0 = detect. An older
 * caller's smaller structure means 0. */
/* format: 0 the file's (ub_st_sniff, ub_subtext_sniff.h; a file it does not recognise is read
 * as SRT), or UB_ST_FORMAT_SRT / UB_ST_FORMAT_TMPLAYER (ABI 1.6) */
struct ub_st_parse_opts { uint32_t size; int32_t charcode; uint32_t format; uint32_t encoding; };
/* ABI 1.5: the encoding chooser's answer (enc_choice). Flags: ASK (confidence under
 * UB_ST_CHOICE_ASK_BELOW, not Unicode, not GB2312, 2..3 readings in the question and a line
 * that tells them apart), UNICODE (nothing to choose), NO_LINE (the readings differ but no
 * line shows it), NO_GLYPHS (an asked reading has Hebrew, Arabic or CJK letters). Samples:
 * UTF-8, NUL-terminated, about 44 characters, "…" where cut, tags dropped, a C1 control or
 * an undefined byte as U+25A1. The values equal subtitle_ops.h's UB_ENC_* flags. */
#define UB_ST_CHOICE_CANDS 16u
#define UB_ST_CHOICE_ASKED 3u
#define UB_ST_CHOICE_SAMPLE 112u
#define UB_ST_CHOICE_ASK_BELOW 10u
enum { UB_ST_CHOICE_ASK = 1u, UB_ST_CHOICE_UNICODE = 2u, UB_ST_CHOICE_NO_LINE = 8u, UB_ST_CHOICE_NO_GLYPHS = 16u };
struct ub_st_enc_cand { uint32_t enc, score; char sample[UB_ST_CHOICE_SAMPLE]; };   /* score: 0..100 against the best */
struct ub_st_enc_choice {
 uint32_t size;
 uint32_t detected, confidence, flags;
 uint32_t count, asked;              /* distinct readings in cand[]; how many the question shows (2..3, 0: none) */
 uint32_t sample_line;               /* the question's line in the file, 1-based (0: none) */
 struct ub_st_enc_cand cand[UB_ST_CHOICE_CANDS];
};
/* What a parse read and what it could not keep. skipped: cues with text that cannot show
 * (end not after start) and, from ABI 1.6, blocks of SRT text in no cue that hold a line
 * shaped like timing (from ABI 1.7 only those: a cue that lost its timing line, after a blank
 * line that ended a cue or before the first timing line); orphan (ABI 1.7): every other block
 * of SRT text in no cue after the first timing line (a note, numbers written "1.", a part
 * marker: dropped, no cue lost; counted in skipped in 1.6); bad_timing (ABI 1.6): every SRT
 * line shaped like a timing line that does not parse, wherever it is: one in a cue is that
 * cue's text (dialogue such as "10:30 -> 11:30", or a broken timing line with no blank line
 * before it), so it is a log figure, never a loss;
 * empty (ABI 1.6): cues with no text, nothing lost (before 1.6 counted in skipped);
 * limit_hits: lines, bytes or cues over a limit (cut or dropped). ABI 1.6 appends format,
 * empty and bad_timing; a caller's smaller report (up to bom) is still accepted and filled
 * up to its size. */
struct ub_st_parse_report {
 uint32_t size;
 uint32_t encoding, confidence;   /* confidence 0..100 */
 uint32_t cues, skipped, replaced; /* replaced: bytes decoded to U+FFFD */
 uint32_t limit_hits, bom;
 uint32_t format;                 /* ABI 1.6: UB_ST_FORMAT_* the file was read as */
 uint32_t empty, bad_timing;      /* ABI 1.6 */
 uint32_t orphan;                 /* ABI 1.7 */
};
/* ABI 1.6 subs_check: what of a file a style cannot show as written: characters no font of
 * the style draws (shown as its box; the first such code point), and Hebrew or Arabic
 * letters (laid out left to right: no bidi yet), each with the number of cues they are in. */
struct ub_st_subs_check { uint32_t size; uint32_t nofont, nofont_cues, first_nofont, rtl, rtl_cues; };

/* ---- opaque handles ---- */
struct ub_st_engine; struct ub_st_style_doc; struct ub_st_style; struct ub_st_subs; struct ub_st_layout;
/* First problem of a parse (line from 1, key, reason) and how many there were. */
struct ub_st_diag { uint32_t size; uint32_t line; char key[48]; char reason[80]; uint32_t problems; };
/* backend_classic: what draws Classic, UB_ST_BACKEND_FW2311 (exact) or UB_ST_BACKEND_FT213
 * ("classic-approx", hosts without the player's FreeType), 0 before the first layout. */
struct ub_st_stats { uint32_t size; uint32_t heap_used, heap_peak, cache_used, cache_hits, cache_misses, backend_classic;
                     uint32_t freetype_used, fonts, cache_evictions;
                     /* ABI 1.1: layouts made by the styled path (restyles included), and styled
                        layouts shown as Classic because their font failed (the fail-safe) */
                     uint32_t styled_layouts, styled_fallbacks; };
/* Visible cues at one moment. generation is unique and non-zero per ub_st_subs instance
 * (a reloaded file gets a new one), so keys of different files never alias. */
struct ub_st_frame_key { uint32_t size; uint32_t n; uint32_t cue[8]; uint32_t generation; };
/* One cue as parsed: UTF-8 with the file's tags kept; number = SRT cue number (0 if
 * absent), order = position in the file. Shadow mode compares texts after decoding. */
struct ub_st_cue_view { uint32_t size; int64_t start90k, end90k; const char *utf8; uint32_t bytes; uint32_t number, order; };

/* ---- ABI 1.1: styled rendering and the room's previews (appended, ABI 1 unchanged) ----
 * Styles Classic does not draw are rendered by the styled path (FreeType 2.13.3 fonts):
 * canvas geometry, outline, shadow, box, spacing, wrap. A character the style's font
 * lacks comes from the font_set_fallbacks fonts; tabs and other blanks a font lacks are
 * spaces, zero-width and format characters take no room. On the screen, a cue the styled
 * path cannot make (no bundled font, a character no font has, the heap or cache limits) is
 * shown as Classic with the player's settings (stats.styled_fallbacks, each reason logged
 * once). Tags with text_rules.tags = styled: <i>, <b>, <font color>; <u> and <s> are
 * not drawn. Memory: a styled layout keeps 4 bytes per pixel of its region and needs about
 * 3 more while it is made; 8 MiB of heap holds two typical 1080p cues, a 4K preview with
 * large effects wants 32 MiB or more. Layout options describe the canvas a
 * preview is drawn for: its size (a 4K or 720p output, a thumbnail), the picture inside it
 * (letterbox / pillarbox simulations: margins and permille values refer to the picture),
 * and a scale. NULL options = the 1920x1080 screen, picture = canvas, scale 1. Classic
 * draws only that default (other options: UB_ST_ENOTIMPL). */
struct ub_st_layout_opts {
 uint32_t size;
 int32_t canvas_w, canvas_h;          /* 0: 1920 x 1080 */
 struct ub_st_rect picture;           /* w = 0: the whole canvas */
 uint32_t scale_q16;                  /* 0: 65536 (1.0); styles' 1080-line px values are scaled by canvas_h / 1080 too */
 uint32_t flags;                      /* UB_ST_LAYOUT_KEEP_PLANES or 0 */
};
/* A styled layout keeps its coverage planes (fill, tag-coloured fill, outline, shadow: one
 * to four bytes per region pixel more, with the tags, the outline and the shadow's
 * resolution), so layout_restyle recomposes from them without placing glyphs or blurring
 * the shadow again, as long as what they depend on is unchanged: the region and the
 * outline, shadow and opacity values (a colour change: the room's live colour preview);
 * otherwise they are made again. No effect on Classic. */
#define UB_ST_LAYOUT_KEEP_PLANES 1u
/* What separates two styles (style_changes), so the room re-renders only what it must:
 * layout_restyle keeps the layout's lines and glyphs when only these classes change. */
#define UB_ST_CHANGE_LAYOUT 1u    /* font, size, layout, tags, backend, hinting: a new layout */
#define UB_ST_CHANGE_MASKS  2u    /* outline on/off, width, softness: new outline masks */
#define UB_ST_CHANGE_EFFECTS 4u   /* shadow offset / blur / on, box mode / padding / radius / on */
#define UB_ST_CHANGE_PAINT  8u    /* colours, opacities, brightness: composition only */

/* The table. Contracts common to every entry:
 * - outputs (*out handles, counts) are cleared first and set only on success;
 * - a structure whose size field is smaller than the version the library knows is
 *   refused (UB_ST_EINVAL) unless the field list says older sizes are accepted
 *   (ub_st_host without resolve, ub_st_limits without max_font_bytes);
 * - handles belong to the engine that made them; everything is freed by its own _free,
 *   and engine_destroy frees fonts and the cache (styles, documents, subtitles and
 *   layouts must be freed before it).
 * Entries:
 * - font_add_path: backend FW2311 opens through host.resolve (the player's FreeType),
 *   FT213 reads the file (at most max_font_bytes) into the heap, AUTO = FT213,
 *   AUTO_CLASSIC = FW2311 when available, else FT213. font_add_memory copies (FT213 only),
 *   or with UB_ST_FONT_BORROW (ABI 1.4) uses the caller's bytes where they are.
 * - font_set_fallbacks: the chain tried glyph by glyph for a character a layout's font
 *   lacks: a look takes the chain's FT213 fonts; Classic (since ABI 1.4) the chain's fonts
 *   on its own font's backend, at most 3; a character no font has keeps Classic's .notdef.
 * - font_remove: UB_ST_EBUSY while a layout uses the font.
 * - style_doc_*: subtitle_style.cfg (st_cfg.c): parse keeps comments and unknown keys,
 *   serialize writes them back with only the changes applied (used = bytes needed, also
 *   when cap is too small or out is NULL), get returns the effective value of a scope and
 *   *from the scope it comes from, set/unset/reset work on BASE/SDR/HDR/DV (PRESET:
 *   only key "preset"; ALL: reset only).
 * - style_resolve: preset -> [style] -> [style.<profile>] with the player's attributes;
 *   doc may be NULL (pure preset).
 * - frame_layout / text_layout: a style Classic draws (every key it would show differently
 *   at its Classic value) is laid out bit-exact as native; any other style by the styled
 *   path, which falls back to Classic when its font is missing or cannot render the cue.
 *   Every look shows every visible cue (subs_at: up to 8, those that started first), stacked:
 *   the earliest nearest the anchor's edge (Classic: at the bottom), each later one beyond it
 *   (since ABI 1.6; text_rules.overlap changes nothing: a file may still carry it, and a look
 *   that differs from Classic only in it is Classic). Classic shows at most 16
 *   lines: a later cue that does not fit whole waits until an earlier one ends.
 * - layout_regions / frame_render: regions in screen coordinates (1920x1080); render maps
 *   screen point (dst_origin_x, dst_origin_y) to dst pixel (0,0), clips to dst and returns
 *   regions (screen coordinates) covering every pixel it changed, cleared ones included;
 *   with no room for the list (cap 0) and something to change it fails before writing.
 * - warm_glyphs: 1 while more remains (call again), 0 when done; a styled style warms its
 *   coverage and outline masks for the screen.
 * ABI 1.1:
 * - frame_layout_ex / text_layout_ex: as frame_layout / text_layout with layout options
 *   (NULL = the defaults); regions are then in canvas pixels. A styled layout is composed
 *   when it is made and keeps its pixels, so frame_render is a copy: a host shows a cue
 *   change at copy cost by laying out the next key ahead of time (subs_at's next change),
 *   and the room renders one layout onto several plates for nothing. Budget contract:
 *   render at display <= 3 ms on the A53 with the cue prepared ahead;
 *   preparation and a cold first cue after a seek are reported, not bound.
 * - layout_restyle: a new layout of the same cues, on the same canvas, with another style;
 *   when the styles differ only in MASKS / EFFECTS / PAINT, lines and glyph placement are
 *   reused, else the cues are laid out again under the new style's rules (which cues,
 *   their order, Classic). Equal to a fresh layout either way. The old layout stays valid.
 * - style_changes: the UB_ST_CHANGE_* classes in which a and b differ (0: same look; the
 *   player's attributes count as LAYOUT, brightness as PAINT). */
struct ub_subtext_api {
 uint32_t size, abi;
 const char *version;
 int  (*engine_create)(const struct ub_st_host *, const struct ub_st_limits *, struct ub_st_engine **);
 void (*engine_destroy)(struct ub_st_engine *);
 int  (*engine_stats)(struct ub_st_engine *, struct ub_st_stats *);
 int  (*font_add_path)(struct ub_st_engine *, const char *path, const struct ub_st_font_opts *, uint32_t *font_id);
 int  (*font_add_memory)(struct ub_st_engine *, const void *data, uint32_t n, const struct ub_st_font_opts *, uint32_t *font_id);
 int  (*font_remove)(struct ub_st_engine *, uint32_t font_id);   /* UB_ST_EBUSY while a layout uses it (styles name
                                                                    families and do not hold fonts) */
 int  (*font_set_fallbacks)(struct ub_st_engine *, const uint32_t *font_ids, uint32_t n);
 int  (*font_query_info)(struct ub_st_engine *, uint32_t font_id, struct ub_st_font_info *);
 int  (*style_doc_parse)(struct ub_st_engine *, const char *text, uint32_t n, struct ub_st_style_doc **, struct ub_st_diag *);
 int  (*style_doc_serialize)(const struct ub_st_style_doc *, char *out, uint32_t cap, uint32_t *used);
 void (*style_doc_free)(struct ub_st_style_doc *);
 int  (*style_set)(struct ub_st_style_doc *, uint32_t scope, const char *key, const char *value);
 /* Effective value of key for scope; *from = the scope it comes from (inherited or own). */
 int  (*style_get)(const struct ub_st_style_doc *, uint32_t scope, const char *key, char *out, uint32_t cap, uint32_t *from);
 int  (*style_unset)(struct ub_st_style_doc *, uint32_t scope, const char *key);   /* back to inherited */
 int  (*style_reset)(struct ub_st_style_doc *, uint32_t scope);                     /* scope or UB_ST_SCOPE_ALL */
 int  (*style_resolve)(struct ub_st_engine *, const struct ub_st_style_doc *, uint32_t profile, const struct ub_st_native_attrs *, struct ub_st_style **);
 void (*style_free)(struct ub_st_style *);
 int  (*subs_parse)(struct ub_st_engine *, const void *bytes, uint32_t n, const struct ub_st_parse_opts *, struct ub_st_subs **, struct ub_st_parse_report *);
 void (*subs_free)(struct ub_st_subs *);
 /* next_change90k may be NULL; it is INT64_MAX when no cue starts or ends after t90k */
 int  (*subs_at)(const struct ub_st_subs *, int64_t t90k, struct ub_st_frame_key *, int64_t *next_change90k);
 int  (*subs_cue)(const struct ub_st_subs *, uint32_t index, struct ub_st_cue_view *);
 int  (*frame_layout)(struct ub_st_engine *, const struct ub_st_style *, const struct ub_st_subs *, const struct ub_st_frame_key *, struct ub_st_layout **);
 int  (*layout_regions)(const struct ub_st_layout *, struct ub_st_rect *out, uint32_t cap, uint32_t *n);
 int  (*frame_render)(struct ub_st_engine *, const struct ub_st_layout *, struct ub_st_surface *, const struct ub_st_render_opts *, struct ub_st_rect *regions, uint32_t cap, uint32_t *n);
 void (*layout_free)(struct ub_st_layout *);
 int  (*warm_glyphs)(struct ub_st_engine *, const struct ub_st_style *, const struct ub_st_subs *, uint32_t budget_us);
 int  (*text_layout)(struct ub_st_engine *, const struct ub_st_style *, const char *utf8_with_tags, struct ub_st_layout **);
 /* ---- ABI 1.1 (appended; present when api->size covers them) ---- */
 int  (*frame_layout_ex)(struct ub_st_engine *, const struct ub_st_style *, const struct ub_st_subs *, const struct ub_st_frame_key *,
                         const struct ub_st_layout_opts *, struct ub_st_layout **);
 int  (*text_layout_ex)(struct ub_st_engine *, const struct ub_st_style *, const char *utf8_with_tags, const struct ub_st_layout_opts *,
                        struct ub_st_layout **);
 int  (*layout_restyle)(struct ub_st_engine *, const struct ub_st_layout *, const struct ub_st_style *, struct ub_st_layout **);
 int  (*style_changes)(const struct ub_st_style *a, const struct ub_st_style *b, uint32_t *classes);
 /* ---- ABI 1.2 and 1.3: retired (one engine) ----
  * classic_lines and srt_export served the native engine's export, which is gone:
  * both are NULL, their slots kept so that later entries keep their offsets. */
 void (*retired_classic_lines)(void);
 void (*retired_srt_export)(void);
 /* ---- ABI 1.5 (appended; present when api->size covers it) ---- */
 /* The encoding chooser: a subtitle file's distinct readings, the most likely first
  * (cand[0] is what detection reads), one line of the file in each, and whether to ask the
  * viewer (UB_ST_CHOICE_ASK; the caller also checks its stored answers). charcode 1: GB2312
  * (as subs_parse). out->size first; UB_ST_ELIMIT over max_file_bytes. */
 int  (*enc_choice)(struct ub_st_engine *, const void *bytes, uint32_t n, int32_t charcode, struct ub_st_enc_choice *out);
 /* ---- ABI 1.6 (appended; present when api->size covers it) ---- */
 /* the style's fonts against every character of the file (struct ub_st_subs_check) */
 int  (*subs_check)(struct ub_st_engine *, const struct ub_st_style *, const struct ub_st_subs *, struct ub_st_subs_check *out);
};

#if defined(__GNUC__)
__attribute__((visibility("default")))
#endif
const struct ub_subtext_api *ub_subtext_get_api(uint32_t abi);

#endif
