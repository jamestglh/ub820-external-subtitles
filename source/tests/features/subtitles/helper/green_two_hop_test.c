/* GREEN's save on engage, with Helper, host only: STYLE_GREEN_COMMIT in the real
 * style owner (features/subtitles/helper/style_owner.h inside the real subtitles module, on subtitle_startup_test's
 * fixture: engage's loop, the store and CONFIG faked by engage_fakes.h). The bus call is the test's own: what the handler
 * answers (DONE with its body, DEFERRED with a ref, BUSY, a refusal) and the session's pending op of the family; the join's
 * receipt is what ub_engage_settle got. Cases:
 *   G1a  the exact join: the CONFIG change and the look generation both SAVED on one media_gen: SAVED with it, once
 *   G1b  both SAVED on two attachments (a stick swap between the settlements): NOT_SAVED W_CONTINUITY
 *   G1c  the look generation replaced by a room STYLE_SAVE before its freeze: NOT_SAVED W_SUPERSEDED
 *   G1d  the gate closed: DONE APPLIED_ONLY W_GATE at admission (applied, the CONFIG key staged), no join
 *   G1e  no verified stick: DONE NOT_SAVED with the state's reason
 *   G1f  PGS (not TEXT) and TEXT without a look document: CONFIG only, the look untouched
 *   G1g  either half UNKNOWN: UNKNOWN; a half NOT_SAVED: NOT_SAVED with its reason
 *   G1h  refusals before any effect: a percent over 100, a scope that does not go with is_text, play_gen 0
 *   G1i  a newer GREEN of the same session while the older is pending: the older ends first (W_SUPERSEDED), the newer
 *        admitted; the join table full: BUSY
 *   G1j  the look cannot take the edit (a document at the room's limits): CONFIG only, never SAVED (W_COMPOSE)
 *   G1k  an older look version (a room save) in flight settles SAVED while GREEN's own version is still pending: not
 *        GREEN's half; the join waits for exactly its version
 *   G1l  the CONFIG change's first settlement NOT_SAVED (W_IO) while the look is pending, then its retry SAVED and the look
 *        SAVED on the same stick: the join answers the first (NOT_SAVED W_IO), not the retry
 *   G1m  the look's blob cannot be put at GREEN's commit (the publisher's slots all held): the topic keeps the published
 *        look; the owner's step publishes GREEN's look with a new generation once a slot is free; the join still
 *        settles on GREEN's own look version
 *   G1n  the user story: GREEN's look cannot be published; the room saves a draft made from the look it
 *        could read (BUSY while the look is due, then the client's retry after the recovery): GREEN's edit is
 *        re-applied to it and the stick's look is kept as before
 *   G1o  recover_green_put: GREEN's look edit made while the look's blob is due (its own put fails too), the lag ended by
 *        the owner's step: GREEN's record moves to the recovered generation, so a room draft based on the topic of the lag
 *        (which showed the old bytes) gets GREEN's edit re-applied
 *   G1p  two_scopes: GREEN's edits of two scopes, then a room draft based before both: both re-applied (one record per
 *        scope); the join's look version is exactly the version GREEN committed (O1 never moves it)
 *   G1q  lag_ended_by_green: GREEN's HDR edit while due, then its All-screens edit whose own put succeeds (that put ends
 *        the lag, A11): the HDR record moves too, so a draft based on the lag's topic gets both
 *   GONE (10 G1's last clause): the join settles whatever became of the session (ub_engage_settle on its ref); that the
 *        bus then deletes the GONE session is the bus's own (bus_session_test, submem_cover_test K14). */
#define main subtitle_startup_main
#include "tests/features/subtitles/subtitle_startup_test.c"
#undef main
#include "platform/bus/blob.h"

struct ub_module *const ub_modules[] = {&ub_module_external_subtitles, 0};
struct ub_bus_call { struct ub_bus_op op; struct ub_bus_peer peer; const uint8_t *body; uint16_t len; int kind; int32_t result; uint32_t reason;
                     struct ub_bus_ref pending, ref; int busy_on_answer; };
