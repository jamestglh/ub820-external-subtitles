/* Encoding detection and decoding to UTF-8. */
#include "st_internal.h"
#include "lib/subtext/include/ub_subtext_sniff.h"   /* ub_st_units_of: BOMs and BOM-less UTF-16 */
#include "enc_tables.h"
#include <limits.h>
#include <string.h>
#define ST_DETECT_BYTES (64u << 10)   /* the 8-bit scoring reads at most this much: some 600 cues, thousands of letters */

static uint32_t put_utf8(uint8_t *o, uint32_t cp) {
 if (cp < 0x80) { o[0] = (uint8_t)cp; return 1; }
 if (cp < 0x800) { o[0] = (uint8_t)(0xC0 | cp >> 6); o[1] = (uint8_t)(0x80 | (cp & 63)); return 2; }
 if (cp < 0x10000) { o[0] = (uint8_t)(0xE0 | cp >> 12); o[1] = (uint8_t)(0x80 | ((cp >> 6) & 63)); o[2] = (uint8_t)(0x80 | (cp & 63)); return 3; }
 o[0] = (uint8_t)(0xF0 | cp >> 18); o[1] = (uint8_t)(0x80 | ((cp >> 12) & 63));
 o[2] = (uint8_t)(0x80 | ((cp >> 6) & 63)); o[3] = (uint8_t)(0x80 | (cp & 63)); return 4;
}

/* Strict UTF-8: length of the sequence at p (1..4) and its code point, 0 if invalid. */
static uint32_t utf8_seq(const uint8_t *p, uint32_t left, uint32_t *cp) {
 uint32_t c = p[0], need, v, i, min;
 if (c < 0x80) { *cp = c; return 1; }
 if (c >= 0xC2 && c <= 0xDF) { need = 1; v = c & 31; min = 0x80; }
 else if (c >= 0xE0 && c <= 0xEF) { need = 2; v = c & 15; min = 0x800; }
 else if (c >= 0xF0 && c <= 0xF4) { need = 3; v = c & 7; min = 0x10000; }
 else return 0;
 if (left <= need) return 0;
 for (i = 1; i <= need; i++) { if ((p[i] & 0xC0) != 0x80) return 0; v = v << 6 | (p[i] & 63); }
 if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return 0;
 *cp = v;
 return need + 1;
}

uint32_t st_utf8_next(const uint8_t *s, uint32_t n, uint32_t *pos) {
 uint32_t cp = 0, k;
 if (*pos >= n) return 0;
 k = utf8_seq(s + *pos, n - *pos, &cp);
 if (!k) { *pos += 1; return 0xFFFD; }
 *pos += k;
 return cp;
}

static int is_utf8(const uint8_t *in, uint32_t n) {
 uint32_t i = 0, cp, k;
 while (i < n) { k = utf8_seq(in + i, n - i, &cp); if (!k) return 0; i += k; }
 return 1;
}

/* ------------------------------------------------- 8-bit code pages
 * Each code page is read as each language it serves; the reading scores the bytes
 * >= 0x80 (ASCII says nothing about the code page):
 *  - a letter of the language +3, a rare one +1; a letter of the script the language
 *    does not use -2, of another script -2;
 *  - case: a capital right after a lowercase letter -4, a capital inside an all-capital
 *    word +1; Latin: a lowercase letter before an ASCII capital, or a capital before an
 *    ASCII capital and a lowercase letter, -4;
 *  - order: Western pages, three non-ASCII letters in a row -3 (no Western language
 *    writes that); other scripts, a letter touching an ASCII letter -3 (words do not mix
 *    scripts); Cyrillic, a short i after a consonant, a hard or soft sign after a vowel
 *    or at a word's start, a yeru at a word's start, -3 (Hebrew read through CP1251);
 *  - typographic punctuation +1 (Spanish inverted marks before a letter +2; the euro +1,
 *    the generic currency sign -3); other symbols -1; C1 controls, undefined bytes -6;
 *  - t-caron alone between non-letters (ISO-8859-2's reading of CP1252 guillemets) -1.
 * A code page scores as its best language; the best page wins, ties to the earlier
 * (the order below: the pages most subtitles use first). Accuracy on a corpus (uchardet's
 * test texts in every page that holds them, local Polish subtitles): analysis
 * encodings-20261130/measure. */
