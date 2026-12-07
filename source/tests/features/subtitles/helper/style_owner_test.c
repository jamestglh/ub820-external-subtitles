/* The subtitle look's owner in engage (features/subtitles/helper/style_owner.h;
 * 4.7, 6.5; tests S1, S2, S2c, S3, S5, S6, S7, S8), inside the real subtitles module on
 * subtitle_startup_test's fixture (engage's loop and the store faked by engage_fakes.h, the
 * documents' domains registered as start() registers them). The bus call is the test's own: what
 * the handler answers (DONE with its body, BUSY, a refusal); the room's blobs are real blobs of this
 * process (platform/bus/blob.c in a private /tmp).
 *   S1  STYLE_SAVE all valid: DONE{generation}; both documents and Classic's pair installed together
 *       (the CONFIG stage of font_percent and position at that generation); the topic names the new
 *       generation and the documents as blobs holding exactly the sent bytes
 *   S2  a blob that cannot be read, or no room for the outgoing blob (BUSY): nothing installed
 *   S2c a draft based on another engage's epoch: R_STALE
 *   S3  per-component settlement: the look settled on attachment 1, Your style on attachment 2 (a
 *       swap between them) show their own media_gen; a later Classic-only save leaves a pending look
 *       pending in the topic
 *   S5  the before document: base == frozen -> 1, base == expected_base -> 0, another base -> 2,
 *       base absent -> 0
 *   S6  three buffers: V1 saved, frozen into a flush, V2 and V3 saved meanwhile: compose writes V1,
 *       SAVED settles V1's generation, V3 stays dirty for the next flush, whose base stays V3's own (V2's publication):
 *       the stick's V1 is kept as before (4.7 O4: SAVED with a newer change pending promotes nothing)
 *   S7  a late view: replaces a clean document (expected_base the view's); ignored while unsaved
 *       or frozen
 *   S8  no look document: the topic's look ref all zero, look_hash 0
 *   S9  a blob put that fails (the publisher's slots all held by the test: a real failure): a new look's view keeps
 *       the published look (its ref and hash, known), through a republish and an identical view; the owner's step
 *       tries again only once its time came (then it moves the time forward), and publishes the new look with a new
 *       generation once a slot is free; a present look whose first put fails is not known (no ref, not "no look")
 *   S10 a STYLE_SAVE's base and a lag: the stick's new look read but its blob due:
 *       a room save is BUSY before any effect; after the recovery, a draft based before it keeps the stick's bytes as
 *       .before (unknown base), one based on the recovered generation does not (S11 lag_busy: the BUSY)
 *   S11 the publication record (4.7 O1-O4): known_bump (a confirmed absence is a new generation),
 *       view_bytes (a clean view: its bytes the base of a draft based on its publication), view_ignored (a view while
 *       dirty, an identical view: no generation), settle_clean_promotes, settle_pending_keeps, admit_range (in range,
 *       older, future, zero, the room's base of another epoch), yours_unknown, swap_bytes (another attachment's view) */
#define main subtitle_startup_main
#include "tests/features/subtitles/subtitle_startup_test.c"
#undef main
#include "platform/bus/blob.h"

struct ub_module *const ub_modules[] = {&ub_module_external_subtitles, 0};
/* ---- the bus call as the server hands it over, and its answer ---- */
struct ub_bus_call { struct ub_bus_op op; struct ub_bus_peer peer; const uint8_t *body; uint16_t len; int kind; int32_t result; uint32_t done_gen; int done_fails; };
enum { A_NONE, A_DONE, A_BUSY, A_REFUSE };
const struct ub_bus_op *ub_bus_call_op(const struct ub_bus_call *c) { return &c->op; }
const struct ub_bus_peer *ub_bus_call_peer(const struct ub_bus_call *c) { return &c->peer; }
const uint8_t *ub_bus_call_body(const struct ub_bus_call *c, uint16_t *len) { *len = c->len; return c->body; }
int ub_bus_done(struct ub_bus_call *c, int32_t result, const void *body, uint16_t len) {
 assert(c->kind == A_NONE && len == UB_SYS_DONE_BYTES);
 if (c->done_fails) { c->kind = A_BUSY; return 1; }   /* the bus could not send it: nothing may be committed */
 c->kind = A_DONE; c->result = result; c->done_gen = ub_bus_get32(body); return 0;
}
/* GREEN (STYLE_GREEN_COMMIT) is green_two_hop_test's: never asked here */
struct ub_bus_ref ub_bus_call_pending(const struct ub_bus_call *c) { struct ub_bus_ref r; (void)c; memset(&r, 0, sizeof r); return r; }
int ub_bus_defer(struct ub_bus_call *c, uint32_t ms, struct ub_bus_ref *ref) { (void)c; (void)ms; (void)ref; abort(); }
int ub_bus_busy(struct ub_bus_call *c, uint32_t retry) { (void)retry; assert(c->kind == A_NONE); c->kind = A_BUSY; return 0; }
int ub_bus_refuse(struct ub_bus_call *c, int32_t result) { assert(c->kind == A_NONE); c->kind = A_REFUSE; c->result = result; return 0; }
/* the module's start-up hint (SYS_BDPLAY_HINT) is initial_on_test's; never answered here */
int ub_bus_answer(struct ub_bus_call *c, int32_t result, uint32_t aux, const void *body, uint16_t len) { (void)c; (void)result; (void)aux; (void)body; (void)len; abort(); }

