/* The UI model of the step-4 contract (platform/ui/helper_model.c): contract tests U1-U3, U9, G1,
 * G2. DONE before and after the snapshot that carries my chg, a newer change by
 * the other UI, a terminal effect without a save, a NOT_SAVED that a later flush turns into SAVED,
 * a new engage and a link loss, the banners, and "Saved" only for a SAVED settlement.
 * Run by tests/run_tests.py: host unit helper_model_test (sanitizers), static for ARM under qemu
 * (job system_headers). */
#include "platform/ui/helper_model.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static struct ub_sys_snapshot snap;
static uint8_t body[UB_SYS_TOPIC_MAX];

static void base(uint32_t epoch) {
 memset(&snap, 0, sizeof snap);
 snap.hdr.epoch = epoch; snap.hdr.log_mode = UB_SYS_LOG_MENU; snap.hdr.flags = UB_SYS_F_MENU_KNOWN;
 snap.opt[0] = (struct ub_sys_option_rec){UB_SYS_O_NETFLIX_KEY, 1, UB_SYS_E_OK, 0, 0, 0, 0, 0, UB_SYS_SAVED_NONE, 0, 0, 0};
 snap.opt[1] = (struct ub_sys_option_rec){UB_SYS_O_AUTO_OFF, 1, UB_SYS_E_IDLE, 0, 0, 0, 0, 0, UB_SYS_SAVED_NONE, 0, 0, 0};
 snap.act[0] = (struct ub_sys_action_rec){UB_SYS_A_LOG_SAVE, 0, 0, 0, 0, UB_SYS_SAVED_NONE, 0, 0, 0, 0};
 snap.facts.cpu_effective = 0xff;
}
static void feed(struct helper_model *m) {
 uint32_t n = ub_sys_topic_put(body, sizeof body, &snap, 2, 1);
 CHECK(n && helper_model_system(m, body, n) == 0);
}
static void state(struct helper_model *m, uint8_t media, uint8_t gate, uint8_t slot) {
 struct ub_store_state_hdr h = {1, 2, media >= UB_STORE_M_READABLE ? 7u : 0u, media, gate, slot, 0, 0, 0, 0, 0};
 uint8_t b[UB_STORE_STATE_HDR];
 ub_store_state_hdr_put(b, &h);
 CHECK(helper_model_store_state(m, b, sizeof b) == 0);
}
static unsigned row(const struct helper_model *m, uint16_t id, struct hm_row *r) {
 CHECK(helper_model_row(m, id, r) == 0);
 return r->status;
}

/* U2: both orders of DONE and the snapshot with my chg give the same rows */
static void orders(void) {
 for (int done_first = 0; done_first < 2; done_first++) {
  struct helper_model m; struct hm_row r;
  helper_model_init(&m); helper_model_link(&m, 1); state(&m, UB_STORE_M_VERIFIED, 1, UB_STORE_S_IDLE);
  base(9); feed(&m);
  CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_NONE && r.value == 0 && !r.mine);
  helper_model_sent(&m, UB_SYS_O_NETFLIX_KEY, 0, 41);
  CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_APPLYING && r.mine);
  if (done_first) { helper_model_answer(&m, 41, HM_A_DONE, 3); CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_APPLYING); }
  snap.opt[0].value = snap.opt[0].requested = UB_SYS_NETFLIX_HELPER; snap.opt[0].chg = snap.opt[0].effect_chg = 3; feed(&m);
  if (!done_first) helper_model_answer(&m, 41, HM_A_DONE, 3);
  CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_SAVING && r.mine && r.value == UB_SYS_NETFLIX_HELPER);   /* U9 */
  snap.opt[0].saved_chg = 3; snap.opt[0].saved = UB_STORE_NOT_SAVED; snap.opt[0].reason = UB_STORE_W_NO_MEDIA; feed(&m);
  CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_NOT_SAVED && r.detail && !strcmp(r.detail, hm_reason_text(UB_STORE_W_NO_MEDIA)));
  /* a later flush saves the same chg: upgraded */
  snap.opt[0].saved = UB_STORE_SAVED; snap.opt[0].reason = 0; snap.opt[0].media_gen = 7; feed(&m);
  CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_SAVED && r.mine && !r.detail);
 }
}