enum { SC_LATIN, SC_CYRILLIC, SC_GREEK, SC_HEBREW, SC_ARABIC };
struct st_lang { const char *name; uint8_t script; const uint16_t *letters, *rare; };   /* lowercase, 0-terminated; rare: of letters */
static const uint16_t L_PL[] = {0x105,0x107,0x119,0x142,0x144,0xF3,0x15B,0x17A,0x17C,0};
static const uint16_t L_CS[] = {0xE1,0x10D,0x10F,0xE9,0x11B,0xED,0x148,0xF3,0x159,0x161,0x165,0xFA,0x16F,0xFD,0x17E,0};
static const uint16_t L_SK[] = {0xE1,0xE4,0x10D,0x10F,0xE9,0xED,0x13A,0x13E,0x148,0xF3,0xF4,0x155,0x161,0x165,0xFA,0xFD,0x17E,0};
static const uint16_t L_HU[] = {0xE1,0xE9,0xED,0xF3,0xF6,0x151,0xFA,0xFC,0x171,0};
static const uint16_t L_HR[] = {0x10D,0x107,0x111,0x161,0x17E,0};   /* Croatian, Bosnian, Slovene, Serbian Latin */
static const uint16_t L_RO[] = {0x103,0xE2,0xEE,0x15F,0x163,0x219,0x21B,0};
static const uint16_t L_DE[] = {0xE4,0xF6,0xFC,0xDF,0xE9,0};
static const uint16_t L_FR[] = {0xE0,0xE2,0xE6,0xE7,0xE9,0xE8,0xEA,0xEB,0xEE,0xEF,0xF4,0x153,0xF9,0xFB,0xFC,0xFF,0};
static const uint16_t L_ES[] = {0xE1,0xE9,0xED,0xF1,0xF3,0xFA,0xFC,0};
static const uint16_t L_PT[] = {0xE1,0xE2,0xE3,0xE0,0xE7,0xE9,0xEA,0xED,0xF3,0xF4,0xF5,0xFA,0xFC,0};
static const uint16_t L_IT[] = {0xE0,0xE8,0xE9,0xEC,0xED,0xEE,0xF2,0xF3,0xF9,0xFA,0};
static const uint16_t L_NL[] = {0xE9,0xEB,0xEF,0xF3,0xF6,0xFC,0xE8,0xE1,0};
static const uint16_t L_NORDIC[] = {0xE6,0xF8,0xE5,0xE4,0xF6,0xE9,0x161,0x17E,0};   /* Danish, Norwegian, Swedish, Finnish */
static const uint16_t L_IS[] = {0xE1,0xF0,0xE9,0xED,0xF3,0xFA,0xFD,0xFE,0xE6,0xF6,0};
static const uint16_t L_CA[] = {0xE0,0xE7,0xE9,0xE8,0xED,0xEF,0xF2,0xF3,0xFA,0xFC,0xB7,0};
static const uint16_t L_TR[] = {0xE7,0x11F,0x131,0xF6,0x15F,0xFC,0xE2,0xEE,0xFB,0};
static const uint16_t L_LT[] = {0x105,0x10D,0x119,0x117,0x12F,0x161,0x173,0x16B,0x17E,0};
static const uint16_t L_LV[] = {0x101,0x10D,0x113,0x123,0x12B,0x137,0x13C,0x146,0x161,0x16B,0x17E,0};
static const uint16_t L_ET[] = {0xE4,0xF6,0xF5,0xFC,0x161,0x17E,0};
static const uint16_t L_EL[] = {0x3AC,0x3AD,0x3AE,0x3AF,0x3CA,0x3CB,0x3CC,0x3CD,0x3CE,0x390,0x3B0,0x3B1,0x3B2,0x3B3,0x3B4,0x3B5,0x3B6,0x3B7,
 0x3B8,0x3B9,0x3BA,0x3BB,0x3BC,0x3BD,0x3BE,0x3BF,0x3C0,0x3C1,0x3C2,0x3C3,0x3C4,0x3C5,0x3C6,0x3C7,0x3C8,0x3C9,0};
#define CYR_BASE 0x430,0x431,0x432,0x433,0x434,0x435,0x436,0x437,0x438,0x43A,0x43B,0x43C,0x43D,0x43E,0x43F,0x440,0x441,0x442,0x443,0x444,0x445,0x446,0x447,0x448
static const uint16_t L_RU[] = {CYR_BASE,0x439,0x449,0x44A,0x44B,0x44C,0x44D,0x44E,0x44F,0x451,0};
static const uint16_t L_UK[] = {CYR_BASE,0x439,0x449,0x44C,0x44E,0x44F,0x454,0x456,0x457,0x491,0};
static const uint16_t L_BE[] = {CYR_BASE,0x439,0x44B,0x44C,0x44D,0x44E,0x44F,0x451,0x456,0x45E,0};
static const uint16_t L_BG[] = {CYR_BASE,0x439,0x449,0x44A,0x44C,0x44E,0x44F,0};
static const uint16_t L_SR[] = {CYR_BASE,0x452,0x458,0x459,0x45A,0x45B,0x45F,0};   /* Serbian, Macedonian (0x453, 0x455, 0x45C) */
static const uint16_t L_MK[] = {CYR_BASE,0x453,0x455,0x458,0x459,0x45A,0x45C,0x45F,0};
static const uint16_t L_HE[] = {0x5D0,0x5D1,0x5D2,0x5D3,0x5D4,0x5D5,0x5D6,0x5D7,0x5D8,0x5D9,0x5DA,0x5DB,0x5DC,0x5DD,0x5DE,0x5DF,0x5E0,0x5E1,
 0x5E2,0x5E3,0x5E4,0x5E5,0x5E6,0x5E7,0x5E8,0x5E9,0x5EA,0};
static const uint16_t L_AR[] = {0x621,0x622,0x623,0x624,0x625,0x626,0x627,0x628,0x629,0x62A,0x62B,0x62C,0x62D,0x62E,0x62F,0x630,0x631,0x632,
 0x633,0x634,0x635,0x636,0x637,0x638,0x639,0x63A,0x640,0x641,0x642,0x643,0x644,0x645,0x646,0x647,0x648,0x649,0x64A,0x67E,0x686,0x698,0x6AF,
 0x6A9,0x6CC,0};   /* Arabic and Persian */
static const uint16_t R_NONE[] = {0};
static const uint16_t R_PL[] = {0x17A,0}, R_CS[] = {0xF3,0}, R_SK[] = {0xE4,0x13A,0x155,0xF3,0};
static const uint16_t R_HU[] = {0x171,0xFA,0}, R_DE[] = {0xE9,0}, R_FR[] = {0xEB,0xEF,0xFC,0xFF,0xE6,0x153,0xFB,0}, R_ES[] = {0xFC,0};
static const uint16_t R_PT[] = {0xFC,0xF4,0xE0,0}, R_IT[] = {0xED,0xEE,0xF3,0xFA,0}, R_NL[] = {0xEF,0xF3,0xF6,0xFC,0xE8,0xE1,0};
static const uint16_t R_IS[] = {0xFD,0xFE,0}, R_NORDIC[] = {0xE9,0x161,0x17E,0}, R_CA[] = {0xEF,0xFC,0xB7,0}, R_ET[] = {0x161,0x17E,0}, R_TR[] = {0xE2,0xEE,0xFB,0};
static const uint16_t R_RU[] = {0x44A,0x449,0x451,0x44D,0x444,0}, R_UK[] = {0x491,0x449,0x444,0}, R_BE[] = {0x444,0x451,0};
static const uint16_t R_BG[] = {0x44E,0x444,0}, R_SR[] = {0x452,0x45F,0x444,0}, R_MK[] = {0x455,0x45F,0x444,0};
static const uint16_t R_EL[] = {0x390,0x3B0,0x3BE,0x3C8,0x3B6,0}, R_HE[] = {0x5E3,0x5E5,0};
/* a language: its letters score 3, its rare ones 1 (what breaks a tie between two pages
 * that read the same bytes as letters of different languages) */
