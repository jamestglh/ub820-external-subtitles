/* D1: the native EV debug request as engage's state, carried to the launchers in
 * launch.cfg v3. One process is engage (its pid in the lock file; the real engage.sock server through
 * platform/supervisor/engage_bus.c, the real native_events module platform/delivery/module.c); a forked
 * child of the same executable is engage ctl (role CTL), as on the player. Built twice:
 *   launch_flags_test         a diagnostic build (UB_CTL_MUTATIONS), linked with --wrap=ub_bus_done so every DONE
 *                             of SYS_DIAG_NATIVE_EV is checked against the file at the moment it is given:
 *     P1 not published yet: the mutation is REFUSED (R_UNAVAILABLE), nothing written
 *     P2 a publication writes v3 {magic, 3, policy, programs, 0}
 *     P3 engage ctl diag native-ev on: DONE, given only when the file already carries flags 1 with the same
 *        programs mask (the publication key is the file's whole record)
 *     P4 a plan refresh with nothing changed leaves the file as it is (the old inode held open: no rewrite); a
 *        plan change and a full publication (another BD policy) keep the flag
 *     P5 the file removed, or replaced by another valid record: an unchanged refresh and a repeated request
 *        both write the record of now again (the key is read back from the file, never from a copy)
 *     P6 off: DONE, flags 0, rewritten; off again: DONE, not rewritten
 *     P7 the temporary name occupied: a hard link to the current record is never written through (the old
 *        file unchanged), a FIFO is never renamed into place; then a directory there: REFUSED (R_UNAVAILABLE),
 *        the file and the state unchanged (a later full publication still writes 0)
 *     P8 a body other than 0 or 1: REFUSED (R_VALUE)
 *     P9 engage ctl dump engage shows the record (features.native_events)
 *     P10 the module off: the file goes, the mutation is REFUSED, and the state is gone when it is on again
 *     P11 the plans' launch requests (ub_premain_launch) join the debug flag in the record; when the plans
 *        stop asking, a refresh writes the record without them
 *   launch_flags_public_test  a public build:
 *     Q1 a publication writes flags 0; Q2 the op is not served: REFUSED E_OP, the file unchanged;
 *     Q3 engage ctl has no diag command (usage, exit 2); Q4 engage.sock serves one op fewer;
 *     Q5 the plans' launch requests are the record's flags (DVD_PAL), gone with them */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "platform/supervisor/ub.h"
#include "platform/supervisor/engage_bus.h"
#include "platform/supervisor/system.h"
#include "platform/delivery/bd_launch.h"
#include "platform/bus/bus.h"
#include "platform/bus/ops.h"
#include "platform/bus/sys.h"
#include "platform/bus/setup.h"
#include "platform/log/log.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL launch_flags_test:%d: %s\n", __LINE__, #c); } } while (0)

/* ---- what the module links against, as fixtures ------------------------------------------------ */
const unsigned char ub_tool_ufs[1];
const size_t ub_tool_ufs_size = 0;
const struct ub_payload ub_payload_native_events_launch = {0};
const struct ub_payload ub_payload_native_events_mgr_launch = {0};
const unsigned char ub_asset_native_events_premain[] = {'x'};
const size_t ub_asset_native_events_premain_size = 1;
const char ub_asset_native_events_premain_sha256[] = "2d711642b726b04401627ca9fbac32f5c8530fb1903cc4db02258717921a4881";
/* the plans: their mask is the test's (premain.c and the plan builder have their own tests) */
static int plans = UB_PREMAIN_BDV | UB_PREMAIN_SETTING;
int ub_premain_publish(int write_mem) { (void)write_mem; return plans; }
static uint32_t plan_launch;   /* what the published plans ask of the launchers */
uint32_t ub_premain_launch(void) { return plan_launch; }
void ub_premain_clear(void) {}
unsigned ub_premain_sweep(void) { return 0; }
/* the asset on disk is "the" asset when it exists (its hashing has its own test) */
int ub_hash_file(const char *p, char out[65]) {
 if (access(p, F_OK)) return -1;
 memcpy(out, ub_asset_native_events_premain_sha256, 65);
 return 0;
}
extern struct ub_module ub_module_native_events;
struct ub_module *const ub_modules[] = {&ub_module_native_events, 0};
int ub_native_bd_publish(int policy);
int ub_native_plans_refresh(void);

