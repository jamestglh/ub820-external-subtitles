/* Style model: the keys of subtitle_style.cfg, their values, presets and resolution.
 * The resolved style of a profile is
 *   preset  ->  [style] (every profile)  ->  [style.<profile>] (only its differences);
 * a key a scope does not set is inherited from the one before.
 *
 * Value syntax (units are always written):
 *   enum   one of the listed words                    outline.mode = classic4
 *   int    decimal                                    font.weight = 400
 *   px     decimal pixels at 1080 lines, 1/64 px      outline.width = 2.5px
 *   pct    whole percent                              text.opacity = 85%
 *   color  #RRGGBB                                    text.color = #FFFFFF
 *   bool   on / off                                   shadow.enabled = off
 *   family rom:NAME | bundled:NAME | user:<16 hex>    font.family = rom:F015T
 *   bright native (the player's own level) or pct     text.brightness = native
 *   len    px, or permille of the picture (‰ or "permille")   layout.margin_v = 40px */
#include "st_internal.h"
#include "lib/subtext/include/ub_subtext_looks.h"
#include <string.h>

#define K(name, type, min, max, enums, def) {name, type, min, max, enums, def}
#define PX(v) ((v) * 64)
#define LEN_PX(q6) ((q6) * 2)
#define LEN_PM(pm) ((pm) * 2 + 1)
/* The Classic column is the native ESL look: F015T at the native size,
 * white at the player's brightness, the 1 px black outline, native geometry, wrap and
 * tags, the player's FreeType. Keys Classic does not draw keep sensible values for
 * styles derived from it. */
#define ST_KEY_ROW(ID, name, type, min, max, enums, def) K(name, UB_ST_T_##type, min, max, enums, def),
const struct st_style_key st_style_keys[ST_STYLE_KEYS] = { UB_ST_SCHEMA(ST_KEY_ROW) };
#undef ST_KEY_ROW
static const char CLASSIC_FAMILY[] = "rom:F015T";

/* length limits of a LEN value: px up to the picture height, permille up to 1000 */
#define LEN_MAX_PX PX(1080)

int st_style_key_find(const char *name, uint32_t len) {
 uint32_t i;
 for (i = 0; i < ST_STYLE_KEYS; i++)
  if (strlen(st_style_keys[i].name) == len && !memcmp(st_style_keys[i].name, name, len)) return (int)i;
 return -1;
}

/* The presets are the Subtitle Configurator's looks (ub_subtext_looks.h, shared with the
 * room): Classic plus the keys each look lists. */
#define ST_LOOK(id, name, keys) {id, keys},
static const struct { const char *id, *keys; } st_looks[UB_ST_LOOKS] = { UB_ST_LOOK_LIST(ST_LOOK) };
#undef ST_LOOK

int st_style_preset_find(const char *name, uint32_t len) {
 int i;
 for (i = 0; i < UB_ST_LOOKS; i++) if (strlen(st_looks[i].id) == len && !memcmp(name, st_looks[i].id, len)) return i;
 return -1;
}

/* A preset id out of range is Classic. A look's own keys are valid by construction (the
 * library's and the room's tests parse every one); a bad one would only stay Classic. */
void st_style_preset_vals(int preset, struct st_style_vals *out) {
 uint32_t i;
 const char *p;
 memset(out, 0, sizeof *out);
 for (i = 0; i < ST_STYLE_KEYS; i++) out->v[i] = st_style_keys[i].def;
 memcpy(out->family, CLASSIC_FAMILY, sizeof CLASSIC_FAMILY);
 if (preset <= 0 || preset >= UB_ST_LOOKS) return;
 for (p = st_looks[preset].keys; *p;) {
  const char *e = strchr(p, ';'), *eq;
  uint32_t n = e ? (uint32_t)(e - p) : (uint32_t)strlen(p);
  int k;
  eq = memchr(p, '=', n);
  if (eq && (k = st_style_key_find(p, (uint32_t)(eq - p))) >= 0) {
   int32_t v;
   char fam[ST_FAMILY_MAX];
   if (!st_style_value_parse((uint32_t)k, eq + 1, n - (uint32_t)(eq + 1 - p), &v, fam)) {
    out->v[k] = v;
    if (k == ST_K_FONT_FAMILY) memcpy(out->family, fam, sizeof fam);
   }
  }
  p += n + (e ? 1 : 0);
 }
}

