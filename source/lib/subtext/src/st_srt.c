/* The subtitle grammars (SRT, TMPlayer: their line grammars and the format recogniser are
 * ub_subtext_sniff.h, shared with whoever must know a file's format) and the cue index. The file is read in its own encoding a line
 * at a time (st_decoder: the decoding of st_decode), so no decoded copy of it is ever held:
 * a 4 MiB file costs its cues and their text only.
 * SRT tolerates missing or broken cue numbers, '.' or ':' before milliseconds, 1-3 digit
 * fields, CR / LF / CRLF, extra blank lines, a missing blank line before the next
 * timing line, and trailing coordinates after the end time. */
#include "st_internal.h"
#include "lib/subtext/include/ub_subtext_sniff.h"
#include <string.h>

struct line { uint32_t a, b; };   /* [a, b) */

/* The lines of a file: each decoded into a buffer of max_line_bytes, its trailing blanks
 * dropped; a longer line keeps its first max_line_bytes at a code point boundary (cut).
 * Lines end at LF, CR or CR LF; NUL code points are dropped (as st_decode drops them), also
 * between a CR and its LF. A U+FEFF before a line's first other code point is dropped (a
 * concatenated file's BOM; ub_st_sniff drops it too), and a record that held nothing else but
 * blanks is no line at all: only a real blank line separates cues. A peek decodes the next
 * line once, with its cut flag; the next call returns it. */
struct src {
 struct st_decoder d;
 uint32_t cap;
 uint8_t *buf[2];
 uint32_t len[2];
 int cut[2], cur, peeked;
};
static int src_read(struct src *r, int slot) {
 uint8_t *b = r->buf[slot];
 uint32_t w, keep, full, cp, k;
 int any, stop, marker;
next:
 w = keep = full = 0; any = stop = marker = 0;
 while (r->d.pos < r->d.n) {
  if (!(cp = st_decoder_next(&r->d))) continue;
  any = 1;
  if (cp == 0xFEFF && !full) { marker = 1; continue; }
  if (cp == '\n') break;
  if (cp == '\r') {
   uint32_t pos = r->d.pos, rep = r->d.replaced, c2 = 0;
   while (r->d.pos < r->d.n && !(c2 = st_decoder_next(&r->d))) {}
   if (c2 != '\n') { r->d.pos = pos; r->d.replaced = rep; }   /* not CR LF: the next line starts there */
   break;
  }
  k = cp < 0x80 ? 1u : cp < 0x800 ? 2u : cp < 0x10000 ? 3u : 4u;
  full += k;
  if (cp != ' ' && cp != '\t') keep = full;
  if (!stop && w + k <= r->cap) w += st_utf8_put(b + w, cp);
  else stop = 1;                                  /* the first code point that does not fit ends the copy */
 }
 if (!any) return 0;
 if (marker && !keep) goto next;                   /* a marker-only record: not a line */
 r->cut[slot] = keep > r->cap;
 r->len[slot] = keep > r->cap ? w : keep;
 return 1;
}
static int src_next(struct src *r, const uint8_t **t, struct line *l, int *cut) {
 if (!r->peeked && !src_read(r, !r->cur)) return 0;
 r->peeked = 0; r->cur = !r->cur;
 *t = r->buf[r->cur]; l->a = 0; l->b = r->len[r->cur]; *cut = r->cut[r->cur];
 return 1;
}
static int src_peek(struct src *r, const uint8_t **t, struct line *l, int *cut) {
 if (!r->peeked) { if (!src_read(r, !r->cur)) return 0; r->peeked = 1; }
 *t = r->buf[!r->cur]; l->a = 0; l->b = r->len[!r->cur]; *cut = r->cut[!r->cur];
 return 1;
}

