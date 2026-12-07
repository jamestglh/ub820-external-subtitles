/* SRT inline tags -> tag-free text + spans. */
#include "st_internal.h"
#include <string.h>

#define ST_COLOR_STACK 8u

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int namech(int c) { return alpha(c) || (c >= '0' && c <= '9') || c == '_' || c == '-'; }
static int space(int c) { return c == ' ' || c == '\t'; }
static int hexv(int c) { return c >= '0' && c <= '9' ? c - '0' : (c = lower(c)) >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

static int named_color(const uint8_t *p, uint32_t n, uint32_t *rgb) {
 static const struct { const char *name; uint32_t rgb; } t[] = {
  {"white",0xFFFFFF},{"black",0x000000},{"red",0xFF0000},{"green",0x008000},{"lime",0x00FF00},{"blue",0x0000FF},
  {"yellow",0xFFFF00},{"cyan",0x00FFFF},{"aqua",0x00FFFF},{"magenta",0xFF00FF},{"fuchsia",0xFF00FF},{"gray",0x808080},
  {"grey",0x808080},{"silver",0xC0C0C0},{"orange",0xFFA500},{"purple",0x800080}};
 unsigned i, k;
 for (i = 0; i < sizeof t / sizeof t[0]; i++) {
  if (strlen(t[i].name) != n) continue;
  for (k = 0; k < n && lower(p[k]) == t[i].name[k]; k++) {}
  if (k == n) { *rgb = t[i].rgb; return 1; }
 }
 return 0;
}

/* The color attribute of <font ...>: a whole attribute name "color" (so bgcolor= is
 * not taken), value "#rrggbb" or a name, quoted or not. */
static int font_color(const uint8_t *p, uint32_t n, uint32_t *rgb) {
 uint32_t i;
 for (i = 1; i + 5 < n; i++) {
  uint32_t k, a, b;
  if (!space(p[i - 1]) || lower(p[i]) != 'c' || lower(p[i + 1]) != 'o' || lower(p[i + 2]) != 'l' || lower(p[i + 3]) != 'o' ||
      lower(p[i + 4]) != 'r') continue;
  k = i + 5;
  while (k < n && space(p[k])) k++;
  if (k >= n || p[k] != '=') continue;
  k++;
  while (k < n && space(p[k])) k++;
  if (k < n && (p[k] == '"' || p[k] == '\'')) k++;
  a = k;
  /* unquoted values end at a blank, a quote or the '/' of a self-closing tag */
  while (k < n && p[k] != '"' && p[k] != '\'' && !space(p[k]) && !(p[k] == '/' && k + 1 == n)) k++;
  b = k;
  if (b > a && p[a] == '#') {
   uint32_t v = 0, j;
   if (b - a != 7) return 0;
   for (j = a + 1; j < b; j++) { int h = hexv(p[j]); if (h < 0) return 0; v = v << 4 | (uint32_t)h; }
   *rgb = v; return 1;
  }
  return named_color(p + a, b - a, rgb);
 }
 return 0;
}

/* Colour state: a bounded stack of <font> levels. Levels past ST_COLOR_STACK are only
 * counted, so arbitrarily deep (untrusted) nesting stays balanced without overflow. */
struct state {
 uint32_t flags;
 uint32_t depth, extra;
 uint32_t rgb[ST_COLOR_STACK];
 uint8_t has[ST_COLOR_STACK];
};
static void color_now(struct state *st) {
 uint32_t k = st->depth;
 while (k > 0 && !st->has[k - 1]) k--;
 if (k) { st->flags |= ST_SPAN_COLOR; } else st->flags &= ~ST_SPAN_COLOR;
}
static uint32_t rgb_now(const struct state *st) {
 uint32_t k = st->depth;
 while (k > 0 && !st->has[k - 1]) k--;
 return k ? st->rgb[k - 1] : 0xFFFFFF;
}
static void font_push(struct state *st, int has, uint32_t rgb) {
 if (st->depth == ST_COLOR_STACK) { st->extra++; return; }
 st->rgb[st->depth] = rgb; st->has[st->depth] = (uint8_t)has; st->depth++;
 color_now(st);
}
static void font_pop(struct state *st) {
 if (st->extra) { st->extra--; return; }
 if (st->depth) st->depth--;
 color_now(st);
}

static int span_open(struct st_heap *h, struct st_rich *r, uint32_t *cap, uint32_t at, const struct state *st) {
 uint32_t rgb = rgb_now(st);
 if (r->spans && r->span[r->spans - 1].start + r->span[r->spans - 1].bytes == at &&
     r->span[r->spans - 1].flags == st->flags && r->span[r->spans - 1].rgb == rgb) return 0;
 if (r->spans && r->span[r->spans - 1].bytes == 0) r->spans--;      /* replace an empty span */
 if (r->spans == *cap) {
  struct st_span *s = st_realloc(h, r->span, (size_t)(*cap ? *cap * 2 : 8) * sizeof *s);
  if (!s) return UB_ST_ENOMEM;
  r->span = s; *cap = *cap ? *cap * 2 : 8;
 }
 r->span[r->spans].start = at; r->span[r->spans].bytes = 0;
 r->span[r->spans].flags = st->flags; r->span[r->spans].rgb = rgb;
 r->spans++;
 return 0;
}

/* A tag is <name ...> or </name> with name = [A-Za-z][A-Za-z0-9_-]*; a closing tag
 * allows only blanks after the name. Anything else ("2 < x", "<3") is plain text. */
static int tag_shape(const uint8_t *t, uint32_t len, uint32_t *end, uint32_t *name0, uint32_t *name1) {
 uint32_t k;
 *end = len && t[0] == '/';
 *name0 = *end;
 if (*name0 >= len || !alpha(t[*name0])) return 0;
 for (k = *name0; k < len && namech(t[k]); k++) {}
 *name1 = k;
 if (k < len && !space(t[k]) && !(t[k] == '/' && k + 1 == len)) return 0;
 if (*end) for (; k < len; k++) if (!space(t[k])) return 0;
 return 1;
}

int st_tags_parse(struct st_heap *h, const uint8_t *s, uint32_t n, struct st_rich *r) {
 struct state st;
 uint32_t i = 0, cap = 0;
 int rc;
 memset(r, 0, sizeof *r);
 memset(&st, 0, sizeof st);
 r->text = st_alloc(h, (size_t)n + 1);
 if (!r->text) return UB_ST_ENOMEM;
 if ((rc = span_open(h, r, &cap, 0, &st))) goto fail;
 while (i < n) {
  uint32_t close;
  if (s[i] == '<') {
   for (close = i + 1; close < n && close - i <= 64 && s[close] != '>' && s[close] != '<' && s[close] != '\n'; close++) {}
   if (close < n && s[close] == '>' && close > i + 1) {
    const uint8_t *t = s + i + 1;
    uint32_t len = close - i - 1, end, name0, name1, f = 0;
    if (tag_shape(t, len, &end, &name0, &name1)) {
     if (name1 - name0 == 1) {
      int c = lower(t[name0]);
      f = c == 'i' ? ST_SPAN_ITALIC : c == 'b' ? ST_SPAN_BOLD : c == 'u' ? ST_SPAN_UNDERLINE : c == 's' ? ST_SPAN_STRIKE : 0;
     }
     if (f) { if (end) st.flags &= ~f; else st.flags |= f; }
     else if (name1 - name0 == 4 && lower(t[name0]) == 'f' && lower(t[name0 + 1]) == 'o' && lower(t[name0 + 2]) == 'n' &&
              lower(t[name0 + 3]) == 't') {
      uint32_t rgb = 0;
      if (end) font_pop(&st);
      else { int has = font_color(t, len, &rgb); font_push(&st, has, rgb); }
     } else if (!end && name1 - name0 == 2 && lower(t[name0]) == 'b' && lower(t[name0 + 1]) == 'r') {
      r->text[r->bytes++] = '\n'; r->span[r->spans - 1].bytes++;
     }   /* any other well-formed tag is removed */
     i = close + 1;
     if ((rc = span_open(h, r, &cap, r->bytes, &st))) goto fail;
     continue;
    }
   }
  } else if (s[i] == '{' && i + 1 < n && s[i + 1] == '\\') {
   for (close = i + 2; close < n && close - i <= 64 && s[close] != '}' && s[close] != '\n'; close++) {}
   if (close < n && s[close] == '}') {
    const uint8_t *t = s + i + 1;   /* "\an8\i1..." */
    uint32_t len = close - i - 1, k = 0;
    while (k < len) {
     if (t[k] != '\\') { k++; continue; }
     k++;
     if (k + 2 < len && t[k] == 'a' && t[k + 1] == 'n' && t[k + 2] >= '1' && t[k + 2] <= '9') r->anchor = t[k + 2] - '0';
     else if (k + 1 < len && (t[k] == 'i' || t[k] == 'b' || t[k] == 'u' || t[k] == 's') && (t[k + 1] == '0' || t[k + 1] == '1')) {
      uint32_t f = t[k] == 'i' ? ST_SPAN_ITALIC : t[k] == 'b' ? ST_SPAN_BOLD : t[k] == 'u' ? ST_SPAN_UNDERLINE : ST_SPAN_STRIKE;
      if (t[k + 1] == '1') st.flags |= f; else st.flags &= ~f;
     }
    }
    i = close + 1;
    if ((rc = span_open(h, r, &cap, r->bytes, &st))) goto fail;
    continue;
   }
  }
  r->text[r->bytes++] = s[i++];
  r->span[r->spans - 1].bytes++;
 }
 if (r->spans && r->span[r->spans - 1].bytes == 0) r->spans--;
 r->text[r->bytes] = 0;
 return 0;
fail:
 st_rich_release(h, r);
 return rc;
}

void st_rich_release(struct st_heap *h, struct st_rich *r) {
 st_free(h, r->text); st_free(h, r->span);
 memset(r, 0, sizeof *r);
}
