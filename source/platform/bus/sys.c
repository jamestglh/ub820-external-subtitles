/* The bus's system layer: time, text without division, the log sink, the directories,
 * process incarnations (/proc/<pid>/stat starttime) and the role rules every endpoint
 * authenticates its peers with.
 *
 * Role rules (each read between two starttime reads of the same pid, which must agree):
 *   ENGAGE   the pid written in the engage singleton lock file
 *   BDPLAY, DISPSRV, SETTING, MGR
 *            /proc/<pid>/exe has the (st_dev, st_ino) of the stock executable in
 *            /usr/dtvrec/bin; inodes do not depend on how that path is mounted or linked
 *   CTL      /proc/<pid>/exe is engage's executable (/proc/<engage pid>/exe) and pid != engage
 * A peer gets the set of roles whose rule it meets; the stock executables are distinct files,
 * so in a player the set holds at most one of them. Root is trusted: the rules separate
 * stale and wrong processes and name squatters, not a hostile root.
 */
#include "platform/bus/sys.h"
#include "platform/bus/setup.h"
#include "generated/bus_build_id.h"
#include <sys/stat.h>

#if defined(UB_HOST_TEST) || defined(UB_BUS_TEST_PATHS)
const char *ub_bus_stock_dir = "/usr/dtvrec/bin";
const char *ub_bus_engage_lock = UB_BUS_ENGAGE_LOCK;
#endif
#ifdef UB_HOST_TEST
#include <stdlib.h>
struct ub_bus_test_hooks ub_bus_test;
void ub_bus_owner_check(uintptr_t owner, const char *what) {
 if (owner == (uintptr_t)pthread_self()) return;
 if (ub_bus_test.defect) ub_bus_test.defect(what);
 else abort();
}
#endif

uint32_t ub_bus_build_id(void) {
#ifdef UB_HOST_TEST
 if (ub_bus_test.build_id) return ub_bus_test.build_id;
#endif
 return UB_BUS_BUILD_ID;
}

uint64_t ub_bus_mono_ms(void) {
 struct ub_ktime32 t;
 if (ub_k_clock_gettime(1 /* CLOCK_MONOTONIC */, &t)) return 0;
 /* nsec / 1e6, exact for 0 <= nsec < 1e9, by the reciprocal */
 return (uint64_t)(uint32_t)t.sec * 1000u + (((uint64_t)(uint32_t)t.nsec * 1125899907ull) >> 50);
}

char *ub_bus_dec32(char *out, uint32_t v) {
 char d[10]; unsigned n = 0;
 do { uint32_t q = (uint32_t)(((uint64_t)v * 0xcccccccdull) >> 35); d[n++] = (char)('0' + (v - q * 10u)); v = q; } while (v);
 while (n) *out++ = d[--n];
 *out = 0; return out;
}
char *ub_bus_dec64(char *out, uint64_t v) {
 static const uint64_t p10[20] = {10000000000000000000ull, 1000000000000000000ull, 100000000000000000ull,
  10000000000000000ull, 1000000000000000ull, 100000000000000ull, 10000000000000ull, 1000000000000ull,
  100000000000ull, 10000000000ull, 1000000000ull, 100000000ull, 10000000ull, 1000000ull, 100000ull,
  10000ull, 1000ull, 100ull, 10ull, 1ull};
 int started = 0;
 for (unsigned i = 0; i < 20u; i++) {
  char digit = '0';
  while (v >= p10[i]) { v -= p10[i]; digit++; }
  if (digit != '0' || started || i == 19u) { *out++ = digit; started = 1; }
 }
 *out = 0; return out;
}
char *ub_bus_hex32(char *out, uint32_t v, unsigned digits) {
 static const char hex[] = "0123456789abcdef";
 for (unsigned i = digits; i; i--) *out++ = hex[(v >> (4u * (i - 1u))) & 15u];
 *out = 0; return out;
}
char *ub_bus_cat(char *out, char *end, const char *s) {
 while (*s && out + 1 < end) *out++ = *s++;
 if (out < end) *out = 0;
 return out;
}

