/* subtitle_style.cfg: parser, serializer and scoped access.
 *
 *   # comment (also ; at the start of a line)
 *   [subtitle_style]
 *   schema = 1
 *   preset = classic
 *   [style]                ; every profile
 *   text.brightness = 85%
 *   [style.hdr]            ; only what differs for HDR (also [style.sdr], [style.dv])
 *   text.brightness = 70%
 *
 * A text file the owner may edit by hand, written back by the supervisor, so:
 * - structure is strict (UTF-8, at most 64 KiB, lines of at most 512 bytes, 512 keys);
 *   a file breaking it is refused as a whole (UB_ST_EFORMAT / UB_ST_ELIMIT);
 * - a bad value is only skipped: the key stays inherited, the line is kept as written,
 *   and the first problem (plus their count) is reported in ub_st_diag;
 * - serializing changes only what was changed: comments, blank lines, unknown sections
 *   and keys (a newer version's settings), the order and the line endings survive; a
 *   changed key is rewritten in place (its inline comment kept), a new one goes to the
 *   end of its section, a removed one disappears, duplicates collapse onto the last one
 *   (the one that counts). */
#include "st_internal.h"
#include <string.h>

#define CFG_MAX_BYTES (64u << 10)
#define CFG_MAX_LINE 512u
#define CFG_MAX_KEYS 512u
#define CFG_MAX_LINES 4096u
#define SCOPES 4                        /* BASE, SDR, HDR, DV */
#define SC_GLOBAL 0xFE
#define SC_UNKNOWN 0xFF
#define MASKW ((ST_STYLE_KEYS + 31) / 32)

enum { L_TEXT, L_SECTION, L_KEY, L_DROP, L_PRESET };
struct line { uint32_t off, len, cmt; uint8_t kind, scope; uint16_t key; };   /* cmt: inline comment offset in line, or len */

struct ub_st_style_doc {
 struct st_heap *heap;
 char *text; uint32_t bytes;
 struct line *line; uint32_t lines;
 const char *eol;
 char preset[32];
 int preset_dirty;
 int bom;                       /* the file began with a UTF-8 BOM: written back at byte 0 only */
 uint32_t set[SCOPES][MASKW], dirty[SCOPES][MASKW];
 struct st_style_vals vals[SCOPES];
};

static int sc_index(uint32_t scope) { return scope >= UB_ST_SCOPE_BASE && scope <= UB_ST_SCOPE_DV ? (int)scope - 1 : -1; }
static const char *const SECTION[SCOPES] = {"style", "style.sdr", "style.hdr", "style.dv"};
static int bit(const uint32_t *m, uint32_t k) { return (int)(m[k / 32] >> (k % 32) & 1u); }
static void setbit(uint32_t *m, uint32_t k, int on) { if (on) m[k / 32] |= 1u << (k % 32); else m[k / 32] &= ~(1u << (k % 32)); }
static int blank(char c) { return c == ' ' || c == '\t'; }

static void diag(struct ub_st_diag *d, uint32_t line, const char *key, uint32_t klen, const char *why) {
 if (!d || d->size < sizeof *d) return;
 if (!d->problems++) {
  uint32_t n = klen < sizeof d->key - 1 ? klen : (uint32_t)sizeof d->key - 1;
  d->line = line;
  memcpy(d->key, key, n); d->key[n] = 0;
  n = (uint32_t)strlen(why); if (n > sizeof d->reason - 1) n = sizeof d->reason - 1;
  memcpy(d->reason, why, n); d->reason[n] = 0;
 }
}

