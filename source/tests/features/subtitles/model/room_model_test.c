/* The room's style model (features/subtitles/model/room_model.h) against libubsubtext, its reference:
 * the 45 keys and the looks are the library's, every value parses and prints the same,
 * and the room's document editor writes byte for byte what st_cfg.c writes for the same
 * document and the same edits (a corpus of hand-written files under random edits), with
 * the same effective values and sources. Host only; links st_style.c, st_cfg.c, st_heap.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lib/subtext/src/st_internal.h"
#include "features/subtitles/model/room_model.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void tables(void) {
 uint32_t k;
 int p;
 CHECK(RM_KEYS == ST_STYLE_KEYS);
 /* the room's key numbers are the library's (rm_classic_path mirrors st_api.c classic_style) */
 CHECK((int)RMK_FAMILY == (int)ST_K_FONT_FAMILY && (int)RMK_SIZE_MODE == (int)ST_K_FONT_SIZE_MODE && (int)RMK_SIZE == (int)ST_K_FONT_SIZE && (int)RMK_TEXT_COLOR == (int)ST_K_TEXT_COLOR &&
       (int)RMK_BRIGHTNESS == (int)ST_K_TEXT_BRIGHTNESS && (int)RMK_OUTLINE_ON == (int)ST_K_OUTLINE_ENABLED && (int)RMK_OUTLINE_MODE == (int)ST_K_OUTLINE_MODE &&
       (int)RMK_OUTLINE_COLOR == (int)ST_K_OUTLINE_COLOR && (int)RMK_SHADOW_ON == (int)ST_K_SHADOW_ENABLED && (int)RMK_BOX_ON == (int)ST_K_BOX_ENABLED &&
       (int)RMK_GEOMETRY == (int)ST_K_LAYOUT_GEOMETRY && (int)RMK_ANCHOR == (int)ST_K_LAYOUT_ANCHOR && (int)RMK_MARGIN_L == (int)ST_K_LAYOUT_MARGIN_L &&
       (int)RMK_MARGIN_R == (int)ST_K_LAYOUT_MARGIN_R && (int)RMK_MARGIN_V == (int)ST_K_LAYOUT_MARGIN_V && (int)RMK_MAX_WIDTH == (int)ST_K_LAYOUT_MAX_WIDTH &&
       (int)RMK_BACKEND == (int)ST_K_RENDER_BACKEND);
 /* the outline's style counts only where it decides Classic or styled */
 {struct rm_doc *d = malloc(sizeof *d);
  rm_doc_new(d);
  CHECK(rm_classic_path(d, RM_SCOPE_BASE, RM_KEYS) && !rm_inert(d, RM_SCOPE_BASE, RMK_OUTLINE_MODE));
  CHECK(!rm_set_text(d, RM_SCOPE_BASE, RMK_TEXT_COLOR, "#FFE14D") && rm_classic_path(d, RM_SCOPE_BASE, RM_KEYS));   /* Classic draws colours */
  CHECK(!rm_set_text(d, RM_SCOPE_BASE, RMK_OUTLINE_MODE, "edt") && !rm_classic_path(d, RM_SCOPE_BASE, RM_KEYS) &&
        !rm_inert(d, RM_SCOPE_BASE, RMK_OUTLINE_MODE));   /* the style alone makes it styled: it counts */
  CHECK(!rm_set_text(d, RM_SCOPE_BASE, RMK_AA, "full") && rm_inert(d, RM_SCOPE_BASE, RMK_OUTLINE_MODE));   /* styled anyway: it does not */
  rm_doc_new(d);CHECK(!rm_set_preset(d, "soft-grey") && rm_inert(d, RM_SCOPE_BASE, RMK_OUTLINE_MODE));
  rm_doc_new(d);CHECK(!rm_set_preset(d, "classic") && !rm_set_text(d, RM_SCOPE_BASE, RMK_SHADOW_ON, "off") &&
                      !rm_set_text(d, RM_SCOPE_BASE, 19, "9px") && !rm_inert(d, RM_SCOPE_BASE, RMK_OUTLINE_MODE));   /* a disabled shadow's offset does not count */
  free(d);}
 /* F3: text_rules.overlap changes nothing since D8 (every look stacks): a look carrying it is still Classic, the room
  * never offers it, and an old file with it reads without a problem (the key is kept, never refused) */
 {struct rm_doc *d = malloc(sizeof *d);
  static const char old[] = "[style]\ntext_rules.overlap = stack\n";
  CHECK(rm_doc_parse(d, old, sizeof old - 1) == RM_DOC_OK && !d->problems);
  CHECK(rm_get(d, RM_SCOPE_BASE, UB_ST_K_RULES_OVERLAP, 0, 0) == 1 && rm_classic_path(d, RM_SCOPE_BASE, RM_KEYS));
  CHECK(rm_inert(d, RM_SCOPE_BASE, UB_ST_K_RULES_OVERLAP));
  CHECK(rm_keys[UB_ST_K_RULES_OVERLAP].group >= RG_N);   /* in no group: no row */
  free(d);}
 for (k = 0; k < RM_KEYS; k++) {
  const struct st_style_key *L = &st_style_keys[k];
  const struct rm_key *R = &rm_keys[k];
  CHECK(!strcmp(L->name, R->name));
  CHECK(L->type == R->kind && L->min == R->min && L->max == R->max && L->def == R->def);
  CHECK((!L->enums && !R->enums) || (L->enums && R->enums && !strcmp(L->enums, R->enums)));
 }
 /* the looks are the library's presets, value for value */
 for (p = 0; p < UB_ST_LOOKS; p++) {
  struct st_style_vals lv; struct rm_vals rv;
  CHECK(st_style_preset_find(rm_looks[p].id, (uint32_t)strlen(rm_looks[p].id)) == p);
  st_style_preset_vals(p, &lv); rm_look_vals(p, &rv);
  CHECK(!memcmp(lv.v, rv.v, sizeof lv.v) && !strcmp(lv.family, rv.family));
  /* every key a look lists is valid (a bad one would silently stay Classic) */
  {
   const char *q = rm_looks[p].keys;
   while (*q) {
    const char *e = strchr(q, ';'), *eq = strchr(q, '=');
    uint32_t n = e ? (uint32_t)(e - q) : (uint32_t)strlen(q);
    int key = rm_key_find(q, (uint32_t)(eq - q));
    int32_t v; char fam[RM_FAMILY_MAX];
    CHECK(eq && eq < q + n && key >= 0 && !rm_value_parse((uint32_t)key, eq + 1, n - (uint32_t)(eq + 1 - q), &v, fam));
    q += n + (e ? 1 : 0);
   }
  }
 }
 CHECK(st_style_preset_find("cinema", 6) < 0 && rm_look_find("cinema") < 0);
}