static struct ub_bus_peer room;   /* the room's process: this one */
static struct ub_bus_blob_ref blob(const char *text) { struct ub_bus_blob_ref r; assert(!ub_bus_blob_put(text, (uint32_t)strlen(text), &r)); return r; }
/* One STYLE_SAVE from the room: what, the documents (0: none), Classic's pair; the call's answer. */
static struct ub_bus_call save(uint8_t what, const char *look, const char *yours, int fp, int pos, uint32_t base_gen, uint32_t epoch) {
 static uint8_t body[UB_STYLE_SAVE_BYTES];
 struct ub_style_save s; struct ub_bus_call c;
 memset(&s, 0, sizeof s); memset(&c, 0, sizeof c);
 s.base_epoch = epoch; s.base_generation = base_gen; s.what = what; s.font_percent = (int16_t)fp; s.position = (int16_t)pos;
 if (look) s.look = blob(look);
 if (yours) s.yours = blob(yours);
 ub_style_save_put(body, &s);
 c.op.op = UB_STYLE_SAVE; c.peer = room; c.body = body; c.len = sizeof body;
 style_request(&c);
 if (look) ub_bus_blob_drop(&s.look);
 if (yours) ub_bus_blob_drop(&s.yours);
 return c;
}
static struct ub_style_topic topic(void) {
 uint8_t b[UB_STYLE_TOPIC_BYTES]; struct ub_style_topic t;
 assert(style_render(&ub_module_external_subtitles, b, sizeof b) == UB_STYLE_TOPIC_BYTES && !ub_style_topic_get(b, sizeof b, &t));
 return t;
}
/* the document the topic names, as a reader of engage's blobs gets it */
static int topic_doc(const struct ub_bus_blob_ref *ref, const char *want) {
 static char b[STYLE_DOC_MAX + 1]; struct ub_bus_peer eng = room; int32_t n = ub_bus_blob_get(&eng, ref, b, sizeof b - 1);
 return n == (int32_t)strlen(want) && !memcmp(b, want, (size_t)n);
}
static int active_is(unsigned i, const char *want) {
 const struct style_doc *d = &style_docs[i];
 return d->present && d->act_n == strlen(want) && !memcmp(d->buf[d->act], want, d->act_n);
}
static unsigned stages_of(const struct ub_option *o, uint32_t chg) {
 unsigned n = 0; for (unsigned i = 0; i < fx.stages && i < FX_STAGES; i++) if (fx.stage[i].o == o && fx.stage[i].chg == chg) n++; return n;
}
static void settle(uint8_t domain, uint32_t mark, int saved, uint32_t gen) {
 struct ub_store_event ev; memset(&ev, 0, sizeof ev);
 ev.kind = UB_STORE_EV_DOMAIN_SETTLED; ev.domain = domain; ev.u.settled.mark = mark; ev.u.settled.saved = saved;
 ev.u.settled.reason = saved == UB_STORE_SAVED ? 0 : UB_STORE_W_IO; ev.u.settled.media_gen = saved == UB_STORE_SAVED ? gen : 0;
 fx_domain_event(domain, &ev);
}
static void view_at(uint8_t domain, const char *text, uint32_t media_gen) {
 struct ub_store_event ev; memset(&ev, 0, sizeof ev);
 ev.kind = UB_STORE_EV_DOMAIN_VIEWED; ev.domain = domain; ev.source = text ? UB_STORE_SRC_TARGET : UB_STORE_SRC_ABSENT; ev.verified = 1;
 ev.u.view.media_gen = media_gen; ev.u.view.bytes = (const uint8_t *)text; ev.u.view.n = text ? (uint32_t)strlen(text) : 0;
 fx_domain_event(domain, &ev);
}
static void view(uint8_t domain, const char *text) { view_at(domain, text, 1); }
static int sha_is(const char sha[65], const char *text) { char s[65]; style_sha((const uint8_t *)text, (uint32_t)strlen(text), s); return !strcmp(sha, s); }
static uint32_t freeze(unsigned i) { return fx.dom[i ? UB_STORE_D_STYLE_YOURS : UB_STORE_D_STYLE_LOOK]->freeze(fx.dom[i ? UB_STORE_D_STYLE_YOURS : UB_STORE_D_STYLE_LOOK]->user); }
static int compose(unsigned i, uint32_t mark, const char *base, int source, char *out, uint32_t cap) {
 uint32_t used = 0; int rc = style_docs[i].dom.compose(&style_docs[i], mark, (const uint8_t *)(base ? base : ""), base ? (uint32_t)strlen(base) : 0u, source, (uint8_t *)out, cap - 1, &used);
 out[rc >= 0 ? used : 0] = 0; return rc;
}

