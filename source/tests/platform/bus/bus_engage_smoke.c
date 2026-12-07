/* The bus in engage's flavour (static glibc 2.39, 64-bit time, platform/os/linux44.c), run under
 * qemu-arm -strace by the job bus_payload_arm (G1): the server, the one-shot report, the blob
 * lane with its reaper and engage ctl, so linux44_check sees them linked and the trace sees
 * them run. Built with UB_BUS_TEST_PATHS: the stock executables are links in a private
 * directory, as in every bus test.
 *   bus_engage_smoke <work dir>        the smoke run; prints "bus_engage_smoke passed"
 *   bus_engage_smoke ctl ...           engage ctl */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/file.h>
#include "platform/bus/bus.h"
#include "platform/bus/blob.h"
#include "platform/bus/setup.h"
#include "platform/bus/sys.h"

static int reports;
static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

int main(int argc, char **argv) {
 static struct ub_bus_server srv;
 static const struct ub_bus_op ops[] = {{0x0130, UB_BUS_K_REPORT, 0, 0, 16, 1u << UB_BUS_ROLE_MGR, 0}};
 char stock[200], lock[200], exe[40], link[260];
 if (argc > 1 && !strcmp(argv[1], "ctl")) return ub_bus_ctl_main(argc, argv);
 if (argc < 2) return 2;
 snprintf(stock, sizeof stock, "%s/stock", argv[1]); snprintf(lock, sizeof lock, "%s/engage.lock", argv[1]);
 snprintf(exe, sizeof exe, "/proc/%d/exe", (int)getpid());
 mkdir(stock, 0700);
 snprintf(link, sizeof link, "%s/apl_mgr", stock); unlink(link); CHECK(!symlink(exe, link));
 FILE *f = fopen(lock, "w"); if (f) { fprintf(f, "%d\n", (int)getpid()); fclose(f); }
 int lfd = open(lock, O_RDWR); CHECK(lfd >= 0 && !flock(lfd, LOCK_EX));
 ub_bus_stock_dir = stock; ub_bus_engage_lock = lock;
 CHECK(ub_bus_dirs_create() == 0);
 struct ub_bus_server_cfg cfg; memset(&cfg, 0, sizeof cfg);
 cfg.service = UB_BUS_SVC_ENGAGE; cfg.role = UB_BUS_ROLE_ENGAGE; cfg.sessions_max = 16; cfg.ops = ops; cfg.op_count = 1;
 CHECK(ub_bus_server_open(&srv, &cfg) == 0);
 CHECK(ub_bus_report(UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_MGR, UB_BUS_ROLE_ENGAGE, 0x0130, "smoke", 5) == 0);
 for (int i = 0; i < 16 && !reports; i++) {
  struct ub_bus_watch w[UB_BUS_WATCH_MAX]; struct pollfd p[UB_BUS_WATCH_MAX]; unsigned n = ub_bus_server_watch(&srv, w, UB_BUS_WATCH_MAX);
  for (unsigned k = 0; k < n; k++) { p[k].fd = w[k].fd; p[k].events = w[k].events; p[k].revents = 0; }
  if (poll(p, n, 1000) > 0) for (unsigned k = 0; k < n; k++) if (p[k].revents) ub_bus_server_dispatch(&srv, p[k].fd, p[k].revents);
  ub_bus_server_tick(&srv);
  struct ub_bus_server_event ev;
  while (ub_bus_server_next(&srv, &ev)) reports += ev.kind == UB_BUS_SEV_REQUEST;
 }
 CHECK(reports == 1);
 static unsigned char doc[3000], back[3000];
 struct ub_bus_blob_ref r; struct ub_bus_peer me = {UB_BUS_ROLE_ENGAGE, (uint32_t)getpid(), 0};
 ub_bus_proc_birth(me.pid, &me.birth);
 for (unsigned i = 0; i < sizeof doc; i++) doc[i] = (unsigned char)i;
 CHECK(ub_bus_blob_put(doc, sizeof doc, &r) == 0 && ub_bus_blob_get(&me, &r, back, sizeof back) == (int32_t)sizeof doc);
 ub_bus_blob_reap();   /* this incarnation lives: kept */
 CHECK(ub_bus_blob_get(&me, &r, back, sizeof back) == (int32_t)sizeof doc);
 ub_bus_blob_drop(&r);
 ub_bus_server_close(&srv);
 printf("bus_engage_smoke %s (server, report, blob put/get/reap/drop)\n", failures ? "FAILED" : "passed");
 return failures != 0;
}