static void (*log_sink)(void *ctx, const char *line);
static void *log_ctx;
void ub_bus_set_log(void (*sink)(void *ctx, const char *line), void *ctx) { log_sink = sink; log_ctx = ctx; }
void ub_bus_log(const char *fmt, uint32_t a, uint32_t b, uint32_t c) {
 char line[200], *o = line, *end = line + sizeof line - 12;
 uint32_t args[3] = {a, b, c}; unsigned used = 0;
 if (!log_sink) return;
 o = ub_bus_cat(o, end, "bus: ");
 for (const char *f = fmt; *f && o < end; f++) {
  if (f[0] == '%' && (f[1] == 'u' || f[1] == 'd' || f[1] == 'x') && used < 3u) {
   uint32_t v = args[used++];
   if (f[1] == 'x') { *o++ = '0'; *o++ = 'x'; o = ub_bus_hex32(o, v, 8); }
   else if (f[1] == 'd' && (int32_t)v < 0) { *o++ = '-'; o = ub_bus_dec32(o, (uint32_t)-(int64_t)(int32_t)v); }
   else o = ub_bus_dec32(o, v);
   f++;
  } else *o++ = *f;
 }
 *o = 0;
 log_sink(log_ctx, line);
}

int ub_bus_dir_ok(const char *path) {
 struct ub_kstat64 k;
 int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC), ok;
 if (fd < 0) return 0;
 ok = !ub_k_fstat(fd, &k) && S_ISDIR(k.mode) && k.uid == (uint32_t)geteuid() && (k.mode & 07777u) == 0700u;
 close(fd);
 return ok;
}
int ub_bus_file_ok(int fd, int64_t size) {
 struct ub_kstat64 k;
 return !ub_k_fstat(fd, &k) && S_ISREG(k.mode) && k.uid == (uint32_t)geteuid() && (k.mode & 07777u) == 0600u &&
        (size < 0 || k.size == size);
}

void ub_bus_proc_path(char out[40], uint32_t pid, const char *leaf) {
 char *o = ub_bus_cat(out, out + 40, "/proc/");
 o = ub_bus_dec32(o, pid);
 o = ub_bus_cat(o, out + 40, "/");
 ub_bus_cat(o, out + 40, leaf);
}

/* /proc/<pid>/stat text (buf[got] == 0; eof: the file was read whole): 0 and *birth (field 22,
 * starttime) for a live process, 1 for a dead one (X, or a zombie whose thread count says no
 * other thread runs), -1 when the text does not hold both fields complete. */
int ub_bus_stat_parse(const char *buf, size_t got, int eof, uint64_t *birth) {
 const char *p = 0;
 for (size_t i = 0; i < got; i++) if (buf[i] == ')') p = buf + i;
 if (!p || (size_t)(buf + got - p) <= 3u || p[1] != ' ' || p[3] != ' ') return -1;
 char state = p[2];
 if (state == 'X' || state == 'x') return 1;
 p += 3;   /* at the space before field 4; num_threads is field 20, starttime field 22 */
 uint64_t threads = 0, v = 0;
 for (unsigned field = 4; field <= 22u; field++) {
  if (*p != ' ') return -1;
  p++;
  if (field == 20u || field == 22u) {
   const char *start = p; uint64_t x = 0;
   while (*p >= '0' && *p <= '9') { if (x > 0x0ccccccccccccccbull) return -1; x = x * 10u + (uint64_t)(*p - '0'); p++; }
   /* the whole field: a delimiter after it, or the end of a file read whole; no overflow */
   if (p == start || (*p != ' ' && *p != '\n' && !(*p == 0 && eof))) return -1;
   if (field == 20u) threads = x; else v = x;
   continue;
  }
  while (*p && *p != ' ') p++;
 }
 /* a zombie thread-group leader whose other threads still run is a live process */
 if (state == 'Z' && threads <= 1u) return 1;
 *birth = v;
 return 0;
}
int ub_bus_proc_birth(uint32_t pid, uint64_t *birth) {
 char path[40], buf[1024];
 ssize_t n, got = 0;
 int fd, eof = 0;
#ifdef UB_HOST_TEST
 if (ub_bus_test.proc_birth) { int r = ub_bus_test.proc_birth(pid, birth); if (r != 2) return r; }
#endif
 if (!pid || pid > 0x3fffffffu) return 1;
 ub_bus_proc_path(path, pid, "stat");
 fd = open(path, O_RDONLY | O_CLOEXEC);
 if (fd < 0) return errno == ENOENT || errno == ESRCH ? 1 : -1;
 while (got < (ssize_t)sizeof buf - 1) {
  n = read(fd, buf + got, sizeof buf - 1 - (size_t)got);
  if (n < 0 && errno == EINTR) continue;
  if (n < 0) { int e = errno; close(fd); return e == ESRCH ? 1 : -1; }
  if (!n) { eof = 1; break; }
  got += n;
 }
 close(fd);
 buf[got] = 0;
 return ub_bus_stat_parse(buf, (size_t)got, eof, birth);
}

