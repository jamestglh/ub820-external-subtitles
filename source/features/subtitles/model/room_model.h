/* Subtitle Configurator: the style model the room edits (subtitle_style.cfg), without any
 * platform code. Included by room.c (menu payload in apl_dispsrv) and by host tests.
 *
 * libubsubtext is the reference: the 45 keys, their types, limits and Classic values are
 * one schema for both (ub_subtext_schema.h), the looks are its presets (ub_subtext_looks.h, one list for both),
 * and the document editor below mirrors st_cfg.c: parse keeps comments, blank lines,
 * unknown sections and keys, the order and the line endings; a changed key is rewritten in
 * place (its inline comment kept), a new one goes to the end of its section, a removed one
 * disappears, duplicates collapse onto the last one. tests/features/subtitles/model/room_model_test.c holds the two
 * to the same answers (tables, values, every serialization of a corpus of edits), because
 * the payload cannot carry the library itself: payload code has no integer division (the
 * player's programs do not export __aeabi_*div), no heap and no ELF constructors.
 *
 * Scopes are the library's: UB_ST_SCOPE_PRESET 0, BASE 1 ([style], every screen), SDR 2,
 * HDR 3, DV 4 ([style.sdr|hdr|dv], only what differs). Values are held as the library
 * holds them: px in 1/64 px, lengths as px*2 (q6) or permille*2+1, colours 0xRRGGBB. */
#ifndef UB_ROOM_MODEL_H
#define UB_ROOM_MODEL_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "lib/subtext/include/ub_subtext_looks.h"
#include "lib/subtext/include/ub_subtext_schema.h"

#define RM_SCOPE_PRESET 0u
#define RM_SCOPE_BASE 1u
#define RM_SCOPE_SDR 2u
#define RM_SCOPE_HDR 3u
#define RM_SCOPE_DV 4u
#define RM_SCOPES 4u                 /* writable: BASE, SDR, HDR, DV (index scope-1) */
enum { RK_ENUM = UB_ST_T_ENUM, RK_INT = UB_ST_T_INT, RK_PX = UB_ST_T_PX, RK_PCT = UB_ST_T_PCT, RK_COLOR = UB_ST_T_COLOR,
       RK_BOOL = UB_ST_T_BOOL, RK_FAMILY = UB_ST_T_FAMILY, RK_BRIGHT = UB_ST_T_BRIGHT, RK_LEN = UB_ST_T_LEN };
/* RG_NONE: a key the room keeps as a file has it but never offers (text_rules.overlap: every look stacks
 * overlapping cues, so the key changes nothing) */
enum { RG_TEXT, RG_OUTLINE, RG_SHADOW, RG_BOX, RG_LAYOUT, RG_ADV, RG_N, RG_NONE = RG_N };
#define RM_FAMILY_MAX 48u
#define RM_PX(v) UB_ST_PX(v)
#define RM_LEN_PX(q6) UB_ST_LEN_PX(q6)
#define RM_LEN_PM(pm) UB_ST_LEN_PM(pm)
struct rm_key { const char *name, *label; unsigned char group, kind; int32_t min, max; const char *enums; int32_t def; };
/* The keys, their types, limits and Classic values: the one schema libubsubtext also expands
 * (lib/subtext/include/ub_subtext_schema.h). The Details tab's words for each key (v2:
 * "Synthetic bold", "Size mode", "From bottom"/"From top") are the room's own, set by key id. */
