/* apl_mgr's key routing table, as one pure
 * function: the payload (hosts/mgr/keys.c), the host tests and any model
 * of apl_mgr run the same code, so no model can drift from the player.
 *
 * Stock 1.82 (0x2e4f0) and 1.85 (0x2e568) key filter: ctx+0xe4 is
 * the translated key, ctx+0x64 == 2 means "let every key pass", and ctx+0xe0
 * is the only event class it sees: 1 a press, anything else not a press
 * (remote: message type 2 -> 1, otherwise 2; HDMI-CEC: press 1, release 2;
 * network keys copy it from the message). Repeat and release cannot be told
 * apart there, so a held disposition lasts until the next press.
 *
 * keys.c, per key, on apl_mgr's main EV thread:
 *   1. read CL0 (ub_key_cl0_read; any result other than 0 = no lease);
 *   2. ub_kr_route() -> plan;
 *   3. if plan.abort_now: publish the CL1 abort, then send a SYSTEM_ABORT wake-up;
 *   4. if plan.send: ub_key_send(event{flags, key, plan identity});
 *      disp = sent ? plan.if_sent : plan.if_failed;
 *      if not sent and plan.abort_if_failed: CL1 abort + wake-up;
 *      else disp = plan.if_sent;
 *   5. ub_kr_settle(hold, in, plan, disp); return disp == CONSUME ? 1 : stock.
 * Header-only, no division, no state of its own: the hold is the caller's.
 *
 * Scope of the hold: one record for the whole filtered stream (remote, network
 * and HDMI-CEC presses replace each other's hold); the bypass state
 * (ctx+0x64 == 2) has priority over it; stock HDMI-CEC releases do not pass
 * through the filter at all. A CL0 read that fails its three tries (a
 * publication in progress) means no lease: rows 1-6 cannot match for that key.
 */
#ifndef UB_KEY_ROUTE_H
#define UB_KEY_ROUTE_H
#include <stdint.h>
#include "platform/bus/keys.h"

#define UB_KR_NETFLIX  0x168u
#define UB_KR_INTERNET 0x159u
#define UB_KR_RED      0x141u
static inline int ub_kr_colour(uint32_t k) { return k >= 0x140u && k <= 0x143u; }
/* Tray OPEN/CLOSE (the stock filter's trayLock set) and POWER (remote and front
 * panel 0x3d, HDMI-CEC 0x3e/0x3f, EasyFRMC 0x16b): never held back. */
static inline int ub_kr_system(uint32_t k) {
 return k == 0x01u || k == 0x6fu || k == 0x80018u || k == 0x80019u ||
        k == 0x3du || k == 0x3eu || k == 0x3fu || k == 0x16bu;
}
/* STOP, REW, FF, PAUSE, PLAY, SKIP back/forward: reach the film under a modal. */
static inline int ub_kr_transport(uint32_t k) {
 return k == 0x00u || k == 0x04u || k == 0x05u || k == 0x06u || k == 0x0au || k == 0x49u || k == 0x4au;
}

enum ub_kr_row {
 UB_KR_ROW_BYPASS  = 0,   /* no ctx, or ctx+0x64 == 2: the stock filter decides */
 UB_KR_ROW_NETFLIX = 1,   /* NETFLIX, policy NETFLIX_HELPER: opener */
 UB_KR_ROW_NFX_OFF = 2,   /* NETFLIX, policy NETFLIX_OFF: does nothing */
 UB_KR_ROW_INTERNET= 3,   /* INTERNET, policy INTERNET_SUBS and EXTSUB_ENABLED: opener */
 UB_KR_ROW_MODAL   = 4,   /* a live modal lease */
 UB_KR_ROW_TAIL    = 5,   /* RED in a live tail */
 UB_KR_ROW_PAGE    = 6,   /* colour key on a live focused page */
 UB_KR_ROW_STOCK   = 7    /* anything else, and no stable lease */
};
enum ub_kr_disp { UB_KR_PASS = 0, UB_KR_CONSUME = 1 };

/* One routed key. cl0 is used only when cl0_rc == 0. */
struct ub_kr_in {
 uint32_t key, press, bypass, now_ms;
 int32_t cl0_rc;
 const struct ub_key_cl0 *cl0;
};
/* The disposition of the last press, held through its repeats and release and
 * replaced by the next press (any key). Owned by keys.c's context. */
struct ub_kr_hold { uint32_t valid, key, row, disp, flags, lease_gen, target_pid, target_birth; };
/* What keys.c does with this key. send: a 24-byte ub_key_event with flags and
 * this identity (copied from the stable CL0, or from the hold for a probe). A
 * non-press event is sent only as a probe (flags without UB_KEY_F_PRESS): the
 * receiver drains it and never acts on it; its delivery proves that a receiver
 * still exists. */
struct ub_kr_plan {
 uint32_t row, send, flags, if_sent, if_failed, abort_if_failed, abort_now;
 uint32_t lease_gen, target_pid, target_birth;
};

static inline void ub_kr_plan_init(struct ub_kr_plan *p, uint32_t row, uint32_t disp) {
 p->row = row; p->send = 0; p->flags = 0; p->if_sent = disp; p->if_failed = disp;
 p->abort_if_failed = 0; p->abort_now = 0; p->lease_gen = 0; p->target_pid = 0; p->target_birth = 0;
}
static inline void ub_kr_from_cl0(struct ub_kr_plan *p, const struct ub_key_cl0 *c) {
 p->lease_gen = c->lease_gen; p->target_pid = c->writer_pid; p->target_birth = c->writer_birth;
}

