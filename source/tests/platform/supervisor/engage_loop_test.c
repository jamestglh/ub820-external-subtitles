/* engage's loop with everything real but the stick (tests U8, L1, L2):
 * platform/supervisor/engage_bus.c with the real store (platform/store/store.c) running the scripted
 * ufs tool store_fake_ufs on a fake stick (/tmp/fake/stick, sysfs under /tmp/w, as store_core_test),
 * the real bus server and a real client in the same process (role SETTING through the stock link),
 * the real SYSTEM owner and CONFIG domain owner (system.c, config.c) and one module option. Runs in
 * a private /tmp (bwrap; tests/platform/store/store_jobs.py builds it beside its fake tool).
 *   S   the store opens with the bus: "USB stick store open" and "store start" in the log, the
 *       media machine's evidence as "store ring: seq=..." lines (E6), once each
 *   C   ub_config_load through the store: the start-up read job (modules.cfg) and the CONFIG view
 *       (sub/ub820_menu.cfg, whose choice wins), menu known
 *   U8  a client subscribing SYSTEM + STORE_STATE gets exactly those topics (index 0 RECEIPT is
 *       not a subscription)
 *   L1  SYS_SET_OPTION over the bus -> applied and staged in CONFIG -> the store's flush composes
 *       over the stick's file and writes it -> DOMAIN_SETTLED -> SYSTEM republished with the
 *       option saved; the whole chain within engage's own waits, nothing else waking it
 *   L2  an explicit job's JOB_DONE outputs exist inside its handler and are gone after the next
 *       ub_store_next (the next drain)
 *   M6  a store that cannot open: a domain change is settled NOT_SAVED (W_NO_TOOL) in the next drain
 *   G   engage's own open (the player's path, ub_engage_test_open_running): the storage set the player
 *       shows decides the gates of write_gate.h. No known set (set 0): raw reads and writes off; a
 *       player whose files and kernel equal a set-1 row: raw reads and writes exactly as the lists name
 *       set 1 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include "platform/supervisor/ub.h"
#include "platform/supervisor/engage_bus.h"
#include "platform/supervisor/system.h"
#include "platform/supervisor/system_wire.h"
#include "platform/bus/bus.h"
#include "platform/bus/ops.h"
#include "platform/bus/sys.h"
#include "platform/bus/setup.h"
#include "platform/store/store.h"
#include "platform/store/storage_set.h"
#include "platform/store/write_gate.h"
#include "platform/os/sha256.h"
#include "platform/os/sys.h"
#include "platform/log/log.h"

extern const char *ub_store_root;
int ub_engage_test_open(const struct ub_store_cfg *cfg);
void ub_engage_bus_close(void);
/* engage_cfg.c names the embedded tool; the test hands its fake tool to ub_engage_test_open_running */
const unsigned char ub_tool_ufs[1];
const size_t ub_tool_ufs_size = 0;
extern const char *ub_storage_set_test_root;
extern const struct ub_storage_set_row *ub_storage_set_test_rows;
extern unsigned ub_storage_set_test_count;
void ub_storage_set_test_reset(void);
static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL engage_loop_test:%d: %s\n", __LINE__, #c); } } while (0)
#define W "/tmp/w"

/* ---- the module: one RAM option of the SYSTEM table ------------------------------------------- */
static int netflix = UB_SYS_NETFLIX_STOCK, sets;
static const char *const netflix_names[] = {UB_SYS_VALUES_NETFLIX_KEY(UB_SYS_VALUE_NAME) 0};
static const struct ub_option remote_options[] = {
 {"netflix_key", UB_SYS_NETFLIX_STOCK, UB_SYS_NETFLIX_HELPER, &netflix, netflix_names, UB_SYS_O_NETFLIX_KEY},
 {0, 0, 0, 0, 0, 0}};
static void remote_set(const struct ub_option *o, int v, uint32_t chg) { (void)o; (void)v; (void)chg; sets++; }
static struct ub_module remote_module = {"remote", "test", 1, remote_options, 0, 0, 0, 0, 0, 0, 0, remote_set};
struct ub_module *const ub_modules[] = {&remote_module, 0};

