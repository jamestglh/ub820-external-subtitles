/* libubsubtext host tests: encodings, detection, SRT parsing, cue queries, tags,
 * heap accounting, mutation fuzz. Built by run_tests.py with -fsanitize=alignment,
 * and again with ASan/UBSan, and for ARM under qemu-arm. */
#include "lib/subtext/src/st_internal.h"
#include "lib/subtext/include/ub_subtext_sniff.h"
#include "srt_cases.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef ST_FUZZ_ITERS
#define ST_FUZZ_ITERS 20000
#endif
static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static const struct st_parse_limits LIM = {200000, 4096, 16, 8192};

static char *decode(const void *in, uint32_t n, uint32_t enc) {
 uint32_t rep;
 char *out = malloc(st_decode_bound(n) + 1);
 uint32_t k = st_decode(in, n, enc, (uint8_t *)out, &rep);
 out[k] = 0;
 return out;
}

static void test_encodings(void) {
 static const uint8_t pl1250[] = {0xA5,0xB9,0xC6,0xE6,0xCA,0xEA,0xA3,0xB3,0xD1,0xF1,0xD3,0xF3,0x8C,0x9C,0x8F,0x9F,0xAF,0xBF};
 static const uint8_t pl8859[] = {0xA1,0xB1,0xC6,0xE6,0xCA,0xEA,0xA3,0xB3,0xD1,0xF1,0xD3,0xF3,0xA6,0xB6,0xAC,0xBC,0xAF,0xBF};
 const char *want = "ĄąĆćĘęŁłŃńÓóŚśŹźŻż";
 char *s;
 s = decode(pl1250, sizeof pl1250, UB_ST_ENC_CP1250); CHECK(!strcmp(s, want)); free(s);
 s = decode(pl8859, sizeof pl8859, UB_ST_ENC_ISO8859_2); CHECK(!strcmp(s, want)); free(s);
 { static const uint8_t gb[] = {0xD6,0xD0,0xCE,0xC4,'a'}; s = decode(gb, 5, UB_ST_ENC_GB2312); CHECK(!strcmp(s, "中文a")); free(s); }
 { static const uint8_t u16[] = {'Z',0,0x7C,0x01,0x3D,0xD8,0x00,0xDE}; s = decode(u16, 8, UB_ST_ENC_UTF16LE); CHECK(!strcmp(s, "Zż\xF0\x9F\x98\x80")); free(s); }
 { static const uint8_t bad[] = {'a',0xC0,0x80,'b',0xED,0xA0,0x80}; uint32_t rep; uint8_t o[64]; uint32_t k = st_decode(bad, 7, UB_ST_ENC_UTF8, o, &rep);
   CHECK(rep == 5 && k == 2 + 5 * 3); }
 { static const uint8_t lone[] = {0x00,0xD8,'x',0}; uint32_t rep; uint8_t o[32]; st_decode(lone, 4, UB_ST_ENC_UTF16LE, o, &rep); CHECK(rep == 1); }
}

static uint32_t det(const char *s, uint32_t n, int32_t code) { uint32_t c, b; return st_detect((const uint8_t *)s, n, code, &c, &b); }

static void test_detect(void) {
 /* "Zażółć gęślą jaźń „cytat” — koniec" */
 static const char pl1250[] = "Za\xBF\xF3\xB3\xE6 g\xEA\x9C" "l\xB9 ja\x9F\xF1 \x84" "cytat\x94 \x96 koniec\nKto\x9C tam by\xB3.\n";
 static const char pl8859[] = "Za\xBF\xF3\xB3\xE6 g\xEA\xB6l\xB1 ja\xBC\xF1 cytat, koniec\nKto\xB6 tam by\xB3.\n";
 static const char ru1251[] = "\xCF\xF0\xE8\xE2\xE5\xF2, \xEA\xE0\xEA \xE4\xE5\xEB\xE0?\n";
 static const char fr1252[] = "Tr\xE8s bien, \xE7" "a va, ch\xE8re amie. O\xF9 est le caf\xE9?\n";
 uint32_t c, b;
 CHECK(det(pl1250, sizeof pl1250 - 1, 0) == UB_ST_ENC_CP1250);
 CHECK(det(pl8859, sizeof pl8859 - 1, 0) == UB_ST_ENC_ISO8859_2);
 CHECK(det(ru1251, sizeof ru1251 - 1, 0) == UB_ST_ENC_CP1251);
 CHECK(det(fr1252, sizeof fr1252 - 1, 0) == UB_ST_ENC_CP1252);
 CHECK(det("plain ascii only\n", 17, 0) == UB_ST_ENC_UTF8);
 CHECK(det("plain ascii only\n", 17, 1) == UB_ST_ENC_UTF8);           /* valid UTF-8 wins over charcode */
 CHECK(det("Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87", 10, 0) == UB_ST_ENC_UTF8);
 CHECK(det("\xD6\xD0\xCE\xC4", 4, 1) == UB_ST_ENC_GB2312);           /* charcode 1 forces GB2312 */
 CHECK(st_detect((const uint8_t *)"\xEF\xBB\xBF" "1", 4, 0, &c, &b) == UB_ST_ENC_UTF8 && b == 3);
 CHECK(st_detect((const uint8_t *)"\xFF\xFE" "1\0", 4, 0, &c, &b) == UB_ST_ENC_UTF16LE && b == 2);
 CHECK(st_detect((const uint8_t *)"\xFE\xFF\0" "1", 4, 0, &c, &b) == UB_ST_ENC_UTF16BE && b == 2);
 CHECK(det("1\0\n\0" "0\0" "0\0:\0" "0\0" "0\0", 14, 0) == UB_ST_ENC_UTF16LE);
}

/* SRT in UTF-8, built and indexed: the library's two steps (st_subs_build, st_subs_index) */
static int st_srt_parse(struct st_heap *h, const uint8_t *utf8, uint32_t n, const struct st_parse_limits *lim, struct ub_st_subs *out) {
 int rc = st_subs_build(h, UB_ST_FORMAT_SRT, utf8, n, UB_ST_ENC_UTF8, lim, out);
 if (!rc && (rc = st_subs_index(out))) st_subs_release(out);
 return rc;
}
static int parse(const char *text, struct st_heap *h, struct ub_st_subs *s) {
 return st_srt_parse(h, (const uint8_t *)text, (uint32_t)strlen(text), &LIM, s);
}
static int64_t T(int h, int m, int s, int ms) { return (((int64_t)h * 3600 + m * 60 + s) * 1000 + ms) * 90; }
static int cue_is(const struct ub_st_subs *s, uint32_t i, int64_t a, int64_t b, const char *txt) {
 return i < s->n && s->cue[i].start90k == a && s->cue[i].end90k == b && s->cue[i].bytes == strlen(txt) &&
        !memcmp(s->text + s->cue[i].text, txt, s->cue[i].bytes);
}

static void test_srt(void) {
 struct st_heap h = {1u << 26, 0, 0};
 struct ub_st_subs s;
 /* ordinary, CRLF, missing number, '.' separator, no blank line before the next cue,
  * trailing coordinates, 1-digit ms, blank lines at the start */
 const char *f =
  "\r\n\r\n1\r\n00:00:01,000 --> 00:00:02,500\r\nPierwsza linia\r\nDruga linia  \r\n\r\n"
  "00:00:03.25 --> 00:00:04,000 X1:10 X2:20 Y1:1 Y2:2\nBez numeru\n"
  "3\n00:00:05,5 --> 00:00:06,000\nBez pustej linii\n"
  "4\n00:00:07,000 --> 00:00:08,000\n\n\n"            /* empty text: skipped */
  "5\n00:00:09,000 --> 00:00:08,000\nwstecz\n\n"      /* end < start: skipped */
  "nonsense line\n"
  "6\n1:02:03,004 --> 1:02:04,000\nGodzina\n";
 CHECK(parse(f, &h, &s) == 0);
 CHECK(s.n == 4);
 CHECK(cue_is(&s, 0, T(0,0,1,0), T(0,0,2,500), "Pierwsza linia\nDruga linia"));
 CHECK(cue_is(&s, 1, T(0,0,3,250), T(0,0,4,0), "Bez numeru"));
 CHECK(cue_is(&s, 2, T(0,0,5,500), T(0,0,6,0), "Bez pustej linii"));
 CHECK(cue_is(&s, 3, T(1,2,3,4), T(1,2,4,0), "Godzina"));
 CHECK(s.report.skipped == 1 && s.report.orphan == 1 && s.report.empty == 1 && !s.report.bad_timing);   /* end < start lost;
                                                    * "nonsense line" in no cue: orphan (R-ORPH-T); empty: nothing lost */
 st_subs_release(&s);
 CHECK(h.used == 0);

 /* out of order and nested: A [60,300] contains B [70,75]; C [80,90] */
 f = "1\n00:01:20,000 --> 00:01:30,000\nC\n\n2\n00:01:00,000 --> 00:05:00,000\nA\n\n3\n00:01:10,000 --> 00:01:15,000\nB\n\n";
 CHECK(parse(f, &h, &s) == 0 && s.n == 3);
 {
  uint32_t act[8], k; int64_t nx;
  CHECK(cue_is(&s, 0, T(0,1,0,0), T(0,5,0,0), "A"));
  k = st_subs_at(&s, T(0,1,12,0), act, 8, &nx); CHECK(k == 2 && act[0] == 0 && act[1] == 1 && nx == T(0,1,15,0));
  k = st_subs_at(&s, T(0,1,20,0), act, 8, &nx); CHECK(k == 2 && act[0] == 0 && act[1] == 2 && nx == T(0,1,30,0));
  k = st_subs_at(&s, T(0,1,40,0), act, 8, &nx); CHECK(k == 1 && act[0] == 0 && nx == T(0,5,0,0));
  k = st_subs_at(&s, T(0,0,30,0), act, 8, &nx); CHECK(k == 0 && nx == T(0,1,0,0));
  k = st_subs_at(&s, T(0,5,0,0), act, 8, &nx); CHECK(k == 0 && nx == INT64_MAX);
  k = st_subs_at(&s, T(0,1,12,0), act, 1, &nx); CHECK(k == 1 && act[0] == 0 && nx == T(0,1,15,0));   /* cap keeps the earliest (D8) */
 }
 st_subs_release(&s);

 /* limits: lines, cue bytes (cut at a UTF-8 boundary), cue count */
 {
  static const struct st_parse_limits small = {2, 7, 2, 8192};
  f = "1\n00:00:01,000 --> 00:00:02,000\nab\nc\nd\n\n2\n00:00:03,000 --> 00:00:04,000\nżżżż\n\n3\n00:00:05,000 --> 00:00:06,000\nx\n";
  CHECK(st_srt_parse(&h, (const uint8_t *)f, (uint32_t)strlen(f), &small, &s) == 0);
  CHECK(s.n == 2 && cue_is(&s, 0, T(0,0,1,0), T(0,0,2,0), "ab\nc") && cue_is(&s, 1, T(0,0,3,0), T(0,0,4,0), "żżż"));
  CHECK(s.report.limit_hits == 3);
  st_subs_release(&s);
 }
 /* heap cap: a clean failure at every allocation, nothing leaked; the exact sizes, each
  * block with its 16-byte header: while parsing, the two line buffers (2 x 64 + 8), the cue
  * (32) and the text (5); the buffers freed, max_end (8); never a decoded copy of the file */
 {
  static const struct st_parse_limits lim64 = {200000, 4096, 16, 64};
  const char *one = "1\n00:00:01,000 --> 00:00:02,000\nhello\n";
  uint32_t cap, fits = 0;
  for (cap = 0; cap <= 300; cap++) {
   struct st_heap tiny = {cap, 0, 0};
   int rc = st_srt_parse(&tiny, (const uint8_t *)one, (uint32_t)strlen(one), &lim64, &s);
   CHECK(rc == 0 || (rc == UB_ST_ENOMEM && tiny.used == 0));
   if (!rc) {
    if (!fits) { fits = cap; CHECK(tiny.used == 3 * ST_HEAP_HDR + 32 + 5 + 8); }
    st_subs_release(&s); CHECK(tiny.used == 0);
   }
  }
  CHECK(fits == 3 * ST_HEAP_HDR + 2 * 64 + 8 + 32 + 5);
 }
 CHECK(h.used == 0);
}

