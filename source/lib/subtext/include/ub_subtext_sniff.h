/* The formats of a subtitle text file and their line grammars, shared byte for byte by
 * libubsubtext's parsers (lib/subtext/src/st_srt.c) and by whoever must know a file's
 * format without the library (a listing that shows a .txt only when it holds subtitles):
 * one recogniser, one grammar, so a file the list offers is a file the engine reads the
 * same way. Header only, no allocation, no library call; byte-oriented, every index checked
 * against its line.
 *
 * Formats (UB_ST_FORMAT_*):
 *   SRT       a timing line "h:mm:ss,mmm --> h:mm:ss,mmm" (ub_st_srt_timing);
 *   TMPLAYER  a line starting "h:mm:ss:" (stock ESL's form), "h:mm:ss=" or "h:mm:ss,N="
 *             (ub_st_tmp_time). Stock firmware (apl_meda_bdplay 1.82/1.85, identical .text):
 *             ub_esl_psr_sniff_format 0x2330c reads the first line of the first 0x800 bytes
 *             and calls it TMPlayer (type 4) for digits ":" digits ":" digits followed by
 *             ":" or "," (0x235b8, confirmed); its parser 0x2c9b0 / 0x2db7c (confirmed
 *             by decompilation) takes 1-2 hour digits, 2 minute and 2 second digits, then
 *             ":" text or ",1=" / ",2=" text. Helper also takes 1-2 digit minutes and
 *             seconds and "=" (TMPlayer+), and stays within those forms.
 * ub_st_sniff decides from the first UB_ST_SNIFF_BYTES of the file: the first line (blank
 * lines skipped) that is an SRT timing line or a TMPlayer line decides; none: NONE. Only
 * valid lines count: a line shaped like a broken timing line is no evidence (it is often
 * dialogue, and a TMPlayer line can look like one). The line is read as the SRT reader reads
 * it: NULs and a U+FEFF at its start dropped. A line longer than UB_ST_SNIFF_LINE units is
 * judged on its first UB_ST_SNIFF_LINE units: both grammars read only a line's start. The
 * line the bound cuts is not looked at. Encodings: UTF-8 and 8-bit pages as bytes, UTF-16
 * (BOM, or the BOM-less test of st_detect) and UTF-32 (BOM) a code unit at a time; the
 * grammars are ASCII, so a code unit above 0x7F is one byte no grammar accepts (nothing
 * expands, so the unit budget is the byte budget). */
#ifndef UB_SUBTEXT_SNIFF_H
#define UB_SUBTEXT_SNIFF_H
#include <stdint.h>

enum { UB_ST_FORMAT_NONE = 0, UB_ST_FORMAT_SRT = 1, UB_ST_FORMAT_TMPLAYER = 2 };
#define UB_ST_SNIFF_BYTES 4096u
#define UB_ST_SNIFF_LINE 256u    /* the units of a line the recogniser keeps and judges */
#define UB_ST_TMP_DEFAULT_MS 5000   /* a TMPlayer cue's end when no later line comes first (stock 0x2d3f8: start + 5 s) */

static inline int ub_st_digit(uint8_t c) { return c >= '0' && c <= '9'; }
/* min..max digits at s[*i], none after them; the value; 0 if not */
static inline int ub_st_digits(const uint8_t *s, uint32_t *i, uint32_t b, uint32_t min, uint32_t max, uint32_t *v) {
 uint32_t k = 0, x = 0;
 while (*i < b && ub_st_digit(s[*i]) && k < max) { x = x * 10 + (uint32_t)(s[*i] - '0'); (*i)++; k++; }
 if (k < min || (*i < b && ub_st_digit(s[*i]))) return 0;
 *v = x;
 return (int)k;
}
/* SRT time h:mm:ss[,.:]mmm (hours 1-3 digits, minutes and seconds 1-2, fraction 1-3) at
 * s[*i..b), blanks before it skipped: 90 kHz ticks, -1 if malformed; advances *i. */