/* ---- the world (store_core_test's): sysfs under /tmp/w, its /dev/sda a FIFO; the fake stick ---- */
static int sh(const char *fmt, ...) { char c[800]; va_list ap; va_start(ap, fmt); vsnprintf(c, sizeof c, fmt, ap); va_end(ap); return system(c); }
static void world(void) {
 char p[128];
 sh("rm -rf " W " /tmp/fake /tmp/.ub820 && mkdir -p /tmp/fake/stick/sub /tmp/.ub820 " W "/sys/block/sda " W "/dev && chmod 700 /tmp/.ub820");
 snprintf(p, sizeof p, W "/sys/block/sda/device"); if (symlink("../../../0:0:0:0", p)) perror("symlink");
 sh("echo 75000 > " W "/sys/block/sda/size");
 if (mkfifo(W "/dev/sda", 0600)) perror("mkfifo");
 sh(": > /tmp/fake/plan");
}
static void stick(const char *rel, const char *text) {
 char p[300]; FILE *f; snprintf(p, sizeof p, "/tmp/fake/stick/%s", rel);
 f = fopen(p, "w"); if (f) { fputs(text, f); fclose(f); }
}
static int stick_has(const char *rel, const char *needle) {
 char p[300], b[4096] = {0}; FILE *f; size_t n;
 snprintf(p, sizeof p, "/tmp/fake/stick/%s", rel);
 if (!(f = fopen(p, "r"))) return 0;
 n = fread(b, 1, sizeof b - 1, f); fclose(f); b[n] = 0;
 return strstr(b, needle) != 0;
}
static int log_count(const char *needle) {
 static char text[1 << 17]; int fd = open(UB_LOG_FILE, O_RDONLY), hits = 0; ssize_t n = fd >= 0 ? read(fd, text, sizeof text - 1) : 0;
 if (fd >= 0) close(fd);
 text[n > 0 ? n : 0] = 0;
 for (const char *p = text; (p = strstr(p, needle)); p++) hits++;
 return hits;
}

/* ---- the client (apl_setting's role), driven between engage's waits --------------------------- */
static struct ub_bus_client cl;
static int link_ready;
static unsigned topics_seen;          /* bit per topic table index */
static struct ub_sys_snapshot snap; static unsigned sys_events;
static struct { uint32_t ticket; uint8_t state; int32_t result; } mut;
static void client_events(void) {
 struct ub_bus_client_event ev;
 while (ub_bus_client_next(&cl, &ev)) {
  if (ev.kind == UB_BUS_CEV_LINK) link_ready = ev.u.link.state == UB_BUS_LINK_READY;
  else if (ev.kind == UB_BUS_CEV_EVENT) {
   if (ev.u.event.topic == UB_SYS_TOPIC) { topics_seen |= UB_ENGAGE_SUB_SYSTEM; if (!ub_sys_topic_get(ev.u.event.body, ev.u.event.body_len, &snap)) sys_events++; }
   else if (ev.u.event.topic == UB_STORE_TOPIC_STATE) topics_seen |= UB_ENGAGE_SUB_STORE_STATE;
   else if (ev.u.event.topic == UB_STYLE_TOPIC) topics_seen |= UB_ENGAGE_SUB_STYLE;
   else topics_seen |= 0x80000000u;
  } else if (ev.kind == UB_BUS_CEV_MUTATION && ev.u.mut.ticket == mut.ticket) { mut.state = ev.u.mut.state; mut.result = ev.u.mut.result; }
 }
}
static void client_step(void) {
 struct ub_bus_watch w[4]; struct pollfd p[4]; unsigned n = ub_bus_client_watch(&cl, w, 4);
 for (unsigned i = 0; i < n; i++) { p[i].fd = w[i].fd; p[i].events = w[i].events; p[i].revents = 0; }
 if (n && poll(p, n, 0) > 0) for (unsigned i = 0; i < n; i++) if (p[i].revents) ub_bus_client_dispatch(&cl, p[i].fd, p[i].revents);
 if (ub_bus_client_deadline(&cl) <= (uint64_t)ub_now_ms()) ub_bus_client_tick(&cl);
 client_events();
}
static uint64_t clock_ms(void *c) { (void)c; return (uint64_t)ub_now_ms(); }
/* engage's loop in 20 ms waits, the client between them, until cond or ms */
#define PUMP_UNTIL(cond, ms) do { uint64_t end_ = (uint64_t)ub_now_ms() + (ms); \
 while (!(cond) && (uint64_t)ub_now_ms() < end_) { ub_engage_idle(20); client_step(); } } while (0)
static const struct ub_sys_option_rec *opt(uint16_t id) {
 for (unsigned i = 0; i < snap.hdr.option_count; i++) if (snap.opt[i].id == id) return &snap.opt[i];
 return 0;
}