#define RM_KEY_ROW(ID, n, type, lo, hi, en, cl) \
 [UB_ST_K_##ID].name = n, [UB_ST_K_##ID].kind = UB_ST_T_##type, [UB_ST_K_##ID].min = lo, [UB_ST_K_##ID].max = hi, \
 [UB_ST_K_##ID].enums = en, [UB_ST_K_##ID].def = cl,
static const struct rm_key rm_keys[UB_ST_KEYS] = {
 UB_ST_SCHEMA(RM_KEY_ROW)
 [UB_ST_K_FONT_FAMILY].label = "Font", [UB_ST_K_FONT_FAMILY].group = RG_TEXT,
 [UB_ST_K_FONT_SIZE_MODE].label = "Size mode", [UB_ST_K_FONT_SIZE_MODE].group = RG_TEXT,
 [UB_ST_K_FONT_SIZE].label = "Size", [UB_ST_K_FONT_SIZE].group = RG_TEXT,
 [UB_ST_K_FONT_WEIGHT].label = "Weight", [UB_ST_K_FONT_WEIGHT].group = RG_TEXT,
 [UB_ST_K_FONT_ITALIC].label = "Italic", [UB_ST_K_FONT_ITALIC].group = RG_TEXT,
 [UB_ST_K_FONT_SYNTH_BOLD].label = "Synthetic bold", [UB_ST_K_FONT_SYNTH_BOLD].group = RG_TEXT,
 [UB_ST_K_TEXT_COLOR].label = "Colour", [UB_ST_K_TEXT_COLOR].group = RG_TEXT,
 [UB_ST_K_TEXT_OPACITY].label = "Opacity", [UB_ST_K_TEXT_OPACITY].group = RG_TEXT,
 [UB_ST_K_TEXT_BRIGHTNESS].label = "Brightness", [UB_ST_K_TEXT_BRIGHTNESS].group = RG_TEXT,
 [UB_ST_K_OUTLINE_ENABLED].label = "Outline", [UB_ST_K_OUTLINE_ENABLED].group = RG_OUTLINE,
 [UB_ST_K_OUTLINE_MODE].label = "Style", [UB_ST_K_OUTLINE_MODE].group = RG_OUTLINE,
 [UB_ST_K_OUTLINE_COLOR].label = "Colour", [UB_ST_K_OUTLINE_COLOR].group = RG_OUTLINE,
 [UB_ST_K_OUTLINE_OPACITY].label = "Opacity", [UB_ST_K_OUTLINE_OPACITY].group = RG_OUTLINE,
 [UB_ST_K_OUTLINE_WIDTH].label = "Width", [UB_ST_K_OUTLINE_WIDTH].group = RG_OUTLINE,
 [UB_ST_K_OUTLINE_SOFTNESS].label = "Softness", [UB_ST_K_OUTLINE_SOFTNESS].group = RG_OUTLINE,
 [UB_ST_K_SHADOW_ENABLED].label = "Shadow", [UB_ST_K_SHADOW_ENABLED].group = RG_SHADOW,
 [UB_ST_K_SHADOW_COLOR].label = "Colour", [UB_ST_K_SHADOW_COLOR].group = RG_SHADOW,
 [UB_ST_K_SHADOW_OPACITY].label = "Opacity", [UB_ST_K_SHADOW_OPACITY].group = RG_SHADOW,
 [UB_ST_K_SHADOW_DX].label = "Offset sideways", [UB_ST_K_SHADOW_DX].group = RG_SHADOW,
 [UB_ST_K_SHADOW_DY].label = "Offset down", [UB_ST_K_SHADOW_DY].group = RG_SHADOW,
 [UB_ST_K_SHADOW_BLUR].label = "Blur", [UB_ST_K_SHADOW_BLUR].group = RG_SHADOW,
 [UB_ST_K_BOX_ENABLED].label = "Box", [UB_ST_K_BOX_ENABLED].group = RG_BOX,
 [UB_ST_K_BOX_MODE].label = "Shape", [UB_ST_K_BOX_MODE].group = RG_BOX,
 [UB_ST_K_BOX_COLOR].label = "Colour", [UB_ST_K_BOX_COLOR].group = RG_BOX,
 [UB_ST_K_BOX_OPACITY].label = "Opacity", [UB_ST_K_BOX_OPACITY].group = RG_BOX,
 [UB_ST_K_BOX_PADDING_X].label = "Padding at the sides", [UB_ST_K_BOX_PADDING_X].group = RG_BOX,
 [UB_ST_K_BOX_PADDING_Y].label = "Padding above and below", [UB_ST_K_BOX_PADDING_Y].group = RG_BOX,
 [UB_ST_K_BOX_RADIUS].label = "Corner radius", [UB_ST_K_BOX_RADIUS].group = RG_BOX,
 [UB_ST_K_LAYOUT_GEOMETRY].label = "Placement", [UB_ST_K_LAYOUT_GEOMETRY].group = RG_LAYOUT,
 [UB_ST_K_LAYOUT_ANCHOR].label = "Anchor", [UB_ST_K_LAYOUT_ANCHOR].group = RG_LAYOUT,
 [UB_ST_K_LAYOUT_MARGIN_L].label = "Margin left", [UB_ST_K_LAYOUT_MARGIN_L].group = RG_LAYOUT,
 [UB_ST_K_LAYOUT_MARGIN_R].label = "Margin right", [UB_ST_K_LAYOUT_MARGIN_R].group = RG_LAYOUT,
 [UB_ST_K_LAYOUT_MARGIN_V].label = "From bottom", [UB_ST_K_LAYOUT_MARGIN_V].group = RG_LAYOUT,
 [UB_ST_K_LAYOUT_ALIGN].label = "Alignment", [UB_ST_K_LAYOUT_ALIGN].group = RG_LAYOUT,
 [UB_ST_K_LAYOUT_LINE_SPACING].label = "Line spacing", [UB_ST_K_LAYOUT_LINE_SPACING].group = RG_LAYOUT,
 [UB_ST_K_LAYOUT_LETTER_SPACING].label = "Letter spacing", [UB_ST_K_LAYOUT_LETTER_SPACING].group = RG_LAYOUT,
 [UB_ST_K_LAYOUT_MAX_WIDTH].label = "Maximum width", [UB_ST_K_LAYOUT_MAX_WIDTH].group = RG_LAYOUT,
 [UB_ST_K_LAYOUT_WRAP].label = "Line breaks", [UB_ST_K_LAYOUT_WRAP].group = RG_LAYOUT,
 [UB_ST_K_LAYOUT_MAX_LINES].label = "Maximum lines", [UB_ST_K_LAYOUT_MAX_LINES].group = RG_LAYOUT,
 [UB_ST_K_RENDER_AA].label = "Edge smoothing", [UB_ST_K_RENDER_AA].group = RG_ADV,
 [UB_ST_K_RENDER_ALPHA].label = "Edge transparency", [UB_ST_K_RENDER_ALPHA].group = RG_ADV,
 [UB_ST_K_RENDER_BACKEND].label = "Rasterizer", [UB_ST_K_RENDER_BACKEND].group = RG_ADV,
 [UB_ST_K_RENDER_HINTING].label = "Hinting", [UB_ST_K_RENDER_HINTING].group = RG_ADV,
 [UB_ST_K_RULES_TAGS].label = "Tags in the file", [UB_ST_K_RULES_TAGS].group = RG_ADV,
 [UB_ST_K_RULES_OVERLAP].label = "Overlapping lines", [UB_ST_K_RULES_OVERLAP].group = RG_NONE,
};
#undef RM_KEY_ROW
#define RM_KEYS 45u
_Static_assert(RM_KEYS == (unsigned)UB_ST_KEYS, "the style model has the schema's 45 keys");
enum { RMK_FAMILY = UB_ST_K_FONT_FAMILY, RMK_SIZE_MODE = UB_ST_K_FONT_SIZE_MODE, RMK_SIZE = UB_ST_K_FONT_SIZE, RMK_WEIGHT = UB_ST_K_FONT_WEIGHT, RMK_SYNTH_BOLD = UB_ST_K_FONT_SYNTH_BOLD, RMK_TEXT_COLOR = UB_ST_K_TEXT_COLOR, RMK_BRIGHTNESS = UB_ST_K_TEXT_BRIGHTNESS, RMK_OUTLINE_ON = UB_ST_K_OUTLINE_ENABLED, RMK_OUTLINE_MODE = UB_ST_K_OUTLINE_MODE, RMK_OUTLINE_COLOR = UB_ST_K_OUTLINE_COLOR, RMK_OUTLINE_WIDTH = UB_ST_K_OUTLINE_WIDTH, RMK_OUTLINE_SOFT = UB_ST_K_OUTLINE_SOFTNESS, RMK_SHADOW_ON = UB_ST_K_SHADOW_ENABLED, RMK_BOX_ON = UB_ST_K_BOX_ENABLED, RMK_BOX_MODE = UB_ST_K_BOX_MODE, RMK_GEOMETRY = UB_ST_K_LAYOUT_GEOMETRY, RMK_ANCHOR = UB_ST_K_LAYOUT_ANCHOR, RMK_MARGIN_L = UB_ST_K_LAYOUT_MARGIN_L, RMK_MARGIN_R = UB_ST_K_LAYOUT_MARGIN_R, RMK_MARGIN_V = UB_ST_K_LAYOUT_MARGIN_V, RMK_MAX_WIDTH = UB_ST_K_LAYOUT_MAX_WIDTH, RMK_AA = UB_ST_K_RENDER_AA, RMK_ALPHA = UB_ST_K_RENDER_ALPHA, RMK_BACKEND = UB_ST_K_RENDER_BACKEND };
static const char RM_CLASSIC_FAMILY[] = UB_ST_CLASSIC_FAMILY;
#define RM_LEN_MAX_PX RM_PX(1080)

struct rm_vals { int32_t v[RM_KEYS]; char family[RM_FAMILY_MAX]; };

static int rm_key_find(const char *name, uint32_t len) {
 uint32_t i;
 for (i = 0; i < RM_KEYS; i++) if (strlen(rm_keys[i].name) == len && !memcmp(rm_keys[i].name, name, len)) return (int)i;
 return -1;
}

/* ---- values (the library's syntax; no integer division) ---- */
static int rm_digit(char c) { return c >= '0' && c <= '9'; }
static int rm_suffix(const char *s, uint32_t n, const char *suf, uint32_t *body) {
 uint32_t k = (uint32_t)strlen(suf);
 if (n < k || memcmp(s + n - k, suf, k)) return 0;
 *body = n - k;
 return 1;
}
/* [-]digits[.digits] in 1/64 units rounded half away from zero, exactly as st_style.c:
 * the fraction f/10^d becomes f*10^(6-d) millionths, then the k in 0..64 for which
 * k*2e6 <= frac*128 + 1e6 < (k+1)*2e6. */
static int rm_parse_q6(const char *s, uint32_t n, int32_t *q) {
 uint32_t i = 0, w = 0, fd = 0, wd = 0;
 int64_t whole = 0, frac = 0, v, k, t;
 int neg = 0;
 if (i < n && (s[i] == '-' || s[i] == '+')) neg = s[i++] == '-';
 while (i < n && rm_digit(s[i])) { if (++wd > 9) return 0; whole = whole * 10 + (s[i++] - '0'); w = 1; }
 if (i < n && s[i] == '.') {
  i++;
  while (i < n && rm_digit(s[i])) { if (++fd > 6) return 0; frac = frac * 10 + (s[i++] - '0'); }
  if (!fd) return 0;
 }
 if (i != n || (!w && !fd)) return 0;
 while (fd < 6) { frac *= 10; fd++; }
 t = frac * 128 + 1000000;
 for (k = 0; k < 64 && (k + 1) * 2000000 <= t; k++) {}
 v = whole * 64 + k;
 if (v > 0x3FFFFFFF) return 0;
 *q = (int32_t)(neg ? -v : v);
 return 1;
}
static int rm_parse_int(const char *s, uint32_t n, int32_t *out) {
 uint32_t i = 0;
 int64_t v = 0;
 int neg = 0;
 if (i < n && (s[i] == '-' || s[i] == '+')) neg = s[i++] == '-';
 if (i == n || n - i > 9) return 0;
 for (; i < n; i++) { if (!rm_digit(s[i])) return 0; v = v * 10 + (s[i] - '0'); }
 *out = (int32_t)(neg ? -v : v);
 return 1;
}
static int rm_enum_find(const char *list, const char *s, uint32_t n) {
 int idx = 0;
 const char *p = list;
 while (p && *p) {
  const char *e = strchr(p, '|');
  uint32_t len = e ? (uint32_t)(e - p) : (uint32_t)strlen(p);
  if (len == n && !memcmp(p, s, n)) return idx;
  idx++;
  p = e ? e + 1 : 0;
 }
 return -1;
}
static int rm_hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static int rm_family_ok(const char *s, uint32_t n) {
 uint32_t i, body;
 if (n >= RM_FAMILY_MAX) return 0;
 if (n > 4 && !memcmp(s, "rom:", 4)) body = 4;
 else if (n > 8 && !memcmp(s, "bundled:", 8)) body = 8;
 else if (n == 21 && !memcmp(s, "user:", 5)) { for (i = 5; i < n; i++) if (rm_hexv(s[i]) < 0) return 0; return 1; }
 else return 0;
 for (i = body; i < n; i++)
  if (!((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z') || rm_digit(s[i]) || s[i] == '-' || s[i] == '_' || s[i] == '.')) return 0;
 return 1;
}
/* 0 and *v set, or -1 (invalid: the key stays inherited, as in the library). */
static int rm_value_parse(uint32_t key, const char *s, uint32_t n, int32_t *v, char family[RM_FAMILY_MAX]) {
 const struct rm_key *k;
 uint32_t body;
 int32_t x;
 if (key >= RM_KEYS || !s || !v) return -1;
 k = &rm_keys[key];
 switch (k->kind) {
  case RK_ENUM: if ((x = rm_enum_find(k->enums, s, n)) < 0) return -1; break;
  case RK_INT: if (!rm_parse_int(s, n, &x)) return -1; break;
  case RK_PX: if (!rm_suffix(s, n, "px", &body) || !rm_parse_q6(s, body, &x)) return -1; break;
  case RK_PCT: if (!rm_suffix(s, n, "%", &body) || !rm_parse_int(s, body, &x)) return -1; break;
  case RK_BOOL: if (n == 2 && !memcmp(s, "on", 2)) x = 1; else if (n == 3 && !memcmp(s, "off", 3)) x = 0; else return -1; break;
  case RK_COLOR: {
   uint32_t i, c = 0;
   if (n != 7 || s[0] != '#') return -1;
   for (i = 1; i < 7; i++) { int h = rm_hexv(s[i]); if (h < 0) return -1; c = c << 4 | (uint32_t)h; }
   x = (int32_t)c;
   break;
  }
  case RK_BRIGHT:
   if (n == 6 && !memcmp(s, "native", 6)) { *v = -1; return 0; }
   if (!rm_suffix(s, n, "%", &body) || !rm_parse_int(s, body, &x) || x < 0) return -1;
   break;
  case RK_LEN: {
   int32_t q;
   if (rm_suffix(s, n, "px", &body)) {
    if (!rm_parse_q6(s, body, &q) || q < 0 || q > RM_LEN_MAX_PX) return -1;
    *v = RM_LEN_PX(q); return 0;
   }
   if (rm_suffix(s, n, "\xE2\x80\xB0", &body) || rm_suffix(s, n, "permille", &body)) {
    if (!rm_parse_int(s, body, &q) || q < 0 || q > 1000) return -1;
    *v = RM_LEN_PM(q); return 0;
   }
   return -1;
  }
  case RK_FAMILY:
   if (!family || !rm_family_ok(s, n)) return -1;
   memcpy(family, s, n); family[n] = 0; *v = 0;
   return 0;
  default: return -1;
 }
 if (x < k->min || x > k->max) return -1;
 *v = x;
 return 0;
}
/* exact decimal of q / 64 (1/64 = 0.015625: at most six fractional digits) */
static int rm_format_q6(int32_t q, char *o, size_t cap) {
 uint32_t a = q < 0 ? (uint32_t)-(int64_t)q : (uint32_t)q, f = (a & 63u) * 15625u;
 char fr[8];
 int k;
 if (!f) return snprintf(o, cap, "%s%u", q < 0 ? "-" : "", a >> 6);
 snprintf(fr, sizeof fr, "%06u", f);
 for (k = 6; k > 0 && fr[k - 1] == '0'; k--) {}
 fr[k] = 0;
 return snprintf(o, cap, "%s%u.%s", q < 0 ? "-" : "", a >> 6, fr);
}
/* The canonical text of a value (what the library writes), or "" if it cannot be shown. */
static const char *rm_value_format(uint32_t key, int32_t v, const char *family, char *out, size_t cap) {
 const struct rm_key *k;
 char b[64];
 if (!out || !cap) return "";
 out[0] = 0;
 if (key >= RM_KEYS) return out;
 k = &rm_keys[key];
 b[0] = 0;
 switch (k->kind) {
  case RK_ENUM: {
   const char *p = k->enums, *e;
   int32_t i;
   for (i = 0; i < v && p; i++) { p = strchr(p, '|'); if (p) p++; }
   if (!p || v < 0) return out;
   e = strchr(p, '|');
   snprintf(b, sizeof b, "%.*s", (int)(e ? (size_t)(e - p) : strlen(p)), p);
   break;
  }
  case RK_INT: snprintf(b, sizeof b, "%d", (int)v); break;
  case RK_PX: rm_format_q6(v, b, sizeof b - 2); strcat(b, "px"); break;
  case RK_PCT: snprintf(b, sizeof b, "%d%%", (int)v); break;
  case RK_BOOL: snprintf(b, sizeof b, "%s", v ? "on" : "off"); break;
  case RK_COLOR: snprintf(b, sizeof b, "#%06X", (unsigned)v & 0xFFFFFFu); break;
  case RK_BRIGHT: if (v < 0) snprintf(b, sizeof b, "native"); else snprintf(b, sizeof b, "%d%%", (int)v); break;
  case RK_LEN:
   if (v & 1) snprintf(b, sizeof b, "%d\xE2\x80\xB0", (int)(v >> 1));
   else { rm_format_q6(v >> 1, b, sizeof b - 2); strcat(b, "px"); }
   break;
  case RK_FAMILY: snprintf(b, sizeof b, "%s", family ? family : ""); break;
  default: return out;
 }
 if (strlen(b) + 1 > cap) return out;
 memcpy(out, b, strlen(b) + 1);
 return out;
}

/* ---- looks (the library's presets) ---- */
#define RM_LOOK_ENTRY(id, name, keys) {id, name, keys},
static const struct { const char *id, *name, *keys; } rm_looks[UB_ST_LOOKS] = { UB_ST_LOOK_LIST(RM_LOOK_ENTRY) };
#undef RM_LOOK_ENTRY
static int rm_look_find(const char *id) {
 int i;
 for (i = 0; i < UB_ST_LOOKS; i++) if (!strcmp(rm_looks[i].id, id)) return i;
 return -1;
}
/* Classic's values, plus the look's keys (st_style_preset_vals). */
static void rm_look_vals(int look, struct rm_vals *out) {
 uint32_t i;
 const char *p;
 memset(out, 0, sizeof *out);
 for (i = 0; i < RM_KEYS; i++) out->v[i] = rm_keys[i].def;
 memcpy(out->family, RM_CLASSIC_FAMILY, sizeof RM_CLASSIC_FAMILY);
 if (look <= 0 || look >= UB_ST_LOOKS) return;
 for (p = rm_looks[look].keys; *p;) {
  const char *e = strchr(p, ';'), *eq;
  uint32_t n = e ? (uint32_t)(e - p) : (uint32_t)strlen(p);
  int k;
  eq = memchr(p, '=', n);
  if (eq && (k = rm_key_find(p, (uint32_t)(eq - p))) >= 0) {
   int32_t v;
   char fam[RM_FAMILY_MAX];
   if (!rm_value_parse((uint32_t)k, eq + 1, n - (uint32_t)(eq + 1 - p), &v, fam)) {
    out->v[k] = v;
    if (k == RMK_FAMILY) memcpy(out->family, fam, sizeof fam);
   }
  }
  p += n + (e ? 1u : 0u);
 }
}

/* ---- the document (st_cfg.c's rules) ---- */
#define RM_DOC_BYTES 12288u          /* the room edits files up to this size (st_cfg: 64 KiB) */
#define RM_DOC_LINES 512u
#define RM_DOC_LINE_MAX 512u
#define RM_DOC_KEYS 512u
#define RM_SC_GLOBAL 0xFEu
#define RM_SC_UNKNOWN 0xFFu
enum { RML_TEXT, RML_SECTION, RML_KEY, RML_DROP, RML_PRESET };
struct rm_line { uint16_t off, len, cmt; uint8_t kind, scope, key; };
struct rm_doc {
 char text[RM_DOC_BYTES]; uint32_t bytes;
 struct rm_line line[RM_DOC_LINES]; uint32_t lines;
 int crlf, bom;
 char preset[32]; int preset_dirty;
 uint64_t set[RM_SCOPES], dirty[RM_SCOPES];
 struct rm_vals vals[RM_SCOPES];
 /* the first problem of the parse (line from 1, key, reason) and how many there were */
 uint32_t problem_line, problems; char problem_key[48]; const char *problem;
};
enum { RM_DOC_OK = 0, RM_DOC_TOO_LARGE = -1, RM_DOC_NOT_UTF8 = -2, RM_DOC_LIMIT = -3 };
static const char *const rm_sections[RM_SCOPES] = {"style", "style.sdr", "style.hdr", "style.dv"};
static int rm_bit(uint64_t m, uint32_t k) { return (int)(m >> k & 1u); }
static void rm_setbit(uint64_t *m, uint32_t k, int on) { if (on) *m |= (uint64_t)1 << k; else *m &= ~((uint64_t)1 << k); }
static int rm_blank(char c) { return c == ' ' || c == '\t'; }
static void rm_problem(struct rm_doc *d, uint32_t ln, const char *key, uint32_t klen, const char *why) {
 if (!d->problems++) {
  d->problem_line = ln;
  snprintf(d->problem_key, sizeof d->problem_key, "%.*s", (int)(klen < 47 ? klen : 47), key);
  d->problem = why;
 }
}
static int rm_utf8_ok(const uint8_t *s, uint32_t n) {
 uint32_t i = 0;
 while (i < n) {
  uint32_t c = s[i], k, cp, j;
  if (c < 0x80) { if (!c) return 0; i++; continue; }
  k = c >= 0xC2 && c <= 0xDF ? 1 : c >= 0xE0 && c <= 0xEF ? 2 : c >= 0xF0 && c <= 0xF4 ? 3 : 0;
  if (!k || n - i <= k) return 0;
  cp = c & (0x3Fu >> k);
  for (j = 1; j <= k; j++) { if ((s[i + j] & 0xC0) != 0x80) return 0; cp = cp << 6 | (s[i + j] & 0x3Fu); }
  if ((k == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) || (k == 3 && (cp < 0x10000 || cp > 0x10FFFF))) return 0;
  i += k + 1;
 }
 return 1;
}
static void rm_doc_new(struct rm_doc *d) {
 uint32_t s;
 memset(d, 0, sizeof *d);
 memcpy(d->preset, "classic", 8);
 for (s = 0; s < RM_SCOPES; s++) rm_look_vals(0, &d->vals[s]);
}
/* A file the library refuses as a whole is refused here too (RM_DOC_*); a bad line only
 * counts as a problem. On failure *d is a new, empty document. */
static int rm_doc_parse(struct rm_doc *d, const char *text, uint32_t n) {
 uint32_t pos = 0, keys = 0, ln = 0;
 uint8_t scope = RM_SC_GLOBAL;
 rm_doc_new(d);
 if (n > RM_DOC_BYTES) return RM_DOC_TOO_LARGE;
 if (!rm_utf8_ok((const uint8_t *)text, n)) return RM_DOC_NOT_UTF8;
 if (n) memcpy(d->text, text, n);
 d->bytes = n;
 for (pos = 0; pos < n; pos++) if (text[pos] == '\n') { d->crlf = pos && text[pos - 1] == '\r'; break; }
 pos = 0;
 if (n >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3)) { pos = 3; d->bom = 1; }
 while (pos < n) {
  uint32_t a = pos, b, e, i, j;
  struct rm_line L;
  while (pos < n && text[pos] != '\n') pos++;
  e = pos;
  if (pos < n) pos++;
  ln++;
  if (e > a && text[e - 1] == '\r') e--;
  if (e - a > RM_DOC_LINE_MAX || d->lines == RM_DOC_LINES) { rm_doc_new(d); return RM_DOC_LIMIT; }
  L.off = (uint16_t)a; L.len = (uint16_t)(e - a); L.cmt = L.len; L.kind = RML_TEXT; L.scope = scope; L.key = 0;
  i = a; while (i < e && rm_blank(text[i])) i++;
  if (i == e || text[i] == '#' || text[i] == ';') { d->line[d->lines++] = L; continue; }
  if (text[i] == '[') {
   for (j = i + 1; j < e && text[j] != ']'; j++) {}
   if (j < e) {
    uint32_t na = i + 1, nb = j, s;
    scope = RM_SC_UNKNOWN;
    if (nb - na == 14 && !memcmp(text + na, "subtitle_style", 14)) scope = RM_SC_GLOBAL;
    for (s = 0; s < RM_SCOPES; s++) if (strlen(rm_sections[s]) == nb - na && !memcmp(text + na, rm_sections[s], nb - na)) scope = (uint8_t)s;
    L.kind = RML_SECTION; L.scope = scope;
   } else rm_problem(d, ln, "", 0, "unclosed [section]");
   d->line[d->lines++] = L;
   continue;
  }
  for (j = i; j < e && text[j] != '=' && !rm_blank(text[j]); j++) {}
  b = j;
  while (j < e && rm_blank(text[j])) j++;
  if (j == e || text[j] != '=' || b == i) { rm_problem(d, ln, text + i, b - i, "not key = value"); d->line[d->lines++] = L; continue; }
  if (++keys > RM_DOC_KEYS) { rm_doc_new(d); return RM_DOC_LIMIT; }
  {
   uint32_t va = j + 1, vb, c, q;
   int k;
   while (va < e && rm_blank(text[va])) va++;
   for (c = va; c < e && !(text[c] == ';' && c > va && rm_blank(text[c - 1])); c++) {}
   vb = c;
   while (vb > va && rm_blank(text[vb - 1])) vb--;
   if (c < e) L.cmt = (uint16_t)(vb - a);
   if (scope == RM_SC_GLOBAL) {
    if (b - i == 6 && !memcmp(text + i, "preset", 6)) {
     if (vb - va == 0 || vb - va >= sizeof d->preset) rm_problem(d, ln, text + i, b - i, "bad preset name");
     else {
      for (q = 0; q < d->lines; q++) if (d->line[q].kind == RML_PRESET) d->line[q].kind = RML_DROP;
      memcpy(d->preset, text + va, vb - va); d->preset[vb - va] = 0;
      if (rm_look_find(d->preset) < 0) rm_problem(d, ln, text + i, b - i, "unknown preset (Classic used)");
      L.kind = RML_PRESET;
     }
    } else if (b - i == 6 && !memcmp(text + i, "schema", 6)) {
     if (vb - va != 1 || text[va] != '1') rm_problem(d, ln, text + i, b - i, "schema newer than 1 (read as 1)");
     L.kind = RML_DROP;
    }
    d->line[d->lines++] = L;
    continue;
   }
   if (scope == RM_SC_UNKNOWN || (k = rm_key_find(text + i, b - i)) < 0) { d->line[d->lines++] = L; continue; }
   {
    int32_t v;
    char fam[RM_FAMILY_MAX];
    if (rm_value_parse((uint32_t)k, text + va, vb - va, &v, fam)) {
     rm_problem(d, ln, text + i, b - i, "invalid value (key inherited)");
     d->line[d->lines++] = L;
     continue;
    }
    for (q = 0; q < d->lines; q++)
     if (d->line[q].kind == RML_KEY && d->line[q].scope == scope && d->line[q].key == k) d->line[q].kind = RML_DROP;
    d->vals[scope].v[k] = v;
    if (k == RMK_FAMILY) memcpy(d->vals[scope].family, fam, sizeof fam);
    rm_setbit(&d->set[scope], (uint32_t)k, 1);
    L.kind = RML_KEY; L.key = (uint8_t)k;
    d->line[d->lines++] = L;
   }
  }
 }
 return RM_DOC_OK;
}

struct rm_out { char *p; uint32_t cap, n; int over; };
static void rm_put(struct rm_out *o, const char *s, uint32_t n) {
 if (o->over || n > o->cap - o->n) { o->over = 1; o->n += n; return; }
 if (o->p && n) memcpy(o->p + o->n, s, n);
 o->n += n;
}
static void rm_puts(struct rm_out *o, const char *s) { rm_put(o, s, (uint32_t)strlen(s)); }
static void rm_eol(struct rm_out *o, const struct rm_doc *d) { rm_puts(o, d->crlf ? "\r\n" : "\n"); }
static void rm_put_key(struct rm_out *o, const struct rm_doc *d, uint32_t s, uint32_t k, const char *cmt, uint32_t cmtn) {
 char v[64];
 if (!*rm_value_format(k, d->vals[s].v[k], d->vals[s].family, v, sizeof v)) return;
 rm_puts(o, rm_keys[k].name); rm_puts(o, " = "); rm_puts(o, v);
 if (cmtn) rm_put(o, cmt, cmtn);
 rm_eol(o, d);
}
static void rm_flush_new(struct rm_out *o, const struct rm_doc *d, uint32_t s, uint64_t *done) {
 uint32_t k;
 for (k = 0; k < RM_KEYS; k++) if (rm_bit(d->set[s], k) && !rm_bit(*done, k)) { rm_put_key(o, d, s, k, 0, 0); rm_setbit(done, k, 1); }
}
/* st_doc_serialize: *used = bytes needed (also when cap is too small); 0, or -1 when the
 * text does not fit (out[used] = 0 on success). */
static int rm_doc_serialize(const struct rm_doc *d, char *outp, uint32_t cap, uint32_t *used) {
 struct rm_out o;
 uint64_t done[RM_SCOPES];
 uint32_t i, s, last_section[RM_SCOPES], first_global = 0xFFFFFFFFu;
 int cur = -1, have_global = 0, preset_here = 0;
 o.p = outp; o.cap = outp ? cap : 0xFFFFFFFFu; o.n = 0; o.over = 0;
 memset(done, 0, sizeof done);
 for (s = 0; s < RM_SCOPES; s++) last_section[s] = 0xFFFFFFFFu;
 for (i = 0; i < d->lines; i++) {
  if (d->line[i].kind == RML_SECTION && d->line[i].scope < RM_SCOPES) last_section[d->line[i].scope] = i;
  if (d->line[i].kind == RML_SECTION && d->line[i].scope == RM_SC_GLOBAL && !have_global) { have_global = 1; first_global = i; }
 }
 for (i = first_global + 1; have_global && i < d->lines && d->line[i].kind != RML_SECTION; i++)
  if (d->line[i].kind == RML_PRESET) preset_here = 1;
 if (d->bom) rm_put(&o, "\xEF\xBB\xBF", 3);
 if (!have_global) {
  rm_puts(&o, "# UB820 Helper: subtitle look. Plain text, may be edited by hand."); rm_eol(&o, d);
  rm_puts(&o, "[subtitle_style]"); rm_eol(&o, d);
  rm_puts(&o, "schema = 1"); rm_eol(&o, d);
  rm_puts(&o, "preset = "); rm_puts(&o, d->preset); rm_eol(&o, d);
 }
 for (i = 0; i < d->lines; i++) {
  const struct rm_line *L = &d->line[i];
  const char *t = d->text + L->off;
  if (L->kind == RML_SECTION) {
   if (cur >= 0) rm_flush_new(&o, d, (uint32_t)cur, &done[cur]);
   cur = L->scope < RM_SCOPES && last_section[L->scope] == i ? L->scope : -1;
   rm_put(&o, t, L->len); rm_eol(&o, d);
   if (i == first_global) {
    rm_puts(&o, "schema = 1"); rm_eol(&o, d);
    if (!preset_here) { rm_puts(&o, "preset = "); rm_puts(&o, d->preset); rm_eol(&o, d); }
   }
   continue;
  }
  if (L->kind == RML_DROP) continue;
  if (L->kind == RML_PRESET) {
   if (!preset_here) continue;
   if (!d->preset_dirty) rm_put(&o, t, L->len);
   else { rm_puts(&o, "preset = "); rm_puts(&o, d->preset); if (L->cmt < L->len) rm_put(&o, t + L->cmt, (uint32_t)(L->len - L->cmt)); }
   rm_eol(&o, d);
   continue;
  }
  if (L->kind == RML_KEY) {
   s = L->scope;
   if (!rm_bit(d->set[s], L->key) || rm_bit(done[s], L->key)) continue;
   rm_setbit(&done[s], L->key, 1);
   if (!rm_bit(d->dirty[s], L->key)) { rm_put(&o, t, L->len); rm_eol(&o, d); }
   else rm_put_key(&o, d, s, L->key, t + L->cmt, (uint32_t)(L->len - L->cmt));
   continue;
  }
  if (L->scope < RM_SCOPES) {   /* a skipped value of a key set since is replaced by that setting */
   uint32_t a = 0, b2;
   int k;
   while (a < L->len && rm_blank(t[a])) a++;
   for (b2 = a; b2 < L->len && t[b2] != '=' && !rm_blank(t[b2]); b2++) {}
   k = b2 > a ? rm_key_find(t + a, b2 - a) : -1;
   if (k >= 0 && rm_bit(d->dirty[L->scope], (uint32_t)k)) continue;
  }
  rm_put(&o, t, L->len); rm_eol(&o, d);
 }
 if (cur >= 0) rm_flush_new(&o, d, (uint32_t)cur, &done[cur]);
 for (s = 0; s < RM_SCOPES; s++) {
  if (last_section[s] != 0xFFFFFFFFu || !d->set[s]) continue;
  rm_puts(&o, "["); rm_puts(&o, rm_sections[s]); rm_puts(&o, "]"); rm_eol(&o, d);
  rm_flush_new(&o, d, s, &done[s]);
 }
 if (used) *used = o.n;
 if (o.over || (outp && o.n + 1 > cap)) return -1;
 if (outp) outp[o.n] = 0;
 return 0;
}

/* ---- scoped access (style_get / set / unset / reset) ---- */
static int rm_sc(uint32_t scope) { return scope >= RM_SCOPE_BASE && scope <= RM_SCOPE_DV ? (int)scope - 1 : -1; }
/* Where the effective value of key k for scope comes from (an RM_SCOPE_*). */
static uint32_t rm_from(const struct rm_doc *d, uint32_t scope, uint32_t k) {
 int s = rm_sc(scope);
 if (s > 0 && rm_bit(d->set[s], k)) return scope;
 if (s >= 0 && rm_bit(d->set[0], k)) return RM_SCOPE_BASE;
 return RM_SCOPE_PRESET;
}
/* The effective value of key k for scope (PRESET: the look's own); family into fam. */
static int32_t rm_get(const struct rm_doc *d, uint32_t scope, uint32_t k, const char **fam, uint32_t *from) {
 static struct rm_vals pre; static int pre_look = -2;
 uint32_t src = scope == RM_SCOPE_PRESET ? RM_SCOPE_PRESET : rm_from(d, scope, k);
 if (from) *from = src;
 if (src == RM_SCOPE_PRESET) {
  int look = rm_look_find(d->preset);
  if (look != pre_look) { rm_look_vals(look, &pre); pre_look = look; }
  if (fam) *fam = pre.family;
  return pre.v[k];
 }
 if (fam) *fam = d->vals[src - 1].family;
 return d->vals[src - 1].v[k];
}
/* The canonical text of the effective value (as style_get gives it). */
static const char *rm_get_text(const struct rm_doc *d, uint32_t scope, uint32_t k, char *out, size_t cap, uint32_t *from) {
 const char *fam = 0;
 int32_t v = rm_get(d, scope, k, &fam, from);
 return rm_value_format(k, v, fam, out, cap);
}
static int rm_set_value(struct rm_doc *d, uint32_t scope, uint32_t k, int32_t v, const char *family) {
 int s = rm_sc(scope);
 char text[64];
 int32_t check;
 char fam[RM_FAMILY_MAX];
 /* only values the library accepts are written (the same parse) */
 if (s < 0 || k >= RM_KEYS || !*rm_value_format(k, v, family, text, sizeof text)) return -1;
 if (rm_value_parse(k, text, (uint32_t)strlen(text), &check, fam)) return -1;
 d->vals[s].v[k] = check;
 if (k == RMK_FAMILY) memcpy(d->vals[s].family, fam, sizeof fam);
 rm_setbit(&d->set[s], k, 1); rm_setbit(&d->dirty[s], k, 1);
 return 0;
}
static int rm_set_text(struct rm_doc *d, uint32_t scope, uint32_t k, const char *text) {
 int32_t v;
 char fam[RM_FAMILY_MAX];
 if (k >= RM_KEYS || rm_value_parse(k, text, (uint32_t)strlen(text), &v, fam)) return -1;
 return rm_set_value(d, scope, k, v, fam);
}
/* st_doc_unset: the key is dirty even when it was not set, so a skipped (invalid) line of
 * it goes too, as the library writes it. */
static void rm_unset(struct rm_doc *d, uint32_t scope, uint32_t k) {
 int s = rm_sc(scope);
 if (s < 0 || k >= RM_KEYS) return;
 rm_setbit(&d->set[s], k, 0); rm_setbit(&d->dirty[s], k, 1);
}
/* st_doc_reset: only the keys the scope sets become dirty */
static void rm_reset_scope(struct rm_doc *d, uint32_t scope) {
 int s = rm_sc(scope);
 uint32_t k;
 if (s < 0) return;
 for (k = 0; k < RM_KEYS; k++) if (rm_bit(d->set[s], k)) { rm_setbit(&d->set[s], k, 0); rm_setbit(&d->dirty[s], k, 1); }
}
/* st_doc_set(PRESET): the line is written anew even for the same name */
static int rm_set_preset(struct rm_doc *d, const char *id) {
 size_t n = strlen(id);
 if (rm_look_find(id) < 0 || n >= sizeof d->preset) return -1;
 memcpy(d->preset, id, n + 1); d->preset_dirty = 1;
 return 0;
}
/* The scope's own value of key k is the same in a and b (both unset, or both set alike). */
static int rm_own_same(const struct rm_doc *a, const struct rm_doc *b, int s, uint32_t k) {
 int ia = rm_bit(a->set[s], k), ib = rm_bit(b->set[s], k);
 if (ia != ib) return 0;
 if (!ia) return 1;
 return a->vals[s].v[k] == b->vals[s].v[k] && (k != RMK_FAMILY || !strcmp(a->vals[s].family, b->vals[s].family));
}
/* Three-way merge, from theirs: the edits mine made since base (a value set, changed or
 * unset; the preset) are replayed onto theirs, the published look, which keeps everything
 * else it has, its comments and unknown keys included. Returns how many edits it replayed. */
static unsigned rm_replay(struct rm_doc *theirs, const struct rm_doc *mine, const struct rm_doc *base) {
 uint32_t scope, k;
 unsigned n = 0;
 for (scope = RM_SCOPE_BASE; scope <= RM_SCOPE_DV; scope++) {
  int s = rm_sc(scope);
  for (k = 0; k < RM_KEYS; k++) {
   if (rm_own_same(mine, base, s, k)) continue;
   if (rm_bit(mine->set[s], k)) { if (rm_set_value(theirs, scope, k, mine->vals[s].v[k], mine->vals[s].family)) continue; }
   else rm_unset(theirs, scope, k);
   n++;
  }
 }
 if (strcmp(mine->preset, base->preset) && !rm_set_preset(theirs, mine->preset)) n++;
 return n;
}
/* A conflict of a three-way merge: a key (or the preset) that mine and theirs both changed since base, to different
 * values. Read before rm_replay, which writes mine's values into theirs. 1 when there is one. */
static int rm_conflict(const struct rm_doc *theirs, const struct rm_doc *mine, const struct rm_doc *base) {
 uint32_t scope, k;
 for (scope = RM_SCOPE_BASE; scope <= RM_SCOPE_DV; scope++) {
  int s = rm_sc(scope);
  for (k = 0; k < RM_KEYS; k++)
   if (!rm_own_same(mine, base, s, k) && !rm_own_same(theirs, base, s, k) && !rm_own_same(mine, theirs, s, k)) return 1;
 }
 return strcmp(mine->preset, base->preset) && strcmp(theirs->preset, base->preset) && strcmp(mine->preset, theirs->preset);
}
/* Keys the scope sets itself; skip: a key that does not count (or RM_KEYS). */
static unsigned rm_own_keys(const struct rm_doc *d, uint32_t scope, uint32_t skip) {
 int s = rm_sc(scope);
 unsigned n = 0, k;
 if (s < 0) return 0;
 for (k = 0; k < RM_KEYS; k++) if (k != skip && rm_bit(d->set[s], k)) n++;
 return n;
}

/* ---- the room's rules ---- */
/* The look as Classic draws it: native geometry and the player's rasterizer (the library
 * shows such a style bit-exact as native). */
static int rm_classic_place(const struct rm_doc *d, uint32_t scope) {
 return rm_get(d, scope, RMK_GEOMETRY, 0, 0) == 0;
}
/* A key whose value cannot show in this scope now: a setting of an outline, shadow or box
 * that is off, the fixed size under the native size, the margins and width under the native
 * placement (the library's rule, st_api.c classic_inert, plus the outline's; the anchor is
 * not: changing it moves the look to the canvas). The room shows it disabled and skips it. */
static int rm_classic_place(const struct rm_doc *d, uint32_t scope);
/* The library's choice of path (lib/subtext/src/st_api.c classic_style and classic_inert,
 * same key numbers): a look is drawn by Classic when every key it draws differently has
 * Classic's value; family, text colour, brightness, outline colour and the backend may
 * differ, and a key that cannot show (a disabled shadow's or box's, the fixed size under
 * the native size, anchor, margins and width under the native placement) does not count.
 * except: a key left out of the comparison (RM_KEYS: none). */
static int rm_classic_path(const struct rm_doc *d, uint32_t scope, uint32_t except) {
 struct rm_vals c;
 uint32_t k;
 int32_t shadow = rm_get(d, scope, RMK_SHADOW_ON, 0, 0), box = rm_get(d, scope, RMK_BOX_ON, 0, 0),
         native_size = rm_get(d, scope, RMK_SIZE_MODE, 0, 0) == 0, native_place = rm_get(d, scope, RMK_GEOMETRY, 0, 0) == 0;
 rm_look_vals(0, &c);
 for (k = 0; k < RM_KEYS; k++) {
  if (k == except || k == RMK_FAMILY || k == RMK_TEXT_COLOR || k == RMK_BRIGHTNESS || k == RMK_OUTLINE_COLOR || k == RMK_BACKEND ||
      k == UB_ST_K_RULES_OVERLAP) continue;   /* the overlap key changes nothing (st_api.c classic_inert) */
  if (k > RMK_SHADOW_ON && k < RMK_BOX_ON && !shadow) continue;
  if (k > RMK_BOX_ON && k < RMK_GEOMETRY && !box) continue;
  if (k == RMK_SIZE && native_size) continue;
  if ((k == RMK_ANCHOR || k == RMK_MARGIN_L || k == RMK_MARGIN_R || k == RMK_MARGIN_V || k == RMK_MAX_WIDTH) && native_place) continue;
  if (rm_get(d, scope, k, 0, 0) != c.v[k]) return 0;
 }
 return 1;
}
static int rm_inert(const struct rm_doc *d, uint32_t scope, uint32_t k) {
 /* the outline's style shows only on the Classic path (styled draws every style as the
  * same disc dilation, st_api.c styled_params): it counts only where it decides the path,
  * i.e. where the look is Classic in everything else */
 if (k == RMK_OUTLINE_MODE) {
  /* All screens: it counts where a profile that takes it from here is Classic otherwise */
  uint32_t p;
  int counts = 0;
  if (scope != RM_SCOPE_BASE) counts = rm_classic_path(d, scope, RMK_OUTLINE_MODE);
  else for (p = RM_SCOPE_SDR; p <= RM_SCOPE_DV; p++) if (rm_from(d, p, RMK_OUTLINE_MODE) != p && rm_classic_path(d, p, RMK_OUTLINE_MODE)) counts = 1;
  if (!counts) return 1;
 }
 if (k > RMK_OUTLINE_ON && k < RMK_SHADOW_ON) return !rm_get(d, scope, RMK_OUTLINE_ON, 0, 0);
 if (k > RMK_SHADOW_ON && k < RMK_BOX_ON) return !rm_get(d, scope, RMK_SHADOW_ON, 0, 0);
 if (k > RMK_BOX_ON && k < RMK_GEOMETRY) return !rm_get(d, scope, RMK_BOX_ON, 0, 0);
 if (k == RMK_SIZE) return rm_get(d, scope, RMK_SIZE_MODE, 0, 0) == 0;
 if (k == UB_ST_K_RULES_OVERLAP) return 1;
 if (k == RMK_MARGIN_L || k == RMK_MARGIN_R || k == RMK_MARGIN_V || k == RMK_MAX_WIDTH) return rm_classic_place(d, scope);
 return 0;
}
/* One step of a value, as the room's arrows move it (dir -1 or +1); 0 when it changed. */
static int rm_step(struct rm_doc *d, uint32_t scope, uint32_t k, int dir) {
 const struct rm_key *K = &rm_keys[k];
 const char *fam = 0;
 int32_t v = rm_get(d, scope, k, &fam, 0), step = 1, nv;
 switch (K->kind) {
  case RK_BOOL: nv = !v; break;
  case RK_ENUM: nv = v + dir; if (nv < K->min) nv = K->max; if (nv > K->max) nv = K->min; break;
  case RK_INT: step = k == RMK_WEIGHT ? 100 : 1; nv = v + dir * step;
   if (k == RMK_ANCHOR) { if (nv < 1) nv = 9; if (nv > 9) nv = 1; }
   break;
  case RK_PCT: nv = v + dir * 5; break;
  case RK_BRIGHT: nv = v < 0 ? 100 + (dir < 0 ? -5 : 0) : v + dir * 5; if (nv < 0) nv = 0; break;
  case RK_PX: nv = v + dir * (k == RMK_SIZE ? RM_PX(1) : 32); break;      /* 1 px for sizes, 0.5 px otherwise */
  case RK_LEN:
   if (v & 1) { int32_t pm = (v >> 1) + dir * 10; if (pm < 0) pm = 0; if (pm > 1000) pm = 1000; nv = RM_LEN_PM(pm); }
   else { int32_t q = (v >> 1) + dir * (k == RMK_MARGIN_V ? RM_PX(9) : RM_PX(1)); if (q < 0) q = 0; if (q > RM_LEN_MAX_PX) q = RM_LEN_MAX_PX; nv = RM_LEN_PX(q); }
   break;
  default: return -1;   /* colours and fonts are chosen from lists */
 }
 if (K->kind != RK_LEN && K->kind != RK_ENUM) { if (nv < K->min) nv = K->min; if (nv > K->max) nv = K->max; }
 if (nv == v) return -1;
 return rm_set_value(d, scope, k, nv, fam);
}

#endif