static inline void ub_kr_route(const struct ub_kr_in *in, const struct ub_kr_hold *hold, struct ub_kr_plan *p) {
 const struct ub_key_cl0 *c = in->cl0_rc == 0 ? in->cl0 : 0;
 uint32_t k = in->key, pol = c ? c->button_policy : 0u;
 int modal = c && (c->state & UB_KEY_MODAL) && ub_key_live(c->overlay_until_ms, in->now_ms);
 int tail = c && (c->state & UB_KEY_TAIL) && ub_key_live(c->tail_until_ms, in->now_ms);
 int page = c && (c->state & UB_KEY_PAGE) && ub_key_live(c->page_until_ms, in->now_ms);
 if (in->bypass) { ub_kr_plan_init(p, UB_KR_ROW_BYPASS, UB_KR_PASS); return; }
 /* Repeat / release of the held key: its press's disposition. */
 if (!in->press && hold->valid && hold->key == k) {
  ub_kr_plan_init(p, hold->row, hold->disp);
  if (hold->disp == UB_KR_CONSUME && (hold->row == UB_KR_ROW_TAIL || hold->row == UB_KR_ROW_PAGE)) {
   /* swallowed only while the press's receiver lives: the current stable CL0 must
    * still be written by that incarnation (another writer, or no stable lease,
    * means it is gone), and the probe must be queued at the socket. */
   if (!c || c->writer_pid != hold->target_pid || c->writer_birth != hold->target_birth) { p->if_sent = UB_KR_PASS; return; }
   p->send = 1; p->flags = hold->flags & ~UB_KEY_F_PRESS; p->if_failed = UB_KR_PASS;
   p->lease_gen = hold->lease_gen; p->target_pid = hold->target_pid; p->target_birth = hold->target_birth;
  }
  return;
 }
 if (k == UB_KR_NETFLIX && (pol & UB_KEY_NETFLIX_HELPER)) {
  ub_kr_plan_init(p, UB_KR_ROW_NETFLIX, UB_KR_CONSUME);
  if (in->press) { p->send = 1; p->flags = UB_KEY_F_PRESS | UB_KEY_F_OPENER; p->abort_if_failed = (uint32_t)modal; ub_kr_from_cl0(p, c); }
  return;
 }
 if (k == UB_KR_NETFLIX && (pol & UB_KEY_NETFLIX_OFF)) { ub_kr_plan_init(p, UB_KR_ROW_NFX_OFF, UB_KR_CONSUME); return; }
 if (k == UB_KR_INTERNET && (pol & UB_KEY_INTERNET_SUBS) && (pol & UB_KEY_EXTSUB_ENABLED)) {
  ub_kr_plan_init(p, UB_KR_ROW_INTERNET, UB_KR_CONSUME);
  if (in->press) { p->send = 1; p->flags = UB_KEY_F_PRESS | UB_KEY_F_OPENER; p->abort_if_failed = (uint32_t)modal; ub_kr_from_cl0(p, c); }
  return;
 }
 if (modal) {
  if (ub_kr_system(k)) { ub_kr_plan_init(p, UB_KR_ROW_MODAL, UB_KR_PASS); if (in->press) { p->abort_now = 1; ub_kr_from_cl0(p, c); } return; }
  if (ub_kr_transport(k)) { ub_kr_plan_init(p, UB_KR_ROW_MODAL, UB_KR_PASS); return; }
  /* never passed to the stock UI hidden under the modal, delivered or not */
  ub_kr_plan_init(p, UB_KR_ROW_MODAL, UB_KR_CONSUME);
  if (in->press) { p->send = 1; p->flags = UB_KEY_F_PRESS; p->abort_if_failed = 1; ub_kr_from_cl0(p, c); }
  return;
 }
 if (k == UB_KR_RED && tail) {
  ub_kr_plan_init(p, UB_KR_ROW_TAIL, UB_KR_CONSUME);
  p->send = 1; p->flags = (in->press ? UB_KEY_F_PRESS : 0u) | UB_KEY_F_TAIL; p->if_failed = UB_KR_PASS; ub_kr_from_cl0(p, c);
  return;
 }
 if (ub_kr_colour(k) && page) {
  ub_kr_plan_init(p, UB_KR_ROW_PAGE, UB_KR_CONSUME);
  p->send = 1; p->flags = (in->press ? UB_KEY_F_PRESS : 0u) | UB_KEY_F_PAGE; p->if_failed = UB_KR_PASS; ub_kr_from_cl0(p, c);
  return;
 }
 ub_kr_plan_init(p, UB_KR_ROW_STOCK, UB_KR_PASS);
}

/* After keys.c acted: a press records its final disposition (its row, flags and
 * identity, for the probes of its repeats and release); other events change nothing. */
static inline void ub_kr_settle(struct ub_kr_hold *hold, const struct ub_kr_in *in, const struct ub_kr_plan *p, uint32_t disp) {
 if (!in->press) return;
 hold->valid = 1; hold->key = in->key; hold->row = p->row; hold->disp = disp; hold->flags = p->flags;
 hold->lease_gen = p->lease_gen; hold->target_pid = p->target_pid; hold->target_birth = p->target_birth;
}
#endif
