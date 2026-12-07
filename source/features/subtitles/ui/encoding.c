/* The subtitle file's encoding (with Helper's modules, 1.82). One window for two places:
 *
 *   the question (ENC_ASK), once per file, over the film, when the core's record says ASK:
 *     "Which line looks right?"                      La.mere.2014.FR.srt
 *     [ Ma mčre arrive demain. ]   <- what Auto reads, focused
 *     [ Ma mère arrive demain. ]
 *     ▲▼ Choose   OK Use this   RETURN Not now   YELLOW Advanced
 *   the chooser (ENC_ROW), from the Character Code row of Subtitle Settings (OPTIONS closes on
 *     its OK, as for Synchronization): "Auto", then every reading of the file, most likely
 *     first, the one in force marked ●; RETURN Cancel.
 *   YELLOW Advanced, in both: the plain list of every character code ("Central European
 *     (Windows-1250)" …) with Auto first; YELLOW again goes back. YELLOW is the Helper's key
 *     for "the other view" (External Subtitles' Folders / All files).
 *
 * Native building blocks: the popup panel (CmnP_18) with its 2 px frame, stock list buttons
 * (SBTN_A_18, the yellow focus), labels, the CTK scroll bar, the remote's glyphs (kg_hint,
 * kg_colkey). It is a modal of the overlay manager, as the timing window: keys come over keys.sock
 * while the key lease shows it; playback keys go to the film. The question waits for an empty
 * slot (open WAIT), the chooser replaces whatever is open (open REPLACE). Everything shown is the core's answer (links.h):
 * OK sends the choice and the window waits ("Reading the file again...") for its outcome:
 * APPLIED closes; REFUSED stays and says so; a lost request (STALE, TIMEOUT, GONE) closes.
 * RETURN in the question is "Not now": Auto, remembered as the answer. NETFLIX / INTERNET
 * close it unanswered (the question comes back with the file). Readings in a script the
 * menus' font lacks (f015003t.ttf with the English OSD: no Hebrew, Arabic or Chinese) are named
 * instead of drawn. */
#include <stddef.h>
#include <stdint.h>
#include "platform/ui/ctk.h"
#include "platform/ui/page.h"
#include "platform/ui/slot.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "platform/os/payload_time.h"
#include "features/subtitles/ui/views.h"
#include "features/subtitles/ui/links.h"
#include "features/subtitles/model/encodings.h"

#define ENC_W 600
#define ENC_X 180                     /* (960 - ENC_W) / 2 */
#define ENC_Y 96
#define ENC_ROWS 5                    /* visible list rows; longer lists scroll */
#define ENC_ROW_H 35
/* Auto, then every reading of the file or every encoding Advanced offers (encodings.h) */
#define ENC_LIST (1u + (UB_ENC_CANDS > UB_ENC_ADVANCED ? UB_ENC_CANDS : UB_ENC_ADVANCED))
static struct {
 int open, mode, advanced, waiting, refused;
 unsigned int sel, first, n;
 uint32_t enc[ENC_LIST];
 const char *text[ENC_LIST];
 struct ub_enc_state st;             /* the core's answer the window shows */
 uint32_t seen_seq;                  /* the outcome already taken */
 uint32_t gen;                       /* its generation in the modal slot */
 Widget win, fixed, w[64];
 Widget row[ENC_ROWS], title, file, word[4], adj_sb; void *adj;
 unsigned int built_rows, built_n;   /* the shape the window was built for */
 int builds;                         /* windows built */
} es;
/* The question's offer: one machine for the one offer the core's
 * record makes, named by its full identity: the record's publisher (pid, start time), TEXT
 * session, seq and file key (a restarted publisher counts again from the same seq).
 *   IDLE           may be asked (the question opens when the slot is free)
 *   SHOWN          the question is up (only after it was built: a failed build leaves IDLE)
 *   NOTNOW_QUEUED  "Not now" (Auto, remembered) not yet handed to the link: tried each tick, for
 *                  at most UB_ENC_NOTNOW_QUEUE_S, only while the same offer still asks
 *   NOTNOW_SENT    the link took it: settled by its own outcome (the first after the hand-over)
 *   DONE           answered or dismissed: not asked again (an APPLIED "Not now", OK, NETFLIX,
 *                  any other end of a question that was shown)
 * A "Not now" that ends without APPLIED goes back to IDLE: the question may come again. Another
 * offer starts over at IDLE. */
