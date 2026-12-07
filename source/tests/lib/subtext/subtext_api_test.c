/* libubsubtext through its ABI 1 table only (ub_subtext_get_api).
 *
 * Host (static link, ASan/UBSan + alignment):
 *   subtext_api_test <f015003t.ttf> <CFF .otf>
 * ARM under qemu-arm, through the shared object, in the setting of apl_meda_bdplay: the
 * player's FreeType 2.3.11 is loaded first with RTLD_GLOBAL, then libubsubtext with
 * RTLD_LOCAL (the isolation test):
 *   subtext_api_test <f015003t.ttf> <CFF .otf> <libubsubtext.so> <libfreetype.so.6.3.22> [golden.raw|-] [control]
 * - the fw2311 font must report 2.3.11 (the player's library, through host.resolve);
 * - the ft213 fonts must report 2.13.3 and the CFF font must load (2.3.11 has no CFF):
 *   every FreeType call inside the library binds to its own copy;
 * - Classic through the API must reproduce the native capture bit for bit.
 * "control" runs the font part against a library linked without -Bsymbolic, version
 * script and hidden visibility; run_tests.py expects it NOT to isolate (the test can fail).
 * The fonts are firmware files outside the repository (the 1.82 firmware extract). */
#include "lib/subtext/include/ub_subtext.h"
#include "lib/subtext/include/ub_subtext_looks.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#ifdef SUBTEXT_SO
#include <dlfcn.h>
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)
static const struct ub_subtext_api *A;

static uint8_t *slurp(const char *path, uint32_t *n) {
 FILE *f = fopen(path, "rb");
 uint8_t *b;
 long len;
 if (!f) return 0;
 fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
 if (len <= 0 || len > (64L << 20)) { fclose(f); return 0; }
 b = malloc((size_t)len);
 if (fread(b, 1, (size_t)len, f) != (size_t)len) { free(b); fclose(f); return 0; }
 fclose(f);
 *n = (uint32_t)len;
 return b;
}
static uint64_t fake_clock;
static uint64_t now_us(void *ctx) { (void)ctx; return fake_clock += 100; }
static void *resolve(void *ctx, const char *name) {
 (void)ctx;
#ifdef SUBTEXT_SO
 return dlsym(RTLD_DEFAULT, name);        /* as the payload does inside apl_meda_bdplay */
#else
 (void)name; return 0;                    /* host: no player FreeType */
#endif
}

static struct ub_st_engine *engine(uint32_t heap, uint32_t ft) {
 struct ub_st_host host = {sizeof host, 0, now_us, 0, resolve};
 struct ub_st_limits lim;
 struct ub_st_engine *e = 0;
 memset(&lim, 0, sizeof lim);
 lim.size = sizeof lim; lim.heap_bytes = heap; lim.freetype_bytes = ft; lim.max_font_bytes = heap < (8u << 20) ? heap : 8u << 20;
 CHECK(A->engine_create(&host, &lim, &e) == 0 && e);
 return e;
}
static const struct ub_st_native_attrs NATIVE = {sizeof(struct ub_st_native_attrs), 0, -15, 122, 1, 217, 0};

static void test_table(void) {
 struct ub_st_engine *e = 0;
 struct ub_st_limits bad;
 struct ub_st_stats st;
 memset(&bad, 0, sizeof bad); bad.size = 4;
 CHECK(A->size == sizeof *A && A->abi == UB_SUBTEXT_ABI && A->version && strstr(A->version, "2.13.3"));
 CHECK(A->engine_create(0, &bad, &e) == UB_ST_EINVAL && !e);
 CHECK(A->engine_create(0, 0, 0) == UB_ST_EINVAL);
 CHECK(A->engine_create(0, 0, &e) == 0 && e);           /* defaults, no host */
 memset(&st, 0, sizeof st); st.size = sizeof st;
 CHECK(A->engine_stats(e, &st) == 0 && st.heap_used > 0 && st.fonts == 0 && st.backend_classic == 0);
 st.size = 3; CHECK(A->engine_stats(e, &st) == UB_ST_EINVAL);
 A->engine_destroy(e);
 A->engine_destroy(0);
}

static int ft_version_ok(const struct ub_st_font_info *i) { return i->backend_version == (2u << 16 | 13u << 8 | 3u); }

/* fonts on the bundled FreeType: TrueType, CFF, broken data */
static void test_fonts(const char *ttf, const char *otf, int control) {
 struct ub_st_engine *e = engine(24u << 20, 6u << 20);
 struct ub_st_font_opts o = {sizeof o, UB_ST_BACKEND_FT213, 0, 0, "bundled:F015T"};
 struct ub_st_font_info info;
 uint32_t tt = 0, cff = 0, n = 0, id = 0, i;
 uint8_t *data;
 int rc;
 memset(&info, 0, sizeof info); info.size = sizeof info;
 rc = A->font_add_path(e, ttf, &o, &tt);
 CHECK(rc == 0 && tt);
 if (!rc) {
  CHECK(A->font_query_info(e, tt, &info) == 0);
  if (control) printf("control: ft213 font served by FreeType %u.%u.%u\n", info.backend_version >> 16, info.backend_version >> 8 & 255,
                      info.backend_version & 255);
  else CHECK(ft_version_ok(&info));
  CHECK(info.backend == UB_ST_BACKEND_FT213 && !(info.flags & 4) && info.glyphs > 100 && info.polish_mask == 0x3FFFF);
 }
 o.family = "bundled:Iwata";
 rc = A->font_add_path(e, otf, &o, &cff);
 if (control) {
  printf("control: CFF font %s\n", rc ? "refused" : "loaded");
  A->engine_destroy(e);
  return;
 }
 CHECK(rc == 0 && cff);
 CHECK(A->font_query_info(e, cff, &info) == 0 && (info.flags & 4) && ft_version_ok(&info));   /* CFF outlines */
 /* bad arguments, bad files */
 CHECK(A->font_add_path(e, "/nonexistent.ttf", &o, &id) != 0 && !id);
 o.flags = 1; CHECK(A->font_add_path(e, ttf, &o, &id) == UB_ST_EINVAL); o.flags = 0;
 o.size = 4; CHECK(A->font_add_path(e, ttf, &o, &id) == UB_ST_EINVAL); o.size = sizeof o;
 o.face_index = 7; CHECK(A->font_add_path(e, ttf, &o, &id) == UB_ST_ENOFONT); o.face_index = 0;
 o.backend = UB_ST_BACKEND_FW2311; CHECK(A->font_add_memory(e, "x", 1, &o, &id) == UB_ST_EBACKEND); o.backend = UB_ST_BACKEND_FT213;
 CHECK(A->font_query_info(e, 999, &info) == UB_ST_EINVAL);
 /* corrupted copies of the TrueType font: refused or loaded and rendered, never a crash
  * or a leak (ASan/UBSan on the host) */
 data = slurp(ttf, &n);
 CHECK(data != 0);
 if (data) {
  uint32_t seed = 12345, it, loaded = 0;
  uint8_t *m = malloc(n);
  struct ub_st_style_doc *doc = 0;
  struct ub_st_style *s = 0;
  static const char cfg[] = "[style]\nrender.backend = ft213\nfont.family = bundled:Fuzz\n";
  CHECK(A->style_doc_parse(e, cfg, sizeof cfg - 1, &doc, 0) == 0 && A->style_resolve(e, doc, UB_ST_PROFILE_SDR, &NATIVE, &s) == 0);
  for (it = 0; it < 120; it++) {
   uint32_t len = n, flips = 1 + it % 24, f;
   memcpy(m, data, n);
   for (f = 0; f < flips; f++) { seed = seed * 1103515245u + 12345u; m[(seed >> 8) % n] ^= (uint8_t)(seed >> 3 | 1); }
   if (it % 5 == 4) len = 12 + (seed >> 4) % (n - 12);     /* truncated */
   o.family = "bundled:Fuzz";
   if (A->font_add_memory(e, m, len, &o, &id) == 0) {
    struct ub_st_layout *l = 0;
    loaded++;
    CHECK(A->font_query_info(e, id, &info) == 0);
    if (A->text_layout(e, s, "Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 g\xC4\x99\xC5\x9Bl\xC4\x85 ja\xC5\xBA\xC5\x84 ABCxyz 0123", &l) == 0) {
     CHECK(A->font_remove(e, id) == UB_ST_EBUSY);           /* in use by the layout */
     A->layout_free(l);
    }
    CHECK(A->font_remove(e, id) == 0);
   }
  }
  printf("subtext_api: %u of 120 corrupted fonts loaded and drawn, none crashed\n", loaded);
  A->style_free(s); A->style_doc_free(doc);
  free(m);
  {  /* a font cap above the heap is refused; an empty font file is
      no font (not a limit) */
   struct ub_st_limits lim;
   struct ub_st_engine *t = 0;
   FILE *f;
   memset(&lim, 0, sizeof lim); lim.size = sizeof lim; lim.heap_bytes = 4u << 20; lim.max_font_bytes = 5u << 20;
   CHECK(A->engine_create(0, &lim, &t) == UB_ST_EINVAL && !t);
   if ((f = fopen("/tmp/ub820-subtext-empty.ttf", "wb")) != 0) {
    fclose(f);
    CHECK(A->font_add_path(e, "/tmp/ub820-subtext-empty.ttf", &o, &id) == UB_ST_ENOFONT);
    remove("/tmp/ub820-subtext-empty.ttf");
   }
  }
  {  /* FreeType's own cap holds: faces are added until it refuses, cleanly */
   struct ub_st_engine *t = engine(8u << 20, 24u << 10);
   struct ub_st_stats st;
   uint32_t k;
   int r = 0;
   memset(&st, 0, sizeof st); st.size = sizeof st;
   for (k = 0; k < 16 && !(r = A->font_add_memory(t, data, n, &o, &id)); k++) {}
   CHECK(r == UB_ST_ENOFONT || r == UB_ST_ENOMEM);
   CHECK(A->engine_stats(t, &st) == 0 && st.freetype_used <= (24u << 10));
   A->engine_destroy(t);
  }
  free(data);
 }
 for (i = 0; i < 16; i++) if (A->font_add_path(e, ttf, &o, &id)) break;
 CHECK(i < 16);                                            /* the font table is bounded */
 A->engine_destroy(e);
}