enum { A_NONE, A_DONE, A_DEFER, A_BUSY, A_REFUSE };
static uint32_t next_ref = 1;
const struct ub_bus_op *ub_bus_call_op(const struct ub_bus_call *c) { return &c->op; }
const struct ub_bus_peer *ub_bus_call_peer(const struct ub_bus_call *c) { return &c->peer; }
const uint8_t *ub_bus_call_body(const struct ub_bus_call *c, uint16_t *len) { *len = c->len; return c->body; }
struct ub_bus_ref ub_bus_call_pending(const struct ub_bus_call *c) { return c->pending; }
int ub_bus_done(struct ub_bus_call *c, int32_t result, const void *body, uint16_t len) {
 assert(c->kind == A_NONE && len >= 4);
 if (c->busy_on_answer) { c->kind = A_BUSY; return 1; }
 c->kind = A_DONE; c->result = result; c->reason = ub_bus_get32(body); return 0;   /* GREEN's reason (STYLE_SAVE's: its generation) */
}
int ub_bus_defer(struct ub_bus_call *c, uint32_t ms, struct ub_bus_ref *ref) {
 assert(c->kind == A_NONE && ms == UB_STYLE_GREEN_DEFER_MS);
 if (c->busy_on_answer) { c->kind = A_BUSY; return 1; }
 memset(ref, 0, sizeof *ref); ref->seq = next_ref++; ref->session = 7; ref->gen = 1;
 c->kind = A_DEFER; c->ref = *ref; return 0;
}
int ub_bus_busy(struct ub_bus_call *c, uint32_t retry) { (void)retry; assert(c->kind == A_NONE); c->kind = A_BUSY; return 0; }
int ub_bus_refuse(struct ub_bus_call *c, int32_t result) { assert(c->kind == A_NONE); c->kind = A_REFUSE; c->result = result; return 0; }
int ub_bus_answer(struct ub_bus_call *c, int32_t result, uint32_t aux, const void *body, uint16_t len) { (void)c; (void)result; (void)aux; (void)body; (void)len; abort(); }