static int utf8_ok(const uint8_t *s, uint32_t n) {   /* strict UTF-8, no NUL */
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

void st_doc_free(struct ub_st_style_doc *d) {
 if (!d) return;
 st_free(d->heap, d->text); st_free(d->heap, d->line); st_free(d->heap, d);
}

static void defaults(struct ub_st_style_doc *d) {
 int s;
 memcpy(d->preset, "classic", 8);
 for (s = 0; s < SCOPES; s++) st_style_preset_vals(0, &d->vals[s]);
}

int st_doc_new(struct st_heap *h, struct ub_st_style_doc **out) {
 struct ub_st_style_doc *d;
 if (!out) return UB_ST_EINVAL;
 *out = 0;
 if (!h || !(d = st_alloc(h, sizeof *d))) return UB_ST_ENOMEM;
 d->heap = h; d->eol = "\n";
 defaults(d);
 *out = d;
 return 0;
}

int st_doc_parse(struct st_heap *h, const char *text, uint32_t n, struct ub_st_style_doc **out, struct ub_st_diag *dg) {
 struct ub_st_style_doc *d;
 uint32_t pos = 0, keys = 0, cap = 0, ln = 0;
 uint8_t scope = SC_GLOBAL;
 int rc;
 if (dg && dg->size >= sizeof *dg) { uint32_t sz = dg->size; memset(dg, 0, sizeof *dg); dg->size = sz; }
 if (!out) return UB_ST_EINVAL;
 *out = 0;
 if (!h || (n && !text)) return UB_ST_EINVAL;
 if (n > CFG_MAX_BYTES) { diag(dg, 0, "", 0, "file larger than 64 KiB"); return UB_ST_ELIMIT; }
 if (!utf8_ok((const uint8_t *)text, n)) { diag(dg, 0, "", 0, "not UTF-8 text"); return UB_ST_EFORMAT; }
 if ((rc = st_doc_new(h, &d))) return rc;
 if (!(d->text = st_alloc(h, (size_t)n + 1))) { st_doc_free(d); return UB_ST_ENOMEM; }
 if (n) memcpy(d->text, text, n);
 d->bytes = n;
 for (pos = 0; pos < n; pos++) if (text[pos] == '\n') { if (pos && text[pos - 1] == '\r') d->eol = "\r\n"; break; }
 pos = 0;
 if (n >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3)) { pos = 3; d->bom = 1; }   /* not part of any line */
 while (pos < n) {
  uint32_t a = pos, b, e, i, j;
  struct line L;
  while (pos < n && text[pos] != '\n') pos++;
  e = pos;                                                 /* line is [a, e), CR excluded below */
  if (pos < n) pos++;
  ln++;
  if (e > a && text[e - 1] == '\r') e--;
  if (e - a > CFG_MAX_LINE) { diag(dg, ln, "", 0, "line longer than 512 bytes"); st_doc_free(d); return UB_ST_ELIMIT; }
  if (d->lines == CFG_MAX_LINES) { diag(dg, ln, "", 0, "more than 4096 lines"); st_doc_free(d); return UB_ST_ELIMIT; }
  if (d->lines == cap) {
   struct line *t = st_realloc(h, d->line, (size_t)(cap ? cap * 2 : 32) * sizeof *t);
   if (!t) { st_doc_free(d); return UB_ST_ENOMEM; }
   d->line = t; cap = cap ? cap * 2 : 32;
  }
  L.off = a;
  L.len = e - L.off; L.cmt = L.len; L.kind = L_TEXT; L.scope = scope; L.key = 0;
  i = a; while (i < e && blank(text[i])) i++;
  if (i == e || text[i] == '#' || text[i] == ';') { d->line[d->lines++] = L; continue; }
  if (text[i] == '[') {
   for (j = i + 1; j < e && text[j] != ']'; j++) {}
   if (j < e) {
    uint32_t na = i + 1, nb = j, s;
    scope = SC_UNKNOWN;
    if (nb - na == 14 && !memcmp(text + na, "subtitle_style", 14)) scope = SC_GLOBAL;
    for (s = 0; s < SCOPES; s++) if (strlen(SECTION[s]) == nb - na && !memcmp(text + na, SECTION[s], nb - na)) scope = (uint8_t)s;
    L.kind = L_SECTION; L.scope = scope;
   } else diag(dg, ln, "", 0, "unclosed [section]");
   d->line[d->lines++] = L;
   continue;
  }
  /* key = value [;comment] */
  for (j = i; j < e && text[j] != '=' && !blank(text[j]); j++) {}
  b = j;
  while (j < e && blank(text[j])) j++;
  if (j == e || text[j] != '=' || b == i) { diag(dg, ln, text + i, b - i, "not key = value"); d->line[d->lines++] = L; continue; }
  if (++keys > CFG_MAX_KEYS) { diag(dg, ln, "", 0, "more than 512 keys"); st_doc_free(d); return UB_ST_ELIMIT; }
  {
   uint32_t va = j + 1, vb, c;
   int k;
   while (va < e && blank(text[va])) va++;
   for (c = va; c < e && !(text[c] == ';' && c > va && blank(text[c - 1])); c++) {}
   vb = c;
   while (vb > va && blank(text[vb - 1])) vb--;
   if (c < e) { uint32_t w = vb; L.cmt = w - L.off; }    /* " ; comment" keeps its leading blanks */
   if (scope == SC_GLOBAL) {
    if (b - i == 6 && !memcmp(text + i, "preset", 6)) {
     if (vb - va == 0 || vb - va >= sizeof d->preset) diag(dg, ln, text + i, b - i, "bad preset name");
     else {
      uint32_t q;
      for (q = 0; q < d->lines; q++) if (d->line[q].kind == L_PRESET) d->line[q].kind = L_DROP;
      memcpy(d->preset, text + va, vb - va); d->preset[vb - va] = 0;
      if (st_style_preset_find(d->preset, vb - va) < 0) diag(dg, ln, text + i, b - i, "unknown preset (Classic used)");
      L.kind = L_PRESET;
     }
    } else if (b - i == 6 && !memcmp(text + i, "schema", 6)) {
     if (vb - va != 1 || text[va] != '1') diag(dg, ln, text + i, b - i, "schema newer than 1 (read as 1)");
     L.kind = L_DROP;                                       /* always written back as schema = 1 */
    }
    d->line[d->lines++] = L;
    continue;
   }
   if (scope == SC_UNKNOWN || (k = st_style_key_find(text + i, b - i)) < 0) { d->line[d->lines++] = L; continue; }
   {
    int32_t v;
    char fam[ST_FAMILY_MAX];
    if (st_style_value_parse((uint32_t)k, text + va, vb - va, &v, fam)) {
     diag(dg, ln, text + i, b - i, "invalid value (key inherited)");
     d->line[d->lines++] = L;                              /* kept as written */
     continue;
    }
    {
     uint32_t q;
     for (q = 0; q < d->lines; q++)
      if (d->line[q].kind == L_KEY && d->line[q].scope == scope && d->line[q].key == k) d->line[q].kind = L_DROP;
    }
    d->vals[scope].v[k] = v;
    if (k == ST_K_FONT_FAMILY) memcpy(d->vals[scope].family, fam, sizeof fam);
    setbit(d->set[scope], (uint32_t)k, 1);
    L.kind = L_KEY; L.key = (uint16_t)k;
    d->line[d->lines++] = L;
   }
  }
 }
 *out = d;
 return 0;
}

