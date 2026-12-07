/* The SRT reader's and the recogniser's named cases: files built from a small alphabet of lines
 * (each symbol one line, its times and text unique to its position) in one of seven layouts,
 * plus a few files written out byte for byte. Each case states what the reader must give: the
 * recogniser's answer, the cues (start, number, text) and the report's counters. The rule they
 * check: structure comes only from valid timing lines (and the number and blank rules that hang
 * on one); every other line inside a cue is that cue's text, whatever it looks like; a line
 * shaped like timing only counts (bad_timing). Included by subtext_test.c. */
#ifndef SRT_CASES_H
#define SRT_CASES_H
#include "lib/subtext/src/st_internal.h"
#include "lib/subtext/include/ub_subtext_sniff.h"
#include <stdio.h>
#include <string.h>

/* Symbols at position i (a = 2i+1, b = 2i+2 seconds; ',' or, in layout 4, ':' before ms):
 *   V  a valid timing line            A  "a,000 -> b,000"        M  "00:00a,000 --> ..."
 *   E  an en dash arrow "–>"          N  the number i+1          D  "1i:30 -> 11:30"
 *   H  "1i:30:00 -> 11:30:00"         F  "a,500 - i seconds later" (ms in dialogue)
 *   G  "a.500 → Replay i"             P  TMPlayer "a:pi"         Q  TMPlayer "a,1=> West i"
 *   Y  TMPlayer "a:" + 90 CJK + i     T  "ti"   B  blank   U  a U+FEFF alone
 *   O  "i+1." (a cue number written with a dot: text)
 *   C  a valid timing line padded with blanks to 8192 bytes, then "X" (cut by the reader)
 * Layouts: 0 UTF-8 LF; 1 UTF-8 BOM CRLF; 2 UTF-8 CR, no final line end; 3 UTF-16LE BOM CRLF;
 *   4 ':' before the milliseconds; 5 a U+FEFF before every number line; 6 UTF-16LE BOM LF
 *   with a U+FEFF before every V and P line. */
#define SRT_CASE_LINE (8192u + 64u)
#define SRT_CASE_SYMS 8
static char srt_case_line[SRT_CASE_SYMS][SRT_CASE_LINE];
static uint8_t srt_case_file[SRT_CASE_SYMS * (SRT_CASE_LINE + 8) * 2 + 16];

