/* apl_mgr's key filter (hosts/mgr/keys.c) end to end over the real key channel: a DISPSRV
 * channel in this process stands in for apl_dispsrv (publishes CL0, receives keys.sock),
 * the filter under test opens its MGR channel itself. The stock filter is a counter.
 * The cases KS1-KS4 and the routing rows over real datagrams (the table's cases
 * themselves are tests/contracts/overlay/key_route_check.c). Fake clock, no sleeps. */
#include "tests/platform/bus/bus_test.h"
#include "platform/bus/key_check.h"
static uint64_t kf_now = 5000;
static int kf_clock_fail;
static int kf_now_ms(uint64_t *ms) { if (kf_clock_fail) return -1; *ms = kf_now; return 0; }
#define UB_KEYS_NOW kf_now_ms
#include "hosts/mgr/keys.c"
#include "tests/platform/log/log_demux.h"

static int stock_calls, stock_last_key;
static int *stock_last_ctx;
static int stock_filter(int *ctx) { stock_calls++; stock_last_ctx = ctx; stock_last_key = ctx ? ctx[CTX_KEY] : -1; return 0; }

static struct ub_key_channel d;   /* the apl_dispsrv stand-in */
static uint32_t self_pid, self_birth32;

static int key(uint32_t k, int press) {
 int ctx[0x100 / 4];
 memset(ctx, 0, sizeof ctx);
 ctx[CTX_KEY] = (int)k; ctx[CTX_EVENT] = press ? 1 : 2;
 return ub_hook_key_filter(ctx);
}
static void publish(uint32_t state, uint32_t gen, uint32_t policy) {
 struct ub_key_cl0 s; memset(&s, 0, sizeof s);
 s.state = state; s.lease_gen = gen; s.button_policy = policy; s.modal_kind = state == UB_KEY_MODAL ? 2 : 0;
 if (state & UB_KEY_MODAL) s.overlay_until_ms = (uint32_t)kf_now + 3000u;
 if (state & UB_KEY_PAGE) s.page_until_ms = (uint32_t)kf_now + 3000u;
 if (state & UB_KEY_TAIL) s.tail_until_ms = (uint32_t)kf_now + 1500u;
 CHECK(ub_key_cl0_publish(&d, &s) == 0);
}
/* the next datagram at the stand-in, or 0 */
static int got(struct ub_key_event *e) {
 struct ub_bus_peer from; int r;
 do r = ub_key_recv(&d, e, &from); while (r < 0);
 return r;
}
static int none_left(void) { struct ub_key_event e; return got(&e) == 0; }
static void dispsrv_up(void) {
 CHECK(ub_key_channel_open(&d, UB_KEY_MODE_DISPSRV) == 0);
 CHECK(ub_key_cl0_restart(&d) == 0);
 self_pid = d.lease->cl0.writer_pid; self_birth32 = d.lease->cl0.writer_birth;
}