/* What a parse costs: the two line buffers, the cue array and the text, each exactly; the
 * sort (here of 1000 cues in reverse order) adds nothing, and the line buffers are freed
 * before max_end is made. */
/* D5: what a parse loses is counted. A timing line that does not parse loses its cue (its
 * text is not glued to the cue before); dialogue with an arrow is text. */
static void test_srt_losses(void) {
 struct st_heap h = {1u << 24, 0, 0};
 struct ub_st_subs s;
 const char *f = "1\n00:00:01,000 --> 00:00:02,000\nJeden\n10 minut -> potem\n\n"   /* digits and an arrow, no time */
                 "2\n00:00:03,000 -> 00:00:04,000\nzgubiony\nteż\n\n"           /* a broken arrow */
                 "3\n00:00:05,000 --> 00:00:06,000\nA --> B\n\n"                 /* an arrow in dialogue */
                 "4\n00:00:07,000 --> 00:00:08;000\nzgubiony\n\n";              /* glued garbage after the end time */
 CHECK(parse(f, &h, &s) == 0 && s.n == 2 && s.report.bad_timing == 2 && s.report.skipped == 2 && !s.report.empty);
 CHECK(cue_is(&s, 0, T(0,0,1,0), T(0,0,2,0), "Jeden\n10 minut -> potem") && cue_is(&s, 1, T(0,0,5,0), T(0,0,6,0), "A --> B"));
 st_subs_release(&s);
 /* a clock time and an arrow inside a cue's text is dialogue, not a broken
  * timing line; the near miss: the same shape after a blank line (no number) is a lost cue */
 f = "1\n00:00:01,000 --> 00:00:02,000\nPociag\n10:30 -> 11:30\nPeron 2\n\n"
     "00:00:03,000 -> 00:00:04,000\nzgubiony\n\n"
     "3\n00:00:05,000 --> 00:00:06,000\nTrzy\n";
 CHECK(parse(f, &h, &s) == 0 && s.n == 2 && s.report.bad_timing == 2 && s.report.skipped == 1);   /* the dialogue line counts too */
 CHECK(cue_is(&s, 0, T(0,0,1,0), T(0,0,2,0), "Pociag\n10:30 -> 11:30\nPeron 2") && cue_is(&s, 1, T(0,0,5,0), T(0,0,6,0), "Trzy"));
 st_subs_release(&s);
 CHECK(h.used == 0);
}
/* F8: the two passes must agree; a fill pass that ends with another cue count than the dry
 * pass counted fails closed (nothing kept, nothing leaked), whatever made them differ */
static void force_more(uint32_t *cues, struct ub_st_parse_report *seen) { (void)seen; (*cues)++; }
/* the same cue count, another report: the report half of the check fails closed too */
static void force_report(uint32_t *cues, struct ub_st_parse_report *seen) { (void)cues; seen->skipped++; }
static void test_passes_agree(void) {
 struct st_heap h = {1u << 24, 0, 0};
 struct ub_st_subs s;
 st_test_between_passes = force_more;
 CHECK(parse("1\n00:00:01,000 --> 00:00:02,000\nA\n", &h, &s) == UB_ST_EINVAL && !s.n && !s.cue && !s.text && h.used == 0);
 st_test_between_passes = force_report;
 CHECK(parse("1\n00:00:01,000 --> 00:00:02,000\nA\n", &h, &s) == UB_ST_EINVAL && !s.n && !s.cue && !s.text && h.used == 0);
 st_test_between_passes = 0;
 CHECK(parse("1\n00:00:01,000 --> 00:00:02,000\nA\n", &h, &s) == 0 && s.n == 1);
 st_subs_release(&s);
 CHECK(h.used == 0);
}
static void test_parse_memory(void) {
 static char f[1000 * 48];
 struct st_heap h = {1u << 24, 0, 0};
 struct ub_st_subs s;
 uint32_t k, at = 0;
 for (k = 0; k < 1000; k++) {
  uint32_t t = 999 - k;
  at += (uint32_t)snprintf(f + at, sizeof f - at, "%u\n0:%02u:%02u,000 --> 0:%02u:%02u,500\nc%04u\n\n", k + 1, t / 60, t % 60, t / 60, t % 60, t);
 }
 CHECK(st_srt_parse(&h, (const uint8_t *)f, at, &LIM, &s) == 0 && s.n == 1000 && s.text_bytes == 5000);
 CHECK(h.peak == 3 * ST_HEAP_HDR + 2 * 8192 + 8 + 1000 * sizeof(struct st_cue) + 5000);
 CHECK(h.used == 3 * ST_HEAP_HDR + 1000 * sizeof(struct st_cue) + 5000 + 1000 * sizeof(int64_t));
 for (k = 0; k < 1000; k++) CHECK(s.cue[k].start90k == (int64_t)k * 90000 && s.cue[k].order == 999 - k && !memcmp(s.text + s.cue[k].text, "c", 1));
 st_subs_release(&s);
 CHECK(h.used == 0);
}

/* the raw bytes as TMPlayer in their detected encoding (the engine's choice for a sniffed TMPlayer file) */
static int tmp_parse_raw(const uint8_t *b, uint32_t n, struct st_heap *h, struct ub_st_subs *s) {
 uint32_t conf, bom, enc = st_detect(b, n, 0, &conf, &bom);
 int rc;
 if (enc == UB_ST_ENC_UNSUPPORTED) { memset(s, 0, sizeof *s); return UB_ST_EFORMAT; }
 rc = st_subs_build(h, UB_ST_FORMAT_TMPLAYER, b + bom, n - bom, enc, &LIM, s);
 if (!rc && (rc = st_subs_index(s))) st_subs_release(s);
 return rc;
}
/* a clear line is an empty cue: nothing lost (ABI 1.6) */
#define TMP_CLEAR_COUNTED(s) ((s).report.empty == 1 && !(s).report.skipped)
/* D2: the TMPlayer grammar (stock ESL's, ub_subtext_sniff.h) and the one recogniser. */
static int tmp_parse(const char *text, struct st_heap *h, struct ub_st_subs *s) {
 int rc = st_subs_build(h, UB_ST_FORMAT_TMPLAYER, (const uint8_t *)text, (uint32_t)strlen(text), UB_ST_ENC_UTF8, &LIM, s);
 if (!rc && (rc = st_subs_index(s))) st_subs_release(s);
 return rc;
}
static void test_tmplayer(void) {
 struct st_heap h = {1u << 24, 0, 0};
 struct ub_st_subs s;
 /* the stock form h:mm:ss:text with "|" line breaks; the end: the next time, or 5 s on;
  * blanks around each line dropped; text before the first time ignored */
 const char *f = "header\n00:00:01:Ala ma|  kota \n0:00:03:Druga\n00:00:20:Trzecia\n";
 CHECK(tmp_parse(f, &h, &s) == 0 && s.n == 3);
 CHECK(cue_is(&s, 0, T(0,0,1,0), T(0,0,3,0), "Ala ma\nkota"));
 CHECK(cue_is(&s, 1, T(0,0,3,0), T(0,0,8,0), "Druga"));                     /* 5 s before the next time */
 CHECK(cue_is(&s, 2, T(0,0,20,0), T(0,0,25,0), "Trzecia"));                 /* the last: 5 s */
 st_subs_release(&s);
 /* the multi-line form (,1= ,2=: one time, one cue), "=" (TMPlayer+), 1-digit fields, a clear
  * line (a time, no text) ends the cue before it, a line without a time adds a line */
 f = "0:0:5,1=Pierwsza\n0:0:5,2=Druga\n00:00:06=Trzecia\ndalej\n00:00:07:\n00:00:09:Koniec\n";
 CHECK(tmp_parse(f, &h, &s) == 0 && s.n == 3 && TMP_CLEAR_COUNTED(s));
 CHECK(cue_is(&s, 0, T(0,0,5,0), T(0,0,6,0), "Pierwsza\nDruga"));
 CHECK(cue_is(&s, 1, T(0,0,6,0), T(0,0,7,0), "Trzecia\ndalej"));
 CHECK(cue_is(&s, 2, T(0,0,9,0), T(0,0,14,0), "Koniec"));
 st_subs_release(&s);
 /* a later line with an earlier time: 5 s, and sorted */
 f = "00:01:00:B\n00:00:10:A\n";
 CHECK(tmp_parse(f, &h, &s) == 0 && s.n == 2 && cue_is(&s, 0, T(0,0,10,0), T(0,0,15,0), "A") && cue_is(&s, 1, T(0,1,0,0), T(0,1,5,0), "B"));
 st_subs_release(&s);
 /* not TMPlayer lines: minutes 60, a third field glued, MicroDVD, an SRT timing line */
 f = "00:60:00:x\n00:00:01x:y\n{1}{25}MicroDVD\n00:00:01,000 --> 00:00:02,000\n";
 CHECK(tmp_parse(f, &h, &s) == 0 && s.n == 0);
 st_subs_release(&s);
 CHECK(h.used == 0);
}
/* ASCII as UTF-16 or UTF-32 (size 2 or 4, big endian or not) after its BOM */
static uint32_t wide(const char *a, uint8_t *o, uint32_t size, int big) {
 uint32_t n = 0, k, c;
 for (c = 0xFEFF;; c = (uint8_t)*a++) {
  for (k = 0; k < size; k++) o[n + k] = (uint8_t)(c >> (8 * (big ? size - 1 - k : k)));
  n += size;
  if (!*a) break;
 }
 return n;
}
static uint32_t sniff_s(const char *t) { return ub_st_sniff((const uint8_t *)t, (uint32_t)strlen(t), 1); }
static void test_sniff(void) {
 static uint8_t big[6000];
 uint8_t w[128];
 uint32_t k;
 CHECK(sniff_s("1\n00:00:01,000 --> 00:00:02,000\nA\n") == UB_ST_FORMAT_SRT);
 CHECK(sniff_s("\xEF\xBB\xBF\n\n00:00:01:A|B\n") == UB_ST_FORMAT_TMPLAYER);          /* BOM, blank lines */
 CHECK(sniff_s("Title of the film\n0:00:01,1=A\n") == UB_ST_FORMAT_TMPLAYER);        /* a header line first */
 CHECK(sniff_s("{1}{25}MicroDVD\n{26}{50}x\n") == UB_ST_FORMAT_NONE);                /* MicroDVD: not supported (stock refused it) */
 CHECK(sniff_s("This is a README.\nNo time here.\n") == UB_ST_FORMAT_NONE);
 CHECK(sniff_s("") == UB_ST_FORMAT_NONE);
 CHECK(sniff_s("00:00:01:A") == UB_ST_FORMAT_TMPLAYER);                                /* a whole file without a line end */
 CHECK(ub_st_sniff((const uint8_t *)"x\n00:00:01:A", 12, 0) == UB_ST_FORMAT_NONE);      /* a cut line is not looked at */
 /* UTF-16LE and UTF-32 with their BOMs, a code unit at a time */
 CHECK(ub_st_sniff(w, wide("00:00:01:A\n", w, 2, 0), 1) == UB_ST_FORMAT_TMPLAYER);
 CHECK(ub_st_sniff(w, wide("00:00:01=A", w, 4, 1), 1) == UB_ST_FORMAT_TMPLAYER);
 CHECK(ub_st_sniff(w, wide("1:2:3,4 --> 1:2:5\n", w, 4, 0), 1) == UB_ST_FORMAT_SRT);
 /* only the first UB_ST_SNIFF_BYTES: a timing line after them is not seen */
 memset(big, 'x', sizeof big);
 for (k = 99; k < sizeof big; k += 100) big[k] = '\n';
 memcpy(big + 5000, "00:00:01,000 --> 00:00:02,000\n", 30);
 CHECK(ub_st_sniff(big, sizeof big, 1) == UB_ST_FORMAT_NONE);
 memcpy(big + 3000, "00:00:01,000 --> 00:00:02,000\n", 30);
 CHECK(ub_st_sniff(big, sizeof big, 1) == UB_ST_FORMAT_SRT);
}