#define LANG(n, s, l) {n, s, l, R_NONE}
#define LANGR(n, s, l, r) {n, s, l, r}
static const struct st_lang LANGS_CE[] = {LANGR("pl", SC_LATIN, L_PL, R_PL), LANGR("cs", SC_LATIN, L_CS, R_CS), LANGR("sk", SC_LATIN, L_SK, R_SK), LANGR("hu", SC_LATIN, L_HU, R_HU),
 LANG("hr", SC_LATIN, L_HR), LANG("ro", SC_LATIN, L_RO), {0, 0, 0, 0}};
static const struct st_lang LANGS_W[] = {LANGR("de", SC_LATIN, L_DE, R_DE), LANGR("fr", SC_LATIN, L_FR, R_FR), LANGR("es", SC_LATIN, L_ES, R_ES), LANGR("pt", SC_LATIN, L_PT, R_PT),
 LANGR("it", SC_LATIN, L_IT, R_IT), LANGR("nl", SC_LATIN, L_NL, R_NL), LANGR("nordic", SC_LATIN, L_NORDIC, R_NORDIC), LANGR("is", SC_LATIN, L_IS, R_IS), LANGR("ca", SC_LATIN, L_CA, R_CA), LANGR("et", SC_LATIN, L_ET, R_ET), {0, 0, 0, 0}};
static const struct st_lang LANGS_TR[] = {LANGR("tr", SC_LATIN, L_TR, R_TR), {0, 0, 0, 0}};
static const struct st_lang LANGS_BALTIC[] = {LANG("lt", SC_LATIN, L_LT), LANG("lv", SC_LATIN, L_LV), LANGR("et", SC_LATIN, L_ET, R_ET), {0, 0, 0, 0}};
static const struct st_lang LANGS_CYR[] = {LANGR("ru", SC_CYRILLIC, L_RU, R_RU), LANGR("uk", SC_CYRILLIC, L_UK, R_UK), LANGR("be", SC_CYRILLIC, L_BE, R_BE),
 LANGR("bg", SC_CYRILLIC, L_BG, R_BG), LANGR("sr", SC_CYRILLIC, L_SR, R_SR), LANGR("mk", SC_CYRILLIC, L_MK, R_MK), {0, 0, 0, 0}};
static const struct st_lang LANGS_KOI8[] = {LANGR("ru", SC_CYRILLIC, L_RU, R_RU), LANGR("bg", SC_CYRILLIC, L_BG, R_BG), {0, 0, 0, 0}};
static const struct st_lang LANGS_EL[] = {LANGR("el", SC_GREEK, L_EL, R_EL), {0, 0, 0, 0}};
static const struct st_lang LANGS_HE[] = {LANGR("he", SC_HEBREW, L_HE, R_HE), {0, 0, 0, 0}};
static const struct st_lang LANGS_AR[] = {LANG("ar", SC_ARABIC, L_AR), {0, 0, 0, 0}};
struct st_page { uint32_t enc; const uint16_t *tab; const struct st_lang *langs; int western; };
static const struct st_page PAGES[] = {
 {UB_ST_ENC_CP1250, st_cp1250, LANGS_CE, 0}, {UB_ST_ENC_ISO8859_2, st_iso8859_2, LANGS_CE, 0},
 {UB_ST_ENC_CP1252, st_cp1252, LANGS_W, 1}, {UB_ST_ENC_CP1251, st_cp1251, LANGS_CYR, 0},
 {UB_ST_ENC_ISO8859_15, st_iso8859_15, LANGS_W, 1}, {UB_ST_ENC_CP1254, st_cp1254, LANGS_TR, 0},
 {UB_ST_ENC_ISO8859_9, st_iso8859_9, LANGS_TR, 0}, {UB_ST_ENC_CP1257, st_cp1257, LANGS_BALTIC, 0},
 {UB_ST_ENC_ISO8859_13, st_iso8859_13, LANGS_BALTIC, 0}, {UB_ST_ENC_KOI8R, st_koi8_r, LANGS_KOI8, 0},
 {UB_ST_ENC_ISO8859_5, st_iso8859_5, LANGS_CYR, 0}, {UB_ST_ENC_CP1253, st_cp1253, LANGS_EL, 0},
 {UB_ST_ENC_ISO8859_7, st_iso8859_7, LANGS_EL, 0}, {UB_ST_ENC_CP1255, st_cp1255, LANGS_HE, 0},
 {UB_ST_ENC_CP1256, st_cp1256, LANGS_AR, 0},
};
#define ST_PAGES (sizeof PAGES / sizeof PAGES[0])

static const uint16_t *page_table(uint32_t enc) {
 uint32_t k;
 for (k = 0; k < ST_PAGES; k++) if (PAGES[k].enc == enc) return PAGES[k].tab;
 return 0;
}
int st_enc_is_8bit(uint32_t enc) { return page_table(enc) != 0; }

/* The script of a letter (-1: not a letter) and its lowercase form; *upper: 1 capital,
 * 0 lowercase, -1 caseless. */
