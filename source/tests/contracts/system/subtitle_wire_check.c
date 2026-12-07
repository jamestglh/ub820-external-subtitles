/* bdplay.sock's SUBTITLE bodies (features/subtitles/model/subtitle_wire.h): the mutation
 * bodies and the LIST request against golden bytes written from the offsets, page items, the STATUS, CATALOGUE and
 * ENC_OFFER topics round trip at every alignment, and the refusals (lengths, a NUL inside a path, a reserved field,
 * ranges, paths at and past their limits). Run by tests/run_tests.py: host unit subtitle_wire_check (sanitizers),
 * static for ARM under qemu (job system_headers). */
#include "features/subtitles/model/subtitle_wire.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void put32(uint8_t *b, unsigned o, uint32_t v) { b[o] = (uint8_t)v; b[o + 1] = (uint8_t)(v >> 8); b[o + 2] = (uint8_t)(v >> 16); b[o + 3] = (uint8_t)(v >> 24); }

static void mutations(void) {
 uint8_t raw[UB_SUB_ENC_BYTES + 8], g[UB_SUB_ENC_BYTES];
 for (unsigned a = 0; a < 4; a++) {   /* every alignment */
  uint8_t *b = raw + a; uint32_t gen = 0, lvl = 0;
  /* gen 4 B; level 8 B (at most 255) */
  ub_sub_gen_put(b, 0x01020304u); put32(g, 0, 0x01020304u); CHECK(!memcmp(b, g, 4));
  CHECK(!ub_sub_gen_get(b, 4, &gen) && gen == 0x01020304u); CHECK(ub_sub_gen_get(b, 5, &gen) == UB_BUS_E_LENGTH);
  ub_sub_level_put(b, 7, 200); put32(g, 0, 7); put32(g, 4, 200); CHECK(!memcmp(b, g, 8));
  CHECK(!ub_sub_level_get(b, 8, &gen, &lvl) && gen == 7 && lvl == 200);
  put32(b, 4, 256); CHECK(ub_sub_level_get(b, 8, &gen, &lvl) == -1);
  /* edit 16 B: {gen, edit, u16 param, u16 reserved, value} */
  {struct ub_sub_edit e = {9, 0x11223344u, UB_LIVE_SYNC, -1500}, d;
   ub_sub_edit_put(b, &e); memset(g, 0, 16); put32(g, 0, 9); put32(g, 4, 0x11223344u); g[8] = (uint8_t)UB_LIVE_SYNC; put32(g, 12, (uint32_t)-1500);
   CHECK(!memcmp(b, g, 16)); CHECK(!ub_sub_edit_get(b, 16, &d) && d.play_gen == 9 && d.edit == 0x11223344u && d.param == UB_LIVE_SYNC && d.value == -1500);
   b[10] = 1; CHECK(ub_sub_edit_get(b, 16, &d) == -1); b[10] = 0;                      /* a reserved byte */
   put32(b, 4, 0); CHECK(ub_sub_edit_get(b, 16, &d) == -1);                             /* edit 0 */
   ub_sub_edit_put(b, &e); b[8] = (uint8_t)(UB_LIVE_SYNC + 1u); CHECK(ub_sub_edit_get(b, 16, &d) == -1);   /* a param */
   CHECK(ub_sub_edit_get(b, 15, &d) == UB_BUS_E_LENGTH);
   CHECK(ub_sub_edit_key(5, UB_LIVE_SYNC) != ub_sub_edit_key(5, UB_LIVE_BRIGHTNESS) && ub_sub_edit_key(0, 0));}
  /* enc 52 B: {gen, session, record seq, enc, flags, key[32]} */
  {struct ub_sub_enc e, d; memset(&e, 0, sizeof e); e.play_gen = 1; e.text_session = 2; e.record_seq = 3; e.enc = 4; e.flags = UB_ENC_SET_ASKED; memset(e.key, 0x5a, 32);
   ub_sub_enc_put(b, &e); put32(g, 0, 1); put32(g, 4, 2); put32(g, 8, 3); put32(g, 12, 4); put32(g, 16, UB_ENC_SET_ASKED); memset(g + 20, 0x5a, 32);
   CHECK(!memcmp(b, g, UB_SUB_ENC_BYTES)); CHECK(!ub_sub_enc_get(b, UB_SUB_ENC_BYTES, &d) && !memcmp(&d.key, e.key, 32) && d.record_seq == 3);
   put32(b, 16, 0x80); CHECK(ub_sub_enc_get(b, UB_SUB_ENC_BYTES, &d) == -1);           /* an unknown flag */
   ub_sub_enc_put(b, &e); put32(b, 4, 0); CHECK(ub_sub_enc_get(b, UB_SUB_ENC_BYTES, &d) == -1);   /* no session */
   CHECK(ub_sub_enc_get(b, UB_SUB_ENC_BYTES - 1u, &d) == UB_BUS_E_LENGTH);}
 }
}
static void select_body(void) {
 uint8_t raw[UB_SUB_SELECT_MAX + 4]; char p[UB_PATH_BYTES], got[UB_PATH_BYTES]; uint32_t gen;
 for (unsigned a = 0; a < 4; a++) {
  uint8_t *b = raw + a; uint16_t n;
  n = ub_sub_select_put(b, 5, "/mnt/usb/a.srt"); CHECK(n == 4u + 14u && b[0] == 5 && !memcmp(b + 4, "/mnt/usb/a.srt", 14));
  CHECK(!ub_sub_select_get(b, n, &gen, got) && gen == 5 && !strcmp(got, "/mnt/usb/a.srt"));
  memset(p, 'a', sizeof p); p[0] = '/'; p[UB_PATH_LIMIT] = 0;                              /* the longest path */
  n = ub_sub_select_put(b, 5, p); CHECK(n == UB_SUB_SELECT_MAX && !ub_sub_select_get(b, n, &gen, got) && !strcmp(got, p));
  p[UB_PATH_LIMIT] = 'a'; p[UB_PATH_LIMIT + 1] = 0; CHECK(!ub_sub_select_put(b, 5, p));     /* one past */
  CHECK(!ub_sub_select_put(b, 5, ""));
  n = ub_sub_select_put(b, 5, "/mnt/x"); b[6] = 0; CHECK(ub_sub_select_get(b, n, &gen, got) == -1);   /* a NUL inside */
  CHECK(ub_sub_select_get(b, 4, &gen, got) == UB_BUS_E_LENGTH && ub_sub_select_get(b, UB_SUB_SELECT_MAX + 1u, &gen, got) == UB_BUS_E_LENGTH);
 }
}
static void list_body(void) {
 uint8_t raw[UB_SUB_LIST_MAX + 4]; struct ub_sub_list q, d;
 for (unsigned a = 0; a < 4; a++) {
  uint8_t *b = raw + a; uint16_t n;
  memset(&q, 0, sizeof q); strcpy(q.path, "/mnt/usb");
  n = ub_sub_list_put(b, &q); CHECK(n == 8u + 8u && !b[0] && !b[4] && !memcmp(b + 8, "/mnt/usb", 8));
  CHECK(!ub_sub_list_get(b, n, &d) && !strcmp(d.path, "/mnt/usb") && !d.cursor && !d.rev);
#ifdef __SANITIZE_ADDRESS__
  {/* all 241 bytes filled, no NUL, the request ending right there (a heap block of exactly that size: a read past the
    * array is the sanitizer's; host build only, where the address sanitizer runs) */
   struct ub_sub_list *h = malloc(offsetof(struct ub_sub_list, path) + UB_SUB_LIST_PATH_MAX + 1u);
   if (h) { h->cursor = h->rev = 0; memset(h->path, 'a', UB_SUB_LIST_PATH_MAX + 1u); h->path[0] = '/'; CHECK(!ub_sub_list_put(b, h)); free(h); }}
#endif
  memset(q.path, 'a', sizeof q.path); q.path[0] = '/';
  q.path[UB_SUB_LIST_PATH_MAX] = 0; n = ub_sub_list_put(b, &q); CHECK(n == UB_SUB_LIST_MAX && !ub_sub_list_get(b, n, &d) && strlen(d.path) == UB_SUB_LIST_PATH_MAX);
  memset(&q, 0, sizeof q); q.cursor = 3; q.rev = 9; n = ub_sub_list_put(b, &q);              /* a page: prefix only */
  CHECK(n == 8u && !ub_sub_list_get(b, n, &d) && d.cursor == 3 && d.rev == 9 && !d.path[0]);
  strcpy(q.path, "/x"); CHECK(!ub_sub_list_put(b, &q));                                      /* a page never names a path */
  CHECK(ub_sub_list_get(b, 7, &d) == UB_BUS_E_LENGTH);
 }
}
static void items(void) {
 uint8_t raw[UB_PATH_BYTES + 8]; struct ub_item it, d;
 for (unsigned a = 0; a < 4; a++) {
  uint8_t *b = raw + a; unsigned n;
  memset(&it, 0, sizeof it); it.kind = UB_KIND_FILE; strcpy(it.path, "/mnt/usb/sub/b.srt");
  n = ub_sub_item_put(b, sizeof raw - a, &it); CHECK(n == 2u + 18u && b[0] == UB_KIND_FILE && b[1] == 18);
  CHECK(ub_sub_item_get(b, n, &d) == n && d.kind == UB_KIND_FILE && !strcmp(d.path, it.path) && !strcmp(d.name, "b.srt"));
  CHECK(!ub_sub_item_get(b, n - 1u, &d));                                                    /* cut short */
  CHECK(!ub_sub_item_put(b, n - 1u, &it));                                                   /* no room */
  it.kind = UB_KIND_DIR; strcpy(it.name, ".."); strcpy(it.path, "/mnt/usb");
  n = ub_sub_item_put(b, sizeof raw - a, &it); CHECK(b[0] == UB_SUB_ITEM_PARENT && ub_sub_item_get(b, n, &d) == n && d.kind == UB_KIND_DIR && !strcmp(d.name, ".."));
  b[0] = 4; CHECK(!ub_sub_item_get(b, n, &d)); b[0] = UB_KIND_FILE; b[3] = 0; CHECK(!ub_sub_item_get(b, n, &d));   /* a kind; a NUL */
  memset(&it, 0, sizeof it); it.kind = UB_KIND_FILE; memset(it.path, 'a', UB_PATH_BYTES); it.path[0] = '/';   /* no NUL in the array */
  CHECK(!ub_sub_item_put(b, sizeof raw - a, &it));
 }
}
static void topics(void) {
 static uint8_t raw[UB_SUB_OFFER_BYTES + 4];
 for (unsigned a = 0; a < 4; a++) {
  uint8_t *b = raw + a;
  struct ub_sub_status s, d; struct ub_sub_cat c, dc; struct ub_enc_choice r, dr; uint32_t gen;
  memset(&s, 0, sizeof s); s.play_gen = 0x0a0b0c0du; s.flags = UB_SUB_F_ACTIVE | UB_SUB_F_ENABLED; s.subtitle_state = UB_SUBTITLE_NORMAL;
  s.display_intent = 1; s.edit_param = UB_LIVE_SYNC; s.edit_phase = UB_SUB_PHASE_PREVIEW; s.edit_id = 3; s.edit_owner = 77; s.text_level = 255;
  s.brightness_percent = 100; s.sync_ms = -2500; s.sync_gen = 4; s.saved.edit_id = 3; s.saved.value_ms = -2500; s.saved.saved = UB_SYNC_SAVE_SAVED;
  s.saved.media_gen = 6; strcpy(s.current, "/mnt/usb/sub/a.srt");
  ub_sub_status_put(b, &s);
  CHECK(b[0] == 0x0d && b[UB_SUB_ST_O_STATE + 1] == 1 && b[UB_SUB_ST_O_SAVED] == 3 && b[UB_SUB_ST_O_SAVED + 16] == UB_SYNC_SAVE_SAVED &&
        !memcmp(b + UB_SUB_ST_O_CURRENT, "/mnt/usb/sub/a.srt", 19));
  CHECK(!ub_sub_status_get(b, UB_SUB_STATUS_BYTES, &d) && d.sync_ms == -2500 && d.saved.media_gen == 6 && !strcmp(d.current, s.current));
  b[UB_SUB_ST_O_SAVED + 18] = 1; CHECK(ub_sub_status_get(b, UB_SUB_STATUS_BYTES, &d) == -1); b[UB_SUB_ST_O_SAVED + 18] = 0;   /* reserved */
  b[UB_SUB_ST_O_LEVEL + 4] = 101; CHECK(ub_sub_status_get(b, UB_SUB_STATUS_BYTES, &d) == -1); b[UB_SUB_ST_O_LEVEL + 4] = 100;
  CHECK(ub_sub_status_get(b, UB_SUB_STATUS_BYTES - 1u, &d) == UB_BUS_E_LENGTH);
  /* every save code the controller writes (UNKNOWN included: its own 25 s end) reads back; one past the last is
   * refused. A reader bound left behind an appended code drops every STATUS after such a save (the UI freezes on
   * the last one it read) */
  for (unsigned v = UB_SYNC_SAVE_NONE; v <= UB_SYNC_SAVE_MAX + 1u; v++) {
   s.saved.saved = (uint8_t)v; ub_sub_status_put(b, &s);
   if (v <= UB_SYNC_SAVE_MAX) CHECK(!ub_sub_status_get(b, UB_SUB_STATUS_BYTES, &d) && d.saved.saved == v && d.saved.edit_id == 3 && d.edit_id == 3);
   else CHECK(ub_sub_status_get(b, UB_SUB_STATUS_BYTES, &d) == -1);
  }
  CHECK(UB_SYNC_SAVE_MAX == UB_SYNC_SAVE_UNKNOWN);   /* the last code today: a new one moves the bound with it */
  s.saved.saved = UB_SYNC_SAVE_SAVED;
  memset(&c, 0, sizeof c); c.rev = 2; c.list_id = 5; c.pending_id = 6; c.result = UB_LIMIT; c.count = UB_MAX_ITEMS; strcpy(c.dir, "/mnt/usb"); strcpy(c.message, "cut");
  ub_sub_cat_put(b, &c); CHECK(!ub_sub_cat_get(b, UB_SUB_CAT_BYTES, &dc) && dc.list_id == 5 && dc.pending_id == 6 && dc.count == UB_MAX_ITEMS && !strcmp(dc.message, "cut"));
  put32(b, 16, UB_MAX_ITEMS + 1u); CHECK(ub_sub_cat_get(b, UB_SUB_CAT_BYTES, &dc) == -1);
  /* C.19: the listing's kind, appended at +404: every value read back as written, its end refused; a body without
   * it (the 404 bytes before C.19) is short */
  for (unsigned k = 0; k <= UB_LIST_KIND_END; k++) {
   c.kind = k; ub_sub_cat_put(b, &c); CHECK(ub_bus_get32(b + UB_SUB_CAT_O_KIND) == k);
   CHECK(k < UB_LIST_KIND_END ? !ub_sub_cat_get(b, UB_SUB_CAT_BYTES, &dc) && dc.kind == k : ub_sub_cat_get(b, UB_SUB_CAT_BYTES, &dc) == -1);
  }
  c.kind = UB_LIST_FALLBACK; ub_sub_cat_put(b, &c); CHECK(ub_sub_cat_get(b, UB_SUB_CAT_O_KIND, &dc) == UB_BUS_E_LENGTH);
  memset(&r, 0, sizeof r); r.seq = 8; r.session = 9; memset(r.key, 0x33, 32); strcpy(r.path, "/mnt/usb/c.srt"); r.count = 2; r.asked = 2; r.confidence = 40;
  r.cand[0].enc = 4; strcpy(r.cand[0].sample, "zażółć"); r.cand[1].enc = 6;
  ub_sub_offer_put(b, 12, &r);
  CHECK(!ub_sub_offer_get(b, UB_SUB_OFFER_BYTES, &gen, &dr) && gen == 12 && dr.seq == 8 && dr.session == 9 && dr.count == 2 && !strcmp(dr.cand[0].sample, "zażółć") && !memcmp(dr.key, r.key, 32));
  put32(b, UB_SUB_OF_O_FIELDS + 16, UB_ENC_CANDS + 1u); CHECK(ub_sub_offer_get(b, UB_SUB_OFFER_BYTES, &gen, &dr) == -1);
 }
}
/* the room: ROOM_PREVIEW 56 B and ROOM_STOP 4 B against golden bytes, their refusals; ROOM_ENGINE and
 * ROOM_SHOWN 12 B; every alignment */