/* ---- output ---- */
struct out { char *p; uint32_t cap, n; int over; };
static void put(struct out *o, const char *s, uint32_t n) {
 if (o->over || n > o->cap - o->n) { o->over = 1; o->n += n; return; }   /* keeps counting: *used = size needed */
 if (o->p && n) memcpy(o->p + o->n, s, n);
 o->n += n;
}
static void puts0(struct out *o, const char *s) { put(o, s, (uint32_t)strlen(s)); }
static void put_key(struct out *o, const struct ub_st_style_doc *d, int s, uint32_t k, const char *cmt, uint32_t cmtn) {
 char v[64];
 if (st_style_value_format(k, d->vals[s].v[k], d->vals[s].family, v, sizeof v)) return;
 puts0(o, st_style_keys[k].name); puts0(o, " = "); puts0(o, v);
 if (cmtn) put(o, cmt, cmtn);
 puts0(o, d->eol);
}
/* keys of scope s that are set but have no line yet (new ones): at the end of its section */
static void flush_new(struct out *o, const struct ub_st_style_doc *d, int s, uint32_t *done) {
 uint32_t k;
 for (k = 0; k < ST_STYLE_KEYS; k++) if (bit(d->set[s], k) && !bit(done, k)) { put_key(o, d, s, k, 0, 0); setbit(done, k, 1); }
}