static int letter_of(uint32_t c, uint32_t *lower, int *upper) {
 *lower = c; *upper = -1;
 if ((c >= 0xC0 && c <= 0xFF && c != 0xD7 && c != 0xF7) || (c >= 0x100 && c <= 0x17F) || c == 0x218 || c == 0x219 || c == 0x21A || c == 0x21B) {
  if (c >= 0xC0 && c <= 0xDE) { *upper = 1; *lower = c + 0x20; }
  else if (c >= 0xDF && c <= 0xFF) *upper = 0;
  else if (c == 0x130) { *upper = 1; *lower = 'i'; }
  else if (c == 0x131 || c == 0x138 || c == 0x149 || c == 0x17F) *upper = 0;
  else if (c == 0x178) { *upper = 1; *lower = 0xFF; }
  else if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) { *upper = (int)(c & 1); if (*upper) *lower = c + 1; }
  else { *upper = !(c & 1); *lower = c | 1u; }
  return SC_LATIN;
 }
 if (c == 0xAA || c == 0xBA || c == 0xB5) { *upper = 0; return SC_LATIN; }
 if (c >= 0x386 && c <= 0x3CE && c != 0x387) {
  if (c >= 0x391 && c <= 0x3AB) { *upper = 1; *lower = c + 0x20; }
  else if (c == 0x386) { *upper = 1; *lower = 0x3AC; }
  else if (c >= 0x388 && c <= 0x38A) { *upper = 1; *lower = c + 0x25; }
  else if (c == 0x38C) { *upper = 1; *lower = 0x3CC; }
  else if (c == 0x38E || c == 0x38F) { *upper = 1; *lower = c + 0x3F; }
  else *upper = 0;
  return SC_GREEK;
 }
 if (c >= 0x400 && c <= 0x45F) {
  if (c < 0x410) { *upper = 1; *lower = c + 0x50; }
  else if (c < 0x430) { *upper = 1; *lower = c + 0x20; }
  else *upper = 0;
  return SC_CYRILLIC;
 }
 if (c == 0x490 || c == 0x491) { *upper = c == 0x490; *lower = 0x491; return SC_CYRILLIC; }
 if (c >= 0x5D0 && c <= 0x5EA) return SC_HEBREW;
 if ((c >= 0x621 && c <= 0x64A) || (c >= 0x671 && c <= 0x6D3)) return SC_ARABIC;
 return -1;
}
static int punct_common(uint32_t c) {   /* typographic marks frequent in subtitles */
 return c == 0x201E || c == 0x201D || c == 0x201C || c == 0x2013 || c == 0x2014 || c == 0x2026 || c == 0x2019 || c == 0x2018 ||
        c == 0xAB || c == 0xBB || c == 0xA0 || c == 0x60C || c == 0x61B || c == 0x61F || c == 0x5BE || c == 0x5F3 || c == 0x5F4 ||
        c == 0x384 || c == 0x2022 || c == 0x2039 || c == 0x203A || c == 0x201A || c == 0x20AC;
}
static int marks(uint32_t c) {   /* Hebrew points, Arabic harakat: neither letters nor symbols */
 return (c >= 0x5B0 && c <= 0x5C7) || (c >= 0x64B && c <= 0x652) || c == 0x200E || c == 0x200F;
}
static int ascii_alpha(uint8_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int ascii_upper(uint8_t c) { return c >= 'A' && c <= 'Z'; }
static int ascii_lower(uint8_t c) { return c >= 'a' && c <= 'z'; }
static int in_set(const uint16_t *set, uint32_t c) { for (; *set; set++) if (*set == c) return 1; return 0; }
static const uint16_t CYR_VOWELS[] = {0x430,0x435,0x451,0x438,0x43E,0x443,0x44B,0x44D,0x44E,0x44F,0x456,0x457,0x454,0};

/* A page's score: its best language. The 128 upper bytes are classified once per page
 * (what each is, its case, which languages have it, which find it rare); then one pass
 * over the bytes, where what does not depend on the language (undefined bytes,
 * punctuation, case, neighbours, the script's own rules) is worked out once per byte and
 * each language adds its letters (all of a page's languages write one script). */
#define ST_PAGE_LANGS 16
enum { BK_LETTER, BK_UNDEF, BK_PUNCT, BK_CURRENCY, BK_MARK, BK_INVERTED, BK_SYMBOL, BK_OTHER_SCRIPT };
struct st_bclass { uint16_t lo, in, rare; int8_t kind, up, vowel; };
static void classify(const struct st_page *pg, uint32_t nl, struct st_bclass *b) {
 const int script = pg->langs[0].script;
 uint32_t x, k;
 for (x = 0; x < 128; x++) {
  uint32_t c = pg->tab[x], lo;
  int up, sc;
  memset(&b[x], 0, sizeof b[x]);
  b[x].up = -1;
  if (c == 0xFFFD || (c >= 0x80 && c <= 0x9F)) { b[x].kind = BK_UNDEF; continue; }
  if (punct_common(c)) { b[x].kind = BK_PUNCT; continue; }
  if (c == 0xA4) { b[x].kind = BK_CURRENCY; continue; }                       /* the generic currency sign: where a page has its euro */
  if (marks(c)) { b[x].kind = BK_MARK; continue; }
  if (pg->western && (c == 0xA1 || c == 0xBF)) { b[x].kind = BK_INVERTED; continue; }
  sc = letter_of(c, &lo, &up);
  if (sc < 0) { b[x].kind = BK_SYMBOL; continue; }
  b[x].lo = (uint16_t)lo; b[x].up = (int8_t)up;
  if (sc != script) { b[x].kind = BK_OTHER_SCRIPT; continue; }
  b[x].kind = BK_LETTER;
  b[x].vowel = (int8_t)(sc == SC_CYRILLIC && in_set(CYR_VOWELS, lo));
  for (k = 0; k < nl; k++) {
   if (in_set(pg->langs[k].letters, lo)) b[x].in |= (uint16_t)(1u << k);
   if (in_set(pg->langs[k].rare, lo)) b[x].rare |= (uint16_t)(1u << k);
  }
 }
}
/* the script-letter case of the character at i: 1 capital, 0 lowercase, -1 caseless or not
 * a letter of the page's script (ASCII letters are Latin: they count for Latin pages) */
static int case_at(const uint8_t *in, uint32_t n, uint32_t i, const struct st_bclass *b, int latin) {
 if (i >= n) return -2;
 if (in[i] < 0x80) return ascii_alpha(in[i]) ? (latin ? ascii_upper(in[i]) : -1) : -2;
 return b[in[i] - 0x80].kind == BK_LETTER ? b[in[i] - 0x80].up : -2;
}
static int32_t score_page(const uint8_t *in, uint32_t n, const struct st_page *pg) {
 struct st_bclass b[128];
 int32_t s[ST_PAGE_LANGS], common = 0, best;
 uint32_t i, k, nl;
 const int script = pg->langs[0].script, latin = script == SC_LATIN;
 for (nl = 0; pg->langs[nl].name && nl < ST_PAGE_LANGS; nl++) s[nl] = 0;
 classify(pg, nl, b);
 for (i = 0; i < n; i++) {
  const struct st_bclass *c;
  int out = 3, pc, nc;   /* out: a letter of the language scores this; 3 = the plain case (rare: 1) */
  if (in[i] < 0x80) continue;
  c = &b[in[i] - 0x80];
  switch (c->kind) {
  case BK_UNDEF: common -= 6; continue;
  case BK_PUNCT: common += 1; continue;
  case BK_CURRENCY: common -= 3; continue;
  case BK_MARK: continue;
  case BK_INVERTED: if (i + 1 < n && (ascii_alpha(in[i + 1]) || in[i + 1] >= 0xC0)) common += 2; else common -= 1; continue;
  case BK_SYMBOL: common -= 1; continue;
  case BK_OTHER_SCRIPT: common -= 2; continue;
  default: break;
  }
  pc = i ? case_at(in, n, i - 1, b, latin) : -2;   /* -2: no letter there */
  nc = case_at(in, n, i + 1, b, latin);
  if (latin && (c->lo == 0x165) && pc == -2 && nc == -2) { common -= 1; continue; }   /* t-caron alone: a guillemet in the wrong page */
  if (script == SC_CYRILLIC) {
   if (i && in[i - 1] >= 0x80 && b[in[i - 1] - 0x80].kind == BK_LETTER) {
    /* short i follows a vowel, the hard and soft signs follow a consonant */
    if (c->lo == 0x439 && !b[in[i - 1] - 0x80].vowel) out = -3;
    else if ((c->lo == 0x44A || c->lo == 0x44C) && b[in[i - 1] - 0x80].vowel) out = -3;
   } else if (c->lo == 0x44A || c->lo == 0x44C || c->lo == 0x44B) out = -3;      /* no word starts with them */
  }
  if (out == 3) {
   if (!latin && ((i && ascii_alpha(in[i - 1])) || (i + 1 < n && ascii_alpha(in[i + 1])))) out = -3;
   else if (pg->western && i && i + 1 < n && in[i - 1] >= 0x80 && in[i + 1] >= 0x80 && pc != -2 && nc != -2) out = -3;
   else if (c->up == 1 && pc == 0) out = -4;                                     /* a capital right after a lowercase letter */
   else if (latin && i + 1 < n && ascii_upper(in[i + 1]) && (c->up == 0 || (i + 2 < n && ascii_lower(in[i + 2])))) out = -4;
   else if (c->up == 1 && pc == 1) out = 1;                                      /* inside an all-capital word */
  }
  for (k = 0; k < nl; k++)
   s[k] += !(c->in >> k & 1u) ? -2 : out == 3 && (c->rare >> k & 1u) ? 1 : out;
 }
 for (best = s[0], k = 1; k < nl; k++) if (s[k] > best) best = s[k];
 return best + common;
}
/* The best code page for in[] (UB_ST_ENC_*) and its confidence 0..100. */
static uint32_t detect8(const uint8_t *in, uint32_t n, uint32_t *confidence) {
 int32_t sc[ST_PAGES], best_s, second_s = INT32_MIN;
 uint32_t k, x, best = 0;
 uint8_t seen[128];
 if (n > ST_DETECT_BYTES) {          /* plenty of evidence, bounded time: from the line of the first byte >= 0x80 */
  uint32_t i = 0;
  while (i < n && in[i] < 0x80) i++;
  if (i == n) i = 0;
  while (i > 0 && in[i - 1] != '\n') i--;
  in += i; n -= i;
  if (n > ST_DETECT_BYTES) n = ST_DETECT_BYTES;
 }
 for (k = 0; k < ST_PAGES; k++) {
  sc[k] = score_page(in, n, &PAGES[k]);
  if (sc[k] > sc[best]) best = k;
 }
 best_s = sc[best];
 /* the confidence is the margin over the best page that reads these bytes differently
  * (CP1252 and ISO-8859-15 agree on most French: no doubt between them) */
 memset(seen, 0, sizeof seen);
 for (x = 0; x < n; x++) if (in[x] >= 0x80) seen[in[x] - 0x80] = 1;
 for (k = 0; k < ST_PAGES; k++) {
  int differs = 0;
  if (k == best) continue;
  for (x = 0; x < 128 && !differs; x++) differs = seen[x] && PAGES[k].tab[x] != PAGES[best].tab[x];
  if (differs && sc[k] > second_s) second_s = sc[k];
 }
 {
  int64_t margin = (int64_t)best_s - second_s, scale = best_s > 0 ? best_s : 1;
  int64_t c = best_s <= 0 ? 0 : second_s == INT32_MIN ? 100 : margin * 100 / scale;   /* no page reads it well: no confidence */
  *confidence = c < 0 ? 0 : c > 100 ? 100 : (uint32_t)c;
 }
 return PAGES[best].enc;
}

/* ------------------------------------------------- the encoding chooser (ABI 1.5)
 * The distinct readings of a file, best first, one line of it in each,
 * and whether to ask the viewer. */

/* GB2312 by the strong test: at least 4 runs of bytes >= 0x80, 90 % of them of even length
 * (a Chinese line is whole pairs; a Cyrillic, Greek or Hebrew word between spaces is as
 * often odd), 80 % of the high bytes in pairs of common Chinese (punctuation rows A1-A3,
 * level-1 hanzi B0-D7) and 8 pairs at least. 0 false hits on the test corpus, KOI8-R too. */
int st_gb2312_strong(const uint8_t *in, uint32_t n) {
 uint32_t i, hi = 0, ok = 0, runs = 0, even = 0, run = 0, pairs = 0;
 for (i = 0; i <= n; i++) {
  if (i < n && in[i] >= 0x80) { run++; continue; }
  if (run) { runs++; even += !(run & 1); run = 0; }
 }
 if (runs < 4 || even * 10 < runs * 9) return 0;
 i = 0;
 while (i < n) {
  if (in[i] < 0x80) { i++; continue; }
  if (in[i] >= 0xA1 && in[i] <= 0xF7 && i + 1 < n && in[i + 1] >= 0xA1 && in[i + 1] <= 0xFE) {
   if (in[i] <= 0xA3 || (in[i] >= 0xB0 && in[i] <= 0xD7)) ok += 2;
   hi += 2; pairs++; i += 2;
  } else { hi++; i++; }
 }
 return hi && pairs >= 8 && ok * 100 >= hi * 80;
}
/* the detection window: from the line of the first byte >= 0x80, ST_DETECT_BYTES at most */
static void detect_window(const uint8_t *in, uint32_t n, uint32_t *w0, uint32_t *wn) {
 uint32_t i = 0;
 *w0 = 0; *wn = n;
 if (n <= ST_DETECT_BYTES) return;
 while (i < n && in[i] < 0x80) i++;
 if (i == n) i = 0;
 while (i > 0 && in[i - 1] != '\n') i--;
 *w0 = i; *wn = n - i > ST_DETECT_BYTES ? ST_DETECT_BYTES : n - i;
}

#define CH_LINE_CHARS 44u
#define CH_CPS 512u
struct ch_scratch { uint8_t u[4096]; uint32_t c[UB_ST_CHOICE_CANDS][CH_CPS], cc[CH_CPS]; };
/* code points of in[0..n) read as enc (1300 bytes at most); a C1 control or an undefined
 * byte as a box, so the difference stays visible */
static uint32_t ch_cps(struct ch_scratch *x, const uint8_t *in, uint32_t n, uint32_t enc, uint32_t *out) {
 uint32_t rep, m, pos = 0, k = 0, c;
 if (n > 1300) n = 1300;
 m = st_decode(in, n, enc, x->u, &rep);
 while (k < CH_CPS && (c = st_utf8_next(x->u, m, &pos)) != 0) out[k++] = (c >= 0x80 && c < 0xA0) || c == 0xFFFD ? 0x25A1 : c;
 return k;
}
static int ch_noglyph(uint32_t c) {   /* letters the menus' font lacks: Hebrew, Arabic, CJK */
 return (c >= 0x590 && c <= 0x6FF) || (c >= 0x3000 && c <= 0x9FFF) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFFEF);
}
static int ch_timing(const uint8_t *p, uint32_t n) {
 uint32_t i;
 for (i = 0; i + 3 <= n; i++) if (p[i] == '-' && p[i + 1] == '-' && p[i + 2] == '>') return 1;
 return 0;
}
/* the line of in[w0..w0+wn) that tells every pair of e[0..k) apart best (12..44 characters
 * preferred): 1 found (*bs, *bl bytes, *bln its line, 1-based) */
