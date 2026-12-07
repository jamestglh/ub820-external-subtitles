/* engage.sock end to end (commit 4b), one process in a private UB_BUS_ROOT:
 * the real server through platform/supervisor/engage_bus.c (op table from the modules, the wait
 * between ticks, the drain), the real one-shot report (platform/bus/report.c) sent by the real
 * hosts/mgr/policy.c in its production form (no test hooks: its token file, its clock, its own
 * process id, ub_bus_report), and a module that owns UB_SYS_POWER_REPORT. This process is engage
 * (its pid in the lock file) and apl_mgr (the stock apl_mgr is a link to its executable), as in
 * the bus tests. engage's loop here has no store (UB_HOST_TEST: ub_engage_bus_open opens the
 * server only; the store attached is engage_loop_test.c).
 *   R  a policy apply reaches the owning module's handler between ticks, with the authenticated
 *      peer (role MGR, this pid and birth) and a body that decodes to the packet's seq, choice and
 *      result; the duplicate is re-sent from the policy's cache (cached 1)
 *   C  a packet aimed at another process comes back as CONTEXT, nothing applied
 *   O  one owner per op: a second module declaring the same op is not served and is logged; an op
 *      nobody owns is refused by the server and reaches no module
 *   W  the wait lasts its time with nothing to do and serves a report that arrives during it
 *   B  the bind lock held at start: not served, logged once, tried again every second from
 *      the wait; served once the lock is free */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include "features/power/power_lane.h"
#undef UB_POWER_TOKEN
#define UB_POWER_TOKEN UB_BUS_ROOT "-power.token"
#include "hosts/mgr/policy.c"
#include "platform/supervisor/ub.h"
#include "platform/supervisor/engage_bus.h"
#include "platform/bus/sys.h"
#include "platform/bus/setup.h"
#include "platform/os/sys.h"
#include "platform/log/log.h"
/* engage_cfg.c names the embedded tool; this test opens no store */
const unsigned char ub_tool_ufs[1];
const size_t ub_tool_ufs_size = 0;

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL engage_bus_test:%d: %s\n", __LINE__, #c); } } while (0)