static uint32_t skip_blanks(const uint8_t *s, uint32_t i, uint32_t b) { while (i < b && (s[i] == ' ' || s[i] == '\t')) i++; return i; }
/* a unicode dash (U+2010-U+2015, U+2212, UTF-8) ends at s[k-1], not before s[a] */
static int udash_before(const uint8_t *s, uint32_t a, uint32_t k) {
 return k >= a + 3 && s[k - 3] == 0xE2 &&
        ((s[k - 2] == 0x80 && s[k - 1] >= 0x90 && s[k - 1] <= 0x95) || (s[k - 2] == 0x88 && s[k - 1] == 0x92));
}
/* Shaped like a timing line (that is not one): a time's start (1-3 digits and ':') and, after
 * it, an arrow: '>' after '-', '=' or a unicode dash (blanks between allowed), or U+2192. A
 * COUNTER ONLY (bad_timing; whether dropped preamble text was subtitles): such a line is a broken
 * timing line or dialogue ("10:30 -> 11:30", "00:00:07,500 - 2 seconds later"), and no byte shape tells
 * them apart, so it never decides where a cue starts or ends. One pass over the line. */
static int timing_shaped(const uint8_t *s, struct line l) {
 uint32_t i = skip_blanks(s, l.a, l.b), j = i, k;
 while (j < l.b && j - i < 4 && ub_st_digit(s[j])) j++;
 if (j == i || j - i > 3 || j >= l.b || s[j] != ':') return 0;
 for (; j < l.b; j++) {
  if (j + 3 <= l.b && s[j] == 0xE2 && s[j + 1] == 0x86 && s[j + 2] == 0x92) return 1;   /* U+2192 */
  if (s[j] != '>') continue;
  for (k = j; k > i && (s[k - 1] == ' ' || s[k - 1] == '\t'); k--) {}
  if (k > i && (s[k - 1] == '-' || s[k - 1] == '=' || udash_before(s, i, k))) return 1;
 }
 return 0;
}
static int number_line(const uint8_t *s, struct line l) {
 uint32_t i;
 l.a = skip_blanks(s, l.a, l.b);
 if (l.a == l.b || l.b - l.a > 9) return 0;
 for (i = l.a; i < l.b; i++) if (!ub_st_digit(s[i])) return 0;
 return 1;
}

/* Cut at a UTF-8 boundary not beyond max bytes. */
static uint32_t utf8_cut(const uint8_t *s, uint32_t len, uint32_t max) {
 if (len <= max) return len;
 while (max > 0 && (s[max] & 0xC0) == 0x80) max--;
 return max;
}

/* The cue builder. A grammar runs twice over the same text: the dry pass counts the cues
 * and the most text bytes held at once (a cue's bytes stay until the cue turns out empty,
 * too short or over max_cues); the fill pass writes into arrays of exactly those sizes, so
 * nothing doubles or is copied by a realloc. Both passes see the same bytes and the same
 * limits, so they make the same decisions; the fill pass checks that and fails closed. */
struct builder {
 struct ub_st_subs *out; const struct st_parse_limits *lim;
 int dry;
 uint32_t cap_cues, cap_text;   /* fill pass: the dry pass's counts */
 uint32_t text_peak;            /* the most text bytes held at once */
 int open; int64_t t0, t1; uint32_t text0, lines, number;
};

static int text_append(struct builder *B, const uint8_t *p, uint32_t len) {
 struct ub_st_subs *o = B->out;
 if (len > UINT32_MAX - o->text_bytes) return UB_ST_ELIMIT;
 if (!B->dry) {
  if (o->text_bytes + len > B->cap_text) return UB_ST_EINVAL;   /* the passes disagree: never written past */
  memcpy(o->text + o->text_bytes, p, len);
 }
 o->text_bytes += len;
 if (o->text_bytes > B->text_peak) B->text_peak = o->text_bytes;
 return 0;
}

static int cue_finish(struct builder *B) {
 struct ub_st_subs *o = B->out;
 uint32_t bytes;
 if (!B->open) return 0;
 B->open = 0;
 bytes = o->text_bytes - B->text0;
 if (bytes == 0) { o->report.empty++; return 0; }                                 /* nothing to show, nothing lost */
 if (B->t1 <= B->t0) { o->report.skipped++; o->text_bytes = B->text0; return 0; }
 if (o->n >= B->lim->max_cues) { o->report.limit_hits++; o->text_bytes = B->text0; return 0; }
 if (!B->dry) {
  if (o->n >= B->cap_cues) return UB_ST_EINVAL;   /* the passes disagree */
  o->cue[o->n].start90k = B->t0; o->cue[o->n].end90k = B->t1;
  o->cue[o->n].text = B->text0; o->cue[o->n].bytes = bytes;
  o->cue[o->n].number = B->number; o->cue[o->n].order = o->n;
 }
 o->n++;
 return 0;
}