static int ch_pick(struct ch_scratch *x, const uint8_t *in, const uint32_t *e, uint32_t k, uint32_t w0, uint32_t wn,
                   uint32_t *bs, uint32_t *bl, uint32_t *bln) {
 uint32_t ln = 1, s = w0, j, m[UB_ST_CHOICE_CANDS];
 int32_t best_v = INT32_MIN;
 while (s < w0 + wn) {
  uint32_t e2 = s, len, digits = 1;
  while (e2 < w0 + wn && in[e2] != '\n' && e2 - s < 400) e2++;
  if (e2 - s >= 400) { uint32_t b = e2; while (b > s + 200 && in[b] != ' ') b--; if (in[b] == ' ') e2 = b; }
  len = e2 - s; if (len && in[s + len - 1] == '\r') len--;
  for (j = 0; j < len; j++) if (in[s + j] < '0' || in[s + j] > '9') digits = 0;
  if (len && !digits && !ch_timing(in + s, len)) {
   uint32_t a, b, mind = UINT32_MAX;
   for (j = 0; j < k; j++) m[j] = ch_cps(x, in + s, len, e[j], x->c[j]);
   for (a = 0; a < k; a++) for (b = a + 1; b < k; b++) {
    uint32_t d = m[a] > m[b] ? m[a] - m[b] : m[b] - m[a], q;
    for (q = 0; q < m[a] && q < m[b]; q++) d += x->c[a][q] != x->c[b][q];
    if (d < mind) mind = d;
   }
   if (mind && mind != UINT32_MAX) {
    uint32_t chars = m[0];
    int32_t v = (int32_t)(mind > 6 ? 6 : mind) * 10 -
                (chars < 12 ? (int32_t)(12 - chars) * 3 : chars > CH_LINE_CHARS ? (int32_t)((chars - CH_LINE_CHARS) / 4 > 15 ? 15 : (chars - CH_LINE_CHARS) / 4) : 0);
    if (v > best_v) { best_v = v; *bln = ln; *bs = s; *bl = len; }
   }
  }
  if (e2 < w0 + wn && in[e2] == '\n') ln++;
  s = e2 + 1;
 }
 return best_v != INT32_MIN;
}
/* a text line of in[w0..w0+wn) for a preview when no line tells the readings apart: the
 * first with a byte >= 0x80, else the first (index and timing lines skipped); 1 found */