static void values(void) {
 static const char *const samples[] = {
  "0", "1", "-1", "+3", "400", "900", "950", "99", "100", "101", "-2", "1234567890", "",
  "0px", "1px", "2.5px", "-2.5px", "0.015625px", "0.0078125px", "0.0078px", "0.008px", "3.33px", "-32px", "-32.01px", "32px", "16px",
  "16.0000001px", "1.px", ".5px", "-.5px", "400px", "401px", "8px", "7.99px", "1080px", "1080.01px", "999999999px", "1e3px", "px",
  "0%", "50%", "100%", "101%", "300%", "-5%", "85%", "%",
  "on", "off", "On", "yes",
  "#FFFFFF", "#ffffff", "#000000", "#C9C2B4", "#12345", "#GGGGGG", "FFFFFF",
  "native", "Native", "0%", "70%",
  "50\xE2\x80\xB0", "0\xE2\x80\xB0", "1000\xE2\x80\xB0", "1001\xE2\x80\xB0", "780permille", "-1\xE2\x80\xB0", "60px", "160px",
  "rom:F015T", "rom:F015T-Bold", "rom:NimbusSans", "bundled:NotoSans", "user:3f9a51c2d07be418", "user:3f9a51c2d07be41", "rom:", "rom:a b", "arial",
  "classic4", "edt", "stroker", "native-classic", "canvas", "left", "center", "right", "balanced", "greedy", "full", "classic16",
  "classic_binary", "straight", "auto", "fw2311", "ft213", "auto_classic", "light", "none", "styled", "strip", "stack", "oblique", "fixed", "line", "block"};
 uint32_t k, i;
 for (k = 0; k < RM_KEYS; k++)
  for (i = 0; i < sizeof samples / sizeof *samples; i++) {
   int32_t lv = 0x5a5a5a5a, rv = 0x5a5a5a5a; char lf[ST_FAMILY_MAX] = "", rf[RM_FAMILY_MAX] = "";
   uint32_t n = (uint32_t)strlen(samples[i]);
   int lrc = st_style_value_parse(k, samples[i], n, &lv, lf), rrc = rm_value_parse(k, samples[i], n, &rv, rf);
   CHECK((lrc == 0) == (rrc == 0));
   if (!lrc && !rrc) {
    char lo[64], ro[64];
    CHECK(lv == rv && !strcmp(lf, rf));
    CHECK(!st_style_value_format(k, lv, lf, lo, sizeof lo));
    CHECK(!strcmp(lo, rm_value_format(k, rv, rf, ro, sizeof ro)));
    if (strcmp(lo, ro)) fprintf(stderr, "  key %s sample '%s': lib '%s' room '%s'\n", rm_keys[k].name, samples[i], lo, ro);
   } else if ((lrc == 0) != (rrc == 0)) fprintf(stderr, "  key %s sample '%s': lib %d room %d\n", rm_keys[k].name, samples[i], lrc, rrc);
  }
 /* every q6 value in the px ranges prints the same */
 for (i = 0; i < 4096; i++) {
  int32_t q = (int32_t)i - 2048;
  char lo[64], ro[64];
  CHECK(!st_style_value_format(18, q, 0, lo, sizeof lo) && !strcmp(lo, rm_value_format(18, q, 0, ro, sizeof ro)));
 }
}