/* One line of text s[a..a+len) into the open cue, within the cue's limits: at most
 * max_lines lines and max_cue_bytes bytes (a line cut at a code point boundary); what does
 * not fit is counted in limit_hits. */
static int cue_line(struct builder *B, const uint8_t *s, uint32_t a, uint32_t len) {
 const struct st_parse_limits *lim = B->lim;
 struct ub_st_subs *out = B->out;
 uint32_t used = out->text_bytes - B->text0, room;
 int rc;
 if (B->lines >= lim->max_lines) { out->report.limit_hits++; return 0; }
 if (used + (B->lines ? 1u : 0u) >= lim->max_cue_bytes) { out->report.limit_hits++; return 0; }
 room = lim->max_cue_bytes - used - (B->lines ? 1u : 0u);
 if (len > room) { len = utf8_cut(s + a, len, room); out->report.limit_hits++; }
 if (!len) return 0;   /* nothing of the line fits: no dangling line break */
 if (B->lines && (rc = text_append(B, (const uint8_t *)"\n", 1))) return rc;
 if ((rc = text_append(B, s + a, len))) return rc;
 B->lines++;
 return 0;
}

/* The kind of an SRT line, from its bytes and cut flag alone: a cut line is text (never a timing
 * line or a number, whatever its prefix); then blank, a valid timing line, a cue number, text. */
enum { SRT_BLANK, SRT_TIME, SRT_NUM, SRT_TEXT };
static int srt_kind(const uint8_t *s, struct line l, int cut, int64_t *t0, int64_t *t1) {
 if (cut) return SRT_TEXT;
 if (l.a == l.b) return SRT_BLANK;
 if (ub_st_srt_timing(s, l.a, l.b, t0, t1)) return SRT_TIME;
 return number_line(s, l) ? SRT_NUM : SRT_TEXT;
}

/* SRT: one pass of the grammar over the file's lines into the builder. Structure comes only
 * from valid timing lines and the rules that hang on one: a timing line opens a cue anywhere (a
 * missing blank line is tolerated); a number right before one is that cue's number; a blank line
 * ends a cue that has text (a blank between a timing line and the cue's first text does not).
 * Every other line inside a cue is that cue's text, whatever it looks like: a broken timing line
 * and dialogue such as "10:30 -> 11:30" cannot be told apart, so neither ends or starts a cue
 * (timing_shaped only counts them). States:
 *   PRE    no timing line yet: text is a preamble (titles, notes), dropped; a block of it that
 *          holds a timing-shaped line was a cue, and is counted once in skipped;
 *   HDR    a cue number was read; its timing line is the next line;
 *   CUE0   a cue is open with no text yet; EMPTY: the same after a blank line;
 *   CUE    a cue is open with text;
 *   GAP    after the blank line that ended a cue: text here is in no cue, one block (ORPH while it
 *          lasts) counted once when it ends (R-ORPH-T): in skipped when any of its lines is shaped
 *          like timing (a cue that lost its timing line), else in orphan (a note, a "1." number, a
 *          part marker: nothing of a cue lost); a number not followed by a timing line is dropped.
 * Every uncut timing-shaped text line counts in bad_timing, wherever it is. No state or kind
 * depends on the pass, so the dry and the fill pass classify every line alike. */
enum { SRT_PRE, SRT_HDR, SRT_CUE0, SRT_EMPTY, SRT_CUE, SRT_GAP, SRT_ORPH };
/* R-ORPH-T: a block in no cue ends (a blank, a timing line, a cue number, the end of the file): once, in skipped
 * when a line of it was shaped like timing, else in orphan */