static int ch_any_line(const uint8_t *in, uint32_t w0, uint32_t wn, uint32_t *bs, uint32_t *bl, uint32_t *bln) {
 uint32_t ln = 1, s = w0, found = 0, j;
 while (s < w0 + wn) {
  uint32_t e2 = s, len, digits = 1, high = 0;
  while (e2 < w0 + wn && in[e2] != '\n' && e2 - s < 400) e2++;
  len = e2 - s; if (len && in[s + len - 1] == '\r') len--;
  for (j = 0; j < len; j++) { if (in[s + j] < '0' || in[s + j] > '9') digits = 0; high |= in[s + j] >= 0x80; }
  if (len && !digits && !ch_timing(in + s, len) && (high || !found)) {
   *bs = s; *bl = len; *bln = ln; found = 1;
   if (high) return 1;
  }
  if (e2 < w0 + wn && in[e2] == '\n') ln++;
  s = e2 + 1;
 }
 return (int)found;
}
static uint32_t ch_first_diff(struct ch_scratch *x, const uint8_t *in, const uint32_t *e, uint32_t k, uint32_t bs, uint32_t bl) {
 uint32_t m[UB_ST_CHOICE_CANDS], j, q;
 for (j = 0; j < k; j++) m[j] = ch_cps(x, in + bs, bl, e[j], x->c[j]);
 for (q = 0; q < m[0]; q++) for (j = 1; j < k; j++) if (q >= m[j] || x->c[j][q] != x->c[0][q]) return q;
 return 0;
}
/* the line read as enc into o (UTF-8, NUL-terminated), about 44 characters around `first`,
 * "…" where cut, tags dropped */