/* ---- L2: an explicit read job; its output inside JOB_DONE ------------------------------------- */
static struct { struct ub_engage_job job; int done, existed; uint8_t cls; char ram[UB_UFS_PATH_MAX + 1]; } l2;
static void l2_event(struct ub_engage_job *j, const struct ub_store_event *ev) {
 (void)j;
 if (ev->kind != UB_STORE_EV_JOB_DONE) return;
 l2.done = 1; l2.cls = ev->u.job.res.op_class[0][0]; l2.existed = !access(l2.ram, F_OK);
 CHECK(ub_engage_in_store_event());
}

/* ---- G: a player root whose 7 storage files and kernel notes equal one set-1 row ---------------- */
#define SS_ROOT "/tmp/ss-engage"
static char ss_sha[UB_STORAGE_SET_FILE_COUNT][65];
static struct ub_storage_set_row ss_row;
static void ss_player(void) {
 static const unsigned char notes[36] = {4,0,0,0, 20,0,0,0, 3,0,0,0, 'G','N','U',0,
                                         1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20};
 char p[600];
 FILE *f;
 sh("rm -rf " SS_ROOT " && mkdir -p " SS_ROOT "/sys/kernel");
 for (unsigned i = 0; i < UB_STORAGE_SET_FILE_COUNT; i++) {
  struct ub_sha256 h; char text[32];
  snprintf(text, sizeof text, "file %u", i);
  snprintf(p, sizeof p, SS_ROOT "%s", ub_storage_set_paths[i]);
  { char d[600]; snprintf(d, sizeof d, "%s", p); *strrchr(d, '/') = 0; sh("mkdir -p '%s'", d); }
  f = fopen(p, "wb"); if (f) { fputs(text, f); fclose(f); }
  ub_sha256_init(&h); ub_sha256_feed(&h, text, strlen(text)); ub_sha256_end(&h, ss_sha[i]);
  ss_row.sha256[i] = ss_sha[i];
 }
 f = fopen(SS_ROOT "/sys/kernel/notes", "wb"); if (f) { fwrite(notes, 1, sizeof notes, f); fclose(f); }
 ss_row.set = 1; ss_row.label = "test set 1"; ss_row.build_id = "0102030405060708090a0b0c0d0e0f1011121314";
}
static int listed(const uint32_t *list, unsigned count, uint32_t set) { for (unsigned i = 0; i < count; i++) if (list[i] == set) return 1; return 0; }

static struct { unsigned n; uint32_t mark; int32_t saved, reason; } m6;
static void m6_event(void *u, const struct ub_store_event *ev) {
 (void)u;
 if (ev->kind != UB_STORE_EV_DOMAIN_SETTLED) return;
 m6.n++; m6.mark = ev->u.settled.mark; m6.saved = ev->u.settled.saved; m6.reason = ev->u.settled.reason;
 CHECK(ub_engage_in_store_event());
}