enum { ENC_OFFER_IDLE, ENC_OFFER_SHOWN, ENC_OFFER_NOTNOW_QUEUED, ENC_OFFER_NOTNOW_SENT, ENC_OFFER_DONE };
#define UB_ENC_NOTNOW_QUEUE_S 10u   /* in the UI's queue; the link's own wait for a receipt is UB_ENC_LINK_WAIT_S */
static struct { int state; uint32_t server, session, seq, since, link_seq; unsigned char key[32]; } offer;   /* server: the engine incarnation it is of */

/* plain words for the row's value: Auto, the encoding's (encodings.h), "-" none */
static const char *enc_plain(uint32_t e) {
 const char *p = ub_enc_plain(e);
 return !e ? "Auto" : p ? p : "-";
}
/* a reading as the list shows it: its line, or its script named when the menus cannot draw it */
static const char *enc_entry_text(const struct ub_enc_cand *c) {
 const unsigned char *p = (const unsigned char *)c->sample;
 if (!memchr(c->sample, 0, sizeof c->sample)) return "?";
 for (; *p; p++) {
  if (p[0] >= 0xD6 && p[0] <= 0xD7)   /* U+0580..U+05FF: Hebrew (no code page TEXT reads gives Armenian); named by the reading's own letters */
   return "Hebrew letters (the menus cannot show them)";
  if (p[0] >= 0xD8 && p[0] <= 0xDB)   /* U+0600..U+06FF: Arabic */
   return "Arabic letters (the menus cannot show them)";
  if ((p[0] >= 0xE3 && p[0] <= 0xE9) || (p[0] == 0xEF && (p[1] == 0xBC || p[1] == 0xBD)))   /* CJK, full width */
   return "Chinese characters (the menus cannot show them)";
 }
 return c->sample;
}
static const char *enc_leaf(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }
/* the list for the window's mode and view; the focus on the choice in force (the question: on
 * what Auto reads) */
static void enc_list(void) {
 const struct ub_enc_choice *r = &es.st.rec;
 unsigned int i, n = 0, want = 0;
 if (es.advanced || es.mode == ENC_ROW) { es.enc[n] = 0; es.text[n++] = "Auto"; }
#define ENC_ROW_ADVANCED(v, s, p, w, a, u) if (a) { es.enc[n] = v; es.text[n++] = w; }
 if (es.advanced) { UB_ENC_TABLE(ENC_ROW_ADVANCED) }
#undef ENC_ROW_ADVANCED
 else for (i = 0; i < (es.mode == ENC_ASK ? r->asked : r->count) && i < UB_ENC_CANDS; i++) { es.enc[n] = r->cand[i].enc; es.text[n++] = enc_entry_text(&r->cand[i]); }
 es.n = n;
 if (es.mode == ENC_ROW || es.advanced) for (i = 0; i < n; i++) if (es.enc[i] == r->chosen) { want = i; break; }
 es.sel = want; es.first = want >= ENC_ROWS ? want - ENC_ROWS + 1 : 0;
}
/* the record is the offer the machine holds */
static int offer_is(const struct ub_enc_choice *r) {
 return sub_link_server() == offer.server && r->session == offer.session && r->seq == offer.seq && !memcmp(r->key, offer.key, sizeof offer.key);
}
/* the machine takes another offer: it starts at IDLE */
static void offer_take(const struct ub_enc_choice *r) {
 memset(&offer, 0, sizeof offer);
 offer.server = sub_link_server(); offer.session = r->session; offer.seq = r->seq;
 memcpy(offer.key, r->key, sizeof offer.key);
}
/* "Not now"'s step (every tick, the window open or not): QUEUED handed to the link, SENT settled
 * by its own outcome; DONE on APPLIED, IDLE on anything else */