static void srt_case_render(char c, unsigned i, int lay, char *o) {
 unsigned a = 2 * i + 1, b = 2 * i + 2, k, n;
 char ms = lay == 4 ? ':' : ',';
 const char *feff = "\xEF\xBB\xBF";
 o[0] = 0;
 if (lay == 6 && (c == 'V' || c == 'P')) strcpy(o, feff);
 o += strlen(o);
 switch (c) {
 case 'V': sprintf(o, "00:00:%02u%c000 --> 00:00:%02u%c000", a, ms, b, ms); break;
 case 'A': sprintf(o, "00:00:%02u%c000 -> 00:00:%02u%c000", a, ms, b, ms); break;
 case 'M': sprintf(o, "00:00%02u%c000 --> 00:00:%02u%c000", a, ms, b, ms); break;
 case 'E': sprintf(o, "00:00:%02u%c000 \xE2\x80\x93> 00:00:%02u%c000", a, ms, b, ms); break;
 case 'N': sprintf(o, "%s%u", lay == 5 ? feff : "", i + 1); break;
 case 'D': sprintf(o, "%u:30 -> 11:30", 10 + i); break;
 case 'H': sprintf(o, "%u:30:00 -> 11:30:00", 10 + i); break;
 case 'F': sprintf(o, "00:00:%02u,500 - %u seconds later", a, i); break;
 case 'G': sprintf(o, "00:00:%02u.500 \xE2\x86\x92 Replay %u", a, i); break;
 case 'P': sprintf(o, "00:00:%02u:p%u", a, i); break;
 case 'Q': sprintf(o, "00:00:%02u,1=> West %u", a, i); break;
 case 'Y':
  n = (unsigned)sprintf(o, "00:00:%02u:", a);
  for (k = 0; k < 90; k++, n += 3) memcpy(o + n, "\xE6\xBC\xA2", 3);
  sprintf(o + n, "%u", i);
  break;
 case 'T': sprintf(o, "t%u", i); break;
 case 'O': sprintf(o, "%u.", i + 1); break;
 case 'U': strcpy(o, feff); break;
 case 'C':
  n = (unsigned)sprintf(o, "00:00:%02u%c000 --> 00:00:%02u%c000", a, ms, b, ms);
  memset(o + n, ' ', 8192 - n); o[8192] = 'X'; o[8193] = 0;
  break;
 default: break;                                   /* B: blank */
 }
}
/* the file of syms in layout lay; its size */
static uint32_t srt_case_build(const char *syms, int lay) {
 static uint8_t u8[sizeof srt_case_file];
 const char *eol = lay == 1 || lay == 3 ? "\r\n" : lay == 2 ? "\r" : "\n";
 uint32_t k = (uint32_t)strlen(syms), i, n = 0, m = 0;
 if (lay == 1) { memcpy(u8, "\xEF\xBB\xBF", 3); n = 3; }
 for (i = 0; i < k && i < SRT_CASE_SYMS; i++) {
  srt_case_render(syms[i], i, lay, srt_case_line[i]);
  memcpy(u8 + n, srt_case_line[i], strlen(srt_case_line[i])); n += (uint32_t)strlen(srt_case_line[i]);
  if (lay == 2 && i + 1 == k) break;               /* no final line end */
  memcpy(u8 + n, eol, strlen(eol)); n += (uint32_t)strlen(eol);
 }
 if (lay != 3 && lay != 6) { memcpy(srt_case_file, u8, n); return n; }
 srt_case_file[m++] = 0xFF; srt_case_file[m++] = 0xFE;   /* UTF-16LE: the text is BMP only */
 for (i = 0; i < n;) {
  uint32_t c = u8[i];
  if (c >= 0xE0) { c = (c & 0x0F) << 12 | (u8[i + 1] & 0x3Fu) << 6 | (u8[i + 2] & 0x3Fu); i += 3; }
  else if (c >= 0xC0) { c = (c & 0x1F) << 6 | (u8[i + 1] & 0x3Fu); i += 2; }
  else i++;
  srt_case_file[m++] = (uint8_t)c; srt_case_file[m++] = (uint8_t)(c >> 8);
 }
 return m;
}
/* a cue's expected text from line positions ("1.2.3"; a final '~' keeps what fits in 4096
 * bytes), each line as the reader keeps it (a leading U+FEFF and trailing blanks dropped) */
static uint32_t srt_case_text(const char *pos, char *o) {
 uint32_t n = 0;
 while (*pos) {
  unsigned p = (unsigned)(*pos++ - '0');
  const char *l = srt_case_line[p];
  uint32_t len;
  if (!memcmp(l, "\xEF\xBB\xBF", 3)) l += 3;
  len = (uint32_t)strlen(l);
  while (len && (l[len - 1] == ' ' || l[len - 1] == '\t')) len--;
  if (len > 8192) len = 8192;                      /* the reader's cut, then the cue's limit */
  if (n) o[n++] = '\n';
  if (*pos == '~') { pos++; len = 4096 - n; }
  memcpy(o + n, l, len); n += len;
  if (*pos == '.') pos++;
 }
 return n;
}

struct srt_case_cue { int32_t start_ms; uint32_t number; const char *pos; const char *text; };
struct srt_case {
 const char *name, *syms; int lay;                  /* syms, or raw bytes below */
 const uint8_t *raw; uint32_t raw_n;
 uint32_t sniff;                                    /* ub_st_sniff's own answer */
 int cues;                                          /* -1: the file is not read as SRT here */
 struct srt_case_cue cue[3];
 int skipped, bad, empty, limit;
 int orphan;                                        /* ABI 1.7: blocks in no cue without a timing-shaped line */
};