int st_doc_serialize(const struct ub_st_style_doc *d, char *outp, uint32_t cap, uint32_t *used) {
 struct out o;
 uint32_t done[SCOPES][MASKW], i, last_section[SCOPES];
 int s, cur = -1, have_global = 0, preset_here = 0;
 uint32_t first_global = 0xFFFFFFFFu;
 if (!d || (cap && !outp)) return UB_ST_EINVAL;
 o.p = outp; o.cap = outp ? cap : 0xFFFFFFFFu; o.n = 0; o.over = 0;
 memset(done, 0, sizeof done);
 for (s = 0; s < SCOPES; s++) last_section[s] = 0xFFFFFFFFu;
 for (i = 0; i < d->lines; i++) {
  if (d->line[i].kind == L_SECTION && d->line[i].scope < SCOPES) last_section[d->line[i].scope] = i;
  if (d->line[i].kind == L_SECTION && d->line[i].scope == SC_GLOBAL && !have_global) { have_global = 1; first_global = i; }
 }
 /* the (one effective) preset line stays where it is only inside the first header section */
 for (i = first_global + 1; have_global && i < d->lines && d->line[i].kind != L_SECTION; i++)
  if (d->line[i].kind == L_PRESET) preset_here = 1;
 if (d->bom) put(&o, "\xEF\xBB\xBF", 3);   /* a Notepad file stays one; the BOM never moves into the text */
 if (!have_global) {   /* a new file, or one without the header section */
  puts0(&o, "# UB820 Helper: subtitle look. Plain text, may be edited by hand."); puts0(&o, d->eol);
  puts0(&o, "[subtitle_style]"); puts0(&o, d->eol);
  puts0(&o, "schema = 1"); puts0(&o, d->eol);
  puts0(&o, "preset = "); puts0(&o, d->preset); puts0(&o, d->eol);
 }
 for (i = 0; i < d->lines; i++) {
  const struct line *L = &d->line[i];
  const char *t = d->text + L->off;
  if (L->kind == L_SECTION) {
   if (cur >= 0) flush_new(&o, d, cur, done[cur]);
   cur = L->scope < SCOPES && last_section[L->scope] == i ? L->scope : -1;
   put(&o, t, L->len); puts0(&o, d->eol);
   if (i == first_global) {   /* schema once, and the preset when its line is not in this section */
    puts0(&o, "schema = 1"); puts0(&o, d->eol);
    if (!preset_here) { puts0(&o, "preset = "); puts0(&o, d->preset); puts0(&o, d->eol); }
   }
   continue;
  }
  if (L->kind == L_DROP) continue;
  if (L->kind == L_PRESET) {
   if (!preset_here) continue;                       /* written after the first header instead */
   if (!d->preset_dirty) put(&o, t, L->len);
   else { puts0(&o, "preset = "); puts0(&o, d->preset); if (L->cmt < L->len) put(&o, t + L->cmt, L->len - L->cmt); }
   puts0(&o, d->eol);
   continue;
  }
  if (L->kind == L_KEY) {
   s = L->scope;
   if (!bit(d->set[s], L->key) || bit(done[s], L->key)) continue;     /* removed, or already written */
   setbit(done[s], L->key, 1);
   if (!bit(d->dirty[s], L->key)) { put(&o, t, L->len); puts0(&o, d->eol); }
   else put_key(&o, d, s, L->key, t + L->cmt, L->len - L->cmt);
   continue;
  }
  /* L_TEXT: a comment, a blank line, an unknown key or section, a skipped value. A
   * skipped value of a known key that has since been set is replaced by that setting. */
  if (L->scope < SCOPES) {
   uint32_t a = 0, b2;
   int k;
   while (a < L->len && blank(t[a])) a++;
   for (b2 = a; b2 < L->len && t[b2] != '=' && !blank(t[b2]); b2++) {}
   k = b2 > a ? st_style_key_find(t + a, b2 - a) : -1;
   if (k >= 0 && bit(d->dirty[L->scope], (uint32_t)k)) continue;
  }
  put(&o, t, L->len); puts0(&o, d->eol);
 }
 if (cur >= 0) flush_new(&o, d, cur, done[cur]);
 for (s = 0; s < SCOPES; s++) {   /* sections the file did not have */
  uint32_t k, any = 0;
  if (last_section[s] != 0xFFFFFFFFu) continue;
  for (k = 0; k < ST_STYLE_KEYS; k++) any |= (uint32_t)bit(d->set[s], k);
  if (!any) continue;
  puts0(&o, "["); puts0(&o, SECTION[s]); puts0(&o, "]"); puts0(&o, d->eol);
  flush_new(&o, d, s, done[s]);
 }
 if (used) *used = o.n;
 if (o.over || (outp && o.n + 1 > cap)) return UB_ST_ELIMIT;
 if (outp) outp[o.n] = 0;
 return 0;
}

/* ---- scoped access ---- */
static int key_of(const char *key, uint32_t *k) {
 int i;
 if (!key) return 0;
 if ((i = st_style_key_find(key, (uint32_t)strlen(key))) < 0) return 0;
 *k = (uint32_t)i;
 return 1;
}

int st_doc_set(struct ub_st_style_doc *d, uint32_t scope, const char *key, const char *value) {
 uint32_t k;
 int s = sc_index(scope), rc;
 int32_t v;
 char fam[ST_FAMILY_MAX];
 if (!d || !key || !value) return UB_ST_EINVAL;
 if (scope == UB_ST_SCOPE_PRESET) {
  size_t n = strlen(value);
  if (strcmp(key, "preset") || n >= sizeof d->preset || st_style_preset_find(value, (uint32_t)n) < 0) return UB_ST_EINVAL;
  memcpy(d->preset, value, n + 1); d->preset_dirty = 1;
  return 0;
 }
 if (s < 0 || !key_of(key, &k)) return UB_ST_EINVAL;
 if ((rc = st_style_value_parse(k, value, (uint32_t)strlen(value), &v, fam))) return rc;
 d->vals[s].v[k] = v;
 if (k == ST_K_FONT_FAMILY) memcpy(d->vals[s].family, fam, sizeof fam);
 setbit(d->set[s], k, 1); setbit(d->dirty[s], k, 1);
 return 0;
}

