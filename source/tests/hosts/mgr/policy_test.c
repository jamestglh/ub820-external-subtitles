/* hosts/mgr/policy.c, the power policy in apl_mgr (with Helper), on the host with its test hooks
 * (UB_POWER_POLICY_TEST): the token, the clock, the thread and process ids, the caller and the
 * report sender are this file's. Each REPORT body is decoded with power_report.h's decoder.
 *   N  a control outside the private namespace goes to the stock dispatcher; inside it never does
 *   V  a malformed packet, another engage run's token or target_pid 0: dropped, no report, no effect
 *   C  a packet for another process (target_pid), a wrong message slot or
 *      queue word: a CONTEXT report and no effect, also for a packet whose result is cached
 *   A  a valid packet: one apply on this thread, its result reported (cached 0) with the observations
 *   Q  (Q5, E7) the same packet again, also after its expiry: the cached result re-sent
 *      (cached 1), no second apply; an older seq, or the same seq with the other choice: nothing
 *   E  a new packet past its expiry: EXPIRED, no apply; then a fresh one applies
 *   F  a native Off the hooks do not confirm: FPC_ERROR, the software policy restored
 *   T  a new engage run (another token) forgets the cache
 *   K  no clock: a CONTEXT report and a cached re-send still go out, a new apply does not run */
#define UB_POWER_POLICY_TEST 1
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "hosts/mgr/policy.c"
#include "tests/platform/log/log_demux.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL policy_test:%d: %s\n", __LINE__, #c); } } while (0)

