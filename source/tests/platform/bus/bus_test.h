/* Shared harness of the bus tests (host with sanitizers, ARM under qemu-arm).
 *
 * Every test binary is built with -DUB_HOST_TEST and -DUB_BUS_ROOT=<a private directory of the
 * run>. bus_test_setup() creates the bus directories (0700) and a "stock" directory in which
 * every stock executable name is a symbolic link to /proc/<this pid>/exe (so to this very test
 * binary on the host, and to the emulator under qemu-arm, whose children are the emulator
 * too), and writes this process's pid into a private engage lock file. In one process the test therefore meets
 * every role rule but CTL; a forked child meets every rule but ENGAGE and, since it runs the
 * engage executable (this binary) under another pid, CTL as well. A test that needs a peer
 * that meets no rule points a stock name elsewhere.
 *
 * Nothing waits on time: the bus takes a fake clock (bus_now), and interleavings are forced by
 * driving *_dispatch and *_tick by hand over real AF_UNIX sockets. Children report over pipes
 * and are waited for with waitpid.
 */
#ifndef UB_BUS_TEST_H
#define UB_BUS_TEST_H
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <sys/file.h>
#include <unistd.h>
#include "platform/bus/bus.h"
#include "platform/bus/sys.h"
#include "platform/bus/setup.h"