/* The pid in engage's singleton lock file, while engage holds the lock: a file left behind by
 * a dead engage (its flock free) names nobody, whoever has that pid now. */
static uint32_t engage_pid(void) {
 char buf[24]; ssize_t n; uint32_t v = 0; unsigned i = 0;
 struct ub_kstat64 k;
 int fd = open(UB_BUS_ENGAGE_LOCK_PATH, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
 if (fd < 0) return 0;
 if (ub_k_fstat(fd, &k) || !S_ISREG(k.mode)) { close(fd); return 0; }
 /* a shared lock granted: nobody holds it, no engage; any error but contention: unknown */
 if (!flock(fd, LOCK_SH | LOCK_NB) || (errno != EWOULDBLOCK && errno != EAGAIN)) { close(fd); return 0; }
 do n = read(fd, buf, sizeof buf - 1); while (n < 0 && errno == EINTR);
 close(fd);
 if (n <= 0) return 0;
 while (i < (unsigned)n && buf[i] >= '0' && buf[i] <= '9' && v < 0x10000000u) v = v * 10u + (uint32_t)(buf[i++] - '0');
 return i && (i == (unsigned)n || buf[i] == '\n' || buf[i] == ' ') ? v : 0;
}
static int same_file(const struct ub_kstat64 *a, const char *path) {
 struct ub_kstat64 b;
 return !ub_k_stat(path, &b) && a->dev == b.dev && a->ino == b.ino;
}
static const char *const stock_names[UB_BUS_ROLE_CTL] = {
 [UB_BUS_ROLE_BDPLAY] = "apl_meda_bdplay", [UB_BUS_ROLE_DISPSRV] = "apl_dispsrv",
 [UB_BUS_ROLE_SETTING] = "apl_setting", [UB_BUS_ROLE_MGR] = "apl_mgr"};
uint32_t ub_bus_pid_roles(uint32_t pid, uint32_t uid, uint64_t *birth) {
 uint64_t b1, b2; uint32_t roles = 0, engage;
 struct ub_kstat64 exe;
 char path[40], stock[160];
 if (!pid || uid != (uint32_t)geteuid()) return 0;
 if (ub_bus_proc_birth(pid, &b1) != 0) return 0;
 engage = engage_pid();
 if (engage && pid == engage) roles |= UB_BUS_ROLE_BIT(UB_BUS_ROLE_ENGAGE);
 ub_bus_proc_path(path, pid, "exe");
 if (!ub_k_stat(path, &exe)) {
  for (uint32_t r = UB_BUS_ROLE_BDPLAY; r <= UB_BUS_ROLE_MGR; r++) {
   char *o = ub_bus_cat(stock, stock + sizeof stock, UB_BUS_STOCK_DIR);
   o = ub_bus_cat(o, stock + sizeof stock, "/");
   ub_bus_cat(o, stock + sizeof stock, stock_names[r]);
   if (same_file(&exe, stock)) roles |= UB_BUS_ROLE_BIT(r);
  }
  if (engage && pid != engage) {
   ub_bus_proc_path(path, engage, "exe");
   if (same_file(&exe, path)) roles |= UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL);
  }
 }
 if (ub_bus_proc_birth(pid, &b2) != 0 || b2 != b1) return 0;
 *birth = b1;
 return roles;
}
uint32_t ub_bus_role_first(uint32_t roles) {
 for (uint32_t r = UB_BUS_ROLE_ENGAGE; r <= UB_BUS_ROLE_CTL; r++) if (roles & UB_BUS_ROLE_BIT(r)) return r;
 return UB_BUS_ROLE_NONE;
}
const char *ub_bus_role_name(uint32_t role) {
 static const char *const names[] = {"none", "engage", "bdplay", "dispsrv", "setting", "mgr", "ctl"};
 return role <= UB_BUS_ROLE_CTL ? names[role] : "none";
}