static const char V1[] = "[subtitle_style]\npreset = soft-grey\n", V2[] = "[subtitle_style]\npreset = clean\n";
static struct ub_bus_peer bdplay;
static const struct ub_option *bright;
static struct ub_bus_call green(unsigned percent, int is_text, unsigned scope, uint32_t play_gen, const struct ub_bus_ref *pending) {
 static uint8_t body[UB_STYLE_GREEN_BYTES];
 struct ub_style_green g; struct ub_bus_call c;
 memset(&g, 0, sizeof g); memset(&c, 0, sizeof c);
 g.percent = (uint16_t)percent; g.is_text = (uint8_t)is_text; g.scope = (uint8_t)scope; g.edit_id = 9; g.play_gen = play_gen;
 ub_style_green_put(body, &g);
 c.op.op = UB_STYLE_GREEN_COMMIT; c.peer = bdplay; c.body = body; c.len = sizeof body;
 if (pending) c.pending = *pending;
 style_green_request(&c);
 return c;
}
static void settle_look(int saved, uint32_t gen) {
 struct ub_store_event ev; uint32_t mark = fx.dom[UB_STORE_D_STYLE_LOOK]->freeze(fx.dom[UB_STORE_D_STYLE_LOOK]->user);
 memset(&ev, 0, sizeof ev);
 ev.kind = UB_STORE_EV_DOMAIN_SETTLED; ev.domain = UB_STORE_D_STYLE_LOOK; ev.u.settled.mark = mark; ev.u.settled.saved = saved;
 ev.u.settled.reason = saved == UB_STORE_SAVED ? 0 : UB_STORE_W_IO; ev.u.settled.media_gen = saved == UB_STORE_SAVED ? gen : 0;
 fx_domain_event(UB_STORE_D_STYLE_LOOK, &ev);
}
static void look_view(const char *text) {
 struct ub_store_event ev; memset(&ev, 0, sizeof ev);
 ev.kind = UB_STORE_EV_DOMAIN_VIEWED; ev.domain = UB_STORE_D_STYLE_LOOK; ev.source = text ? UB_STORE_SRC_TARGET : UB_STORE_SRC_ABSENT; ev.verified = 1;
 ev.u.view.media_gen = 1; ev.u.view.bytes = (const uint8_t *)text; ev.u.view.n = text ? (uint32_t)strlen(text) : 0;
 fx_domain_event(UB_STORE_D_STYLE_LOOK, &ev);
}
static void pass(void) { bus_pass(&ub_module_external_subtitles); }
static void verified(uint32_t gen) { fx.status.write_gate = 1; fx.status.media_state = UB_STORE_M_VERIFIED; fx.status.media_gen = gen; fx.status.media_reason = 0; }
/* a clean look on the stick (its earlier changes saved) */
static void clean_look(const char *text) {
 if (ub_ledger_dirty(&style_docs[0].ledger, 0)) settle_look(UB_STORE_SAVED, 1);
 look_view(text);
}
/* a room STYLE_SAVE of the look (DONE at once): the look's newest version */
static void room_save(const char *text) {
 struct ub_style_save s; static uint8_t body[UB_STYLE_SAVE_BYTES]; struct ub_bus_blob_ref r; struct ub_bus_call sc;
 memset(&s, 0, sizeof s); s.base_epoch = style_epoch; s.base_generation = style_generation; s.what = UB_STYLE_W_LOOK;
 assert(!ub_bus_blob_put(text, (uint32_t)strlen(text), &r)); s.look = r; ub_style_save_put(body, &s);
 memset(&sc, 0, sizeof sc); sc.op.op = UB_STYLE_SAVE; sc.peer = bdplay; sc.body = body; sc.len = sizeof body;
 style_request(&sc); ub_bus_blob_drop(&r); assert(sc.kind == A_DONE);   /* STYLE_SAVE's DONE carries the 4-byte generation */
}
/* the STYLE topic as engage renders it, and whether its look ref holds exactly a text containing want */
static struct ub_style_topic topic_now(void) {
 uint8_t b[UB_STYLE_TOPIC_BYTES]; struct ub_style_topic t;
 assert(style_render(&ub_module_external_subtitles, b, sizeof b) == UB_STYLE_TOPIC_BYTES && !ub_style_topic_get(b, sizeof b, &t));
 return t;
}
static int look_holds(const struct ub_style_topic *t, const char *want) {
 static char b[STYLE_DOC_MAX + 1]; int32_t n = ub_bus_blob_get(&bdplay, &t->look, b, sizeof b - 1);
 if (n <= 0) return 0;
 b[n] = 0; return strstr(b, want) != 0;
}
static int ends(unsigned before, int32_t result, int32_t detail, int32_t value) {
 return fx.settles == before + 1 && fx.settle_last.outcome == UB_BUS_O_APPLIED && fx.settle_last.result == result && fx.settle_last.detail == detail && fx.settle_last.value == value;
}
int main(void) {
 struct ub_bus_call c, c2; unsigned cases = 0, n; uint32_t v, gen0;
 mkdir(UB_BUS_ROOT, 0700); mkdir(UB_BUS_BLOB_DIR, 0700);
 { uint64_t b = 0; assert(!ub_bus_proc_birth((uint32_t)getpid(), &b)); bdplay.pid = (uint32_t)getpid(); bdplay.birth = b; bdplay.role = UB_BUS_ROLE_BDPLAY; }
 fx_reset(); fx.write_enabled = 1; verified(3);
 start(&ub_module_external_subtitles);
 bright = ub_option_find(ID, "brightness");
 assert(style_ready && bright && style_bright_opt == bright);
 clean_look(V1);
 /* G1a */
 n = fx.settles; c = green(40, 1, UB_STYLE_SCOPE_HDR, 5, 0);
 assert(c.kind == A_DEFER && *bright->value == 40 && fx.stage[fx.stages - 1].o == bright && fx.stage[fx.stages - 1].chg == style_green_chg);
 v = style_generation; assert(style_docs[0].version == v && strstr((const char *)style_docs[0].buf[style_docs[0].act], "40%"));   /* the look's new generation */
 assert(strstr((const char *)style_docs[0].buf[style_docs[0].act], "[style.hdr]"));                 /* in the scope the save carried */
 pass(); assert(fx.settles == n);                                         /* nothing settled yet */
 fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); pass(); assert(fx.settles == n);   /* the look still to come */
 settle_look(UB_STORE_SAVED, 3); pass();
 assert(ends(n, UB_STORE_SAVED, UB_STORE_W_NONE, 3) && fx.settle_last.ref.seq == c.ref.seq);
 pass(); assert(fx.settles == n + 1); cases++;                            /* once */
 /* G1b */
 n = fx.settles; c = green(41, 1, UB_STYLE_SCOPE_BASE, 5, 0); assert(c.kind == A_DEFER);
 settle_look(UB_STORE_SAVED, 4); fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); pass();
 assert(ends(n, UB_STORE_NOT_SAVED, UB_STORE_W_CONTINUITY, 0)); cases++;
 /* G1c: a room save replaces GREEN's look generation before its freeze */
 n = fx.settles; c = green(42, 1, UB_STYLE_SCOPE_BASE, 5, 0); assert(c.kind == A_DEFER);
 { struct ub_style_save s; static uint8_t body[UB_STYLE_SAVE_BYTES]; struct ub_bus_blob_ref r; struct ub_bus_call sc;
   memset(&s, 0, sizeof s); s.base_epoch = style_epoch; s.base_generation = style_generation; s.what = UB_STYLE_W_LOOK;
   assert(!ub_bus_blob_put(V2, (uint32_t)strlen(V2), &r)); s.look = r; ub_style_save_put(body, &s);
   memset(&sc, 0, sizeof sc); sc.op.op = UB_STYLE_SAVE; sc.peer = bdplay; sc.body = body; sc.len = sizeof body;
   /* STYLE_SAVE's DONE carries the 4-byte generation: answered by the same fake */
   style_request(&sc); ub_bus_blob_drop(&r); assert(sc.kind == A_DONE); }
 fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); pass();
 assert(ends(n, UB_STORE_NOT_SAVED, UB_STORE_W_SUPERSEDED, 0)); cases++;
 settle_look(UB_STORE_SAVED, 3);
 /* G1d: the gate closed */
 n = fx.settles; fx.status.write_gate = 0; gen0 = style_generation;
 c = green(43, 1, UB_STYLE_SCOPE_BASE, 5, 0);
 assert(c.kind == A_DONE && c.result == UB_STORE_APPLIED_ONLY && c.reason == UB_STORE_W_GATE && *bright->value == 43 && style_generation == gen0 + 1);
 pass(); assert(fx.settles == n); cases++;                                /* no join */
 settle_look(UB_STORE_SAVED, 3);
 /* G1e: no verified stick */
 verified(3); fx.status.media_state = UB_STORE_M_READABLE; fx.status.media_reason = UB_STORE_W_UNVERIFIABLE;
 c = green(44, 0, 0, 5, 0); assert(c.kind == A_DONE && c.result == UB_STORE_NOT_SAVED && c.reason == UB_STORE_W_UNVERIFIABLE); cases++;
 verified(3);
 /* G1f: PGS, and TEXT with no look document: CONFIG only */
 n = fx.settles; gen0 = style_generation; c = green(45, 0, 0, 5, 0); assert(c.kind == A_DEFER && style_generation == gen0);
 fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); pass(); assert(ends(n, UB_STORE_SAVED, UB_STORE_W_NONE, 3));
 clean_look(0); assert(!style_docs[0].present);
 n = fx.settles; gen0 = style_generation; c = green(46, 1, UB_STYLE_SCOPE_DV, 5, 0); assert(c.kind == A_DEFER && style_generation == gen0 && !style_docs[0].present);
 fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); pass(); assert(ends(n, UB_STORE_SAVED, UB_STORE_W_NONE, 3)); cases++;
 clean_look(V1);
 /* G1g */
 n = fx.settles; c = green(47, 1, UB_STYLE_SCOPE_BASE, 5, 0);
 fx_settle(bright, style_green_chg, UB_STORE_UNKNOWN, UB_STORE_W_IO, 0); settle_look(UB_STORE_SAVED, 3); pass();
 assert(ends(n, UB_STORE_UNKNOWN, UB_STORE_W_IO, 0));
 n = fx.settles; c = green(48, 1, UB_STYLE_SCOPE_BASE, 5, 0);
 fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); settle_look(UB_STORE_NOT_SAVED, 3); pass();
 assert(ends(n, UB_STORE_NOT_SAVED, UB_STORE_W_IO, 0)); cases++;
 clean_look(V1);
 /* G1h: refusals before any effect */
 { unsigned stages = fx.stages; gen0 = style_generation;
   c = green(101, 1, UB_STYLE_SCOPE_BASE, 5, 0); assert(c.kind == A_REFUSE && c.result == UB_SYS_R_VALUE);
   c = green(50, 1, 2, 5, 0); assert(c.kind == A_REFUSE && c.result == UB_SYS_R_VALUE);   /* SDR is not a GREEN scope */
   c = green(50, 0, UB_STYLE_SCOPE_BASE, 5, 0); assert(c.kind == A_REFUSE && c.result == UB_SYS_R_VALUE);
   c = green(50, 1, UB_STYLE_SCOPE_BASE, 0, 0); assert(c.kind == A_REFUSE && c.result == UB_SYS_R_VALUE);
   c.kind = A_NONE; c.busy_on_answer = 1;   /* BUSY at the answer: nothing applied */
   { struct ub_style_green g = {50, 1, UB_STYLE_SCOPE_BASE, 9, 5}; static uint8_t b[UB_STYLE_GREEN_BYTES]; ub_style_green_put(b, &g); c.body = b; c.len = sizeof b; style_green_request(&c); }
   assert(c.kind == A_BUSY && fx.stages == stages && style_generation == gen0); }
 cases++;
 /* G1i: the same session's older GREEN pending: it ends first, the newer is admitted */
 n = fx.settles; c = green(51, 1, UB_STYLE_SCOPE_BASE, 5, 0); assert(c.kind == A_DEFER);
 c2 = green(52, 1, UB_STYLE_SCOPE_BASE, 5, &c.ref);
 assert(c2.kind == A_DEFER && ends(n, UB_STORE_NOT_SAVED, UB_STORE_W_SUPERSEDED, 0) && fx.settle_last.ref.seq == c.ref.seq);
 fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); settle_look(UB_STORE_SAVED, 3); pass();
 assert(ends(n + 1, UB_STORE_SAVED, UB_STORE_W_NONE, 3) && fx.settle_last.ref.seq == c2.ref.seq);
 { struct ub_bus_call cs[STYLE_GREEN_JOINS]; for (unsigned i = 0; i < STYLE_GREEN_JOINS; i++) { cs[i] = green(53, 0, 0, 5, 0); assert(cs[i].kind == A_DEFER); }
   c = green(54, 0, 0, 5, 0); assert(c.kind == A_BUSY);
   for (unsigned i = 0; i < STYLE_GREEN_JOINS; i++) fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3);
   pass(); }
 cases++;
 /* G1j: the look cannot take the edit (at the room's line limit): CONFIG only, never SAVED */
 { static char doc[RM_DOC_BYTES]; uint32_t dn = 0; unsigned lines = 2;
   dn += (uint32_t)snprintf(doc, sizeof doc, "[subtitle_style]\npreset = classic\n");
   while (lines < RM_DOC_LINES) { doc[dn++] = '#'; doc[dn++] = '\n'; lines++; }
   doc[dn] = 0; clean_look(doc); gen0 = style_generation;
   n = fx.settles; c = green(55, 1, UB_STYLE_SCOPE_HDR, 5, 0); assert(c.kind == A_DEFER && style_generation == gen0);
   fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); pass(); assert(ends(n, UB_STORE_NOT_SAVED, UB_STORE_W_COMPOSE, 0)); }
 cases++;
 /* G1l: the first CONFIG settlement wins over its retry */
 clean_look(V1);
 n = fx.settles; c = green(57, 1, UB_STYLE_SCOPE_BASE, 5, 0); assert(c.kind == A_DEFER);
 fx_settle(bright, style_green_chg, UB_STORE_NOT_SAVED, UB_STORE_W_IO, 0); pass(); assert(fx.settles == n);   /* the look still to come */
 fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); settle_look(UB_STORE_SAVED, 3); pass();
 assert(ends(n, UB_STORE_NOT_SAVED, UB_STORE_W_IO, 0));
 n = fx.settles; c = green(58, 1, UB_STYLE_SCOPE_BASE, 5, 0); assert(c.kind == A_DEFER);   /* the same with no pass between */
 fx_settle(bright, style_green_chg, UB_STORE_NOT_SAVED, UB_STORE_W_IO, 0); fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3);
 settle_look(UB_STORE_SAVED, 3); pass(); assert(ends(n, UB_STORE_NOT_SAVED, UB_STORE_W_IO, 0));
 cases++;
 /* G1k: the room's older version frozen (in flight), then GREEN's: the older one's settlement is not GREEN's half */
 clean_look(V1); room_save(V2);
 { struct ub_store_event ev; uint32_t mark = fx.dom[UB_STORE_D_STYLE_LOOK]->freeze(fx.dom[UB_STORE_D_STYLE_LOOK]->user);
   n = fx.settles; c = green(56, 1, UB_STYLE_SCOPE_BASE, 5, 0); assert(c.kind == A_DEFER);
   memset(&ev, 0, sizeof ev); ev.kind = UB_STORE_EV_DOMAIN_SETTLED; ev.domain = UB_STORE_D_STYLE_LOOK;
   ev.u.settled.mark = mark; ev.u.settled.saved = UB_STORE_SAVED; ev.u.settled.media_gen = 3;
   fx_domain_event(UB_STORE_D_STYLE_LOOK, &ev); pass(); assert(fx.settles == n);   /* the room's version saved */
   fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); pass(); assert(fx.settles == n);   /* GREEN's look still to come */
   settle_look(UB_STORE_SAVED, 3); pass(); assert(ends(n, UB_STORE_SAVED, UB_STORE_W_NONE, 3) && fx.settle_last.ref.seq == c.ref.seq); }
 cases++;
 /* G1m */
 { static char fb[UB_BUS_BLOB_LIVE_MAX + 1][40]; struct ub_bus_blob_ref fill[UB_BUS_BLOB_LIVE_MAX + 1]; unsigned nfill = 0; struct ub_style_topic t;
   clean_look(V1); t = topic_now(); assert(look_holds(&t, "soft-grey") && !look_holds(&t, "59%"));
   while (nfill < UB_BUS_BLOB_LIVE_MAX) { snprintf(fb[nfill], sizeof fb[nfill], "filler %u", nfill); if (ub_bus_blob_put(fb[nfill], (uint32_t)strlen(fb[nfill]), &fill[nfill])) break; nfill++; }
   assert(nfill > 0 && nfill < UB_BUS_BLOB_LIVE_MAX);
   n = fx.settles; c = green(59, 1, UB_STYLE_SCOPE_BASE, 5, 0); v = style_generation;
   assert(c.kind == A_DEFER && style_docs[0].blob_due && style_docs[0].version == v && strstr((const char *)style_docs[0].buf[style_docs[0].act], "59%"));
   t = topic_now(); assert(t.generation == v && look_holds(&t, "soft-grey") && !look_holds(&t, "59%") && (t.known & 1u));   /* the published look stays */
   ub_bus_blob_drop(&fill[--nfill]); style_docs[0].blob_retry_at = 0; style_blob_step();
   t = topic_now(); assert(!style_docs[0].blob_due && t.generation == v + 1 && look_holds(&t, "59%"));
   fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); settle_look(UB_STORE_SAVED, 3); pass();
   assert(ends(n, UB_STORE_SAVED, UB_STORE_W_NONE, 3) && fx.settle_last.ref.seq == c.ref.seq);
   while (nfill) ub_bus_blob_drop(&fill[--nfill]); }
 cases++;
 /* G1n */
 { static char fb[UB_BUS_BLOB_LIVE_MAX + 1][40]; struct ub_bus_blob_ref fill[UB_BUS_BLOB_LIVE_MAX + 1], r; unsigned nfill = 0; uint32_t lag, mark;
   static const char DRAFT[] = "[subtitle_style]\npreset = soft-grey\n# the room's edit\n";
   static uint8_t body[UB_STYLE_SAVE_BYTES]; struct ub_style_save s; struct ub_bus_call sc; static char out[STYLE_DOC_MAX + 1]; uint32_t used = 0;
   clean_look(V1); settle_look(UB_STORE_SAVED, 3);   /* the stick holds V1 */
   while (nfill < UB_BUS_BLOB_LIVE_MAX) { snprintf(fb[nfill], sizeof fb[nfill], "g1n filler %u", nfill); if (ub_bus_blob_put(fb[nfill], (uint32_t)strlen(fb[nfill]), &fill[nfill])) break; nfill++; }
   n = fx.settles; c = green(62, 1, UB_STYLE_SCOPE_BASE, 5, 0); lag = style_generation;
   assert(c.kind == A_DEFER && style_docs[0].blob_due && strstr((const char *)style_docs[0].buf[style_docs[0].act], "62%"));
   ub_bus_blob_drop(&fill[--nfill]);                                       /* a slot for the room's draft */
   assert(!ub_bus_blob_put(DRAFT, (uint32_t)strlen(DRAFT), &r));
   memset(&s, 0, sizeof s); s.base_epoch = style_epoch; s.base_generation = lag; s.what = UB_STYLE_W_LOOK; s.look = r; ub_style_save_put(body, &s);
   memset(&sc, 0, sizeof sc); sc.op.op = UB_STYLE_SAVE; sc.peer = bdplay; sc.body = body; sc.len = sizeof body;
   style_request(&sc); assert(sc.kind == A_BUSY && style_generation == lag);   /* the look is due: no base for the draft */
   ub_bus_blob_drop(&fill[--nfill]); style_docs[0].blob_retry_at = 0; style_blob_step();
   assert(!style_docs[0].blob_due && style_generation == lag + 1 && style_green[0].gen == lag + 1 && style_docs[0].pub_from == lag + 1);
   memset(&sc, 0, sizeof sc); sc.op.op = UB_STYLE_SAVE; sc.peer = bdplay; sc.body = body; sc.len = sizeof body;
   style_request(&sc); ub_bus_blob_drop(&r);                                  /* the client's retry, the same draft */
   assert(sc.kind == A_DONE && style_docs[0].base == BASE_UNKNOWN);
   assert(strstr((const char *)style_docs[0].buf[style_docs[0].act], "the room's edit") && strstr((const char *)style_docs[0].buf[style_docs[0].act], "62%"));   /* GREEN survives */
   mark = fx.dom[UB_STORE_D_STYLE_LOOK]->freeze(fx.dom[UB_STORE_D_STYLE_LOOK]->user);
   assert(fx.dom[UB_STORE_D_STYLE_LOOK]->compose(fx.dom[UB_STORE_D_STYLE_LOOK]->user, mark, (const uint8_t *)V1, (uint32_t)strlen(V1), UB_STORE_SRC_TARGET,
                                                 (uint8_t *)out, sizeof out - 1, &used) == 2);   /* the stick's V1 kept as before */
   { struct ub_store_event ev; memset(&ev, 0, sizeof ev); ev.kind = UB_STORE_EV_DOMAIN_SETTLED; ev.domain = UB_STORE_D_STYLE_LOOK; ev.u.settled.mark = mark;
     ev.u.settled.saved = UB_STORE_SAVED; ev.u.settled.media_gen = 3; fx_domain_event(UB_STORE_D_STYLE_LOOK, &ev); }
   fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); pass();
   assert(fx.settles == n + 1);   /* GREEN's join ends (its look version replaced by the room's save before its freeze) */
   while (nfill) ub_bus_blob_drop(&fill[--nfill]); }
 cases++;
 /* G1o, G1p, G1q: a room draft based on generation `base`, admitted with GREEN's newer edits re-applied */
 { static char fb[UB_BUS_BLOB_LIVE_MAX + 1][40]; struct ub_bus_blob_ref fill[UB_BUS_BLOB_LIVE_MAX + 1], r; unsigned nfill = 0; uint32_t base, lv;
   static const char DRAFT[] = "[subtitle_style]\npreset = soft-grey\n# the room's draft\n";
   static uint8_t body[UB_STYLE_SAVE_BYTES]; struct ub_style_save s; struct ub_bus_call sc; const char *act;
#define HOLD_SLOTS() do { while (nfill < UB_BUS_BLOB_LIVE_MAX) { snprintf(fb[nfill], sizeof fb[nfill], "g1o filler %u", nfill); \
   if (ub_bus_blob_put(fb[nfill], (uint32_t)strlen(fb[nfill]), &fill[nfill])) break; else nfill++; } } while (0)
