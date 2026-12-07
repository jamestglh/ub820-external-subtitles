/* The menu tests' engage: a SYSTEM topic body built with the wire's own encoder (ub_sys_topic_put)
 * and handed to the payload's model (hl.model) as helper_link would on a topic event, the link up.
 * A test names the flags, the log mode and each option's value (-1: not offered), and may settle an
 * option's change (saved, reason) to model what engage publishes after the store's settlement.
 * Include after menu_payload.h. */
#ifndef UB_TEST_SYS_FEED_H
#define UB_TEST_SYS_FEED_H
#include "platform/supervisor/system_wire.h"

static struct ub_sys_snapshot feed_snap;
static uint32_t feed_epoch = 1;
/* The snapshot's starting point: every option of this build offered with value v[id] (-1 not
 * offered), no settlements yet. */
static void sys_feed_init(uint32_t flags, uint8_t log_mode, const int32_t v[UB_SYS_O_LAST + 1]) {
 memset(&feed_snap, 0, sizeof feed_snap);
 feed_snap.hdr.epoch = feed_epoch; feed_snap.hdr.flags = flags; feed_snap.hdr.log_mode = log_mode;
 for (unsigned id = 1; id <= UB_SYS_O_LAST; id++) {
  struct ub_sys_option_rec *r = &feed_snap.opt[id - 1];
  r->id = (uint16_t)id; r->avail = v[id] >= 0; r->effect = UB_SYS_E_OK; r->value = v[id] >= 0 ? v[id] : -1;
  r->requested = -1; r->saved = UB_SYS_SAVED_NONE;
 }
 for (unsigned id = 1; id <= UB_SYS_A_LAST; id++) {
  struct ub_sys_action_rec *a = &feed_snap.act[id - 1];
  a->id = (uint16_t)id; a->saved = UB_SYS_SAVED_NONE;
 }
 feed_snap.facts.cpu_effective = 0xffu;
}
static struct ub_sys_option_rec *sys_feed_opt(uint16_t id) { return &feed_snap.opt[id - 1]; }
/* Publish the snapshot to the model (the link started and up first). */
static void sys_feed_send(void) {
 static uint8_t body[UB_SYS_TOPIC_MAX];
 struct ub_sys_snapshot s = feed_snap;
 uint32_t n = ub_sys_topic_put(body, sizeof body, &s, UB_SYS_O_LAST, UB_SYS_A_LAST);
 if (!n) { printf("sys_feed: the snapshot does not encode\n"); exit(2); }
 /* the payload's link as ensure_timer starts it (engage itself is not reached: the client stays
  * connecting, its mutations queued) */
 if (!hl.started) ensure_timer();
 if (!hl.started) {
  printf("sys_feed: the link does not start\n"); exit(2);
 }
 if (!hl.model.link_up) helper_model_link(&hl.model, 1);
 if (helper_model_system(&hl.model, body, n)) { printf("sys_feed: the model refused the snapshot\n"); exit(2); }
}
/* The link's client opened again (the bus client's own close and open: no event, the object wiped):
 * the mutations an unreachable engage never took (at most UB_BUS_CLIENT_QUEUE) are gone, as after a
 * restart of the payload's link; the loop source stays the one helper_link_start attached. A case
 * that queues many choices calls it, so the cases after it start with room. */
static uint64_t feed_now(void *ctx) { (void)ctx; return ub_bus_mono_ms(); }
static void sys_feed_fresh_queue(void) {
 struct ub_bus_client_cfg cfg;
 memset(&cfg, 0, sizeof cfg);
 cfg.service = UB_BUS_SVC_ENGAGE; cfg.role = UB_BUS_ROLE_DISPSRV; cfg.server_role = UB_BUS_ROLE_ENGAGE;
 cfg.topics = UB_ENGAGE_SUB_SYSTEM | UB_ENGAGE_SUB_STORE_STATE | UB_ENGAGE_SUB_STYLE; cfg.now = feed_now;
 ub_bus_client_close(&hl.client);
 if (ub_bus_client_open(&hl.client, &cfg)) { printf("sys_feed: the client does not open again\n"); exit(2); }
 ub_ui_bus_sync(&hl.bus);
}
/* One choice of mine admitted (DONE with chg), then engage's snapshot of it: applied, and settled
 * as saved/reason (UB_SYS_SAVED_NONE: not yet). */
static void sys_feed_settle(uint16_t id, int32_t value, uint32_t chg, uint8_t saved, uint8_t reason) {
 struct ub_sys_option_rec *r = sys_feed_opt(id);
 if (hl.model.opt[id].ticket) helper_model_answer(&hl.model, hl.model.opt[id].ticket, HM_A_DONE, chg);
 r->value = value; r->requested = value; r->chg = chg; r->effect_chg = chg;
 if (saved != UB_SYS_SAVED_NONE) { r->saved_chg = chg; r->saved = saved; r->reason = reason; r->media_gen = saved == UB_STORE_SAVED ? 1 : 0; }
 sys_feed_send();
}
#endif
