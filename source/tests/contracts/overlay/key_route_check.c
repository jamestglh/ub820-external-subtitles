/* The frozen key routing (hosts/mgr/key_route.h: the overlay contract's routing table
 * and held disposition) and the power report bytes (features/power/power_report.h),
 * with overlay.h and ui_loop.h compiled alongside. Run by tests/run_tests.py: host with
 * ASan, UBSan and the alignment sanitizer (unit key_route_check), and static for ARM
 * under qemu-arm (job overlay_headers). Each case is one row of the routing table or
 * one hold transition (KR*, KH*). */
#include <stdio.h>
#include <string.h>
#include "hosts/mgr/key_route.h"
#include "features/power/power_report.h"
#include "platform/ui/overlay.h"
#include "platform/ui/ui_loop.h"

static int fails;
#define CHECK(id, cond) do { if (!(cond)) { printf("FAIL %s: %s\n", id, #cond); fails++; } } while (0)

static struct ub_key_cl0 cl0(uint32_t state, uint32_t policy, uint32_t now) {
 struct ub_key_cl0 c; memset(&c, 0, sizeof c);
 c.magic = UB_KEY_CL0_MAGIC; c.version = UB_KEY_VERSION; c.writer_pid = 640; c.writer_birth = 2211; c.lease_gen = 19;
 c.state = state; c.button_policy = policy;
 if (state & UB_KEY_MODAL) c.overlay_until_ms = now + 3000u;
 if (state & UB_KEY_PAGE) c.page_until_ms = now + 3000u;
 if (state & UB_KEY_TAIL) c.tail_until_ms = now + 1500u;
 return c;
}
/* Runs keys.c's steps 2-5 with a fake send result; returns the final disposition. */
static uint32_t run(struct ub_kr_hold *h, const struct ub_key_cl0 *c, int rc, uint32_t key, uint32_t press,
                    uint32_t now, int sent_ok, struct ub_kr_plan *out, int *aborted) {
 struct ub_kr_in in = { key, press, 0, now, rc, c };
 struct ub_kr_plan p; uint32_t disp;
 ub_kr_route(&in, h, &p);
 *aborted = (int)p.abort_now;
 if (p.send) { disp = sent_ok ? p.if_sent : p.if_failed; if (!sent_ok && p.abort_if_failed) *aborted = 1; }
 else disp = p.if_sent;
 ub_kr_settle(h, &in, &p, disp);
 if (out) *out = p;
 return disp;
}

