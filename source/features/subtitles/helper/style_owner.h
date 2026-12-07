/* The subtitle look's owner in engage (Subtitle Configurator). Included by module.c after style.h
 * and style_brightness.h; needs ID.
 *
 * Two documents, the look (sub/subtitle_style.cfg) and Your style (sub/subtitle_style.yours.cfg),
 * are store domains of kind DOCUMENT (STYLE_LOOK, STYLE_YOURS); Classic's size and height are the
 * module's font_percent and position options in the CONFIG domain. Per document three buffers:
 * active (in effect), staging (STYLE_SAVE's prepare) and frozen (the copy a flush in flight writes;
 * a commit never touches it). The store reads each document at start and after an attachment
 * change; a view replaces the active document only while nothing of it is unsaved.
 *
 * STYLE_SAVE (family 0) is prepared, then committed: the room's blobs are read whole and checked,
 * GREEN's newer edit is re-applied in RAM, the outgoing blobs are made; only then DONE{generation},
 * and the commit installs everything at once (it cannot fail). The STYLE topic carries the
 * documents as blob refs and one settlement record per component (look, Your style, Classic).
 * bdplay's controller reads the topic too and hands TEXT the look of each generation:
 * nothing of the look is written to /tmp for it.
 * The fonts that come with Helper (UB_ST_BUNDLED_FONT_DIR, pinned in ub_subtext_looks.h) are read by one
 * store job and put at UB_ST_BUNDLED_FONT_PREFIX<file> when their SHA-256 matches; absent, too large
 * or another file is final for this run (logged once), other failures are retried every minute for
 * ten minutes. The helper never interprets the look: libubsubtext reads it (fail-safe to Classic),
 * the room edits it (features/subtitles/model/room_model.h). */
#ifndef UB_STYLE_OWNER_H
#define UB_STYLE_OWNER_H
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "platform/os/sys.h"
#include "platform/supervisor/ledger.h"
#include "platform/supervisor/system.h"
#include "platform/supervisor/engage_bus.h"
#include "platform/bus/blob.h"
#include "platform/bus/ops.h"
#include "features/subtitles/model/style_wire.h"
#include "platform/os/sha256.h"
#include "lib/subtext/include/ub_subtext_looks.h"

#define STYLE_DOC_MAX UB_STYLE_DOC_MAX
enum { BASE_UNKNOWN = 0, BASE_ABSENT = 1, BASE_HASH = 2 };
struct style_doc {
 uint8_t buf[2][STYLE_DOC_MAX], frozen[STYLE_DOC_MAX];
 int act;                                 /* buf[act] is active, buf[!act] staging */
 uint32_t act_n, stg_n, frz_n;
 uint8_t present, stg_present, frz_present, known;
 uint8_t base, frz_base;                  /* expected_base: BASE_*; frz_base: frozen with the batch */
 char base_sha[65], frz_sha[65];
 struct ub_bus_blob_ref ref;              /* the published blob (zero: none); the active document's unless blob_due */
 uint32_t pub_hash;                       /* FNV-1a of the bytes ref holds (the topic's look_hash) */
 char ref_sha[65];                        /* SHA-256 of the bytes ref holds (set wherever ref is) */
 uint8_t blob_due;                        /* the active document has no blob yet (a put failed): ref is the previous one */
 unsigned long long blob_retry_at;        /* blob_due: the owner's step tries the put again from then on */
 uint32_t due_gen;                        /* blob_due: the generation it became due at */
 /* What readers of the topic see of this document now (style_visible), and the generation from which they do: a
  * draft based on a generation in [pub_from, the commit's own) read exactly these bytes (or this absence). Set only
  * by style_publish; a commit takes its expected_base from it. */
 uint32_t pub_from; uint8_t pub_kind; char pub_sha[65];
 struct ub_ledger_unit unit;
 struct ub_ledger ledger;
 uint32_t version;                        /* the generation that last changed it (0 never) */
 struct ub_store_domain dom;
};
static struct style_doc style_docs[2];
static uint32_t style_epoch, style_generation, style_classic_version;
static int style_ready;
static const struct ub_option *style_fp_opt, *style_pos_opt;
/* GREEN's last edit per scope (All screens, HDR, Dolby Vision) written into the look, put back over a room draft based
 * before it: one record per scope, so a second scope's edit never drops the first's */
#define STYLE_GREEN_SCOPES 3u
static struct { uint32_t gen, pct; int have; } style_green[STYLE_GREEN_SCOPES];
static const uint8_t style_green_scope[STYLE_GREEN_SCOPES] = {RM_SCOPE_BASE, RM_SCOPE_HDR, RM_SCOPE_DV};
static unsigned style_green_slot(uint32_t scope) { return scope == RM_SCOPE_HDR ? 1u : scope == RM_SCOPE_DV ? 2u : 0u; }
/* the look's blob lag ended at this generation (the step's put or GREEN's own): every GREEN edit made since it became due
 * (never readable before) moves to the current generation, so a draft based before it gets the edit re-applied */
