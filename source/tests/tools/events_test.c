/* tools/events/events.c, the power lane's producer (UB_EVENTS_TEST: the packet, the clock and the EV
 * send are this file's). It posts a well-formed, unexpired packet for any named target process and
 * refuses the rest before the EV queue: target_pid 0, a malformed packet,
 * an expired one; and only for the one packet path. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#define UB_EVENTS_TEST 1
#include "tools/events/events.c"

static struct ub_power_packet next; static int read_fails, sent;
static uint32_t clock_now = 500;
int ub_events_test_read(struct ub_power_packet *p) { if (read_fails) return -1; *p = next; return 0; }
int ub_events_test_now(uint32_t *now) { *now = clock_now; return 0; }
int ub_events_test_send(const struct ub_power_packet *p) { (void)p; sent++; return 0; }

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL events_test:%d: %s\n", __LINE__, #c); } } while (0)
static int run(void) { char *argv[] = {"events", UB_POWER_PACKET, 0}; return events_main(2, argv); }

int main(void) {
 memset(&next, 0, sizeof next);
 next.magic = UB_POWER_MAGIC; next.version = UB_POWER_VERSION; next.seq = 1; next.auto_off = 1; next.expires = 510; next.target_pid = 1234;
 CHECK(run() == 0 && sent == 1);                                   /* any nonzero target */
 next.target_pid = 0x7fffffffu; CHECK(run() == 0 && sent == 2);
 next.target_pid = 0; CHECK(run() == 4 && sent == 2);               /* no target: refused */
 next.target_pid = 9; next.auto_off = 2; CHECK(run() == 4);
 next.auto_off = 0; next.seq = 0; CHECK(run() == 4);
 next.seq = 2; next.magic ^= 1; CHECK(run() == 4);
 next.magic ^= 1; next.expires = 500; CHECK(run() == 6);            /* expired at its second */
 next.expires = 0; CHECK(run() == 6);
 next.expires = 600; read_fails = 1; CHECK(run() == 3); read_fails = 0;
 { char *argv[] = {"events", "/tmp/other", 0}; CHECK(events_main(2, argv) == 2); }
 CHECK(run() == 0 && sent == 3);
 if (failures) { printf("events_test FAILED: %d\n", failures); return 1; }
 printf("events_test passed (any named target posted; no target, malformed, expired, unreadable and other paths refused)\n");
 return 0;
}