/* a newer change by the other UI supersedes mine: no result claimed for mine */
static void superseded(void) {
 struct helper_model m; struct hm_row r;
 helper_model_init(&m); helper_model_link(&m, 1);
 base(9); feed(&m);
 helper_model_sent(&m, UB_SYS_O_NETFLIX_KEY, 0, 5); helper_model_answer(&m, 5, HM_A_DONE, 1);
 snap.opt[0].chg = snap.opt[0].effect_chg = 2; snap.opt[0].saved_chg = 2; snap.opt[0].saved = UB_STORE_SAVED; feed(&m);
 CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_SAVED && !r.mine);
 /* an equal chg would have been mine: never "at least" */
 snap.opt[0].saved_chg = 2; snap.opt[0].saved = UB_STORE_NOT_SAVED; feed(&m);
 CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_NOT_SAVED && !r.mine);
}

/* EFFECT: applying, then a terminal failure without any save; a COALESCED ticket is forgotten */
static void effect(void) {
 struct helper_model m; struct hm_row r;
 helper_model_init(&m); helper_model_link(&m, 1);
 base(9); feed(&m);
 helper_model_sent(&m, UB_SYS_O_AUTO_OFF, 0, 10);
 helper_model_sent(&m, UB_SYS_O_AUTO_OFF, 0, 11);             /* a newer value replaced the queued one */
 helper_model_answer(&m, 10, HM_A_GONE, 0);                   /* COALESCED: an old ticket, ignored */
 CHECK(row(&m, UB_SYS_O_AUTO_OFF, &r) == HM_T_APPLYING && r.mine);
 helper_model_answer(&m, 11, HM_A_DONE, 4);
 snap.opt[1].chg = 4; snap.opt[1].requested = 1; snap.opt[1].effect = UB_SYS_E_APPLYING; snap.opt[1].effect_chg = 4; feed(&m);
 CHECK(row(&m, UB_SYS_O_AUTO_OFF, &r) == HM_T_APPLYING);
 snap.opt[1].effect = UB_SYS_E_UNKNOWN; snap.opt[1].effect_code = UB_SYS_EC_DEADLINE; snap.opt[1].value = -1;
 snap.opt_note[1].len = 7; memcpy(snap.opt_note[1].text, "no news", 7); feed(&m);
 CHECK(row(&m, UB_SYS_O_AUTO_OFF, &r) == HM_T_EFFECT_UNKNOWN && r.value == -1 && !strcmp(r.note, "no news"));
 snap.opt[1].effect = UB_SYS_E_FAILED; feed(&m);
 CHECK(row(&m, UB_SYS_O_AUTO_OFF, &r) == HM_T_EFFECT_FAILED);
 /* refused */
 helper_model_sent(&m, UB_SYS_O_AUTO_OFF, 0, 12); helper_model_answer(&m, 12, HM_A_REFUSED, UB_SYS_R_UNAVAILABLE);
 CHECK(row(&m, UB_SYS_O_AUTO_OFF, &r) == HM_T_REFUSED_UNAVAILABLE);
}

/* U3: a new engage (epoch) and a link loss drop my changes; the rows keep the last snapshot greyed */
static void restart(void) {
 struct helper_model m; struct hm_row r;
 helper_model_init(&m); helper_model_link(&m, 1);
 base(9); feed(&m);
 helper_model_sent(&m, UB_SYS_O_NETFLIX_KEY, 0, 5); helper_model_answer(&m, 5, HM_A_DONE, 1);
 helper_model_link(&m, 0);
 CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_NOT_RESPONDING && r.stale && r.known);
 CHECK(helper_model_banner(&m) == HM_T_NONE);
 helper_model_link(&m, 1);
 base(10); snap.opt[0].chg = snap.opt[0].effect_chg = 1; feed(&m);                      /* the new engage's chg 1 is not mine */
 CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_SAVING && !r.mine);
 /* a new epoch with the link up all along also drops mine */
 helper_model_sent(&m, UB_SYS_O_NETFLIX_KEY, 0, 6); helper_model_answer(&m, 6, HM_A_DONE, 2);
 base(11); snap.opt[0].chg = snap.opt[0].effect_chg = 2; feed(&m);
 CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_SAVING && !r.mine);
 /* U1: a malformed body leaves the model unchanged; an id this snapshot lacks is inert */
 CHECK(helper_model_system(&m, body, 3) == -1);
 CHECK(row(&m, UB_SYS_O_CPU_OPTIMIZE, &r) == HM_T_WAITING && !r.known);
 CHECK(helper_model_row(&m, UB_SYS_O_LAST + 1, &r) == -1 && helper_model_row(&m, 0, &r) == -1);
 helper_model_init(&m);
 CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_WAITING && r.stale && !r.known);   /* never connected: inert */
}