/* 0 when the case holds, else 1 with the reason in why */
static int srt_case_run(const struct srt_case *c, char *why, size_t wn) {
 static const struct st_parse_limits lim = {200000, 4096, 16, 8192};
 static char want[16384];
 struct st_heap h = {1u << 26, 0, 0};
 struct ub_st_subs s;
 const uint8_t *in = c->raw;
 uint32_t n = c->raw_n, enc, conf, bom, sn, i;
 int rc, bad = 0;
 if (!in) { n = srt_case_build(c->syms, c->lay); in = srt_case_file; }
 sn = n ? ub_st_sniff(in, n, 1) : UB_ST_FORMAT_NONE;
 if (sn != c->sniff) { snprintf(why, wn, "recogniser %u, want %u", sn, c->sniff); return 1; }
 if (c->cues < 0) return 0;
 enc = st_detect(in, n, 0, &conf, &bom);
 memset(&s, 0, sizeof s);
 rc = st_subs_build(&h, UB_ST_FORMAT_SRT, in + bom, n - bom, enc, &lim, &s);
 if (!rc && (rc = st_subs_index(&s))) st_subs_release(&s);
 if (rc) { snprintf(why, wn, "rc %d", rc); return 1; }
 if ((int)s.n != c->cues) { snprintf(why, wn, "%u cues, want %d", s.n, c->cues); bad = 1; }
 for (i = 0; !bad && i < s.n; i++) {
  const struct srt_case_cue *w = &c->cue[i];
  uint32_t wl = w->text ? (uint32_t)strlen(w->text) : srt_case_text(w->pos, want);
  const char *wt = w->text ? w->text : want;
  if (s.cue[i].start90k != (int64_t)w->start_ms * 90 || s.cue[i].number != w->number || s.cue[i].bytes != wl ||
      memcmp(s.text + s.cue[i].text, wt, wl)) {
   snprintf(why, wn, "cue %u: %lld ms, number %u, %u bytes \"%.40s\"", i, (long long)(s.cue[i].start90k / 90), s.cue[i].number,
            s.cue[i].bytes, (const char *)s.text + s.cue[i].text);
   bad = 1;
  }
 }
 if (!bad && ((int)s.report.skipped != c->skipped || (int)s.report.bad_timing != c->bad || (int)s.report.empty != c->empty ||
              (int)s.report.limit_hits != c->limit || (int)s.report.orphan != c->orphan)) {
  snprintf(why, wn, "skipped %u bad %u empty %u limit %u orphan %u, want %d %d %d %d %d", s.report.skipped, s.report.bad_timing,
           s.report.empty, s.report.limit_hits, s.report.orphan, c->skipped, c->bad, c->empty, c->limit, c->orphan);
  bad = 1;
 }
 st_subs_release(&s);
 if (h.used) { snprintf(why, wn, "heap %u left", h.used); bad = 1; }
 return bad;
}

/* raw files: earlier recogniser probes and the long-line cases of the recogniser */
static const uint8_t srt_f1[] = "00:00:01,1=> West\n00:00:01,2=East\n00:00:03,1=Next\n";
static uint8_t srt_f2[2 + 2 * (9 + 83 + 1)], srt_f2r[2 + 2 * 400], srt_u32le[4 + 4 * 64], srt_u32be[4 + 4 * 64];
static uint32_t srt_f2r_n, srt_u32_n, srt_t44b_n;
static uint8_t srt_t44b[2 + 2 * 64 + 1];
static void srt_cases_raw(void) {
 const char *pre = "00:00:01:", *srt = "1\n00:00:01,000 --> 00:00:02,000 ", *rest = "\n10:30:00: dialogue\n\n2\n00:00:03,000 --> 00:00:04,000\nNext\n";
 const char *u32 = "\xEF\xBB\xBF" "00:00:01,000 --> 00:00:02,000\nA\n";
 const char *t44b = "1\n00:00:01,000 --> 00:00:02,000\nA\n\n";
 uint32_t n = 0, i, c;
 srt_f2[n++] = 0xFF; srt_f2[n++] = 0xFE;           /* UTF-16LE: "00:00:01:" and 83 x U+6F22 */
 for (i = 0; pre[i]; i++) { srt_f2[n++] = (uint8_t)pre[i]; srt_f2[n++] = 0; }
 for (i = 0; i < 83; i++) { srt_f2[n++] = 0x22; srt_f2[n++] = 0x6F; }
 srt_f2[n++] = '\n'; srt_f2[n++] = 0;
 n = 0; srt_f2r[n++] = 0xFF; srt_f2r[n++] = 0xFE;  /* UTF-16LE SRT: 240 x U+6F22 after the end time */
 for (i = 0; srt[i]; i++) { srt_f2r[n++] = (uint8_t)srt[i]; srt_f2r[n++] = 0; }
 for (i = 0; i < 240; i++) { srt_f2r[n++] = 0x22; srt_f2r[n++] = 0x6F; }
 for (i = 0; rest[i]; i++) { srt_f2r[n++] = (uint8_t)rest[i]; srt_f2r[n++] = 0; }
 srt_f2r_n = n;
 n = 0;                                            /* UTF-32 by BOM, a U+FEFF before the timing line */
 memcpy(srt_u32le, "\xFF\xFE\0\0", 4); memcpy(srt_u32be, "\0\0\xFE\xFF", 4); n = 4;
 for (i = 0; u32[i]; n += 4) {
  c = (uint8_t)u32[i];
  if (c == 0xEF) { c = 0xFEFF; i += 3; } else i++;
  srt_u32le[n] = (uint8_t)c; srt_u32le[n + 1] = (uint8_t)(c >> 8); srt_u32le[n + 2] = 0; srt_u32le[n + 3] = 0;
  srt_u32be[n] = 0; srt_u32be[n + 1] = 0; srt_u32be[n + 2] = (uint8_t)(c >> 8); srt_u32be[n + 3] = (uint8_t)c;
 }
 srt_u32_n = n;
 n = 0; srt_t44b[n++] = 0xFF; srt_t44b[n++] = 0xFE;   /* gate T44b's shape: UTF-16LE SRT, then one odd byte (a lone
                                                     * U+FFFD after the last blank) */
 for (i = 0; t44b[i]; i++) { srt_t44b[n++] = (uint8_t)t44b[i]; srt_t44b[n++] = 0; }
 srt_t44b[n++] = 'A';
 srt_t44b_n = n;
}