#define DRAFT_SAVE(b) do { assert(!ub_bus_blob_put(DRAFT, (uint32_t)strlen(DRAFT), &r)); memset(&s, 0, sizeof s); s.base_epoch = style_epoch; \
   s.base_generation = (b); s.what = UB_STYLE_W_LOOK; s.look = r; ub_style_save_put(body, &s); memset(&sc, 0, sizeof sc); sc.op.op = UB_STYLE_SAVE; \
   sc.peer = bdplay; sc.body = body; sc.len = sizeof body; style_request(&sc); ub_bus_blob_drop(&r); } while (0)
   /* G1o */
   clean_look(V1); settle_look(UB_STORE_SAVED, 3); HOLD_SLOTS();
   c = green(63, 1, UB_STYLE_SCOPE_HDR, 5, 0); base = style_generation;                   /* the lag's topic: still V1 */
   assert(c.kind == A_DEFER && style_docs[0].blob_due && style_green[1].gen == base);
   ub_bus_blob_drop(&fill[--nfill]); style_docs[0].blob_retry_at = 0; style_blob_step();
   assert(!style_docs[0].blob_due && style_green[1].gen == style_generation && style_docs[0].pub_from == style_generation);
   ub_bus_blob_drop(&fill[--nfill]);                                                      /* a slot for the draft */
   DRAFT_SAVE(base); act = (const char *)style_docs[0].buf[style_docs[0].act];
   assert(sc.kind == A_DONE && strstr(act, "the room's draft") && strstr(act, "[style.hdr]") && strstr(act, "63%") && style_docs[0].base == BASE_UNKNOWN);
   while (nfill) ub_bus_blob_drop(&fill[--nfill]);
   fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); settle_look(UB_STORE_SAVED, 3); pass();
   cases++;
   /* G1p */
   clean_look(V1); base = style_generation;
   c = green(64, 1, UB_STYLE_SCOPE_HDR, 5, 0); assert(c.kind == A_DEFER);
   lv = style_generation; assert(style_docs[0].version == lv);
   { unsigned k, found = 0;
     for (k = 0; k < STYLE_GREEN_JOINS; k++) if (style_joins[k].used && style_joins[k].ref.seq == c.ref.seq) { found = 1; assert(style_joins[k].look_version == lv); }
     assert(found); }
   fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3);
   c = green(65, 1, UB_STYLE_SCOPE_BASE, 5, 0); assert(c.kind == A_DEFER);
   DRAFT_SAVE(base); act = (const char *)style_docs[0].buf[style_docs[0].act];
   assert(sc.kind == A_DONE && strstr(act, "the room's draft") && strstr(act, "64%") && strstr(act, "65%"));
   fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); settle_look(UB_STORE_SAVED, 3); pass();
   cases++;
   /* G1q */
   clean_look(V1); settle_look(UB_STORE_SAVED, 3); HOLD_SLOTS();
   c = green(66, 1, UB_STYLE_SCOPE_HDR, 5, 0); base = style_generation;
   assert(c.kind == A_DEFER && style_docs[0].blob_due);
   fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3);
   ub_bus_blob_drop(&fill[--nfill]);                                                      /* GREEN's next put succeeds */
   c = green(67, 1, UB_STYLE_SCOPE_BASE, 5, 0);
   assert(c.kind == A_DEFER && !style_docs[0].blob_due && style_green[1].gen == style_generation && style_green[0].gen == style_generation);
   ub_bus_blob_drop(&fill[--nfill]);
   DRAFT_SAVE(base); act = (const char *)style_docs[0].buf[style_docs[0].act];
   assert(sc.kind == A_DONE && strstr(act, "the room's draft") && strstr(act, "66%") && strstr(act, "67%"));
   while (nfill) ub_bus_blob_drop(&fill[--nfill]);
   fx_settle(bright, style_green_chg, UB_STORE_SAVED, 0, 3); settle_look(UB_STORE_SAVED, 3); pass();
   cases++;
#undef HOLD_SLOTS
#undef DRAFT_SAVE
 }
 printf("green_two_hop_test passed: %u cases; G1a the exact join SAVED once, G1b W_CONTINUITY, G1c W_SUPERSEDED, G1d APPLIED_ONLY, G1e NOT_SAVED "
        "at admission, G1f CONFIG only (PGS, no look), G1g UNKNOWN and NOT_SAVED, G1h refusals and BUSY before any effect, G1i the older "
        "GREEN first and the table full, G1j the look cannot take it, G1k an older look version is not GREEN's half, G1l the CONFIG change's first settlement, G1m the look's blob put failed: kept, published later, G1n a room save over a lag: GREEN re-applied, the stick's look kept as before, G1o a lag ended by the step moves GREEN, G1p two scopes, G1q a lag ended by GREEN's own put\n", cases);
 return 0;
}