static void test_tags(void) {
 struct st_heap h = {1u << 20, 0, 0};
 struct st_rich r;
 const char *in = "{\\an8}<i>Ala</i> ma <font color=\"#FF8000\">kota</font>, <b>a <u>kot</b></u> ma<br/>Al\xC4\x99 < 5 <x>";
 CHECK(st_tags_parse(&h, (const uint8_t *)in, (uint32_t)strlen(in), &r) == 0);
 CHECK(!strcmp((char *)r.text, "Ala ma kota, a kot ma\nAlę < 5 "));
 CHECK(r.anchor == 8);
 CHECK(r.spans >= 5 && r.span[0].flags == ST_SPAN_ITALIC && r.span[0].bytes == 3);
 {
  uint32_t i, cover = 0, found_color = 0;
  for (i = 0; i < r.spans; i++) { cover += r.span[i].bytes; if ((r.span[i].flags & ST_SPAN_COLOR) && r.span[i].rgb == 0xFF8000) found_color = 1; }
  CHECK(cover == r.bytes && found_color);
 }
 st_rich_release(&h, &r);
 CHECK(st_tags_parse(&h, (const uint8_t *)"<<i>", 4, &r) == 0 && !strcmp((char *)r.text, "<"));
 st_rich_release(&h, &r);
 CHECK(h.used == 0);
}

static uint32_t rng = 12345;
static uint32_t rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

static void test_fuzz(void) {
 static const char seed[] = "1\n00:00:01,000 --> 00:00:02,000\n<i>Ala</i> {\\an8}ma\nkota\n\n2\n00:00:03,000 --> 00:00:04,000\nżółw\n\n"
                            "00:00:02.5 --> 00:00:09,000 X1:1\n<font color=\"#123456\">x</font>\n";
 struct st_heap h = {1u << 24, 0, 0};
 static const char seed2[] = "Film\n00:00:01:<i>Ala</i> ma|kota\n0:00:02,1=Pierwsza\n0:00:02,2=druga\n00:00:09=x\n\n00:00:10:\n";
 uint8_t buf[512], dec[2048];
 long i;
 for (i = 0; i < ST_FUZZ_ITERS; i++) {
  const char *sd = i & 1 ? seed2 : seed;
  uint32_t n = (uint32_t)strlen(sd), k, m = 1 + rnd() % 8, enc, conf, bom, rep, dn, fmt = rnd() % 2 ? UB_ST_FORMAT_SRT : UB_ST_FORMAT_TMPLAYER;
  struct ub_st_subs s;
  memcpy(buf, sd, n);
  for (k = 0; k < m && n > 1; k++) {
   uint32_t at = rnd() % n;
   switch (rnd() % 4) {
   case 0: buf[at] = (uint8_t)rnd(); break;
   case 1: if (n < sizeof buf) { memmove(buf + at + 1, buf + at, n - at); buf[at] = "\n:,->0123456789<>{}\\\r"[rnd() % 21]; n++; } break;
   case 2: memmove(buf + at, buf + at + 1, n - at - 1); n--; break;
   default: n = at + 1; break;
   }
  }
  enc = st_detect(buf, n, (int32_t)(rnd() % 2), &conf, &bom);
  if (rnd() % 3 == 0) {   /* the same bytes read in another encoding (a viewer's choice) */
   static const uint32_t other[] = {UB_ST_ENC_UTF8, UB_ST_ENC_UTF16LE, UB_ST_ENC_UTF16BE, UB_ST_ENC_CP1251, UB_ST_ENC_GB2312, UB_ST_ENC_KOI8R};
   enc = other[rnd() % 6]; bom = 0;
  }
  dn = st_decode(buf + bom, n - bom, enc, dec, &rep);
  if (dn > st_decode_bound(n)) { fails++; printf("FAIL decode bound\n"); break; }
  if (enc != UB_ST_ENC_UNSUPPORTED) {   /* the line-at-a-time reading equals the parse of the decoded copy */
   struct ub_st_subs a, b;
   struct st_parse_limits L2 = LIM;
   int ra, rb;
   if (rnd() % 2) { L2.max_line_bytes = 1 + rnd() % 40; L2.max_cue_bytes = 1 + rnd() % 60; L2.max_lines = 1 + rnd() % 4; L2.max_cues = 1 + rnd() % 4; }
   ra = st_subs_build(&h, fmt, dec, dn, UB_ST_ENC_UTF8, &L2, &a); rb = st_subs_build(&h, fmt, buf + bom, n - bom, enc, &L2, &b);
   uint32_t j, same;
   if (!ra && (ra = st_subs_index(&a))) st_subs_release(&a);
   if (!rb && (rb = st_subs_index(&b))) st_subs_release(&b);
   same = ra == rb && (ra || (a.n == b.n && a.report.skipped == b.report.skipped && a.report.limit_hits == b.report.limit_hits &&
                               b.report.replaced == rep && a.report.cues == b.report.cues));
   for (j = 0; same && !ra && j < a.n; j++)
    same = a.cue[j].start90k == b.cue[j].start90k && a.cue[j].end90k == b.cue[j].end90k && a.cue[j].bytes == b.cue[j].bytes &&
           a.cue[j].number == b.cue[j].number && a.cue[j].order == b.cue[j].order &&
           !memcmp(a.text + a.cue[j].text, b.text + b.cue[j].text, a.cue[j].bytes);
   if (!ra) st_subs_release(&a);
   if (!rb) st_subs_release(&b);
   if (!same) { fails++; printf("FAIL line reader differs from the decoded parse at %ld (encoding %u)\n", i, enc); break; }
  }
  {   /* the one recogniser and the engine agree: the parse reads what ub_st_sniff names (NONE: SRT) */
   uint32_t f = ub_st_sniff(buf, n, 1);
   if (f == UB_ST_FORMAT_TMPLAYER) {
    struct ub_st_subs t;
    if (!tmp_parse_raw(buf, n, &h, &t)) { if (!t.n && !t.report.skipped && !t.report.limit_hits && !t.report.empty) { fails++; printf("FAIL sniffed TMPlayer without a cue at %ld\n", i); } st_subs_release(&t); }
   }
  }
  if (!st_srt_parse(&h, dec, dn, &LIM, &s)) {
   uint32_t j, act[8];
   int64_t nx;
   for (j = 0; j < s.n; j++) {
    if (s.cue[j].text + s.cue[j].bytes > s.text_bytes || s.cue[j].end90k <= s.cue[j].start90k ||
        (j && s.cue[j].start90k < s.cue[j - 1].start90k) || (j && s.max_end[j] < s.max_end[j - 1])) { fails++; printf("FAIL invariant %ld\n", i); break; }
    {
     struct st_rich r;
     if (!st_tags_parse(&h, s.text + s.cue[j].text, s.cue[j].bytes, &r)) st_rich_release(&h, &r);
    }
   }
   st_subs_at(&s, (int64_t)(rnd() % 1000000), act, 8, &nx);
   st_subs_release(&s);
  }
  if (h.used) { fails++; printf("FAIL leak %u at %ld\n", h.used, i); break; }
 }
}

static void test_utf32_bom(void) {   /* D6 (ABI 1.6): UTF-32 by its BOM is read (before: refused) */
 uint32_t c, b;
 CHECK(st_detect((const uint8_t *)"\xFF\xFE\0\0" "1\0\0\0", 8, 0, &c, &b) == UB_ST_ENC_UTF32LE && b == 4);
 CHECK(st_detect((const uint8_t *)"\0\0\xFE\xFF\0\0\0" "1", 8, 0, &c, &b) == UB_ST_ENC_UTF32BE && b == 4);
 {   /* decoded: a letter beyond the BMP, a value past U+10FFFF and a surrogate as U+FFFD, a cut unit */
  static const uint8_t le[] = {'A', 0, 0, 0, 0x00, 0xF6, 0x01, 0x00, 0x00, 0x00, 0x11, 0x00, 0x00, 0xD8, 0, 0, 'z', 0};
  static const uint8_t be[] = {0, 0, 0x01, 0x05, 0, 0, 0, '\n'};
  uint8_t o[64];
  uint32_t rep, k = st_decode(le, sizeof le, UB_ST_ENC_UTF32LE, o, &rep);
  CHECK(k == 1 + 4 + 3 + 3 + 3 && !memcmp(o, "A\xF0\x9F\x98\x80\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD", k) && rep == 3);
  k = st_decode(be, sizeof be, UB_ST_ENC_UTF32BE, o, &rep);
  CHECK(k == 3 && !memcmp(o, "\xC4\x85\n", 3) && rep == 0);
 }
 CHECK(st_detect((const uint8_t *)"\xFF\xFE" "1\0", 4, 0, &c, &b) == UB_ST_ENC_UTF16LE);   /* still UTF-16LE */
}

static void test_detect_more(void) {   /* Spanish CP1252, short Polish, Czech, German */
 static const char es[] = "\xBF" "C\xF3mo est\xE1s? \xA1Hola, se\xF1or! Ma\xF1" "ana nos vemos.\n";
 static const char pl_short[] = "M\xF3j ko\xF1 jest \xBF\xF3\xB3ty i \xB3" "adny.\n";
 static const char cz1250[] = "P\xF8\xEDli\x9A \xBEluou\xE8k\xFD k\xF9\xF2 \xFAp\xECl \xEF\xE1" "belsk\xE9 \xF3" "dy.\n";
 static const char cz8859[] = "P\xF8\xEDli\xB9 \xBEluou\xE8k\xFD k\xF9\xF2 \xFAp\xECl \xEF\xE1" "belsk\xE9 \xF3" "dy.\n";
 static const char de[] = "Gr\xFC\xDF" "e aus M\xFCnchen, sch\xF6ne Gr\xFC\xDF" "e und \xE4hnliches.\n";
 CHECK(det(es, sizeof es - 1, 0) == UB_ST_ENC_CP1252);
 CHECK(det(pl_short, sizeof pl_short - 1, 0) == UB_ST_ENC_CP1250);
 CHECK(det(cz1250, sizeof cz1250 - 1, 0) == UB_ST_ENC_CP1250);
 CHECK(det(cz8859, sizeof cz8859 - 1, 0) == UB_ST_ENC_ISO8859_2);
 CHECK(det(de, sizeof de - 1, 0) == UB_ST_ENC_CP1252);
}

/* The added pages (one engine): a subtitle line in each is detected as that page
 * and decodes to the exact UTF-8 (their layout stays left to right).
 * he1255_short is Hebrew that reads as Russian letters through CP1251 but for the Cyrillic
 * order rules (a short i after a consonant). */
