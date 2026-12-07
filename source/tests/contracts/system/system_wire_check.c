/* The step-4 contract's SYSTEM wire (platform/supervisor/system_wire.h), the engage.sock registry
 * additions (platform/bus/ops.h) and the store's reason names (store_wire.h): golden bytes from the
 * contract's layout, decoders on malformed and unaligned input, the value tables.
 * Run by tests/run_tests.py: host unit system_wire_check (sanitizers), static for ARM under qemu
 * (job system_headers). */
#include "platform/supervisor/system_wire.h"
#include "platform/bus/ops.h"
#include "platform/store/store_wire.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* epoch 0x11223344, flags EXTSUB|MENU_KNOWN, log menu; AUTO_OFF on, chg 5 effect OK saved SAVED on
 * media 9; LOG_SAVE ok on media 9; facts disc A, player A, ssh running, cpu on, ssh_code -1;
 * notes "ok" and "" (from the contract's table, encoded independently) */
static const uint8_t golden_topic[92] = {
 0x44,0x33,0x22,0x11,0x21,0x00,0x00,0x00,0x01,0x01,0x20,0x01,0x18,0x10,0x00,0x00,
 0x07,0x00,0x01,0x03,0x01,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x05,0x00,0x00,0x00,0x05,0x00,0x00,0x00,
 0x05,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x09,0x00,0x00,0x00,
 0x01,0x00,0x00,0x01,0x02,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x09,0x00,0x00,0x00,
 0x00,0x00,0x00,0x00,
 0x04,0x01,0x01,0x01,0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
 0x02,0x6f,0x6b,0x00};

static void golden_snapshot(struct ub_sys_snapshot *s) {
 memset(s, 0, sizeof *s);
 s->hdr.epoch = 0x11223344u; s->hdr.flags = UB_SYS_F_EXTSUB | UB_SYS_F_MENU_KNOWN; s->hdr.log_mode = UB_SYS_LOG_MENU;
 s->opt[0] = (struct ub_sys_option_rec){UB_SYS_O_AUTO_OFF, 1, UB_SYS_E_OK, 1, 1, 5, 5, 5, UB_STORE_SAVED, 0, 0, 9};
 s->act[0] = (struct ub_sys_action_rec){UB_SYS_A_LOG_SAVE, UB_SYS_AS_IDLE, UB_SYS_OC_OK, 2, 2, UB_STORE_SAVED, 0, 0, 9, 0};
 s->facts = (struct ub_sys_facts){4, 1, 1, 1, -1, {0, 0}};
 s->opt_note[0].len = 2; memcpy(s->opt_note[0].text, "ok", 2);
}

static void topic(void) {
 struct ub_sys_snapshot s, g;
 uint8_t out[UB_SYS_TOPIC_MAX + 1], b[sizeof golden_topic + 1];
 uint32_t n;
 golden_snapshot(&s);
 n = ub_sys_topic_put(out, sizeof out, &s, 1, 1);
 CHECK(n == sizeof golden_topic && !memcmp(out, golden_topic, sizeof golden_topic));
 CHECK(ub_sys_topic_put(out, sizeof golden_topic - 1, &s, 1, 1) == 0);          /* cap short */
 CHECK(ub_sys_topic_put(out, sizeof out, &s, UB_SYS_TOPIC_OPTIONS + 1, 1) == 0);
 b[0] = 0xAA; memcpy(b + 1, golden_topic, sizeof golden_topic);                  /* an odd address */
 CHECK(ub_sys_topic_get(b + 1, sizeof golden_topic, &g) == 0);
 CHECK(!memcmp(&g.hdr, &s.hdr, sizeof g.hdr) && !memcmp(&g.opt[0], &s.opt[0], sizeof g.opt[0]) &&
       !memcmp(&g.act[0], &s.act[0], sizeof g.act[0]) && !memcmp(&g.facts, &s.facts, sizeof g.facts));
 CHECK(g.opt_note[0].len == 2 && !memcmp(g.opt_note[0].text, "ok", 2) && g.act_note[0].len == 0);
 /* every truncation and one byte too many */
 for (uint32_t k = 0; k < sizeof golden_topic; k++) CHECK(ub_sys_topic_get(golden_topic, k, &g) == -1);
 memcpy(b, golden_topic, sizeof golden_topic); b[sizeof golden_topic] = 0;
 CHECK(ub_sys_topic_get(b, sizeof golden_topic + 1, &g) == -1);
 /* one bad field at a time */
 static const struct { unsigned at; uint8_t v; } bad[] = {
  {0, 0}, /* epoch 0 needs all four: below */ {6, 0x40}, {8, 3}, {9, 9}, {10, 33}, {11, 5}, {12, 25}, {13, 17}, {14, 1},
  {16, 0}, {18, 2}, {19, 6}, {40, 4}, {41, 14},                      /* option: id 0, avail, effect, saved, reason */
  {50, 2}, {51, 5}, {60, 4}, {68, 1},                                /* action: state, outcome, saved, reserved */
  {74, 2}, {75, 2}, {80, 1},                                         /* facts: ssh_running, cpu_effective, reserved */
  {88, 96}, {88, 3}, {91, 1},                                       /* note longer than its room, past the end */
  {72, 3}, {73, 5},                                                  /* PSR20 values: 0 1 2 4 7 only */
  {20, 2}, {24, 9}};                                                 /* AUTO_OFF value / requested beyond its values */
 for (unsigned i = 1; i < sizeof bad / sizeof *bad; i++) {
  memcpy(b, golden_topic, sizeof golden_topic); b[bad[i].at] = bad[i].v;
  CHECK(ub_sys_topic_get(b, sizeof golden_topic, &g) == -1);
 }
 memcpy(b, golden_topic, sizeof golden_topic); memset(b, 0, 4);
 CHECK(ub_sys_topic_get(b, sizeof golden_topic, &g) == -1);
 memcpy(b, golden_topic, sizeof golden_topic); b[75] = 0xff;            /* cpu unknown is valid */
 CHECK(ub_sys_topic_get(b, sizeof golden_topic, &g) == 0 && g.facts.cpu_effective == 0xff);
 /* a duplicate option id */
 golden_snapshot(&s); s.opt[1] = s.opt[0];
 n = ub_sys_topic_put(out, sizeof out, &s, 2, 0);
 CHECK(n && ub_sys_topic_get(out, n, &g) == -1);
 /* the largest snapshot: every option and action with a 95-byte note */
 golden_snapshot(&s);
 for (unsigned i = 0; i < UB_SYS_TOPIC_OPTIONS; i++) {
  s.opt[i] = s.opt[0]; s.opt[i].id = (uint16_t)(i + 1); s.opt_note[i].len = UB_SYS_NOTE_MAX; memset(s.opt_note[i].text, 'x', UB_SYS_NOTE_MAX);
 }
 for (unsigned i = 0; i < UB_SYS_TOPIC_ACTIONS; i++) {
  s.act[i] = s.act[0]; s.act[i].id = (uint16_t)(i + 1); s.act_note[i].len = UB_SYS_NOTE_MAX; memset(s.act_note[i].text, 'y', UB_SYS_NOTE_MAX);
 }
 n = ub_sys_topic_put(out, sizeof out, &s, UB_SYS_TOPIC_OPTIONS, UB_SYS_TOPIC_ACTIONS);
 CHECK(n == UB_SYS_TOPIC_MAX && ub_sys_topic_get(out, n, &g) == 0 && g.act_note[3].len == UB_SYS_NOTE_MAX && g.act_note[3].text[94] == 'y');
 s.opt_note[0].len = UB_SYS_NOTE_MAX + 1;
 CHECK(ub_sys_topic_put(out, sizeof out, &s, UB_SYS_TOPIC_OPTIONS, UB_SYS_TOPIC_ACTIONS) == 0);
}

static void domains(void) {
 struct ub_sys_snapshot s, g;
 uint8_t out[UB_SYS_TOPIC_MAX];
 uint32_t n;
 golden_snapshot(&s); s.opt[0].saved = UB_STORE_NOT_SAVED;             /* media_gen 9 without SAVED */
 n = ub_sys_topic_put(out, sizeof out, &s, 1, 1); CHECK(n && ub_sys_topic_get(out, n, &g) == -1);
 s.opt[0].media_gen = 0; n = ub_sys_topic_put(out, sizeof out, &s, 1, 1); CHECK(n && ub_sys_topic_get(out, n, &g) == 0);
 golden_snapshot(&s); s.act[0].saved = UB_STORE_UNKNOWN;
 n = ub_sys_topic_put(out, sizeof out, &s, 1, 1); CHECK(n && ub_sys_topic_get(out, n, &g) == -1);
 golden_snapshot(&s); s.opt[0].value = -1;                                /* unknown effective value */
 n = ub_sys_topic_put(out, sizeof out, &s, 1, 1); CHECK(n && ub_sys_topic_get(out, n, &g) == 0);
 golden_snapshot(&s); s.opt[0].id = 200; s.opt[0].value = 12345;          /* a later build's option: any value */
 n = ub_sys_topic_put(out, sizeof out, &s, 1, 1); CHECK(n && ub_sys_topic_get(out, n, &g) == 0);
 golden_snapshot(&s); s.facts.disc_region = 7; s.facts.player_region = 0;
 n = ub_sys_topic_put(out, sizeof out, &s, 1, 1); CHECK(n && ub_sys_topic_get(out, n, &g) == 0);
 /* every bus id has values and a class; which module option it is lives in the module tables
  * (struct ub_option's bus id), checked by the job system_values */
 for (unsigned id = 1; id <= UB_SYS_O_LAST; id++) CHECK(ub_sys_option_values(id) >= 2 && ub_sys_option_class(id) != UB_SYS_C_NONE);
 CHECK(!ub_sys_option_values(0) && !ub_sys_option_values(UB_SYS_O_LAST + 1) && ub_sys_option_class(0) == UB_SYS_C_NONE);
}

static void bodies(void) {
 static const uint8_t set_golden[8] = {0x01,0x00,0x00,0x00,0x05,0x00,0x00,0x00};   /* BD region ABC */
 static const uint8_t act_golden[4] = {0x02,0x00,0x00,0x00};                       /* SSH start */
 struct ub_sys_set_option s = {UB_SYS_O_BD_REGION, 0, UB_SYS_BD_ABC}, g;
 uint8_t b[9];
 uint16_t a;
 uint32_t chg;
 ub_sys_set_option_put(b + 1, &s);
 CHECK(!memcmp(b + 1, set_golden, 8));
 CHECK(ub_sys_set_option_get(b + 1, 8, &g) == 0 && g.option == UB_SYS_O_BD_REGION && g.value == UB_SYS_BD_ABC);
 CHECK(ub_sys_set_option_get(b + 1, 7, &g) == UB_SYS_R_OPTION);
 s.reserved = 1; ub_sys_set_option_put(b, &s); CHECK(ub_sys_set_option_get(b, 8, &g) == UB_SYS_R_OPTION);
 s.reserved = 0; s.option = UB_SYS_O_LAST + 1; ub_sys_set_option_put(b, &s); CHECK(ub_sys_set_option_get(b, 8, &g) == UB_SYS_R_OPTION);
 s.option = 0; ub_sys_set_option_put(b, &s); CHECK(ub_sys_set_option_get(b, 8, &g) == UB_SYS_R_OPTION);
 s.option = UB_SYS_O_DVD_REGION; s.value = UB_SYS_DVD_FREE; ub_sys_set_option_put(b, &s); CHECK(ub_sys_set_option_get(b, 8, &g) == 0);
 s.value = UB_SYS_DVD_FREE + 1; ub_sys_set_option_put(b, &s); CHECK(ub_sys_set_option_get(b, 8, &g) == UB_SYS_R_VALUE);
 s.value = -1; ub_sys_set_option_put(b, &s); CHECK(ub_sys_set_option_get(b, 8, &g) == UB_SYS_R_VALUE);
 ub_sys_action_put(b + 1, UB_SYS_A_SSH_START);
 CHECK(!memcmp(b + 1, act_golden, 4) && ub_sys_action_get(b + 1, 4, &a) == 0 && a == UB_SYS_A_SSH_START);
 b[3] = 1; CHECK(ub_sys_action_get(b + 1, 4, &a) == UB_SYS_R_ACTION);
 ub_sys_action_put(b, UB_SYS_A_LAST + 1); CHECK(ub_sys_action_get(b, 4, &a) == UB_SYS_R_ACTION);
 ub_sys_action_put(b, 0); CHECK(ub_sys_action_get(b, 4, &a) == UB_SYS_R_ACTION);
 ub_sys_action_put(b, UB_SYS_A_LOG_SAVE); CHECK(ub_sys_action_get(b, 3, &a) == UB_SYS_R_ACTION);
 ub_sys_done_put(b + 1, 77); CHECK(ub_sys_done_get(b + 1, 4, &chg) == 0 && chg == 77);
 ub_sys_done_put(b, 0); CHECK(ub_sys_done_get(b, 4, &chg) == -1);
 CHECK(ub_sys_done_get(b, 5, &chg) == -1);
}

static const char *const bd[] = {UB_SYS_VALUES_BD_REGION(UB_SYS_VALUE_NAME) 0};
static const char *const dvd[] = {UB_SYS_VALUES_DVD_REGION(UB_SYS_VALUE_NAME) 0};
static void values(void) {
 CHECK(ub_sys_option_values(UB_SYS_O_BD_REGION) == 6 && !strcmp(bd[UB_SYS_BD_AUTO], "auto") && !strcmp(bd[UB_SYS_BD_ABC], "ABC"));
 CHECK(ub_sys_option_values(UB_SYS_O_DVD_REGION) == 11 && !strcmp(dvd[UB_SYS_DVD_R1], "1") && !strcmp(dvd[UB_SYS_DVD_R8], "8") &&
       !strcmp(dvd[UB_SYS_DVD_AUTO], "auto") && !strcmp(dvd[UB_SYS_DVD_FREE], "free"));
 CHECK(ub_sys_option_values(UB_SYS_O_NETFLIX_KEY) == 3 && ub_sys_option_values(UB_SYS_O_INTERNET_KEY) == 2 &&
       ub_sys_option_values(UB_SYS_O_PICKER_VIEW) == 2 && ub_sys_option_values(UB_SYS_O_PICKER_FOLDERS) == 2 &&
       ub_sys_option_values(UB_SYS_O_AUTO_OFF) == 2 && ub_sys_option_values(UB_SYS_O_CPU_OPTIMIZE) == 2);
 CHECK(ub_sys_option_values(0) == 0 && ub_sys_option_values(UB_SYS_O_LAST + 1) == 0);
 CHECK(ub_sys_option_class(UB_SYS_O_INTERNET_KEY) == UB_SYS_C_READONLY && ub_sys_option_class(UB_SYS_O_AUTO_OFF) == UB_SYS_C_EFFECT &&
       ub_sys_option_class(UB_SYS_O_CPU_OPTIMIZE) == UB_SYS_C_EFFECT && ub_sys_option_class(UB_SYS_O_BD_REGION) == UB_SYS_C_RAM &&
       ub_sys_option_class(UB_SYS_O_LAST + 1) == UB_SYS_C_NONE);
}

static void registry(void) {
 CHECK(UB_BUS_FAMILY(UB_SYS_SET_OPTION) == UB_BUS_FAMILY_SYSTEM && UB_BUS_FAMILY(UB_SYS_ACTION) == UB_BUS_FAMILY_SYSTEM &&
       UB_BUS_FAMILY(UB_SYS_TOPIC) == UB_BUS_FAMILY_SYSTEM);
 CHECK(UB_BUS_FAMILY(UB_STYLE_SAVE) == UB_BUS_FAMILY_STYLE && UB_BUS_FAMILY(UB_STYLE_TOPIC) == UB_BUS_FAMILY_STYLE);
 CHECK(UB_SYS_SET_OPTION != UB_SYS_POWER_REPORT && UB_SYS_ACTION != UB_SYS_POWER_REPORT && UB_SYS_SET_OPTION != UB_SYS_ACTION);
 /* every SYSTEM op number once: engage registers ops by number alone, so a duplicate (a diagnostic build's
  * SYS_DIAG_NATIVE_EV on the start-up hint's number) would drop one of them */
 {
  static const unsigned sys_ops[] = {UB_SYS_SET_OPTION, UB_SYS_ACTION, UB_SYS_POWER_REPORT, UB_SYS_BDPLAY_HINT, UB_SYS_DIAG_NATIVE_EV};
  for (unsigned i = 0; i < sizeof sys_ops / sizeof *sys_ops; i++) {
   CHECK(UB_BUS_FAMILY(sys_ops[i]) == UB_BUS_FAMILY_SYSTEM);
   for (unsigned k = 0; k < i; k++) CHECK(sys_ops[i] != sys_ops[k]);
  }
 }
 CHECK(UB_ENGAGE_TOPIC_RECEIPT == 0 && UB_ENGAGE_TOPIC_SYSTEM == 1 && UB_ENGAGE_TOPIC_STORE_STATE == 2 && UB_ENGAGE_TOPIC_STYLE == 3 &&
       UB_ENGAGE_TOPIC_COUNT == 4);
 CHECK(UB_ENGAGE_SUB_SYSTEM == 2u && UB_ENGAGE_SUB_STORE_STATE == 4u && UB_ENGAGE_SUB_STYLE == 8u);
 CHECK(UB_SYS_TOPIC_MAX <= UB_BUS_BODY_MAX && UB_SYS_SET_OPTION_BYTES <= UB_BUS_MUTATE_BODY_MAX && UB_SYS_DONE_BYTES <= UB_BUS_MUTATE_ANSWER_MAX);
 /* the store's reasons: one distinct name each, a fallback beyond */
 for (unsigned i = 0; i <= UB_SYS_REASON_LAST; i++) {
  CHECK(strcmp(ub_store_reason_name(i), "unknown reason") != 0);
  for (unsigned k = 0; k < i; k++) CHECK(strcmp(ub_store_reason_name(i), ub_store_reason_name(k)) != 0);
 }
 CHECK(UB_SYS_REASON_LAST == UB_STORE_W_UNVERIFIABLE && UB_SYS_SAVED_LAST == UB_STORE_APPLIED_ONLY);
 /* SYSTEM carries reasons up to UNVERIFIABLE; the store's vocabulary ends one later with SUPERSEDED, which only
  * a COMMIT's receipt carries: named, and SYSTEM clamps it */
 CHECK(UB_STORE_W_SUPERSEDED == UB_SYS_REASON_LAST + 1 && strcmp(ub_store_reason_name(UB_STORE_W_SUPERSEDED), "unknown reason"));
 CHECK(!strcmp(ub_store_reason_name(UB_STORE_W_SUPERSEDED + 1), "unknown reason"));
}

int main(void) {
 topic(); domains(); bodies(); values(); registry();
 printf("system_wire_check %s\n", fails ? "FAILED" : "passed: golden bytes, malformed and unaligned input, values, registry");
 return fails != 0;
}