static unsigned char run_token[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
static int clock_fails;
static uint32_t clock_now = 1000, my_pid = 4321, my_tid = 4322, configures, stock_dispatches;
static uintptr_t the_caller;
static struct { unsigned n; struct ub_power_report last; } sent;
static int fpc_enable_seen;   /* F: the native configure reports an enabled timer for an Off */

int ub_power_test_token(unsigned char t[16]) { memcpy(t, run_token, 16); return 0; }
int ub_power_test_now(uint32_t *now) { if (clock_fails) return -1; *now = clock_now; return 0; }
uint32_t ub_power_test_tid(void) { return my_tid; }
uint32_t ub_power_test_pid(void) { return my_pid; }
uintptr_t ub_power_test_caller(void) { return the_caller; }
int ub_power_test_send(const uint8_t body[UB_POWER_REPORT_BYTES]) {
 struct ub_power_report r;
 CHECK(ub_power_report_decode(&r, body, UB_POWER_REPORT_BYTES) == 0);
 sent.n++; sent.last = r;
 return 0;
}
static int stock_dispatch(void *ctx) { (void)ctx; stock_dispatches++; return 7; }
static int eep_read(void *out, unsigned length, unsigned key) { (void)length; (void)key; *(unsigned char *)out = 1; return 0; }
static int fpc_auto(unsigned enabled, unsigned code) { (void)enabled; (void)code; return 0; }
static void configure(void *ctx) {
 unsigned char v; (void)ctx; configures++;
 ub_hook_power_eep_read(&v, 1, EEP_AUTO_OFF);
 ub_hook_power_fpc_auto(fpc_enable_seen ? 1u : 0u, 0);
}

static uint8_t ctx[0x6000] __attribute__((aligned(8)));
static uint32_t *word(unsigned off) { return (uint32_t *)(void *)(ctx + off); }
/* the EV message in its native slot, the slot's pointer and the queue word as the classifier sees them */
static void deliver(const struct ub_power_packet *p, uint32_t sender, unsigned slot) {
 uint8_t *m = ctx + slot;
 uint32_t h[4] = {UB_POWER_QUEUE, sender, sizeof *p, 0};
 memcpy(m, h, sizeof h); memcpy(m + 16, p, sizeof *p);
 memcpy(ctx + CTX_ACTIVE_MESSAGE, &m, sizeof m);
 *word(CTX_QUEUE) = UB_POWER_QUEUE;
 *word(CTX_ARMED) = 0;
}
static int dispatch(const struct ub_power_packet *p) { deliver(p, UB_POWER_SENDER, CTX_MESSAGE); return ub_hook_power_dispatch(ctx); }
static struct ub_power_packet packet(uint32_t seq, uint32_t choice, uint32_t expires, uint32_t target) {
 struct ub_power_packet p;
 memset(&p, 0, sizeof p);
 p.magic = UB_POWER_MAGIC; p.version = UB_POWER_VERSION; memcpy(p.token, run_token, 16);
 p.seq = seq; p.auto_off = choice; p.expires = expires; p.target_pid = target;
 return p;
}
static int last_is(uint32_t seq, uint32_t choice, int32_t result, uint32_t cached) {
 return sent.last.seq == seq && sent.last.choice == choice && sent.last.result == result && sent.last.cached == cached &&
        !memcmp(sent.last.token, run_token, 16);
}

int main(void) {
 struct ub_power_packet p;
 the_caller = 0x210ef; ub_power_owner_return = 0x210ee;
 ub_original_power_dispatch = stock_dispatch; ub_original_power_eep_read = eep_read; ub_original_power_fpc_auto = fpc_auto;
 ub_native_power_configure = configure;
 unlink(UB_LOG_FILE);

 /* N */
 p = packet(1, 0, clock_now + 10, my_pid);
 deliver(&p, 0x1234u, CTX_MESSAGE);
 CHECK(ub_hook_power_dispatch(ctx) == 7 && stock_dispatches == 1 && !sent.n);
 CHECK(dispatch(&p) == 0 && stock_dispatches == 1);       /* ours: consumed (and applied, below) */
 CHECK(configures == 1 && sent.n == 1 && last_is(1, 0, UB_POWER_OK, 0) && sent.last.fpc_seen == 1 && sent.last.eep_seen == 1);
 CHECK(desired_off == 1u);
 /* V */
 { struct ub_power_packet bad = packet(2, 1, clock_now + 10, my_pid); bad.magic ^= 1; CHECK(dispatch(&bad) == 0); }
 { struct ub_power_packet bad = packet(2, 1, clock_now + 10, 0); CHECK(dispatch(&bad) == 0); }
 { struct ub_power_packet bad = packet(2, 2, clock_now + 10, my_pid); CHECK(dispatch(&bad) == 0); }
 { struct ub_power_packet bad = packet(0, 1, clock_now + 10, my_pid); CHECK(dispatch(&bad) == 0); }
 { struct ub_power_packet bad = packet(2, 1, clock_now + 10, my_pid); bad.token[3] ^= 1; CHECK(dispatch(&bad) == 0); }
 CHECK(sent.n == 1 && configures == 1 && stock_dispatches == 1);
 /* C: another process's packet, also the very packet already cached */
 p = packet(2, 1, clock_now + 10, my_pid + 1);
 CHECK(dispatch(&p) == 0 && sent.n == 2 && last_is(2, 1, UB_POWER_CONTEXT_ERROR, 0) && configures == 1);
 p = packet(1, 0, clock_now + 10, my_pid + 1);
 CHECK(dispatch(&p) == 0 && sent.n == 3 && last_is(1, 0, UB_POWER_CONTEXT_ERROR, 0) && configures == 1);
 p = packet(2, 1, clock_now + 10, my_pid);
 deliver(&p, UB_POWER_SENDER, CTX_MESSAGE + 64);                 /* not the native message slot */
 CHECK(ub_hook_power_dispatch(ctx) == 0 && sent.n == 4 && last_is(2, 1, UB_POWER_CONTEXT_ERROR, 0) && configures == 1);
 deliver(&p, UB_POWER_SENDER, CTX_MESSAGE); *word(CTX_QUEUE) = 0;  /* the queue word */
 CHECK(ub_hook_power_dispatch(ctx) == 0 && sent.n == 5 && last_is(2, 1, UB_POWER_CONTEXT_ERROR, 0) && configures == 1);
 { uintptr_t c = the_caller; the_caller = 0x4000; CHECK(dispatch(&p) == 0 && sent.n == 5); the_caller = c; }   /* not the owner's call */
 /* Q: the same packet again, before and after its expiry */
 p = packet(1, 0, clock_now + 10, my_pid);
 CHECK(dispatch(&p) == 0 && sent.n == 6 && last_is(1, 0, UB_POWER_OK, 1) && configures == 1);
 clock_now += 60;
 CHECK(dispatch(&p) == 0 && sent.n == 7 && last_is(1, 0, UB_POWER_OK, 1) && configures == 1 && sent.last.fpc_seen == 1);
 p = packet(1, 1, clock_now + 10, my_pid);                         /* same seq, the other choice */
 CHECK(dispatch(&p) == 0 && sent.n == 7 && configures == 1);
 /* E: a new packet past its expiry, then a fresh one */
 p = packet(3, 1, clock_now, my_pid);
 CHECK(dispatch(&p) == 0 && sent.n == 8 && last_is(3, 1, UB_POWER_EXPIRED, 0) && configures == 1);
 p = packet(3, 1, 0, my_pid);
 CHECK(dispatch(&p) == 0 && sent.n == 9 && last_is(3, 1, UB_POWER_EXPIRED, 0) && configures == 1);
 p = packet(4, 1, clock_now + 10, my_pid);
 CHECK(dispatch(&p) == 0 && sent.n == 10 && last_is(4, 1, UB_POWER_OK, 0) && configures == 2 && desired_off == 0u);
 p = packet(3, 1, clock_now + 10, my_pid);                         /* older than the cache */
 CHECK(dispatch(&p) == 0 && sent.n == 10 && configures == 2);
 /* F */
 fpc_enable_seen = 1;
 p = packet(5, 0, clock_now + 10, my_pid);
 CHECK(dispatch(&p) == 0 && sent.n == 11 && last_is(5, 0, UB_POWER_FPC_ERROR, 0) && configures == 3 && desired_off == 0u);
 fpc_enable_seen = 0;
 /* T: a new engage run's token */
 run_token[0] ^= 0x80;
 p = packet(1, 0, clock_now + 10, my_pid);
 CHECK(dispatch(&p) == 0 && sent.n == 12 && last_is(1, 0, UB_POWER_OK, 0) && configures == 4);
 /* K */
 clock_fails = 1;
 p = packet(1, 0, clock_now + 10, my_pid);
 CHECK(dispatch(&p) == 0 && sent.n == 13 && last_is(1, 0, UB_POWER_OK, 1) && configures == 4);
 p = packet(2, 1, clock_now + 10, my_pid + 1);
 CHECK(dispatch(&p) == 0 && sent.n == 14 && last_is(2, 1, UB_POWER_CONTEXT_ERROR, 0) && configures == 4);
 p = packet(2, 1, clock_now + 10, my_pid);
 CHECK(dispatch(&p) == 0 && sent.n == 14 && configures == 4);
 clock_fails = 0;
 CHECK(dispatch(&p) == 0 && sent.n == 15 && last_is(2, 1, UB_POWER_OK, 0) && configures == 5);
 CHECK(ub_test_log_identities(UB_LOG_FILE, "mgr", "power_policy") == 1);   /* its identity line, once */
 if (failures) { printf("policy_test FAILED: %d\n", failures); return 1; }
 printf("policy_test passed (namespace, validity, context and target, apply, cached re-send after expiry, expiry, native failure, new token, no clock)\n");
 return 0;
}