static void orph_end(struct ub_st_subs *out, int shaped) {
 if (shaped) out->report.skipped++; else out->report.orphan++;
}
static int srt_pass(struct builder *B, struct src *r) {
 struct ub_st_subs *out = B->out;
 const uint8_t *s, *ps;
 struct line l, peek;
 uint32_t i;
 int64_t t0, t1, p0, p1;
 int rc, cut, pcut, kind, shaped, hdr, st = SRT_PRE, pre_counted = 0, orph_shaped = 0;
 while (src_next(r, &s, &l, &cut)) {
  kind = srt_kind(s, l, cut, &t0, &t1);
  if (cut) out->report.limit_hits++;
  shaped = kind == SRT_TEXT && !cut && timing_shaped(s, l);
  if (shaped) {
   out->report.bad_timing++;
   if (st == SRT_PRE && !pre_counted) { out->report.skipped++; pre_counted = 1; }
   if (st == SRT_ORPH) orph_shaped = 1;
  }
  hdr = kind == SRT_NUM && src_peek(r, &ps, &peek, &pcut) && srt_kind(ps, peek, pcut, &p0, &p1) == SRT_TIME;   /* a cue number */
  if (st == SRT_ORPH && (kind == SRT_BLANK || kind == SRT_TIME || hdr)) { orph_end(out, orph_shaped); st = SRT_GAP; }
  if (st == SRT_HDR && kind != SRT_TIME) return UB_ST_EINVAL;   /* the peek promised one: never (one lexer) */
  if (kind == SRT_BLANK) {
   if (st == SRT_CUE0) st = SRT_EMPTY;
   else if (st == SRT_CUE) { if ((rc = cue_finish(B))) return rc; st = SRT_GAP; }
   else if (st == SRT_PRE) pre_counted = 0;
   continue;
  }
  if (kind == SRT_TIME) {
   if ((rc = cue_finish(B))) return rc;
   if (st != SRT_HDR) B->number = 0;            /* a number belongs to the timing line right after it */
   B->open = 1; B->t0 = t0; B->t1 = t1; B->text0 = out->text_bytes; B->lines = 0;
   st = SRT_CUE0;
   continue;
  }
  if (hdr) {
   if ((rc = cue_finish(B))) return rc;
   B->number = 0;
   for (i = skip_blanks(s, l.a, l.b); i < l.b; i++) B->number = B->number * 10 + (uint32_t)(s[i] - '0');
   st = SRT_HDR;
   continue;
  }
  /* text: a TEXT line, or a number no timing line follows */
  if (st == SRT_CUE0 || st == SRT_EMPTY || st == SRT_CUE) {
   if ((rc = cue_line(B, s, l.a, l.b - l.a))) return rc;
   st = SRT_CUE;
  } else if (st == SRT_GAP && kind == SRT_TEXT) {
   st = SRT_ORPH; orph_shaped = shaped;         /* a block of text in no cue: counted when it ends */
  }                                             /* PRE, ORPH, a lone number in GAP: dropped */
 }
 if (st == SRT_ORPH) orph_end(out, orph_shaped);   /* a block at the end of the file */
 return cue_finish(B);
}

/* TMPlayer (stock ESL's grammar, ub_esl TMPlayer parser 0x2c9b0): a line with a time
 * (ub_st_tmp_time) opens a cue, or adds its text to the open cue when its time is that
 * cue's start (the multi-line ",1=" ",2=" form); "|" breaks a line; a line without a time
 * adds a line to the open cue; blank lines are nothing. A cue ends at the next line with
 * another time, or UB_ST_TMP_DEFAULT_MS after its start when that is earlier or the next
 * time is earlier than its start (stock 0x2d3f8, 0x2c9b0); a time with no text (a clear
 * line) only ends the cue before it. */