static void nn_pump(void) {
 struct ub_enc_state st; uint32_t now;
 if (offer.state != ENC_OFFER_NOTNOW_QUEUED && offer.state != ENC_OFFER_NOTNOW_SENT) return;
 if (ub_enc_link(UB_ENC_QUERY, 0, 0, 0, &st)) {   /* the link's own wait bounds SENT; the UI's bounds QUEUED */
  if (offer.state == ENC_OFFER_NOTNOW_QUEUED && !ub_payload_now(&now) && now - offer.since > UB_ENC_NOTNOW_QUEUE_S) offer.state = ENC_OFFER_IDLE;
  return;
 }
 if (offer.state == ENC_OFFER_NOTNOW_SENT) {   /* kept to its outcome, also once the offer stopped asking */
  /* its own outcome is the first after the hand-over (link_seq + 1); one seen later belongs to
   * another SET, and the dismissal's own was missed */
  if (st.seq == offer.link_seq + 1u && !st.pending) offer.state = st.outcome == UB_ENC_OUT_APPLIED ? ENC_OFFER_DONE : ENC_OFFER_IDLE;
  else if (st.seq != offer.link_seq && st.seq != offer.link_seq + 1u) offer.state = ENC_OFFER_IDLE;
  return;
 }
 /* QUEUED: only for the same offer, still asking, within the UI's bound */
 if (!st.have || !offer_is(&st.rec) || !(st.rec.flags & UB_ENC_ASK) || ub_payload_now(&now) || now - offer.since > UB_ENC_NOTNOW_QUEUE_S) {
  offer.state = ENC_OFFER_IDLE; return;
 }
 {struct ub_enc_choice of = st.rec;   /* the offer itself (offer_is checked it is the current record) */
  if (ub_enc_link(UB_ENC_SET, 0, UB_ENC_SET_ASKED, &of, &st)) return;}   /* another SET out: later */
 offer.state = st.pending ? ENC_OFFER_NOTNOW_SENT : st.outcome == UB_ENC_OUT_APPLIED ? ENC_OFFER_DONE : ENC_OFFER_IDLE;
 offer.link_seq = st.seq;
}
/* the same publisher (pid, start time), TEXT session and file (key) */
static int enc_same_source(const struct ub_enc_choice *a, const struct ub_enc_choice *b) {
 return a->session == b->session && !memcmp(a->key, b->key, sizeof a->key);   /* of one engine: the caller compares that */
}
static void enc_destroy(void) {
 Widget w = es.win; es.win = es.fixed = 0; memset(es.w, 0, sizeof es.w); memset(es.row, 0, sizeof es.row); memset(es.word, 0, sizeof es.word);
 es.title = es.file = es.adj_sb = 0; es.adj = 0; es.built_rows = es.built_n = 0;
 if (w) { unregister_window(w); gtk_widget_destroy(w); }
}
/* Built once per shape (row count, and the list length when it scrolls: YELLOW between the
 * readings and Advanced); every other change sets texts, states, sensitivity and the scroll
 * position in place (decision 30). */