static inline int64_t ub_st_srt_time(const uint8_t *s, uint32_t *i, uint32_t b) {
 uint32_t h, m, sec, ms = 0;
 int k;
 while (*i < b && s[*i] == ' ') (*i)++;
 if (!ub_st_digits(s, i, b, 1, 3, &h) || *i >= b || s[*i] != ':') return -1;
 (*i)++;
 if (!ub_st_digits(s, i, b, 1, 2, &m) || m > 59 || *i >= b || s[*i] != ':') return -1;
 (*i)++;
 if (!ub_st_digits(s, i, b, 1, 2, &sec) || sec > 59) return -1;
 if (*i < b && (s[*i] == ',' || s[*i] == '.' || s[*i] == ':')) {
  (*i)++;
  k = ub_st_digits(s, i, b, 1, 3, &ms);
  if (!k) return -1;
  if (k == 1) ms *= 100; else if (k == 2) ms *= 10;   /* fraction of a second */
 }
 return (((int64_t)h * 3600 + m * 60 + sec) * 1000 + ms) * 90;
}
/* An SRT timing line s[a..b): 1 and both times. Coordinates (X1:...) may follow the end
 * time after a blank; nothing may be glued to a time. */
static inline int ub_st_srt_timing(const uint8_t *s, uint32_t a, uint32_t b, int64_t *t0, int64_t *t1) {
 uint32_t i = a, arrow;
 for (arrow = a; arrow + 3 <= b; arrow++)
  if (s[arrow] == '-' && s[arrow + 1] == '-' && s[arrow + 2] == '>') break;
 if (arrow + 3 > b) return 0;
 *t0 = ub_st_srt_time(s, &i, arrow);
 while (i < arrow && s[i] == ' ') i++;
 if (*t0 < 0 || i != arrow) return 0;
 i = arrow + 3;
 *t1 = ub_st_srt_time(s, &i, b);
 return *t1 >= 0 && (i == b || s[i] == ' ' || s[i] == '\t');
}
/* A TMPlayer line s[a..b): blanks, h:m:s (hours 1-2 digits, minutes and seconds 1-2, at
 * most 59), then ":" or "=" or ",N=" (N 1-2 digits, the line number of the multi-line
 * form). 1, the start in 90 kHz ticks and *text, the index after the separator. */
static inline int ub_st_tmp_time(const uint8_t *s, uint32_t a, uint32_t b, int64_t *t, uint32_t *text) {
 uint32_t i = a, h, m, sec, nr;
 while (i < b && (s[i] == ' ' || s[i] == '\t')) i++;
 if (!ub_st_digits(s, &i, b, 1, 2, &h) || i >= b || s[i] != ':') return 0;
 i++;
 if (!ub_st_digits(s, &i, b, 1, 2, &m) || m > 59 || i >= b || s[i] != ':') return 0;
 i++;
 if (!ub_st_digits(s, &i, b, 1, 2, &sec) || sec > 59 || i >= b) return 0;
 if (s[i] == ',') { i++; if (!ub_st_digits(s, &i, b, 1, 2, &nr) || i >= b || s[i] != '=') return 0; }
 else if (s[i] != ':' && s[i] != '=') return 0;
 *text = i + 1;
 *t = ((int64_t)h * 3600 + m * 60 + sec) * 90000;
 return 1;
}

/* the code units of a sniffed prefix: 1 (bytes), 2 or 4, and their byte order */
struct ub_st_units { uint32_t size, big, skip; };
static inline void ub_st_units_of(const uint8_t *p, uint32_t n, struct ub_st_units *u) {
 uint32_t i, m, ze = 0, zo = 0;
 u->size = 1; u->big = 0; u->skip = 0;
 if (n >= 4 && p[0] == 0xFF && p[1] == 0xFE && !p[2] && !p[3]) { u->size = 4; u->skip = 4; return; }
 if (n >= 4 && !p[0] && !p[1] && p[2] == 0xFE && p[3] == 0xFF) { u->size = 4; u->big = 1; u->skip = 4; return; }
 if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) { u->skip = 3; return; }
 if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) { u->size = 2; u->skip = 2; return; }
 if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) { u->size = 2; u->big = 1; u->skip = 2; return; }
 m = n < 4096 ? n & ~1u : 4096;   /* BOM-less UTF-16: st_detect's test */
 for (i = 0; i + 1 < m; i += 2) { ze += p[i] == 0; zo += p[i + 1] == 0; }
 if (m >= 8) {
  uint32_t pairs = m / 2;
  if (zo * 10 > pairs * 4 && ze * 20 < pairs) { u->size = 2; return; }
  if (ze * 10 > pairs * 4 && zo * 20 < pairs) { u->size = 2; u->big = 1; return; }
 }
}
/* one line of a sniffed prefix: a format, or NONE. cut: only its first UB_ST_SNIFF_LINE units
 * were kept; then only what they settle counts: SRT when the end time ends (a blank after it)
 * inside them; TMPlayer when its text starts within 64 units and no "-->" is in them (the line
 * could be a ':'-millisecond SRT timing line otherwise); else the next line decides. */