static int tmp_text(struct builder *B, const uint8_t *s, uint32_t a, uint32_t b) {
 int rc;
 while (a <= b) {
  uint32_t e = a, x;
  while (e < b && s[e] != '|') e++;
  x = e;
  a = skip_blanks(s, a, x);
  while (x > a && (s[x - 1] == ' ' || s[x - 1] == '\t')) x--;
  if (x > a && (rc = cue_line(B, s, a, x - a))) return rc;
  a = e + 1;
 }
 return 0;
}
static int tmp_pass(struct builder *B, struct src *r) {
 const int64_t dflt = (int64_t)UB_ST_TMP_DEFAULT_MS * 90;
 struct ub_st_subs *out = B->out;
 const uint8_t *s;
 struct line l;
 int64_t t;
 uint32_t text;
 int rc, cut;
 while (src_next(r, &s, &l, &cut)) {
  if (cut) out->report.limit_hits++;
  if (ub_st_tmp_time(s, l.a, l.b, &t, &text)) {
   if (!B->open || t != B->t0) {
    if (B->open) {
     B->t1 = t >= B->t0 && t < B->t0 + dflt ? t : B->t0 + dflt;
     if ((rc = cue_finish(B))) return rc;
    }
    B->open = 1; B->t0 = t; B->text0 = out->text_bytes; B->lines = 0; B->number = 0;
   }
   l.a = text;
  } else if (!B->open) continue;               /* text before the first time */
  if ((rc = tmp_text(B, s, l.a, l.b))) return rc;
 }
 if (B->open) B->t1 = B->t0 + dflt;
 return cue_finish(B);
}

typedef int (*st_grammar)(struct builder *B, struct src *r);
static void builder_start(struct builder *B, struct ub_st_subs *out, const struct st_parse_limits *lim, int dry) {
 memset(B, 0, sizeof *B);
 B->out = out; B->lim = lim; B->dry = dry;
 out->n = 0; out->text_bytes = 0;
 memset(&out->report, 0, sizeof out->report);
 out->report.size = sizeof out->report;
}
#ifdef UB_HOST_TEST
void (*st_test_between_passes)(uint32_t *cues, struct ub_st_parse_report *seen);
#endif
/* one pass of grammar g over the whole file; replaced: what its decoding replaced */
static int pass(struct builder *B, st_grammar g, struct src *r, const uint8_t *in, uint32_t n, uint32_t enc) {
 int rc;
 st_decoder_init(&r->d, in, n, enc);
 r->cur = 0; r->peeked = 0;
 rc = g(B, r);
 B->out->report.replaced = r->d.replaced;
 return rc;
}
/* The two passes of a grammar: the cues in file order (not yet indexed), the text exactly
 * as large as the dry pass found it. */
static int build(struct st_heap *h, st_grammar g, const uint8_t *in, uint32_t n, uint32_t enc, const struct st_parse_limits *lim,
                 struct ub_st_subs *out) {
 struct builder B;
 struct ub_st_parse_report seen;
 struct src r;
 uint32_t cues, peak;
 int rc;
 memset(out, 0, sizeof *out);
 out->heap = h;
 memset(&r, 0, sizeof r);
 r.cap = lim->max_line_bytes;
 if (r.cap > (1u << 20) || !(r.buf[0] = st_alloc(h, (size_t)r.cap * 2u + 8u))) return r.cap > (1u << 20) ? UB_ST_EINVAL : UB_ST_ENOMEM;
 r.buf[1] = r.buf[0] + r.cap + 4u;
 builder_start(&B, out, lim, 1);
 if ((rc = pass(&B, g, &r, in, n, enc))) goto out;
 cues = out->n; peak = B.text_peak; seen = out->report;
 rc = UB_ST_ENOMEM;
 if (cues && !(out->cue = st_alloc(h, (size_t)cues * sizeof *out->cue))) goto out;
 if (peak && !(out->text = st_alloc(h, peak))) goto out;
 builder_start(&B, out, lim, 0);
 B.cap_cues = cues; B.cap_text = peak;
#ifdef UB_HOST_TEST
 if (st_test_between_passes) st_test_between_passes(&cues, &seen);   /* tests: what the fill pass must agree with */
#endif
 if ((rc = pass(&B, g, &r, in, n, enc)) == 0 && (out->n != cues || memcmp(&out->report, &seen, sizeof seen))) rc = UB_ST_EINVAL;
out:
 st_free(h, r.buf[0]);
 if (rc) st_subs_release(out);
 return rc;
}
int st_subs_build(struct st_heap *h, uint32_t format, const uint8_t *in, uint32_t n, uint32_t enc, const struct st_parse_limits *lim,
                  struct ub_st_subs *out) {
 if (format != UB_ST_FORMAT_SRT && format != UB_ST_FORMAT_TMPLAYER) { memset(out, 0, sizeof *out); return UB_ST_EINVAL; }
 return build(h, format == UB_ST_FORMAT_SRT ? srt_pass : tmp_pass, in, n, enc, lim, out);
}