int main(void) {
 struct ub_key_event e; struct ub_key_cl1 c1; struct ub_key_abort_seen seen = {0, 0, 0};
 bus_test_setup();
 ub_original_key_filter = stock_filter;
 unlink(UB_LOG_FILE);

 CASE("KS3 no ctx: the stock filter decides; errno preserved");
 errno = 1234; stock_calls = 0;
 CHECK(ub_hook_key_filter(0) == 0 && stock_calls == 1 && stock_last_ctx == 0 && errno == 1234);

 CASE("KS1 no lease yet: stock, one open attempt a second");
 stock_calls = 0;
 CHECK(key(0x85, 1) == 0 && stock_calls == 1 && !keys.open);        /* attempt 1 fails: no lease file */
 dispsrv_up(); publish(UB_KEY_MODAL, 7, UB_KEY_NETFLIX_HELPER);
 kf_now += 500;
 CHECK(key(0x85, 1) == 0 && !keys.open && none_left());              /* no second attempt within the second */
 kf_now += 501;
 CHECK(key(0x85, 1) == 1 && keys.open);                              /* attempt 2 opens and routes to the modal */
 CHECK(got(&e) == 1 && e.flags == UB_KEY_F_PRESS && e.key == 0x85 && e.lease_gen == 7 &&
       e.target_pid == self_pid && e.target_birth == self_birth32);
 CHECK(ub_key_cl1_read(&d, &c1) == 0 && c1.abort_count == 0 && c1.mgr_pid == (uint32_t)getpid());   /* restarted CL1 */
 CASE("KS3 errno preserved across a routed key");
 errno = 4321; CHECK(key(0x86, 1) == 1 && errno == 4321 && got(&e) == 1);

 CASE("KR4 modal: repeat consumed, nothing sent; transport and system keys pass");
 stock_calls = 0;
 CHECK(key(0x86, 0) == 1 && none_left() && stock_calls == 0);
 CHECK(key(0x06, 1) == 0 && stock_calls == 1 && none_left());
 CASE("KS2 POWER under a modal: CL1 abort first, then the wake-up; passed to stock");
 CHECK(key(0x3d, 1) == 0 && stock_calls == 2);
 CHECK(got(&e) == 1 && e.flags == UB_KEY_F_SYSTEM_ABORT && e.lease_gen == 7);
 CHECK(ub_key_abort_take(&d, 7, &seen) == 1 && ub_key_abort_take(&d, 7, &seen) == 0);   /* consumed once */
 CHECK(ub_key_cl1_read(&d, &c1) == 0 && c1.abort_count == 1 && c1.target_pid == self_pid && c1.target_lease_gen == 7);

 CASE("KR1 NETFLIX opener; KR2 NETFLIX off; KR3 INTERNET");
 publish(0, 0, UB_KEY_NETFLIX_HELPER | UB_KEY_INTERNET_SUBS | UB_KEY_EXTSUB_ENABLED);
 CHECK(key(UB_KR_NETFLIX, 1) == 1 && got(&e) == 1 && e.flags == (UB_KEY_F_PRESS | UB_KEY_F_OPENER));
 CHECK(key(UB_KR_NETFLIX, 0) == 1 && none_left());
 CHECK(key(UB_KR_INTERNET, 1) == 1 && got(&e) == 1 && e.key == UB_KR_INTERNET);
 publish(0, 0, UB_KEY_NETFLIX_OFF); stock_calls = 0;
 CHECK(key(UB_KR_NETFLIX, 1) == 1 && none_left() && stock_calls == 0);
 CHECK(key(UB_KR_INTERNET, 1) == 0 && stock_calls == 1);

 CASE("KR5/KH3 tail: RED sent; its release after the tail probed to the same receiver, consumed");
 publish(UB_KEY_TAIL, 9, 0);
 CHECK(key(UB_KR_RED, 1) == 1 && got(&e) == 1 && e.flags == (UB_KEY_F_PRESS | UB_KEY_F_TAIL) && e.lease_gen == 9);
 publish(0, 0, 0); kf_now += 25;
 CHECK(key(UB_KR_RED, 0) == 1 && got(&e) == 1 && e.flags == UB_KEY_F_TAIL && e.lease_gen == 9);
 CASE("KR6/KH5 page colour; release probed after the focus left");
 publish(UB_KEY_PAGE, 10, 0);
 CHECK(key(0x142, 1) == 1 && got(&e) == 1 && e.flags == (UB_KEY_F_PRESS | UB_KEY_F_PAGE));
 publish(0, 0, 0);
 CHECK(key(0x142, 0) == 1 && got(&e) == 1 && e.flags == UB_KEY_F_PAGE);

 CASE("KS4 odd CL0 (writer died mid-update): no lease, stock; the hold still applies");
 publish(UB_KEY_MODAL, 11, 0); stock_calls = 0;
 CHECK(key(0x85, 1) == 1 && got(&e) == 1);
 __atomic_store_n(&d.lease->cl0.seq, d.lease->cl0.seq | 1u, __ATOMIC_RELAXED);
 CHECK(key(0x85, 0) == 1 && stock_calls == 0);                         /* held: consumed */
 CHECK(key(0x86, 1) == 0 && stock_calls == 1 && none_left());           /* fresh press: no lease, stock */
 CHECK(ub_key_cl0_restart(&d) == 0 && (d.lease->cl0.seq & 1u) == 0);    /* the writer's restart repairs it */

 CASE("KH4d held tail RED; the receiver's queue full (its GTK thread stopped): the probe fails, the release passes");
 publish(UB_KEY_TAIL, 15, 0); stock_calls = 0;
 CHECK(key(UB_KR_RED, 1) == 1 && stock_calls == 0);                     /* delivered: consumed, the hold probes */
 { struct ub_key_event f; int n = 0;
   memset(&f, 0, sizeof f); f.magic = UB_KEY_EVENT_MAGIC; f.flags = UB_KEY_F_TAIL; f.key = 0x85; f.lease_gen = 15;
   f.target_pid = self_pid; f.target_birth = self_birth32;
   while (n < 256 && ub_key_send(&keys.ch, &f) == 0) n++;                /* until the kernel's queue is full */
   CHECK(n >= 1 && n < 256); }
 CHECK(key(UB_KR_RED, 0) == 0 && stock_calls == 1);                     /* the probe could not go: stock gets it */
 { int drained = 0; while (got(&e) == 1) drained++; CHECK(drained >= 2); }   /* the queue empties again */
 kf_now += 10;

 CASE("KS2 a modal press not delivered (receiver gone): consumed, CL1 abort");
 publish(UB_KEY_MODAL, 12, 0);
 close(d.sock_fd); d.sock_fd = -1; unlink(UB_KEY_SOCK);
 stock_calls = 0;
 CHECK(key(0x85, 1) == 1 && stock_calls == 0);
 CHECK(ub_key_cl1_read(&d, &c1) == 0 && c1.abort_count == 2 && c1.target_lease_gen == 12);
 CASE("KH4 held tail RED, receiver gone: the release passes");
 publish(UB_KEY_TAIL, 13, 0);
 CHECK(key(UB_KR_RED, 1) == 0 && stock_calls == 1);                     /* not delivered: passes, holds PASS */
 CHECK(key(UB_KR_RED, 0) == 0 && stock_calls == 2);

 CASE("clock failure: no lease, stock");
 kf_clock_fail = 1; stock_calls = 0;
 CHECK(key(0x86, 1) == 0 && stock_calls == 1);
 kf_clock_fail = 0;
 CASE("bypass (ctx+0x64 == 2): stock decides");
 { int ctx[0x100 / 4]; memset(ctx, 0, sizeof ctx); ctx[CTX_KEY] = 0x85; ctx[CTX_EVENT] = 1; ctx[CTX_PASS_ALL] = 2;
   publish(UB_KEY_MODAL, 14, 0); stock_calls = 0;
   CHECK(ub_hook_key_filter(ctx) == 0 && stock_calls == 1); }

 ub_key_channel_close(&d);
 ub_key_channel_close(&keys.ch);
 CHECK(ub_test_log_identities(UB_LOG_FILE, "mgr", "remote_keys") == 1);   /* its identity line, once */
 return bus_test_end("keys_filter_test", "KS1-KS4, KH4d, routing rows over keys.sock, CL1 abort before its wake-up");
}