#define SYM(name, syms, lay) name, syms, lay, 0, 0
static const struct srt_case srt_cases[] = {
 /* dialogue that looks like timing stays in its cue */
 {SYM("srt_dialogue_frac_dash", "VTFT", 0), 1, 1, {{1000, 0, "1.2.3", 0}}, 0, 0, 0, 0, 0},
 {SYM("srt_dialogue_frac_arrow", "VTGT", 0), 1, 1, {{1000, 0, "1.2.3", 0}}, 0, 1, 0, 0, 0},
 {SYM("srt_dialogue_time", "VTDT", 0), 1, 1, {{1000, 0, "1.2.3", 0}}, 0, 1, 0, 0, 0},
 {SYM("srt_dialogue_hms", "VTHT", 0), 1, 1, {{1000, 0, "1.2.3", 0}}, 0, 1, 0, 0, 0},
 /* a broken timing line with no blank line before it is the cue's text (D-GLUE), counted */
 {SYM("srt_glue_numbered", "VTNAT", 0), 1, 1, {{1000, 0, "1.2.3.4", 0}}, 0, 1, 0, 0, 0},
 {SYM("srt_glue_endash", "VTNET", 0), 1, 1, {{1000, 0, "1.2.3.4", 0}}, 0, 1, 0, 0, 0},
 /* after a blank line, or first in the file, it loses its cue, counted (D5) */
 {SYM("srt_broken_after_blank", "VTBNAT", 0), 1, 1, {{1000, 0, "1", 0}}, 1, 1, 0, 0, 0},
 {SYM("srt_broken_first", "NATBVT", 0), 1, 1, {{9000, 0, "5", 0}}, 1, 1, 0, 0, 0},
 {SYM("srt_title_then_broken", "TATBVT", 0), 1, 1, {{9000, 0, "5", 0}}, 1, 1, 0, 0, 0},
 /* text in no cue (R-ORPH-T, ABI 1.7): a block with a timing-shaped line was a cue (skipped); any other block
    is counted apart (orphan, no loss shown): a trailing note, numbers written "1.", a part marker; a lone
    number is neither */
 {SYM("srt_orphan_counted", "VTBT", 0), 1, 1, {{1000, 0, "1", 0}}, 0, 0, 0, 0, 1},
 {SYM("srt_orphan_dot_numbers", "VTBOVT", 0), 1, 2, {{1000, 0, "1", 0}, {9000, 0, "5", 0}}, 0, 0, 0, 0, 1},
 {SYM("srt_orphan_marker", "VTBTBVT", 0), 1, 2, {{1000, 0, "1", 0}, {11000, 0, "6", 0}}, 0, 0, 0, 0, 1},
 {SYM("srt_orphan_two_blocks", "VTBTBT", 0), 1, 1, {{1000, 0, "1", 0}}, 0, 0, 0, 0, 2},
 {SYM("srt_orphan_then_broken", "VTBTAT", 0), 1, 1, {{1000, 0, "1", 0}}, 1, 1, 0, 0, 0},   /* G3: line 2 of the block */
 {SYM("srt_orphan_broken_then_plain", "VTBATBT", 0), 1, 1, {{1000, 0, "1", 0}}, 1, 1, 0, 0, 1},
 {SYM("srt_orphan_number_in_block", "VTBTNAT", 0), 1, 1, {{1000, 0, "1", 0}}, 1, 1, 0, 0, 0},
 {SYM("srt_orphan_then_numbered", "VTBTNVT", 0), 1, 2, {{1000, 0, "1", 0}, {11000, 5, "6", 0}}, 0, 0, 0, 0, 1},
 {SYM("srt_orphan_numbers_only", "VTBNBVT", 0), 1, 2, {{1000, 0, "1", 0}, {11000, 0, "6", 0}}, 0, 0, 0, 0, 0},
 /* a blank line between a timing line and its first text does not end the cue (R1) */
 {SYM("srt_empty_attach", "VBT", 0), 1, 1, {{1000, 0, "2", 0}}, 0, 0, 0, 0, 0},
 {SYM("srt_empty_numeric", "VBNT", 0), 1, 1, {{1000, 0, "2.3", 0}}, 0, 0, 0, 0, 0},      /* a cut line */
 {SYM("srt_empty_broken", "VBAT", 0), 1, 1, {{1000, 0, "2.3", 0}}, 0, 1, 0, 0, 0},       /* D-R1 */
 /* U+FEFF: a marker-only record is no line; at a line start it is dropped */
 {SYM("srt_feff_only_line", "VTUT", 0), 1, 1, {{1000, 0, "1.3", 0}}, 0, 0, 0, 0, 0},
 {SYM("srt_feff_number", "VTNVT", 5), 1, 2, {{1000, 0, "1", 0}, {7000, 3, "4", 0}}, 0, 0, 0, 0, 0},
 {SYM("srt_feff_timing", "VTBVT", 6), 1, 2, {{1000, 0, "1", 0}, {7000, 0, "4", 0}}, 0, 0, 0, 0, 0},
 /* a cut line is text, never a timing line or a cue number's timing line */
 {SYM("srt_cut_is_text", "VTCT", 0), 1, 1, {{1000, 0, "1.2~", 0}}, 0, 0, 0, 3, 0},
 {SYM("srt_cut_first", "CA", 0), 0, 0, {{0, 0, 0, 0}}, 1, 1, 0, 1, 0},
 {SYM("srt_cut_after_number", "VTNCT", 0), 1, 1, {{1000, 0, "1.2.3~", 0}}, 0, 0, 0, 3, 0},
 /* a number belongs to the timing line right after it */
 {SYM("srt_number_once", "NVTVT", 0), 1, 2, {{3000, 1, "2", 0}, {7000, 0, "4", 0}}, 0, 0, 0, 0, 0},
 /* line ends, BOM, UTF-16: the same reading */
 {SYM("srt_variants_same_crlf", "VTNAT", 1), 1, 1, {{1000, 0, "1.2.3.4", 0}}, 0, 1, 0, 0, 0},
 {SYM("srt_variants_same_cr", "VTNAT", 2), 1, 1, {{1000, 0, "1.2.3.4", 0}}, 0, 1, 0, 0, 0},
 {SYM("srt_variants_same_u16", "VTNAT", 3), 1, 1, {{1000, 0, "1.2.3.4", 0}}, 0, 1, 0, 0, 0},
 /* the recogniser: valid lines only, no expansion, a long line's start (O2),
    U+FEFF at a line start dropped; ':' ms SRT with a broken first timing line stays TMPlayer */
 {SYM("sniff_tmp_arrow", "QPP", 0), 2, -1, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
 {SYM("sniff_tmp_wide_u16", "YT", 3), 2, -1, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
 {SYM("sniff_tmp_long_u8", "YT", 0), 2, -1, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
 {SYM("sniff_feff_srt", "V", 6), 1, 0, {{0, 0, 0, 0}}, 0, 0, 1, 0, 0},
 {SYM("sniff_feff_tmp", "PP", 6), 2, -1, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
 {SYM("sniff_colon_ms_broken", "ATBVT", 4), 2, -1, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
};
#undef SYM
#endif
