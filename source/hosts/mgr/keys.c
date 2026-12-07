/* apl_mgr's key filter (with Helper's modules, 1.82 and 1.85). A freestanding PIC DSO
 * installed into apl_mgr; the loader bindings and the original are in keys_hooks.json.
 *
 * Stock: apl_mgr asks its key filter (1.82 0x2e4f0, 1.85 0x2e568) whether to drop
 * each translated key before it hands the key to the running application. ctx+0xe4 is the
 * key, ctx+0x64 == 2 makes the stock filter pass everything, and ctx+0xe0 is the only event
 * class the filter sees: 1 a press, anything else not a press (repeat and release are not
 * told apart). The remote, HDMI-CEC presses and message-injected keys all come here, on
 * apl_mgr's main EV thread.
 *
 * With Helper: the hook routes each key by apl_dispsrv's key lease (platform/bus/keys.h,
 * snapshot CL0, written by the overlay manager) through the one routing table
 * (hosts/mgr/key_route.h). A key routed to Helper is sent to apl_dispsrv as one 24-byte
 * datagram on keys.sock and dropped here; everything else goes to the stock filter. The
 * filter never waits: no lease, a lease of another build, or a lease being rewritten at
 * that instant all mean "no lease", and keys take their stock way. Aborts (POWER or tray
 * under a modal, a modal key that could not be delivered) are published in this process's
 * own snapshot CL1, then announced by a SYSTEM_ABORT wake-up datagram.
 *
 * State: one context, owned by the EV thread (the only thread that runs the filter): the
 * channel (opened lazily, at most once a second while apl_dispsrv has not created the
 * lease), the last CL1 this incarnation published, and the held disposition of the last
 * press. The caller's errno is restored.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include "platform/os/payload_time.h"
#include "platform/log/log.h"
#include "generated/build_info.h"
#include "platform/bus/keys.h"
#include "hosts/mgr/key_route.h"

/* Loader fills this before the branch is installed. */
int (*ub_original_key_filter)(int *);

#define CTX_PASS_ALL (0x64/4)
#define CTX_EVENT (0xe0/4)   /* 1 for a press; anything else is not a press */
#define CTX_KEY (0xe4/4)
#define KEYS_OPEN_RETRY_MS 1000u

#ifndef UB_KEYS_NOW
#define UB_KEYS_NOW ub_payload_now_ms
#endif

static struct ub_mgr_keys {
 struct ub_key_channel ch;
 int open, tried;
 uint32_t next_try_ms;
 struct ub_key_cl1 cl1;      /* the state fields of this incarnation's last CL1 */
 struct ub_kr_hold hold;
} keys = {{0, -1, -1, -1, UB_KEY_MODE_MGR}, 0, 0, 0, {0}, {0}};

/* The channel, opened on the first key and then at most once a second while it fails (the
 * lease does not exist until apl_dispsrv's payload created it). 1 open. */
static int keys_channel(uint32_t now) {
 if (keys.open) return 1;
 if (keys.tried && (int32_t)(now - keys.next_try_ms) < 0) return 0;
 keys.tried = 1; keys.next_try_ms = now + KEYS_OPEN_RETRY_MS;
 if (ub_key_channel_open(&keys.ch, UB_KEY_MODE_MGR)) return 0;
 if (ub_key_cl1_restart(&keys.ch)) { ub_key_channel_close(&keys.ch); return 0; }
 memset(&keys.cl1, 0, sizeof keys.cl1);
 keys.open = 1;
 return 1;
}

static int keys_send(uint32_t flags, uint32_t key, uint32_t gen, uint32_t pid, uint32_t birth) {
 struct ub_key_event e;
 e.magic = UB_KEY_EVENT_MAGIC; e.flags = flags; e.key = key; e.lease_gen = gen; e.target_pid = pid; e.target_birth = birth;
 return keys.open && !ub_key_send(&keys.ch, &e) ? 0 : -1;
}

/* The one abort path: CL1 first (count + 1, aimed at the CL0 writer and its generation),
 * then the wake-up; apl_dispsrv consumes the snapshot whichever it sees first. */
static void keys_abort(const struct ub_kr_plan *p) {
 if (!keys.open || !p->target_pid) return;
 keys.cl1.abort_count++;
 keys.cl1.target_pid = p->target_pid; keys.cl1.target_birth = p->target_birth; keys.cl1.target_lease_gen = p->lease_gen;
 if (ub_key_cl1_publish(&keys.ch, &keys.cl1)) return;
 (void)keys_send(UB_KEY_F_SYSTEM_ABORT, 0, p->lease_gen, p->target_pid, p->target_birth);
}

/* the payload's identity line in the one RAM log, once, at its first Helper code path */
static uint32_t identity_said;
static void payload_identity(void){
 if(!__atomic_load_n(&identity_said,__ATOMIC_ACQUIRE)&&!__atomic_exchange_n(&identity_said,1,__ATOMIC_ACQ_REL))
  (void)ub_log_payload_identity("mgr","remote_keys",UB_HELPER_VERSION,(unsigned)UB_BUILD_ID);
}
/* Runs on apl_mgr's key thread: 1 drops the key, otherwise the stock filter decides. */
int ub_hook_key_filter(int *ctx) {
 int saved = errno;
 payload_identity();   /* errno kept by the primitive */
 uint64_t now64;
 struct ub_key_cl0 c;
 struct ub_kr_in in;
 struct ub_kr_plan p;
 uint32_t disp;
 if (!ctx) { errno = saved; return ub_original_key_filter ? ub_original_key_filter(ctx) : 0; }
 memset(&c, 0, sizeof c);
 in.key = (uint32_t)ctx[CTX_KEY]; in.press = ctx[CTX_EVENT] == 1; in.bypass = ctx[CTX_PASS_ALL] == 2;
 in.cl0 = &c; in.cl0_rc = -1; in.now_ms = 0;
 if (!UB_KEYS_NOW(&now64)) {
  in.now_ms = (uint32_t)now64;
  if (!in.bypass && keys_channel(in.now_ms)) in.cl0_rc = ub_key_cl0_read(&keys.ch, &c);
 }
 ub_kr_route(&in, &keys.hold, &p);
 if (p.abort_now) keys_abort(&p);
 if (p.send) {
  int sent = !keys_send(p.flags, in.key, p.lease_gen, p.target_pid, p.target_birth);
  disp = sent ? p.if_sent : p.if_failed;
  if (!sent && p.abort_if_failed) keys_abort(&p);
 } else disp = p.if_sent;
 ub_kr_settle(&keys.hold, &in, &p, disp);
 errno = saved;
 if (disp == UB_KR_CONSUME) return 1;
 return ub_original_key_filter ? ub_original_key_filter(ctx) : 0;
}
