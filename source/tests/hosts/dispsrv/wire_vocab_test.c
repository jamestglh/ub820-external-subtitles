/* One vocabulary per SUBTITLE wire value, at dispsrv's readers (with Helper's modules): every value of each table a
 * reader maps, over its whole range and past it, through the real menu payload and the link fake (as
 * subtitle_ui_wait_test builds them).
 *   V1 encodings: every UB_ST_ENC_* has its plain word and its stick name, Unicode as one class; the Advanced list in
 *      its display order; an undrawable reading named by its own letters
 *   V2 a SELECT refused with every reason, real, retired, zero, negative and past the end: never silent
 *   V3 every other end of a SELECT (receipt outcome and ticket state): "Preparing" never outlives its request
 *   V4 a brightness save's result: the picker's words are the class live_edit gives the same detail
 *   V5 a sync save's result: its class for every code
 *   V6 the edit parameter: each has its own PREVIEW coalescing key
 *   V7 one tick's notice: a SELECT's end is said whatever else settles in the same tick (a
 *      listing's answer, a fallback); a ticket lost before any word of its own says so; a restart's words stay over
 *      a lost ticket's; an APPLIED whose detail is not a SELECT's completion is never "Loaded"; an empty view's
 *      words claim no more than it searched (F8)
 *   V8 D5: an APPLIED SELECT's value (content | lost << 8): the loss line by its order, the overlay kept open for a
 *      loss, a damaged or unreadable empty file; an unreadable value claims nothing; the loss line is the SELECT's own */
#define main ub_wait_test_main
#include "tests/hosts/dispsrv/subtitle_ui_wait_test.c"
#undef main
#include "features/subtitles/helper/encoding_memory.h"

static unsigned failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static const char preparing[] = "Preparing the subtitle file...";

/* a SELECT admitted ("Preparing" shown), then ended as the caller says; the notice after it */
static const char *select_end(int terminal, uint8_t a, int32_t result, int32_t detail) {
 struct ub_item it = {UB_KIND_FILE, "b.srt", "/mnt/usb/sub/b.srt"}; uint32_t t;
 up(); sl.list_state = 1; fl_catalogue(UB_OK, 1, &it, "/mnt/usb/sub", 0); read_status(); m.needs_list = 0;
 m.active = 1; m.overlay = 1; m.ov_gen = 0; m.selected = 0; m.notice[0] = 0;
 choose_sub(); t = fl_last.ticket; fl_deferred(t); read_status();
 assert(!strcmp(m.notice, preparing));
 if (terminal) fl_receipt(t, a, result, detail, 0);
 else fl_outcome(t, a, 0, result, 0, 0);
 read_status(); read_status();
 m.active = 0; m.overlay = 0;
 return m.notice;
}
static int is_unicode(uint32_t e) { return e == UB_ST_ENC_UTF8 || e == UB_ST_ENC_UTF16LE || e == UB_ST_ENC_UTF16BE || e == UB_ST_ENC_UTF32LE || e == UB_ST_ENC_UTF32BE; }

