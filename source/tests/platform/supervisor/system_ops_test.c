/* engage's SYSTEM owner (platform/supervisor/system.c) with its real code and fake neighbours:
 * the bus call (what the handler answers), the CONFIG stage and its settlements, and two test
 * modules owning options and actions. Tests O1, O2, O7, O8, E1
 * and E4 (a module switched off answers its own ops R_UNAVAILABLE). */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "platform/supervisor/engage_bus.h"
#include "platform/bus/bus.h"
#include "platform/bus/ops.h"
#include "platform/store/store_wire.h"

/* ---- the bus call as the server hands it over, and its answer ---- */
struct ub_bus_call { struct ub_bus_op op; const uint8_t *body; uint16_t len; int answered; int kind; int32_t result; uint32_t retry; uint8_t done[8]; uint16_t done_len; int busy_on_done; };
enum { A_NONE, A_DONE, A_BUSY, A_REFUSE };
const struct ub_bus_op *ub_bus_call_op(const struct ub_bus_call *c) { return &c->op; }
const uint8_t *ub_bus_call_body(const struct ub_bus_call *c, uint16_t *len) { *len = c->len; return c->body; }
int ub_bus_done(struct ub_bus_call *c, int32_t result, const void *body, uint16_t len) {
 assert(!c->answered); c->answered = 1;
 if (c->busy_on_done) { c->kind = A_BUSY; return 1; }   /* the bus turned it into BUSY (backpressure) */
 c->kind = A_DONE; c->result = result; memcpy(c->done, body, len); c->done_len = len; return 0;
}
int ub_bus_busy(struct ub_bus_call *c, uint32_t retry) { assert(!c->answered); c->answered = 1; c->kind = A_BUSY; c->retry = retry; return 0; }
int ub_bus_refuse(struct ub_bus_call *c, int32_t result) { assert(!c->answered); c->answered = 1; c->kind = A_REFUSE; c->result = result; return 0; }
void ub_bus_json_begin(struct ub_bus_json *j, const char *k) { (void)j; (void)k; }
void ub_bus_json_array(struct ub_bus_json *j, const char *k) { (void)j; (void)k; }
void ub_bus_json_end(struct ub_bus_json *j) { (void)j; }
void ub_bus_json_u32(struct ub_bus_json *j, const char *k, uint32_t v) { (void)j; (void)k; (void)v; }
void ub_bus_json_i32(struct ub_bus_json *j, const char *k, int32_t v) { (void)j; (void)k; (void)v; }
void ub_bus_json_str(struct ub_bus_json *j, const char *k, const char *v) { (void)j; (void)k; (void)v; }
unsigned long long ub_now_ms(void) { return 1000; }

/* ---- CONFIG: stages recorded, settlements set by the test ---- */
static struct { const struct ub_option *o; int value; uint32_t chg; } stages[16];
static unsigned stage_count;
static struct ub_config_settled settled;
static const struct ub_option *settled_o;
uint32_t ub_config_stage(const struct ub_option *o, int value, unsigned urgency, uint32_t chg) {
 (void)urgency; *o->value = value; stages[stage_count].o = o; stages[stage_count].value = value; stages[stage_count].chg = chg; return ++stage_count;
}
void ub_config_settled(const struct ub_option *o, struct ub_config_settled *out) {
 if (o == settled_o) *out = settled; else { memset(out, 0, sizeof *out); out->saved = 0xffu; }
}

/* ---- two modules: RAM options with a check and a follow-up, an EFFECT option, an action ---- */
static int region_value = 1, netflix_value = 2, power_value = 1, power_enabled = 1;
static int region_busy, set_calls, effect_starts_in_handler, kicked;
static uint32_t last_set_chg, last_act;
static const char *const bd_names[] = {UB_SYS_VALUES_BD_REGION(UB_SYS_VALUE_NAME) 0};
static const char *const nf_names[] = {UB_SYS_VALUES_NETFLIX_KEY(UB_SYS_VALUE_NAME) 0};
static const char *const onoff[] = {UB_SYS_VALUES_AUTO_OFF(UB_SYS_VALUE_NAME) 0};
static const struct ub_option ra_options[] = {
 {"bd_region", 0, 5, &region_value, bd_names, UB_SYS_O_BD_REGION}, {"netflix_key", 0, 2, &netflix_value, nf_names, UB_SYS_O_NETFLIX_KEY}, {0, 0, 0, 0, 0, 0}};