static void ch_render(struct ch_scratch *x, const uint8_t *in, uint32_t enc, uint32_t bs, uint32_t bl, uint32_t first, char *o, uint32_t *flags) {
 uint32_t m = ch_cps(x, in + bs, bl, enc, x->cc), q = 0, t, from, to;
 from = m > CH_LINE_CHARS && first > 12 ? first - 12 : 0;
 to = from + CH_LINE_CHARS < m ? from + CH_LINE_CHARS : m;
 if (from) q += put_utf8((uint8_t *)o + q, 0x2026);
 for (t = from; t < to && q + 8 < UB_ST_CHOICE_SAMPLE; t++) {
  if (x->cc[t] == '<') { while (t < to && x->cc[t] != '>') t++; continue; }
  if (flags && ch_noglyph(x->cc[t])) *flags |= UB_ST_CHOICE_NO_GLYPHS;
  q += put_utf8((uint8_t *)o + q, x->cc[t]);
 }
 if (to < m && q + 4 < UB_ST_CHOICE_SAMPLE) q += put_utf8((uint8_t *)o + q, 0x2026);
 o[q] = 0;
}
int st_enc_choice(struct st_heap *h, const uint8_t *in, uint32_t n, int32_t charcode, struct ub_st_enc_choice *r) {
 struct ch_scratch *x;
 int32_t sc[ST_PAGES], best_s;
 uint32_t order[ST_PAGES], cand[UB_ST_CHOICE_CANDS], nc = 0, i, k, q, w0, wn, conf = 0, bom = 0, det;
 uint8_t seen[128];
 uint32_t size = r->size;
 memset(r, 0, sizeof *r); r->size = size;
 det = st_detect(in, n, charcode, &conf, &bom);
 r->detected = det; r->confidence = conf;
 if (!st_enc_is_8bit(det) && det != UB_ST_ENC_GB2312) {   /* Unicode (or not supported): nothing to choose */
  r->flags = UB_ST_CHOICE_UNICODE;   /* no readings listed */
  return 0;
 }
 if (!(x = st_alloc(h, sizeof *x))) return UB_ST_ENOMEM;
 detect_window(in, n, &w0, &wn);
 for (k = 0; k < ST_PAGES; k++) { sc[k] = score_page(in + w0, wn, &PAGES[k]); order[k] = k; }
 for (i = 0; i < ST_PAGES; i++) for (k = i + 1; k < ST_PAGES; k++) if (sc[order[k]] > sc[order[i]]) { q = order[i]; order[i] = order[k]; order[k] = q; }
 best_s = sc[order[0]];
 memset(seen, 0, sizeof seen);
 for (q = 0; q < wn; q++) if (in[w0 + q] >= 0x80) seen[in[w0 + q] - 0x80] = 1;
 /* distinct readings, best first: a page that reads every byte of the window as a listed one
  * does is the same reading (the viewer sees the same text) */
 for (i = 0; i < ST_PAGES && nc < UB_ST_CHOICE_CANDS; i++) {
  uint32_t p = order[i], same = 0, j;
  for (j = 0; j < nc && !same; j++) {
   int differs = 0;
   for (q = 0; q < 128 && !differs; q++) differs = seen[q] && PAGES[p].tab[q] != PAGES[cand[j]].tab[q];
   same = !differs;
  }
  if (!same) cand[nc++] = p;
 }
 for (i = 0; i < nc; i++) {
  r->cand[i].enc = PAGES[cand[i]].enc;
  r->cand[i].score = best_s > 0 && sc[cand[i]] > 0 ? (uint32_t)((int64_t)sc[cand[i]] * 100 / best_s) : 0;
 }
 r->count = nc;
 /* the question: the first readings nearly as likely (score above 0, half the best at least) */
 for (r->asked = 1; r->asked < nc && r->asked < UB_ST_CHOICE_ASKED; r->asked++) {
  int32_t s2 = sc[cand[r->asked]];
  if (s2 <= 0 || (int64_t)s2 * 2 < best_s) break;
 }
 if (r->asked < 2) r->asked = 0;
 /* GB2312 (charcode 1, or the strong test): Auto's reading, first; never asked */
 if (det == UB_ST_ENC_GB2312) {
  if (r->count == UB_ST_CHOICE_CANDS) r->count--;
  memmove(&r->cand[1], &r->cand[0], r->count * sizeof r->cand[0]);
  r->cand[0].enc = UB_ST_ENC_GB2312; r->cand[0].score = 100; r->count++;
  r->asked = r->asked ? (r->asked < UB_ST_CHOICE_ASKED ? r->asked + 1 : UB_ST_CHOICE_ASKED) : 2;
 }
 {
  uint32_t nq = r->asked ? r->asked : r->count < UB_ST_CHOICE_ASKED ? r->count : UB_ST_CHOICE_ASKED;
  uint32_t e[UB_ST_CHOICE_CANDS], j, bs = 0, bl = 0, bln = 0, found = 0;
  for (j = 0; j < r->count; j++) e[j] = r->cand[j].enc;
  if (nq >= 2) found = ch_pick(x, in, e, nq, w0, wn, &bs, &bl, &bln);
  /* three no line tells apart: the first two, else the first and the third (it moves up) */
  if (!found && nq == 3) {
   nq = 2;
   found = ch_pick(x, in, e, 2, w0, wn, &bs, &bl, &bln);
   if (!found) {
    uint32_t two[2];
    two[0] = e[0]; two[1] = e[2];
    if ((found = ch_pick(x, in, two, 2, w0, wn, &bs, &bl, &bln)) != 0) {
     struct ub_st_enc_cand t = r->cand[1]; r->cand[1] = r->cand[2]; r->cand[2] = t;
     e[1] = r->cand[1].enc; e[2] = r->cand[2].enc;
    }
   }
   if (r->asked) r->asked = 2;
  }
  if (!found) {
   /* no line shows the question's difference (or one reading only): not asked, but every
    * reading still gets a preview, so the Advanced list has them all */
   if (r->count >= 2) r->flags |= UB_ST_CHOICE_NO_LINE;
   if (ch_any_line(in, w0, wn, &bs, &bl, &bln))
    for (j = 0; j < r->count; j++) ch_render(x, in, e[j], bs, bl, 0, r->cand[j].sample, 0);
  } else {
   uint32_t first = ch_first_diff(x, in, e, nq, bs, bl);
   r->sample_line = bln;
   for (j = 0; j < nq; j++) ch_render(x, in, e[j], bs, bl, first, r->cand[j].sample, &r->flags);
   for (j = nq; j < r->count; j++) {   /* past the question: the line where it differs most from Auto's */
    uint32_t two[2], s2, l2, n2;
    two[0] = e[0]; two[1] = e[j];
    if (!ch_pick(x, in, two, 2, w0, wn, &s2, &l2, &n2)) { s2 = bs; l2 = bl; }
    ch_render(x, in, e[j], s2, l2, ch_first_diff(x, in, two, 2, s2, l2), r->cand[j].sample, 0);
   }
  }
 }
 /* ask: unsure, not Unicode, not GB2312 (by charcode or the strong test), 2 readings or more
  * in the question and a line that shows them (the caller adds: no stored answer) */
 if (conf < UB_ST_CHOICE_ASK_BELOW && det != UB_ST_ENC_GB2312 && r->asked >= 2 && !(r->flags & UB_ST_CHOICE_NO_LINE)) r->flags |= UB_ST_CHOICE_ASK;
 st_free(h, x);
 return 0;
}