static void room(void) {
 uint8_t raw[UB_SUB_ROOM_PREVIEW_BYTES + 8], g[UB_SUB_ROOM_PREVIEW_BYTES];
 for (unsigned a = 0; a < 4; a++) {
  uint8_t *b = raw + a; uint32_t seq = 0;
  struct ub_sub_room_preview p, d; struct ub_sub_room_engine e, de; struct ub_sub_room_shown s, ds;
  memset(&p, 0, sizeof p); p.seq = 0x01020304u; memset(p.look.sha256, 0xab, 32); p.look.size = 77; p.profile = UB_SUB_RP_HDR;
  p.plate = 10; p.frame = 3; p.sample = UB_SUB_ROOM_SAMPLE_FILM; p.font_percent = 150; p.position = -32;
  ub_sub_room_preview_put(b, &p);
  memset(g, 0, sizeof g); put32(g, 0, 0x01020304u); memset(g + 4, 0xab, 32); put32(g, 36, 77);
  g[44] = UB_SUB_RP_HDR; g[45] = 10; g[46] = 3; g[47] = 4; g[48] = 150; g[50] = (uint8_t)-32; g[51] = 0xff;
  CHECK(!memcmp(b, g, UB_SUB_ROOM_PREVIEW_BYTES));
  CHECK(!ub_sub_room_preview_get(b, UB_SUB_ROOM_PREVIEW_BYTES, &d) && d.seq == p.seq && d.look.size == 77 && d.look.sha256[31] == 0xab &&
        d.profile == UB_SUB_RP_HDR && d.plate == 10 && d.frame == 3 && d.sample == 4 && d.font_percent == 150 && d.position == -32);
  CHECK(ub_sub_room_preview_get(b, UB_SUB_ROOM_PREVIEW_BYTES - 1u, &d) == UB_BUS_E_LENGTH);
  CHECK(ub_sub_room_preview_get(b, UB_SUB_ROOM_PREVIEW_BYTES + 1u, &d) == UB_BUS_E_LENGTH);
  {static const struct { unsigned at; uint8_t v; } bad[] = {
    {0, 0}, {44, 0}, {44, 4}, {45, 11}, {46, 4}, {47, 5}, {52, 1}, {40, 1}, {48, 89}};   /* a fact out of range, a reserved byte */
   for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
    ub_sub_room_preview_put(b, &p);
    if (bad[i].at == 0) put32(b, 0, 0); else if (bad[i].at == 48) { b[48] = 89; b[49] = 0; } else b[bad[i].at] = bad[i].v;
    CHECK(ub_sub_room_preview_get(b, UB_SUB_ROOM_PREVIEW_BYTES, &d) == -1);
   }}
  ub_sub_room_preview_put(b, &p); b[50] = 33; b[51] = 0; CHECK(ub_sub_room_preview_get(b, UB_SUB_ROOM_PREVIEW_BYTES, &d) == -1);   /* height 33 */
  p.position = UB_SUB_ROOM_NO_POSITION; p.font_percent = 0; memset(&p.look, 0, sizeof p.look);                    /* none of them, no look */
  ub_sub_room_preview_put(b, &p); CHECK(!ub_sub_room_preview_get(b, UB_SUB_ROOM_PREVIEW_BYTES, &d) && d.position == UB_SUB_ROOM_NO_POSITION && !d.font_percent && !d.look.size);
  ub_sub_room_stop_put(b, 9); put32(g, 0, 9); CHECK(!memcmp(b, g, 4) && !ub_sub_room_stop_get(b, 4, &seq) && seq == 9);
  put32(b, 0, 0); CHECK(ub_sub_room_stop_get(b, 4, &seq) == -1); CHECK(ub_sub_room_stop_get(b, 5, &seq) == UB_BUS_E_LENGTH);
  e.profile = UB_SUB_RP_DV; e.subtitles = UB_SUB_RS_PGS; e.canvas = 1; e.style_epoch = 0xa1b2c3d4u; e.style_generation = 7;
  ub_sub_room_engine_put(b, &e); memset(g, 0, 12); g[0] = UB_SUB_RP_DV; g[1] = UB_SUB_RS_PGS; g[2] = 1; put32(g, 4, 0xa1b2c3d4u); put32(g, 8, 7);
  CHECK(!memcmp(b, g, 12) && !ub_sub_room_engine_get(b, 12, &de) && de.profile == UB_SUB_RP_DV && de.canvas == 1 && de.style_epoch == 0xa1b2c3d4u && de.style_generation == 7);
  CHECK(!ub_sub_room_engine_get(b, 16, &de));                     /* a longer body: a newer minor's, its first 12 bytes */
  CHECK(ub_sub_room_engine_get(b, 11, &de) == UB_BUS_E_LENGTH);
  b[2] = 2; CHECK(ub_sub_room_engine_get(b, 12, &de) == -1); b[2] = 1; b[3] = 1; CHECK(ub_sub_room_engine_get(b, 12, &de) == -1);
  s.session = 3; s.seq = 0xfffffffeu; s.render_us = 1234;
  ub_sub_room_shown_put(b, &s); put32(g, 0, 3); put32(g, 4, 0xfffffffeu); put32(g, 8, 1234);
  CHECK(!memcmp(b, g, 12) && !ub_sub_room_shown_get(b, 12, &ds) && ds.session == 3 && ds.seq == 0xfffffffeu && ds.render_us == 1234);
  CHECK(ub_sub_room_shown_get(b, 11, &ds) == UB_BUS_E_LENGTH);
  put32(b, 0, 0); CHECK(ub_sub_room_shown_get(b, 12, &ds) == -1);                  /* a seq without a session */
  put32(b, 0, 5); put32(b, 4, 0); CHECK(ub_sub_room_shown_get(b, 12, &ds) == -1);  /* a session without a seq */
  memset(b, 0, 12); CHECK(!ub_sub_room_shown_get(b, 12, &ds) && !ds.session);     /* the empty record */
  put32(b, 8, 20); CHECK(ub_sub_room_shown_get(b, 12, &ds) == -1);                 /* empty with a time */
 }
}
/* One vocabulary per wire value: every enum-valued field reads back over its whole range, and its end
 * is refused, so a value appended right above the end is read at both ends with no other edit; a bound left at a
 * named member fails here for the appended value */