/* ---- the document editor: the same bytes as st_cfg.c ---- */
static const char *const corpus[] = {
 "",
 "# mine\n",
 "[subtitle_style]\nschema = 1\npreset = classic\n",
 "# UB820 Helper: subtitle look. Plain text, may be edited by hand.\r\n[subtitle_style]\r\nschema = 1\r\npreset = cinema-box\r\n[style]\r\ntext.brightness = 85%   ; my TV\r\n",
 "\xEF\xBB\xBF# notepad\n[subtitle_style]\nschema = 2\npreset = netflix\n[style.hdr]\ntext.brightness = 70%\n[future]\nkey = value\n",
 "preset = classic\n[subtitle_style]\nfuture = 1\n[subtitle_style]\nother = 2\n[style]\ntext.color = #FFE14D\ntext.color = #FFFFFF ; last wins\nbad line\noutline.width = big\n",
 "[style.dv]\n  box.enabled = on\n\tbox.opacity=80%\n[style]\n[style.sdr]\nfont.family = rom:NimbusSans\n; a comment\n[style]\nlayout.margin_v = 50\xE2\x80\xB0\n",
 "[subtitle_style]\npreset = soft-grey ; a look\n[style.hdr]\nshadow.dx = -2.5px\nunknown.key = 1\n[style.hdr]\nshadow.dy = 3px\n[unclosed\nx = 1\n",
 "[subtitle_style]\n[style]\nfont.size = 58px\nfont.size_mode = fixed\n\n\n[style.hdr]\n",
};
static const char *const set_values[] = {"85%", "70%", "native", "#C9C2B4", "on", "off", "2.5px", "-1px", "60px", "160px", "50\xE2\x80\xB0",
                                         "rom:F015T-Bold", "edt", "canvas", "8", "700", "105%", "balanced", "full", "ft213", "3px"};