int main(int argc, char **argv) {
 char path[512], stock[200], lock[200], exe[40], link_path[260];
 uint8_t *tool; long n; FILE *f; int lfd;
 struct ub_store_cfg cfg; static const uint32_t seven[] = {7};
 (void)argc;
 setvbuf(stdout, 0, _IONBF, 0);
 signal(SIGPIPE, SIG_IGN);
 /* the fake tool beside this binary */
 snprintf(path, sizeof path, "%s", argv[0]);
 { char *s = strrchr(path, '/'); snprintf(s ? s + 1 : path, sizeof path - (size_t)(s ? s + 1 - path : 0), "store_fake_ufs"); }
 if (!(f = fopen(path, "rb"))) { printf("engage_loop_test: no fake tool at %s\n", path); return 1; }
 fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
 tool = malloc((size_t)n); if (!tool || fread(tool, 1, (size_t)n, f) != (size_t)n) return 1; fclose(f);
 world();
 ub_store_root = W;
 unlink(UB_LOG_FILE); ub_log_open();
 /* this process is engage (the lock file) and apl_setting (the stock link), as in the bus tests */
 snprintf(stock, sizeof stock, "/tmp/engage-loop-stock"); snprintf(lock, sizeof lock, "/tmp/engage-loop.lock");
 snprintf(exe, sizeof exe, "/proc/%d/exe", (int)getpid());
 mkdir(stock, 0700);
 snprintf(link_path, sizeof link_path, "%s/apl_setting", stock); unlink(link_path); CHECK(!symlink(exe, link_path));
 { FILE *l = fopen(lock, "w"); if (l) { fprintf(l, "%d\n", (int)getpid()); fclose(l); } }
 lfd = open(lock, O_RDWR); CHECK(lfd >= 0 && !flock(lfd, LOCK_EX));
 ub_bus_stock_dir = stock; ub_bus_engage_lock = lock;
 CHECK(ub_bus_dirs_create() == 0);
 stick("sub/modules.cfg", "[remote]\nnetflix_key=nothing\n");
 stick("sub/ub820_menu.cfg", "# Written by the UB820 Helper menu\n[remote]\nnetflix_key=helper\n");

 /* S: the store with the bus */
 memset(&cfg, 0, sizeof cfg);
 cfg.firmware = 7; cfg.raw_firmwares = seven; cfg.raw_firmware_count = 1; cfg.write_firmwares = seven; cfg.write_firmware_count = 1;
 cfg.tool = tool; cfg.tool_size = (uint32_t)n;
 CHECK(ub_engage_test_open(&cfg) == 0);
 CHECK(log_count("USB stick store open: storage set 7, raw reads on, writes on") == 1 && log_count("store start: media ") == 1);
 CHECK(log_count("engage.sock served (6 ops, 4 topics)") == 1);
 CHECK(ub_engage_store() && ub_engage_write_enabled());

 /* C: the start-up read and the CONFIG view through the store */
 ub_config_load();
 CHECK(netflix == UB_SYS_NETFLIX_HELPER && ub_menu_known_at_start());
 CHECK(!log_count("start-up read not finished") && !log_count("done without the menu choices' file"));
 { struct ub_store_state_hdr st; ub_engage_status(&st); CHECK(st.media_state == UB_STORE_M_VERIFIED && st.media_gen); }
 /* E6: the media machine's steps, each logged once, in the documented shape */
 CHECK(log_count("store ring: seq=0 src=") == 1 && log_count(" -> verified mm=") >= 1);
 ub_sys_avail(UB_SYS_O_NETFLIX_KEY, 1);

 /* U8: SYSTEM + STORE_STATE, nothing else */
 { struct ub_bus_client_cfg cc;
   memset(&cc, 0, sizeof cc);
   cc.service = UB_BUS_SVC_ENGAGE; cc.role = UB_BUS_ROLE_SETTING; cc.server_role = UB_BUS_ROLE_ENGAGE;
   cc.topics = UB_ENGAGE_SUB_SYSTEM | UB_ENGAGE_SUB_STORE_STATE; cc.now = clock_ms;
   CHECK(ub_bus_client_open(&cl, &cc) == 0); }
 PUMP_UNTIL(link_ready && (topics_seen & UB_ENGAGE_SUB_SYSTEM) && (topics_seen & UB_ENGAGE_SUB_STORE_STATE), 3000);
 CHECK(link_ready && topics_seen == (UB_ENGAGE_SUB_SYSTEM | UB_ENGAGE_SUB_STORE_STATE));
 CHECK(opt(UB_SYS_O_NETFLIX_KEY) && opt(UB_SYS_O_NETFLIX_KEY)->avail && opt(UB_SYS_O_NETFLIX_KEY)->value == UB_SYS_NETFLIX_HELPER - UB_SYS_NETFLIX_STOCK);
 CHECK(snap.hdr.flags & UB_SYS_F_MENU_KNOWN);

 /* L1: a choice over the bus, applied, staged, flushed, settled, republished */
 { uint8_t body[UB_SYS_SET_OPTION_BYTES]; struct ub_sys_set_option so = {UB_SYS_O_NETFLIX_KEY, 0, 0};
   const struct ub_sys_option_rec *r; uint64_t t0;
   ub_sys_set_option_put(body, &so);
   CHECK(ub_bus_mutate(&cl, UB_SYS_SET_OPTION, body, sizeof body, 0, 5000, &mut.ticket) == 0);
   t0 = ub_now_ms();
   PUMP_UNTIL((r = opt(UB_SYS_O_NETFLIX_KEY)) && r->saved == UB_STORE_SAVED && r->saved_chg == r->chg && r->chg, 5000);
   r = opt(UB_SYS_O_NETFLIX_KEY);
   CHECK(mut.state == UB_BUS_M_DONE && !mut.result && sets == 1 && netflix == UB_SYS_NETFLIX_STOCK);
   CHECK(r && r->value == 0 && r->saved == UB_STORE_SAVED && r->saved_chg == r->chg && r->media_gen);
   CHECK(stick_has("sub/ub820_menu.cfg", "netflix_key=netflix\n") && stick_has("sub/ub820_menu.cfg", "# Written by the UB820 Helper menu"));
   CHECK(stick_has("sub/modules.cfg", "netflix_key=nothing\n"));                 /* only the domain's file */
   CHECK((uint64_t)ub_now_ms() - t0 < 5000); }

 /* L2: JOB_DONE's output exists inside the handler, and is gone after the next drain */
 { struct ub_store_job_spec sp; uint32_t id;
   memset(&sp, 0, sizeof sp);
   snprintf(l2.ram, sizeof l2.ram, UB_UFS_RAM_PREFIX "loop.l2");
   sp.kind = UB_STORE_J_READ; sp.run_count = 1; sp.op_count = 1;
   sp.ops[0].op = UB_UFS_OP_READ; sp.ops[0].stick = UB_UFS_STICK_PREFIX "sub/modules.cfg"; sp.ops[0].ram = l2.ram;
   l2.job.on_event = l2_event;
   CHECK(ub_engage_submit(&sp, &l2.job, &id) == 0);
   PUMP_UNTIL(l2.done, 4000);
   CHECK(l2.done && l2.cls == UB_UFS_DONE && l2.existed);
   ub_engage_idle(50);
   CHECK(access(l2.ram, F_OK) && errno == ENOENT); }

 ub_bus_client_close(&cl);
 ub_engage_bus_close();
 /* G: engage's own open. A player whose storage set is not known (set 0): both gates off */
 ub_storage_set_test_reset(); ub_storage_set_test_root = SS_ROOT "-none";
 CHECK(ub_engage_test_open_running(tool, (uint32_t)n) == 0 && ub_engage_store());
 CHECK(log_count("storage set 0 (none known): raw stick reads and writes stay off") == 1);
 CHECK(log_count("USB stick store open: storage set 0, raw reads off (mode r), writes off on this firmware") == 1);
 CHECK(!ub_engage_write_enabled());
 ub_engage_bus_close();
 /* a player equal to a set-1 row: the gates exactly as write_gate.h lists set 1 */
 { static const uint32_t raw[] = {UB_STORE_RAW_SETS(UB_STORE_GATE_ID) 0}, wr[] = {UB_STORE_WRITE_SETS(UB_STORE_GATE_ID) 0};
   int raw_on = listed(raw, UB_STORE_RAW_SET_COUNT, 1), write_on = raw_on && listed(wr, UB_STORE_WRITE_SET_COUNT, 1);
   char line[200];
   CHECK(raw_on);                                         /* set 1's raw entry (write_gate.h) */
   ss_player();
   ub_storage_set_test_reset(); ub_storage_set_test_root = SS_ROOT; ub_storage_set_test_rows = &ss_row; ub_storage_set_test_count = 1;
   CHECK(ub_engage_test_open_running(tool, (uint32_t)n) == 0 && ub_engage_store());
   CHECK(log_count("storage set 1: the 7 storage files and the kernel build id equal the test set 1 row") == 1);
   snprintf(line, sizeof line, "USB stick store open: storage set 1, raw reads on, writes %s", write_on ? "on" : "off on this firmware");
   CHECK(log_count(line) == 1);
   CHECK(ub_engage_write_enabled() == write_on);
   ub_engage_bus_close();
   ub_storage_set_test_reset(); ub_storage_set_test_root = 0; ub_storage_set_test_rows = 0; ub_storage_set_test_count = 0; }
 /* M6: a store that cannot open still settles every change, NOT_SAVED (W_NO_TOOL), by
  * engage's own fence in the next drain, outside the stage */
 { static const struct ub_store_domain dom = {6, UB_STORE_K_OVERLAY, 0, UB_UFS_STICK_PREFIX "sub/m6.cfg", 0, 0, 64, 0, 0, 0, 0, 0, 0, 0, 0};
   sh("chmod 0755 /tmp/.ub820/store");
   CHECK(ub_engage_test_open(&cfg) == 0 && !ub_engage_store() && log_count("the USB stick store is unavailable") == 1);
   CHECK(ub_engage_domain(&dom, m6_event) == 0);
   ub_engage_changed(6, UB_STORE_NOW);
   CHECK(!m6.n);                                        /* not inside the stage */
   ub_engage_idle(20);
   CHECK(m6.n == 1 && m6.mark == 0 && m6.saved == UB_STORE_NOT_SAVED && m6.reason == UB_STORE_W_NO_TOOL);
   ub_engage_idle(20); CHECK(m6.n == 1);                 /* once per change */
   ub_engage_bus_close(); }
 free(tool);
 sh("touch /tmp/fake/release");
 if (failures) { printf("engage_loop_test FAILED: %d\n", failures); return 1; }
 printf("engage_loop_test passed (store with the bus and its ring lines, start-up read and CONFIG view, SYSTEM+STORE_STATE topics, "
        "SET_OPTION staged/flushed/settled/republished, JOB_DONE outputs inside the handler only, engage's own open by storage set)\n");
 return 0;
}