static void ranges(void) {
 struct ub_sub_status s, d; struct ub_sub_edit e, de; struct ub_sub_room_preview p, dp; struct ub_sub_room_engine n, dn;
 uint8_t b[UB_SUB_STATUS_BYTES], eb[UB_SUB_EDIT_BYTES], pb[UB_SUB_ROOM_PREVIEW_BYTES], nb[UB_SUB_ROOM_ENGINE_BYTES];
 static const struct { const char *name; unsigned end; } F[] = {
  {"subtitle_state", UB_SUBTITLE_STATE_END}, {"display_intent", UB_DISPLAY_INTENT_END}, {"edit_param", UB_LIVE_END},
  {"edit_phase", UB_SUB_PHASE_END}, {"recover_engine", UB_RECOVER_END}, {"saved", UB_SYNC_SAVE_END}};
 for (unsigned f = 0; f < sizeof F / sizeof *F; f++)
  for (unsigned v = 0; v <= F[f].end; v++) {
   memset(&s, 0, sizeof s); s.edit_id = 3; s.saved.edit_id = 3;
   if (f == 0) s.subtitle_state = (uint8_t)v;
   if (f == 1) s.display_intent = (uint8_t)v;
   if (f == 2) s.edit_param = (uint8_t)v;
   if (f == 3) s.edit_phase = (uint8_t)v;
   if (f == 4) s.recover_engine = v;
   if (f == 5) s.saved.saved = (uint8_t)v;
   ub_sub_status_put(b, &s);
   if (v < F[f].end) {
    unsigned got;
    if (ub_sub_status_get(b, sizeof b, &d)) { printf("  %s %u refused\n", F[f].name, v); CHECK(0); continue; }
    /* accepted is not enough: the value read is the value written */
    got = f == 0 ? d.subtitle_state : f == 1 ? d.display_intent : f == 2 ? d.edit_param : f == 3 ? d.edit_phase :
          f == 4 ? d.recover_engine : d.saved.saved;
    if (got != v) { printf("  %s %u read as %u\n", F[f].name, v, got); CHECK(0); }
   }
   else if (ub_sub_status_get(b, sizeof b, &d) != -1) { printf("  %s %u (its end) read\n", F[f].name, v); CHECK(0); }
  }
 for (unsigned v = 0; v <= UB_LIVE_END; v++) {
  memset(&e, 0, sizeof e); e.play_gen = 1; e.edit = 9; e.param = v; ub_sub_edit_put(eb, &e);
  CHECK(v < UB_LIVE_END ? !ub_sub_edit_get(eb, sizeof eb, &de) && de.param == v : ub_sub_edit_get(eb, sizeof eb, &de) == -1);
 }
 for (unsigned v = 0; v <= UB_SUB_RP_END; v++) {
  memset(&p, 0, sizeof p); p.seq = 1; p.profile = (uint8_t)v; p.position = UB_SUB_ROOM_NO_POSITION; ub_sub_room_preview_put(pb, &p);
  CHECK((v >= UB_SUB_RP_SDR && v < UB_SUB_RP_END) == !ub_sub_room_preview_get(pb, sizeof pb, &dp) && (v < UB_SUB_RP_SDR || v >= UB_SUB_RP_END || dp.profile == v));
  memset(&n, 0, sizeof n); n.profile = (uint8_t)v; ub_sub_room_engine_put(nb, &n);
  CHECK((v < UB_SUB_RP_END) == !ub_sub_room_engine_get(nb, sizeof nb, &dn) && (v >= UB_SUB_RP_END || dn.profile == v));
 }
 for (unsigned v = 0; v <= UB_SUB_RS_END; v++) {
  memset(&n, 0, sizeof n); n.subtitles = (uint8_t)v; ub_sub_room_engine_put(nb, &n);
  CHECK((v < UB_SUB_RS_END) == !ub_sub_room_engine_get(nb, sizeof nb, &dn) && (v >= UB_SUB_RS_END || dn.subtitles == v));
 }
 {static const unsigned end[3] = {UB_SUB_ROOM_PLATES, UB_SUB_ROOM_FRAMES, UB_SUB_ROOM_SAMPLES};
  for (unsigned k = 0; k < 3; k++) for (unsigned v = 0; v <= end[k]; v++) {
   memset(&p, 0, sizeof p); p.seq = 1; p.profile = UB_SUB_RP_SDR; p.position = UB_SUB_ROOM_NO_POSITION;
   if (k == 0) p.plate = (uint8_t)v;
   if (k == 1) p.frame = (uint8_t)v;
   if (k == 2) p.sample = (uint8_t)v;
   ub_sub_room_preview_put(pb, &p);
   CHECK((v < end[k]) == !ub_sub_room_preview_get(pb, sizeof pb, &dp) && (v >= end[k] || (k == 0 ? dp.plate : k == 1 ? dp.frame : dp.sample) == v));
  }}
}
int main(void) {
 mutations(); select_body(); list_body(); items(); topics(); room(); ranges();
 if (fails) { printf("subtitle_wire_check FAILED (%d)\n", fails); return 1; }
 printf("subtitle_wire_check passed: gen, level, edit and enc bodies against golden bytes at every alignment, SELECT and LIST at and past their path limits (no read past a full array), page items (file, folder, parent, cut short, no room), STATUS (every save code, one past the last refused), CATALOGUE and ENC_OFFER round trips and their refusals; the room's ROOM_PREVIEW, ROOM_STOP, ROOM_ENGINE and ROOM_SHOWN against golden bytes and their refusals; every enum-valued field over its whole range, its end refused\n");
 return 0;
}