/* (start, file order): a total order, so an in-place heap sort gives what a stable sort
 * by start gives, without a second array. */
static int cue_before(const struct st_cue *a, const struct st_cue *b) {
 return a->start90k < b->start90k || (a->start90k == b->start90k && a->order < b->order);
}
static void sift(struct st_cue *a, uint32_t root, uint32_t n) {
 for (;;) {
  uint32_t c = 2 * root + 1;
  struct st_cue t;
  if (c >= n) return;
  if (c + 1 < n && cue_before(&a[c], &a[c + 1])) c++;
  if (!cue_before(&a[root], &a[c])) return;
  t = a[root]; a[root] = a[c]; a[c] = t;
  root = c;
 }
}
int st_subs_index(struct ub_st_subs *s) {
 uint32_t i;
 if (!s->n) return 0;
 for (i = 1; i < s->n && !cue_before(&s->cue[i], &s->cue[i - 1]); i++) {}
 if (i < s->n) {                                  /* not in order already (most files are) */
  struct st_cue t;
  for (i = s->n / 2; i-- > 0;) sift(s->cue, i, s->n);
  for (i = s->n; --i > 0;) { t = s->cue[0]; s->cue[0] = s->cue[i]; s->cue[i] = t; sift(s->cue, 0, i); }
 }
 if (!(s->max_end = st_alloc(s->heap, (size_t)s->n * sizeof *s->max_end))) return UB_ST_ENOMEM;
 for (i = 0; i < s->n; i++)
  s->max_end[i] = i && s->max_end[i - 1] > s->cue[i].end90k ? s->max_end[i - 1] : s->cue[i].end90k;
 s->report.cues = s->n;
 return 0;
}


void st_subs_release(struct ub_st_subs *s) {
 if (!s->heap) return;
 st_free(s->heap, s->cue); st_free(s->heap, s->max_end); st_free(s->heap, s->text);
 s->cue = 0; s->max_end = 0; s->text = 0; s->n = 0; s->text_bytes = 0;
}

uint32_t st_subs_at(const struct ub_st_subs *s, int64_t t, uint32_t *out, uint32_t cap, int64_t *next) {
 uint32_t lo = 0, hi = s->n, k = 0, m = 0, j;
 int64_t nx = INT64_MAX;
 while (lo < hi) { uint32_t mid = lo + (hi - lo) / 2; if (s->cue[mid].start90k <= t) lo = mid + 1; else hi = mid; }
 /* lo = number of cues starting at or before t; the walk below goes from the latest start
  * back while some earlier cue may still be visible (max_end) */
 if (lo < s->n) nx = s->cue[lo].start90k;
 for (j = lo; j > 0 && s->max_end[j - 1] > t; j--) {
  const struct st_cue *c = &s->cue[j - 1];
  if (c->end90k <= t) continue;
  if (c->end90k < nx) nx = c->end90k;
  m++;
 }
 /* more than cap visible: the cap that started first (a later cue never pushes out one that
  * is already shown; it appears once an earlier one ends) */
 for (j = lo; j > 0 && s->max_end[j - 1] > t; j--) {
  if (s->cue[j - 1].end90k <= t) continue;
  if (m-- > cap) continue;                  /* one of the latest beyond the cap */
  out[k++] = j - 1;                         /* latest first; reversed below */
 }
 for (j = 0; j < k / 2; j++) { uint32_t x = out[j]; out[j] = out[k - 1 - j]; out[k - 1 - j] = x; }
 if (next) *next = nx;
 return k;
}