uint32_t st_detect(const uint8_t *in, uint32_t n, int32_t charcode, uint32_t *confidence, uint32_t *bom) {
 struct ub_st_units u;
 *bom = 0; *confidence = 100;
 /* the code units: BOMs (UTF-32 first: FF FE 00 00 would otherwise read as a UTF-16LE BOM; no
  * BOM-less UTF-32 test, such a file reads as UTF-16 or bytes), then BOM-less UTF-16 by its
  * NUL halves; the rule the format recogniser reads a file by (ub_subtext_sniff.h) */
 ub_st_units_of(in, n, &u);
 *bom = u.skip;
 if (u.size == 4) return u.big ? UB_ST_ENC_UTF32BE : UB_ST_ENC_UTF32LE;
 if (u.size == 2) return u.big ? UB_ST_ENC_UTF16BE : UB_ST_ENC_UTF16LE;
 if (u.skip) return UB_ST_ENC_UTF8;                 /* its BOM */
 if (is_utf8(in, n)) return UB_ST_ENC_UTF8;
 if (charcode == 1) return UB_ST_ENC_GB2312;
 {   /* GB2312 by the strong test: read so, no question */
  uint32_t w0, wn;
  detect_window(in, n, &w0, &wn);
  if (st_gb2312_strong(in + w0, wn)) return UB_ST_ENC_GB2312;
 }
 return detect8(in, n, confidence);
}

uint32_t st_decode_bound(uint32_t n) { return n > 0x50000000u ? 0 : n * 3 + 4; }

void st_decoder_init(struct st_decoder *d, const uint8_t *in, uint32_t n, uint32_t enc) {
 d->in = in; d->n = n; d->pos = 0; d->enc = enc; d->tab = page_table(enc); d->replaced = 0;
}
/* One code point of the input in its encoding; invalid input is U+FFFD (counted), and every
 * call advances, so a loop while pos < n ends. */
uint32_t st_decoder_next(struct st_decoder *d) {
 const uint8_t *in = d->in;
 uint32_t n = d->n, i = d->pos, cp, k;
 if (d->enc == UB_ST_ENC_UTF8) {
  k = utf8_seq(in + i, n - i, &cp);
  if (!k) { cp = 0xFFFD; k = 1; d->replaced++; }
  i += k;
 } else if (d->enc == UB_ST_ENC_UTF16LE || d->enc == UB_ST_ENC_UTF16BE) {
  uint32_t u, v, le = d->enc == UB_ST_ENC_UTF16LE;
  if (n - i < 2) { cp = 0xFFFD; i = n; d->replaced++; }
  else {
   u = le ? (uint32_t)in[i] | (uint32_t)in[i + 1] << 8 : (uint32_t)in[i] << 8 | in[i + 1];
   i += 2;
   if (u >= 0xD800 && u <= 0xDBFF && n - i >= 2) {
    v = le ? (uint32_t)in[i] | (uint32_t)in[i + 1] << 8 : (uint32_t)in[i] << 8 | in[i + 1];
    if (v >= 0xDC00 && v <= 0xDFFF) { cp = 0x10000 + ((u - 0xD800) << 10) + (v - 0xDC00); i += 2; }
    else { cp = 0xFFFD; d->replaced++; }
   } else if (u >= 0xD800 && u <= 0xDFFF) { cp = 0xFFFD; d->replaced++; }
   else cp = u;
  }
 } else if (d->enc == UB_ST_ENC_UTF32LE || d->enc == UB_ST_ENC_UTF32BE) {
  if (n - i < 4) { cp = 0xFFFD; i = n; d->replaced++; }    /* a cut unit at the end */
  else {
   cp = d->enc == UB_ST_ENC_UTF32LE ? (uint32_t)in[i] | (uint32_t)in[i + 1] << 8 | (uint32_t)in[i + 2] << 16 | (uint32_t)in[i + 3] << 24
                                    : (uint32_t)in[i] << 24 | (uint32_t)in[i + 1] << 16 | (uint32_t)in[i + 2] << 8 | in[i + 3];
   i += 4;
   if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { cp = 0xFFFD; d->replaced++; }
  }
 } else if (d->enc == UB_ST_ENC_GB2312) {
  uint32_t b = in[i];
  if (b < 0x80) { cp = b; i++; }
  else if (b >= 0xA1 && b <= 0xFE && n - i >= 2 && in[i + 1] >= 0xA1 && in[i + 1] <= 0xFE) {
   cp = st_gb2312[(b - 0xA1) * 94 + (in[i + 1] - 0xA1)];
   if (!cp) { cp = 0xFFFD; d->replaced++; }
   i += 2;
  } else { cp = 0xFFFD; d->replaced++; i++; }
 } else if (d->tab) {
  uint32_t b = in[i++];
  cp = b < 0x80 ? b : d->tab[b - 0x80];
  if (cp == 0xFFFD) d->replaced++;
 } else { cp = 0xFFFD; d->replaced++; i++; }
 d->pos = i;
 return cp;
}
uint32_t st_utf8_put(uint8_t *o, uint32_t cp) { return put_utf8(o, cp); }

uint32_t st_decode(const uint8_t *in, uint32_t n, uint32_t enc, uint8_t *out, uint32_t *replaced) {
 struct st_decoder d;
 uint32_t o = 0, cp;
 st_decoder_init(&d, in, n, enc);
 while (d.pos < d.n) {
  if (!(cp = st_decoder_next(&d))) continue;
  o += put_utf8(out + o, cp);
 }
 *replaced = d.replaced;
 return o;
}