int main(void) {
 static const char V1[] = "[subtitle_style]\npreset = soft-grey\n", V2[] = "[subtitle_style]\npreset = clean\n", V3[] = "[subtitle_style]\npreset = yellow\n";
 static const char Y1[] = "[subtitle_style]\npreset = cinema-box\n", ST[] = "[subtitle_style]\npreset = classic\n";
 static char out[STYLE_DOC_MAX + 1];
 struct ub_bus_call c; struct ub_style_topic t; uint32_t g, m;
 unsigned cases = 0;
 const struct ub_option *fp_o, *pos_o;
 mkdir(UB_BUS_ROOT, 0700); mkdir(UB_BUS_BLOB_DIR, 0700);
 { uint64_t b = 0; assert(!ub_bus_proc_birth((uint32_t)getpid(), &b)); room.pid = (uint32_t)getpid(); room.birth = b; room.role = UB_BUS_ROLE_DISPSRV; }
 fx_reset(); fx.write_enabled = 1;
 start(&ub_module_external_subtitles);
 fp_o = ub_option_find(ID, "font_percent"); pos_o = ub_option_find(ID, "position");
 assert(style_ready && fp_o && pos_o && fx.dom[UB_STORE_D_STYLE_LOOK] && fx.dom[UB_STORE_D_STYLE_YOURS]);
 /* S8: no look document (Classic, a fresh stick); S11 known_bump: the first confirmed absence changes what readers see
  * (nothing to a confirmed "no look") without any bytes changing: a new generation, never the one published before */
 t = topic(); g = style_generation; assert(t.generation == g && !t.known && style_docs[0].pub_kind == BASE_UNKNOWN);
 view(UB_STORE_D_STYLE_LOOK, 0);
 assert(style_generation == g + 1 && style_docs[0].pub_kind == BASE_ABSENT && style_docs[0].pub_from == g + 1);
 view(UB_STORE_D_STYLE_YOURS, 0);
 assert(style_generation == g + 2 && style_docs[1].pub_kind == BASE_ABSENT && style_docs[1].pub_from == g + 2);
 view(UB_STORE_D_STYLE_LOOK, 0); assert(style_generation == g + 2);   /* nothing changed: no generation */
 t = topic(); assert(ub_style_ref_zero(&t.look) && !t.look_hash && ub_style_ref_zero(&t.yours) && t.known == 3); cases++;
 /* S2c: another engage's draft */
 c = save(UB_STYLE_W_LOOK, V1, 0, 0, 0, t.generation, style_epoch + 1); assert(c.kind == A_REFUSE && c.result == UB_SYS_R_STALE); cases++;
 /* S1: the look, Your style and Classic's pair at once */
 g = style_generation;
 c = save(UB_STYLE_W_ALL, V1, Y1, 130, -3, g, style_epoch);
 assert(c.kind == A_DONE && !c.result && c.done_gen == g + 1 && style_generation == g + 1);
 assert(active_is(0, V1) && active_is(1, Y1) && style_docs[0].version == g + 1 && style_docs[1].version == g + 1);
 assert(stages_of(fp_o, g + 1) == 1 && stages_of(pos_o, g + 1) == 1 && disc_style.font_percent == 130 && disc_style.position == -3);
 assert(fx.changed_dom[UB_STORE_D_STYLE_LOOK] && fx.changed_dom[UB_STORE_D_STYLE_YOURS]);
 t = topic();
 assert(t.generation == g + 1 && t.font_percent == 130 && t.position == -3 && topic_doc(&t.look, V1) && topic_doc(&t.yours, Y1) && t.look_hash);
 assert(t.comp[UB_STYLE_C_LOOK].version == g + 1 && t.comp[UB_STYLE_C_LOOK].saved == UB_SYS_SAVED_NONE && t.comp[UB_STYLE_C_CLASSIC].version == g + 1); cases++;
 /* S2: a blob that cannot be read; a DONE that cannot be sent: nothing installed */
 {
  static uint8_t body[UB_STYLE_SAVE_BYTES]; struct ub_style_save s; unsigned stages = fx.stages;
  memset(&s, 0, sizeof s); s.base_epoch = style_epoch; s.base_generation = style_generation; s.what = UB_STYLE_W_LOOK;
  s.look = blob(V2); ub_bus_blob_drop(&s.look);                       /* gone before engage reads it */
  ub_style_save_put(body, &s); memset(&c, 0, sizeof c); c.op.op = UB_STYLE_SAVE; c.peer = room; c.body = body; c.len = sizeof body;
  style_request(&c);
  assert(c.kind == A_REFUSE && c.result == UB_SYS_R_BLOB && style_generation == g + 1 && active_is(0, V1) && fx.stages == stages);
  s.look = blob(V2); ub_style_save_put(body, &s); memset(&c, 0, sizeof c); c.op.op = UB_STYLE_SAVE; c.peer = room; c.body = body; c.len = sizeof body;
  c.done_fails = 1; style_request(&c); ub_bus_blob_drop(&s.look);
  assert(c.kind == A_BUSY && style_generation == g + 1 && active_is(0, V1) && fx.stages == stages);
  cases++;
 }
 /* S3: the look settles on attachment 1; Your style after a swap on attachment 2 */
 m = fx.dom[UB_STORE_D_STYLE_LOOK]->freeze(fx.dom[UB_STORE_D_STYLE_LOOK]->user);
 test_log[0] = 0;
 settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1);
 /* one log line when a look save settles: "saved" only for SAVED, no empty reason */
 { char want[96]; snprintf(want, sizeof want, "subtitle look: the look of generation %u saved\n", (unsigned)(g + 1));
   assert(strstr(test_log, want) && !strstr(test_log, "(none)") && !strstr(test_log, "Your style of")); }
 m = fx.dom[UB_STORE_D_STYLE_YOURS]->freeze(fx.dom[UB_STORE_D_STYLE_YOURS]->user);
 settle(UB_STORE_D_STYLE_YOURS, m, UB_STORE_SAVED, 2);
 settle(UB_STORE_D_STYLE_YOURS, m, UB_STORE_SAVED, 2);                 /* a settlement with nothing of it: no line */
 { char want[96]; snprintf(want, sizeof want, "subtitle look: Your style of generation %u saved\n", (unsigned)(g + 1));
   char *at = strstr(test_log, want); assert(at && !strstr(at + 1, want)); }
 fx_settle(fp_o, g + 1, UB_STORE_SAVED, 0, 2); fx_settle(pos_o, g + 1, UB_STORE_SAVED, 0, 2);
 t = topic();
 { uint8_t reason; assert(t.comp[UB_STYLE_C_LOOK].saved == UB_STORE_SAVED_V && t.comp[UB_STYLE_C_LOOK].media_gen == 1);
   assert(t.comp[UB_STYLE_C_YOURS].saved == UB_STORE_SAVED_V && t.comp[UB_STYLE_C_YOURS].media_gen == 2);
   assert(ub_style_save_view(&t, UB_STYLE_W_ALL, g + 1, &reason) == UB_STYLE_V_SAVED_SPLIT); }
 /* a pending look stays pending in the topic when a Classic-only save follows */
 c = save(UB_STYLE_W_LOOK, V2, 0, 0, 0, style_generation, style_epoch); assert(c.kind == A_DONE);
 { uint32_t look_gen = c.done_gen; uint8_t reason;
   c = save(UB_STYLE_W_CLASSIC, 0, 0, 125, -5, style_generation, style_epoch); assert(c.kind == A_DONE && c.done_gen == look_gen + 1);
   t = topic(); assert(t.comp[UB_STYLE_C_LOOK].version == look_gen && t.comp[UB_STYLE_C_LOOK].saved == UB_SYS_SAVED_NONE);
   assert(ub_style_save_view(&t, UB_STYLE_W_LOOK, look_gen, &reason) == UB_STYLE_V_PENDING); }
 cases++;
 /* S6: V1 ... the flush in flight carries the look frozen at its freeze */
 c = save(UB_STYLE_W_LOOK, V1, 0, 0, 0, style_generation, style_epoch); assert(c.kind == A_DONE);
 { uint32_t v1 = c.done_gen;
   m = fx.dom[UB_STORE_D_STYLE_LOOK]->freeze(fx.dom[UB_STORE_D_STYLE_LOOK]->user);
   c = save(UB_STYLE_W_LOOK, V2, 0, 0, 0, style_generation, style_epoch); assert(c.kind == A_DONE);
   c = save(UB_STYLE_W_LOOK, V3, 0, 0, 0, style_generation, style_epoch); assert(c.kind == A_DONE && active_is(0, V3));
   assert(compose(0, m, 0, UB_STORE_SRC_ABSENT, out, sizeof out) == 0 && !strcmp(out, V1));   /* the frozen V1, not the newer V3 */
   settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1);
   assert(style_docs[0].unit.last_chg == v1 && style_docs[0].unit.last_saved == UB_STORE_SAVED && ub_ledger_dirty(&style_docs[0].ledger, 0));
   t = topic(); assert(t.comp[UB_STYLE_C_LOOK].version == c.done_gen && t.comp[UB_STYLE_C_LOOK].saved == UB_SYS_SAVED_NONE);
   /* the next flush writes V3 and settles it; V3's draft was based on V2's publication, never on the stick's V1 (a
    * SAVED with V3 pending promoted nothing): V1 is kept as before (S11 settle_pending_keeps) */
   assert(style_docs[0].base == BASE_HASH && sha_is(style_docs[0].base_sha, V2));
   m = fx.dom[UB_STORE_D_STYLE_LOOK]->freeze(fx.dom[UB_STORE_D_STYLE_LOOK]->user);
   assert(compose(0, m, V1, UB_STORE_SRC_TARGET, out, sizeof out) == 2 && !strcmp(out, V3));
   assert(compose(0, m, V2, UB_STORE_SRC_TARGET, out, sizeof out) == 0 && !strcmp(out, V3));
   settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1);
   assert(!ub_ledger_dirty(&style_docs[0].ledger, 0) && style_docs[0].unit.last_chg == c.done_gen); }
 cases++;
 /* S5: the before document of the next flush (expected_base: V3, published when the draft was based) */
 c = save(UB_STYLE_W_LOOK, V1, 0, 0, 0, style_generation, style_epoch); assert(c.kind == A_DONE);
 m = fx.dom[UB_STORE_D_STYLE_LOOK]->freeze(fx.dom[UB_STORE_D_STYLE_LOOK]->user);
 assert(compose(0, m, V1, UB_STORE_SRC_TARGET, out, sizeof out) == 1);   /* the stick holds exactly it: nothing written */
 assert(compose(0, m, V3, UB_STORE_SRC_TARGET, out, sizeof out) == 0);   /* the base it was based on */
 assert(compose(0, m, ST, UB_STORE_SRC_TARGET, out, sizeof out) == 2);   /* another version: kept as before first */
 assert(compose(0, m, 0, UB_STORE_SRC_ABSENT, out, sizeof out) == 0 && !strcmp(out, V1));
 settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1); cases++;
 /* S7: a late view replaces a clean document, is ignored while one is unsaved or frozen */
 g = style_generation;
 view(UB_STORE_D_STYLE_LOOK, ST); assert(active_is(0, ST) && style_generation == g + 1 && style_docs[0].base == BASE_HASH);
 t = topic(); assert(topic_doc(&t.look, ST));
 c = save(UB_STYLE_W_LOOK, V2, 0, 0, 0, style_generation, style_epoch); assert(c.kind == A_DONE);
 view(UB_STORE_D_STYLE_LOOK, V3); assert(active_is(0, V2));                       /* unsaved: ignored */
 m = fx.dom[UB_STORE_D_STYLE_LOOK]->freeze(fx.dom[UB_STORE_D_STYLE_LOOK]->user);
 view(UB_STORE_D_STYLE_LOOK, V3); assert(active_is(0, V2));                       /* frozen: ignored */
 settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1);
 view(UB_STORE_D_STYLE_LOOK, V3); assert(active_is(0, V3)); cases++;
 /* a Classic-only save settles in CONFIG; the module pass (kicked by CONFIG's settlement)
  * republishes STYLE with the settled component, once */
 c = save(UB_STYLE_W_CLASSIC, 0, 0, 118, -6, style_generation, style_epoch); assert(c.kind == A_DONE);
 bus_pass(&ub_module_external_subtitles);
 t = topic(); assert(t.comp[UB_STYLE_C_CLASSIC].version == c.done_gen && t.comp[UB_STYLE_C_CLASSIC].saved == UB_SYS_SAVED_NONE);
 { unsigned p = fx.publishes; uint8_t reason;
   fx_settle(fp_o, c.done_gen, UB_STORE_SAVED, 0, 3); fx_settle(pos_o, c.done_gen, UB_STORE_SAVED, 0, 3);
   bus_pass(&ub_module_external_subtitles); assert(fx.publishes == p + 1);
   t = topic(); assert(t.comp[UB_STYLE_C_CLASSIC].saved == UB_STORE_SAVED_V && t.comp[UB_STYLE_C_CLASSIC].media_gen == 3);
   assert(ub_style_save_view(&t, UB_STYLE_W_CLASSIC, c.done_gen, &reason) == UB_STYLE_V_SAVED);
   bus_pass(&ub_module_external_subtitles); assert(fx.publishes == p + 1); }   /* nothing new: not again */
 cases++;
 /* the owner checks every document with the room's parser before DONE: not UTF-8, an
  * embedded NUL, more than the room edits, too many lines: refused, nothing installed (also not the
  * valid other document of the same request); a bad line is a tolerated problem, as in the room */
 {
  static char big[RM_DOC_BYTES + 64], lines[RM_DOC_LINES * 2 + 64];
  static const char bad_utf8[] = "[subtitle_style]\npreset = yellow\n\xff\xfe broken\n";
  static const char nul[] = "[subtitle_style]\npreset = yellow\n\0x\n";
  static const char tolerated[] = "[subtitle_style]\npreset = yellow\nnot a key line\n[style]\ntext.color = nonsense\n";
  static uint8_t body[UB_STYLE_SAVE_BYTES]; struct ub_style_save s; unsigned stages = fx.stages; size_t k = 0;
  memcpy(big, "[subtitle_style]\npreset = yellow\n# ", 35); memset(big + 35, 'x', sizeof big - 37); big[sizeof big - 2] = '\n';
  while (k + 2 < sizeof lines - 1) { lines[k++] = '#'; lines[k++] = '\n'; }
  c = save(UB_STYLE_W_LOOK | UB_STYLE_W_YOURS, V1, Y1, 0, 0, style_generation, style_epoch); assert(c.kind == A_DONE);
  g = style_generation - 1; stages = fx.stages;
  c = save(UB_STYLE_W_LOOK, bad_utf8, 0, 0, 0, style_generation, style_epoch);
  assert(c.kind == A_REFUSE && c.result == UB_SYS_R_BLOB && style_generation == g + 1 && active_is(0, V1) && fx.stages == stages);
  c = save(UB_STYLE_W_LOOK | UB_STYLE_W_YOURS, V2, big, 0, 0, style_generation, style_epoch);
  assert(c.kind == A_REFUSE && c.result == UB_SYS_R_BLOB && style_generation == g + 1 && active_is(0, V1) && active_is(1, Y1));
  c = save(UB_STYLE_W_LOOK, lines, 0, 0, 0, style_generation, style_epoch);
  assert(c.kind == A_REFUSE && c.result == UB_SYS_R_BLOB && style_generation == g + 1 && active_is(0, V1));
  memset(&s, 0, sizeof s); s.base_epoch = style_epoch; s.base_generation = style_generation; s.what = UB_STYLE_W_LOOK;
  assert(!ub_bus_blob_put(nul, sizeof nul - 1, &s.look));
  ub_style_save_put(body, &s); memset(&c, 0, sizeof c); c.op.op = UB_STYLE_SAVE; c.peer = room; c.body = body; c.len = sizeof body;
  style_request(&c); ub_bus_blob_drop(&s.look);
  assert(c.kind == A_REFUSE && c.result == UB_SYS_R_BLOB && style_generation == g + 1 && active_is(0, V1));
  c = save(UB_STYLE_W_LOOK, tolerated, 0, 0, 0, style_generation, style_epoch);
  assert(c.kind == A_DONE && active_is(0, tolerated));
  /* the stick's own document the room would not open stays in effect as the stick has it (the
   * parser's verdict is logged; nothing of Helper writes over it) */
  m = fx.dom[UB_STORE_D_STYLE_YOURS]->freeze(fx.dom[UB_STORE_D_STYLE_YOURS]->user);
  settle(UB_STORE_D_STYLE_YOURS, m, UB_STORE_SAVED, 1);
  view(UB_STORE_D_STYLE_YOURS, bad_utf8); assert(active_is(1, bad_utf8));
  /* B4: a valid replacement of that unopenable document: the flush keeps the stick's
   * bytes as before first (2); Your style's base is unknown anyway (4.7 O3); the look's case, whose base hashes as
   * the stick's bytes, is S11's */
  c = save(UB_STYLE_W_YOURS, 0, Y1, 0, 0, style_generation, style_epoch); assert(c.kind == A_DONE && active_is(1, Y1));
  assert(style_docs[1].base == BASE_UNKNOWN);
  m = fx.dom[UB_STORE_D_STYLE_YOURS]->freeze(fx.dom[UB_STORE_D_STYLE_YOURS]->user);
  assert(compose(1, m, bad_utf8, UB_STORE_SRC_TARGET, out, sizeof out) == 2 && !strcmp(out, Y1));
  assert(compose(1, m, ST, UB_STORE_SRC_TARGET, out, sizeof out) == 2);           /* another valid version: as before */
  settle(UB_STORE_D_STYLE_YOURS, m, UB_STORE_SAVED, 1);
  /* GREEN's edit is checked by the parser after it is made: a look at the line
   * limit that the edit would push over it is refused (-1), nothing changed */
  { static uint8_t doc[RM_DOC_BYTES]; uint32_t dn = 0, before; unsigned lines = 0;
    dn += (uint32_t)snprintf((char *)doc, sizeof doc, "[subtitle_style]\npreset = classic\n"); lines = 2;
    while (lines < RM_DOC_LINES) { doc[dn++] = '#'; doc[dn++] = '\n'; lines++; }
    assert(style_doc_parse(doc, dn) == RM_DOC_OK); before = dn;
    assert(style_brightness_doc_apply(doc, &dn, RM_SCOPE_HDR, 50) == -1 && dn == before);
    dn = (uint32_t)snprintf((char *)doc, sizeof doc, "[subtitle_style]\npreset = classic\n");
    assert(!style_brightness_doc_apply(doc, &dn, RM_SCOPE_HDR, 50) && style_doc_parse(doc, dn) == RM_DOC_OK); }
  cases++;
 }
 /* S9 */
 {
  static const char V4[] = "[subtitle_style]\npreset = soft-grey\n# four\n", V5[] = "[subtitle_style]\npreset = clean\n# five\n";
  static char fb[UB_BUS_BLOB_LIVE_MAX + 1][40];
  struct ub_bus_blob_ref fill[UB_BUS_BLOB_LIVE_MAX + 1], probe; unsigned nfill = 0; struct ub_style_topic before; uint32_t g0; unsigned long long t0;
  m = fx.dom[UB_STORE_D_STYLE_LOOK]->freeze(fx.dom[UB_STORE_D_STYLE_LOOK]->user); settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1);
  assert(!ub_ledger_dirty(&style_docs[0].ledger, 0));
  view(UB_STORE_D_STYLE_LOOK, V4); before = topic(); assert(active_is(0, V4) && topic_doc(&before.look, V4) && (before.known & 1u));
  /* every slot of this publisher held */
  for (unsigned k = 0; k <= UB_BUS_BLOB_LIVE_MAX; k++) {
   snprintf(fb[k], sizeof fb[k], "filler %u", k);
   if (ub_bus_blob_put(fb[k], (uint32_t)strlen(fb[k]), &fill[nfill])) break;
   nfill++;
  }
  assert(nfill > 0 && nfill < UB_BUS_BLOB_LIVE_MAX && ub_bus_blob_put(V5, (uint32_t)strlen(V5), &probe));
  test_log[0] = 0; g0 = style_generation;
  view(UB_STORE_D_STYLE_LOOK, V5);
  assert(active_is(0, V5) && style_docs[0].blob_due && style_generation == g0 + 1);
  t = topic(); assert(t.generation == g0 + 1 && topic_doc(&t.look, V4) && t.look_hash == before.look_hash && (t.known & 1u));
  assert(strstr(test_log, "subtitle look: the look could not be published (no blob); the previous one stays in use"));
  /* a quiet period: a republish (the module pass) and an identical view change nothing */
  bus_pass(&ub_module_external_subtitles); view(UB_STORE_D_STYLE_LOOK, V5);
  t = topic(); assert(t.generation == g0 + 1 && topic_doc(&t.look, V4) && style_docs[0].blob_due);
  /* its time came, the slots still held: tried, still due, the next try a whole period later */
  style_docs[0].blob_retry_at = 0; t0 = ub_now_ms(); style_blob_step();
  t = topic(); assert(style_docs[0].blob_due && t.generation == g0 + 1 && topic_doc(&t.look, V4) && style_docs[0].blob_retry_at >= t0 + STYLE_BLOB_RETRY_MS);
  /* a slot free, its time not come: not tried */
  ub_bus_blob_drop(&fill[--nfill]);
  style_docs[0].blob_retry_at = ub_now_ms() + 60000ull; style_blob_step();
  t = topic(); assert(style_docs[0].blob_due && t.generation == g0 + 1 && topic_doc(&t.look, V4));
  /* its time came: published, a new generation (readers keyed by generation read it) */
  style_docs[0].blob_retry_at = 0; test_log[0] = 0; style_blob_step();
  t = topic();
  assert(!style_docs[0].blob_due && t.generation == g0 + 2 && topic_doc(&t.look, V5) && (t.known & 1u));
  assert(t.look_hash == style_fnv((const uint8_t *)V5, (uint32_t)strlen(V5)) && strstr(test_log, "subtitle look: the look published again"));
  /* no published look before (absent): a present look whose first put fails is not known yet */
  view(UB_STORE_D_STYLE_LOOK, 0); t = topic(); assert(ub_style_ref_zero(&t.look) && (t.known & 1u));   /* absent: "no look", known */
  while (nfill < UB_BUS_BLOB_LIVE_MAX && !ub_bus_blob_put(fb[nfill], (uint32_t)strlen(fb[nfill]), &fill[nfill])) nfill++;   /* every free slot held again */
  assert(ub_bus_blob_put(V4, (uint32_t)strlen(V4), &probe));
  view(UB_STORE_D_STYLE_LOOK, V4);
  t = topic(); assert(style_docs[0].blob_due && ub_style_ref_zero(&t.look) && !t.look_hash && !(t.known & 1u));
  ub_bus_blob_drop(&fill[--nfill]); style_docs[0].blob_retry_at = 0; style_blob_step();
  t = topic(); assert(!style_docs[0].blob_due && topic_doc(&t.look, V4) && (t.known & 1u));
  while (nfill) ub_bus_blob_drop(&fill[--nfill]);
  cases++;
 }
 /* S10 */
 {
  static const char A[] = "[subtitle_style]\npreset = soft-grey\n# A\n", B[] = "[subtitle_style]\npreset = yellow\n# B, the stick's\n";
  static const char D[] = "[subtitle_style]\npreset = soft-grey\n# A, the room's edit\n", E[] = "[subtitle_style]\npreset = yellow\n# B, the room's edit\n";
  static char fb[UB_BUS_BLOB_LIVE_MAX + 1][40];
  struct ub_bus_blob_ref fill[UB_BUS_BLOB_LIVE_MAX + 1], probe; unsigned nfill = 0, stages; uint32_t lag, rec;
  if (ub_ledger_dirty(&style_docs[0].ledger, 0)) { m = fx.dom[UB_STORE_D_STYLE_LOOK]->freeze(fx.dom[UB_STORE_D_STYLE_LOOK]->user); settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1); }
  view(UB_STORE_D_STYLE_LOOK, A); t = topic(); assert(topic_doc(&t.look, A) && style_docs[0].pub_from == style_generation);
  /* the stick's look changes to B (another device wrote it); its blob cannot be made: the topic keeps A */
  while (nfill < UB_BUS_BLOB_LIVE_MAX) { snprintf(fb[nfill], sizeof fb[nfill], "s10 filler %u", nfill); if (ub_bus_blob_put(fb[nfill], (uint32_t)strlen(fb[nfill]), &fill[nfill])) break; nfill++; }
  assert(ub_bus_blob_put(B, (uint32_t)strlen(B), &probe));
  view(UB_STORE_D_STYLE_LOOK, B); lag = style_generation;
  t = topic(); assert(style_docs[0].blob_due && t.generation == lag && topic_doc(&t.look, A) && style_docs[0].pub_from < lag);
  /* the room's draft D, made from A at the lag's generation: BUSY, nothing installed or staged */
  ub_bus_blob_drop(&fill[--nfill]); stages = fx.stages;   /* a slot for the room's own draft blob */
  c = save(UB_STYLE_W_LOOK, D, 0, 0, 0, lag, style_epoch);
  assert(c.kind == A_BUSY && active_is(0, B) && style_generation == lag && fx.stages == stages);
  /* the recovery: B published under a new generation, the readers' first chance to see B */
  style_docs[0].blob_retry_at = 0; style_blob_step(); rec = style_generation;
  t = topic(); assert(!style_docs[0].blob_due && rec == lag + 1 && style_docs[0].pub_from == rec && topic_doc(&t.look, B));
  /* the same draft again (the client's retry): based before rec, so B is kept as before */
  c = save(UB_STYLE_W_LOOK, D, 0, 0, 0, lag, style_epoch);
  assert(c.kind == A_DONE && active_is(0, D) && style_docs[0].base == BASE_UNKNOWN);
  m = fx.dom[UB_STORE_D_STYLE_LOOK]->freeze(fx.dom[UB_STORE_D_STYLE_LOOK]->user);
  assert(compose(0, m, B, UB_STORE_SRC_TARGET, out, sizeof out) == 2 && !strcmp(out, D));   /* the stick's B kept as before */
  settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1);
  /* control: a draft based on the generation that published what it was made from: its base stands */
  view(UB_STORE_D_STYLE_LOOK, B); t = topic(); assert(topic_doc(&t.look, B) && style_docs[0].pub_from == style_generation);
  c = save(UB_STYLE_W_LOOK, E, 0, 0, 0, style_generation, style_epoch);
  assert(c.kind == A_DONE && style_docs[0].base == BASE_HASH);
  m = fx.dom[UB_STORE_D_STYLE_LOOK]->freeze(fx.dom[UB_STORE_D_STYLE_LOOK]->user);
  assert(compose(0, m, B, UB_STORE_SRC_TARGET, out, sizeof out) == 0 && !strcmp(out, E));   /* B is what it was based on */
  settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1);
  while (nfill) ub_bus_blob_drop(&fill[--nfill]);
  cases++;
 }
 /* S11 */
 {
  static const char P[] = "[subtitle_style]\npreset = soft-grey\n# P, the stick's\n", Q[] = "[subtitle_style]\npreset = clean\n# Q, a room save\n";
  static const char R[] = "[subtitle_style]\npreset = yellow\n# R, a room save\n", O[] = "[subtitle_style]\npreset = yellow\n# O, another stick\n";
  static const char YA[] = "[subtitle_style]\npreset = cinema-box\n# YA\n", YB[] = "[subtitle_style]\npreset = cinema-box\n# YB\n";
  uint32_t pg, qg;
  for (unsigned i = 0; i < 2; i++) if (ub_ledger_dirty(&style_docs[i].ledger, 0)) { m = freeze(i); settle(i ? UB_STORE_D_STYLE_YOURS : UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1); }
  /* view_bytes: a clean view of new bytes is published at its own generation; a draft based on it has them as base */
  g = style_generation; view(UB_STORE_D_STYLE_LOOK, P); pg = style_generation;
  assert(pg == g + 1 && style_docs[0].pub_from == pg && style_docs[0].pub_kind == BASE_HASH && sha_is(style_docs[0].pub_sha, P));
  /* view_ignored: an identical view, and a view while the document is unsaved: nothing published, no generation */
  view(UB_STORE_D_STYLE_LOOK, P); assert(style_generation == pg && style_docs[0].pub_from == pg);
  c = save(UB_STYLE_W_LOOK, Q, 0, 0, 0, pg, style_epoch); qg = c.done_gen;
  assert(c.kind == A_DONE && style_docs[0].base == BASE_HASH && sha_is(style_docs[0].base_sha, P));   /* admit_range: in range */
  assert(style_docs[0].pub_from == qg && sha_is(style_docs[0].pub_sha, Q));
  view(UB_STORE_D_STYLE_LOOK, O); assert(style_generation == qg && active_is(0, Q) && style_docs[0].pub_from == qg);
  /* settle_clean_promotes: Q SAVED with nothing newer staged: the stick holds Q, the base */
  m = freeze(0);
  assert(compose(0, m, P, UB_STORE_SRC_TARGET, out, sizeof out) == 0 && !strcmp(out, Q));
  settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1);
  assert(style_docs[0].base == BASE_HASH && sha_is(style_docs[0].base_sha, Q));
  /* admit_range: older (based on P's publication, Q published since), future, zero: unknown, the stick's bytes kept */
  c = save(UB_STYLE_W_LOOK, R, 0, 0, 0, pg, style_epoch); assert(c.kind == A_DONE && style_docs[0].base == BASE_UNKNOWN);
  m = freeze(0); assert(compose(0, m, Q, UB_STORE_SRC_TARGET, out, sizeof out) == 2 && !strcmp(out, R)); settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1);
  g = style_generation;
  c = save(UB_STYLE_W_LOOK, Q, 0, 0, 0, g + 1, style_epoch); assert(c.kind == A_DONE && style_docs[0].base == BASE_UNKNOWN);   /* future */
  m = freeze(0); settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1);
  c = save(UB_STYLE_W_LOOK, R, 0, 0, 0, 0, style_epoch); assert(c.kind == A_DONE && style_docs[0].base == BASE_UNKNOWN);       /* zero */
  m = freeze(0); settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1);
  c = save(UB_STYLE_W_LOOK, Q, 0, 0, 0, style_generation, style_epoch + 1); assert(c.kind == A_REFUSE && c.result == UB_SYS_R_STALE);   /* another epoch */
  /* in range at the newest generation (R published by the last commit): R is the base */
  c = save(UB_STYLE_W_LOOK, Q, 0, 0, 0, style_generation, style_epoch); assert(c.kind == A_DONE && style_docs[0].base == BASE_HASH && sha_is(style_docs[0].base_sha, R));
  m = freeze(0); settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 1);
  /* swap_bytes: another attachment's view (media_gen 2) replaces the clean look and is published; a draft based before it
   * never read those bytes: kept as before; one based on it has them as base */
  g = style_generation; view_at(UB_STORE_D_STYLE_LOOK, O, 2);
  assert(style_generation == g + 1 && active_is(0, O) && style_docs[0].pub_from == g + 1 && sha_is(style_docs[0].pub_sha, O));
  c = save(UB_STYLE_W_LOOK, R, 0, 0, 0, g, style_epoch); assert(c.kind == A_DONE && style_docs[0].base == BASE_UNKNOWN);
  m = freeze(0); assert(compose(0, m, O, UB_STORE_SRC_TARGET, out, sizeof out) == 2 && !strcmp(out, R)); settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 2);
  view_at(UB_STORE_D_STYLE_LOOK, O, 2); g = style_generation; assert(active_is(0, O) && style_docs[0].pub_from == g);
  c = save(UB_STYLE_W_LOOK, R, 0, 0, 0, g, style_epoch); assert(c.kind == A_DONE && style_docs[0].base == BASE_HASH && sha_is(style_docs[0].base_sha, O));
  m = freeze(0); assert(compose(0, m, O, UB_STORE_SRC_TARGET, out, sizeof out) == 0); settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 2);
  /* B4 for the look: an unopenable stick look read and published, a draft based on it (its base hashes as the stick's
   * bytes): still kept as before */
  { static const char bad[] = "[subtitle_style]\npreset = yellow\n\xff\xfe broken\n";
    view_at(UB_STORE_D_STYLE_LOOK, bad, 2); g = style_generation; assert(active_is(0, bad));
    c = save(UB_STYLE_W_LOOK, R, 0, 0, 0, g, style_epoch); assert(c.kind == A_DONE && style_docs[0].base == BASE_HASH && sha_is(style_docs[0].base_sha, bad));
    m = freeze(0); assert(compose(0, m, bad, UB_STORE_SRC_TARGET, out, sizeof out) == 2); settle(UB_STORE_D_STYLE_LOOK, m, UB_STORE_SAVED, 2); }
  /* yours_unknown: Your style's base is never a read of the stick, whatever it was based on: the stick's kept as before */
  view_at(UB_STORE_D_STYLE_YOURS, YA, 2); g = style_generation; assert(active_is(1, YA) && style_docs[1].pub_from == g);
  c = save(UB_STYLE_W_YOURS, 0, YB, 0, 0, g, style_epoch); assert(c.kind == A_DONE && style_docs[1].base == BASE_UNKNOWN);
  m = freeze(1); assert(compose(1, m, YA, UB_STORE_SRC_TARGET, out, sizeof out) == 2 && !strcmp(out, YB)); settle(UB_STORE_D_STYLE_YOURS, m, UB_STORE_SAVED, 2);
  cases++;
 }
 printf("style_owner_test passed (%u cases: S1 S2 S2c S3 S5 S6 S7 S8 S9 S10 S11, Classic's settlement on STYLE, the one parser)\n", cases);
 return 0;
}