static void style_green_recovered(uint32_t due) {
 for (unsigned i = 0; i < STYLE_GREEN_SCOPES; i++)
  if (style_green[i].have && (int32_t)(style_green[i].gen - due) >= 0) style_green[i].gen = style_generation;
}
static void style_sha(const uint8_t *b, uint32_t n, char out[65]) {
 struct ub_sha256 s; ub_sha256_init(&s); ub_sha256_feed(&s, b, n); ub_sha256_end(&s, out);
}
static uint32_t style_fnv(const uint8_t *b, uint32_t n) {
 uint32_t h = 2166136261u;
 for (uint32_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
 return h;
}
static void style_advance(void) { if (!++style_generation) style_generation = 1; }
/* The topic's known bit of a document (read from the stick and publishable): a present document whose first blob is
 * still due is not known yet (no ref would read as "no look"; bdplay keeps the pair TEXT has). */
static int style_known_bit(const struct style_doc *d) { return d->known && !(d->present && ub_bus_blob_none(&d->ref)); }
/* What a reader of the topic can read of the document: its blob's bytes (BASE_HASH, ref_sha), a confirmed absence
 * (BASE_ABSENT: no ref and the known bit), or nothing yet (BASE_UNKNOWN). */
static int style_visible(const struct style_doc *d) {
 return !ub_bus_blob_none(&d->ref) ? BASE_HASH : style_known_bit(d) ? BASE_ABSENT : BASE_UNKNOWN;
}
static uint32_t style_pub_seen;   /* the generation the last style_publish published */
/* O1: every publication records per document what readers see and from which generation; a change of what they
 * see never reuses a generation already published (one advance per publication, never on a path that advanced). */
static void style_publish(void) {
 for (unsigned i = 0; i < 2; i++) {
  struct style_doc *d = &style_docs[i]; int k = style_visible(d);
  if (k == d->pub_kind && (k != BASE_HASH || !strcmp(d->pub_sha, d->ref_sha))) continue;
  if (style_generation == style_pub_seen) style_advance();
  d->pub_from = style_generation; d->pub_kind = (uint8_t)k;
  if (k == BASE_HASH) memcpy(d->pub_sha, d->ref_sha, sizeof d->pub_sha); else d->pub_sha[0] = 0;
 }
 style_pub_seen = style_generation;
 ub_engage_publish(UB_STYLE_TOPIC);
}
/* The room's parser (room_model.h, the one parser): RM_DOC_OK when the room would open b[0..n) again
 * (its size, UTF-8 without NUL, its line and key limits); a bad line is a tolerated problem, as there.
 * Every document this owner stages passes it: the room's own saves are serialized and
 * checked by the room, GREEN's edit is made by the same parser, and a STYLE_SAVE from any other
 * client is checked here before DONE. */
static int style_doc_parse(const uint8_t *b, uint32_t n) { return rm_doc_parse(&ub_style_rm_doc, (const char *)b, n); }
static const char *style_doc_problem(int rc) {
 return rc == RM_DOC_TOO_LARGE ? "larger than the room edits" : rc == RM_DOC_NOT_UTF8 ? "not UTF-8 text" : "too many lines or keys";
}

static void style_green_look_event(uint32_t chg, int saved, int reason, uint32_t gen);   /* GREEN's join (below) */
static struct ub_module *style_module(void);
/* ---- the document domains ------------------------------------------------------------------- */
static void style_freeze_one(void *user, unsigned i) {
 struct style_doc *d = user; (void)i;
 memcpy(d->frozen, d->buf[d->act], d->act_n); d->frz_n = d->act_n; d->frz_present = d->present;
 d->frz_base = d->base; memcpy(d->frz_sha, d->base_sha, sizeof d->frz_sha);
}
static uint32_t style_dom_freeze(void *user) { struct style_doc *d = user; return ub_ledger_freeze(&d->ledger, style_freeze_one, d); }
/* reads only frozen and base. 1: the stick holds exactly it; 2: the stick holds a version the
 * edit was not based on, or one the room cannot open (never replaced without its
 * before copy, whatever expected_base says): kept as before first; 0: write. */
static int style_dom_compose(void *user, uint32_t mark, const uint8_t *base, uint32_t n, int source,
                             uint8_t *out, uint32_t cap, uint32_t *used) {
 struct style_doc *d = user;
 char sha[65];
 (void)mark;
 if (!d->frz_present || d->frz_n > cap || !d->frz_n) return -1;
 memcpy(out, d->frozen, d->frz_n); *used = d->frz_n;
 if (source == UB_STORE_SRC_TARGET && n == d->frz_n && !memcmp(base, d->frozen, n)) return 1;
 if (source == UB_STORE_SRC_ABSENT) return 0;
 if (n == d->frz_n && !memcmp(base, d->frozen, n)) return 0;
 if (style_doc_parse(base, n) != RM_DOC_OK) return 2;
 style_sha(base, n, sha);
 if (d->frz_base == BASE_HASH && !strcmp(sha, d->frz_sha)) return 0;
 return 2;
}
/* The active document's blob, the one place a view or GREEN publishes it:
 * the new ref replaces the published one only once the put succeeded (an absent document: none). A failed put (the
 * publisher's slots or tmpfs full) keeps the published ref and its hash, so readers keep the look they have (never a
 * zero ref for a present document, which reads as "no look": Classic); the document is due and the owner's step tries
 * again at most once per STYLE_BLOB_RETRY_MS. 0 published, -1 due. */
#define STYLE_BLOB_RETRY_MS 1000ull
static int style_doc_blob(struct style_doc *d) {
 struct ub_bus_blob_ref ref;
 memset(&ref, 0, sizeof ref);
 if (d->present && d->act_n && ub_bus_blob_put(d->buf[d->act], d->act_n, &ref)) {
  if (!d->blob_due) {
   ub_log(ID, UB_ALWAYS, "subtitle look: %s could not be published (no blob); the previous one stays in use, tried again every second",
          d == &style_docs[0] ? "the look" : "Your style");
   d->due_gen = style_generation;
  }
  d->blob_due = 1; d->blob_retry_at = ub_now_ms() + STYLE_BLOB_RETRY_MS;
  return -1;
 }
 if (!ub_bus_blob_none(&d->ref)) ub_bus_blob_drop(&d->ref);
 d->ref = ref; d->pub_hash = ub_bus_blob_none(&ref) ? 0 : style_fnv(d->buf[d->act], d->act_n);
 if (ub_bus_blob_none(&ref)) d->ref_sha[0] = 0; else style_sha(d->buf[d->act], d->act_n, d->ref_sha);
 d->blob_due = 0;
 return 0;
}
static void style_doc_set(struct style_doc *d, const uint8_t *b, uint32_t n, int present) {
 if (b != d->buf[d->act]) memcpy(d->buf[d->act], b, n);
 d->act_n = n; d->present = (uint8_t)present;
 (void)style_doc_blob(d);
}
static void style_dom_event(void *user, const struct ub_store_event *ev) {
 struct style_doc *d = &style_docs[ev->domain == UB_STORE_D_STYLE_YOURS];
 (void)user;
 if (ev->kind == UB_STORE_EV_DOMAIN_SETTLED) {
  int had = ev->u.settled.mark ? d->unit.fly : d->unit.pend;   /* a change this settlement answers */
  if (d == &style_docs[0] && had) {   /* GREEN's look half: exactly the version this settlement answers */
   style_green_look_event(ev->u.settled.mark ? d->unit.fly_chg : d->unit.pend_chg, ev->u.settled.saved, ev->u.settled.reason, ev->u.settled.media_gen);
   ub_engage_kick(style_module());
  }
  ub_ledger_settled(&d->ledger, ev->u.settled.mark, ev->u.settled.saved, ev->u.settled.reason, ev->u.settled.media_gen);
  if (had) {
   char o[96];
   ub_log(ID, UB_ALWAYS, "subtitle look: %s of generation %u %s", d == &style_docs[0] ? "the look" : "Your style", (unsigned)d->unit.last_chg,
          ub_ledger_outcome(ev->u.settled.saved, ev->u.settled.reason, o, sizeof o));
  }
  /* the stick holds the frozen bytes; they are the base only when nothing newer is staged (a newer commit's
   * base is its own, O2; GREEN's keeps the active one's) */
  if (ev->u.settled.mark && ev->u.settled.saved == UB_STORE_SAVED && !d->unit.pend) { d->base = BASE_HASH; style_sha(d->frozen, d->frz_n, d->base_sha); }
  if (ev->u.settled.mark) d->frz_present = 0;   /* released */
  style_publish();
  return;
 }
 if (ev->kind != UB_STORE_EV_DOMAIN_VIEWED || !ev->u.view.media_gen) return;
 d->known = 1;
 /* a view replaces the active document only while nothing of it is unsaved or frozen */
 if (ub_ledger_dirty(&d->ledger, 0)) { style_publish(); return; }
 if (ev->source == UB_STORE_SRC_ABSENT) d->base = BASE_ABSENT;
 else { d->base = BASE_HASH; style_sha(ev->u.view.bytes, ev->u.view.n, d->base_sha); }
 {
  int present = ev->source != UB_STORE_SRC_ABSENT && ev->u.view.n > 0 && ev->u.view.n <= STYLE_DOC_MAX;
  uint32_t n = present ? ev->u.view.n : 0;
  if (present == d->present && n == d->act_n && (!n || !memcmp(d->buf[d->act], ev->u.view.bytes, n))) { style_publish(); return; }
  /* the stick's own document is checked by the one parser too: one the room would not open stays
   * in effect as the stick has it (the subtitle engine reads it fail-safe), and nothing of Helper
   * writes over it (the room keeps it locked, GREEN's edit refuses it, a view keeps it as the base) */
  if (present) { int rc = style_doc_parse(ev->u.view.bytes, n);
   if (rc != RM_DOC_OK) ub_log(ID, UB_ALWAYS, "subtitle look: %s on the USB stick cannot be edited here (%s); it is used as it is and never written over",
                              d->dom.target + sizeof UB_UFS_STICK_PREFIX - 1, style_doc_problem(rc)); }
  style_advance();
  style_doc_set(d, ev->u.view.bytes, n, present);
 }
 style_publish();
}
static void style_domains(void) {
 static const char *const target[2] = {UB_UFS_STICK_PREFIX "sub/subtitle_style.cfg", UB_UFS_STICK_PREFIX "sub/subtitle_style.yours.cfg"};
 static const char *const before[2] = {UB_UFS_STICK_PREFIX "sub/subtitle_style.before.cfg", UB_UFS_STICK_PREFIX "sub/subtitle_style.yours.before.cfg"};
 for (unsigned i = 0; i < 2; i++) {
  struct style_doc *d = &style_docs[i];
  ub_ledger_init(&d->ledger, &d->unit, 1);
  memset(&d->dom, 0, sizeof d->dom);
  d->dom.id = i ? UB_STORE_D_STYLE_YOURS : UB_STORE_D_STYLE_LOOK; d->dom.kind = UB_STORE_K_DOCUMENT;
  d->dom.target = target[i]; d->dom.before = before[i]; d->dom.max_bytes = STYLE_DOC_MAX; d->dom.user = d;
  d->dom.freeze = style_dom_freeze; d->dom.compose = style_dom_compose;
  if (ub_engage_domain(&d->dom, style_dom_event)) ub_log(ID, UB_ALWAYS, "subtitle look: %s is not kept on the stick (no store)", target[i] + sizeof UB_UFS_STICK_PREFIX - 1);
 }
}
/* A new active document by a commit: stage it as change generation. */
static void style_stage_doc(struct style_doc *d, int index) {
 d->version = style_generation;
 ub_ledger_stage(&d->ledger, 0, style_generation);
 ub_engage_changed(index ? UB_STORE_D_STYLE_YOURS : UB_STORE_D_STYLE_LOOK, UB_STORE_NOW);
}

/* ---- the topic ---------------------------------------------------------------------------------- */
static void style_component(struct ub_style_component *c, uint32_t version, uint32_t chg, uint8_t saved, uint8_t reason, uint32_t gen) {
 memset(c, 0, sizeof *c);
 c->version = version; c->saved = UB_SYS_SAVED_NONE;
 if (version && chg == version && saved != 0xffu) { c->saved = saved; c->reason = reason <= UB_SYS_REASON_LAST ? reason : 0; c->media_gen = saved == UB_STORE_SAVED ? gen : 0; }
}
static void style_topic_build(struct ub_style_topic *t) {
 memset(t, 0, sizeof *t);
 t->epoch = style_epoch; t->generation = style_generation;
 t->font_percent = (int16_t)disc_style.font_percent; t->position = (int16_t)disc_style.position;
 if (style_ready) {
  t->look = style_docs[0].ref; t->yours = style_docs[1].ref;
  if (!ub_bus_blob_none(&t->look)) t->look_hash = style_docs[0].pub_hash;
  for (unsigned i = 0; i < 2; i++) {
   const struct ub_ledger_unit *u = &style_docs[i].unit;
   style_component(&t->comp[i], style_docs[i].version, u->last_chg, u->last_saved, u->last_reason, u->last_gen);
  }
  if (style_fp_opt && style_pos_opt) {
   struct ub_config_settled a, b;
   ub_config_settled(style_fp_opt, &a); ub_config_settled(style_pos_opt, &b);
   /* both keys go in one CONFIG job: the component is settled when both are, by the worse */
   if (a.chg == style_classic_version && b.chg == style_classic_version) {
    const struct ub_config_settled *w = a.saved == UB_STORE_SAVED ? &b : &a;
    style_component(&t->comp[UB_STYLE_C_CLASSIC], style_classic_version, w->chg, w->saved, w->reason, w->media_gen);
    if (a.saved == UB_STORE_SAVED && b.saved == UB_STORE_SAVED && a.media_gen != b.media_gen) t->comp[UB_STYLE_C_CLASSIC].saved = UB_STORE_UNKNOWN;
   } else style_component(&t->comp[UB_STYLE_C_CLASSIC], style_classic_version, 0, 0xffu, 0, 0);
  }
  for (unsigned i = 0; i < 2; i++) if (style_known_bit(&style_docs[i])) t->known |= (uint8_t)(1u << i);
 }
}
static uint16_t style_render(struct ub_module *m, uint8_t *body, uint16_t cap) {
 struct ub_style_topic t;
 (void)m;
 if (cap < UB_STYLE_TOPIC_BYTES || !style_epoch) return 0;
 style_topic_build(&t);
 ub_style_topic_put(body, &t);
 return UB_STYLE_TOPIC_BYTES;
}

/* ---- STYLE_SAVE (prepare, DONE, commit; 4.6) ---------------------------------------------------- */
static int style_brightness_doc_apply(uint8_t *doc, uint32_t *n, uint32_t scope, uint32_t pct);
static struct ub_module *style_module(void);
/* The room's blob into the document's staging buffer, GREEN's edit of every scope re-applied when the draft is older
 * than it; the final document checked by the one parser. */
static int style_prepare(struct style_doc *d, const struct ub_bus_peer *peer, const struct ub_bus_blob_ref *ref, int look, uint32_t base_generation) {
 int32_t got = ub_bus_blob_get(peer, ref, d->buf[!d->act], STYLE_DOC_MAX);
 if (got <= 0) return UB_SYS_R_BLOB;
 d->stg_n = (uint32_t)got; d->stg_present = 1;
 if (look) for (unsigned i = 0; i < STYLE_GREEN_SCOPES; i++)
  if (style_green[i].have && (int32_t)(base_generation - style_green[i].gen) < 0 &&
      style_brightness_doc_apply(d->buf[!d->act], &d->stg_n, style_green_scope[i], style_green[i].pct)) return UB_SYS_R_BLOB;
 if (style_doc_parse(d->buf[!d->act], d->stg_n) != RM_DOC_OK) return UB_SYS_R_BLOB;
 return 0;
}
static void style_request(struct ub_bus_call *c) {
 struct ub_style_save s;
 uint16_t len = 0;
 const uint8_t *body = ub_bus_call_body(c, &len);
 struct ub_bus_blob_ref out[2];
 uint8_t done[UB_SYS_DONE_BYTES];
 int r, have[2];
 uint32_t gen, before;
 if ((r = ub_style_save_get(body, len, &s))) { ub_bus_refuse(c, r); return; }
 if (!style_ready || !style_module()->enabled) { ub_bus_refuse(c, UB_SYS_R_UNAVAILABLE); return; }   /* one rule for every module op */
 if (s.base_epoch != style_epoch) { ub_bus_refuse(c, UB_SYS_R_STALE); return; }
 have[0] = (s.what & UB_STYLE_W_LOOK) != 0; have[1] = (s.what & UB_STYLE_W_YOURS) != 0;
 /* a document whose blob is due: no reader has its bytes, so no draft can be based on them; the client tries again
  * (the recovery publishes them under a new generation, which the room rebases on) */
 for (unsigned i = 0; i < 2; i++) if (have[i] && style_docs[i].blob_due) { ub_bus_busy(c, 500); return; }
 memset(out, 0, sizeof out);
 /* prepare: everything that can fail, no visible effect */
 for (unsigned i = 0; i < 2; i++) if (have[i] && (r = style_prepare(&style_docs[i], ub_bus_call_peer(c), i ? &s.yours : &s.look, !i, s.base_generation))) { ub_bus_refuse(c, r); return; }
 for (unsigned i = 0; i < 2; i++) if (have[i] && ub_bus_blob_put(style_docs[i].buf[!style_docs[i].act], style_docs[i].stg_n, &out[i])) {
  for (unsigned k = 0; k < i; k++) if (have[k]) ub_bus_blob_drop(&out[k]);
  ub_bus_busy(c, 500); return;
 }
 gen = style_generation + 1u; if (!gen) gen = 1;
 ub_sys_done_put(done, gen);
 if (ub_bus_done(c, UB_BUS_OK, done, sizeof done)) { for (unsigned i = 0; i < 2; i++) if (have[i]) ub_bus_blob_drop(&out[i]); return; }
 /* commit: cannot fail */
 before = style_generation; style_generation = gen;
 for (unsigned i = 0; i < 2; i++) {
  struct style_doc *d = &style_docs[i];
  if (!have[i]) continue;
  /* expected_base (O2, before the new ref is installed): the bytes readers saw at the draft's base generation, when that
   * generation lies in the current publication [pub_from, the one before this commit]; else unknown, so the stick's
   * bytes are kept as before. Your style (O3): always unknown (the room's copy is not a read of the stick's). */
  if (!i && d->pub_kind != BASE_UNKNOWN && s.base_generation && (int32_t)(s.base_generation - d->pub_from) >= 0 &&
      (int32_t)(before - s.base_generation) >= 0) {
   d->base = d->pub_kind; memcpy(d->base_sha, d->pub_sha, sizeof d->base_sha);
  } else d->base = BASE_UNKNOWN;
  d->act = !d->act; d->act_n = d->stg_n; d->present = 1;
  if (!ub_bus_blob_none(&d->ref)) ub_bus_blob_drop(&d->ref);
  d->ref = out[i]; d->pub_hash = style_fnv(d->buf[d->act], d->act_n); style_sha(d->buf[d->act], d->act_n, d->ref_sha); d->blob_due = 0;
  style_stage_doc(d, (int)i);
 }
 if (s.what & UB_STYLE_W_CLASSIC) {
  style_classic_version = gen;
  if (style_fp_opt) ub_config_stage(style_fp_opt, s.font_percent, UB_STORE_NOW, gen);
  if (style_pos_opt) ub_config_stage(style_pos_opt, s.position, UB_STORE_NOW, gen);
 }
 ub_log(ID, UB_INFO, "subtitle look: applied generation %u (%s%s%s); saved when the USB stick settles it", (unsigned)gen, have[0] ? "look " : "", have[1] ? "Your style " : "",
        s.what & UB_STYLE_W_CLASSIC ? "Classic" : "");
 style_publish();
 ub_engage_kick(style_module());
}

/* Classic's pair settles in CONFIG (its owner kicks this module's pass): the STYLE topic follows every change
 * of that component. */
static struct ub_style_component style_classic_seen;
static void style_classic_follow(void) {
 struct ub_style_topic t;
 if (!style_ready) return;
 style_topic_build(&t);
 if (!memcmp(&t.comp[UB_STYLE_C_CLASSIC], &style_classic_seen, sizeof style_classic_seen)) return;
 style_classic_seen = t.comp[UB_STYLE_C_CLASSIC];
 style_publish();
}
/* ---- the fonts that come with Helper ------------------------------------------------------------- */
#define STYLE_FONT(family,file,name,sha) {file,sha},
static const struct { const char *file,*sha; } style_fonts[UB_ST_BUNDLED_FONTS]={UB_ST_BUNDLED_FONT_LIST(STYLE_FONT)};
#undef STYLE_FONT
enum { STYLE_FONT_TODO, STYLE_FONT_IN_PLACE, STYLE_FONT_ABSENT, STYLE_FONT_REFUSED };
static unsigned char style_font_state[UB_ST_BUNDLED_FONTS];
#define STYLE_FONT_MAX (1024u*1024u)   /* UB_UFS_FILE_MAX (platform/store/ufs_abi.h): the largest file the stick tool copies */
#define STYLE_FONT_RETRY_MS 60000ull
#define STYLE_FONT_GIVE_UP_MS (10ull*60ull*1000ull)
static struct { struct ub_engage_job job; uint32_t id; int inflight; unsigned slot[UB_UFS_OPS_MAX], count; } style_font_job;
static unsigned long long style_font_next, style_font_until;
/* SHA-256 of a regular file of at most STYLE_FONT_MAX bytes: 0 done, -1 not readable now
 * (absent included), -2 not such a file. */
static int style_file_sha(const char *path,char out[65]){
 struct ub_sha256 h;struct stat st;unsigned char b[4096];ssize_t n;int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
 if(fd<0)return errno==ELOOP?-2:-1;
 if(fstat(fd,&st)){close(fd);return -1;}
 if(!S_ISREG(st.st_mode)||st.st_size>(off_t)STYLE_FONT_MAX){close(fd);return -2;}
 ub_sha256_init(&h);
 while((n=read(fd,b,sizeof b))!=0){if(n<0){if(errno==EINTR)continue;close(fd);return -1;}ub_sha256_feed(&h,b,(size_t)n);}
 close(fd);ub_sha256_end(&h,out);return 0;
}
static void style_font_path(unsigned i,char *dst,size_t cap){snprintf(dst,cap,"%s%s",UB_ST_BUNDLED_FONT_PREFIX,style_fonts[i].file);}
static void style_font_ram(unsigned k,char *dst,size_t cap){snprintf(dst,cap,UB_UFS_RAM_PREFIX "font.%u",k);}
/* At start, before anything can read them: a font already in /tmp stays only when it is the
 * pinned file (an earlier run of this version put it there); anything else there is removed,
 * so a file at UB_ST_BUNDLED_FONT_PREFIX<file> is always the pinned one. No USB here. */
static void style_fonts_start(void){
 for(unsigned i=0;i<UB_ST_BUNDLED_FONTS;i++){
  char dst[300],got[65];int rc;
  style_font_path(i,dst,sizeof dst);
  rc=style_file_sha(dst,got);
  if(!rc&&!strcmp(got,style_fonts[i].sha)){style_font_state[i]=STYLE_FONT_IN_PLACE;continue;}
  style_font_state[i]=STYLE_FONT_TODO;
  if(rc!=-1||errno!=ENOENT){
   if(unlink(dst)&&errno!=ENOENT){style_font_state[i]=STYLE_FONT_REFUSED;ub_log(ID,UB_ALWAYS,"helper font %s: a file in /tmp that is not the pinned one cannot be removed, not offered",style_fonts[i].file);}
  }
 }
 style_font_until=ub_now_ms()+STYLE_FONT_GIVE_UP_MS;style_font_next=0;
}
/* JOB_DONE: each font by its own op's result, renamed into place inside the handler. */
static void style_font_event(struct ub_engage_job *job,const struct ub_store_event *ev){
 (void)job;
 if(ev->kind==UB_STORE_EV_JOB_BETWEEN){ub_store_continue(ub_engage_store(),ev->u.job.job_id,UB_STORE_CONT_DONE,0,0);return;}
 if(ev->kind!=UB_STORE_EV_JOB_DONE||ev->u.job.job_id!=style_font_job.id)return;
 style_font_job.inflight=0;
 for(unsigned k=0;k<style_font_job.count;k++){
  unsigned i=style_font_job.slot[k];uint8_t c=ev->u.job.res.op_class[0][k];char ram[UB_UFS_PATH_MAX+1],dst[300],got[65];int rc;
  style_font_ram(k,ram,sizeof ram);
  if(c==UB_UFS_ABSENT){style_font_state[i]=STYLE_FONT_ABSENT;continue;}
  if(c==UB_UFS_TOO_LARGE){style_font_state[i]=STYLE_FONT_REFUSED;ub_log(ID,UB_ALWAYS,"helper font %s: larger than the stick tool copies, not offered",style_fonts[i].file);continue;}
  if(c!=UB_UFS_DONE)continue;                     /* tried again on the next pass */
  rc=style_file_sha(ram,got);
  if(rc==-1)continue;
  if(rc||strcmp(got,style_fonts[i].sha)){style_font_state[i]=STYLE_FONT_REFUSED;ub_log(ID,UB_ALWAYS,"helper font %s: not the pinned file (sha256 %s), not offered",style_fonts[i].file,rc?"-":got);continue;}
  style_font_path(i,dst,sizeof dst);
  if(!rename(ram,dst))style_font_state[i]=STYLE_FONT_IN_PLACE;
 }
}
static void style_fonts_step(void){
 struct ub_store_job_spec sp;unsigned long long now=ub_now_ms();
 if(style_font_job.inflight||now<style_font_next||now>=style_font_until)return;
 memset(&sp,0,sizeof sp);style_font_job.count=0;
 for(unsigned i=0;i<UB_ST_BUNDLED_FONTS&&style_font_job.count<UB_UFS_OPS_MAX;i++){
  static char stick[UB_UFS_OPS_MAX][160],ram[UB_UFS_OPS_MAX][UB_UFS_PATH_MAX+1];
  unsigned k=style_font_job.count;
  if(style_font_state[i]!=STYLE_FONT_TODO)continue;
  snprintf(stick[k],sizeof stick[k],UB_UFS_STICK_PREFIX UB_ST_BUNDLED_FONT_DIR "/%s",style_fonts[i].file);style_font_ram(k,ram[k],sizeof ram[k]);
  sp.ops[k].op=UB_UFS_OP_READ;sp.ops[k].stick=stick[k];sp.ops[k].ram=ram[k];
  style_font_job.slot[k]=i;style_font_job.count++;
 }
 if(!style_font_job.count)return;
 sp.kind=UB_STORE_J_READ;sp.run_count=1;sp.op_count=(uint8_t)style_font_job.count;
 style_font_job.job.on_event=style_font_event;
 style_font_next=now+STYLE_FONT_RETRY_MS;
 if(!ub_engage_submit(&sp,&style_font_job.job,&style_font_job.id))style_font_job.inflight=1;
}

/* ---- GREEN: STYLE_GREEN_COMMIT ---------------------------------------------------------
 * bdplay's brightness save, one op: the percent into the CONFIG key external_subtitles.brightness and, for a TEXT edit
 * with a look document, into the look in the scope TEXT showed it in (style_brightness.h's edit), a new generation.
 * Prepared first (the look's edit can fail: then CONFIG only, never SAVED), answered (gate closed: DONE APPLIED_ONLY;
 * no verified stick: DONE NOT_SAVED with the state's reason; else DEFERRED in family G), then committed (nothing after
 * the answer can fail). The join waits for the first settlement of exactly its CONFIG change (its own chg) and of exactly
 * its look generation (recorded in the look's own settlement event, before its ledger moves on); either one replaced
 * before its freeze: NOT_SAVED W_SUPERSEDED. One table of joins, each settled once (a GONE session is kept by the bus
 * until then); a newer GREEN of the same session settles its older one first. */
#define STYLE_GREEN_JOINS 4u
static struct style_green_join {
 int used, look_done, look_failed;
 struct ub_bus_ref ref;
 uint32_t chg, look_version, look_gen;
 uint8_t look_saved, look_reason;
} style_joins[STYLE_GREEN_JOINS];
static uint32_t style_green_chg;   /* the CONFIG key's change numbers of GREEN (never 0, never reused in this engage) */
static const struct ub_option *style_bright_opt;
_Static_assert(UB_STYLE_SCOPE_BASE == RM_SCOPE_BASE && UB_STYLE_SCOPE_HDR == RM_SCOPE_HDR && UB_STYLE_SCOPE_DV == RM_SCOPE_DV, "GREEN's scopes are the room's");
/* the look's settlement event (before ub_ledger_settled): the change it answers, for every join of exactly that version */
static void style_green_look_event(uint32_t chg, int saved, int reason, uint32_t gen) {
 if (!chg) return;
 for (unsigned i = 0; i < STYLE_GREEN_JOINS; i++) {
  struct style_green_join *j = &style_joins[i];
  if (!j->used || j->look_done || j->look_version != chg) continue;
  j->look_done = 1; j->look_saved = (uint8_t)saved; j->look_reason = (uint8_t)reason; j->look_gen = saved == UB_STORE_SAVED ? gen : 0;
 }
}
/* 1 with the join's terminal result, 0 while a half is still to settle */
static int style_green_result(const struct style_green_join *j, int32_t *result, int32_t *detail, int32_t *value) {
 struct ub_config_settled c; const struct ub_ledger_unit *u = &style_docs[0].unit;
 int csup = 0, lsup = 0, look = j->look_version != 0;
 ub_config_first_settled(style_bright_opt, &c);   /* exactly its change's first settlement (a retry never replaces it) */
 if (!(c.chg == j->chg && c.saved != 0xffu)) {
  if (c.saved != 0xffu && (int32_t)(c.chg - j->chg) > 0) csup = 1;   /* a newer change of the key settled first: ours was replaced */
  else return 0;
 }
 if (look && !j->look_done) {
  if ((u->pend && u->pend_chg == j->look_version) || (u->fly && u->fly_chg == j->look_version)) return 0;
  lsup = 1;                                                          /* neither staged nor in flight, never settled: replaced */
 }
 *value = 0;
 if (csup || lsup) { *result = UB_STORE_NOT_SAVED; *detail = UB_STORE_W_SUPERSEDED; return 1; }
 if (c.saved == UB_STORE_UNKNOWN || (look && j->look_saved == UB_STORE_UNKNOWN)) {
  *result = UB_STORE_UNKNOWN; *detail = c.saved == UB_STORE_UNKNOWN ? c.reason : j->look_reason; return 1;
 }
 if (c.saved == UB_STORE_SAVED && j->look_failed) { *result = UB_STORE_NOT_SAVED; *detail = UB_STORE_W_COMPOSE; return 1; }
 if (c.saved == UB_STORE_SAVED && (!look || j->look_saved == UB_STORE_SAVED)) {
  if (look && j->look_gen != c.media_gen) { *result = UB_STORE_NOT_SAVED; *detail = UB_STORE_W_CONTINUITY; return 1; }   /* two sticks */
  *result = UB_STORE_SAVED; *detail = UB_STORE_W_NONE; *value = (int32_t)c.media_gen; return 1;
 }
 *result = UB_STORE_NOT_SAVED; *detail = c.saved != UB_STORE_SAVED ? c.reason : j->look_reason;
 return 1;
}
static void style_green_end(struct style_green_join *j, int32_t result, int32_t detail, int32_t value) {
 char o[96];
 (void)ub_engage_settle(&j->ref, UB_BUS_O_APPLIED, result, detail, value);
 ub_log(ID, UB_ALWAYS, "brightness (GREEN): %s", ub_ledger_outcome(result, detail, o, sizeof o));
 memset(j, 0, sizeof *j);
}
/* the module pass: every join whose halves settled ends, once */
static void style_green_pass(void) {
 for (unsigned i = 0; i < STYLE_GREEN_JOINS; i++) {
  int32_t r, d, v;
  if (style_joins[i].used && style_green_result(&style_joins[i], &r, &d, &v)) style_green_end(&style_joins[i], r, d, v);
 }
}
static struct ub_module *style_module(void);
static void style_green_request(struct ub_bus_call *c) {
 struct ub_style_green g; struct ub_bus_ref pend, ref; struct ub_store_state_hdr st; struct style_doc *d = &style_docs[0];
 uint16_t len = 0; const uint8_t *body = ub_bus_call_body(c, &len);
 uint8_t r4[UB_STORE_DONE_BODY]; uint32_t n = 0, reason = 0, look_version = 0; int r, look = 0, look_failed = 0, deferred = 0; unsigned slot;
 if ((r = ub_style_green_get(body, len, &g))) { ub_bus_refuse(c, r); return; }
 if (!style_ready || !style_module()->enabled || !style_bright_opt) { ub_bus_refuse(c, UB_SYS_R_UNAVAILABLE); return; }
 pend = ub_bus_call_pending(c);
 if (pend.seq) {   /* the session's older GREEN ends first: its result if both halves settled, else replaced */
  int32_t pr = UB_STORE_NOT_SAVED, pd = UB_STORE_W_SUPERSEDED, pv = 0; int found = 0;
  for (unsigned i = 0; i < STYLE_GREEN_JOINS; i++) {
   struct style_green_join *j = &style_joins[i];
   if (!j->used || j->ref.seq != pend.seq || j->ref.session != pend.session || j->ref.gen != pend.gen) continue;
   if (!style_green_result(j, &pr, &pd, &pv)) { pr = UB_STORE_NOT_SAVED; pd = UB_STORE_W_SUPERSEDED; pv = 0; }
   style_green_end(j, pr, pd, pv); found = 1;
  }
  if (!found) (void)ub_engage_settle(&pend, UB_BUS_O_APPLIED, UB_STORE_NOT_SAVED, UB_STORE_W_SUPERSEDED, 0);
 }
 for (slot = 0; slot < STYLE_GREEN_JOINS && style_joins[slot].used; slot++) {}
 if (slot == STYLE_GREEN_JOINS) { ub_bus_busy(c, 500); return; }
 /* prepare: the look's edit into the staging buffer, nothing visible yet */
 if (g.is_text && d->present) {
  n = d->act_n; memcpy(d->buf[!d->act], d->buf[d->act], n);
  if (style_brightness_doc_apply(d->buf[!d->act], &n, g.scope, g.percent)) look_failed = 1; else look = 1;
 }
 ub_engage_status(&st);
 memset(r4, 0, sizeof r4);
 if (!st.write_gate) { ub_bus_put32(r4, UB_STORE_W_GATE); r = ub_bus_done(c, UB_STORE_APPLIED_ONLY, r4, sizeof r4); }
 else if (st.media_state != UB_STORE_M_VERIFIED) {
  reason = st.media_reason ? st.media_reason : UB_STORE_W_NO_MEDIA; ub_bus_put32(r4, reason);
  r = ub_bus_done(c, UB_STORE_NOT_SAVED, r4, sizeof r4);
 } else { r = ub_bus_defer(c, UB_STYLE_GREEN_DEFER_MS, &ref); deferred = 1; }
 if (r) return;   /* turned into BUSY or already answered: nothing applied */
 /* commit: cannot fail */
 if (!++style_green_chg) style_green_chg = 1;
 ub_config_stage(style_bright_opt, g.percent, UB_STORE_NOW, style_green_chg);
 if (look) {
  int was_due = d->blob_due; uint32_t due = d->due_gen, k = style_green_slot(g.scope);
  style_advance();
  d->act = !d->act; d->act_n = n; d->present = 1;
  (void)style_doc_blob(d);
  if (was_due && !d->blob_due) style_green_recovered(due);   /* GREEN's own put ended the look's lag */
  style_stage_doc(d, 0);
  style_green[k].gen = style_generation; style_green[k].pct = g.percent; style_green[k].have = 1;
  look_version = style_generation;   /* the join's version, fixed before the publication */
  style_publish();
 }
 if (deferred) {
  struct style_green_join *j = &style_joins[slot];
  memset(j, 0, sizeof *j); j->used = 1; j->ref = ref; j->chg = style_green_chg; j->look_version = look_version; j->look_failed = look_failed;
 }
 ub_log(ID, UB_ALWAYS, "brightness %u%% (GREEN)%s%s", (unsigned)g.percent, look ? " in the subtitle look" : "", look_failed ? "; the look could not take it" : "");
 ub_engage_kick(style_module());
}

/* ---- start and the module pass ------------------------------------------------------------------ */
static void style_start(void){
 int fd=open("/dev/urandom",O_RDONLY|O_CLOEXEC);
 if(fd<0||read(fd,&style_epoch,sizeof style_epoch)!=(ssize_t)sizeof style_epoch)style_epoch^=(uint32_t)getpid()*2654435761u;
 if(fd>=0)close(fd);
 if(!style_epoch)style_epoch=1;
 style_generation=0;style_classic_version=0;
 style_fp_opt=ub_option_find(ID,"font_percent");style_pos_opt=ub_option_find(ID,"position");style_bright_opt=ub_option_find(ID,"brightness");
 memset(style_joins,0,sizeof style_joins);
 for(unsigned i=0;i<2;i++){struct style_doc *d=&style_docs[i];d->present=0;d->act_n=0;d->known=0;d->base=BASE_UNKNOWN;d->version=0;d->blob_due=0;
  d->pub_from=0;d->pub_kind=BASE_UNKNOWN;d->pub_sha[0]=0;d->ref_sha[0]=0;}
 memset(style_green,0,sizeof style_green);style_pub_seen=0;   /* before the first publication */
 style_ready=1;
 style_domains();
 style_fonts_start();
 style_advance();
 style_publish();
}
/* every second: a document whose blob is due is tried again once its time came; published, it is a new generation (the
 * readers key what they hold by generation, so they read it; style_publish records it). GREEN's edits made while the
 * look was due were never published either: they move with it, so a draft based before it gets them re-applied
 * (style_prepare). */
static void style_blob_step(void){
 int done[2]={0,0};uint32_t due=style_docs[0].due_gen;unsigned long long now=ub_now_ms();
 for(unsigned i=0;i<2;i++){
  struct style_doc *d=&style_docs[i];
  if(!d->blob_due||now<d->blob_retry_at)continue;
  if(style_doc_blob(d))continue;
  done[i]=1;ub_log(ID,UB_ALWAYS,"subtitle look: %s published again",i?"Your style":"the look");
 }
 if(!done[0]&&!done[1])return;
 style_advance();
 if(done[0])style_green_recovered(due);
 style_publish();
}
static void style_step(struct ub_part *p,struct ub_target *t){
 (void)p;(void)t;
 style_blob_step();
 style_fonts_step();
}
#endif