static void v1_encodings(void) {
 /* the Advanced list as the viewer sees it today: by script family, Unicode (UTF-8) first, no UTF-16/32 */
 static const uint32_t advanced[] = {UB_ST_ENC_UTF8, UB_ST_ENC_CP1250, UB_ST_ENC_ISO8859_2, UB_ST_ENC_CP1252, UB_ST_ENC_ISO8859_15,
  UB_ST_ENC_CP1251, UB_ST_ENC_ISO8859_5, UB_ST_ENC_KOI8R, UB_ST_ENC_CP1253, UB_ST_ENC_ISO8859_7, UB_ST_ENC_CP1254,
  UB_ST_ENC_ISO8859_9, UB_ST_ENC_CP1257, UB_ST_ENC_ISO8859_13, UB_ST_ENC_CP1255, UB_ST_ENC_CP1256, UB_ST_ENC_GB2312};
 struct ub_enc_cand c;
 uint32_t e;
 CHECK(!strcmp(enc_plain(0), "Auto"), "enc 0: %s", enc_plain(0));
 for (e = 1; e < UB_ST_ENC_COUNT; e++) {
  CHECK(strcmp(enc_plain(e), "-"), "enc %u has no plain word", (unsigned)e);
  CHECK(ub_enc_name(e) != 0, "enc %u has no stick name", (unsigned)e);
  CHECK(!is_unicode(e) == !!strcmp(enc_plain(e), "Unicode"), "enc %u: \"%s\" (Unicode class)", (unsigned)e, enc_plain(e));
 }
 CHECK(!strcmp(enc_plain(UB_ST_ENC_COUNT), "-") && !ub_enc_name(UB_ST_ENC_COUNT), "past the end: %s", enc_plain(UB_ST_ENC_COUNT));
 memset(&es, 0, sizeof es); es.advanced = 1; es.mode = ENC_ROW; enc_list();
 CHECK(es.n == 1u + sizeof advanced / sizeof *advanced, "Advanced: %u rows", es.n);
 CHECK(es.enc[0] == 0 && !strcmp(es.text[0], "Auto"), "Advanced row 0");
 for (e = 0; e < sizeof advanced / sizeof *advanced && e + 1u < es.n; e++)
  CHECK(es.enc[e + 1u] == advanced[e] && es.text[e + 1u] && strchr(es.text[e + 1u], '('), "Advanced row %u: %u", (unsigned)e + 1u, (unsigned)es.enc[e + 1u]);
 /* a reading the menus' font cannot draw is named by its letters (U+0590.. Hebrew, U+0600.. Arabic), whatever
  * code page produced it */
 memset(&c, 0, sizeof c); c.enc = UB_ST_ENC_CP1255; snprintf(c.sample, sizeof c.sample, "\xd7\x90\xd7\x91");
 CHECK(strstr(enc_entry_text(&c), "Hebrew") != 0, "Hebrew sample: %s", enc_entry_text(&c));
 c.enc = UB_ST_ENC_ISO8859_2;
 CHECK(strstr(enc_entry_text(&c), "Hebrew") != 0, "Hebrew sample, another reading: %s", enc_entry_text(&c));
 memset(&c, 0, sizeof c); c.enc = UB_ST_ENC_CP1256; snprintf(c.sample, sizeof c.sample, "\xd8\xa7\xd8\xa8");
 CHECK(strstr(enc_entry_text(&c), "Arabic") != 0, "Arabic sample: %s", enc_entry_text(&c));
 printf("  V1 encodings done\n");
}
static void v2_why(void) {
 int32_t d;
 for (d = -1; d <= (int32_t)UB_SUBTITLE_WHY_COUNT; d++) {
  const char *n = select_end(1, UB_BUS_O_REFUSED, UB_PARSE_ERROR, d);
  int real = d > 0 && d < (int32_t)UB_SUBTITLE_WHY_COUNT && d != 4;
  CHECK(n[0] && strcmp(n, preparing), "WHY %d: \"%s\"", (int)d, n);
  if (!real) CHECK(!strcmp(n, "Subtitle file could not be read"), "WHY %d (no reason of its own): \"%s\"", (int)d, n);
  else if (d != UB_SUBTITLE_WHY_UNREADABLE) CHECK(strcmp(n, "Subtitle file could not be read"), "WHY %d has only the generic words", (int)d);
 }
 /* D4: the words of each of the 8 real reasons, NONE, the retired 4 and past the end, exactly: the picker's notice is
  * the one table's (subtitle_why.h), the controller's receipt line too (io_test R37) */
 {static const char *const golden[UB_SUBTITLE_WHY_COUNT + 1] = {
   "Subtitle file could not be read", "Subtitle file is too large", "Subtitle file could not be read", "Not a subtitle file",
   "Subtitle file could not be read", "Subtitle display unavailable", "Text subtitles unavailable; .sup files can still be shown",
   "Not enough memory for this subtitle file", "Subtitle file took too long to load", "Subtitle renderer could not start",
   "Subtitle file could not be read"};
  for (d = 0; d <= (int32_t)UB_SUBTITLE_WHY_COUNT; d++) {
   const char *n = select_end(1, UB_BUS_O_REFUSED, UB_PARSE_ERROR, d);
   CHECK(!strcmp(n, golden[d]) && !strcmp(ub_subtitle_why_text(d), golden[d]), "WHY %d: \"%s\", table \"%s\"", (int)d, n, ub_subtitle_why_text(d));
  }
  CHECK(!strcmp(ub_subtitle_why_text(-1), golden[0]), "WHY -1: %s", ub_subtitle_why_text(-1));}
 printf("  V2 refusal reasons done\n");
}
static void v3_select_ends(void) {
 const char *n;
 n = select_end(1, UB_BUS_O_APPLIED, UB_OK, UB_SUBTITLE_NORMAL); CHECK(strstr(n, "Loaded b.srt") != 0, "APPLIED: %s", n);
 n = select_end(1, UB_BUS_O_STALE, UB_STALE, 0); CHECK(!n[0], "STALE: \"%s\"", n);
 n = select_end(1, UB_BUS_O_PREEMPTED, UB_STALE, 0); CHECK(!n[0], "PREEMPTED: \"%s\"", n);
 n = select_end(1, UB_BUS_O_ABORTED, 0, 0); CHECK(!n[0], "ABORTED: \"%s\"", n);
 n = select_end(1, UB_BUS_O_EXPIRED, 0, 0); CHECK(!strcmp(n, "The subtitle file was not ready in time"), "EXPIRED: \"%s\"", n);
 n = select_end(1, UB_BUS_O_NONE, 0, 0); CHECK(!strcmp(n, "The subtitle file may not have loaded; choose it again"), "NONE: \"%s\"", n);
 n = select_end(0, UB_BUS_M_LOST, 0, 0); CHECK(!strcmp(n, "The subtitle file may not have loaded; choose it again"), "LOST: \"%s\"", n);
 n = select_end(0, UB_BUS_M_DONE, 0, 0); CHECK(!n[0], "DONE: \"%s\"", n);
 n = select_end(0, UB_BUS_M_COALESCED, 0, 0); CHECK(!n[0], "COALESCED: \"%s\"", n);
 n = select_end(0, UB_BUS_M_REFUSED, UB_SUB_E_PLAYBACK, 0); CHECK(strstr(n, "Playback changed") != 0, "REFUSED: \"%s\"", n);
 n = select_end(0, UB_BUS_M_ABANDONED, 0, 0); CHECK(strstr(n, "busy opening") != 0, "ABANDONED: \"%s\"", n);
 /* a notice that is not this request's own is left alone by a silent end (a restart said the same tick) */
 {struct ub_item it = {UB_KIND_FILE, "b.srt", "/mnt/usb/sub/b.srt"}; uint32_t t;
  up(); sl.list_state = 1; fl_catalogue(UB_OK, 1, &it, "/mnt/usb/sub", 0); read_status(); m.needs_list = 0;
  m.selected = 0; choose_sub(); t = fl_last.ticket; fl_deferred(t); read_status();
  ui_copy(m.notice, "Helper restarted; reading the USB stick again", sizeof m.notice);
  fl_receipt(t, UB_BUS_O_ABORTED, 0, 0, 0); read_status();
  CHECK(!strcmp(m.notice, "Helper restarted; reading the USB stick again"), "a silent end cleared another notice: \"%s\"", m.notice);}
 printf("  V3 SELECT ends done\n");
}
static void v4_brightness(void) {
 int32_t d;
 for (d = 0; d <= (int32_t)UB_SUB_BRIGHT_END; d++) {
  struct ub_edit_q q; int e = le_save_end(UB_LIVE_BRIGHTNESS, d);
  memset(&q, 0, sizeof q); q.end = e; q.detail = d; m.notice[0] = 0; brightness_ended(&q);
  if (e == UB_EDIT_END_SAVED) CHECK(!strcmp(m.notice, "Text brightness saved"), "bright %d saved: %s", (int)d, m.notice);
  else if (e == UB_EDIT_END_UNCONFIRMED) CHECK(strstr(m.notice, "unconfirmed") != 0, "bright %d unconfirmed: %s", (int)d, m.notice);
  else CHECK(e == UB_EDIT_END_NOT_SAVED && strstr(m.notice, "not saved") != 0, "bright %d (class %d): %s", (int)d, e, m.notice);
 }
 CHECK(le_save_end(UB_LIVE_BRIGHTNESS, UB_SUB_BRIGHT_END) == UB_EDIT_END_NOT_SAVED, "an unknown brightness result is not saved");
 /* the ends that are not a save keep their own words (the default branch) */
 {struct ub_edit_q q; memset(&q, 0, sizeof q); q.end = UB_EDIT_END_LOST; m.notice[0] = 0; brightness_ended(&q);
  CHECK(m.notice[0] && !strstr(m.notice, "saved"), "LOST: %s", m.notice);}
 printf("  V4 brightness results done\n");
}
static void v5_sync_save(void) {
 int32_t d;
 for (d = 0; d <= (int32_t)UB_SYNC_SAVE_END; d++) {
  int e = le_save_end(UB_LIVE_SYNC, d);
  int want = d == UB_SYNC_SAVE_SAVED || d == UB_SYNC_SAVE_LATER ? UB_EDIT_END_SAVED : d == UB_SYNC_SAVE_UNKNOWN ? UB_EDIT_END_UNCONFIRMED : UB_EDIT_END_NOT_SAVED;
  CHECK(e == want, "sync save %d: class %d, want %d", (int)d, e, want);
 }
 printf("  V5 sync save results done\n");
}
static void v6_params(void) {
 uint32_t p, q;
 for (p = 0; p < UB_LIVE_END; p++) for (q = p + 1u; q < UB_LIVE_END; q++)
  CHECK(ub_sub_edit_key(7, p) != ub_sub_edit_key(7, q), "params %u and %u share a key", (unsigned)p, (unsigned)q);
 printf("  V6 edit parameters done\n");
}
/* the picker with one file listed, a SELECT of it sent (DEFERRED when admitted) */
static uint32_t v7_chosen(int admitted) {
 struct ub_item it = {UB_KIND_FILE, "b.srt", "/mnt/usb/sub/b.srt"}; uint32_t t;
 up(); sl.list_state = 1; fl_catalogue(UB_OK, 1, &it, "/mnt/usb/sub", 0); read_status(); m.needs_list = 0;
 m.active = 1; m.overlay = 1; m.ov_gen = 0; m.kind = PAGE_SUBS; m.view = VIEW_FOLDERS; m.selected = 0; m.notice[0] = 0;
 choose_sub(); t = fl_last.ticket;
 if (admitted) { fl_deferred(t); read_status(); assert(!strcmp(m.notice, preparing)); }
 return t;
}
static void v7_one_tick(void) {
 static const char unsure[] = "The subtitle file may not have loaded; choose it again";
 struct ub_item it = {UB_KIND_FILE, "b.srt", "/mnt/usb/sub/b.srt"};
 struct ub_item dirs[2] = {{UB_KIND_DIR, "x", "/mnt/usb/x"}, {UB_KIND_FILE, "a.srt", "/mnt/usb/a.srt"}};
 uint32_t t;
 /* F3: a SELECT refused and a partial listing answered in the same tick: the refusal is said */
 t = v7_chosen(1); assert(!send_request(UB_SUB_Q_LIST, "/mnt/usb/sub"));
 fl_receipt(t, UB_BUS_O_REFUSED, UB_PARSE_ERROR, UB_SUBTITLE_WHY_NOT_SUBTITLES, 0);
 fl_catalogue(UB_LIMIT, 1, &it, "/mnt/usb/sub", "Folder limited to its first 64 entries; use subfolders"); read_status();
 CHECK(!strcmp(m.notice, "Not a subtitle file"), "refusal and a partial listing in one tick: \"%s\"", m.notice);
 /* a partial listing alone: the notice an earlier tick left goes, the catalogue's line says why */
 ui_copy(m.notice, "Not a subtitle file", sizeof m.notice); assert(!send_request(UB_SUB_Q_LIST, "/mnt/usb/sub"));
 ui_copy(m.notice, "Reading the USB stick; try again in a moment", sizeof m.notice);
 fl_catalogue(UB_LIMIT, 1, &it, "/mnt/usb/sub", "Folder limited to its first 64 entries; use subfolders"); read_status();
 CHECK(!m.notice[0], "a partial listing left an older notice: \"%s\"", m.notice);
 /* F3: a SELECT refused and the All view's folder fallback in the same tick: the refusal is said, the view changes */
 t = v7_chosen(1); m.view = VIEW_ALL; assert(!send_request(UB_SUB_Q_LIST_FLAT, "/mnt/usb"));
 fl_receipt(t, UB_BUS_O_REFUSED, UB_PARSE_ERROR, UB_SUBTITLE_WHY_TOO_LARGE, 0);
 fl_catalogue_kind(UB_LIST_FALLBACK, UB_OK, 2, dirs, "/mnt/usb", "More than 64 subtitle files: showing folders"); read_status();
 CHECK(!strcmp(m.notice, "Subtitle file is too large") && m.view == VIEW_FOLDERS, "refusal and a fallback in one tick: \"%s\" view %u", m.notice, m.view);
 /* F3: SENT, then LOST before any word of its own (never DEFERRED): its outcome cannot be known, and is said */
 t = v7_chosen(0); fl_outcome(t, UB_BUS_M_LOST, 0, 0, 0, 0); read_status();
 CHECK(!strcmp(m.notice, unsure), "SENT then LOST: \"%s\"", m.notice);
 /* a restart in the same tick explains a lost ticket (the bus reports the old incarnation's tickets LOST): its words stay */
 t = v7_chosen(1); fl_new_engine(1); fl_outcome(t, UB_BUS_M_LOST, 0, 0, 0, 0); read_status();
 CHECK(!strcmp(m.notice, "Helper restarted; reading the USB stick again"), "restart and a lost SELECT: \"%s\"", m.notice);
 /* F4: APPLIED with a detail that is not a SELECT's completion (NORMAL, EMPTY): never "Loaded", the overlay stays */
 {static const int32_t odd[] = {UB_SUBTITLE_PENDING, UB_SUBTITLE_UNAVAILABLE, UB_SUBTITLE_STATE_END, -1};
  for (unsigned i = 0; i < sizeof odd / sizeof *odd; i++) {
   t = v7_chosen(1); fl_receipt(t, UB_BUS_O_APPLIED, UB_OK, odd[i], 0); read_status();
   CHECK(!strcmp(m.notice, unsure), "APPLIED detail %d: \"%s\"", (int)odd[i], m.notice);
  }}
 t = v7_chosen(1); fl_receipt(t, UB_BUS_O_APPLIED, UB_OK, UB_SUBTITLE_EMPTY, UB_CONTENT_EMPTY); read_status();
 CHECK(strstr(m.notice, "No subtitles found in b.srt") != 0, "APPLIED EMPTY: \"%s\"", m.notice);
 /* F8: an empty view's words claim no more than the view searched */
 up(); m.active = 1; m.kind = PAGE_SUBS; m.view = VIEW_ALL; assert(!send_request(UB_SUB_Q_LIST_FLAT, "/mnt/usb"));
 fl_catalogue_kind(UB_LIST_FLAT, UB_LIMIT, 0, 0, "/mnt/usb", "Some folders not searched"); read_status();
 CHECK(strstr(empty_text(), "where the USB stick could be read") != 0, "empty partial All view: %s", empty_text());
 m.view = VIEW_FOLDERS; assert(!send_request(UB_SUB_Q_LIST, "/mnt/usb/x"));
 fl_catalogue(UB_OK, 0, 0, "/mnt/usb/x", 0); read_status();
 CHECK(strstr(empty_text(), "in this folder") != 0, "empty subfolder: %s", empty_text());
 m.view = VIEW_ALL; assert(!send_request(UB_SUB_Q_LIST_FLAT, "/mnt/usb"));
 fl_catalogue_kind(UB_LIST_FLAT, UB_OK, 0, 0, "/mnt/usb", "No subtitle files on the USB stick"); read_status();
 CHECK(strstr(empty_text(), "found on the USB stick") != 0, "an empty complete All view: %s", empty_text());
 /* another engine (bdplay incarnation): the old one's list kind and folder are not shown as this one's */
 up(); sl.kind = UB_LIST_FALLBACK; strcpy(sl.dir, "/mnt/usb/x"); fl_new_engine(1);
 {struct sub_view v; sub_link_view(&v);
  CHECK(v.list_kind == UB_LIST_FOLDER && !v.dir[0], "after a new engine: kind %u dir \"%s\"", (unsigned)v.list_kind, v.dir);}
 m.active = 0; m.overlay = 0;
 printf("  V7 one tick's notice done\n");
}
static void v8_loss(void) {
 struct say s; uint32_t t;
 const char *ls = "Some subtitles in this file cannot be shown", *lc = "Some characters cannot be shown",
            *lr = "Right-to-left text is shown left to right";
 struct { int32_t detail, value; int close; const char *w, *w2; } c[] = {
  {UB_SUBTITLE_NORMAL, 0, 1, "Loaded b.srt   OPTION: back to the film", ""},
  {UB_SUBTITLE_NORMAL, UB_SUB_LOADED(UB_CONTENT_COMPLETE, 0), 1, "Loaded b.srt   OPTION: back to the film", ""},
  {UB_SUBTITLE_NORMAL, UB_SUB_LOADED(UB_CONTENT_PARTIAL, UB_SUB_LOST_SKIPPED), 0, "Loaded b.srt   OPTION: back to the film", 0},
  {UB_SUBTITLE_NORMAL, UB_SUB_LOADED(UB_CONTENT_PARTIAL, UB_SUB_LOST_CUT), 0, 0, 0},
  {UB_SUBTITLE_NORMAL, UB_SUB_LOADED(UB_CONTENT_PARTIAL, UB_SUB_LOST_REPLACED), 0, 0, 0},
  {UB_SUBTITLE_NORMAL, UB_SUB_LOADED(UB_CONTENT_PARTIAL, UB_SUB_LOST_NOFONT), 0, 0, 0},
  {UB_SUBTITLE_NORMAL, UB_SUB_LOADED(UB_CONTENT_PARTIAL, UB_SUB_LOST_RTL), 0, 0, 0},
  {UB_SUBTITLE_NORMAL, UB_SUB_LOADED(UB_CONTENT_PARTIAL, UB_SUB_LOST_ALL), 0, 0, 0},
  {UB_SUBTITLE_NORMAL, UB_SUB_LOADED(UB_CONTENT_PARTIAL, UB_SUB_LOST_REPLACED | UB_SUB_LOST_RTL), 0, 0, 0},
  {UB_SUBTITLE_NORMAL, UB_SUB_LOADED(UB_CONTENT_PARTIAL, UB_SUB_LOST_SKIPPED) | 1 << 16, 1, 0, ""},   /* a reserved bit */
  {UB_SUBTITLE_NORMAL, UB_SUB_LOADED(UB_CONTENT_END, UB_SUB_LOST_SKIPPED), 1, 0, ""},           /* content past the end */
  {UB_SUBTITLE_NORMAL, -1, 1, 0, ""},
  {UB_SUBTITLE_EMPTY, UB_CONTENT_EMPTY, 1, "No subtitles found in b.srt", ""},
  {UB_SUBTITLE_EMPTY, UB_SUB_LOADED(UB_CONTENT_EMPTY, UB_SUB_LOST_SKIPPED), 0, "No subtitle could be read in b.srt", ""},
  {UB_SUBTITLE_EMPTY, UB_CONTENT_TRUNCATED, 0, "Subtitle file damaged: b.srt", ""},
  {UB_SUBTITLE_EMPTY, UB_SUB_LOADED(UB_CONTENT_TRUNCATED, UB_SUB_LOST_REPLACED), 0, "Subtitle file damaged: b.srt", ""},   /* G4 */
  {UB_SUBTITLE_EMPTY, UB_SUB_LOADED(UB_CONTENT_EMPTY, UB_SUB_LOST_SKIPPED) | 1 << 16, 1, "No subtitles found in b.srt", ""},
 };
 const char *w2[] = {"", "", ls, ls, lc, lc, lr, ls, lc, "", "", "", "", "", "", "", ""};
 snprintf(sel_path, sizeof sel_path, "/mnt/usb/sub/b.srt");
 for (unsigned i = 0; i < sizeof c / sizeof *c; i++) {
  int r = select_notice(&s, c[i].detail, c[i].value);
  CHECK(r == c[i].close, "case %u: close %d", i, r);
  CHECK(!c[i].w || !strcmp(s.w, c[i].w), "case %u: \"%s\"", i, s.w);
  CHECK(!strcmp(s.w2, w2[i]), "case %u: line 2 \"%s\"", i, s.w2);
  if (c[i].detail == UB_SUBTITLE_NORMAL) CHECK(!strcmp(s.w, "Loaded b.srt   OPTION: back to the film"), "case %u: \"%s\"", i, s.w);
 }
 CHECK(!ub_subtitle_loss_text(0) && !strcmp(ub_subtitle_loss_text(UB_SUB_LOST_CUT | UB_SUB_LOST_NOFONT), ls), "table order");
 /* through the link: the SELECT's own loss line, gone with its notice, and a later clean load of the same file has none */
 t = v7_chosen(1); fl_receipt(t, UB_BUS_O_APPLIED, UB_OK, UB_SUBTITLE_NORMAL, UB_SUB_LOADED(UB_CONTENT_PARTIAL, UB_SUB_LOST_RTL)); read_status();
 CHECK(!strcmp(m.notice, "Loaded b.srt   OPTION: back to the film") && !strcmp(notice2.line, lr) && !strcmp(notice2.of, m.notice),
       "lossy load: \"%s\" / \"%s\"", m.notice, notice2.line);
 t = v7_chosen(1); fl_receipt(t, UB_BUS_O_APPLIED, UB_OK, UB_SUBTITLE_NORMAL, 0); read_status();
 CHECK(!strcmp(m.notice, "Loaded b.srt   OPTION: back to the film") && !notice2.line[0], "clean reload: \"%s\"", notice2.line);
 printf("  V8 loss words done\n");
}

int main(void) {
 v1_encodings(); v2_why(); v3_select_ends(); v4_brightness(); v5_sync_save(); v6_params(); v7_one_tick(); v8_loss();
 if (failures) { printf("wire_vocab_test FAILED: %u of %u checks\n", failures, checks); return 1; }
 printf("wire_vocab_test passed (%u checks)\n", checks);
 return 0;
}