static void test_detect_pages(void) {
 static const struct { const char *name; uint32_t enc; const char *in, *utf8; } V[] = {
  {"el1253", UB_ST_ENC_CP1253, "\xCA\xE1\xEB\xE7\xEC\xDD\xF1\xE1 \xF3\xE1\xF2. \xD0\xEF\xFD \xE5\xDF\xED\xE1\xE9 \xEF \xF3\xF4\xE1\xE8\xEC\xFC\xF2; \xC4\xE5\xED \xEE\xDD\xF1\xF9, \xF1\xFE\xF4\xE7\xF3\xE5 \xF4\xEF\xED \xEF\xE4\xE7\xE3\xFC.\x0A", "\xCE\x9A\xCE\xB1\xCE\xBB\xCE\xB7\xCE\xBC\xCE\xAD\xCF\x81\xCE\xB1 \xCF\x83\xCE\xB1\xCF\x82. \xCE\xA0\xCE\xBF\xCF\x8D \xCE\xB5\xCE\xAF\xCE\xBD\xCE\xB1\xCE\xB9 \xCE\xBF \xCF\x83\xCF\x84\xCE\xB1\xCE\xB8\xCE\xBC\xCF\x8C\xCF\x82; \xCE\x94\xCE\xB5\xCE\xBD \xCE\xBE\xCE\xAD\xCF\x81\xCF\x89, \xCF\x81\xCF\x8E\xCF\x84\xCE\xB7\xCF\x83\xCE\xB5 \xCF\x84\xCE\xBF\xCE\xBD \xCE\xBF\xCE\xB4\xCE\xB7\xCE\xB3\xCF\x8C.\x0A"},
  {"el8859", UB_ST_ENC_ISO8859_7, "\xB6\xEB\xEB\xE7 \xEC\xE9\xE1 \xEC\xDD\xF1\xE1. \xB9\xF4\xE1\xED \xE5\xEA\xE5\xDF \xFC\xF4\xE1\xED \xDD\xF6\xF5\xE3\xE5\xF2; \xBC\xF7\xE9, \xE4\xE5\xED \xDE\xF4\xE1\xED.\x0A", "\xCE\x86\xCE\xBB\xCE\xBB\xCE\xB7 \xCE\xBC\xCE\xB9\xCE\xB1 \xCE\xBC\xCE\xAD\xCF\x81\xCE\xB1. \xCE\x89\xCF\x84\xCE\xB1\xCE\xBD \xCE\xB5\xCE\xBA\xCE\xB5\xCE\xAF \xCF\x8C\xCF\x84\xCE\xB1\xCE\xBD \xCE\xAD\xCF\x86\xCF\x85\xCE\xB3\xCE\xB5\xCF\x82; \xCE\x8C\xCF\x87\xCE\xB9, \xCE\xB4\xCE\xB5\xCE\xBD \xCE\xAE\xCF\x84\xCE\xB1\xCE\xBD.\x0A"},
  {"tr1254", UB_ST_ENC_CP1254, "Bug\xFCn hava \xE7ok g\xFCzel. \xDEimdi ne yapaca\xF0\xFDz\x3F I\xFE\xFDklar\xFD kapat, l\xFCtfen.\x0A", "Bug\xC3\xBCn hava \xC3\xA7ok g\xC3\xBCzel. \xC5\x9Eimdi ne yapaca\xC4\x9F\xC4\xB1z\x3F I\xC5\x9F\xC4\xB1klar\xC4\xB1 kapat, l\xC3\xBCtfen.\x0A"},
  {"lt1257", UB_ST_ENC_CP1257, "Labas rytas. Ar \xFEinai, kur yra stotis\x3F A\xE8i\xFB, viskas gerai, \xEBjome \xE1 mi\xF0k\xE0.\x0A", "Labas rytas. Ar \xC5\xBEinai, kur yra stotis\x3F A\xC4\x8Di\xC5\xAB, viskas gerai, \xC4\x97jome \xC4\xAF mi\xC5\xA1k\xC4\x85.\x0A"},
  {"ru_koi8", UB_ST_ENC_KOI8R, "\xF0\xD2\xC9\xD7\xC5\xD4, \xCB\xC1\xCB \xC4\xC5\xCC\xC1\x3F \xFC\xD4\xCF \xCD\xCF\xD1 \xD0\xC5\xD2\xD7\xC1\xD1 \xCB\xD2\xC1\xD6\xC1. \xEE\xC5 \xD0\xCF\xD2\xD4\xD8 \xCD\xCE\xC5 \xC4\xC5\xC2\xC0\xD4.\x0A", "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82, \xD0\xBA\xD0\xB0\xD0\xBA \xD0\xB4\xD0\xB5\xD0\xBB\xD0\xB0\x3F \xD0\xAD\xD1\x82\xD0\xBE \xD0\xBC\xD0\xBE\xD1\x8F \xD0\xBF\xD0\xB5\xD1\x80\xD0\xB2\xD0\xB0\xD1\x8F \xD0\xBA\xD1\x80\xD0\xB0\xD0\xB6\xD0\xB0. \xD0\x9D\xD0\xB5 \xD0\xBF\xD0\xBE\xD1\x80\xD1\x82\xD1\x8C \xD0\xBC\xD0\xBD\xD0\xB5 \xD0\xB4\xD0\xB5\xD0\xB1\xD1\x8E\xD1\x82.\x0A"},
  {"ru8859", UB_ST_ENC_ISO8859_5, "\xBF\xE0\xD8\xD2\xD5\xE2, \xDA\xD0\xDA \xD4\xD5\xDB\xD0\x3F \xCD\xE2\xDE \xDC\xDE\xEF \xDF\xD5\xE0\xD2\xD0\xEF \xDA\xE0\xD0\xD6\xD0. \xBD\xD5 \xDF\xDE\xE0\xE2\xEC \xDC\xDD\xD5 \xD4\xD5\xD1\xEE\xE2.\x0A", "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82, \xD0\xBA\xD0\xB0\xD0\xBA \xD0\xB4\xD0\xB5\xD0\xBB\xD0\xB0\x3F \xD0\xAD\xD1\x82\xD0\xBE \xD0\xBC\xD0\xBE\xD1\x8F \xD0\xBF\xD0\xB5\xD1\x80\xD0\xB2\xD0\xB0\xD1\x8F \xD0\xBA\xD1\x80\xD0\xB0\xD0\xB6\xD0\xB0. \xD0\x9D\xD0\xB5 \xD0\xBF\xD0\xBE\xD1\x80\xD1\x82\xD1\x8C \xD0\xBC\xD0\xBD\xD0\xB5 \xD0\xB4\xD0\xB5\xD0\xB1\xD1\x8E\xD1\x82.\x0A"},
  {"fr8859_15", UB_ST_ENC_ISO8859_15, "Le c\xBDur a ses raisons. \xC7" "a co\xFBte 15 \xA4 pour l'\xBDuvre compl\xE8te.\x0A", "Le c\xC5\x93ur a ses raisons. \xC3\x87" "a co\xC3\xBBte 15 \xE2\x82\xAC pour l'\xC5\x93uvre compl\xC3\xA8te.\x0A"},
  {"he1255", UB_ST_ENC_CP1255, "\xF9\xEC\xE5\xED, \xEE\xE4 \xF9\xEC\xE5\xEE\xEA\x3F \xE6\xE5 \xE4\xE2\xF0\xE9\xE1\xE4 \xE4\xF8\xE0\xF9\xE5\xF0\xE4 \xF9\xEC\xE9. \xE0\xEC \xFA\xE4\xF8\xE5\xF1 \xEC\xE9 \xE0\xFA \xE4\xE1\xEB\xE5\xF8\xE4.\x0A", "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D, \xD7\x9E\xD7\x94 \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9E\xD7\x9A\x3F \xD7\x96\xD7\x95 \xD7\x94\xD7\x92\xD7\xA0\xD7\x99\xD7\x91\xD7\x94 \xD7\x94\xD7\xA8\xD7\x90\xD7\xA9\xD7\x95\xD7\xA0\xD7\x94 \xD7\xA9\xD7\x9C\xD7\x99. \xD7\x90\xD7\x9C \xD7\xAA\xD7\x94\xD7\xA8\xD7\x95\xD7\xA1 \xD7\x9C\xD7\x99 \xD7\x90\xD7\xAA \xD7\x94\xD7\x91\xD7\x9B\xD7\x95\xD7\xA8\xD7\x94.\x0A"},
  {"he1255_short", UB_ST_ENC_CP1255, ". \xF0\xE9\xFA\xEF \xEC\xF7\xE5\xE3\xE3 \xE1\xE5 \xEB\xEC \xFA\xE5 \xE4\xEE\xF6\xE5\xE9 \xE1\xFA\xF7\xEF \xE9\xE5\xF0\xE9\xF7\xE5\xE3 \xF2\xEC \xE9\xE3\xE9 \xF9\xE9\xEE\xE5\xF9 \xE1\xE0\xE7\xE3 \xF2\xE3 \xE0\xF8\xE1\xF2\xE4 \xE1\xFA\xE9\xED, \xFA\xEC\xE5\xE9 \xE1", ". \xD7\xA0\xD7\x99\xD7\xAA\xD7\x9F \xD7\x9C\xD7\xA7\xD7\x95\xD7\x93\xD7\x93 \xD7\x91\xD7\x95 \xD7\x9B\xD7\x9C \xD7\xAA\xD7\x95 \xD7\x94\xD7\x9E\xD7\xA6\xD7\x95\xD7\x99 \xD7\x91\xD7\xAA\xD7\xA7\xD7\x9F \xD7\x99\xD7\x95\xD7\xA0\xD7\x99\xD7\xA7\xD7\x95\xD7\x93 \xD7\xA2\xD7\x9C \xD7\x99\xD7\x93\xD7\x99 \xD7\xA9\xD7\x99\xD7\x9E\xD7\x95\xD7\xA9 \xD7\x91\xD7\x90\xD7\x97\xD7\x93 \xD7\xA2\xD7\x93 \xD7\x90\xD7\xA8\xD7\x91\xD7\xA2\xD7\x94 \xD7\x91\xD7\xAA\xD7\x99\xD7\x9D, \xD7\xAA\xD7\x9C\xD7\x95\xD7\x99 \xD7\x91"},
  {"ar1256", UB_ST_ENC_CP1256, "\xE3\xD1\xCD\xC8\xC7\xA1 \xDF\xED\xDD \xCD\xC7\xE1\xDF\xBF \xE5\xD0\xE5 \xC3\xE6\xE1 \xD3\xD1\xDE\xC9 \xE1\xED. \xE1\xC7 \xCA\xDD\xD3\xCF \xDA\xE1\xED \xD9\xE5\xE6\xD1\xED \xC7\xE1\xC3\xE6\xE1.\x0A", "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7\xD8\x8C \xD9\x83\xD9\x8A\xD9\x81 \xD8\xAD\xD8\xA7\xD9\x84\xD9\x83\xD8\x9F \xD9\x87\xD8\xB0\xD9\x87 \xD8\xA3\xD9\x88\xD9\x84 \xD8\xB3\xD8\xB1\xD9\x82\xD8\xA9 \xD9\x84\xD9\x8A. \xD9\x84\xD8\xA7 \xD8\xAA\xD9\x81\xD8\xB3\xD8\xAF \xD8\xB9\xD9\x84\xD9\x8A \xD8\xB8\xD9\x87\xD9\x88\xD8\xB1\xD9\x8A \xD8\xA7\xD9\x84\xD8\xA3\xD9\x88\xD9\x84.\x0A"},
 };
 unsigned k;
 for (k = 0; k < sizeof V / sizeof V[0]; k++) {
  uint32_t got = det(V[k].in, (uint32_t)strlen(V[k].in), 0);
  char *s;
  if (got != V[k].enc) printf("detect %s: got %u, want %u\n", V[k].name, got, V[k].enc);
  CHECK(got == V[k].enc);
  s = decode((const uint8_t *)V[k].in, (uint32_t)strlen(V[k].in), V[k].enc);
  CHECK(!strcmp(s, V[k].utf8));
  free(s);
 }
 CHECK(st_enc_is_8bit(UB_ST_ENC_CP1256) && st_enc_is_8bit(UB_ST_ENC_KOI8R) && !st_enc_is_8bit(UB_ST_ENC_UTF8) && !st_enc_is_8bit(UB_ST_ENC_GB2312));
 {  /* the bound: a 4 MiB file of Cyrillic (every other byte >= 0x80) is scored on its first
     MiB; the time is reported (the producer reads a file once per session) */
  static uint8_t big[4u << 20];
  const char *ru = V[4].in;
  uint32_t n = (uint32_t)strlen(ru), k2, c2, b2;
  struct timespec t0, t1;
  for (k2 = 0; k2 + n <= sizeof big; k2 += n) memcpy(big + k2, ru, n);
  clock_gettime(CLOCK_MONOTONIC, &t0);
  CHECK(st_detect(big, k2, 0, &c2, &b2) == UB_ST_ENC_KOI8R);
  clock_gettime(CLOCK_MONOTONIC, &t1);
  {  /* 64 KiB and more of ASCII, then French in CP1252: the sample starts at the French */
   static const char fr[] = "Tr\xE8s bien, \xE7" "a co\xFBte cher. \xC0 bient\xF4t, ch\xE8re amie.\n";
   uint32_t m = 0, z;
   while (m < (80u << 10)) { memcpy(big + m, "1\n00:00:01,000 --> 00:00:02,000\nok\n\n", 36); m += 36; }
   for (z = 0; z < 40; z++) { memcpy(big + m, fr, sizeof fr - 1); m += (uint32_t)sizeof fr - 1; }
   CHECK(st_detect(big, m, 0, &c2, &b2) == UB_ST_ENC_CP1252 && c2 > 0);
  }
  {  /* no page reads it well (a dash, daggers, the currency sign: symbols or C1 controls in
      every page; one page least bad): no confidence */
   static const char bad[] = "\x97 \x87 \xA4 \x86\n";
   (void)st_detect((const uint8_t *)bad, sizeof bad - 1, 0, &c2, &b2);
   CHECK(c2 == 0);
  }
  printf("subtext_test detect: %u bytes of KOI8-R in %.1f ms\n", k2, (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6);
 }
}

static void test_tags_more(void) {   /* text with < >, bgcolor, nested font colours */
 struct st_heap h = {1u << 20, 0, 0};
 struct st_rich r;
 const char *in;
 in = "2 < x && x > 1, <3 and a<b>c";
 CHECK(st_tags_parse(&h, (const uint8_t *)in, (uint32_t)strlen(in), &r) == 0 && !strcmp((char *)r.text, "2 < x && x > 1, <3 and ac"));
 st_rich_release(&h, &r);
 in = "<font bgcolor=\"red\" color=\"#0000FF\">hi</font>";
 CHECK(st_tags_parse(&h, (const uint8_t *)in, (uint32_t)strlen(in), &r) == 0 && r.spans == 1 && r.span[0].rgb == 0x0000FF);
 st_rich_release(&h, &r);
 in = "<font color=\"#FF0000\">R<font color=\"#0000FF\">B</font>R2</font>W";
 CHECK(st_tags_parse(&h, (const uint8_t *)in, (uint32_t)strlen(in), &r) == 0 && !strcmp((char *)r.text, "RBR2W"));
 CHECK(r.spans == 4 && r.span[0].rgb == 0xFF0000 && r.span[1].rgb == 0x0000FF && r.span[2].rgb == 0xFF0000 && r.span[2].bytes == 2 &&
       !(r.span[3].flags & ST_SPAN_COLOR));
 st_rich_release(&h, &r);
 {  /* deep nesting is clamped, never overflows */
  char deep[1024]; uint32_t k, o = 0;
  for (k = 0; k < 20; k++) o += (uint32_t)sprintf(deep + o, "<font color=\"#%06X\">", k);
  o += (uint32_t)sprintf(deep + o, "x");
  for (k = 0; k < 20; k++) o += (uint32_t)sprintf(deep + o, "</font>");
  CHECK(st_tags_parse(&h, (const uint8_t *)deep, o, &r) == 0 && !strcmp((char *)r.text, "x"));
  st_rich_release(&h, &r);
 }
 CHECK(h.used == 0);
}

static void test_round26_6(void) {   /* signed 26.6 advance */
 CHECK(st_round26_6(0) == 0 && st_round26_6(64) == 1 && st_round26_6(95) == 1 && st_round26_6(96) == 2);
 CHECK(st_round26_6(-64) == -1 && st_round26_6(-96) == -2 && st_round26_6(-95) == -1 && st_round26_6(-31) == 0);
 /* the whole int32 range, no signed overflow (UBSan) */
 CHECK(st_round26_6(INT32_MIN) == -33554432 && st_round26_6(INT32_MAX) == 33554432 && st_round26_6(INT32_MIN + 1) == -33554432);
}

static void test_cp2_minors(void) {   /* sizes at the limits */
 struct st_heap h = {1u << 20, 0, 0};
 struct st_rich r;
 const char *in = "<font color=red/>x";   /* unquoted value of a self-closing tag */
 CHECK(st_tags_parse(&h, (const uint8_t *)in, (uint32_t)strlen(in), &r) == 0 && !strcmp((char *)r.text, "x") &&
       r.spans == 1 && (r.span[0].flags & ST_SPAN_COLOR) && r.span[0].rgb == 0xFF0000);
 st_rich_release(&h, &r);
 in = "<font color=#00FF00/>y";
 CHECK(st_tags_parse(&h, (const uint8_t *)in, (uint32_t)strlen(in), &r) == 0 && r.spans == 1 && r.span[0].rgb == 0x00FF00);
 st_rich_release(&h, &r);
 CHECK(h.used == 0);
 {  /* French guillemets read as Czech T-caron in ISO-8859-2; CP1252 is the right reading */
  static const char fr[] = "\xAB Bonjour, \xE7" "a va tr\xE8s bien \xBB\n\xAB Oui, merci. \xBB\n";
  /* a real t-caron inside a word still reads as Czech (ISO-8859-2) */
  static const char cz[] = "Ti\xBB" "e nebo \xBB\xE1hnout? Nem\xE1m \xE8" "as.\n";
  CHECK(det(fr, sizeof fr - 1, 0) == UB_ST_ENC_CP1252);
  CHECK(det(cz, sizeof cz - 1, 0) == UB_ST_ENC_ISO8859_2);
 }
}

static void test_srt_edges(void) {   /* edge cases of SRT */
 struct st_heap h = {1u << 22, 0, 0};
 struct ub_st_subs s;
 static const struct st_parse_limits small = {100, 7, 4, 8192};
 const char *f = "1\n00:00:01,000 --> 00:00:02,000\naaaaa\n\xC5\xBC\xC5\xBC\n";
 CHECK(st_srt_parse(&h, (const uint8_t *)f, (uint32_t)strlen(f), &small, &s) == 0 && cue_is(&s, 0, T(0,0,1,0), T(0,0,2,0), "aaaaa"));
 st_subs_release(&s);
 f = "1\n00:00:01,000 --> 00:00:02,000\nFirst\n 2\n00:00:03,000 --> 00:00:04,000\nSecond\n";
 CHECK(parse(f, &h, &s) == 0 && s.n == 2 && cue_is(&s, 0, T(0,0,1,0), T(0,0,2,0), "First") && s.cue[1].number == 2);
 st_subs_release(&s);
 f = "1\n00:00:01,000 --> 00:00:02,500pm\nNot a cue\n";
 CHECK(parse(f, &h, &s) == 0 && s.n == 0);
 st_subs_release(&s);
 f = "1\n00:00:01,000 --> 00:00:02,500\tX1:1\nCue\n";
 CHECK(parse(f, &h, &s) == 0 && s.n == 1);
 st_subs_release(&s);
 f = "1\n999:59:59,999 --> 999:59:59,999\nzero\n\n2\n999:00:00,000 --> 999:59:59,999\nlong\n";
 CHECK(parse(f, &h, &s) == 0 && s.n == 1 && s.cue[0].end90k == T(999,59,59,999));
 st_subs_release(&s);
 CHECK(h.used == 0);
}

static void test_heap_guards(void) {   /* heap guards */
 struct st_heap h = {1024, 0, 0};
 void *p = st_alloc(&h, 100);
 st_free(0, p);                 /* ignored without a heap */
 CHECK(st_realloc(0, p, 10) == 0);
 st_free(&h, p);
 CHECK(h.used == 0);
}

/* the glyph cache over a synthetic face (any host) */
struct fake_face { uint32_t calls, bad; uint8_t bits[64 * 64]; };
static int fake_raster(void *face, uint32_t cp, uint32_t ppem, uint32_t flags, struct st_raster *r) {
 struct fake_face *f = face;
 uint32_t i;
 f->calls++;
 if (cp == 0xFFFF) return UB_ST_EBACKEND;
 memset(r, 0, sizeof *r);
 r->width = (int32_t)(cp % 40) + 1; r->rows = (int32_t)ppem; r->pitch = 64; r->buffer = f->bits;
 r->left = 1; r->top = (int32_t)ppem; r->advance = r->width + 2; r->advance26_6 = r->advance * 64;
 for (i = 0; i < sizeof f->bits; i++) f->bits[i] = (uint8_t)(i * 7 + cp + flags);
 if (f->bad == 1) r->pitch = r->width - 1;          /* corrupt backend answers are refused */
 if (f->bad == 2) r->rows = ST_RASTER_MAX + 1;
 if (f->bad == 3) r->buffer = 0;
 return 0;
}
static uint32_t fake_has(void *face, uint32_t cp) { (void)face; return cp; }
static const struct st_face_ops fake_ops = {fake_raster, fake_has, 0, 0};
/* faces that have only some code points (the Classic chain): Latin below 0x3000, CJK above */
static uint32_t latin_has(void *face, uint32_t cp) { (void)face; return cp < 0x3000 ? cp : 0; }
static uint32_t cjk_has(void *face, uint32_t cp) { (void)face; return cp >= 0x3000 && cp != 0x9FFF ? cp : 0; }
static const struct st_face_ops latin_ops = {fake_raster, latin_has, 0, 0}, cjk_ops = {fake_raster, cjk_has, 0, 0};
/* a face with ppem x ppem glyphs up to 256 px */
static uint8_t big_bits[256 * 256];
static int big_raster(void *face, uint32_t cp, uint32_t ppem, uint32_t flags, struct st_raster *r) {
 uint32_t x, y;
 (void)face; (void)flags;
 memset(r, 0, sizeof *r);
 if (ppem > 256) return UB_ST_EBACKEND;
 for (y = 0; y < ppem; y++) for (x = 0; x < ppem; x++) big_bits[y * 256 + x] = (uint8_t)((x * 13u + y * 7u + cp) & 0xFFu);
 r->width = r->rows = (int32_t)ppem; r->pitch = 256; r->buffer = big_bits; r->top = (int32_t)ppem; r->advance = (int32_t)ppem;
 r->advance26_6 = r->advance * 64;
 return 0;
}
static const struct st_face_ops big_ops = {big_raster, fake_has, 0, 0};

static void test_gcache_work(void) {
 struct st_font big = {9, 0, &big_ops, 0};
 const struct st_glyph *g;
 uint32_t i;
 {  /* a 250 x 250 glyph on a 256 KiB heap with a 128 KiB cache: refused by the cache limit
     (ELIMIT), not by the heap while building it (ENOMEM) */
  struct st_heap h = {256u << 10, 0, 0};
  struct st_gcache c;
  CHECK(st_gcache_init(&c, &h, 128u << 10) == 0);
  st_gcache_begin(&c);
  CHECK(st_gcache_get(&c, &big, 'A', 250, 0, &g) == UB_ST_ELIMIT);
  st_gcache_release(&c);
  CHECK(h.used == 0);
 }
 {  /* a full cache of evictable glyphs gives way to a normal 150 x 150 glyph */
  struct st_heap h = {256u << 10, 0, 0};
  struct st_gcache c;
  int rc = 0;
  CHECK(st_gcache_init(&c, &h, 128u << 10) == 0);
  for (i = 0; i < 400 && c.bytes < (120u << 10); i++) { st_gcache_begin(&c); CHECK(st_gcache_get(&c, &big, 0x100 + i, 40, 0, &g) == 0); }
  st_gcache_begin(&c);
  rc = st_gcache_get(&c, &big, 'B', 150, 0, &g);
  if (rc) printf("FAIL 150 x 150 after a full cache: rc %d, heap %u/%u, cache %u\n", rc, h.used, h.cap, c.bytes);
  CHECK(rc == 0 && g && g->width == 150 && c.evictions > 0);
  st_gcache_release(&c);
  CHECK(h.used == 0);
 }
 {  /* the one-scan path and the count-then-fill path build the same
     tables (glyphs of several sizes and shapes) */
  struct st_heap h = {8u << 20, 0, 0};
  struct st_gcache fast, slow;
  uint32_t sz;
  CHECK(st_gcache_init(&fast, &h, 4u << 20) == 0 && st_gcache_init(&slow, &h, 4u << 20) == 0);
  slow.fast_spans = 0;
  for (sz = 4; sz <= 250; sz += 41) {
   const struct st_glyph *a, *b;
   uint32_t cpv = 0x300 + sz, nc, nr;
   st_gcache_begin(&fast); st_gcache_begin(&slow);
   CHECK(st_gcache_get(&fast, &big, cpv, sz, 0, &a) == 0 && st_gcache_get(&slow, &big, cpv, sz, 0, &b) == 0);
   CHECK(a->cidx && b->cidx && a->rows == b->rows && a->width == b->width);
   nc = a->cidx[a->rows]; nr = a->ridx[a->rows + 2];
   CHECK(nc == b->cidx[b->rows] && nr == b->ridx[b->rows + 2]);
   CHECK(!memcmp(a->cidx, b->cidx, ((size_t)a->rows + 1) * 4u) && !memcmp(a->ridx, b->ridx, ((size_t)a->rows + 3) * 4u));
   CHECK(!memcmp(a->cspan, b->cspan, (size_t)nc * 4u) && !memcmp(a->rspan, b->rspan, (size_t)nr * 4u));
   CHECK(!memcmp(a->bits, b->bits, (size_t)a->width * (size_t)a->rows) && a->bytes == b->bytes);
  }
  CHECK(fast.spans_bytes > 0 && fast.spans_bytes <= ST_GCACHE_FAST_SPANS && slow.spans_bytes == 0);
  st_gcache_release(&fast); st_gcache_release(&slow);
  CHECK(h.used == 0);
 }
 {  /* the cache is below its limit, but other users have nearly filled
     the shared heap: evictable glyphs still make room */
  struct st_heap h = {512u << 10, 0, 0};
  struct st_gcache c;
  void *other;
  int rc;
  CHECK(st_gcache_init(&c, &h, 256u << 10) == 0);
  for (i = 0; i < 400 && c.bytes < (120u << 10); i++) { st_gcache_begin(&c); CHECK(st_gcache_get(&c, &big, 0x200 + i, 40, 0, &g) == 0); }
  other = st_alloc(&h, h.cap - h.used - (30u << 10));   /* FreeType, the subtitle file, ... */
  CHECK(other != 0);
  st_gcache_begin(&c);
  rc = st_gcache_get(&c, &big, 'C', 150, 0, &g);
  if (rc) printf("FAIL 150 x 150 on a tight heap: rc %d, heap %u/%u, cache %u/%u, evictions %u\n", rc, h.used, h.cap, c.bytes, c.limit, c.evictions);
  CHECK(rc == 0 && g && g->width == 150);
  st_free(&h, other);
  st_gcache_release(&c);
  CHECK(h.used == 0);
 }
}

static void test_gcache(void) {
 struct st_heap h = {4u << 20, 0, 0};
 struct st_gcache c;
 struct fake_face ff;
 struct st_font a = {1, 0, &fake_ops, &ff}, b = {2, 0, &fake_ops, &ff};
 const struct st_glyph *g, *g2, *keep[200];
 uint32_t i, calls;
 memset(&ff, 0, sizeof ff);
 CHECK(st_gcache_init(&c, &h, 100) == UB_ST_EINVAL);
 CHECK(st_gcache_init(&c, &h, 64u << 10) == 0);
 st_gcache_begin(&c);
 CHECK(st_gcache_get(&c, &a, 'A', 40, 0, &g) == 0 && g->width == ('A' % 40) + 1 && g->rows == 40 && ff.calls == 1);
 CHECK(g->bits[0] == ff.bits[0] && g->bits[g->width] == ff.bits[64]);           /* packed rows */
 CHECK(g->ink_x1 >= g->ink_x0 && g->ink_y0 >= 0 && g->ink_y1 < g->rows);
 CHECK(st_gcache_get(&c, &a, 'A', 40, 0, &g2) == 0 && g2 == g && ff.calls == 1 && c.hits == 1);
 CHECK(st_gcache_get(&c, &a, 'A', 41, 0, &g2) == 0 && g2 != g && ff.calls == 2);   /* ppem is in the key */
 CHECK(st_gcache_get(&c, &a, 'A', 40, 1, &g2) == 0 && g2 != g && ff.calls == 3);   /* so are the flags */
 CHECK(st_gcache_get(&c, &b, 'A', 40, 0, &g2) == 0 && g2 != g && ff.calls == 4);   /* and the font */
 CHECK(st_gcache_get(&c, &a, 0xFFFF, 40, 0, &g2) == UB_ST_EBACKEND && !g2);
 for (i = 1; i <= 3; i++) { ff.bad = i; CHECK(st_gcache_get(&c, &a, 'z', 40, 0, &g2) == UB_ST_EBACKEND); }
 ff.bad = 0;
 CHECK(st_gcache_get(0, &a, 'A', 40, 0, &g2) == UB_ST_EINVAL && st_gcache_get(&c, 0, 'A', 40, 0, &g2) == UB_ST_EINVAL);
 CHECK(st_gcache_get(&c, &a, 'A', 40, 0, 0) == UB_ST_EINVAL);
 /* the limit holds across units of work: older glyphs are evicted */
 for (i = 0; i < 400; i++) { st_gcache_begin(&c); CHECK(st_gcache_get(&c, &a, 0x100 + i, 40, 0, &g) == 0); }
 st_gcache_begin(&c);
 CHECK(c.bytes <= c.limit && c.evictions > 0 && c.count < 400);
 /* within one unit every glyph stays valid (pinned), even above the limit */
 st_gcache_begin(&c);
 for (i = 0; i < 200; i++) CHECK(st_gcache_get(&c, &a, 0x1000 + i, 40, 0, &keep[i]) == 0);
 CHECK(c.bytes > c.limit);
 for (i = 0; i < 200; i++) CHECK(keep[i]->cp == 0x1000 + i && keep[i]->font == 1);
 st_gcache_begin(&c);                                 /* the next unit trims back */
 CHECK(c.bytes <= c.limit);
 /* a glyph larger than half the cache is refused instead of flushing it */
 {
  struct st_gcache small;
  CHECK(st_gcache_init(&small, &h, 4096) == 0);
  CHECK(st_gcache_get(&small, &a, 39, 64, 0, &g) == UB_ST_ELIMIT);
  /* the whole entry counts (coverage, outline mask, header), not the
   * coverage alone: 40 x 50 is 2000 bytes of coverage but over 4 KiB in all */
  CHECK(st_gcache_get(&small, &a, 39, 50, 0, &g) == UB_ST_ELIMIT && small.bytes <= small.limit);
  CHECK(st_gcache_get(&small, &a, 9, 20, 0, &g) == 0 && small.bytes <= small.limit / 2);
  st_gcache_release(&small);
 }
 /* dropping a font frees exactly its glyphs */
 st_gcache_begin(&c);
 CHECK(st_gcache_get(&c, &b, 'Q', 40, 0, &g) == 0);
 st_gcache_drop_font(&c, 2);
 calls = ff.calls;
 CHECK(st_gcache_get(&c, &b, 'Q', 40, 0, &g) == 0 && ff.calls == calls + 1);
 CHECK(st_gcache_get(&c, &a, 0x1000 + 199, 40, 0, &g) == 0 && ff.calls == calls + 1);   /* font 1 kept */
 /* the heap cap is hard: a full heap gives ENOMEM, never a crash */
 {
  struct st_heap tiny = {16u << 10, 0, 0};
  struct st_gcache t;
  int rc = 0;
  CHECK(st_gcache_init(&t, &tiny, 1u << 20) == 0);
  st_gcache_begin(&t);
  for (i = 0; i < 100 && !rc; i++) rc = st_gcache_get(&t, &a, 0x2000 + i, 60, 0, &g);
  CHECK(rc == UB_ST_ENOMEM);
  st_gcache_release(&t);
  CHECK(tiny.used == 0);
 }
 st_gcache_release(&c);
 CHECK(h.used == 0);
}

/* The styled path's mask effects (st_effects.c) against direct definitions. */
static uint32_t lcg_state = 12345;
static uint32_t lcg(void) { lcg_state = lcg_state * 1103515245u + 12345u; return lcg_state >> 8; }
static void test_effects(void) {
 uint32_t x;
 int32_t t;
 for (x = 0; x <= 65535u; x++)                        /* ST_DIV255: x / 255 rounded to nearest */
  if (ST_DIV255(x) != (2u * x + 255u) / 510u) { CHECK(!"ST_DIV255"); break; }
 /* dilation: the maximum over the disc rows |dy| <= R, |dx| <= k(dy), k the largest with
  * (8k)^2 + (8dy)^2 <= r8^2, of random masks with sparse, dense and saturated pixels */
 for (t = 0; t < 24; t++) {
  static const uint32_t radii[8] = {0, 4, 8, 12, 16, 20, 31, 44};
  uint32_t r8 = radii[t % 8];
  int32_t R = (int32_t)((r8 + 7) / 8), sw = 1 + (int32_t)(lcg() % 23), sh = 1 + (int32_t)(lcg() % 19), pad = R + (int32_t)(lcg() % 3);
  int32_t dw = sw + 2 * pad, dh = sh + 2 * pad, yy, xx, bad = 0, dy, dx;
  uint8_t *src = malloc((size_t)(sw * sh)), *dst = calloc((size_t)(dw * dh), 1), *tmp = malloc(ST_DILATE_TMP(dw, r8));
  for (x = 0; x < (uint32_t)(sw * sh); x++) { uint32_t v = lcg(); src[x] = (uint8_t)(t < 8 ? (v % 9 ? 0 : v) : t < 16 ? v : (v & 1) * 255); }
  st_effect_dilate(src, sw, sh, r8, dst, dw, dh, pad, tmp);
  for (yy = 0; yy < dh; yy++)
   for (xx = 0; xx < dw; xx++) {
    uint8_t m = 0;
    for (dy = -R; dy <= R; dy++)
     for (dx = -R; dx <= R; dx++) {
      int32_t sx = xx - pad + dx, sy = yy - pad + dy;
      if ((uint64_t)(dx * 8) * (uint64_t)(dx * 8) + (uint64_t)(dy * 8) * (uint64_t)(dy * 8) > (uint64_t)r8 * r8) continue;
      if (sx >= 0 && sy >= 0 && sx < sw && sy < sh && src[sy * sw + sx] > m) m = src[sy * sw + sx];
     }
    bad += dst[yy * dw + xx] != m;
   }
  if (bad) printf("FAIL dilate r8 %u %dx%d pad %d: %d pixels\n", r8, sw, sh, pad, bad);
  CHECK(!bad);
  free(src); free(dst); free(tmp);
 }
 /* box blurs: each pass horizontal then vertical, zeros outside, sum * round(65536 / n) rounded */
 for (t = 0; t < 12; t++) {
  int32_t w = 1 + (int32_t)(lcg() % 70), h = 1 + (int32_t)(lcg() % 40), stride = w + (int32_t)(lcg() % 5), r[3], k, yy, xx, bad = 0;
  uint8_t *p = malloc((size_t)(stride * h)), *ref = malloc((size_t)(w * h)), *cp = malloc((size_t)(w * h));
  void *tmp = malloc(ST_BLUR_TMP(w, h));
  for (k = 0; k < 3; k++) r[k] = (int32_t)(lcg() % (t < 6 ? 4 : 66));
  if (t == 0) r[0] = r[1] = r[2] = 0;
  for (x = 0; x < (uint32_t)(stride * h); x++) p[x] = (uint8_t)(t & 1 ? (lcg() % 5 ? 0 : 255) : lcg());
  for (yy = 0; yy < h; yy++) memcpy(ref + yy * w, p + yy * stride, (size_t)w);
  for (k = 0; k < 3; k++) {
   int32_t q = r[k], n = 2 * q + 1, d;
   uint32_t inv = (65536u + (uint32_t)n / 2) / (uint32_t)n;
   if (!q) continue;
   for (yy = 0; yy < h; yy++) for (xx = 0; xx < w; xx++) {
    uint32_t sum = 0;
    for (d = -q; d <= q; d++) if (xx + d >= 0 && xx + d < w) sum += ref[yy * w + xx + d];
    cp[yy * w + xx] = (uint8_t)((sum * inv + 32768u) >> 16);
   }
   for (yy = 0; yy < h; yy++) for (xx = 0; xx < w; xx++) {
    uint32_t sum = 0;
    for (d = -q; d <= q; d++) if (yy + d >= 0 && yy + d < h) sum += cp[(yy + d) * w + xx];
    ref[yy * w + xx] = (uint8_t)((sum * inv + 32768u) >> 16);
   }
  }
  st_effect_blur(p, w, h, stride, r, 3, tmp);
  for (yy = 0; yy < h; yy++) for (xx = 0; xx < w; xx++) bad += p[yy * stride + xx] != ref[yy * w + xx];
  if (bad) printf("FAIL blur %dx%d radii %d %d %d: %d pixels\n", w, h, r[0], r[1], r[2], bad);
  CHECK(!bad);
  free(p); free(ref); free(cp); free(tmp);
 }
 /* Kovesi radii: known cases, then each result is at least as close to the variance as its
  * neighbours in the sequence (q,q,q) (q,q,q+1) (q,q+1,q+1) (q+1,q+1,q+1) ... */
 {
  int32_t r[3], v, m, best;
  st_effect_box_radii(6 * 256, r); CHECK(r[0] == 2 && r[1] == 2 && r[2] == 2);   /* three passes of radius 2 */
  st_effect_box_radii(2 * 256, r); CHECK(r[0] == 1 && r[1] == 1 && r[2] == 1);
  st_effect_box_radii(325, r); CHECK(r[0] == 0 && r[1] == 1 && r[2] == 1);       /* blur 2 px at half resolution */
  st_effect_box_radii(0, r); CHECK(!r[0] && !r[1] && !r[2]);
  st_effect_box_radii(-5, r); CHECK(!r[0] && !r[1] && !r[2]);
  for (v = 0; v <= 300 * 256; v += 97) {
   int32_t nx[3], pv[3], i, ok;
   st_effect_box_radii(v, r);
   memcpy(nx, r, sizeof nx); memcpy(pv, r, sizeof pv);
   for (i = 2; i > 0 && nx[i] != nx[0]; i--) {}
   nx[i]++;                                 /* next: the rightmost smallest radius + 1 */
   for (i = 0; i < 2 && pv[i] != pv[2]; i++) {}
   pv[i]--;                                 /* previous: the leftmost largest radius - 1 */
   m = abs(256 * (r[0] * (r[0] + 1) + r[1] * (r[1] + 1) + r[2] * (r[2] + 1)) / 3 - v);
   best = abs(256 * (nx[0] * (nx[0] + 1) + nx[1] * (nx[1] + 1) + nx[2] * (nx[2] + 1)) / 3 - v);
   ok = r[0] <= r[1] && r[1] <= r[2] && r[2] - r[0] <= 1 && m <= best + 1;
   if (pv[0] >= 0) ok &= m <= abs(256 * (pv[0] * (pv[0] + 1) + pv[1] * (pv[1] + 1) + pv[2] * (pv[2] + 1)) / 3 - v) + 1;
   if (!ok) printf("FAIL box radii for %d/256: %d %d %d\n", v, r[0], r[1], r[2]);
   CHECK(ok);
  }
 }
}

/* outline masks derived in the cache: the dilated coverage of the plain glyph, grown by the
 * radius and softness, positioned by them; plain glyphs (styled) keep no span tables */
static void test_gcache_effects(void) {
 struct st_heap h = {4u << 20, 0, 0};
 struct st_gcache c;
 struct fake_face ff;
 struct st_font a = {1, 0, &fake_ops, &ff};
 const struct st_glyph *g, *o, *o2, *sp;
 uint32_t calls;
 memset(&ff, 0, sizeof ff);
 CHECK(st_gcache_init(&c, &h, 1u << 20) == 0);
 st_gcache_begin(&c);
 CHECK(st_gcache_get(&c, &a, 'A', 30, ST_GLYPH_PLAIN, &g) == 0 && !g->cidx && !g->ridx);
 calls = ff.calls;
 CHECK(st_gcache_get(&c, &a, 'A', 30, ST_GLYPH_PLAIN | ST_GLYPH_EFFECT(16, 0), &o) == 0 && ff.calls == calls);   /* from the cached glyph */
 CHECK(o->width == g->width + 4 && o->rows == g->rows + 4 && o->left == g->left - 2 && o->top == g->top + 2 && o->advance == g->advance);
 {
  int32_t yy, xx, ok = 1;   /* every pixel of the mask is at least the coverage under it */
  for (yy = 0; yy < g->rows; yy++) for (xx = 0; xx < g->width; xx++) ok &= o->bits[(yy + 2) * o->width + xx + 2] >= g->bits[yy * g->width + xx];
  CHECK(ok);
 }
 CHECK(st_gcache_get(&c, &a, 'A', 30, ST_GLYPH_PLAIN | ST_GLYPH_EFFECT(16, 8), &o2) == 0 && o2 != o);   /* softness 1 px: padding 2 + 2 */
 CHECK(o2->width == g->width + 8 && o2->left == g->left - 4);
 CHECK(st_gcache_get(&c, &a, 'A', 30, ST_GLYPH_PLAIN | ST_GLYPH_EFFECT(16, 0), &o2) == 0 && o2 == o);   /* cached */
 ff.bad = 3;   /* a base the backend cannot give: the derived mask fails the same way */
 CHECK(st_gcache_get(&c, &a, 'B', 30, ST_GLYPH_PLAIN | ST_GLYPH_EFFECT(16, 0), &sp) == UB_ST_EBACKEND);
 ff.bad = 0;
 st_gcache_release(&c);
 CHECK(h.used == 0);
}

/* st_styled_layout with the synthetic font (fixed advances: 'a' 20, 'b' 21, 'c' 22, ' ' 35
 * px): wrap at a blank that does not fit, a character the font cannot render, format
 * characters, blanks only, balanced wrap beyond the line cap */
static struct ub_st_rect styled_region(struct st_heap *h, struct st_gcache *c, const struct st_font *const *fl, const char *text,
                                       const struct st_styled_params *p, int *rc) {
 struct st_styled_cues q;
 struct st_styled *s = 0;
 struct ub_st_rect r;
 memset(&r, 0, sizeof r);
 q.n = 1; q.text[0] = (const uint8_t *)text; q.bytes[0] = (uint32_t)strlen(text);
 st_gcache_begin(c);
 *rc = st_styled_layout(h, c, fl, 1, &q, p, &s);
 if (s) { r = *st_styled_regions(s); st_styled_free(s); }
 return r;
}
static void test_styled_layout(void) {
 struct st_heap h = {4u << 20, 0, 0};
 struct st_gcache c;
 struct fake_face ff;
 struct st_font a = {1, 0, &fake_ops, &ff};
 const struct st_font *fl[1];
 struct st_styled_params p;
 struct ub_st_rect r1, r2;
 char many[400];
 int rc, rc2, i;
 fl[0] = &a;
 memset(&ff, 0, sizeof ff);
 CHECK(st_gcache_init(&c, &h, 1u << 20) == 0);
 memset(&p, 0, sizeof p);
 p.canvas_w = 1920; p.canvas_h = 1080; p.pic.w = 1920; p.pic.h = 1080; p.ppem = 30; p.gflags = ST_GLYPH_PLAIN; p.anchor = 2;
 p.align = 1; p.max_lines = ST_CLASSIC_MAX_LINES; p.line_pct = 100; p.max_w = 158; p.fill = 0xFFFFFFFFu; p.level = 255;
 /* "aaa bbb" is exactly 158 px: the blank after it does not fit, the line keeps "bbb" */
 r1 = styled_region(&h, &c, fl, "aaa bbb ccc", &p, &rc);
 r2 = styled_region(&h, &c, fl, "aaa bbb\nccc", &p, &rc2);
 CHECK(!rc && !rc2 && r1.w == r2.w && r1.h == r2.h && r1.x == r2.x && r1.y == r2.y);
 /* a character the font cannot render: the layout fails (the caller shows Classic) */
 styled_region(&h, &c, fl, "a\xEF\xBF\xBF", &p, &rc);
 CHECK(rc == UB_ST_EBACKEND);
 /* zero-width and format characters take no room; blanks only show nothing */
 r1 = styled_region(&h, &c, fl, "ab", &p, &rc);
 r2 = styled_region(&h, &c, fl, "a\xE2\x80\x8B\xC2\xAD" "b", &p, &rc2);
 CHECK(!rc && !rc2 && r1.w == r2.w && r1.x == r2.x);
 p.box_on = 1; p.box_block = 1; p.box = 0xFF000000u; p.pad_x = p.pad_y = 10;
 r1 = styled_region(&h, &c, fl, "   \n ", &p, &rc);
 CHECK(!rc && r1.w == 0);
 p.box_on = 0;
 /* balanced wrap of more lines than the cap keeps a sensible width */
 for (i = 0; i < 100; i++) memcpy(many + 3 * i, "aa ", 3);
 many[300] = 0;
 p.max_w = 300;
 r1 = styled_region(&h, &c, fl, many, &p, &rc);
 p.wrap = 1;
 r2 = styled_region(&h, &c, fl, many, &p, &rc2);
 CHECK(!rc && !rc2 && r2.w * 2 >= r1.w && r2.h == r1.h);
 st_gcache_release(&c);
 CHECK(h.used == 0);
}

/* direct Classic draws with absurd line sizes and clear rectangles */
/* Classic's font chain: [0] for what it has, else the first fallback that has the code
 * point, else [0] (native's .notdef); a chain of one is [0] always. The layout and the
 * draw take each glyph from the font picked (cache entries per font id). */
static void test_classic_chain(void) {
 struct st_heap h = {4u << 20, 0, 0};
 struct st_gcache c;
 struct fake_face fl, fk;
 struct st_font lat = {1, 0, &latin_ops, &fl}, cjk = {2, 0, &cjk_ops, &fk};
 struct st_fchain one, two, bad;
 struct st_classic_frame f;
 static const struct st_classic_attrs at = {0, 0, 0, 122, 1};
 static const struct st_classic_paint paint = {0xFFFFFFu, 0};
 uint32_t *px = calloc(1920u * 1080u, 4);
 struct ub_st_surface sf = {sizeof sf, (uint8_t *)px, 1920 * 4, 1920, 1080, UB_ST_FORMAT_ARGB32};
 struct ub_st_rect bb;
 static const char mixed[] = "Ab \xe4\xbd\xa0\xe5\xa5\xbd \xe9\xbf\xbf";   /* "Ab", U+4F60 U+597D, U+9FFF (no font has it) */
 memset(&fl, 0, sizeof fl); memset(&fk, 0, sizeof fk);
 CHECK(px && st_gcache_init(&c, &h, 1u << 20) == 0);
 one.n = 1; one.f[0] = &lat;
 two.n = 2; two.f[0] = &lat; two.f[1] = &cjk;
 {
  uint32_t a = 'A', b = 0x4F60, z = 0x9FFF, w = 0x4F60;
  CHECK(st_fchain_pick(&two, &a) == &lat && st_fchain_pick(&two, &b) == &cjk && st_fchain_pick(&two, &z) == &lat);
  CHECK(st_fchain_pick(&one, &w) == &lat && a == 'A' && b == 0x4F60 && z == 0x9FFF && w == 0x4F60);
 }
 {  /* no font has it: its well-known equivalent from the font that has that (U+30FB as U+00B7,
     fullwidth A as A, the wave dash through the fullwidth tilde to the tilde); none: unchanged */
  uint32_t dot = 0x30FB, half = 0xFF65, fa = 0xFF21, wave = 0x301C, none = 0x9FFF, dot2 = 0x30FB;
  CHECK(st_fchain_pick(&one, &dot) == &lat && dot == 0xB7);        /* the Latin face has no U+30FB (>= 0x3000), but U+00B7 */
  CHECK(st_fchain_pick(&one, &half) == &lat && half == 0xB7);      /* two steps: U+FF65 -> U+30FB -> U+00B7 */
  CHECK(st_fchain_pick(&one, &fa) == &lat && fa == 'A');
  CHECK(st_fchain_pick(&one, &wave) == &lat && wave == '~');       /* through U+FF5E */
  CHECK(st_fchain_pick(&two, &dot2) == &cjk && dot2 == 0x30FB);    /* a font has it: never substituted */
  CHECK(st_fchain_pick(&two, &none) == &lat && none == 0x9FFF);    /* nothing has it, no equivalent: unchanged */
  CHECK(st_compat_sub(0x30FB) == 0xB7 && st_compat_sub(0xFF01) == '!' && st_compat_sub(0xFF5E) == '~' && st_compat_sub(0x301C) == 0xFF5E &&
        st_compat_sub(0x3000) == ' ' && st_compat_sub('A') == 0);
 }
 /* the layout and the draw rasterize each glyph with its own font */
 CHECK(st_classic_layout(&h, &c, &two, (const uint8_t *)mixed, sizeof mixed - 1, &at, &f) == 0 && f.n == 1);
 CHECK(fk.calls == 2 && fl.calls == 4);                     /* CJK: 2 glyphs; Latin face: A, b, space, U+9FFF */
 CHECK(st_classic_draw(&c, &two, f.ppem, f.line, f.n, &paint, 211, 644, &sf, 0, &bb) == 0 && bb.w > 0);
 CHECK(fk.calls == 2 && fl.calls == 4);                     /* the draw takes them from the cache */
 st_classic_frame_release(&h, &f);
 /* a chain of one: every glyph from [0] */
 fl.calls = fk.calls = 0;
 CHECK(st_classic_layout(&h, &c, &one, (const uint8_t *)mixed, sizeof mixed - 1, &at, &f) == 0);
 CHECK(fk.calls == 0 && fl.calls == 2);                     /* U+4F60, U+597D now from the Latin face (new entries) */
 st_classic_frame_release(&h, &f);
 /* refused: no chain, an empty one, too long, a hole */
 bad.n = 0; CHECK(st_classic_layout(&h, &c, &bad, (const uint8_t *)"x", 1, &at, &f) == UB_ST_EINVAL);
 bad = two; bad.n = ST_CLASSIC_FONTS + 1; CHECK(st_classic_layout(&h, &c, &bad, (const uint8_t *)"x", 1, &at, &f) == UB_ST_EINVAL);
 bad = two; bad.f[1] = 0; CHECK(st_classic_draw(&c, &bad, 40, f.line, 0, &paint, 0, 0, &sf, 0, &bb) == UB_ST_EINVAL);
 CHECK(st_classic_layout(&h, &c, 0, (const uint8_t *)"x", 1, &at, &f) == UB_ST_EINVAL);
 st_gcache_release(&c);
 free(px);
}
static void test_classic_draw_bounds(void) {
 struct st_heap h = {4u << 20, 0, 0};
 struct st_gcache c;
 struct fake_face ff;
 struct st_font a = {1, 0, &fake_ops, &ff};
 uint32_t *px = calloc(64 * 64, 4);
 struct ub_st_surface sf = {sizeof sf, (uint8_t *)px, 64 * 4, 64, 64, UB_ST_FORMAT_ARGB32};
 static const struct st_classic_paint paint = {0xD9D9D9u, 0};
 static const uint8_t empty[4000];
 struct st_classic_line one = {empty, 4000, 30, 0}, two[2] = {{empty, 0x80000000u, 30, 0}, {empty, 0x80000000u, 40, 0}};
 struct ub_st_rect bb, far = {INT32_MAX - 10, INT32_MAX - 10, 1000, 1000}, all = {-10, -10, INT32_MAX, INT32_MAX};
 struct st_fchain ca;
 ca.n = 1; ca.f[0] = &a;
 memset(&ff, 0, sizeof ff);
 CHECK(st_gcache_init(&c, &h, 1u << 20) == 0);
 /* a line counts at most ST_CLASSIC_LINE_GLYPHS glyphs of working memory, whatever its bytes */
 CHECK(st_classic_draw(&c, &ca, 40, &one, 1, &paint, 0, 0, &sf, 0, &bb) == 0);
 CHECK(c.scratch_bytes <= (size_t)ST_CLASSIC_LINE_GLYPHS * 16u);
 CHECK(st_classic_draw(&c, &ca, 40, two, 2, &paint, 0, 0, &sf, 0, &bb) == 0 && c.scratch_bytes >= 2u * 12u);
 /* clear rectangles at the ends of the int32 range: clipped without overflow */
 px[0] = 7;
 CHECK(st_classic_draw(&c, &ca, 40, &one, 1, &paint, 0, 0, &sf, &far, &bb) == 0 && bb.w == 0 && px[0] == 7);
 CHECK(st_classic_draw(&c, &ca, 40, &one, 1, &paint, 0, 0, &sf, &all, &bb) == 0 && bb.x == 0 && bb.y == 0 && bb.w == 64 && bb.h == 64 && px[0] == 0);
 st_gcache_release(&c);
 free(px);
 CHECK(h.used == 0);
}

/* the SRT reader's and the recogniser's named cases (srt_cases.h) */
static void test_srt_cases(void) {
 char why[160];
 uint32_t i;
 srt_cases_raw();
 for (i = 0; i < sizeof srt_cases / sizeof *srt_cases; i++)
  if (srt_case_run(&srt_cases[i], why, sizeof why)) { fails++; printf("FAIL %s: %s\n", srt_cases[i].name, why); }
 {
  const struct srt_case raw[] = {
   {"sniff_f1_file", 0, 0, srt_f1, sizeof srt_f1 - 1, 2, -1, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
   {"sniff_f2_file", 0, 0, srt_f2, sizeof srt_f2, 2, -1, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
   {"sniff_srt_long_first", 0, 0, srt_f2r, srt_f2r_n, 1, 2, {{1000, 1, 0, "10:30:00: dialogue"}, {3000, 2, 0, "Next"}}, 0, 0, 0, 0, 0},
   {"sniff_feff_utf32le", 0, 0, srt_u32le, srt_u32_n, 1, 1, {{1000, 0, 0, "A"}}, 0, 0, 0, 0, 0},
   {"sniff_feff_utf32be", 0, 0, srt_u32be, srt_u32_n, 1, 1, {{1000, 0, 0, "A"}}, 0, 0, 0, 0, 0},
   /* R-ORPH-T: the odd byte's lone U+FFFD is a block in no cue without a timing-shaped line: orphan, not skipped */
   {"orphan_t44b_odd_byte", 0, 0, srt_t44b, 0, 1, 1, {{1000, 1, 0, "A"}}, 0, 0, 0, 0, 1},
  };
  struct srt_case rr[sizeof raw / sizeof *raw];
  memcpy(rr, raw, sizeof raw);
  rr[sizeof rr / sizeof *rr - 1].raw_n = srt_t44b_n;   /* known only after srt_cases_raw() */
  for (i = 0; i < sizeof rr / sizeof *rr; i++)
   if (srt_case_run(&rr[i], why, sizeof why)) { fails++; printf("FAIL %s: %s\n", rr[i].name, why); }
 }
}

/* the recogniser at its bounds (a line cut at UB_ST_SNIFF_LINE units, NULs, every unit layout,
 * EF BB BF in an 8-bit file) and two accepted residuals of the reader, pinned */
static uint8_t bnd[4][1200];
static uint32_t bnd_units(uint8_t *o, const char *s, uint32_t size, int big) {   /* ASCII s as units */
 uint32_t n = 0, k;
 for (; *s; s++) for (k = 0; k < size; k++) o[n++] = (uint8_t)(k == (big ? size - 1 : 0) ? *s : 0);
 return n;
}
static void test_srt_bounds(void) {
 char why[160];
 uint32_t n, i;
 /* F1: a TMPlayer line (227 leading blanks) whose first 256 units end inside an SRT-looking end
    time "...02.1" (it goes on "234"): its start settles nothing, the next line decides */
 n = 0; memset(bnd[0], ' ', 227); n = 227;
 n += (uint32_t)sprintf((char *)bnd[0] + n, "00:00:01:000 --> 00:00:02.1234 x\n00:00:05:next\n");
 CHECK(ub_st_sniff(bnd[0], n, 1) == UB_ST_FORMAT_TMPLAYER);
 /* F1: a ':'-millisecond SRT timing line whose end time is past unit 256: not TMPlayer */
 memset(bnd[1], ' ', 240); n = 240;
 n += (uint32_t)sprintf((char *)bnd[1] + n, "00:00:01:000 --> 00:00:02:000\nraz\n\n00:00:03:000 --> 00:00:04:000\ndwa\n");
 CHECK(ub_st_sniff(bnd[1], n, 1) == UB_ST_FORMAT_SRT);
 /* the 256-unit bound: a TMPlayer line of 256 and of 257 units; text past unit 64 in a cut line */
 memset(bnd[2], 'a', 300); memcpy(bnd[2], "00:00:01:", 9);
 bnd[2][256] = '\n'; CHECK(ub_st_sniff(bnd[2], 257, 1) == UB_ST_FORMAT_TMPLAYER);
 bnd[2][256] = 'a'; bnd[2][257] = '\n'; CHECK(ub_st_sniff(bnd[2], 258, 1) == UB_ST_FORMAT_TMPLAYER);
 memset(bnd[2], ' ', 300); memcpy(bnd[2] + 60, "00:00:01:x\n", 11);
 CHECK(ub_st_sniff(bnd[2], 71, 1) == UB_ST_FORMAT_TMPLAYER);               /* text at unit 70, the line whole */
 memset(bnd[2] + 70, 'a', 229); bnd[2][299] = '\n';
 CHECK(ub_st_sniff(bnd[2], 300, 1) == UB_ST_FORMAT_NONE);                  /* the same line cut: unsettled */
 /* F2: EF BB BF is a U+FEFF only in UTF-8; in a CP1252 file it is three letters before a time */
 n = (uint32_t)sprintf((char *)bnd[3], "Caf\xE9\n\xEF\xBB\xBF" "00:00:01: Preamble\n\n1\n00:00:02,000 --> 00:00:03,000\nCaf\xE9\n");
 CHECK(ub_st_sniff(bnd[3], n, 1) == UB_ST_FORMAT_SRT);
 n = (uint32_t)sprintf((char *)bnd[3], "x\n\xEF\xBB\xBF" "00:00:01,000 --> 00:00:02,000\nA\n");
 CHECK(ub_st_sniff(bnd[3], n, 1) == UB_ST_FORMAT_SRT);                     /* UTF-8: dropped */
 n = (uint32_t)sprintf((char *)bnd[3], "x\n\xEF\xBB\xBF" "00:00:01:A\n");
 CHECK(ub_st_sniff(bnd[3], n, 1) == UB_ST_FORMAT_TMPLAYER);
 /* NULs inside a line are dropped on both sides; UTF-16BE BOM, BOM-less UTF-16LE: the same file */
 {
  static const char nul[] = "1\n00:00:01,000 -->\0 00:00:02,000\nA\0B\n";
  const char *src = "1\n00:00:01,000 --> 00:00:02,000\nZwei\n";
  const struct srt_case c[] = {
   {"bounds_nul", 0, 0, (const uint8_t *)nul, sizeof nul - 1, 1, 1, {{1000, 1, 0, "AB"}}, 0, 0, 0, 0, 0},
   {"bounds_u16be_bom", 0, 0, bnd[0], 0, 1, 1, {{1000, 1, 0, "Zwei"}}, 0, 0, 0, 0, 0},
   {"bounds_u16le_nobom", 0, 0, bnd[1], 0, 1, 1, {{1000, 1, 0, "Zwei"}}, 0, 0, 0, 0, 0},
   /* residual F4 (R1): an untimed note after an empty cue's blank is that cue's text */
   {"residual_r1_footer", 0, 0, (const uint8_t *)"1\n00:00:01,000 --> 00:00:02,000\n\nSubtitles by X\n", 46, 1, 1,
    {{1000, 1, 0, "Subtitles by X"}}, 0, 0, 0, 0, 0},
   /* residual F3 (D-NUM): a marked number right before an unnumbered timing line is its number */
   {"residual_dnum_marker", 0, 0, (const uint8_t *)"1\n00:00:01,000 --> 00:00:02,000\nCount\n\xEF\xBB\xBF" "42\n00:00:03,000 --> 00:00:04,000\nB\n", 76, 1, 2,
    {{1000, 1, 0, "Count"}, {3000, 42, 0, "B"}}, 0, 0, 0, 0, 0},
  };
  struct srt_case cc[sizeof c / sizeof *c];
  memcpy(cc, c, sizeof c);
  bnd[0][0] = 0xFE; bnd[0][1] = 0xFF; cc[1].raw_n = 2 + bnd_units(bnd[0] + 2, src, 2, 1);
  cc[2].raw_n = bnd_units(bnd[1], src, 2, 0);
  cc[3].raw_n = (uint32_t)strlen((const char *)cc[3].raw); cc[4].raw_n = (uint32_t)strlen((const char *)cc[4].raw);
  for (i = 0; i < sizeof cc / sizeof *cc; i++)
   if (srt_case_run(&cc[i], why, sizeof why)) { fails++; printf("FAIL %s: %s\n", cc[i].name, why); }
 }
}

int main(void) {
 test_srt_cases();
 test_srt_bounds();
 test_encodings();
 test_detect();
 test_parse_memory();
 test_srt_losses();
 test_passes_agree();
 test_tmplayer();
 test_sniff();
 test_srt();
 test_tags();
 test_utf32_bom();
 test_detect_more();
 test_tags_more();
 test_round26_6();
 test_cp2_minors();
 test_gcache();
 test_gcache_work();
 test_classic_draw_bounds();
 test_detect_pages();
 test_classic_chain();
 test_effects();
 test_gcache_effects();
 test_styled_layout();
 test_srt_edges();
 test_heap_guards();
 test_fuzz();
 if (fails) { printf("subtext_test FAILED (%d)\n", fails); return 1; }
 printf("subtext_test passed (fuzz %d)\n", ST_FUZZ_ITERS);
 return 0;
}