/* subtitle_style.cfg: scopes, inheritance, round trip, preservation, limits */
static void test_style(void) {
 struct ub_st_engine *e = engine(4u << 20, 1u << 20);
 struct ub_st_style_doc *d = 0;
 struct ub_st_diag dg;
 char out[4096], v[64];
 uint32_t used = 0, from = 0;
 static const char file[] =
  "# my subtitles\r\n"
  "[subtitle_style]\r\n"
  "schema = 1\r\n"
  "preset = classic\r\n"
  "future.option = 7\r\n"
  "\r\n"
  "[style]                ; every profile\r\n"
  "text.brightness = 85%  ; a bit darker\r\n"
  "outline.width = 2.5px\r\n"
  "outline.width = 1.5px\r\n"
  "text.color = #12345G\r\n"
  "glow.radius = 3px\r\n"
  "[style.hdr]\r\n"
  "text.brightness = 70%\r\n"
  "[room]\r\n"
  "last_tab = 3\r\n";
 memset(&dg, 0, sizeof dg); dg.size = sizeof dg;
 CHECK(A->style_doc_parse(e, file, sizeof file - 1, &d, &dg) == 0 && d);
 CHECK(dg.problems == 1 && dg.line == 11 && !strcmp(dg.key, "text.color"));    /* the bad colour is skipped */
 /* inheritance: preset -> [style] -> [style.hdr] */
 CHECK(A->style_get(d, UB_ST_SCOPE_HDR, "text.brightness", v, sizeof v, &from) == 0 && !strcmp(v, "70%") && from == UB_ST_SCOPE_HDR);
 CHECK(A->style_get(d, UB_ST_SCOPE_SDR, "text.brightness", v, sizeof v, &from) == 0 && !strcmp(v, "85%") && from == UB_ST_SCOPE_BASE);
 CHECK(A->style_get(d, UB_ST_SCOPE_DV, "outline.width", v, sizeof v, &from) == 0 && !strcmp(v, "1.5px") && from == UB_ST_SCOPE_BASE);
 CHECK(A->style_get(d, UB_ST_SCOPE_BASE, "text.color", v, sizeof v, &from) == 0 && !strcmp(v, "#FFFFFF") && from == UB_ST_SCOPE_PRESET);
 CHECK(A->style_get(d, UB_ST_SCOPE_PRESET, "text.brightness", v, sizeof v, &from) == 0 && !strcmp(v, "native"));
 CHECK(A->style_get(d, UB_ST_SCOPE_PRESET, "preset", v, sizeof v, &from) == 0 && !strcmp(v, "classic"));
 CHECK(A->style_get(d, UB_ST_SCOPE_BASE, "no.such", v, sizeof v, &from) == UB_ST_EINVAL);
 CHECK(A->style_get(d, UB_ST_SCOPE_BASE, "font.family", v, 4, &from) == UB_ST_ELIMIT);
 /* an untouched document serializes to itself, except that duplicates collapse onto
  * the one that counts */
 CHECK(A->style_doc_serialize(d, out, sizeof out, &used) == 0);
 CHECK(strstr(out, "outline.width = 2.5px") == 0 && strstr(out, "outline.width = 1.5px\r\n"));
 CHECK(strstr(out, "future.option = 7\r\n") && strstr(out, "glow.radius = 3px\r\n") && strstr(out, "[room]\r\nlast_tab = 3\r\n"));
 CHECK(strstr(out, "text.brightness = 85%  ; a bit darker\r\n") && strstr(out, "# my subtitles\r\n") && strstr(out, "text.color = #12345G"));
 CHECK(used == strlen(out));
 /* edits: in place with the comment kept, new keys at the end of their section, new
  * sections at the end, removals, the bad line replaced once the key is set */
 CHECK(A->style_set(d, UB_ST_SCOPE_BASE, "text.brightness", "90%") == 0);
 CHECK(A->style_set(d, UB_ST_SCOPE_BASE, "text.color", "#FFFF00") == 0);
 CHECK(A->style_set(d, UB_ST_SCOPE_DV, "text.brightness", "60%") == 0);
 CHECK(A->style_unset(d, UB_ST_SCOPE_HDR, "text.brightness") == 0);
 CHECK(A->style_set(d, UB_ST_SCOPE_BASE, "outline.width", "99px") == UB_ST_EINVAL);   /* out of range: nothing changes */
 CHECK(A->style_set(d, UB_ST_SCOPE_PRESET, "text.color", "#000000") == UB_ST_EINVAL); /* the preset is read-only */
 CHECK(A->style_set(d, UB_ST_SCOPE_PRESET, "preset", "netflix") == UB_ST_EINVAL);
 CHECK(A->style_set(d, UB_ST_SCOPE_ALL, "text.color", "#000000") == UB_ST_EINVAL);
 CHECK(A->style_doc_serialize(d, out, sizeof out, &used) == 0);
 CHECK(strstr(out, "text.brightness = 90%  ; a bit darker\r\n") && strstr(out, "text.color = #FFFF00\r\n") && !strstr(out, "#12345G"));
 CHECK(strstr(out, "[style.hdr]\r\n[room]") && strstr(out, "[style.dv]\r\ntext.brightness = 60%\r\n"));
 CHECK(strstr(out, "outline.width = 1.5px"));
 CHECK(A->style_get(d, UB_ST_SCOPE_HDR, "text.brightness", v, sizeof v, &from) == 0 && !strcmp(v, "90%") && from == UB_ST_SCOPE_BASE);
 CHECK(A->style_doc_serialize(d, out, 10, &used) == UB_ST_ELIMIT && used > 10);          /* too small: the size needed */
 CHECK(A->style_doc_serialize(d, 0, 0, &used) == 0 && used > 100);                       /* size query */
 {  /* what was written reads back to the same values */
  struct ub_st_style_doc *d2 = 0;
  char out2[4096];
  CHECK(A->style_doc_serialize(d, out, sizeof out, &used) == 0 && A->style_doc_parse(e, out, used, &d2, 0) == 0);
  CHECK(A->style_doc_serialize(d2, out2, sizeof out2, 0) == 0 && !strcmp(out, out2));
  A->style_doc_free(d2);
 }
 CHECK(A->style_reset(d, UB_ST_SCOPE_BASE) == 0 &&
       A->style_get(d, UB_ST_SCOPE_SDR, "text.color", v, sizeof v, &from) == 0 && from == UB_ST_SCOPE_PRESET);
 CHECK(A->style_reset(d, UB_ST_SCOPE_ALL) == 0 && A->style_doc_serialize(d, out, sizeof out, 0) == 0 && !strstr(out, "text.brightness") &&
       strstr(out, "future.option = 7") && strstr(out, "last_tab = 3"));   /* only our keys go; a newer version's stay */
 A->style_doc_free(d);
 /* an empty document: Classic, written with its header */
 CHECK(A->style_doc_parse(e, "", 0, &d, 0) == 0 && A->style_set(d, UB_ST_SCOPE_HDR, "outline.width", "0.015625px") == 0);
 CHECK(A->style_doc_serialize(d, out, sizeof out, 0) == 0 &&
       !strcmp(out, "# UB820 Helper: subtitle look. Plain text, may be edited by hand.\n[subtitle_style]\nschema = 1\npreset = classic\n"
                    "[style.hdr]\noutline.width = 0.015625px\n"));
 A->style_doc_free(d);
 /* values: units and ranges */
 CHECK(A->style_doc_parse(e, "", 0, &d, 0) == 0);
 {
  static const char *const good[][2] = {{"layout.margin_v", "40px"}, {"layout.max_width", "780\xE2\x80\xB0"}, {"layout.max_width", "900permille"},
                                        {"shadow.dx", "-1.25px"}, {"font.family", "user:0123456789abcdef"}, {"font.italic", "oblique"},
                                        {"text.brightness", "native"}, {"layout.anchor", "8"}, {"box.enabled", "on"}};
  static const char *const bad[][2] = {{"layout.margin_v", "40"}, {"layout.max_width", "1001permille"}, {"shadow.dx", "1.2345678px"},
                                       {"font.family", "/etc/passwd"}, {"font.family", "user:xyz"}, {"font.italic", "yes"},
                                       {"text.brightness", "101%"}, {"layout.anchor", "0"}, {"box.enabled", "1"}, {"text.opacity", "50"},
                                       {"font.weight", "99999999999"}, {"text.color", "#FFF"}};
  uint32_t i;
  for (i = 0; i < sizeof good / sizeof good[0]; i++) {
   CHECK(A->style_set(d, UB_ST_SCOPE_BASE, good[i][0], good[i][1]) == 0);
   CHECK(A->style_get(d, UB_ST_SCOPE_BASE, good[i][0], v, sizeof v, 0) == 0);
   if (strcmp(good[i][1], "900permille")) CHECK(!strcmp(v, good[i][1]));
  }
  CHECK(A->style_get(d, UB_ST_SCOPE_BASE, "layout.max_width", v, sizeof v, 0) == 0 && !strcmp(v, "900\xE2\x80\xB0"));
  for (i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(A->style_set(d, UB_ST_SCOPE_BASE, bad[i][0], bad[i][1]) == UB_ST_EINVAL);
 }
 A->style_doc_free(d);
 /* structure limits refuse the whole file */
 {
  char *big = malloc(70000);
  memset(big, '#', 70000);
  CHECK(A->style_doc_parse(e, big, 70000, &d, &dg) == UB_ST_ELIMIT && !d);
  memset(big, 'x', 600); big[600] = '\n';
  CHECK(A->style_doc_parse(e, big, 601, &d, &dg) == UB_ST_ELIMIT && dg.line == 1);
  CHECK(A->style_doc_parse(e, "a = \xFF\n", 6, &d, &dg) == UB_ST_EFORMAT);
  CHECK(A->style_doc_parse(e, "a\0b", 3, &d, &dg) == UB_ST_EFORMAT);
  free(big);
 }
 {  /* an unknown preset (a newer version's) is kept in the file and Classic is used */
  struct ub_st_style *s = 0;
  static const char f2[] = "[subtitle_style]\npreset = cinema\n";
  CHECK(A->style_doc_parse(e, f2, sizeof f2 - 1, &d, &dg) == 0 && dg.problems == 1);
  CHECK(A->style_resolve(e, d, UB_ST_PROFILE_HDR, &NATIVE, &s) == 0 && s);
  CHECK(A->style_doc_serialize(d, out, sizeof out, 0) == 0 && strstr(out, "preset = cinema\n"));
  A->style_free(s);
  A->style_doc_free(d);
 }
 {  /* a Notepad file (BOM) without the header section survives a round
     trip: the BOM stays at byte 0, never inside the text after the new header */
  static const char f3[] = "\xEF\xBB\xBF[style]\ntext.brightness = 80%\n";
  struct ub_st_style_doc *d2 = 0;
  uint32_t used2 = 0;
  CHECK(A->style_doc_parse(e, f3, sizeof f3 - 1, &d, &dg) == 0 && dg.problems == 0);
  CHECK(A->style_doc_serialize(d, out, sizeof out, &used2) == 0 && !memcmp(out, "\xEF\xBB\xBF# UB820", 9) &&
        !strstr(out + 3, "\xEF\xBB\xBF") && strstr(out, "\n[style]\ntext.brightness = 80%\n"));
  CHECK(A->style_doc_parse(e, out, used2, &d2, &dg) == 0 && dg.problems == 0);
  CHECK(A->style_get(d2, UB_ST_SCOPE_SDR, "text.brightness", v, sizeof v, &from) == 0 && !strcmp(v, "80%") && from == UB_ST_SCOPE_BASE);
  A->style_doc_free(d2); A->style_doc_free(d);
  /* a BOM with the header: unchanged on a round trip */
  {
   static const char f4[] = "\xEF\xBB\xBF# mine\n[subtitle_style]\nschema = 1\npreset = classic\n";
   CHECK(A->style_doc_parse(e, f4, sizeof f4 - 1, &d, &dg) == 0 && A->style_doc_serialize(d, out, sizeof out, 0) == 0 && !strcmp(out, f4));
   A->style_doc_free(d);
  }
 }
 {  /* a repeated header and a preset before it are written once */
  static const char f5[] = "preset = classic\n[subtitle_style]\nfuture = 1\n[subtitle_style]\nother = 2\n";
  const char *p;
  int schemas = 0, presets = 0;
  CHECK(A->style_doc_parse(e, f5, sizeof f5 - 1, &d, &dg) == 0 && A->style_doc_serialize(d, out, sizeof out, 0) == 0);
  for (p = out; (p = strstr(p, "schema = 1")) != 0; p++) schemas++;
  for (p = out; (p = strstr(p, "preset = ")) != 0; p++) presets++;
  CHECK(schemas == 1 && presets == 1 && strstr(out, "future = 1") && strstr(out, "other = 2"));
  A->style_doc_free(d);
 }
 {  /* a preset name longer than the field is refused, not copied */
  char longp[64];
  memset(longp, 'c', sizeof longp - 1); longp[sizeof longp - 1] = 0;
  CHECK(A->style_doc_parse(e, "", 0, &d, 0) == 0 && A->style_set(d, UB_ST_SCOPE_PRESET, "preset", longp) == UB_ST_EINVAL);
  A->style_doc_free(d);
 }
 {  /* mutation fuzz of the parser: never a crash, a leak or an unbounded loop */
  uint32_t seed = 99, it;
  char m[sizeof file];
  for (it = 0; it < 3000; it++) {
   uint32_t k, len = sizeof file - 1;
   memcpy(m, file, sizeof file);
   for (k = 0; k < 1 + it % 8; k++) { seed = seed * 1103515245u + 12345u; m[(seed >> 8) % len] = (char)(seed >> 16); }
   if (A->style_doc_parse(e, m, len, &d, &dg) == 0) {
    uint32_t need = 0;
    CHECK(A->style_doc_serialize(d, 0, 0, &need) == 0);
    A->style_doc_free(d);
   }
  }
 }
 A->engine_destroy(e);
}

static const char SRT[] =
 "1\r\n00:00:01,000 --> 00:00:03,000\r\nPierwsza linia\r\nDruga <i>linia</i>\r\n\r\n"
 "2\r\n00:00:04,000 --> 00:00:05,500\r\nTrzecia\r\n\r\n";

/* the pipeline: parse, query, layout, regions, render, warm, with a given Classic font */
static void pipeline(struct ub_st_engine *e, struct ub_st_style *s) {
 struct ub_st_subs *subs = 0;
 struct ub_st_parse_report rep;
 struct ub_st_frame_key key;
 struct ub_st_layout *l = 0;
 struct ub_st_rect r[4], w[4];
 uint32_t n = 0, m = 0, *px = calloc((size_t)1920 * 1080, 4);
 struct ub_st_surface sf = {sizeof sf, (uint8_t *)px, 1920 * 4, 1920, 1080, UB_ST_FORMAT_ARGB32};
 struct ub_st_render_opts ro = {sizeof ro, 0, 0, UB_ST_RENDER_CLEAR};
 struct ub_st_cue_view cv;
 int64_t next = 0;
 int rc;
 memset(&rep, 0, sizeof rep); rep.size = sizeof rep;
 memset(&key, 0, sizeof key); key.size = sizeof key;
 memset(&cv, 0, sizeof cv); cv.size = sizeof cv;
 CHECK(A->subs_parse(e, SRT, sizeof SRT - 1, 0, &subs, &rep) == 0 && rep.cues == 2 && rep.encoding == UB_ST_ENC_UTF8);
 CHECK(A->subs_cue(subs, 0, &cv) == 0 && cv.start90k == 90000 && cv.number == 1);
 CHECK(A->subs_at(subs, 2 * 90000, &key, &next) == 0 && key.n == 1 && key.cue[0] == 0 && next == 3 * 90000 && key.generation);
 CHECK(A->subs_at(subs, 2 * 90000, &key, 0) == 0 && key.n == 1);                  /* next_change may be NULL */
 CHECK(A->subs_at(subs, 9 * 90000, &key, &next) == 0 && key.n == 0 && next == INT64_MAX);   /* nothing after */
 CHECK(A->subs_at(subs, 2 * 90000, &key, &next) == 0);
 CHECK(A->frame_layout(e, s, subs, &key, &l) == 0 && l);
 CHECK(A->layout_regions(l, r, 4, &n) == 0 && n == 1 && r[0].w > 0);
 CHECK(A->frame_render(e, l, &sf, &ro, w, 4, &m) == 0 && m == 1);
 CHECK(w[0].x == r[0].x && w[0].y == r[0].y && w[0].w == r[0].w && w[0].h == r[0].h);   /* the layout predicts the render */
 CHECK(r[0].x >= 211 && r[0].x + r[0].w <= 211 + 1498 && r[0].y >= 779 && r[0].y < 1080);   /* menu -15: window at (211, 779) */
 {  /* a stale key (another file's generation) is refused */
  struct ub_st_frame_key k2 = key;
  struct ub_st_layout *l2 = 0;
  k2.generation++;
  CHECK(A->frame_layout(e, s, subs, &k2, &l2) == UB_ST_EINVAL && !l2);
 }
 {  /* rendering into a window-sized buffer at the window origin: the same pixels */
  uint32_t *win = calloc((size_t)1498 * 408, 4), y, same = 1;
  struct ub_st_surface ws = {sizeof ws, (uint8_t *)win, 1498 * 4, 1498, 408, UB_ST_FORMAT_ARGB32};
  struct ub_st_render_opts wo = {sizeof wo, 211, 779, 0};
  CHECK(A->frame_render(e, l, &ws, &wo, w, 4, &m) == 0 && m == 1 && w[0].x == r[0].x && w[0].y == r[0].y);
  for (y = 0; y < 1080 - 779; y++) same &= !memcmp(win + (size_t)y * 1498, px + (size_t)(779 + y) * 1920 + 211, 1498 * 4);
  CHECK(same);
  free(win);
 }
 rc = A->font_remove(e, 1);
 CHECK(rc == UB_ST_EBUSY || rc == UB_ST_EINVAL);
 A->layout_free(l);
 {  /* no room for the region list: refused before any pixel changes */
  struct ub_st_layout *l2 = 0;
  uint32_t k2, any = 0;
  CHECK(A->subs_at(subs, 2 * 90000, &key, &next) == 0 && A->frame_layout(e, s, subs, &key, &l2) == 0);
  memset(px, 0, (size_t)1920 * 1080 * 4);
  CHECK(A->frame_render(e, l2, &sf, &ro, 0, 0, &m) == UB_ST_ELIMIT && m == 0);
  for (k2 = 0; k2 < 1920u * 1080u; k2++) any |= px[k2];
  CHECK(!any);
  A->layout_free(l2);
 }
 {  /* the empty moment between cues */
  CHECK(A->subs_at(subs, 3 * 90000 + 10, &key, &next) == 0 && key.n == 0 && next == 4 * 90000);
  CHECK(A->frame_layout(e, s, subs, &key, &l) == 0 && A->layout_regions(l, r, 4, &n) == 0 && n == 0);
  A->layout_free(l);
 }
 {  /* warming: one slice per call under a budget, then done */
  int k = 0;
  while ((rc = A->warm_glyphs(e, s, subs, 150)) == 1 && k < 1000) k++;   /* the fake clock: 100 us per reading */
  CHECK(rc == 0 && k > 0);
 }
 A->subs_free(subs);
 free(px);
}

/* D5: subs_check (ABI 1.6), what of a file a style cannot show as written: characters no
 * font has (Hangul: no font here), Hebrew and Arabic (left to right), per character and per
 * cue; a Latin file loses nothing. And the report's sizes: a pre-1.6 report is still filled. */
static void test_subs_check(const char *ttf) {
 static const char lossy[] = "1\n00:00:01,000 --> 00:00:02,000\nAla \xea\xb0\x80\xea\xb0\x80\n\n"            /* two Hangul syllables */
                             "2\n00:00:03,000 --> 00:00:04,000\n\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d\n\n"   /* Hebrew, 4 letters */
                             "3\n00:00:05,000 --> 00:00:06,000\nZa\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87\n";
 static const char clean[] = "1\n00:00:01,000 --> 00:00:02,000\n<i>Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87</i> {\\an8}g\xc4\x99\xc5\x9bl\xc4\x85\n";
 struct ub_st_engine *e = engine(16u << 20, 4u << 20);
 struct ub_st_font_opts o = {sizeof o, UB_ST_BACKEND_FT213, 0, 0, "rom:F015T"};
 struct ub_st_style *s = 0;
 struct ub_st_subs *subs = 0;
 struct ub_st_subs_check ck;
 struct ub_st_parse_report rep;
 uint32_t id = 0;
 CHECK(A->size >= offsetof(struct ub_subtext_api, subs_check) + sizeof A->subs_check);
 CHECK(A->font_add_path(e, ttf, &o, &id) == 0 && A->style_resolve(e, 0, UB_ST_PROFILE_SDR, &NATIVE, &s) == 0);
 CHECK(A->subs_parse(e, lossy, sizeof lossy - 1, 0, &subs, 0) == 0);
 memset(&ck, 0, sizeof ck); ck.size = sizeof ck - 1;
 CHECK(A->subs_check(e, s, subs, &ck) == UB_ST_EINVAL);
 ck.size = sizeof ck;
 CHECK(A->subs_check(e, s, subs, &ck) == 0 && ck.first_nofont == 0xAC00 && ck.nofont >= 2 && ck.rtl == 4 && ck.rtl_cues == 1 &&
       ck.nofont_cues >= 1 && ck.nofont_cues <= 2);
 A->subs_free(subs);
 CHECK(A->subs_parse(e, clean, sizeof clean - 1, 0, &subs, 0) == 0);
 memset(&ck, 0, sizeof ck); ck.size = sizeof ck;
 CHECK(A->subs_check(e, s, subs, &ck) == 0 && !ck.nofont && !ck.nofont_cues && !ck.first_nofont && !ck.rtl && !ck.rtl_cues);
 A->subs_free(subs);
 /* a report of ABI 1.5's size (up to bom): accepted, filled up to its size */
 memset(&rep, 0x5a, sizeof rep); rep.size = (uint32_t)offsetof(struct ub_st_parse_report, format);
 CHECK(A->subs_parse(e, clean, sizeof clean - 1, 0, &subs, &rep) == 0 && rep.cues == 1 && rep.size == offsetof(struct ub_st_parse_report, format) &&
       rep.format == 0x5a5a5a5au && rep.empty == 0x5a5a5a5au);
 A->subs_free(subs);
 /* ABI 1.7: orphan, appended; a report of ABI 1.6's size (up to bad_timing) is filled up to its size */
 {
  static const char orph[] = "1\n00:00:01,000 --> 00:00:02,000\nA\n\nSubtitles: example.org\n";
  memset(&rep, 0x5a, sizeof rep); rep.size = (uint32_t)sizeof rep;
  CHECK(A->subs_parse(e, orph, sizeof orph - 1, 0, &subs, &rep) == 0 && rep.cues == 1 && rep.skipped == 0 && rep.orphan == 1 &&
        rep.size == sizeof rep);
  A->subs_free(subs);
  memset(&rep, 0x5a, sizeof rep); rep.size = (uint32_t)offsetof(struct ub_st_parse_report, orphan);
  CHECK(A->subs_parse(e, orph, sizeof orph - 1, 0, &subs, &rep) == 0 && rep.cues == 1 && rep.bad_timing == 0 &&
        rep.size == offsetof(struct ub_st_parse_report, orphan) && rep.orphan == 0x5a5a5a5au);
  A->subs_free(subs);
 }
 rep.size = (uint32_t)offsetof(struct ub_st_parse_report, bom);
 CHECK(A->subs_parse(e, clean, sizeof clean - 1, 0, &subs, &rep) == UB_ST_EINVAL && !subs);
 A->style_free(s);
 A->engine_destroy(e);
}
static void test_render_ft213(const char *ttf) {
 struct ub_st_engine *e = engine(16u << 20, 4u << 20);
 struct ub_st_font_opts o = {sizeof o, UB_ST_BACKEND_FT213, 0, 0, "rom:F015T"};
 struct ub_st_style_doc *d = 0;
 struct ub_st_style *s = 0;
 struct ub_st_stats st;
 uint32_t id = 0;
 static const char cfg[] = "[style]\nrender.backend = ft213\n";
 CHECK(A->font_add_path(e, ttf, &o, &id) == 0);
 CHECK(A->style_doc_parse(e, cfg, sizeof cfg - 1, &d, 0) == 0 && A->style_resolve(e, d, UB_ST_PROFILE_SDR, &NATIVE, &s) == 0);
 pipeline(e, s);
 memset(&st, 0, sizeof st); st.size = sizeof st;
 CHECK(A->engine_stats(e, &st) == 0 && st.backend_classic == UB_ST_BACKEND_FT213 && st.cache_hits > st.cache_misses && st.freetype_used > 0);
 {  /* a style Classic does not draw goes to the styled path, never approximated by Classic */
  struct ub_st_style *s2 = 0;
  struct ub_st_layout *l = 0;
  struct ub_st_stats st2;
  memset(&st2, 0, sizeof st2); st2.size = sizeof st2;
  CHECK(A->style_set(d, UB_ST_SCOPE_BASE, "shadow.enabled", "on") == 0 && A->style_resolve(e, d, UB_ST_PROFILE_SDR, &NATIVE, &s2) == 0);
  CHECK(A->text_layout(e, s2, "x", &l) == 0 && l);
  CHECK(A->engine_stats(e, &st2) == 0 && st2.styled_layouts == 1 && st2.styled_fallbacks == 0);
  A->layout_free(l);
  A->style_free(s2);
  CHECK(A->style_unset(d, UB_ST_SCOPE_BASE, "shadow.enabled") == 0);
 }
 {  /* ABI 1.4: the caller's encoding instead of detection (a manual override) */
  static const char pl[] = "1\r\n00:00:01,000 --> 00:00:02,000\r\nZa\xBF\xF3\xB3\xE6 g\xEA\x9Cl\xB9 ja\x9F\xF1\r\n";   /* CP1250 */
  struct ub_st_subs *sb = 0;
  struct ub_st_parse_report rp;
  struct ub_st_cue_view v;
  struct ub_st_parse_opts po = {sizeof po, 0, 0, 0};
  memset(&rp, 0, sizeof rp); rp.size = sizeof rp;
  memset(&v, 0, sizeof v); v.size = sizeof v;
  CHECK(A->subs_parse(e, pl, sizeof pl - 1, &po, &sb, &rp) == 0 && rp.encoding == UB_ST_ENC_CP1250);   /* detected */
  CHECK(A->subs_cue(sb, 0, &v) == 0 && v.bytes >= 10 && !memcmp(v.utf8, "Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87", 10));
  A->subs_free(sb); sb = 0;
  po.encoding = UB_ST_ENC_CP1251;                     /* the user says Cyrillic: read as that, whatever the score */
  CHECK(A->subs_parse(e, pl, sizeof pl - 1, &po, &sb, &rp) == 0 && rp.encoding == UB_ST_ENC_CP1251 && rp.confidence == 100);
  CHECK(A->subs_cue(sb, 0, &v) == 0 && v.bytes >= 4 && !memcmp(v.utf8, "Za\xD1\x97", 4));   /* 0xBF read as U+0457 */
  A->subs_free(sb); sb = 0;
  po.encoding = UB_ST_ENC_COUNT; CHECK(A->subs_parse(e, pl, sizeof pl - 1, &po, &sb, &rp) == UB_ST_EINVAL && !sb);
  po.encoding = 0; po.size = (uint32_t)offsetof(struct ub_st_parse_opts, encoding);   /* an ABI 1.3 caller: detection */
  CHECK(A->subs_parse(e, pl, sizeof pl - 1, &po, &sb, &rp) == 0 && rp.encoding == UB_ST_ENC_CP1250);
  A->subs_free(sb); sb = 0;
  po.size = 4; CHECK(A->subs_parse(e, pl, sizeof pl - 1, &po, &sb, &rp) == UB_ST_EINVAL);   /* too small for any version */
 }
 {  /* ABI 1.5: the encoding chooser (equal, on 169 files, to the encoding-ui prototype's
     records: analysis encodings-20261130/measure/choice_parity.c) */
  static const char ask[] = "1\x0A" "00:00:01,000 --> 00:00:02,000\x0ALes caract\xE8res sp\xE9" "ciaux du r\xE9pertoire.\x0A\x0A";   /* French in CP1252, one line: CP1250 reads it as well */
  static const char zh[] = "1\x0A" "00:00:01,000 --> 00:00:01,500\x0A\xBD\xF1\xCC\xEC\xCC\xEC\xC6\xF8\xBA\xDC\xBA\xC3\xA1\xA3\x0A\x0A" "2\x0A" "00:00:02,000 --> 00:00:02,500\x0A\xCE\xD2\xC3\xC7\xC8\xA5\xB9\xAB\xD4\xB0\xC9\xA2\xB2\xBD\xB0\xC9\xA1\xA3\x0A\x0A" "3\x0A" "00:00:03,000 --> 00:00:03,500\x0A\xCB\xFB\xCB\xB5\xCB\xFB\xB2\xBB\xD6\xAA\xB5\xC0\xA1\xA3\x0A\x0A" "4\x0A" "00:00:04,000 --> 00:00:04,500\x0A\xD5\xE2\xCA\xC7\xCE\xD2\xB5\xC4\xC5\xF3\xD3\xD1\xA1\xA3\x0A\x0A" "5\x0A" "00:00:05,000 --> 00:00:05,500\x0A\xCE\xD2\xC3\xC7\xC3\xF7\xCC\xEC\xBC\xFB\xA1\xA3\x0A\x0A";
  static const char ru[] = "1\x0A" "00:00:01,000 --> 00:00:01,500\x0A\xF0\xD2\xC9\xD7\xC5\xD4, \xCB\xC1\xCB \xC4\xC5\xCC\xC1\x3F\x0A\x0A" "2\x0A" "00:00:02,000 --> 00:00:02,500\x0A\xFC\xD4\xCF \xCD\xCF\xD1 \xD0\xC5\xD2\xD7\xC1\xD1 \xCB\xD2\xC1\xD6\xC1.\x0A\x0A" "3\x0A" "00:00:03,000 --> 00:00:03,500\x0A\xEE\xC5 \xD0\xCF\xD2\xD4\xD8 \xCD\xCE\xC5 \xC4\xC5\xC2\xC0\xD4.\x0A\x0A";
  static const char pl[] = "1\x0A" "00:00:01,000 --> 00:00:01,500\x0AZa\xBF\xF3\xB3\xE6 g\xEA\x9Cl\xB9 ja\x9F\xF1.\x0A\x0A" "2\x0A" "00:00:02,000 --> 00:00:02,500\x0ATo moja pierwsza kradzie\xBF, nie psuj mi debiutu.\x0A\x0A" "3\x0A" "00:00:03,000 --> 00:00:03,500\x0APr\xF3" "buj\xEA zrozumie\xE6, co si\xEA sta\xB3o w\xB3" "a\x9Cnie teraz.\x0A\x0A" "4\x0A" "00:00:04,000 --> 00:00:04,500\x0A\xAF\xF3\xB3ty \x9Cwit nad Wis\xB3\xB9, ci\xB9gle \x9Cpiewaj\xB9 ptaki.\x0A\x0A" "5\x0A" "00:00:05,000 --> 00:00:05,500\x0AZa\xBF\xF3\xB3\xE6 g\xEA\x9Cl\xB9 ja\x9F\xF1.\x0A\x0A" "6\x0A" "00:00:06,000 --> 00:00:06,500\x0ATo moja pierwsza kradzie\xBF, nie psuj mi debiutu.\x0A\x0A" "7\x0A" "00:00:07,000 --> 00:00:07,500\x0APr\xF3" "buj\xEA zrozumie\xE6, co si\xEA sta\xB3o w\xB3" "a\x9Cnie teraz.\x0A\x0A" "8\x0A" "00:00:08,000 --> 00:00:08,500\x0A\xAF\xF3\xB3ty \x9Cwit nad Wis\xB3\xB9, ci\xB9gle \x9Cpiewaj\xB9 ptaki.\x0A\x0A" "9\x0A" "00:00:09,000 --> 00:00:09,500\x0AZa\xBF\xF3\xB3\xE6 g\xEA\x9Cl\xB9 ja\x9F\xF1.\x0A\x0A" "10\x0A" "00:00:10,000 --> 00:00:10,500\x0ATo moja pierwsza kradzie\xBF, nie psuj mi debiutu.\x0A\x0A" "11\x0A" "00:00:11,000 --> 00:00:11,500\x0APr\xF3" "buj\xEA zrozumie\xE6, co si\xEA sta\xB3o w\xB3" "a\x9Cnie teraz.\x0A\x0A" "12\x0A" "00:00:12,000 --> 00:00:12,500\x0A\xAF\xF3\xB3ty \x9Cwit nad Wis\xB3\xB9, ci\xB9gle \x9Cpiewaj\xB9 ptaki.\x0A\x0A";
  static const char utf[] = "1\n00:00:01,000 --> 00:00:02,000\nZa\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87\n";
  static struct ub_st_enc_choice c;
  memset(&c, 0, sizeof c); c.size = sizeof c;
  CHECK(A->size >= offsetof(struct ub_subtext_api, enc_choice) + sizeof A->enc_choice && A->enc_choice);
  /* a tie: asked, the two readings and the line that shows them */
  CHECK(A->enc_choice(e, ask, sizeof ask - 1, 0, &c) == 0 && c.detected == UB_ST_ENC_CP1250 && c.confidence == 0 &&
        (c.flags & UB_ST_CHOICE_ASK) && c.asked == 2 && c.count >= 2 && c.sample_line == 3);
  CHECK(c.cand[0].enc == UB_ST_ENC_CP1250 && c.cand[1].enc == UB_ST_ENC_CP1252 && c.cand[0].score == 100 && c.cand[1].score == 100);
  CHECK(!strcmp(c.cand[0].sample, "Les caract\xC4\x8Dres sp\xC3\xA9" "ciaux du r\xC3\xA9pertoire.") && !strcmp(c.cand[1].sample, "Les caract\xC3\xA8res sp\xC3\xA9" "ciaux du r\xC3\xA9pertoire."));
  /* sure: not asked; Unicode: nothing to choose; GB2312 by the strong test: read so, not asked;
   * KOI8-R is no GB2312 (its runs are odd as often as even) */
  CHECK(A->enc_choice(e, pl, sizeof pl - 1, 0, &c) == 0 && c.detected == UB_ST_ENC_CP1250 && !(c.flags & UB_ST_CHOICE_ASK) && !c.asked && c.count > 2);
  CHECK(A->enc_choice(e, utf, sizeof utf - 1, 0, &c) == 0 && c.detected == UB_ST_ENC_UTF8 && c.flags == UB_ST_CHOICE_UNICODE && !c.count);
  CHECK(A->enc_choice(e, zh, sizeof zh - 1, 0, &c) == 0 && c.detected == UB_ST_ENC_GB2312 && c.cand[0].enc == UB_ST_ENC_GB2312 && !(c.flags & UB_ST_CHOICE_ASK));
  CHECK(A->enc_choice(e, ru, sizeof ru - 1, 0, &c) == 0 && c.detected == UB_ST_ENC_KOI8R && c.cand[0].enc == UB_ST_ENC_KOI8R);
  {  /* sure enough (confidence 15) with a question of 3: not asked; five-letter Russian words
      in KOI8-R pair up like GB2312 (four bytes in five) but their runs are odd: no GB2312 */
   static const char cs[] = "1\x0A" "00:00:01,000 --> 00:00:01,500\x0AKos m\xE1 za\xB9 pi\xE8" "at\xECl\xFD zob\xE1k.\x0A\x0A" "2\x0A" "00:00:02,000 --> 00:00:02,500\x0APro sv\xE9 kr\xE1sn\xE9 zbarven\xED je chov\xE1n.\x0A\x0A";
   static const char k5[] = "1\x0A" "00:00:01,000 --> 00:00:01,500\x0A\xCB\xCE\xC9\xC7\xC1 \xCC\xC1\xCD\xD0\xC1 \xCB\xCE\xC9\xC7\xC1\x0A\x0A" "2\x0A" "00:00:02,000 --> 00:00:02,500\x0A\xCB\xCE\xC9\xC7\xC1 \xCC\xC1\xCD\xD0\xC1 \xCB\xCE\xC9\xC7\xC1\x0A\x0A" "3\x0A" "00:00:03,000 --> 00:00:03,500\x0A\xCB\xCE\xC9\xC7\xC1 \xCC\xC1\xCD\xD0\xC1 \xCB\xCE\xC9\xC7\xC1\x0A\x0A" "4\x0A" "00:00:04,000 --> 00:00:04,500\x0A\xCB\xCE\xC9\xC7\xC1 \xCC\xC1\xCD\xD0\xC1 \xCB\xCE\xC9\xC7\xC1\x0A\x0A" "5\x0A" "00:00:05,000 --> 00:00:05,500\x0A\xCB\xCE\xC9\xC7\xC1 \xCC\xC1\xCD\xD0\xC1 \xCB\xCE\xC9\xC7\xC1\x0A\x0A" "6\x0A" "00:00:06,000 --> 00:00:06,500\x0A\xCB\xCE\xC9\xC7\xC1 \xCC\xC1\xCD\xD0\xC1 \xCB\xCE\xC9\xC7\xC1\x0A\x0A";
   CHECK(A->enc_choice(e, cs, sizeof cs - 1, 0, &c) == 0 && c.detected == UB_ST_ENC_ISO8859_2 && c.confidence >= UB_ST_CHOICE_ASK_BELOW &&
         c.asked >= 2 && !(c.flags & UB_ST_CHOICE_ASK));
   CHECK(A->enc_choice(e, k5, sizeof k5 - 1, 0, &c) == 0 && c.detected == UB_ST_ENC_KOI8R);
  }
  {  /* the readings differ only where no text line is (a timing line): not asked, but every
      reading has a preview, so the Advanced list keeps them all */
   static const char nl[] = "1\n00:00:01,000 --> 00:00:02,000 \xE9\xE8\n\nHello there\n";
   uint32_t j, all = 1;
   CHECK(A->enc_choice(e, nl, sizeof nl - 1, 0, &c) == 0 && (c.flags & UB_ST_CHOICE_NO_LINE) && !(c.flags & UB_ST_CHOICE_ASK) && c.count >= 2);
   for (j = 0; j < c.count; j++) all &= !strcmp(c.cand[j].sample, "Hello there");
   CHECK(all);
  }
  c.size = 4; CHECK(A->enc_choice(e, ask, sizeof ask - 1, 0, &c) == UB_ST_EINVAL);
 }
 {  /* ABI 1.2 and 1.3 retired (one engine): their slots stay, NULL */
  CHECK(A->retired_classic_lines == 0 && A->retired_srt_export == 0 && A->size == sizeof *A);
 }
 {  /* glyphs clipped at the left and top edge of a surface (built with
     -fsanitize=pointer-overflow: no pointer may be formed before the pixels) */
  struct ub_st_layout *l = 0;
  uint32_t *px = calloc((size_t)300 * 120, 4), m = 0, k, any = 0;
  struct ub_st_surface sf = {sizeof sf, (uint8_t *)px, 300 * 4, 300, 120, UB_ST_FORMAT_ARGB32};
  struct ub_st_render_opts ro = {sizeof ro, 900, 840, UB_ST_RENDER_CLEAR};   /* cuts through the first line */
  struct ub_st_rect w[4];
  CHECK(A->text_layout(e, s, "To moja pierwsza kradzie\xC5\xBC.", &l) == 0);
  CHECK(A->frame_render(e, l, &sf, &ro, w, 4, &m) == 0 && m == 1);
  CHECK(w[0].x == 900 && w[0].y >= 840 && w[0].x + w[0].w <= 1200 && w[0].y + w[0].h <= 960);   /* cut at the left edge */
  for (k = 0; k < 300 * 120; k++) any |= px[k];
  CHECK(any);
  A->layout_free(l);
  free(px);
 }
 {  /* CLEAR changes only pixels inside the regions it reports, also when
     the surface sees just an empty corner of the layout region or cuts through it */
  struct ub_st_layout *l = 0;
  struct ub_st_rect lr[4], w[4];
  uint32_t nl = 0, m = 0, c, pass;
  CHECK(A->text_layout(e, s, "Ten pierwszy wiersz jest bardzo szeroki\nx", &l) == 0 && A->layout_regions(l, lr, 4, &nl) == 0 && nl == 1);
  for (pass = 0; pass < 2 && nl == 1; pass++) {
   /* pass 0: 40 x 20 at the bottom right of the region (beside the short second line);
      pass 1: 200 x 60 across the region's right edge */
   int32_t ww = pass ? 200 : 40, hh = pass ? 60 : 20, x0 = pass ? lr[0].x + lr[0].w - 100 : lr[0].x + lr[0].w - 40, y0 = lr[0].y + lr[0].h - hh;
   uint32_t *px = malloc((size_t)ww * (size_t)hh * 4), k, changed = 0, outside = 0;
   struct ub_st_surface sf = {sizeof sf, (uint8_t *)px, ww * 4, ww, hh, UB_ST_FORMAT_ARGB32};
   struct ub_st_render_opts ro = {sizeof ro, x0, y0, UB_ST_RENDER_CLEAR};
   for (k = 0; k < (uint32_t)(ww * hh); k++) px[k] = 0x12345678u;
   CHECK(A->frame_render(e, l, &sf, &ro, w, 4, &m) == 0);
   for (k = 0; k < (uint32_t)(ww * hh); k++)
    if (px[k] != 0x12345678u) {
     int32_t x = x0 + (int32_t)(k % (uint32_t)ww), y = y0 + (int32_t)(k / (uint32_t)ww);
     changed++;
     for (c = 0; c < m; c++) if (x >= w[c].x && x < w[c].x + w[c].w && y >= w[c].y && y < w[c].y + w[c].h) break;
     if (c == m) outside++;
    }
   if (outside) printf("FAIL CLEAR pass %u: %u of %u changed pixels outside the %u reported regions\n", pass, outside, changed, m);
   CHECK(changed > 0 && outside == 0 && m == 1);
   free(px);
  }
  A->layout_free(l);
 }
 {  /* every setting Classic does not draw takes the styled path (never a
     silent Classic approximation); what Classic draws, and settings of switched-off
     features, stay Classic */
  static const char *const refused[][2] = {
   {"outline.enabled", "off"}, {"outline.width", "4px"}, {"outline.opacity", "50%"}, {"outline.softness", "1px"},
   {"text.opacity", "50%"}, {"render.alpha", "straight"}, {"render.hinting", "none"}, {"font.weight", "700"},
   {"font.italic", "on"}, {"font.synthetic_bold", "on"}, {"layout.align", "left"}, {"layout.line_spacing", "150%"},
   {"layout.letter_spacing", "5px"}, {"layout.max_lines", "2"}, {"layout.wrap", "balanced"}, {"text_rules.tags", "styled"},
   {"outline.mode", "edt"}, {"render.aa", "full"}, {"layout.geometry", "canvas"},
   {"font.size_mode", "fixed"}, {"shadow.enabled", "on"}, {"box.enabled", "on"}};
  static const char *const drawn[][2] = {
   {"text.color", "#FFFF00"}, {"text.brightness", "80%"}, {"outline.color", "#202020"}, {"render.backend", "ft213"},
   {"shadow.blur", "6px"}, {"box.color", "#123456"}, {"font.size", "40px"}, {"layout.margin_v", "80px"}, {"layout.anchor", "8"},
   {"text_rules.overlap", "stack"}};   /* F3: every look stacks (D8), the key changes nothing */
  uint32_t i;
  for (i = 0; i < sizeof refused / sizeof refused[0]; i++) {
   struct ub_st_style_doc *d2 = 0;
   struct ub_st_style *s2 = 0;
   struct ub_st_layout *l = 0;
   struct ub_st_stats a, b;
   int rc;
   memset(&a, 0, sizeof a); a.size = sizeof a; b = a;
   CHECK(A->style_doc_parse(e, "", 0, &d2, 0) == 0 && A->style_set(d2, UB_ST_SCOPE_BASE, "render.backend", "ft213") == 0);
   CHECK(A->style_set(d2, UB_ST_SCOPE_BASE, refused[i][0], refused[i][1]) == 0 && A->style_resolve(e, d2, UB_ST_PROFILE_SDR, &NATIVE, &s2) == 0);
   CHECK(A->engine_stats(e, &a) == 0);
   rc = A->text_layout(e, s2, "x", &l);
   CHECK(A->engine_stats(e, &b) == 0);
   if (rc || b.styled_layouts != a.styled_layouts + 1) printf("FAIL Classic drew %s = %s (rc %d)\n", refused[i][0], refused[i][1], rc);
   CHECK(rc == 0 && l && b.styled_layouts == a.styled_layouts + 1 && b.styled_fallbacks == a.styled_fallbacks);
   A->layout_free(l); A->style_free(s2); A->style_doc_free(d2);
  }
  for (i = 0; i < sizeof drawn / sizeof drawn[0]; i++) {
   struct ub_st_style_doc *d2 = 0;
   struct ub_st_style *s2 = 0;
   struct ub_st_layout *l = 0;
   struct ub_st_stats a, b;
   memset(&a, 0, sizeof a); a.size = sizeof a; b = a;
   CHECK(A->style_doc_parse(e, "", 0, &d2, 0) == 0 && A->style_set(d2, UB_ST_SCOPE_BASE, "render.backend", "ft213") == 0);
   CHECK(A->style_set(d2, UB_ST_SCOPE_BASE, drawn[i][0], drawn[i][1]) == 0 && A->style_resolve(e, d2, UB_ST_PROFILE_SDR, &NATIVE, &s2) == 0);
   CHECK(A->engine_stats(e, &a) == 0);
   CHECK(A->text_layout(e, s2, "x", &l) == 0 && l);
   CHECK(A->engine_stats(e, &b) == 0 && b.styled_layouts == a.styled_layouts);
   A->layout_free(l); A->style_free(s2); A->style_doc_free(d2);
  }
 }
 {  /* no font of the style's family */
  struct ub_st_style *s3 = 0;
  struct ub_st_layout *l = 0;
  CHECK(A->style_reset(d, UB_ST_SCOPE_ALL) == 0 && A->style_set(d, UB_ST_SCOPE_BASE, "font.family", "bundled:Missing") == 0);
  CHECK(A->style_resolve(e, d, UB_ST_PROFILE_SDR, &NATIVE, &s3) == 0 && A->text_layout(e, s3, "x", &l) == UB_ST_ENOFONT);
  A->style_free(s3);
 }
 A->style_free(s); A->style_doc_free(d);
 A->engine_destroy(e);
}

#ifdef SUBTEXT_SO
/* Classic on the player's FreeType through the API: the native capture, bit for bit */
static void test_fw2311(const char *ttf, const char *golden) {
 struct ub_st_engine *e = engine(16u << 20, 2u << 20);
 struct ub_st_font_opts o = {sizeof o, UB_ST_BACKEND_FW2311, 0, 0, "rom:F015T"};
 struct ub_st_font_info info;
 struct ub_st_style *s = 0;
 struct ub_st_layout *l = 0;
 struct ub_st_stats st;
 uint32_t id = 0, m = 0, n = 0;
 struct ub_st_rect w[4];
 memset(&info, 0, sizeof info); info.size = sizeof info;
 {
  int rc = A->font_add_path(e, ttf, &o, &id);
  if (rc) printf("fw2311 font_add_path: %d\n", rc);
  CHECK(rc == 0 && A->font_query_info(e, id, &info) == 0);
 }
 CHECK(info.backend == UB_ST_BACKEND_FW2311 && info.backend_version == (2u << 16 | 3u << 8 | 11u) && info.polish_mask == 0x3FFFF);
 CHECK(A->style_resolve(e, 0, UB_ST_PROFILE_SDR, &NATIVE, &s) == 0);   /* no file: pure Classic */
 pipeline(e, s);
 CHECK(A->text_layout(e, s, "To moja pierwsza kradzie\xC5\xBC.\nNie psuj mi debiutu.", &l) == 0);
 {
  uint32_t *win = calloc((size_t)1498 * 408, 4);
  struct ub_st_surface ws = {sizeof ws, (uint8_t *)win, 1498 * 4, 1498, 408, UB_ST_FORMAT_ARGB32};
  struct ub_st_render_opts wo = {sizeof wo, 211, 779, UB_ST_RENDER_CLEAR};
  uint8_t *g = golden && strcmp(golden, "-") ? slurp(golden, &n) : 0;
  CHECK(A->frame_render(e, l, &ws, &wo, w, 4, &m) == 0 && m == 1 && w[0].x == 211 + 373 && w[0].y == 779 + 73 && w[0].w == 748 && w[0].h == 128);
  if (g) {
   uint32_t y, diff = 0, pitch;
   memcpy(&pitch, g + 16, 4);
   CHECK(n >= 32 + pitch * 408u && pitch == 1498 * 4);
   for (y = 0; y < 408 && n >= 32 + pitch * 408u; y++) diff += memcmp(g + 32 + (size_t)y * pitch, win + (size_t)y * 1498, 1498 * 4) != 0;
   CHECK(diff == 0);
   printf("classic through the API on fw2311: %s\n", diff ? "DIFFERENT rows" : "bit-exact with the native capture");
   free(g);
  } else printf("classic through the API on fw2311: no golden capture given\n");
  free(win);
 }
 A->layout_free(l);
 memset(&st, 0, sizeof st); st.size = sizeof st;
 CHECK(A->engine_stats(e, &st) == 0 && st.backend_classic == UB_ST_BACKEND_FW2311);
 A->style_free(s);
 A->engine_destroy(e);
}
#endif

#ifdef SUBTEXT_SO
#include <time.h>
static double ms_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
/* The Classic budget, guarded
 * under qemu-arm:
 * - cold (empty glyph cache) <= 10 ms per cue;
 * - cached <= 3 ms per cue for typical 2-line cues rendered with UB_ST_RENDER_CLEAR (a
 *   standalone caller: room preview, tests), and for the worst case, Large 4 lines, in
 *   the live playback contract: the screen layer clears the previous regions itself, so
 *   the engine renders with flags 0; Large 4 lines with CLEAR is reported for
 *   information only (it is the DDR write ceiling of a 2.1 MB region, not CPU work).
 * qemu on the PC is not the A53. Factors A53/qemu, from the same library measured both
 * ways (ubsubtext_bench on the player during a film, load 14, libubsubtext-
 * 4134046a363265d0, and under qemu): cold 2.6 (measured up to 2.5 earlier, Large 4 lines);
 * cached with CLEAR 4.5 (measured 3.7-4.3); cached without CLEAR 4.8 (measured 4.7). The fastest of several runs is used (host
 * noise only slows runs down). The hard check is opt-in (UB820_BUDGET_GUARD=1), since
 * qemu time depends on the host CPU; by default an over-budget prediction is a warning.
 * ubsubtext_bench on the player gives the real figure. */
static void test_budget(const char *ttf) {
 static const struct { const char *name; int32_t size_step; uint32_t flags; int binding; const char *text; } C[] = {
  {"61 glyphs, 2 lines, Normal, CLEAR", 0, UB_ST_RENDER_CLEAR, 1, "Ju\xC5\xBC prawie sko\xC5\x84" "czy\xC5\x82" "am, ciiiii\xE2\x80\xA6\n"
   "Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 g\xC4\x99\xC5\x9Bl\xC4\x85 ja\xC5\xBA\xC5\x84 \xE2\x80\x94 \xE2\x80\x9E\xC4\x84\xC4\x86\xC4\x98\xC5\x81\xC5\x83\xC3\x93\xC5\x9A\xC5\xB9\xC5\xBB\xE2\x80\x9D"},
  {"long line, Large, 4 lines, playback (flags 0)", 2, 0, 1, "Bardzo d\xC5\x82uga pojedyncza linia, kt\xC3\xB3ra sprawdza, czy i gdzie natywny silnik \xC5\x82"
   "amie tekst, gdy nie mie\xC5\x9B" "ci si\xC4\x99 w oknie napis\xC3\xB3w odtwarzacza."},
  {"long line, Large, 4 lines, CLEAR (information)", 2, UB_ST_RENDER_CLEAR, 0, "Bardzo d\xC5\x82uga pojedyncza linia, kt\xC3\xB3ra sprawdza, czy i gdzie natywny silnik \xC5\x82"
   "amie tekst, gdy nie mie\xC5\x9B" "ci si\xC4\x99 w oknie napis\xC3\xB3w odtwarzacza."}};
 static const double COLD = 2.6, CACHED_CLEAR = 4.5, CACHED_PLAIN = 4.8;
 const char *g = getenv("UB820_BUDGET_GUARD");
 int hard = g && !strcmp(g, "1");
 uint32_t *win = calloc((size_t)1498 * 408, 4), i, k, m;
 struct ub_st_surface ws = {sizeof ws, (uint8_t *)win, 1498 * 4, 1498, 408, UB_ST_FORMAT_ARGB32};
 struct ub_st_rect r[4];
 for (i = 0; i < sizeof C / sizeof C[0]; i++) {
  struct ub_st_native_attrs a = NATIVE;
  struct ub_st_render_opts wo = {sizeof wo, 211, 779, C[i].flags};
  double cold = 1e9, warm = 1e9, t, f = C[i].flags ? CACHED_CLEAR : CACHED_PLAIN;
  int over;
  a.size_step = C[i].size_step;
  for (k = 0; k < 7; k++) {   /* cold: an empty glyph cache each time */
   struct ub_st_engine *e = engine(16u << 20, 2u << 20);
   struct ub_st_font_opts o = {sizeof o, UB_ST_BACKEND_FW2311, 0, 0, "rom:F015T"};
   struct ub_st_style *s = 0;
   struct ub_st_layout *l = 0;
   uint32_t id;
   CHECK(A->font_add_path(e, ttf, &o, &id) == 0 && A->style_resolve(e, 0, UB_ST_PROFILE_SDR, &a, &s) == 0);
   t = ms_now();
   CHECK(A->text_layout(e, s, C[i].text, &l) == 0 && A->frame_render(e, l, &ws, &wo, r, 4, &m) == 0);
   t = ms_now() - t;
   if (k && t < cold) cold = t;            /* the first run also faults the code in */
   if (k + 1 == 7) {                       /* cached, on the last engine */
    uint32_t j;
    for (j = 0; j < 20; j++) {
     struct ub_st_layout *l2 = 0;
     t = ms_now();
     CHECK(A->text_layout(e, s, C[i].text, &l2) == 0 && A->frame_render(e, l2, &ws, &wo, r, 4, &m) == 0);
     t = ms_now() - t;
     if (t < warm) warm = t;
     A->layout_free(l2);
    }
   }
   A->layout_free(l); A->style_free(s); A->engine_destroy(e);
  }
  over = C[i].binding && (cold * COLD > 10.0 || warm * f > 3.0);
  printf("classic budget guard: %s: qemu cold %.2f ms, cached %.2f ms -> A53 about %.1f / %.1f ms (budget 10 / 3%s)%s\n",
         C[i].name, cold, warm, cold * COLD, warm * f, C[i].binding ? "" : ", not binding",
         over ? (hard ? " OVER" : " WARNING: over the predicted budget (set UB820_BUDGET_GUARD=1 to fail)") : "");
  if (hard) CHECK(!over);
 }
 free(win);
}
#endif


/* The ROM's CJK fallback (ZYXiHei GB18030, next to F015T in the test's firmware files),
 * as the TEXT host registers it: on the bundled FreeType from memory the host maps (the
 * font's bytes stay the caller's: the heap does not take the 2.4 MB) and, with the
 * player's FreeType, by path for Classic. Glyph by glyph in every look:
 * - Classic: a CJK cue draws exactly what Classic with ZYXiHei as its own font draws
 *   (same ppem and hinting); a Latin cue is unchanged bit for bit; no chain = the old
 *   picture (F015T's .notdef);
 * - a look: a cue mixing Polish, CJK and kana stays styled (without the fallback it is
 *   shown as Classic, the fail-safe);
 * - memory: the mapping costs the heap little; 400 cues of distinct ideographs stay
 *   inside the glyph cache's limit (evictions, not growth). */
static void cjk_render(struct ub_st_engine *e, struct ub_st_style *s, const char *text, uint32_t *px, struct ub_st_rect *r) {
 struct ub_st_layout *l = 0;
 struct ub_st_surface sf = {sizeof sf, (uint8_t *)px, 1920 * 4, 1920, 1080, UB_ST_FORMAT_ARGB32};
 struct ub_st_render_opts ro = {sizeof ro, 0, 0, UB_ST_RENDER_CLEAR};
 uint32_t m = 0;
 memset(px, 0, (size_t)1920 * 1080 * 4);
 memset(r, 0, sizeof *r);
 CHECK(A->text_layout(e, s, text, &l) == 0 && l);
 if (l) { CHECK(A->frame_render(e, l, &sf, &ro, r, 1, &m) == 0); A->layout_free(l); }
}
static uint32_t ink(const uint32_t *px) { uint32_t i, k = 0; for (i = 0; i < 1920u * 1080u; i++) k += (px[i] & 0xFFFFFFu) != 0; return k; }
static struct ub_st_engine *cjk_engine(const char *ttf, const char *cjk, const void *map, uint32_t mapn, uint32_t backend, int chain, int cjk_as_classic) {
 struct ub_st_engine *e = engine(24u << 20, 8u << 20);
 struct ub_st_font_opts o = {sizeof o, backend, 0, 0, "rom:F015T"};
 uint32_t id = 0, ids[3], n = 0;
 if (cjk_as_classic) {                       /* the reference: ZYXiHei is Classic's own font */
  o.flags = backend == UB_ST_BACKEND_FT213 ? UB_ST_FONT_BORROW : 0;
  if (backend == UB_ST_BACKEND_FT213) CHECK(A->font_add_memory(e, map, mapn, &o, &id) == 0);
  else CHECK(A->font_add_path(e, cjk, &o, &id) == 0);
  return e;
 }
 CHECK(A->font_add_path(e, ttf, &o, &id) == 0);                 /* Classic's F015T */
 o.backend = UB_ST_BACKEND_FT213;
 CHECK(A->font_add_path(e, ttf, &o, &ids[n]) == 0); n++;        /* F015T for the looks */
 o.family = "rom:ZYXiHei"; o.flags = UB_ST_FONT_BORROW;         /* in place, as the host maps the ROM file */
 CHECK(A->font_add_memory(e, map, mapn, &o, &ids[n]) == 0); n++;
 o.flags = 0;
 if (backend == UB_ST_BACKEND_FW2311) { o.backend = UB_ST_BACKEND_FW2311; CHECK(A->font_add_path(e, cjk, &o, &ids[n]) == 0); n++; }
 CHECK(A->font_set_fallbacks(e, ids, chain ? n : 1) == 0);
 return e;
}
static void test_cjk_fallback(const char *ttf, uint32_t backend) {
 static const char cjk_only[] = "\xe4\xbd\xa0\xe5\xa5\xbd\xef\xbc\x8c\xe4\xb8\x96\xe7\x95\x8c\xe3\x80\x82";   /* 你好，世界。 */
 static const char latin[] = "Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 g\xc4\x99\xc5\x9bl\xc4\x85 ja\xc5\xba\xc5\x84";
 static const char mixed[] = "Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 \xe4\xbd\xa0\xe5\xa5\xbd \xe3\x81\x8b\xe3\x81\xaa \xe3\x82\xab\xe3\x83\x8a";   /* Zażółć 你好 かな カナ */
 char cjk[600];
 const char *slash = strrchr(ttf, '/');
 uint8_t *map;
 uint32_t mapn = 0, *a = calloc((size_t)1920 * 1080, 4), *b = calloc((size_t)1920 * 1080, 4);
 struct ub_st_engine *e, *ref, *none;
 struct ub_st_style *s = 0, *sr = 0, *sn = 0;
 struct ub_st_rect ra, rb;
 struct ub_st_stats st;
 snprintf(cjk, sizeof cjk, "%.*sZYXiHei_GB18030_c.ttf", slash ? (int)(slash - ttf + 1) : 0, ttf);
 if (!(map = slurp(cjk, &mapn))) { printf("subtext_api cjk fallback skipped: no %s\n", cjk); free(a); free(b); return; }
 CHECK(a && b);
 /* memory: from the caller's bytes the heap takes the face's records, not the file */
 {
  struct ub_st_engine *m1 = engine(24u << 20, 8u << 20);
  struct ub_st_font_opts o = {sizeof o, UB_ST_BACKEND_FT213, 0, 0, "rom:ZYXiHei"};
  uint32_t id = 0, h0, h1, h2;
  memset(&st, 0, sizeof st); st.size = sizeof st;
  CHECK(A->engine_stats(m1, &st) == 0); h0 = st.heap_used;
  o.flags = UB_ST_FONT_BORROW;
  CHECK(A->font_add_memory(m1, map, mapn, &o, &id) == 0);
  CHECK(A->engine_stats(m1, &st) == 0); h1 = st.heap_used;
  CHECK(A->font_add_path(m1, cjk, &o, &id) == UB_ST_EINVAL);        /* borrowing is for memory */
  o.flags = 2; CHECK(A->font_add_memory(m1, map, mapn, &o, &id) == UB_ST_EINVAL);   /* unknown flags */
  o.flags = 0;
  CHECK(A->font_add_path(m1, cjk, &o, &id) == 0);
  CHECK(A->engine_stats(m1, &st) == 0); h2 = st.heap_used;
  CHECK(h1 - h0 < (512u << 10) && h2 - h1 >= mapn);
  if (backend == UB_ST_BACKEND_FT213)
   printf("subtext_api cjk fallback memory: %u bytes mapped, heap +%u KiB in place, +%u KiB read into the heap\n", mapn, (h1 - h0) >> 10, (h2 - h1) >> 10);
  A->engine_destroy(m1);
 }
 e = cjk_engine(ttf, cjk, map, mapn, backend, 1, 0);
 ref = cjk_engine(ttf, cjk, map, mapn, backend, 0, 1);
 none = cjk_engine(ttf, cjk, map, mapn, backend, 0, 0);
 CHECK(A->style_resolve(e, 0, UB_ST_PROFILE_SDR, &NATIVE, &s) == 0 && A->style_resolve(ref, 0, UB_ST_PROFILE_SDR, &NATIVE, &sr) == 0 &&
       A->style_resolve(none, 0, UB_ST_PROFILE_SDR, &NATIVE, &sn) == 0);
 /* Classic, CJK: the chain's picture is Classic drawn with ZYXiHei itself */
 cjk_render(e, s, cjk_only, a, &ra);
 cjk_render(ref, sr, cjk_only, b, &rb);
 CHECK(ink(a) > 2000 && !memcmp(a, b, (size_t)1920 * 1080 * 4) && ra.w == rb.w && ra.x == rb.x);
 /* without the chain: F015T's .notdef, another picture */
 cjk_render(none, sn, cjk_only, b, &rb);
 CHECK(memcmp(a, b, (size_t)1920 * 1080 * 4) != 0);
 /* Classic, Polish: bit for bit what it was */
 cjk_render(e, s, latin, a, &ra);
 cjk_render(none, sn, latin, b, &rb);
 CHECK(ink(a) > 2000 && !memcmp(a, b, (size_t)1920 * 1080 * 4));
 memset(&st, 0, sizeof st); st.size = sizeof st;
 CHECK(A->engine_stats(e, &st) == 0 && st.backend_classic == backend);
 /* a look: the mixed cue stays styled with the fallback, Classic (fail-safe) without */
 {
  static const char cfg[] = "[style]\nshadow.enabled = on\n";
  struct ub_st_style_doc *d = 0, *dn = 0;
  struct ub_st_style *ls = 0, *lsn = 0;
  uint32_t f0, fn0, ln0;
  CHECK(A->style_doc_parse(e, cfg, sizeof cfg - 1, &d, 0) == 0 && A->style_resolve(e, d, UB_ST_PROFILE_SDR, &NATIVE, &ls) == 0);
  CHECK(A->style_doc_parse(none, cfg, sizeof cfg - 1, &dn, 0) == 0 && A->style_resolve(none, dn, UB_ST_PROFILE_SDR, &NATIVE, &lsn) == 0);
  CHECK(A->engine_stats(e, &st) == 0); f0 = st.styled_fallbacks;
  cjk_render(e, ls, mixed, a, &ra);
  CHECK(A->engine_stats(e, &st) == 0 && st.styled_fallbacks == f0 && ink(a) > 2000);
  CHECK(A->engine_stats(none, &st) == 0); fn0 = st.styled_fallbacks; ln0 = st.styled_layouts;
  cjk_render(none, lsn, mixed, b, &rb);   /* no CJK font: boxes, inside the look */
  CHECK(A->engine_stats(none, &st) == 0 && st.styled_fallbacks == fn0 && st.styled_layouts == ln0 + 1 && memcmp(a, b, (size_t)1920 * 1080 * 4));
  A->style_free(ls); A->style_free(lsn); A->style_doc_free(d); A->style_doc_free(dn);
 }
 /* warming takes each glyph from the font Classic will draw it with: after it, a CJK
  * cue is drawn from the cache (no miss) */
 {
  static const char srt[] = "1\n00:00:01,000 --> 00:00:02,000\n\xe6\x98\xa5\xe7\x9c\xa0\xe4\xb8\x8d\xe8\xa7\x89\xe6\x99\x93 Ala\n";   /* five ideographs, then Latin */
  struct ub_st_subs *subs = 0;
  struct ub_st_frame_key key;
  struct ub_st_layout *l = 0;
  struct ub_st_surface sf = {sizeof sf, (uint8_t *)a, 1920 * 4, 1920, 1080, UB_ST_FORMAT_ARGB32};
  struct ub_st_render_opts ro = {sizeof ro, 0, 0, UB_ST_RENDER_CLEAR};
  uint32_t misses, m = 0;
  int rc, k = 0;
  memset(&key, 0, sizeof key); key.size = sizeof key;
  CHECK(A->subs_parse(e, srt, sizeof srt - 1, 0, &subs, 0) == 0);
  while ((rc = A->warm_glyphs(e, s, subs, 100000)) == 1 && k < 100) k++;
  CHECK(rc == 0);
  memset(&st, 0, sizeof st); st.size = sizeof st;
  CHECK(A->engine_stats(e, &st) == 0); misses = st.cache_misses;
  CHECK(A->subs_at(subs, 135000, &key, 0) == 0 && key.n == 1 && A->frame_layout(e, s, subs, &key, &l) == 0);
  CHECK(A->frame_render(e, l, &sf, &ro, &ra, 1, &m) == 0 && ink(a) > 2000);
  CHECK(A->engine_stats(e, &st) == 0 && st.cache_misses == misses);
  A->layout_free(l); A->subs_free(subs);
 }
 /* the cache with many distinct ideographs: bounded by its limit */
 {
  static char cue[64];
  uint32_t i, k, peak;
  for (i = 0; i < 400; i++) {
   char *o = cue;
   for (k = 0; k < 12; k++) {
    uint32_t cp = 0x4E00 + (i * 12 + k) * 3 % 20900;
    *o++ = (char)(0xE0 | cp >> 12); *o++ = (char)(0x80 | (cp >> 6 & 0x3F)); *o++ = (char)(0x80 | (cp & 0x3F));
   }
   *o = 0;
   cjk_render(e, s, cue, a, &ra);
  }
  memset(&st, 0, sizeof st); st.size = sizeof st;
  CHECK(A->engine_stats(e, &st) == 0);
  peak = st.heap_peak;
  CHECK(st.cache_evictions > 0 && st.heap_peak < (24u << 20));
  printf("subtext_api cjk fallback (%s): Classic CJK = ZYXiHei's own Classic picture, Latin unchanged, a mixed look stays styled; "
         "4800 ideographs: cache %u KiB, %u evictions, heap peak %u KiB\n", backend == UB_ST_BACKEND_FW2311 ? "fw2311" : "ft213",
         st.cache_used >> 10, st.cache_evictions, peak >> 10);
 }
 A->style_free(s); A->style_free(sr); A->style_free(sn);
 A->engine_destroy(e); A->engine_destroy(ref); A->engine_destroy(none);
 free(map); free(a); free(b);
}
/* The owner's TV check: U+30FB KATAKANA MIDDLE DOT in "東京・大阪" was a box. No
 * ROM font has it (F015T, NimbusSans, F015T-Bold, ZYXiHei GB18030: all have U+00B7), so it
 * is drawn as its equivalent, in every look: each look's picture of U+30FB is its picture
 * of U+00B7, never the picture of a code point no font has (U+9FFF: the .notdef box), and
 * a look stays styled (no Classic fail-safe); a code point no font has and no equivalent
 * stands for is the look's box, with the look's effects, never a Classic cue. */
/* Pixels of a straight-alpha picture: dark (an outline, a shadow, a box: every channel
 * under 0x60, alpha over 0x30: a blurred shadow is faint) and light (the text: some
 * channel over 0x90, alpha over 0x80). */
static void effect_pixels_at(const uint32_t *px, uint32_t *dark, uint32_t *light, uint32_t dark_alpha) {
 uint32_t i;
 *dark = *light = 0;
 for (i = 0; i < 1920u * 1080u; i++) {
  uint32_t p = px[i], al = p >> 24, rr = p >> 16 & 255, gg = p >> 8 & 255, bb = p & 255;
  if (rr < 0x60 && gg < 0x60 && bb < 0x60) { if (al > dark_alpha) (*dark)++; }
  else if (al > 0x80 && (rr > 0x90 || gg > 0x90 || bb > 0x90)) (*light)++;
 }
}
static void effect_pixels(const uint32_t *px, uint32_t *dark, uint32_t *light) { effect_pixels_at(px, dark, light, 0x30); }
static void test_middle_dot_looks(const char *ttf, uint32_t backend) {
#define LOOK_ID(id, name, keys) id,
 static const char *const looks[UB_ST_LOOKS] = { UB_ST_LOOK_LIST(LOOK_ID) };
#undef LOOK_ID
 static const char katakana[] = "\xe6\x9d\xb1\xe4\xba\xac\xe3\x83\xbb\xe5\xa4\xa7\xe9\x98\xaa";   /* 東京・大阪 */
 static const char middle[] = "\xe6\x9d\xb1\xe4\xba\xac\xc2\xb7\xe5\xa4\xa7\xe9\x98\xaa";        /* 東京·大阪 */
 static const char nofont[] = "\xe6\x9d\xb1\xe4\xba\xac\xe9\xbf\xbf\xe5\xa4\xa7\xe9\x98\xaa";    /* 東京, U+9FFF, 大阪 */
 static const struct { const char *family, *file; } rom[] = {{"rom:F015T-Bold", "f015006t.ttf"}, {"rom:NimbusSans", "n019th3g.ttf"}};
 char path[600], cjk[600];
 const char *slash = strrchr(ttf, '/');
 uint8_t *map;
 uint32_t mapn = 0, id = 0, ids[4], n = 0, k, f0, l0;
 uint32_t *a = calloc((size_t)1920 * 1080, 4), *b = calloc((size_t)1920 * 1080, 4), *c = calloc((size_t)1920 * 1080, 4);
 struct ub_st_engine *e;
 struct ub_st_font_opts o = {sizeof o, backend, 0, 0, "rom:F015T"};
 struct ub_st_stats st;
 struct ub_st_rect r;
 snprintf(cjk, sizeof cjk, "%.*sZYXiHei_GB18030_c.ttf", slash ? (int)(slash - ttf + 1) : 0, ttf);
 if (!(map = slurp(cjk, &mapn))) { printf("subtext_api middle dot skipped: no %s\n", cjk); free(a); free(b); free(c); return; }
 e = engine(24u << 20, 8u << 20);
 CHECK(A->font_add_path(e, ttf, &o, &id) == 0);                             /* Classic */
 o.backend = UB_ST_BACKEND_FT213;
 CHECK(A->font_add_path(e, ttf, &o, &ids[n]) == 0); n++;                    /* F015T for the looks */
 for (k = 0; k < 2; k++) {
  snprintf(path, sizeof path, "%.*s%s", slash ? (int)(slash - ttf + 1) : 0, ttf, rom[k].file);
  o.family = rom[k].family; CHECK(A->font_add_path(e, path, &o, &id) == 0);
 }
 o.family = "rom:ZYXiHei"; o.flags = UB_ST_FONT_BORROW;
 CHECK(A->font_add_memory(e, map, mapn, &o, &ids[n]) == 0); n++;
 o.flags = 0;
 if (backend == UB_ST_BACKEND_FW2311) { o.backend = UB_ST_BACKEND_FW2311; CHECK(A->font_add_path(e, cjk, &o, &ids[n]) == 0); n++; }
 CHECK(A->font_set_fallbacks(e, ids, n) == 0);
 for (k = 0; k < UB_ST_LOOKS; k++) {
  char cfg[96];
  struct ub_st_style_doc *d = 0;
  struct ub_st_style *s = 0;
  snprintf(cfg, sizeof cfg, "[subtitle_style]\npreset = %s\n", looks[k]);
  CHECK(A->style_doc_parse(e, cfg, (uint32_t)strlen(cfg), &d, 0) == 0 && A->style_resolve(e, d, UB_ST_PROFILE_SDR, &NATIVE, &s) == 0);
  memset(&st, 0, sizeof st); st.size = sizeof st;
  CHECK(A->engine_stats(e, &st) == 0); f0 = st.styled_fallbacks; l0 = st.styled_layouts;
  cjk_render(e, s, katakana, a, &r);
  cjk_render(e, s, middle, b, &r);
  CHECK(A->engine_stats(e, &st) == 0 && st.styled_fallbacks == f0);         /* the look stayed itself */
  CHECK(k == 0 ? st.styled_layouts == l0 : st.styled_layouts == l0 + 2);   /* Classic, or both lines on the styled path */
  cjk_render(e, s, nofont, c, &r);
  if (memcmp(a, b, (size_t)1920 * 1080 * 4) || !memcmp(a, c, (size_t)1920 * 1080 * 4)) printf("middle dot wrong in look %s\n", looks[k]);
  CHECK(ink(a) > 1000 && !memcmp(a, b, (size_t)1920 * 1080 * 4) && memcmp(a, c, (size_t)1920 * 1080 * 4));
  {  /* the owner's TV check: CJK taken from the fallback font keeps the look (outline, shadow,
      box): its dark effect pixels against its light text pixels are in the proportion of
      the look's Latin, and the line stays on the styled path */
   static const char cj[] = "\xe6\x9d\xb1\xe4\xba\xac\xe5\xa4\xa7\xe9\x98\xaa";   /* 東京大阪, from ZYXiHei */
   static const char la[] = "Zaz\xc3\xb3\xc5\x82\xc4\x87 MW";                           /* the look's own font */
   uint32_t dl, ll, dc, lc;
   CHECK(A->engine_stats(e, &st) == 0); f0 = st.styled_fallbacks;   /* after U+9FFF's own fail-safe */
   cjk_render(e, s, la, a, &r); effect_pixels(a, &dl, &ll);
   cjk_render(e, s, cj, b, &r); effect_pixels(b, &dc, &lc);
   CHECK(A->engine_stats(e, &st) == 0 && st.styled_fallbacks == f0);
   if (!(ll > 200 && lc > 200 && dl > ll / 20 && dc > lc / 20 && (uint64_t)dc * ll * 3 > (uint64_t)dl * lc && (uint64_t)dc * ll < (uint64_t)dl * lc * 3))
    printf("look %s: Latin %u dark / %u light, CJK %u dark / %u light\n", looks[k], dl, ll, dc, lc);
   CHECK(ll > 200 && lc > 200 && dl > ll / 20 && dc > lc / 20);
   CHECK((uint64_t)dc * ll * 3 > (uint64_t)dl * lc && (uint64_t)dc * ll < (uint64_t)dl * lc * 3);   /* within a factor of 3 */
  }
  {  /* boxes only (U+9FFF: no font has it, no equivalent): drawn in the look, with its effects */
   static const char boxes[] = "\xe9\xbf\xbf \xe9\xbf\xbf \xe9\xbf\xbf";
   uint32_t db, lb, l1;
   CHECK(A->engine_stats(e, &st) == 0); f0 = st.styled_fallbacks; l1 = st.styled_layouts;
   cjk_render(e, s, boxes, a, &r); effect_pixels_at(a, &db, &lb, 0x08);   /* a box's thin lines cast a faint shadow */
   CHECK(A->engine_stats(e, &st) == 0 && st.styled_fallbacks == f0 && st.styled_layouts == l1 + (k ? 1u : 0u));
   if (!(lb > 100 && db > lb / 20)) printf("look %s: boxes %u dark / %u light\n", looks[k], db, lb);
   CHECK(lb > 100 && db > lb / 20);
  }
  A->style_free(s); A->style_doc_free(d);
 }
 printf("subtext_api middle dot (%s): U+30FB drawn as U+00B7 in all %d looks, never the box; CJK keeps each look's effects; a character no font has is the box in the look, with its effects\n", backend == UB_ST_BACKEND_FW2311 ? "fw2311" : "ft213", UB_ST_LOOKS);
 A->engine_destroy(e);
 free(map); free(a); free(b); free(c);
}
/* D8: overlapping cues are shown together in every look, stacked; gate
 * T47. Classic draws a stack exactly as one cue whose lines are the cues, the latest on top
 * and the earliest at the bottom (text_layout of that text is the oracle, pixel for pixel);
 * a nested cue appears; more than 8 visible: the 8 that started first; more than 16 lines:
 * a later cue that does not fit whole waits; a look stacks whatever text_rules.overlap says. */
static void stack_render(struct ub_st_engine *e, const struct ub_st_layout *l, uint32_t *px) {
 struct ub_st_surface sf = {sizeof sf, (uint8_t *)px, 1920 * 4, 1920, 1080, UB_ST_FORMAT_ARGB32};
 struct ub_st_render_opts ro = {sizeof ro, 0, 0, UB_ST_RENDER_CLEAR};
 struct ub_st_rect r[UB_ST_MAX_REGIONS];
 uint32_t n = 0;
 memset(px, 0, 1920u * 1080u * 4u);
 CHECK(A->frame_render(e, l, &sf, &ro, r, UB_ST_MAX_REGIONS, &n) == 0);
}
/* the frame at t (90 kHz) and the text laid out as one cue: the same pixels; keyed: its cue count */
static int stack_same(struct ub_st_engine *e, struct ub_st_style *s, const struct ub_st_subs *subs, int64_t t, const char *as_one, uint32_t keyed) {
 static uint32_t a[1920 * 1080], b[1920 * 1080];
 struct ub_st_frame_key key;
 struct ub_st_layout *l1 = 0, *l2 = 0;
 int same;
 memset(&key, 0, sizeof key); key.size = sizeof key;
 if (A->subs_at(subs, t, &key, 0) || key.n != keyed || A->frame_layout(e, s, subs, &key, &l1) || A->text_layout(e, s, as_one, &l2)) {
  if (l1) A->layout_free(l1);
  if (l2) A->layout_free(l2);
  return 0;
 }
 stack_render(e, l1, a); stack_render(e, l2, b);
 same = !memcmp(a, b, sizeof a) && ink(a) > 500;
 A->layout_free(l1); A->layout_free(l2);
 return same;
}
static void test_stack(const char *ttf) {
 static const char srt[] =
  "1\n00:00:01,000 --> 00:00:10,000\nAlpha\n\n"
  "2\n00:00:02,000 --> 00:00:05,000\nBravo\n\n"                       /* inside Alpha */
  "3\n00:00:02,000 --> 00:00:03,000\nCharlie\n\n"                     /* the same start as Bravo */
  "4\n00:00:30,000 --> 00:01:00,000\nE1\n\n5\n00:00:31,000 --> 00:01:00,000\nE2\n\n6\n00:00:32,000 --> 00:01:00,000\nE3\n\n"
  "7\n00:00:33,000 --> 00:01:00,000\nE4\n\n8\n00:00:34,000 --> 00:01:00,000\nE5\n\n9\n00:00:35,000 --> 00:01:00,000\nE6\n\n"
  "10\n00:00:36,000 --> 00:01:00,000\nE7\n\n11\n00:00:37,000 --> 00:01:00,000\nE8\n\n12\n00:00:38,000 --> 00:01:00,000\nE9\n\n"
  "13\n00:00:39,000 --> 00:01:00,000\nE10\n\n"
  "14\n00:01:10,000 --> 00:01:20,000\nF1\nF2\nF3\nF4\nF5\nF6\nF7\nF8\nF9\nF10\n\n"
  "15\n00:01:11,000 --> 00:01:25,000\nG1\nG2\nG3\nG4\nG5\nG6\nG7\nG8\nG9\nG10\n\n";
 struct ub_st_engine *e = engine(16u << 20, 4u << 20);
 struct ub_st_font_opts o = {sizeof o, UB_ST_BACKEND_FT213, 0, 0, "rom:F015T"};
 struct ub_st_style_doc *d = 0;
 struct ub_st_style *s = 0, *native = 0, *stack = 0;
 struct ub_st_subs *subs = 0;
 struct ub_st_frame_key key;
 uint32_t id = 0, k;
 static const char cfg[] = "[style]\nrender.backend = ft213\n";
 CHECK(A->font_add_path(e, ttf, &o, &id) == 0);
 CHECK(A->style_doc_parse(e, cfg, sizeof cfg - 1, &d, 0) == 0 && A->style_resolve(e, d, UB_ST_PROFILE_SDR, &NATIVE, &s) == 0);
 CHECK(A->subs_parse(e, srt, sizeof srt - 1, 0, &subs, 0) == 0);
 CHECK(stack_same(e, s, subs, 90 * 1500, "Alpha", 1));                                   /* one cue: itself */
 CHECK(stack_same(e, s, subs, 90 * 2500, "Charlie\nBravo\nAlpha", 3));                  /* the latest on top */
 CHECK(stack_same(e, s, subs, 90 * 4000, "Bravo\nAlpha", 2));                           /* nested: shown */
 /* ten visible: the eight that started first, in start order */
 memset(&key, 0, sizeof key); key.size = sizeof key;
 CHECK(A->subs_at(subs, 90 * 45000, &key, 0) == 0 && key.n == 8);
 for (k = 0; k < key.n; k++) {
  struct ub_st_cue_view v;
  memset(&v, 0, sizeof v); v.size = sizeof v;
  CHECK(A->subs_cue(subs, key.cue[k], &v) == 0 && v.start90k == (int64_t)(30 + k) * 90000);
 }
 CHECK(stack_same(e, s, subs, 90 * 45000, "E8\nE7\nE6\nE5\nE4\nE3\nE2\nE1", 8));
 /* 20 lines: the later cue waits whole; then it shows alone */
 CHECK(stack_same(e, s, subs, 90 * 75000, "F1\nF2\nF3\nF4\nF5\nF6\nF7\nF8\nF9\nF10", 2));
 CHECK(stack_same(e, s, subs, 90 * 82000, "G1\nG2\nG3\nG4\nG5\nG6\nG7\nG8\nG9\nG10", 1));
 /* F3: Classic with text_rules.overlap = stack is Classic, bit-exact: the key changes nothing (an old file's) */
 {
  static const char cfg2[] = "[style]\nrender.backend = ft213\ntext_rules.overlap = stack\n";
  static uint32_t a[1920 * 1080], b[1920 * 1080];
  struct ub_st_style_doc *d2 = 0;
  struct ub_st_style *s2 = 0;
  struct ub_st_layout *l1 = 0, *l2 = 0;
  CHECK(A->style_doc_parse(e, cfg2, sizeof cfg2 - 1, &d2, 0) == 0 && A->style_resolve(e, d2, UB_ST_PROFILE_SDR, &NATIVE, &s2) == 0);
  memset(&key, 0, sizeof key); key.size = sizeof key;
  CHECK(A->subs_at(subs, 90 * 2500, &key, 0) == 0 && key.n == 3);
  CHECK(A->frame_layout(e, s, subs, &key, &l1) == 0 && A->frame_layout(e, s2, subs, &key, &l2) == 0);
  if (l1 && l2) { stack_render(e, l1, a); stack_render(e, l2, b); CHECK(!memcmp(a, b, sizeof a) && ink(a) > 500); }
  if (l1) A->layout_free(l1);
  if (l2) A->layout_free(l2);
  if (s2) A->style_free(s2);
  if (d2) A->style_doc_free(d2);
 }
 /* a look stacks whatever text_rules.overlap says: native and stack give the same picture */
 CHECK(A->style_set(d, UB_ST_SCOPE_BASE, "shadow.enabled", "on") == 0 && A->style_set(d, UB_ST_SCOPE_BASE, "text_rules.overlap", "native") == 0 &&
       A->style_resolve(e, d, UB_ST_PROFILE_SDR, &NATIVE, &native) == 0);
 CHECK(A->style_set(d, UB_ST_SCOPE_BASE, "text_rules.overlap", "stack") == 0 && A->style_resolve(e, d, UB_ST_PROFILE_SDR, &NATIVE, &stack) == 0);
 /* the key alone changes no class either (no fresh layout where the picture is the same) */
 {uint32_t cls = UB_ST_CHANGE_LAYOUT; CHECK(A->style_changes(native, stack, &cls) == 0 && cls == 0);}
 {
  static uint32_t a[1920 * 1080], b[1920 * 1080], c[1920 * 1080];
  struct ub_st_layout *l1 = 0, *l2 = 0, *l3 = 0;
  struct ub_st_cue_view v;
  memset(&key, 0, sizeof key); key.size = sizeof key;
  CHECK(A->subs_at(subs, 90 * 2500, &key, 0) == 0 && key.n == 3);
  CHECK(A->frame_layout(e, native, subs, &key, &l1) == 0 && A->frame_layout(e, stack, subs, &key, &l2) == 0);
  key.n = 1;                                                                               /* the earliest alone */
  memset(&v, 0, sizeof v); v.size = sizeof v;
  CHECK(A->subs_cue(subs, key.cue[0], &v) == 0 && v.start90k == 90000);
  CHECK(A->frame_layout(e, native, subs, &key, &l3) == 0);
  if (l1 && l2 && l3) {
   stack_render(e, l1, a); stack_render(e, l2, b); stack_render(e, l3, c);
   CHECK(!memcmp(a, b, sizeof a) && ink(a) > ink(c) + 500);
  }
  if (l1) A->layout_free(l1);
  if (l2) A->layout_free(l2);
  if (l3) A->layout_free(l3);
 }
 A->style_free(native); A->style_free(stack); A->style_free(s); A->style_doc_free(d); A->subs_free(subs);
 A->engine_destroy(e);
 printf("subtext_api stack: one, three with a nested and a shared start, ten visible (the eight first), twenty lines (the later waits), a look stacks whatever its overlap key says: as the oracle\n");
}
int main(int argc, char **argv) {
 int control = 0;
 if (argc < 3) { printf("usage: subtext_api_test <ttf> <otf> [so fwlib [golden|-] [control]]\n"); return 2; }
#ifdef SUBTEXT_SO
 {
  void *fwlib, *so, *sym;
  const struct ub_subtext_api *(*get)(uint32_t);
  if (argc < 5) return 2;
  control = argc > 6 && !strcmp(argv[6], "control");
  fwlib = dlopen(argv[4], RTLD_NOW | RTLD_GLOBAL);     /* the player has it in its global scope */
  if (!fwlib) { printf("subtext_api_test FAILED: %s\n", dlerror()); return 1; }
  so = dlopen(argv[3], RTLD_NOW | RTLD_LOCAL);
  if (!so) { printf("subtext_api_test FAILED: %s\n", dlerror()); return 1; }
  sym = dlsym(so, "ub_subtext_get_api");
  if (!sym) { printf("subtext_api_test FAILED: no ub_subtext_get_api\n"); return 1; }
  memcpy(&get, &sym, sizeof get);
  if (!control) CHECK(dlsym(so, "FT_Init_FreeType") == 0 && dlsym(so, "st_alloc") == 0);   /* nothing of ours is visible */
  A = get(UB_SUBTEXT_ABI);
  CHECK(get(0) == 0 && get(2) == 0);
 }
#else
 A = ub_subtext_get_api(UB_SUBTEXT_ABI);
 CHECK(ub_subtext_get_api(0) == 0 && ub_subtext_get_api(2) == 0);
#endif
 if (!A) { printf("subtext_api_test FAILED: no table\n"); return 1; }
 if (control) { test_fonts(argv[1], argv[2], 1); printf("subtext_api_test control done\n"); return 0; }
 test_table();
 test_fonts(argv[1], argv[2], 0);
 test_style();
 test_render_ft213(argv[1]);
 test_subs_check(argv[1]);
 test_stack(argv[1]);
 test_cjk_fallback(argv[1], UB_ST_BACKEND_FT213);
 test_middle_dot_looks(argv[1], UB_ST_BACKEND_FT213);
#ifdef SUBTEXT_SO
 test_fw2311(argv[1], argc > 5 ? argv[5] : 0);
 test_cjk_fallback(argv[1], UB_ST_BACKEND_FW2311);
 test_middle_dot_looks(argv[1], UB_ST_BACKEND_FW2311);
 test_budget(argv[1]);
#endif
 if (fails) { printf("subtext_api_test FAILED (%d)\n", fails); return 1; }
 printf("subtext_api_test passed\n");
 return 0;
}