/* ---- launch.cfg as the launchers read it ------------------------------------------------------- */
/* 0 and *c when the path is a regular file of exactly one valid v3 record */
static int record(struct ub_bd_launch_config *c) {
 struct stat st; char extra; int fd = open(UB_BD_LAUNCH_CONFIG, O_RDONLY | O_NONBLOCK), ok;
 if (fd < 0) return -1;
 ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && read(fd, c, sizeof *c) == (ssize_t)sizeof *c && read(fd, &extra, 1) == 0 &&
      ub_bd_launch_valid(c);
 close(fd);
 return ok ? 0 : -1;
}
/* The file as it is now, held open: while held its inode cannot be reused, so "the path names another inode"
 * proves a rewrite and "the same one" proves none, however many renames happened meanwhile. */
static int held = -1;
static void hold(void) { if (held >= 0) close(held); held = open(UB_BD_LAUNCH_CONFIG, O_RDONLY | O_NONBLOCK); CHECK(held >= 0); }
static int rewritten(void) {
 struct stat a, b;
 if (held < 0 || fstat(held, &a) || stat(UB_BD_LAUNCH_CONFIG, &b)) return -1;
 return a.st_ino != b.st_ino || a.st_dev != b.st_dev;
}
/* the held file's own bytes (the old record, whatever the path names now) */
static int held_record(struct ub_bd_launch_config *c) {
 return held >= 0 && pread(held, c, sizeof *c, 0) == (ssize_t)sizeof *c ? 0 : -1;
}
static int log_has(const char *needle) {
 static char text[1 << 16]; int fd = open(UB_LOG_FILE, O_RDONLY); ssize_t n = fd >= 0 ? read(fd, text, sizeof text - 1) : 0;
 if (fd >= 0) close(fd);
 text[n > 0 ? n : 0] = 0;
 return strstr(text, needle) != 0;
}

#ifdef UB_CTL_MUTATIONS
/* ---- every DONE of SYS_DIAG_NATIVE_EV at the moment it is given (link: --wrap=ub_bus_done) --------- */
int __real_ub_bus_done(struct ub_bus_call *c, int32_t result, const void *body, uint16_t len);
static unsigned dones, dones_early;
int __wrap_ub_bus_done(struct ub_bus_call *c, int32_t result, const void *body, uint16_t len) {
 if (ub_bus_call_op(c)->op == UB_SYS_DIAG_NATIVE_EV) {
  uint16_t n = 0; const uint8_t *b = ub_bus_call_body(c, &n); struct ub_bd_launch_config d;
  dones++;
  if (n != 1 || record(&d) || d.flags != (b[0] ? UB_BD_LAUNCH_EV_DEBUG : 0u)) dones_early++;   /* the file does not carry it yet */
 }
 return __real_ub_bus_done(c, result, body, len);
}
#endif