/* actions: LOG_SAVE offered only in log mode "menu" with writes enabled; outcome by act_chg */
static void actions(void) {
 struct helper_model m; struct hm_row r;
 helper_model_init(&m); helper_model_link(&m, 1); base(9); feed(&m);
 state(&m, UB_STORE_M_VERIFIED, 1, UB_STORE_S_IDLE);
 CHECK(helper_model_log_save_offered(&m) && helper_model_action_row(&m, UB_SYS_A_LOG_SAVE, &r) == 0 && r.avail);
 state(&m, UB_STORE_M_VERIFIED, 0, UB_STORE_S_IDLE); CHECK(!helper_model_log_save_offered(&m));
 /* the disabled idle row says why before anything is sent */
 CHECK(helper_model_action_row(&m, UB_SYS_A_LOG_SAVE, &r) == 0 && !r.avail && r.status == HM_T_REFUSED_GATE);
 state(&m, UB_STORE_M_VERIFIED, 1, UB_STORE_S_IDLE);
 snap.hdr.log_mode = UB_SYS_LOG_ALWAYS; feed(&m); CHECK(!helper_model_log_save_offered(&m));
 CHECK(helper_model_action_row(&m, UB_SYS_A_LOG_SAVE, &r) == 0 && !r.avail && r.status == HM_T_REFUSED_UNAVAILABLE);
 snap.hdr.log_mode = UB_SYS_LOG_OFF; feed(&m);
 CHECK(helper_model_action_row(&m, UB_SYS_A_LOG_SAVE, &r) == 0 && !r.avail && r.status == HM_T_REFUSED_UNAVAILABLE);
 snap.hdr.log_mode = UB_SYS_LOG_MENU; feed(&m);
 helper_model_sent(&m, 0, UB_SYS_A_LOG_SAVE, 20); helper_model_answer(&m, 20, HM_A_DONE, 3);
 snap.act[0].state = UB_SYS_AS_RUNNING; snap.act[0].act_chg = 3; feed(&m);
 CHECK(helper_model_action_row(&m, UB_SYS_A_LOG_SAVE, &r) == 0 && r.status == HM_T_WORKING && r.mine);
 snap.act[0].state = 0; snap.act[0].done_chg = 3; snap.act[0].outcome = UB_SYS_OC_FAILED;
 snap.act[0].saved = UB_STORE_NOT_SAVED; snap.act[0].reason = UB_STORE_W_IO; feed(&m);
 CHECK(helper_model_action_row(&m, UB_SYS_A_LOG_SAVE, &r) == 0 && r.status == HM_T_NOT_SAVED && !strcmp(r.detail, hm_reason_text(UB_STORE_W_IO)));
 helper_model_sent(&m, 0, UB_SYS_A_LOG_SAVE, 21); helper_model_answer(&m, 21, HM_A_REFUSED, UB_SYS_R_GATE);
 CHECK(helper_model_action_row(&m, UB_SYS_A_LOG_SAVE, &r) == 0 && r.status == HM_T_REFUSED_GATE);
}

/* READY alone never makes the previous connection's topics current: rows stay greyed until this
 * connection's SYSTEM, the banner and the log offer wait for this connection's STORE STATE; both orders */
static void fresh(void) {
 for (int sys_first = 0; sys_first < 2; sys_first++) {
  struct helper_model m; struct hm_row r;
  helper_model_init(&m); helper_model_link(&m, 1); base(9); feed(&m); state(&m, UB_STORE_M_VERIFIED, 0, UB_STORE_S_IDLE);
  CHECK(helper_model_banner(&m) == HM_T_BANNER_GATE);
  helper_model_link(&m, 0); helper_model_link(&m, 1);
  CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_NOT_RESPONDING && r.stale);
  CHECK(helper_model_banner(&m) == HM_T_NONE && !helper_model_log_save_offered(&m));
  if (sys_first) {
   base(9); feed(&m);
   CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_NONE && !r.stale);
   CHECK(helper_model_banner(&m) == HM_T_NONE && !helper_model_log_save_offered(&m));   /* the old gate is not used */
   state(&m, UB_STORE_M_VERIFIED, 1, UB_STORE_S_IDLE);
  } else {
   state(&m, UB_STORE_M_VERIFIED, 1, UB_STORE_S_IDLE);
   CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_NOT_RESPONDING && r.stale);         /* still the old snapshot */
   CHECK(helper_model_banner(&m) == HM_T_NONE && !helper_model_log_save_offered(&m));
   base(9); feed(&m);
  }
  CHECK(row(&m, UB_SYS_O_NETFLIX_KEY, &r) == HM_T_NONE && !r.stale && helper_model_log_save_offered(&m));
 }
}