static uint32_t rnd_state = 12345;
static uint32_t rnd(uint32_t n) { rnd_state = rnd_state * 1103515245u + 12345u; return (rnd_state >> 8) % n; }

static void compare(const struct ub_st_style_doc *ld, const struct rm_doc *rd, const char *what) {
 static char lo[1 << 16], ro[1 << 16];
 uint32_t lu = 0, ru = 0, s, k;
 int lrc = st_doc_serialize(ld, lo, sizeof lo, &lu), rrc = rm_doc_serialize(rd, ro, sizeof ro, &ru);
 CHECK(!lrc && !rrc && lu == ru && !memcmp(lo, ro, lu));
 if (lu != ru || memcmp(lo, ro, lu)) fprintf(stderr, "  %s\n--- lib ---\n%.*s--- room ---\n%.*s---\n", what, (int)lu, lo, (int)ru, ro);
 for (s = RM_SCOPE_PRESET; s <= RM_SCOPE_DV; s++)
  for (k = 0; k < RM_KEYS; k++) {
   char lv[64], rv[64]; uint32_t lf = 99, rf = 99;
   CHECK(!st_doc_get(ld, s, rm_keys[k].name, lv, sizeof lv, &lf));
   rm_get_text(rd, s, k, rv, sizeof rv, &rf);
   CHECK(!strcmp(lv, rv) && lf == rf);
  }
}
static void documents(void) {
 static struct rm_doc rd;
 struct st_heap heap = {8u << 20, 0, 0};
 uint32_t c, round;
 for (c = 0; c < sizeof corpus / sizeof *corpus; c++)
  for (round = 0; round < 40; round++) {
   struct ub_st_style_doc *ld = 0;
   uint32_t op, n = (uint32_t)strlen(corpus[c]);
   char what[96];
   CHECK(!st_doc_parse(&heap, corpus[c], n, &ld, 0) && ld);
   CHECK(rm_doc_parse(&rd, corpus[c], n) == RM_DOC_OK);
   if (!ld) continue;
   snprintf(what, sizeof what, "corpus %u parsed", c);
   compare(ld, &rd, what);
   for (op = 0; op < 12; op++) {
    uint32_t scope = RM_SCOPE_BASE + rnd(4), k = rnd(RM_KEYS), kind = rnd(10);
    snprintf(what, sizeof what, "corpus %u round %u op %u kind %u key %s scope %u", c, round, op, kind, rm_keys[k].name, scope);
    if (kind < 6) {
     const char *v = set_values[rnd(sizeof set_values / sizeof *set_values)];
     int lrc = st_doc_set(ld, scope, rm_keys[k].name, v), rrc = rm_set_text(&rd, scope, k, v);
     CHECK((lrc == 0) == (rrc == 0));
    } else if (kind < 8) {
     CHECK(!st_doc_unset(ld, scope, rm_keys[k].name)); rm_unset(&rd, scope, k);
    } else if (kind == 8) {
     CHECK(!st_doc_reset(ld, scope)); rm_reset_scope(&rd, scope);
    } else {
     const char *id = rm_looks[rnd(UB_ST_LOOKS)].id;
     CHECK(!st_doc_set(ld, UB_ST_SCOPE_PRESET, "preset", id) && !rm_set_preset(&rd, id));
    }
    compare(ld, &rd, what);
   }
   st_doc_free(ld);
  }
 /* unsetting a key whose only line is invalid drops that line; choosing the
  * preset already named writes it anew; a reset marks only the keys it had */
 {
  static const char f[] = "[subtitle_style]\npreset =   classic   ; mine\n[style]\ntext.opacity = lots\nfont.size = 9px\n[style.hdr]\nbox.opacity = x\n";
  struct ub_st_style_doc *ld = 0;
  CHECK(!st_doc_parse(&heap, f, (uint32_t)strlen(f), &ld, 0) && rm_doc_parse(&rd, f, (uint32_t)strlen(f)) == RM_DOC_OK && ld);
  if (ld) {
   CHECK(!st_doc_unset(ld, RM_SCOPE_BASE, "text.opacity")); rm_unset(&rd, RM_SCOPE_BASE, 7); compare(ld, &rd, "unset of an invalid-only key");
   CHECK(!st_doc_set(ld, UB_ST_SCOPE_PRESET, "preset", "classic")); rm_set_preset(&rd, "classic"); compare(ld, &rd, "the same preset again");
   CHECK(!st_doc_reset(ld, RM_SCOPE_HDR)); rm_reset_scope(&rd, RM_SCOPE_HDR); compare(ld, &rd, "reset keeps an invalid line of an unset key");
   st_doc_free(ld);
  }
 }
 /* the step of every key keeps values the library accepts */
 rm_doc_new(&rd);
 for (c = 0; c < RM_KEYS; c++) {
  int i;
  for (i = 0; i < 40; i++) rm_step(&rd, RM_SCOPE_HDR, c, i < 20 ? 1 : -1);
 }
 {
  static char out[1 << 16]; uint32_t used = 0; struct ub_st_style_doc *ld = 0; struct ub_st_diag dg; memset(&dg, 0, sizeof dg); dg.size = sizeof dg;
  CHECK(!rm_doc_serialize(&rd, out, sizeof out, &used));
  CHECK(!st_doc_parse(&heap, out, used, &ld, &dg) && dg.problems == 0);
  if (ld) st_doc_free(ld);
 }
 /* refused as a whole, as the library refuses */
 {
  static char big[RM_DOC_BYTES + 2];
  memset(big, '#', sizeof big - 1); big[sizeof big - 1] = 0;
  CHECK(rm_doc_parse(&rd, big, (uint32_t)strlen(big)) == RM_DOC_TOO_LARGE);
  CHECK(rm_doc_parse(&rd, "a\xC3", 2) == RM_DOC_NOT_UTF8);
 }
}