/* ---- the CTL peer: a forked child of this executable (role CTL), engage served meanwhile -------- */
static void child_fds(int keep) { for (int fd = 3; fd < 1024; fd++) if (fd != keep) close(fd); }
/* runs the child (pid > 0) to its end while engage's loop serves; its exit code, -1 when it did not end in 8 s */
static int serve_until_exit(pid_t pid) {
 uint64_t end = ub_bus_mono_ms() + 8000u; int status;
 if (pid <= 0) return -1;
 while (ub_bus_mono_ms() < end) {
  pid_t r = waitpid(pid, &status, WNOHANG);
  if (r == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  ub_engage_idle(10);
 }
 kill(pid, SIGKILL); waitpid(pid, &status, 0);
 return -1;
}
/* engage ctl with these arguments; its output into out; -1 when it could not run */
static char out[8192];
static int ctl(const char *a2, const char *a3, const char *a4, const char *a5) {
 int p[2]; size_t got = 0; pid_t pid; int rc;
 char *argv[] = {"engage", "ctl", (char *)a2, (char *)a3, (char *)a4, (char *)a5, 0};
 int argc = 2; while (argv[argc]) argc++;
 out[0] = 0;
 if (pipe(p)) return -1;
 fflush(stdout);
 pid = fork();
 if (pid < 0) { close(p[0]); close(p[1]); return -1; }
 if (!pid) { dup2(p[1], 1); child_fds(1); _exit(ub_bus_ctl_main(argc, argv)); }
 close(p[1]);
 rc = serve_until_exit(pid);
 for (;;) { ssize_t n = read(p[0], out + got, sizeof out - 1 - got); if (n <= 0) break; got += (size_t)n; }
 out[got] = 0; close(p[0]);
 return rc;
}
/* one SYS_DIAG_NATIVE_EV with this body from a CTL client; its final state and result (state 0: none) */
static void mutate(const uint8_t *body, uint16_t len, uint8_t *state, int32_t *result) {
 int p[2]; pid_t pid; int32_t rec[2] = {0, 0};
 *state = 0; *result = 0;
 if (pipe(p)) { CHECK(0); return; }
 fflush(stdout);
 pid = fork();
 if (pid < 0) { close(p[0]); close(p[1]); CHECK(pid > 0); return; }
 if (!pid) {
  struct ub_bus_client c; struct ub_bus_client_cfg cfg; int ready = 0, sent = 0; uint32_t ticket = 0;
  uint64_t end = ub_bus_mono_ms() + 5000u;
  child_fds(p[1]);
  memset(&cfg, 0, sizeof cfg);
  cfg.service = UB_BUS_SVC_ENGAGE; cfg.role = UB_BUS_ROLE_CTL; cfg.server_role = UB_BUS_ROLE_ENGAGE;
  if (ub_bus_client_open(&c, &cfg)) _exit(3);
  while (ub_bus_mono_ms() < end) {
   struct ub_bus_client_event ev; struct ub_bus_watch w[2]; struct pollfd pf[2]; unsigned n;
   while (ub_bus_client_next(&c, &ev)) {
    if (ev.kind == UB_BUS_CEV_LINK) ready = ev.u.link.state == UB_BUS_LINK_READY;
    else if (ev.kind == UB_BUS_CEV_MUTATION && sent && ev.u.mut.ticket == ticket &&
             (ev.u.mut.state == UB_BUS_M_DONE || ev.u.mut.state == UB_BUS_M_REFUSED || ev.u.mut.state == UB_BUS_M_LOST)) {
     rec[0] = ev.u.mut.state; rec[1] = ev.u.mut.result;
     _exit(write(p[1], rec, sizeof rec) == (ssize_t)sizeof rec ? 0 : 6);
    }
   }
   if (ready && !sent) { if (ub_bus_mutate(&c, UB_SYS_DIAG_NATIVE_EV, body, len, 0, 4000u, &ticket)) _exit(4); sent = 1; continue; }
   n = ub_bus_client_watch(&c, w, 2);
   for (unsigned i = 0; i < n; i++) { pf[i].fd = w[i].fd; pf[i].events = w[i].events; pf[i].revents = 0; }
   uint64_t now = ub_bus_mono_ms(), d = ub_bus_client_deadline(&c);
   if (poll(pf, n, d > now ? (int)(d - now < 50u ? d - now : 50u) : 0) > 0)
    for (unsigned i = 0; i < n; i++) if (pf[i].revents) ub_bus_client_dispatch(&c, pf[i].fd, pf[i].revents);
   ub_bus_client_tick(&c);
  }
  _exit(5);
 }
 close(p[1]);
 CHECK(serve_until_exit(pid) == 0);
 if (read(p[0], rec, sizeof rec) == (ssize_t)sizeof rec) { *state = (uint8_t)rec[0]; *result = rec[1]; }
 close(p[0]);
}

int main(void) {
 char stock[200], lock[200], exe[40], link_path[260];
 struct ub_bd_launch_config c; uint8_t st; int32_t res;
 static const uint8_t on[1] = {1};
 ub_log_open();
 snprintf(stock, sizeof stock, "%s-stock", UB_BUS_ROOT);
 snprintf(lock, sizeof lock, "%s.lock", UB_BUS_ROOT);
 snprintf(exe, sizeof exe, "/proc/%d/exe", (int)getpid());
 mkdir(stock, 0700);
 snprintf(link_path, sizeof link_path, "%s/apl_mgr", stock); unlink(link_path); CHECK(!symlink(exe, link_path));
 { FILE *f = fopen(lock, "w"); if (f) { fprintf(f, "%d\n", (int)getpid()); fclose(f); } }
 int lfd = open(lock, O_RDWR); CHECK(lfd >= 0 && !flock(lfd, LOCK_EX));
 ub_bus_stock_dir = stock; ub_bus_engage_lock = lock;
 CHECK(ub_bus_dirs_create() == 0);
 mkdir(UB_BD_RAM_DIR, 0700); unlink(UB_BD_LAUNCH_CONFIG);
 CHECK(ub_engage_bus_open() == 0);
 ub_module_native_events.enabled = 1;

#ifdef UB_CTL_MUTATIONS
 char tmpname[300];
 static const uint8_t two[1] = {2};
 snprintf(tmpname, sizeof tmpname, "%s.%d.tmp", UB_BD_LAUNCH_CONFIG, (int)getpid());   /* the writer's temporary name */
 CHECK(log_has("engage.sock served (7 ops, 4 topics)"));   /* SET_OPTION, ACTION, STORE_GET, COMMIT_SUBMEM, STAGE_SUBMEM, STAGE_ENC and SYS_DIAG_NATIVE_EV */
 /* P1 */
 mutate(on, 1, &st, &res);
 CHECK(st == UB_BUS_M_REFUSED && res == UB_SYS_R_UNAVAILABLE && access(UB_BD_LAUNCH_CONFIG, F_OK) != 0);
 /* P2 */
 CHECK(ub_native_bd_publish(0) == 0);
 CHECK(!record(&c) && c.magic == UB_BD_LAUNCH_MAGIC && c.version == 3 && c.policy == 0 && c.programs == (uint32_t)plans && c.flags == 0);
 /* P3: the real ctl; the wrapper saw its DONE given with the record already on disk */
 hold();
 CHECK(ctl("diag", "native-ev", "on", 0) == 0 && strstr(out, "\"format\":\"ub820-ctl-diag\"") && strstr(out, "\"state\":\"done\""));
 CHECK(dones == 1 && !dones_early);
 CHECK(!record(&c) && c.flags == UB_BD_LAUNCH_EV_DEBUG && c.programs == (uint32_t)plans && c.policy == 0 && rewritten() == 1);
 CHECK(log_has("native EV debug on for future protected children"));
 /* P4 */
 hold();
 CHECK(ub_native_plans_refresh() == plans && rewritten() == 0 && !record(&c) && c.flags == UB_BD_LAUNCH_EV_DEBUG);
 plans = UB_PREMAIN_BDV;   /* a plan change keeps the flag */
 CHECK(ub_native_plans_refresh() == plans && rewritten() == 1 && !record(&c) && c.programs == (uint32_t)plans && c.flags == UB_BD_LAUNCH_EV_DEBUG);
 CHECK(ub_native_bd_publish(1) == 0 && !record(&c) && c.policy == 1 && c.flags == UB_BD_LAUNCH_EV_DEBUG);   /* another BD policy */
 /* P9 */
 CHECK(ctl("dump", "engage", 0, 0) == 0 && strstr(out, "\"native_events\":{\"ready\":true,\"published\":true,\"policy\":1,\"programs\":") &&
       strstr(out, "\"flags\":1}"));
 /* P5: the file is the key: removed, or replaced by another valid record, it is written again */
 CHECK(!unlink(UB_BD_LAUNCH_CONFIG));
 CHECK(ub_native_plans_refresh() == plans && !record(&c) && c.flags == UB_BD_LAUNCH_EV_DEBUG && c.policy == 1);
 CHECK(!unlink(UB_BD_LAUNCH_CONFIG));
 mutate(on, 1, &st, &res);   /* the same request again */
 CHECK(st == UB_BUS_M_DONE && !record(&c) && c.flags == UB_BD_LAUNCH_EV_DEBUG && dones == 2 && !dones_early);
 { struct ub_bd_launch_config other; int fd;
   ub_bd_launch_make(&other, 1, (uint32_t)plans, 0);
   fd = open(UB_BD_LAUNCH_CONFIG ".x", O_WRONLY | O_CREAT | O_TRUNC, 0600);
   CHECK(fd >= 0 && write(fd, &other, sizeof other) == (ssize_t)sizeof other); if (fd >= 0) close(fd);
   CHECK(!rename(UB_BD_LAUNCH_CONFIG ".x", UB_BD_LAUNCH_CONFIG));
   CHECK(ub_native_plans_refresh() == plans && !record(&c) && c.flags == UB_BD_LAUNCH_EV_DEBUG);
   fd = open(UB_BD_LAUNCH_CONFIG ".x", O_WRONLY | O_CREAT | O_TRUNC, 0600);
   CHECK(fd >= 0 && write(fd, &other, sizeof other) == (ssize_t)sizeof other); if (fd >= 0) close(fd);
   CHECK(!rename(UB_BD_LAUNCH_CONFIG ".x", UB_BD_LAUNCH_CONFIG));
   mutate(on, 1, &st, &res);
   CHECK(st == UB_BUS_M_DONE && !record(&c) && c.flags == UB_BD_LAUNCH_EV_DEBUG && dones == 3 && !dones_early); }
 /* P6 */
 hold();
 CHECK(ctl("diag", "native-ev", "off", 0) == 0 && strstr(out, "\"state\":\"done\""));
 CHECK(!record(&c) && c.flags == 0 && c.programs == (uint32_t)plans && rewritten() == 1);
 hold();
 CHECK(ctl("diag", "native-ev", "off", 0) == 0 && rewritten() == 0 && !record(&c) && c.flags == 0);
 CHECK(dones == 5 && !dones_early);
 /* P7: an occupied temporary name. A hard link to the current record: never written through */
 hold();
 CHECK(!link(UB_BD_LAUNCH_CONFIG, tmpname));
 CHECK(ctl("diag", "native-ev", "on", 0) == 0 && !record(&c) && c.flags == UB_BD_LAUNCH_EV_DEBUG && rewritten() == 1);
 CHECK(!held_record(&c) && c.flags == 0);   /* the old file's bytes are untouched */
 CHECK(access(tmpname, F_OK) != 0);
 /* a FIFO there: never renamed into place */
 CHECK(!mkfifo(tmpname, 0600));
 CHECK(ctl("diag", "native-ev", "off", 0) == 0 && !record(&c) && c.flags == 0 && access(tmpname, F_OK) != 0);
 /* a directory there: the write cannot happen, REFUSED with the file and the state unchanged */
 hold();
 CHECK(!mkdir(tmpname, 0700));
 CHECK(ctl("diag", "native-ev", "on", 0) == 1 && strstr(out, "\"state\":\"refused\"") && strstr(out, "\"result\":5"));
 CHECK(!record(&c) && rewritten() == 0 && c.flags == 0);
 CHECK(log_has("native EV debug request not published"));
 CHECK(!rmdir(tmpname));
 CHECK(ub_native_bd_publish(0) == 0 && !record(&c) && c.flags == 0);   /* the refused request left no state */
 CHECK(dones == 7 && !dones_early);
 /* P8 */
 mutate(two, 1, &st, &res);
 CHECK(st == UB_BUS_M_REFUSED && res == UB_SYS_R_VALUE && !record(&c) && c.flags == 0);
 /* P10 */
 mutate(on, 1, &st, &res);
 CHECK(st == UB_BUS_M_DONE && !record(&c) && c.flags == UB_BD_LAUNCH_EV_DEBUG);
 ub_module_native_events.enabled = 0;
 ub_module_native_events.disabled_step(&ub_module_native_events);
 CHECK(access(UB_BD_LAUNCH_CONFIG, F_OK) != 0);
 mutate(on, 1, &st, &res);
 CHECK(st == UB_BUS_M_REFUSED && res == UB_SYS_R_UNAVAILABLE && access(UB_BD_LAUNCH_CONFIG, F_OK) != 0);
 ub_module_native_events.enabled = 1;
 CHECK(ub_native_bd_publish(0) == 0 && !record(&c) && c.flags == 0);
 CHECK(dones == 8 && !dones_early);
 /* P11 */
 hold(); plan_launch = UB_BD_LAUNCH_DVD_PAL;
 CHECK(ub_native_plans_refresh() == plans && rewritten() == 1 && !record(&c) && c.flags == UB_BD_LAUNCH_DVD_PAL);
 plan_launch = 0; hold();
 CHECK(ub_native_plans_refresh() == plans && rewritten() == 1 && !record(&c) && c.flags == 0);
 mutate(on, 1, &st, &res);
 CHECK(st == UB_BUS_M_DONE && !record(&c) && c.flags == UB_BD_LAUNCH_EV_DEBUG && dones == 9 && !dones_early);
 plan_launch = UB_BD_LAUNCH_DVD_PAL; hold();
 CHECK(ub_native_plans_refresh() == plans && rewritten() == 1 && !record(&c) && c.flags == (UB_BD_LAUNCH_DVD_PAL | UB_BD_LAUNCH_EV_DEBUG));
 plan_launch = 0; hold();
 CHECK(ub_native_plans_refresh() == plans && rewritten() == 1 && !record(&c) && c.flags == UB_BD_LAUNCH_EV_DEBUG);
#else
 CHECK(log_has("engage.sock served (6 ops, 4 topics)"));   /* Q4: engage's own six, no SYS_DIAG_NATIVE_EV */
 /* Q1 */
 CHECK(ub_native_bd_publish(0) == 0 && !record(&c) && c.flags == 0 && c.programs == (uint32_t)plans);
 /* Q2 */
 hold();
 mutate(on, 1, &st, &res);
 CHECK(st == UB_BUS_M_REFUSED && res == UB_BUS_E_OP);
 CHECK(!record(&c) && rewritten() == 0 && c.flags == 0);
 plans = UB_PREMAIN_BDV;
 CHECK(ub_native_plans_refresh() == plans && !record(&c) && c.flags == 0);
 /* Q3 */
 CHECK(ctl("diag", "native-ev", "on", 0) == 2 && strstr(out, "usage:") && !strstr(out, "diag"));
 /* Q5 */
 hold(); plan_launch = UB_BD_LAUNCH_DVD_PAL;
 CHECK(ub_native_plans_refresh() == plans && rewritten() == 1 && !record(&c) && c.flags == UB_BD_LAUNCH_DVD_PAL);
 hold(); plan_launch = 0;
 CHECK(ub_native_plans_refresh() == plans && rewritten() == 1 && !record(&c) && c.flags == 0);
#endif
 if (held >= 0) close(held);
 ub_engage_bus_close();
 unlink(UB_BD_LAUNCH_CONFIG);
 if (failures) { printf("launch_flags_test FAILED: %d\n", failures); return 1; }
#ifdef UB_CTL_MUTATIONS
 printf("launch_flags_test passed (diagnostic build: refused before publication, v3 record, every DONE given with the record on disk, key = the file's whole record (removed or replaced: written again), off and idempotent off, an occupied temporary name never written through or renamed in, an unwritable record refused with nothing changed, bad value, dump, module off)\n");
#else
 printf("launch_flags_public_test passed (public build: flags 0, SYS_DIAG_NATIVE_EV not served (E_OP), no ctl diag command, one op fewer)\n");
#endif
 return 0;
}