/* G2: the banners from STORE STATE, on any firmware */
static void banners(void) {
 struct helper_model m;
 helper_model_init(&m); helper_model_link(&m, 1);
 CHECK(helper_model_banner(&m) == HM_T_NONE);
 state(&m, UB_STORE_M_VERIFIED, 0, UB_STORE_S_IDLE);    CHECK(helper_model_banner(&m) == HM_T_BANNER_GATE);
 state(&m, UB_STORE_M_NONE, 1, UB_STORE_S_IDLE);        CHECK(helper_model_banner(&m) == HM_T_BANNER_NO_MEDIA);
 state(&m, UB_STORE_M_AMBIGUOUS, 1, UB_STORE_S_IDLE);   CHECK(helper_model_banner(&m) == HM_T_BANNER_AMBIGUOUS);
 state(&m, UB_STORE_M_UNREADABLE, 1, UB_STORE_S_IDLE);  CHECK(helper_model_banner(&m) == HM_T_BANNER_UNREADABLE);
 state(&m, UB_STORE_M_READABLE, 1, UB_STORE_S_IDLE);    CHECK(helper_model_banner(&m) == HM_T_BANNER_UNVERIFIED);
 state(&m, UB_STORE_M_VERIFIED, 1, UB_STORE_S_OVERDUE); CHECK(helper_model_banner(&m) == HM_T_BANNER_OVERDUE);
 state(&m, UB_STORE_M_VERIFIED, 1, UB_STORE_S_LOCKED_OUT); CHECK(helper_model_banner(&m) == HM_T_BANNER_LOCKED_OUT);
 state(&m, UB_STORE_M_VERIFIED, 1, UB_STORE_S_RUNNING); CHECK(helper_model_banner(&m) == HM_T_NONE);
 { uint8_t b[3] = {0}; CHECK(helper_model_store_state(&m, b, 3) == -1 && helper_model_banner(&m) == HM_T_NONE); }
}

/* G1: across every saved, reason and effect, "Saved" only where the settlement for my chg is SAVED */
static void g1(void) {
 static const uint8_t saved[] = {UB_STORE_SAVED, UB_STORE_NOT_SAVED, UB_STORE_UNKNOWN, UB_STORE_APPLIED_ONLY, UB_SYS_SAVED_NONE};
 for (unsigned s = 0; s < sizeof saved; s++)
  for (unsigned reason = 0; reason <= UB_SYS_REASON_LAST; reason++)
   for (unsigned e = UB_SYS_E_IDLE; e <= UB_SYS_E_UNKNOWN; e++)
    for (unsigned same = 0; same < 2; same++) {
     struct helper_model m; struct hm_row r;
     helper_model_init(&m); helper_model_link(&m, 1); base(9); feed(&m);
     helper_model_sent(&m, UB_SYS_O_AUTO_OFF, 0, 1); helper_model_answer(&m, 1, HM_A_DONE, 5);
     snap.opt[1].chg = 5; snap.opt[1].effect = (uint8_t)e; snap.opt[1].effect_chg = 5;
     snap.opt[1].saved_chg = same ? 5 : 4; snap.opt[1].saved = saved[s]; snap.opt[1].reason = (uint8_t)reason; feed(&m);
     row(&m, UB_SYS_O_AUTO_OFF, &r);
     int says_saved = !strcmp(hm_text(r.status), "Saved");
     CHECK(says_saved == (same && saved[s] == UB_STORE_SAVED && e != UB_SYS_E_FAILED && e != UB_SYS_E_UNKNOWN));
    }
 /* the table: every text present, distinct where it matters, and every reason has a text */
 for (unsigned i = 1; i < HM_T_COUNT; i++) CHECK(hm_text(i)[0]);
 for (unsigned i = 1; i <= UB_SYS_REASON_LAST; i++) CHECK(hm_reason_text(i)[0]);
 CHECK(!strcmp(hm_text(HM_T_SAVED), "Saved") && strcmp(hm_text(HM_T_APPLIED_ONLY), "Saved") && hm_text(HM_T_COUNT)[0] == 0);
}

int main(void) {
 orders(); superseded(); effect(); restart(); fresh(); actions(); banners(); g1();
 printf("helper_model_test %s\n", fails ? "FAILED" : "passed: both orders, superseded, effects, restart, actions, banners, Saved only when SAVED");
 return fails != 0;
}