static int digit(char c) { return c >= '0' && c <= '9'; }
static int suffix(const char *s, uint32_t n, const char *suf, uint32_t *body) {
 uint32_t k = (uint32_t)strlen(suf);
 if (n < k || memcmp(s + n - k, suf, k)) return 0;
 *body = n - k;
 return 1;
}
/* [-]digits[.digits] (at most 9 whole and 6 fractional digits) in 1/64 units, rounded half
 * away from zero; *q is exact for every value written by format_q6. */
static int parse_q6(const char *s, uint32_t n, int32_t *q) {
 uint32_t i = 0, w = 0, fd = 0, wd = 0;
 int64_t whole = 0, frac = 0, scale = 1, v;
 int neg = 0;
 if (i < n && (s[i] == '-' || s[i] == '+')) neg = s[i++] == '-';
 while (i < n && digit(s[i])) { if (++wd > 9) return 0; whole = whole * 10 + (s[i++] - '0'); w = 1; }
 if (i < n && s[i] == '.') {
  i++;
  while (i < n && digit(s[i])) { if (++fd > 6) return 0; frac = frac * 10 + (s[i++] - '0'); scale *= 10; }
  if (!fd) return 0;
 }
 if (i != n || (!w && !fd)) return 0;
 v = whole * 64 + (frac * 64 * 2 + scale) / (2 * scale);
 if (v > 0x3FFFFFFF) return 0;
 *q = (int32_t)(neg ? -v : v);
 return 1;
}
static int parse_int(const char *s, uint32_t n, int32_t *out) {
 uint32_t i = 0;
 int64_t v = 0;
 int neg = 0;
 if (i < n && (s[i] == '-' || s[i] == '+')) neg = s[i++] == '-';
 if (i == n || n - i > 9) return 0;
 for (; i < n; i++) { if (!digit(s[i])) return 0; v = v * 10 + (s[i] - '0'); }
 *out = (int32_t)(neg ? -v : v);
 return 1;
}
static int enum_find(const char *list, const char *s, uint32_t n) {
 int idx = 0;
 const char *p = list;
 while (*p) {
  const char *e = strchr(p, '|');
  uint32_t len = e ? (uint32_t)(e - p) : (uint32_t)strlen(p);
  if (len == n && !memcmp(p, s, n)) return idx;
  idx++;
  if (!e) break;
  p = e + 1;
 }
 return -1;
}
static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static int family_ok(const char *s, uint32_t n) {
 uint32_t i, body;
 if (n >= ST_FAMILY_MAX) return 0;
 if (n > 4 && !memcmp(s, "rom:", 4)) body = 4;
 else if (n > 8 && !memcmp(s, "bundled:", 8)) body = 8;
 else if (n == 21 && !memcmp(s, "user:", 5)) { for (i = 5; i < n; i++) if (hexv(s[i]) < 0) return 0; return 1; }
 else return 0;
 for (i = body; i < n; i++)
  if (!((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z') || digit(s[i]) || s[i] == '-' || s[i] == '_' || s[i] == '.'))
   return 0;
 return 1;
}

int st_style_value_parse(uint32_t key, const char *s, uint32_t n, int32_t *v, char family[ST_FAMILY_MAX]) {
 const struct st_style_key *k;
 uint32_t body;
 int32_t x;
 if (key >= ST_STYLE_KEYS || !s || !v) return UB_ST_EINVAL;
 k = &st_style_keys[key];
 switch (k->type) {
  case ST_V_ENUM: if ((x = enum_find(k->enums, s, n)) < 0) return UB_ST_EINVAL; break;
  case ST_V_INT: if (!parse_int(s, n, &x)) return UB_ST_EINVAL; break;
  case ST_V_PX: if (!suffix(s, n, "px", &body) || !parse_q6(s, body, &x)) return UB_ST_EINVAL; break;
  case ST_V_PCT: if (!suffix(s, n, "%", &body) || !parse_int(s, body, &x)) return UB_ST_EINVAL; break;
  case ST_V_BOOL:
   if (n == 2 && !memcmp(s, "on", 2)) x = 1; else if (n == 3 && !memcmp(s, "off", 3)) x = 0; else return UB_ST_EINVAL;
   break;
  case ST_V_COLOR: {
   uint32_t i, c = 0;
   if (n != 7 || s[0] != '#') return UB_ST_EINVAL;
   for (i = 1; i < 7; i++) { int h = hexv(s[i]); if (h < 0) return UB_ST_EINVAL; c = c << 4 | (uint32_t)h; }
   x = (int32_t)c;
   break;
  }
  case ST_V_BRIGHT:
   if (n == 6 && !memcmp(s, "native", 6)) { *v = -1; return 0; }
   if (!suffix(s, n, "%", &body) || !parse_int(s, body, &x) || x < 0) return UB_ST_EINVAL;
   break;
  case ST_V_LEN: {
   int32_t q;
   if (suffix(s, n, "px", &body)) {
    if (!parse_q6(s, body, &q) || q < 0 || q > LEN_MAX_PX) return UB_ST_EINVAL;
    *v = LEN_PX(q); return 0;
   }
   if (suffix(s, n, "\xE2\x80\xB0", &body) || suffix(s, n, "permille", &body)) {
    if (!parse_int(s, body, &q) || q < 0 || q > 1000) return UB_ST_EINVAL;
    *v = LEN_PM(q); return 0;
   }
   return UB_ST_EINVAL;
  }
  case ST_V_FAMILY:
   if (!family || !family_ok(s, n)) return UB_ST_EINVAL;
   memcpy(family, s, n); family[n] = 0; *v = 0;
   return 0;
  default: return UB_ST_EINVAL;
 }
 if (x < k->min || x > k->max) return UB_ST_EINVAL;
 *v = x;
 return 0;
}

/* exact decimal of q / 64 (1/64 = 0.015625: at most six fractional digits) */
static uint32_t format_q6(int32_t q, char *o) {
 uint32_t n = 0, a = q < 0 ? (uint32_t)-(int64_t)q : (uint32_t)q, w = a / 64, f = (a % 64) * 15625, k;
 char d[12];
 uint32_t nd = 0;
 if (q < 0) o[n++] = '-';
 do { d[nd++] = (char)('0' + w % 10); w /= 10; } while (w);
 while (nd) o[n++] = d[--nd];
 if (f) {
  char fr[6];
  for (k = 6; k-- > 0;) { fr[k] = (char)('0' + f % 10); f /= 10; }
  for (k = 6; k > 0 && fr[k - 1] == '0'; k--) {}
  o[n++] = '.';
  memcpy(o + n, fr, k); n += k;
 }
 return n;
}
static uint32_t format_int(int32_t v, char *o) {
 uint32_t n = 0, a = v < 0 ? (uint32_t)-(int64_t)v : (uint32_t)v;
 char d[12];
 uint32_t nd = 0;
 if (v < 0) o[n++] = '-';
 do { d[nd++] = (char)('0' + a % 10); a /= 10; } while (a);
 while (nd) o[n++] = d[--nd];
 return n;
}

int st_style_value_format(uint32_t key, int32_t v, const char *family, char *out, uint32_t cap) {
 const struct st_style_key *k;
 char b[64];
 uint32_t n = 0;
 if (key >= ST_STYLE_KEYS || !out) return UB_ST_EINVAL;
 k = &st_style_keys[key];
 switch (k->type) {
  case ST_V_ENUM: {
   const char *p = k->enums, *e;
   int32_t i;
   for (i = 0; i < v && p; i++) { p = strchr(p, '|'); if (p) p++; }
   if (!p) return UB_ST_EINVAL;
   e = strchr(p, '|');
   n = e ? (uint32_t)(e - p) : (uint32_t)strlen(p);
   memcpy(b, p, n);
   break;
  }
  case ST_V_INT: n = format_int(v, b); break;
  case ST_V_PX: n = format_q6(v, b); memcpy(b + n, "px", 2); n += 2; break;
  case ST_V_PCT: n = format_int(v, b); b[n++] = '%'; break;
  case ST_V_BOOL: n = v ? 2 : 3; memcpy(b, v ? "on" : "off", n); break;
  case ST_V_COLOR: {
   static const char hx[] = "0123456789ABCDEF";
   int i;
   b[n++] = '#';
   for (i = 20; i >= 0; i -= 4) b[n++] = hx[(uint32_t)v >> i & 15];
   break;
  }
  case ST_V_BRIGHT:
   if (v < 0) { n = 6; memcpy(b, "native", 6); } else { n = format_int(v, b); b[n++] = '%'; }
   break;
  case ST_V_LEN:
   if (v & 1) { n = format_int(v >> 1, b); memcpy(b + n, "\xE2\x80\xB0", 3); n += 3; }
   else { n = format_q6(v / 2, b); memcpy(b + n, "px", 2); n += 2; }
   break;
  case ST_V_FAMILY:
   n = family ? (uint32_t)strlen(family) : 0;
   if (n >= sizeof b) return UB_ST_EINVAL;
   if (n) memcpy(b, family, n);
   break;
  default: return UB_ST_EINVAL;
 }
 if (n + 1 > cap) return UB_ST_ELIMIT;
 memcpy(out, b, n); out[n] = 0;
 return 0;
}