int main(void) {
 const uint32_t now = 0xfffff000u;   /* deadlines wrap past 2^32 */
 struct ub_kr_hold h; struct ub_kr_plan p; int ab;
 struct ub_key_cl0 none = cl0(0, 0, now), modal = cl0(UB_KEY_MODAL, UB_KEY_NETFLIX_HELPER, now);
 struct ub_key_cl0 tail = cl0(UB_KEY_TAIL, 0, now), page = cl0(UB_KEY_PAGE, 0, now);
 struct ub_key_cl0 subs = cl0(0, UB_KEY_INTERNET_SUBS | UB_KEY_EXTSUB_ENABLED, now), off = cl0(0, UB_KEY_NETFLIX_OFF, now);

 /* KR0 bypass */
 memset(&h, 0, sizeof h);
 { struct ub_kr_in in = { 0x85, 1, 1, now, 0, &modal }; ub_kr_route(&in, &h, &p); CHECK("KR0", p.row == UB_KR_ROW_BYPASS && p.if_sent == UB_KR_PASS && !p.send); }
 /* KR1 NETFLIX helper: press sent as opener; non-press consumed without send; failed press under a live modal aborts */
 memset(&h, 0, sizeof h);
 CHECK("KR1a", run(&h, &modal, 0, UB_KR_NETFLIX, 1, now, 1, &p, &ab) == UB_KR_CONSUME && p.flags == (UB_KEY_F_PRESS | UB_KEY_F_OPENER) && p.lease_gen == 19 && !ab);
 CHECK("KR1b", run(&h, &modal, 0, UB_KR_NETFLIX, 0, now, 1, &p, &ab) == UB_KR_CONSUME && !p.send);
 memset(&h, 0, sizeof h);
 CHECK("KR1c", run(&h, &modal, 0, UB_KR_NETFLIX, 1, now, 0, &p, &ab) == UB_KR_CONSUME && ab);
 { struct ub_key_cl0 nh = cl0(0, UB_KEY_NETFLIX_HELPER, now); memset(&h, 0, sizeof h);
   CHECK("KR1d", run(&h, &nh, 0, UB_KR_NETFLIX, 1, now, 0, &p, &ab) == UB_KR_CONSUME && !ab); }
 /* KR2 NETFLIX off */
 memset(&h, 0, sizeof h);
 CHECK("KR2", run(&h, &off, 0, UB_KR_NETFLIX, 1, now, 1, &p, &ab) == UB_KR_CONSUME && !p.send);
 /* KR3 INTERNET opener needs both bits */
 memset(&h, 0, sizeof h);
 CHECK("KR3a", run(&h, &subs, 0, UB_KR_INTERNET, 1, now, 1, &p, &ab) == UB_KR_CONSUME && p.row == UB_KR_ROW_INTERNET);
 { struct ub_key_cl0 half = cl0(0, UB_KEY_INTERNET_SUBS, now); memset(&h, 0, sizeof h);
   CHECK("KR3b", run(&h, &half, 0, UB_KR_INTERNET, 1, now, 1, &p, &ab) == UB_KR_PASS && p.row == UB_KR_ROW_STOCK); }
 /* KR4 modal: nav consumed (sent), failed nav consumed + abort, system passes + abort, transport passes */
 memset(&h, 0, sizeof h);
 CHECK("KR4a", run(&h, &modal, 0, 0x85, 1, now, 1, &p, &ab) == UB_KR_CONSUME && p.flags == UB_KEY_F_PRESS && !ab);
 memset(&h, 0, sizeof h);
 CHECK("KR4b", run(&h, &modal, 0, 0x85, 1, now, 0, &p, &ab) == UB_KR_CONSUME && ab);
 memset(&h, 0, sizeof h);
 CHECK("KR4c", run(&h, &modal, 0, 0x3d, 1, now, 1, &p, &ab) == UB_KR_PASS && ab && p.target_pid == 640);
 memset(&h, 0, sizeof h);
 CHECK("KR4d", run(&h, &modal, 0, 0x06, 1, now, 1, &p, &ab) == UB_KR_PASS && !ab && !p.send);
 memset(&h, 0, sizeof h);
 CHECK("KR4e", run(&h, &modal, 0, 0x85, 0, now, 1, &p, &ab) == UB_KR_CONSUME && !p.send);   /* non-press, no hold */
 /* KR5 tail: RED press sent, failed press passes; other keys pass */
 memset(&h, 0, sizeof h);
 CHECK("KR5a", run(&h, &tail, 0, UB_KR_RED, 1, now, 1, &p, &ab) == UB_KR_CONSUME && p.flags == (UB_KEY_F_PRESS | UB_KEY_F_TAIL));
 memset(&h, 0, sizeof h);
 CHECK("KR5b", run(&h, &tail, 0, UB_KR_RED, 1, now, 0, &p, &ab) == UB_KR_PASS && !ab);
 memset(&h, 0, sizeof h);
 CHECK("KR5c", run(&h, &tail, 0, 0x142, 1, now, 1, &p, &ab) == UB_KR_PASS && p.row == UB_KR_ROW_STOCK);
 /* KR6 page: colour press sent; failed passes; non-colour passes */
 memset(&h, 0, sizeof h);
 CHECK("KR6a", run(&h, &page, 0, 0x143, 1, now, 1, &p, &ab) == UB_KR_CONSUME && p.flags == (UB_KEY_F_PRESS | UB_KEY_F_PAGE));
 memset(&h, 0, sizeof h);
 CHECK("KR6b", run(&h, &page, 0, 0x143, 1, now, 0, &p, &ab) == UB_KR_PASS);
 memset(&h, 0, sizeof h);
 CHECK("KR6c", run(&h, &page, 0, 0x85, 1, now, 1, &p, &ab) == UB_KR_PASS);
 /* KR7 stock; no stable lease (odd / moving / other build) = stock */
 memset(&h, 0, sizeof h);
 CHECK("KR7a", run(&h, &none, 0, 0x85, 1, now, 1, &p, &ab) == UB_KR_PASS && p.row == UB_KR_ROW_STOCK);
 memset(&h, 0, sizeof h);
 CHECK("KR7b", run(&h, &modal, -1, 0x85, 1, now, 1, &p, &ab) == UB_KR_PASS && !p.send);
 memset(&h, 0, sizeof h);
 CHECK("KR7c", run(&h, &modal, -2, UB_KR_NETFLIX, 1, now, 1, &p, &ab) == UB_KR_PASS);
 { struct ub_key_cl0 far = modal; far.overlay_until_ms = now + 3001u; memset(&h, 0, sizeof h);
   CHECK("KR7d", run(&h, &far, 0, 0x85, 1, now, 1, &p, &ab) == UB_KR_PASS); }
 { struct ub_key_cl0 past = modal; past.overlay_until_ms = now - 1u; memset(&h, 0, sizeof h);
   CHECK("KR7e", run(&h, &past, 0, 0x85, 1, now, 1, &p, &ab) == UB_KR_PASS); }

 /* KH1 press consumed by a modal, the modal closes, repeat and release still consumed */
 memset(&h, 0, sizeof h);
 run(&h, &modal, 0, 0x85, 1, now, 1, &p, &ab);
 CHECK("KH1a", run(&h, &none, 0, 0x85, 0, now + 50, 1, &p, &ab) == UB_KR_CONSUME && !p.send);
 CHECK("KH1b", run(&h, &none, 0, 0x85, 0, now + 90, 1, &p, &ab) == UB_KR_CONSUME);
 /* KH2 press passed to stock, a modal opens, its release still goes to stock */
 memset(&h, 0, sizeof h);
 run(&h, &none, 0, 0x82, 1, now, 1, &p, &ab);
 CHECK("KH2", run(&h, &modal, 0, 0x82, 0, now + 50, 1, &p, &ab) == UB_KR_PASS && !p.send);
 /* KH3 RED at 1495 ms of the tail, release after the tail: a probe to the same target, consumed while delivered */
 { struct ub_key_cl0 t = tail; t.tail_until_ms = now + 5u; memset(&h, 0, sizeof h);
   run(&h, &t, 0, UB_KR_RED, 1, now, 1, &p, &ab);
   CHECK("KH3", run(&h, &none, 0, UB_KR_RED, 0, now + 25, 1, &p, &ab) == UB_KR_CONSUME && p.send && p.flags == UB_KEY_F_TAIL &&
         p.lease_gen == 19 && p.target_pid == 640 && p.target_birth == 2211); }
 /* KH4 the same, the receiver is gone: the release passes */
 memset(&h, 0, sizeof h);
 run(&h, &tail, 0, UB_KR_RED, 1, now, 1, &p, &ab);
 CHECK("KH4", run(&h, &none, 0, UB_KR_RED, 0, now + 25, 0, &p, &ab) == UB_KR_PASS);
 /* KH4b the press's receiver was replaced (CL0 now written by another incarnation): no probe, the release passes */
 { struct ub_key_cl0 other = none; other.writer_pid = 655; other.writer_birth = 3000; memset(&h, 0, sizeof h);
   run(&h, &tail, 0, UB_KR_RED, 1, now, 1, &p, &ab);
   CHECK("KH4b", run(&h, &other, 0, UB_KR_RED, 0, now + 25, 1, &p, &ab) == UB_KR_PASS && !p.send); }
 /* KH4c no stable lease when the release comes (publication in progress, other build): no probe, passes */
 memset(&h, 0, sizeof h);
 run(&h, &tail, 0, UB_KR_RED, 1, now, 1, &p, &ab);
 CHECK("KH4c", run(&h, &tail, -1, UB_KR_RED, 0, now + 25, 1, &p, &ab) == UB_KR_PASS && !p.send);
 /* KH8 bypass has priority over the hold: a consumed press's release passes when ctx+0x64 == 2 */
 memset(&h, 0, sizeof h);
 run(&h, &modal, 0, 0x85, 1, now, 1, &p, &ab);
 { struct ub_kr_in in = { 0x85, 0, 1, now + 20, 0, &none }; ub_kr_route(&in, &h, &p); CHECK("KH8", p.row == UB_KR_ROW_BYPASS && p.if_sent == UB_KR_PASS); }
 /* KR5d a RED press while the T6 publication is in progress (three odd reads): no lease, the RED passes */
 memset(&h, 0, sizeof h);
 CHECK("KR5d", run(&h, &tail, -1, UB_KR_RED, 1, now, 1, &p, &ab) == UB_KR_PASS && !p.send);
 /* KH5 page colour press consumed, the focus leaves the page, release probed */
 memset(&h, 0, sizeof h);
 run(&h, &page, 0, 0x140, 1, now, 1, &p, &ab);
 CHECK("KH5", run(&h, &none, 0, 0x140, 0, now + 25, 1, &p, &ab) == UB_KR_CONSUME && p.flags == UB_KEY_F_PAGE);
 /* KH6 a new press resets the hold: the old key's late non-press routes by the current state */
 memset(&h, 0, sizeof h);
 run(&h, &modal, 0, 0x85, 1, now, 1, &p, &ab);
 run(&h, &none, 0, 0x86, 1, now + 10, 1, &p, &ab);
 CHECK("KH6", run(&h, &none, 0, 0x85, 0, now + 20, 1, &p, &ab) == UB_KR_PASS && h.key == 0x86);
 /* KH7 a press whose delivery failed holds PASS: its release passes too */
 memset(&h, 0, sizeof h);
 run(&h, &tail, 0, UB_KR_RED, 1, now, 0, &p, &ab);
 CHECK("KH7", run(&h, &tail, 0, UB_KR_RED, 0, now + 20, 1, &p, &ab) == UB_KR_PASS && !p.send);

 /* PR1 power report golden bytes and strict decode */
 { struct ub_power_report r, d; uint8_t b[UB_POWER_REPORT_BYTES]; unsigned i;
   static const uint8_t want[UB_POWER_REPORT_BYTES] = {
    0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15, 7,0,0,0, 1,0,0,0, 5,0,0,0, 1,0,0,0, 0,0,0,0, 1,0,0,0, 0xff,0xff,0xff,0xff, 1,0,0,0 };
   memset(&r, 0, sizeof r); for (i = 0; i < 16; i++) r.token[i] = (uint8_t)i;
   r.seq = 7; r.choice = 1; r.result = 5; r.eep_seen = 1; r.eep_rc = 0; r.fpc_seen = 1; r.fpc_rc = -1; r.cached = 1;
   ub_power_report_encode(b, &r);
   CHECK("PR1a", !memcmp(b, want, sizeof want));
   CHECK("PR1b", !ub_power_report_decode(&d, want, sizeof want) && !memcmp(&d, &r, sizeof r));
   CHECK("PR1c", ub_power_report_decode(&d, want, 47) == -1);
   { uint8_t bad[UB_POWER_REPORT_BYTES]; memcpy(bad, want, sizeof bad); bad[20] = 2; CHECK("PR1d", ub_power_report_decode(&d, bad, sizeof bad) == -1); }
   { uint8_t bad[UB_POWER_REPORT_BYTES]; memcpy(bad, want, sizeof bad); bad[16] = 0; CHECK("PR1e", ub_power_report_decode(&d, bad, sizeof bad) == -1); }
   { uint8_t bad[UB_POWER_REPORT_BYTES]; memcpy(bad, want, sizeof bad); bad[24] = 8; CHECK("PR1f", ub_power_report_decode(&d, bad, sizeof bad) == -1); }
   { uint8_t buf[UB_POWER_REPORT_BYTES + 1]; memcpy(buf + 1, want, sizeof want);   /* odd address */
     CHECK("PR1g", !ub_power_report_decode(&d, buf + 1, UB_POWER_REPORT_BYTES) && !memcmp(&d, &r, sizeof r)); } }
 /* OV0 local states map to exactly one CL0 bit (TAIL is not MODAL|PAGE) */
 CHECK("OV0", ub_ov_cl0_state(UB_OV_S_NONE) == 0 && ub_ov_cl0_state(UB_OV_S_PAGE) == UB_KEY_PAGE &&
       ub_ov_cl0_state(UB_OV_S_MODAL) == UB_KEY_MODAL && ub_ov_cl0_state(UB_OV_S_TAIL) == UB_KEY_TAIL);

 _Static_assert(UB_OV_LEASE_MS == UB_KEY_AHEAD_MAX_MS, "lease ahead bound");
 _Static_assert(UB_OV_TAIL_MS < UB_KEY_AHEAD_MAX_MS && UB_OV_RENEW_MS < UB_OV_LEASE_MS, "deadlines");
 _Static_assert(UB_OV_KINDS == 7 && UB_OV_KIND_ENC_ROW == 6, "kinds are frozen");
 _Static_assert(sizeof(struct ub_ui_loop) == UB_UI_LOOP_STORAGE && UB_UI_LOOP_STORAGE == 1024u, "loop storage");
 if (fails) printf("key_route_check FAILED: %d cases\n", fails);
 else printf("key_route_check passed (routing rows, held disposition, power report codec)\n");
 return fails != 0;
}
