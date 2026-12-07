/* engage's reap of the blob lane (blob.h): at its start and on its 1 s tick, the documents and
 * temporaries of every publisher incarnation ub_bus_proc_birth() confirms gone (no process,
 * a zombie, or the pid reused by another birth) are removed. An inconclusive read keeps
 * them for the next tick; nothing is ever removed by age. engage only: no payload links it. */
#include "platform/bus/sys.h"
#include "platform/bus/blob.h"

/* "<pid>.<birth32>.<64 hex>" or ".tmp-<pid>.<birth32>-<n>": 1 and the incarnation, or 0 */
static uint32_t dec(const char **p, int *ok) {
 uint64_t v = 0; unsigned n = 0;
 while (**p >= '0' && **p <= '9') { v = v * 10u + (uint64_t)(*(*p)++ - '0'); if (++n > 10u || v > 0xffffffffull) *ok = 0; }
 if (!n) *ok = 0;
 return (uint32_t)v;
}
static int parse(const char *name, uint32_t *pid, uint32_t *birth32) {
 int ok = 1, tmp = !strncmp(name, ".tmp-", 5);
 const char *p = tmp ? name + 5 : name;
 *pid = dec(&p, &ok);
 if (*p++ != '.') return 0;
 *birth32 = dec(&p, &ok);
 if (tmp) { if (*p++ != '-') return 0; dec(&p, &ok); return ok && !*p; }
 if (*p++ != '.') return 0;
 for (unsigned i = 0; i < 64u; i++, p++)
  if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return 0;
 return ok && !*p;
}
void ub_bus_blob_reap(void) {
 uint8_t buf[2048] __attribute__((aligned(8)));
 long n;
 int dir;
 if (!ub_bus_dir_ok(UB_BUS_ROOT) || !ub_bus_dir_ok(UB_BUS_BLOB_DIR)) return;
 dir = open(UB_BUS_BLOB_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
 if (dir < 0) return;
 while ((n = ub_k_getdents64(dir, buf, sizeof buf)) > 0) {
  for (long off = 0; off + 19 < n;) {
   uint16_t reclen = ub_bus_get16(buf + off + 16);
   const char *name = (const char *)buf + off + 19;
   uint32_t pid, birth32; uint64_t birth;
   if (reclen < 20u || off + reclen > n) break;
   if (!memchr(name, 0, reclen - 19u)) break;   /* the name ends inside its record */
   off += reclen;
   if (!parse(name, &pid, &birth32)) continue;
   int r = ub_bus_proc_birth(pid, &birth);
   if (r < 0 || (r == 0 && (uint32_t)birth == birth32)) continue;   /* alive, or not known: kept */
   unlinkat(dir, name, 0);
  }
 }
 close(dir);
}