static void enc_update(void) {
 unsigned int i, rows = es.n < ENC_ROWS ? es.n : ENC_ROWS; char t[160];
 rw_text(es.title, es.mode == ENC_ASK && !es.advanced ? "Which line looks right?" : "Character Code");
 rw_text(es.file, es.waiting ? "Reading the file again..." : es.refused ? "Could not read the file this way" : enc_leaf(es.st.rec.path));
 for (i = 0; i < rows; i++) {
  unsigned int e = es.first + i;
  if ((es.mode == ENC_ROW || es.advanced) && es.enc[e] == es.st.rec.chosen) snprintf(t, sizeof t, "\xe2\x97\x8f %s", es.text[e]);
  else snprintf(t, sizeof t, "%s", es.text[e]);
  rw_btext(es.row[i], t); rw_state(es.row[i], e == es.sel ? 2 : 0);
  if (es.row[i]) gtk_widget_set_sensitive(es.row[i], !es.waiting);
 }
 if (es.adj) gtk_adjustment_set_value(es.adj, (float)es.first);
 for (i = 0; i < 4; i++) if (es.word[i]) gtk_widget_set_sensitive(es.word[i], i == 2 || !es.waiting);
}
static int enc_build(void);
/* 0 drawn; -1 no window could be made */
static int enc_render(void) {
 unsigned int rows = es.n < ENC_ROWS ? es.n : ENC_ROWS, shape_n = es.n > ENC_ROWS ? es.n : 0;
 if (es.win && es.built_rows == rows && es.built_n == shape_n) { enc_update(); return 0; }
 return enc_build() ? -1 : (enc_update(), 0);
}
static int enc_build(void) {
 Widget f; unsigned int i, k = 0, rows = es.n < ENC_ROWS ? es.n : ENC_ROWS; char name[64];
 int h = 76 + (int)rows * ENC_ROW_H + 44, x, y;
 enc_destroy();
 es.win = CTK_window_new(); if (!es.win) return -1;
 es.builds++;
 gtk_widget_set_name(es.win, "ub820_enc_window_CmnE_18"); CTK_window_set_layer(cast(es.win, CTK_window_get_type()), 3);
 es.fixed = f = CTK_fixed_new(); if (!f) { enc_destroy(); return -1; }
 gtk_widget_set_name(f, "ub820_enc_fixed_CmnP_18"); CTK_fixed_set_shape(cast(f, CTK_fixed_get_type()), 3); CTK_fixed_set_alpha(cast(f, CTK_fixed_get_type()), 255);
 gtk_widget_set_usize(f, ENC_W, h); gtk_container_add(cast(es.win, gtk_container_get_type()), f); gtk_widget_show(f);
 gtk_widget_set_uposition(es.win, ENC_X, ENC_Y); gtk_widget_set_usize(es.win, ENC_W, h);
 if (ub_register_window && ub_register_window(es.win) != 0) { gtk_widget_destroy(es.win); es.win = es.fixed = 0; return -1; }
 ro_frame(f, ENC_W, h);
 es.w[k++] = es.title = rw_label(f, "ub820_enc_title_SLBL_A_18", 20, 12, ENC_W - 40, 28, 0.0f);
 es.w[k++] = es.file = rw_label(f, "ub820_enc_file_SLBL_A_16", 20, 42, ENC_W - 40, 24, 0.0f);
 for (i = 0; i < rows; i++) {
  snprintf(name, sizeof name, "ub820_enc_row_%u_SBTN_A_18", i);
  es.w[k++] = es.row[i] = rw_button(f, name, 20, 76 + (int)i * ENC_ROW_H, ENC_W - 40 - (es.n > ENC_ROWS ? 18 : 0), 31);
 }
 if (es.n > ENC_ROWS) {
  void *adj = gtk_adjustment_new((float)es.first, 0.0f, (float)es.n, 1.0f, (float)ENC_ROWS, (float)ENC_ROWS);
  Widget sb = adj ? CTK_vscrollbar_new(adj) : 0;
  if (sb) { es.w[k++] = es.adj_sb = rw_put(f, sb, "ub820_enc_scroll_ScrA_18", ENC_W - 30, 76, 10, (int)rows * ENC_ROW_H - 4); es.adj = adj; }
 }
 y = 76 + (int)rows * ENC_ROW_H + 10;
#define ENC_WORD(i, call) do { unsigned int b = k; x = call; es.word[i] = k > b ? es.w[k - 1] : 0; } while (0)
 ENC_WORD(0, kg_hint(f, es.w, &k, 64, 20, y, KG_UPDOWN, "Choose", 1));
 ENC_WORD(1, kg_hint(f, es.w, &k, 64, x, y, KG_OK, "Use this", 1));
 ENC_WORD(2, kg_hint(f, es.w, &k, 64, x, y, KG_RETURN, es.mode == ENC_ASK ? "Not now" : "Cancel", 1));
 ENC_WORD(3, kg_colkey(f, es.w, &k, 64, x, y, "colkey_C.png", "Advanced", 1));
#undef ENC_WORD
 es.built_rows = rows; es.built_n = es.n > ENC_ROWS ? es.n : 0;
 gtk_widget_show(es.win);
 return 0;
}
/* closed() only: the window was shown */
static void enc_teardown(void) {
 if (!es.open) return;
 es.open = 0; es.gen = 0;   /* closed first */
 /* a question that was shown counts as asked whatever closed it (no question twice in a row);
  * its "Not now" (already NOTNOW_*) keeps its own way */
 if (es.mode == ENC_ASK && offer.state == ENC_OFFER_SHOWN && offer_is(&es.st.rec)) offer.state = ENC_OFFER_DONE;
 es.waiting = es.refused = es.advanced = 0; enc_destroy();
}
/* through the slot (its closed() tears down) */
static void enc_close_end(uint32_t end) { if (es.open) ov_end(es.gen, end, 0); }
static void enc_close(void) { enc_close_end(UB_OV_END_USER); }
static void enc_closed(void *self, uint32_t gen, uint32_t end) { (void)self; (void)end; if (es.open && es.gen == gen) enc_teardown(); }
static void enc_show(void) { if (es.open && enc_render()) enc_close_end(UB_OV_END_LOST); }
/* Over the picture: the question (from the timer) or the chooser (from the row, OPTIONS
 * already closed by its OPTION press). Nothing opens without the core's record of this file,
 * nor in a Unicode file; the question needs two readings. The chooser opens for any other
 * file: with fewer than two readings (nothing to compare) it opens on Advanced, the list of
 * every character code, and YELLOW still shows the file's own reading. */