static int bus_test_failures;
static const char *bus_test_case = "";
#define CHECK(cond) do { if (!(cond)) { bus_test_failures++; \
 printf("FAIL %s:%d [%s] %s\n", __FILE__, __LINE__, bus_test_case, #cond); fflush(stdout); } } while (0)
#define CASE(name) ((void)(bus_test_case = (name)), (void)(getenv("UB_BUS_TEST_VERBOSE") ? printf("  case %s\n", bus_test_case) : 0))

/* the fake clock every endpoint of a test reads */
static uint64_t bus_clock = 100000;
static uint64_t bus_now(void *ctx) { (void)ctx; return bus_clock; }

/* log lines the bus wrote, for tests that count them */
static unsigned bus_log_count;
static char bus_log_last[256];
static void bus_log_sink(void *ctx, const char *line) {
 (void)ctx; bus_log_count++;
 snprintf(bus_log_last, sizeof bus_log_last, "%s", line);
 if (getenv("UB_BUS_TEST_VERBOSE")) printf("  log: %s\n", line);
}
static unsigned bus_defects;
static char bus_defect_last[128];
static void bus_defect(const char *what) { bus_defects++; snprintf(bus_defect_last, sizeof bus_defect_last, "%s", what); }

static char bus_test_dir[200], bus_stock_dir[256], bus_lock_path[256], bus_self_exe[512];

static void bus_rm_tree(const char *path) {
 DIR *d = opendir(path); struct dirent *e; char p[512];
 if (!d) { unlink(path); return; }
 while ((e = readdir(d))) {
  if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
  snprintf(p, sizeof p, "%s/%s", path, e->d_name);
  struct stat st;
  if (!lstat(p, &st) && S_ISDIR(st.st_mode)) bus_rm_tree(p); else unlink(p);
 }
 closedir(d); rmdir(path);
}
/* point one stock name at a file (this process's executable when target is 0) */
static void bus_stock_link(const char *name, const char *target) {
 char p[400];
 snprintf(p, sizeof p, "%s/%s", bus_stock_dir, name);
 unlink(p);
 if (symlink(target ? target : bus_self_exe, p)) { perror("symlink"); exit(2); }
}
/* the engage singleton lock as the supervisor keeps it: held (flock) for the test's life by
 * one descriptor, its content the engage pid; held = 0 lets it go (a dead engage's file) */
static int bus_lock_fd = -1;
static void bus_engage_lock_held(int held) {
 if (held && bus_lock_fd < 0) {
  bus_lock_fd = open(bus_lock_path, O_CREAT | O_RDWR, 0600);
  if (bus_lock_fd < 0 || flock(bus_lock_fd, LOCK_EX | LOCK_NB)) { perror("engage lock"); exit(2); }
 } else if (!held && bus_lock_fd >= 0) { close(bus_lock_fd); bus_lock_fd = -1; }
}
static void bus_write_engage_lock(pid_t pid) {
 char line[24]; int n = snprintf(line, sizeof line, "%d\n", (int)pid);
 int fd = open(bus_lock_path, O_CREAT | O_WRONLY | O_TRUNC, 0600);
 if (fd < 0 || write(fd, line, (size_t)n) != n) { perror("engage lock"); exit(2); }
 close(fd);
 bus_engage_lock_held(1);
}
static void bus_test_setup(void) {
 setvbuf(stdout, 0, _IOLBF, 0);
 snprintf(bus_self_exe, sizeof bus_self_exe, "/proc/%d/exe", (int)getpid());
 /* UB_BUS_ROOT is <run dir>/<name>; the stock directory and the lock live next to it */
 snprintf(bus_test_dir, sizeof bus_test_dir, "%s", UB_BUS_ROOT);
 bus_rm_tree(UB_BUS_ROOT);
 snprintf(bus_stock_dir, sizeof bus_stock_dir, "%s.stock", UB_BUS_ROOT);
 snprintf(bus_lock_path, sizeof bus_lock_path, "%s.engage.lock", UB_BUS_ROOT);
 bus_rm_tree(bus_stock_dir);
 if (mkdir(UB_BUS_ROOT, 0700) || mkdir(UB_BUS_RUN_DIR, 0700) || mkdir(UB_BUS_ROOT "/blob", 0700) || mkdir(bus_stock_dir, 0700)) {
  perror("bus directories"); exit(2);
 }
 chmod(UB_BUS_ROOT, 0700); chmod(UB_BUS_RUN_DIR, 0700); chmod(UB_BUS_ROOT "/blob", 0700);
 bus_stock_link("apl_meda_bdplay", 0); bus_stock_link("apl_dispsrv", 0);
 bus_stock_link("apl_setting", 0); bus_stock_link("apl_mgr", 0);
 ub_bus_stock_dir = bus_stock_dir;
 ub_bus_engage_lock = bus_lock_path;
 bus_write_engage_lock(getpid());
 ub_bus_set_log(bus_log_sink, 0);
 uint64_t birth;
 uint32_t roles = ub_bus_pid_roles((uint32_t)getpid(), (uint32_t)geteuid(), &birth);
 if (roles != (UB_BUS_ROLE_BIT(UB_BUS_ROLE_ENGAGE) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV) |
               UB_BUS_ROLE_BIT(UB_BUS_ROLE_SETTING) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_MGR))) {
  printf("bus test setup FAILED: this process meets the roles 0x%x\n", roles); exit(2);
 }
 ub_bus_test.defect = bus_defect;
 umask(022);
}
/* the number of open descriptors of this process */
static int bus_fd_count(void) {
 DIR *d = opendir("/proc/self/fd"); int n = 0;
 if (!d) return -1;
 while (readdir(d)) n++;
 closedir(d);
 return n - 3;   /* ".", ".." and the directory's own descriptor */
}
/* a child that runs fn and exits with its result; the parent gets its pid */
static pid_t bus_fork(int (*fn)(void *), void *arg) {
 fflush(stdout);
 pid_t p = fork();
 if (p < 0) { perror("fork"); exit(2); }
 if (!p) _exit(fn(arg));
 return p;
}
static int bus_wait(pid_t p) {
 int st;
 while (waitpid(p, &st, 0) < 0) if (errno != EINTR) return -1;
 return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}
/* one byte over a pipe: the children's barrier */
static void bus_signal(int fd) { char c = 1; while (write(fd, &c, 1) < 0 && errno == EINTR) {} }
static int bus_await(int fd) { char c; ssize_t r; do r = read(fd, &c, 1); while (r < 0 && errno == EINTR); return r == 1 ? 0 : -1; }
static int bus_test_end(const char *name, const char *what) {
 if (bus_test_failures) printf("%s FAILED (%d checks)\n", name, bus_test_failures);
 else printf("%s passed (%s)\n", name, what);
 return bus_test_failures != 0;
}
#endif