static inline uint32_t ub_st_sniff_line(const uint8_t *line, uint32_t len, int cut) {
 int64_t t0, t1;
 uint32_t text, k = 0, arrow;
 if (!len) return UB_ST_FORMAT_NONE;
 if (!cut) {
  if (ub_st_srt_timing(line, 0, len, &t0, &t1)) return UB_ST_FORMAT_SRT;
  return ub_st_tmp_time(line, 0, len, &t0, &text) ? UB_ST_FORMAT_TMPLAYER : UB_ST_FORMAT_NONE;
 }
 while (k + 3 <= len && !(line[k] == '-' && line[k + 1] == '-' && line[k + 2] == '>')) k++;
 arrow = k + 3 <= len;
 if (arrow) {                            /* the end time and the blank that ends it, inside the prefix */
  for (k += 3; k < len && line[k] == ' '; k++) {}
  while (k < len && line[k] != ' ' && line[k] != '\t') k++;
  if (k < len && ub_st_srt_timing(line, 0, k, &t0, &t1)) return UB_ST_FORMAT_SRT;
 }
 return !arrow && ub_st_tmp_time(line, 0, len, &t0, &text) && text <= 64 ? UB_ST_FORMAT_TMPLAYER : UB_ST_FORMAT_NONE;
}
/* p[0..n) is UTF-8, as st_detect tests a file without a BOM; when !whole a sequence the end
 * cuts is not held against it */
static inline int ub_st_sniff_utf8(const uint8_t *p, uint32_t n, int whole) {
 uint32_t i = 0, k, need, v, min;
 while (i < n) {
  uint32_t c = p[i];
  if (c < 0x80) { i++; continue; }
  if (c >= 0xC2 && c <= 0xDF) { need = 1; v = c & 31; min = 0x80; }
  else if (c >= 0xE0 && c <= 0xEF) { need = 2; v = c & 15; min = 0x800; }
  else if (c >= 0xF0 && c <= 0xF4) { need = 3; v = c & 7; min = 0x10000; }
  else return 0;
  for (k = 1; k <= need; k++) {
   if (i + k >= n) return !whole;
   if ((p[i + k] & 0xC0) != 0x80) return 0;
   v = v << 6 | (p[i + k] & 63);
  }
  if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return 0;
  i += need + 1;
 }
 return 1;
}
/* The format of a file from its first bytes p[0..n) (what was read of it); whole: n is the
 * whole file, so a last line without its line end is a line too. Only the first
 * UB_ST_SNIFF_BYTES are read, whatever n is. */
static inline uint32_t ub_st_sniff(const uint8_t *p, uint32_t n, int whole) {
 struct ub_st_units u;
 uint8_t line[UB_ST_SNIFF_LINE];
 uint32_t i, len = 0, f;
 int units = 0, cut = 0, u8;             /* units: of the line so far (NULs not counted) */
 if (n > UB_ST_SNIFF_BYTES) { n = UB_ST_SNIFF_BYTES; whole = 0; }
 ub_st_units_of(p, n, &u);
 /* EF BB BF is a U+FEFF only in UTF-8; in an 8-bit page it is three letters, as the reader decodes it */
 u8 = u.size == 1 && (u.skip == 3 || ub_st_sniff_utf8(p, n, whole));
 for (i = u.skip; i + u.size <= n; i += u.size) {
  uint32_t c = 0, k;
  for (k = 0; k < u.size; k++) c |= (uint32_t)p[i + (u.big ? u.size - 1 - k : k)] << (8 * k);
  if (c == '\n' || c == '\r') {
   if ((f = ub_st_sniff_line(line, len, cut)) != UB_ST_FORMAT_NONE) return f;
   len = 0; units = 0; cut = 0;
   continue;
  }
  if (!c) continue;                       /* NULs are dropped, as the decoder drops them */
  if (!units++) {                         /* a U+FEFF that starts a line is dropped, as the reader drops it */
   if (u.size > 1 && c == 0xFEFF) { units = 0; continue; }
   if (u8 && c == 0xEF && i + 3 <= n && p[i + 1] == 0xBB && p[i + 2] == 0xBF) { i += 2; units = 0; continue; }
  }
  if (len < sizeof line) line[len++] = c < 0x80 ? (uint8_t)c : 0x80;
  else cut = 1;                           /* the line's start is judged (ub_st_sniff_line) */
 }
 return whole ? ub_st_sniff_line(line, len, cut) : UB_ST_FORMAT_NONE;
}
#endif