int st_doc_unset(struct ub_st_style_doc *d, uint32_t scope, const char *key) {
 uint32_t k;
 int s = sc_index(scope);
 if (!d || s < 0 || !key_of(key, &k)) return UB_ST_EINVAL;
 setbit(d->set[s], k, 0); setbit(d->dirty[s], k, 1);   /* the value is only read while set */
 return 0;
}

int st_doc_reset(struct ub_st_style_doc *d, uint32_t scope) {
 int s;
 if (!d) return UB_ST_EINVAL;
 if (scope == UB_ST_SCOPE_ALL) {
  for (s = 0; s < SCOPES; s++) { uint32_t k; for (k = 0; k < ST_STYLE_KEYS; k++) if (bit(d->set[s], k)) setbit(d->dirty[s], k, 1); }
  memset(d->set, 0, sizeof d->set);
  memcpy(d->preset, "classic", 8); d->preset_dirty = 1;
  return 0;
 }
 if ((s = sc_index(scope)) < 0) return UB_ST_EINVAL;
 { uint32_t k; for (k = 0; k < ST_STYLE_KEYS; k++) if (bit(d->set[s], k)) setbit(d->dirty[s], k, 1); }
 memset(d->set[s], 0, sizeof d->set[s]);
 return 0;
}

/* Where the effective value of key k for scope comes from (a UB_ST_SCOPE_*). */
static uint32_t source_of(const struct ub_st_style_doc *d, int s, uint32_t k) {
 if (s > 0 && bit(d->set[s], k)) return (uint32_t)s + 1;
 if (s >= 0 && bit(d->set[0], k)) return UB_ST_SCOPE_BASE;
 return UB_ST_SCOPE_PRESET;
}

int st_doc_get(const struct ub_st_style_doc *d, uint32_t scope, const char *key, char *out, uint32_t cap, uint32_t *from) {
 uint32_t k, src;
 int s;
 struct st_style_vals pre;
 if (!d || !key || !out || !cap) return UB_ST_EINVAL;
 if (!strcmp(key, "preset")) {
  size_t n = strlen(d->preset);
  if (scope != UB_ST_SCOPE_PRESET) return UB_ST_EINVAL;
  if (n + 1 > cap) return UB_ST_ELIMIT;
  memcpy(out, d->preset, n + 1);
  if (from) *from = UB_ST_SCOPE_PRESET;
  return 0;
 }
 if (!key_of(key, &k)) return UB_ST_EINVAL;
 s = scope == UB_ST_SCOPE_PRESET ? -1 : sc_index(scope);
 if (scope != UB_ST_SCOPE_PRESET && s < 0) return UB_ST_EINVAL;
 src = source_of(d, s, k);
 if (from) *from = src;
 if (src == UB_ST_SCOPE_PRESET) {
  st_style_preset_vals(st_style_preset_find(d->preset, (uint32_t)strlen(d->preset)), &pre);
  return st_style_value_format(k, pre.v[k], pre.family, out, cap);
 }
 return st_style_value_format(k, d->vals[src - 1].v[k], d->vals[src - 1].family, out, cap);
}

/* The effective values of a profile (UB_ST_PROFILE_*); *known = 0 when the file names a
 * preset this version does not have (Classic is used, the name is kept in the file). */
void st_doc_effective(const struct ub_st_style_doc *d, uint32_t profile, struct st_style_vals *v, int *known) {
 uint32_t k;
 int s = profile == UB_ST_PROFILE_HDR ? 2 : profile == UB_ST_PROFILE_DV ? 3 : 1, p = 0;
 if (d) p = st_style_preset_find(d->preset, (uint32_t)strlen(d->preset));
 if (known) *known = p >= 0;
 st_style_preset_vals(p < 0 ? 0 : p, v);
 if (!d) return;
 for (k = 0; k < ST_STYLE_KEYS; k++) {
  uint32_t src = source_of(d, s, k);
  if (src == UB_ST_SCOPE_PRESET) continue;
  v->v[k] = d->vals[src - 1].v[k];
  if (k == ST_K_FONT_FAMILY) memcpy(v->family, d->vals[src - 1].family, sizeof v->family);
 }
}