/* rm_conflict: a key or the preset that mine and theirs both changed since base, to different
 * values; one side alone, or both to the same value, is no conflict */
static void conflicts(void) {
 struct rm_doc *b = malloc(sizeof *b), *m = malloc(sizeof *m), *t = malloc(sizeof *t);
 if (!b || !m || !t) { failures++; free(b); free(m); free(t); return; }
 rm_doc_new(b); CHECK(!rm_set_value(b, RM_SCOPE_HDR, RMK_BRIGHTNESS, 70, 0));
 memcpy(m, b, sizeof *m); memcpy(t, b, sizeof *t);
 CHECK(!rm_conflict(t, m, b));
 CHECK(!rm_set_value(m, RM_SCOPE_HDR, RMK_BRIGHTNESS, 75, 0)); CHECK(!rm_conflict(t, m, b));          /* mine alone */
 CHECK(!rm_set_value(t, RM_SCOPE_HDR, RMK_BRIGHTNESS, 75, 0)); CHECK(!rm_conflict(t, m, b));          /* both alike */
 CHECK(!rm_set_value(t, RM_SCOPE_HDR, RMK_BRIGHTNESS, 60, 0)); CHECK(rm_conflict(t, m, b));           /* both, apart */
 rm_unset(m, RM_SCOPE_HDR, RMK_BRIGHTNESS); CHECK(rm_conflict(t, m, b));                             /* an unset is a change */
 memcpy(m, b, sizeof *m); memcpy(t, b, sizeof *t);
 CHECK(!rm_set_preset(m, "yellow") && !rm_conflict(t, m, b));
 CHECK(!rm_set_preset(t, "yellow") && !rm_conflict(t, m, b));
 CHECK(!rm_set_preset(t, "clean") && rm_conflict(t, m, b));                                          /* the preset too */
 free(b); free(m); free(t);
}

int main(void) {
 tables();
 values();
 documents();
 conflicts();
 if (failures) { printf("room_model_test FAILED: %d checks\n", failures); return 1; }
 printf("room_model_test passed: 45 keys, %d looks, values and documents identical to libubsubtext, rm_conflict\n", UB_ST_LOOKS);
 return 0;
}