/* ---- the modules ----------------------------------------------------------------------------- */
static struct { unsigned n, wrong; struct ub_power_report r; struct ub_bus_peer peer; } got, other;
static void power_request(struct ub_module *m, struct ub_bus_call *c) {
 uint16_t len = 0; const uint8_t *b = ub_bus_call_body(c, &len);
 (void)m;
 if (ub_bus_call_op(c)->op != UB_SYS_POWER_REPORT || ub_power_report_decode(&got.r, b, len)) { got.wrong++; return; }
 got.peer = *ub_bus_call_peer(c); got.n++;
}
static void other_request(struct ub_module *m, struct ub_bus_call *c) { (void)m; (void)c; other.n++; }
static const struct ub_bus_op power_ops[] = {
 {UB_SYS_POWER_REPORT, UB_BUS_K_REPORT, 0, UB_POWER_REPORT_BYTES, UB_POWER_REPORT_BYTES, UB_BUS_ROLE_BIT(UB_BUS_ROLE_MGR), 0},
};
static const struct ub_module_bus power_bus = {power_ops, 1, power_request, 0, 0, 0, 0, 0, 0, 0};
static const struct ub_module_bus other_bus = {power_ops, 1, other_request, 0, 0, 0, 0, 0, 0, 0};
static struct ub_module power_module = {"power", "test", 1, 0, 0, 0, 0, 0, 0, &power_bus, 0, 0};
static struct ub_module plain_module = {"plain", "test", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
static struct ub_module other_module = {"other", "test", 0, 0, 0, 0, 0, 0, 0, &other_bus, 0, 0};
struct ub_module *const ub_modules[] = {&plain_module, &power_module, &other_module, 0};

/* ---- apl_mgr's side: policy.c's classifier on a fake native context ------------------------ */
static uint8_t ctx[0x6000] __attribute__((aligned(8)));
static unsigned configures;
static int eep_read(void *out, unsigned length, unsigned key) { (void)length; (void)key; *(unsigned char *)out = 1; return 0; }
static int fpc_auto(unsigned enabled, unsigned code) { (void)enabled; (void)code; return 0; }
static void configure(void *c) { unsigned char v; (void)c; configures++; ub_hook_power_eep_read(&v, 1, EEP_AUTO_OFF); ub_hook_power_fpc_auto(0, 0); }
static unsigned char token[16] = {0xa1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0x5f};
static void classify(uint32_t seq, uint32_t choice, uint32_t target) {
 struct ub_power_packet p; uint8_t *m = ctx + CTX_MESSAGE; uint32_t now, h[4] = {UB_POWER_QUEUE, UB_POWER_SENDER, sizeof p, 0};
 CHECK(ub_payload_now(&now) == 0);
 memset(&p, 0, sizeof p);
 p.magic = UB_POWER_MAGIC; p.version = UB_POWER_VERSION; memcpy(p.token, token, 16);
 p.seq = seq; p.auto_off = choice; p.expires = now + 30; p.target_pid = target;
 memcpy(m, h, sizeof h); memcpy(m + 16, &p, sizeof p);
 memcpy(ctx + CTX_ACTIVE_MESSAGE, &m, sizeof m);
 *(uint32_t *)(void *)(ctx + CTX_QUEUE) = UB_POWER_QUEUE;
 CHECK(consume_control(ctx, m, ub_power_owner_return) == 1);
}
static int log_has(const char *needle) {
 static char text[65536]; int fd = open(UB_LOG_FILE, O_RDONLY); ssize_t n = fd >= 0 ? read(fd, text, sizeof text - 1) : 0;
 if (fd >= 0) close(fd);
 text[n > 0 ? n : 0] = 0;
 return strstr(text, needle) != 0;
}

int main(void) {
 char stock[200], lock[200], exe[40], link_path[260];
 int lfd, tfd;
 uint64_t t;
 ub_log_open();                                       /* engage's log lines into UB_LOG_FILE */
 snprintf(stock, sizeof stock, "%s-stock", UB_BUS_ROOT);
 snprintf(lock, sizeof lock, "%s.lock", UB_BUS_ROOT);
 snprintf(exe, sizeof exe, "/proc/%d/exe", (int)getpid());
 mkdir(stock, 0700);
 snprintf(link_path, sizeof link_path, "%s/apl_mgr", stock); unlink(link_path); CHECK(!symlink(exe, link_path));
 { FILE *f = fopen(lock, "w"); if (f) { fprintf(f, "%d\n", (int)getpid()); fclose(f); } }
 lfd = open(lock, O_RDWR); CHECK(lfd >= 0 && !flock(lfd, LOCK_EX));
 ub_bus_stock_dir = stock; ub_bus_engage_lock = lock;
 CHECK(ub_bus_dirs_create() == 0);
 tfd = open(UB_POWER_TOKEN, O_WRONLY | O_CREAT | O_TRUNC, 0600); CHECK(tfd >= 0 && write(tfd, token, 16) == 16); close(tfd);
 ub_power_owner_return = 0x210ee;
 ub_original_power_eep_read = eep_read; ub_original_power_fpc_auto = fpc_auto; ub_native_power_configure = configure;

 /* B: another holder of the bind lock at start */
 { char bind[200]; int bfd; uint64_t t0;
   snprintf(bind, sizeof bind, "%s/engage.bind.lock", UB_BUS_RUN_DIR);
   bfd = open(bind, O_CREAT | O_RDWR, 0600); CHECK(bfd >= 0 && !flock(bfd, LOCK_EX | LOCK_NB));
   CHECK(ub_engage_bus_open() == -1 && log_has("engage.sock is not served yet"));
   ub_engage_idle(300);
   CHECK(!log_has("engage.sock served ("));
   close(bfd);                                         /* the holder lets go */
   t0 = ub_now_ms();
   ub_engage_idle(1300);
   CHECK(log_has("engage.sock served (7 ops, 4 topics)") && ub_now_ms() - t0 >= 1290); }   /* SET_OPTION, ACTION, STORE_GET and power's */
 /* O: the op is owned by "power"; "other" declares it too and is not served */
 CHECK(log_has("engage.sock: op 0x0101 of other is not served (another owner has it)"));
 CHECK(ub_engage_bus_open() == 0);                  /* once per incarnation: a second call changes nothing */

 /* R */
 classify(1, 0, (uint32_t)getpid());
 CHECK(configures == 1 && !got.n);                    /* nothing is handled before the wait */
 ub_engage_idle(300);
 CHECK(got.n == 1 && !got.wrong && !other.n);
 CHECK(got.r.seq == 1 && got.r.choice == 0 && got.r.result == UB_POWER_OK && !got.r.cached && !memcmp(got.r.token, token, 16));
 { uint64_t birth = 0; CHECK(ub_bus_proc_birth((uint32_t)getpid(), &birth) == 0);
   CHECK(got.peer.role == UB_BUS_ROLE_MGR && got.peer.pid == (uint32_t)getpid() && got.peer.birth == birth); }
 classify(1, 0, (uint32_t)getpid());                  /* the same packet again: the cached result */
 ub_engage_idle(300);
 CHECK(got.n == 2 && got.r.seq == 1 && got.r.cached == 1 && configures == 1);

 /* C */
 classify(2, 1, (uint32_t)getpid() + 1u);
 ub_engage_idle(300);
 CHECK(got.n == 3 && got.r.seq == 2 && got.r.choice == 1 && got.r.result == UB_POWER_CONTEXT_ERROR && configures == 1);

 /* O: an op nobody owns is refused by the server */
 { uint8_t body[UB_POWER_REPORT_BYTES] = {0};
   CHECK(ub_bus_report(UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_MGR, UB_BUS_ROLE_ENGAGE, 0x0199u, body, sizeof body) == 0); }
 ub_engage_idle(300);
 CHECK(got.n == 3 && !got.wrong && !other.n);

 /* W: nothing to do: the whole wait; a report sent meanwhile is served inside the same wait */
 t = ub_now_ms();
 ub_engage_idle(400);
 CHECK(ub_now_ms() - t >= 390);
 classify(3, 1, (uint32_t)getpid());
 t = ub_now_ms();
 ub_engage_idle(250);
 CHECK(got.n == 4 && got.r.seq == 3 && got.r.result == UB_POWER_OK && ub_now_ms() - t >= 240 && configures == 2);

 /* V: the heartbeat's view: no connection now, one while a peer holds one */
 { struct ub_engage_vitals v; struct sockaddr_un a; int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
   ub_engage_vitals(&v);
   CHECK(v.media && v.media[0] && v.sessions == 0);
   memset(&a, 0, sizeof a); a.sun_family = AF_UNIX;
   snprintf(a.sun_path, sizeof a.sun_path, "%s/engage.sock", UB_BUS_RUN_DIR);
   CHECK(s >= 0 && !connect(s, (struct sockaddr *)&a, sizeof a));
   ub_engage_idle(100);
   ub_engage_vitals(&v); CHECK(v.sessions == 1);
   close(s); ub_engage_idle(100);
   ub_engage_vitals(&v); CHECK(v.sessions == 0); }
 /* F: the firmware whose kernel runs, by the storage_sets.h row of its GNU build id (UB_KERNEL_NOTES) */
 { unsigned char blob[36] = {4, 0, 0, 0, 20, 0, 0, 0, 3, 0, 0, 0, 'G', 'N', 'U', 0};
   static const char id185[] = "061991168d2a8dbe72dea52488c82c598cb3f5be";
   for (unsigned i = 0; i < 20; i++) { unsigned b; sscanf(id185 + 2 * i, "%2x", &b); blob[16 + i] = (unsigned char)b; }
   int fd = open(UB_KERNEL_NOTES, O_WRONLY | O_CREAT | O_TRUNC, 0600);
   CHECK(fd >= 0 && write(fd, blob, sizeof blob) == (ssize_t)sizeof blob); close(fd);
   CHECK(!strcmp(ub_engage_firmware(), "1.85"));
   unlink(UB_KERNEL_NOTES);
   CHECK(!strcmp(ub_engage_firmware(), "1.85")); }   /* read once per incarnation */

 ub_engage_bus_close();
 unlink(UB_POWER_TOKEN);
 if (failures) { printf("engage_bus_test FAILED: %d\n", failures); return 1; }
 printf("engage_bus_test passed (bind retried, policy report to the owning module, cached re-send, context, one owner per op, unowned op, the wait)\n");
 return 0;
}