static struct ub_enc_state enc_admit;   /* the record open_encoding admitted, for enc_opened */
static int enc_admit_mode;
/* atomic: built and drawn, or nothing stays (no closed(), the offer as it was) */
static int enc_opened(void *self, uint32_t gen) {
 (void)self;
 es.st = enc_admit; es.seen_seq = enc_admit.seq; es.mode = enc_admit_mode; es.waiting = es.refused = 0;
 es.advanced = es.mode == ENC_ROW && enc_admit.rec.count < 2;
 enc_list();
 if (enc_render()) { enc_destroy(); es.advanced = 0; return -1; }
 es.open = 1; es.gen = gen;
 if (es.mode == ENC_ASK) { if (!offer_is(&es.st.rec)) offer_take(&es.st.rec); offer.state = ENC_OFFER_SHOWN; }
 return 0;
}
static void enc_key(unsigned int key);
static void enc_key_cb(void *self, uint32_t gen, uint32_t key, struct ub_ov_action *act) { (void)self; if (es.open && es.gen == gen) enc_key(key); ov_want_act(gen, act); }
static const struct ub_ov_modal enc_ask_modal = {UB_OV_KIND_ENC_ASK, enc_opened, enc_key_cb, enc_closed, 0};
static const struct ub_ov_modal enc_row_modal = {UB_OV_KIND_ENC_ROW, enc_opened, enc_key_cb, enc_closed, 0};
void open_encoding(int mode) {
 struct ub_enc_state st;
 if (es.open || ub_enc_link(UB_ENC_QUERY, 0, 0, 0, &st) || !st.have) return;
 if ((st.rec.flags & UB_ENC_UNICODE) || st.rec.count > UB_ENC_CANDS) return;
 if (mode == ENC_ASK && (!(st.rec.flags & UB_ENC_ASK) || st.rec.count < 2 || st.rec.asked < 2 || st.rec.asked > UB_ENC_ASKED || st.rec.asked > st.rec.count)) return;
 enc_admit = st; enc_admit_mode = mode;
 (void)ub_ov_open(&ovm, mode == ENC_ASK ? &enc_ask_modal : &enc_row_modal, mode == ENC_ASK ? UB_OV_WAIT : UB_OV_REPLACE);
}
/* the choice: sent with the file's key; the question's answer is ASKED (remembered even as
 * Auto). The window waits for the outcome; a choice the core did not take leaves it as it was */
