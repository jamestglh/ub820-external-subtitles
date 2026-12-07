/* Every frozen header of the overlay contract in one freestanding PIC object, as a payload
 * builds it (tests/run_tests.py, job overlay_headers): the routing and the report codec
 * import nothing and need no division helper. Never linked into anything. */
#include "hosts/mgr/key_route.h"
#include "features/power/power_report.h"
#include "platform/ui/overlay.h"
#include "platform/ui/ui_loop.h"
#include "lib/subtext/include/ub_subtext_schema.h"

uint32_t ub_check_route(const struct ub_key_cl0 *c, struct ub_kr_hold *h, uint32_t key, uint32_t press, uint32_t now);
uint32_t ub_check_route(const struct ub_key_cl0 *c, struct ub_kr_hold *h, uint32_t key, uint32_t press, uint32_t now) {
 struct ub_kr_in in = { key, press, 0, now, 0, c };
 struct ub_kr_plan p;
 ub_kr_route(&in, h, &p);
 ub_kr_settle(h, &in, &p, p.if_sent);
 return p.row | p.send << 8 | p.flags << 16;
}
int ub_check_report(uint8_t *b, struct ub_power_report *r);
int ub_check_report(uint8_t *b, struct ub_power_report *r) {
 ub_power_report_encode(b, r);
 return ub_power_report_decode(r, b, UB_POWER_REPORT_BYTES);
}