static int ra_check(const struct ub_option *o, int value, uint32_t *retry) {
 if (o == &ra_options[0] && value == UB_SYS_BD_AUTO) return UB_SYS_R_UNAVAILABLE;
 if (o == &ra_options[0] && region_busy) { *retry = 777; return -1; }
 return 0;
}
static void ra_set(const struct ub_option *o, int value, uint32_t chg) { (void)o; (void)value; set_calls++; last_set_chg = chg; }
static struct ub_module ra = {"ra", "test", 1, ra_options, 0, 0, 0, 0, 0, 0, ra_check, ra_set};
static const struct ub_option pw_options[] = {{"auto_off", 0, 1, &power_value, onoff, UB_SYS_O_AUTO_OFF}, {0, 0, 0, 0, 0, 0}};
static struct { int waiting, value; uint32_t chg; } want;
static void pw_set(const struct ub_option *o, int value, uint32_t chg) {
 (void)o; want.waiting = 1; want.value = value; want.chg = chg; kicked++;   /* records: the effect starts in the pass */
}
static int pw_action(struct ub_module *m, uint16_t id, uint32_t act, uint32_t *retry) {
 (void)m; (void)retry;
 if (id != UB_SYS_A_LOG_SAVE) return UB_SYS_R_ACTION;
 if (!act) return 0;
 last_act = act;
 ub_sys_action_end(id, act, UB_SYS_OC_OK, UB_STORE_APPLIED_ONLY, UB_STORE_W_GATE, 0, 0);   /* settles at once */
 return 0;
}
static const uint16_t pw_actions[] = {UB_SYS_A_LOG_SAVE};
static const struct ub_module_bus pw_bus = {0, 0, 0, 0, pw_actions, 1, pw_action, 0, 0, 0};
static struct ub_module pw = {"pw", "test", 1, pw_options, 0, 0, 0, 0, 0, &pw_bus, 0, pw_set};
struct ub_module *const ub_modules[] = {&ra, &pw, 0};
/* the loop's calls system.c may make */
void ub_engage_kick(struct ub_module *m) { (void)m; }
void ub_engage_publish(uint16_t t) { (void)t; }

static int call(uint16_t op, const uint8_t *body, uint16_t len, struct ub_bus_call *c) {
 memset(c, 0, sizeof *c); c->op.op = op; c->body = body; c->len = len;
 ub_sys_on_request(c);
 assert(c->answered);
 return c->kind;
}
static int set_option(uint16_t id, int32_t value, struct ub_bus_call *c) {
 struct ub_sys_set_option s = {id, 0, value}; static uint8_t b[UB_SYS_SET_OPTION_BYTES];
 ub_sys_set_option_put(b, &s);
 return call(UB_SYS_SET_OPTION, b, sizeof b, c);
}
static uint32_t done_chg(const struct ub_bus_call *c) { uint32_t chg = 0; assert(c->kind == A_DONE && !ub_sys_done_get(c->done, c->done_len, &chg)); return chg; }
static void snapshot(struct ub_sys_snapshot *s) {
 uint8_t body[UB_SYS_TOPIC_MAX];
 uint16_t n = ub_sys_render(body, sizeof body);
 assert(n && !ub_sys_topic_get(body, n, s));
}
static const struct ub_sys_option_rec *rec(const struct ub_sys_snapshot *s, uint16_t id) {
 for (unsigned i = 0; i < s->hdr.option_count; i++) if (s->opt[i].id == id) return &s->opt[i];
 return 0;
}