static void enc_choose(uint32_t enc) {
 struct ub_enc_state st;
 if (es.waiting) return;
 nn_pump();   /* a "Not now" out settles first: the chooser's SET never takes its outcome */
 if (offer.state == ENC_OFFER_NOTNOW_SENT) return;
 if (ub_enc_link(UB_ENC_SET, enc, es.mode == ENC_ASK ? UB_ENC_SET_ASKED : 0u, &es.st.rec, &st)) return;   /* the record this view shows */
 es.st.pending = st.pending; es.seen_seq = st.seq;
 if (!st.pending) { enc_close_end(UB_OV_END_SELF); return; }   /* settled at once */
 es.waiting = 1; es.refused = 0;
 enc_show();
}
static void enc_key(unsigned int key) {
 if (es.waiting && key != KEY_BACK && key != KEY_EXIT) return;   /* waiting for the core */
 switch (key) {
 case KEY_UP: if (es.sel) { es.sel--; if (es.sel < es.first) es.first = es.sel; enc_show(); } break;
 case KEY_DOWN: if (es.sel + 1 < es.n) { es.sel++; if (es.sel >= es.first + ENC_ROWS) es.first = es.sel - ENC_ROWS + 1; enc_show(); } break;
 case KEY_YELLOW: es.advanced = !es.advanced; es.refused = 0; enc_list(); enc_show(); break;
 case KEY_OK: if (es.sel < es.n) enc_choose(es.enc[es.sel]); break;
 case KEY_BACK: case KEY_EXIT:
  if (es.mode == ENC_ASK && !es.waiting) {
   /* "Not now": Auto, remembered as the answer, bound to this offer and kept until its outcome
    * is known; the window closes at once */
   if (!offer_is(&es.st.rec)) offer_take(&es.st.rec);
   offer.state = ENC_OFFER_DONE;   /* without a clock it is only remembered here */
   if (!ub_payload_now(&offer.since)) { offer.state = ENC_OFFER_NOTNOW_QUEUED; nn_pump(); }
  }
  enc_close(); break;
 default: break;
 }
}
/* The payload's timer: the lease and the core's answers while open (the outcome of OK, the
 * record of another file: closed); else the question, when the core's record asks for it and
 * nothing else is on the screen (OPTIONS, the room, the timing window, a Helper page: it waits). */
void enc_tick(void) {
 struct ub_enc_state st;
 nn_pump();
 if (es.open) {
  int rc;
  rc = ub_enc_link(UB_ENC_QUERY, 0, 0, 0, &st);
  if (rc) return;   /* not answering now: the window stays as it is */
  /* the publisher lost or replaced (the link gives no record then), another publisher or file:
   * closed, also while waiting (that SET ends GONE in the core) */
  if (!st.have || st.server != es.st.server || !enc_same_source(&st.rec, &es.st.rec)) { enc_close_end(UB_OV_END_LOST); return; }
  if (es.waiting && !st.pending && st.seq != es.seen_seq) {
   es.seen_seq = st.seq; es.waiting = 0;
   if (st.outcome == UB_ENC_OUT_APPLIED) { enc_close_end(UB_OV_END_SELF); return; }
   if (st.outcome == UB_ENC_OUT_REFUSED) { es.st = st; es.refused = 1; enc_list(); enc_show(); return; }
   enc_close_end(UB_OV_END_LOST); return;   /* lost: stale, timed out, publisher gone */
  }
  return;
 }
 if (room_shown() || timing_shown() || m.active) return;
 if (options_shown()) return;   /* OPTIONS is up: ask once it closes */
 if (ub_enc_link(UB_ENC_QUERY, 0, 0, 0, &st) || !st.have || !(st.rec.flags & UB_ENC_ASK)) return;
 /* another offer starts over; a "Not now" still queued for the old one is dropped (its offer
  * ended), one already sent is left to the link */
 if (!offer_is(&st.rec)) offer_take(&st.rec);
 if (offer.state != ENC_OFFER_IDLE) return;   /* shown, its "Not now" out, or done */
 open_encoding(ENC_ASK);
}
/* ---- the Character Code row (0x5e) of Subtitle Settings ----
 * 3 live: a text file read from a code page (also with one reading: Advanced lists every
 * code); 2 grey: no file, .sup, Unicode; 0 hidden: no core */
unsigned int enc_row_state(int file) {
 struct ub_enc_state st;
 int rc = ub_enc_link(UB_ENC_QUERY, 0, 0, 0, &st);
 if (rc == UB_ENC_UNLINKED) return 0u;
 if (rc || !file || !st.have || (st.rec.flags & UB_ENC_UNICODE) || st.rec.count > UB_ENC_CANDS) return 2u;
 return 3u;
}
/* its value: "Auto", the choice in plain words, "Unicode", "-" (no file, .sup); 0 no core */
const char *enc_row_value(int file) {
 static struct ub_enc_state st;
 int rc = ub_enc_link(UB_ENC_QUERY, 0, 0, 0, &st);
 if (rc == UB_ENC_UNLINKED) return 0;
 if (rc || !file || !st.have) return "-";
 if (st.rec.flags & UB_ENC_UNICODE) return "Unicode";
 return enc_plain(st.rec.chosen);
}