int main(void) {
 struct ub_bus_call c;
 struct ub_sys_snapshot s;
 unsigned cases = 0;
 uint32_t chg;
 ub_sys_init();
 /* before any module offered its options (start-up read): every option R_UNAVAILABLE */
 assert(set_option(UB_SYS_O_BD_REGION, UB_SYS_BD_A, &c) == A_REFUSE && c.result == UB_SYS_R_UNAVAILABLE && !stage_count); cases++;
 ub_sys_avail(UB_SYS_O_BD_REGION, 1); ub_sys_avail(UB_SYS_O_NETFLIX_KEY, 1); ub_sys_avail(UB_SYS_O_AUTO_OFF, 1);
 /* O1: a RAM option: DONE{chg}, applied and staged with that chg, the module's follow-up, the topic */
 assert(set_option(UB_SYS_O_BD_REGION, UB_SYS_BD_A, &c) == A_DONE && (chg = done_chg(&c)) == 1);
 assert(region_value == UB_SYS_BD_A && stage_count == 1 && stages[0].chg == 1 && set_calls == 1 && last_set_chg == 1);
 assert(ub_sys_take_dirty());
 snapshot(&s);
 assert(rec(&s, UB_SYS_O_BD_REGION)->chg == 1 && rec(&s, UB_SYS_O_BD_REGION)->value == UB_SYS_BD_A && rec(&s, UB_SYS_O_BD_REGION)->effect == UB_SYS_E_OK &&
        rec(&s, UB_SYS_O_BD_REGION)->effect_chg == 1 && rec(&s, UB_SYS_O_BD_REGION)->saved == UB_SYS_SAVED_NONE); cases++;
 /* the same value again still gets a new chg (the user asked; the UI waits for its own) */
 assert(set_option(UB_SYS_O_BD_REGION, UB_SYS_BD_A, &c) == A_DONE && done_chg(&c) == 2 && stage_count == 2); cases++;
 /* O2: refusals change nothing and publish nothing */
 ub_sys_take_dirty();
 assert(set_option(99, 0, &c) == A_REFUSE && c.result == UB_SYS_R_OPTION);
 assert(set_option(UB_SYS_O_BD_REGION, 6, &c) == A_REFUSE && c.result == UB_SYS_R_VALUE);
 assert(set_option(UB_SYS_O_INTERNET_KEY, 0, &c) == A_REFUSE && c.result == UB_SYS_R_OPTION);   /* no module of this build owns it */
 assert(set_option(UB_SYS_O_DVD_REGION, 0, &c) == A_REFUSE && c.result == UB_SYS_R_OPTION);
 {struct ub_sys_set_option bad = {UB_SYS_O_BD_REGION, 1, 0}; uint8_t b[8]; ub_sys_set_option_put(b, &bad);
  assert(call(UB_SYS_SET_OPTION, b, 8, &c) == A_REFUSE && c.result == UB_SYS_R_OPTION);}
 assert(stage_count == 2 && set_calls == 2 && !ub_sys_take_dirty()); cases++;
 /* O8: the module's check: a refusal and BUSY leave no trace; then admitted */
 assert(set_option(UB_SYS_O_BD_REGION, UB_SYS_BD_AUTO, &c) == A_REFUSE && c.result == UB_SYS_R_UNAVAILABLE);
 region_busy = 1; assert(set_option(UB_SYS_O_BD_REGION, UB_SYS_BD_B, &c) == A_BUSY && c.retry == 777); region_busy = 0;
 assert(stage_count == 2 && set_calls == 2 && region_value == UB_SYS_BD_A && !ub_sys_take_dirty()); cases++;
 /* the bus turns a DONE into BUSY (no free receipt slot): nothing committed */
 memset(&c, 0, sizeof c); {struct ub_sys_set_option x = {UB_SYS_O_BD_REGION, 0, UB_SYS_BD_C}; static uint8_t b[8]; ub_sys_set_option_put(b, &x);
  c.op.op = UB_SYS_SET_OPTION; c.body = b; c.len = 8; c.busy_on_done = 1; ub_sys_on_request(&c);}
 assert(c.kind == A_BUSY && region_value == UB_SYS_BD_A && stage_count == 2 && ub_sys_option_chg(UB_SYS_O_BD_REGION) == 2); cases++;
 /* E1: an EFFECT option: DONE, PENDING, recorded for the module pass, nothing staged in the handler */
 assert(set_option(UB_SYS_O_AUTO_OFF, UB_SYS_OFF, &c) == A_DONE && (chg = done_chg(&c)) == 1);
 assert(want.waiting && want.chg == 1 && want.value == 0 && stage_count == 2 && power_value == 1 && !effect_starts_in_handler);
 snapshot(&s); assert(rec(&s, UB_SYS_O_AUTO_OFF)->effect == UB_SYS_E_PENDING && rec(&s, UB_SYS_O_AUTO_OFF)->requested == 0 && rec(&s, UB_SYS_O_AUTO_OFF)->value == 0); cases++;
 ub_sys_effect(UB_SYS_O_AUTO_OFF, 1, UB_SYS_E_UNKNOWN, -1, UB_SYS_EC_DEADLINE); ub_sys_option_note(UB_SYS_O_AUTO_OFF, "native acknowledgement deadline elapsed");
 snapshot(&s); assert(rec(&s, UB_SYS_O_AUTO_OFF)->effect == UB_SYS_E_UNKNOWN && rec(&s, UB_SYS_O_AUTO_OFF)->value == -1 && rec(&s, UB_SYS_O_AUTO_OFF)->effect_code == UB_SYS_EC_DEADLINE);
 assert(!memcmp(s.opt_note[1].text, "native acknowledgement deadline elapsed", s.opt_note[1].len)); cases++;
 /* a value found without a change (a start, an automatic apply, a refresh): only the value; the last
  * change's answer (UNKNOWN for change 1) stays */
 ub_sys_effect_value(UB_SYS_O_AUTO_OFF, 1);
 snapshot(&s); assert(rec(&s, UB_SYS_O_AUTO_OFF)->value == 1 && rec(&s, UB_SYS_O_AUTO_OFF)->effect == UB_SYS_E_UNKNOWN &&
                      rec(&s, UB_SYS_O_AUTO_OFF)->effect_chg == 1 && rec(&s, UB_SYS_O_AUTO_OFF)->effect_code == UB_SYS_EC_DEADLINE); cases++;
 /* O3 / O7: a settlement of the key shows as saved_chg, saved, reason (and media_gen only for SAVED) */
 settled_o = &ra_options[0]; settled.chg = 2; settled.saved = UB_STORE_UNKNOWN; settled.reason = UB_STORE_W_IO; settled.media_gen = 0;
 snapshot(&s); assert(rec(&s, UB_SYS_O_BD_REGION)->saved_chg == 2 && rec(&s, UB_SYS_O_BD_REGION)->saved == UB_STORE_UNKNOWN && !rec(&s, UB_SYS_O_BD_REGION)->media_gen);
 settled.saved = UB_STORE_SAVED; settled.reason = 0; settled.media_gen = 9;
 snapshot(&s); assert(rec(&s, UB_SYS_O_BD_REGION)->saved == UB_STORE_SAVED && rec(&s, UB_SYS_O_BD_REGION)->media_gen == 9); cases++;
 /* actions: an unknown one R_ACTION; DONE{act_chg}, the owner settles it */
 {uint8_t b[4]; ub_sys_action_put(b, UB_SYS_A_SSH_START); assert(call(UB_SYS_ACTION, b, 4, &c) == A_REFUSE && c.result == UB_SYS_R_ACTION);
  ub_sys_action_put(b, UB_SYS_A_LOG_SAVE); assert(call(UB_SYS_ACTION, b, 4, &c) == A_DONE && done_chg(&c) == 1 && last_act == 1);}
 snapshot(&s); assert(s.hdr.action_count == 1 && s.act[0].id == UB_SYS_A_LOG_SAVE && s.act[0].done_chg == 1 && s.act[0].state == UB_SYS_AS_IDLE &&
                      s.act[0].outcome == UB_SYS_OC_OK && s.act[0].saved == UB_STORE_APPLIED_ONLY && s.act[0].reason == UB_STORE_W_GATE); cases++;
 /* E4: a module switched off answers its options and its actions R_UNAVAILABLE */
 pw.enabled = 0;
 assert(set_option(UB_SYS_O_AUTO_OFF, UB_SYS_ON, &c) == A_REFUSE && c.result == UB_SYS_R_UNAVAILABLE);
 {uint8_t b[4]; ub_sys_action_put(b, UB_SYS_A_LOG_SAVE); assert(call(UB_SYS_ACTION, b, 4, &c) == A_REFUSE && c.result == UB_SYS_R_UNAVAILABLE);}
 assert(last_act == 1 && want.chg == 1); pw.enabled = power_enabled; cases++;
 /* flags, log mode and facts reach the topic; the epoch is nonzero */
 ub_sys_flag(UB_SYS_F_EXTSUB | UB_SYS_F_REMOTE_KEYS, 1); ub_sys_log_mode(UB_SYS_LOG_MENU); ub_sys_facts_region(7, 2); ub_sys_facts_ssh(1, 0); ub_sys_facts_cpu(1);
 snapshot(&s); assert(s.hdr.epoch && s.hdr.flags == (UB_SYS_F_EXTSUB | UB_SYS_F_REMOTE_KEYS) && s.hdr.log_mode == UB_SYS_LOG_MENU &&
                      s.facts.disc_region == 7 && s.facts.player_region == 2 && s.facts.ssh_running == 1 && s.facts.cpu_effective == 1); cases++;
 printf("system_ops_test passed (%u cases)\n", cases);
 return 0;
}
