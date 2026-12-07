/* The sysfs part of the kernel-side identity; see ident.h.
 *
 * Built into engage (static glibc) and into the ufs tool, which links the player's libc 2.20
 * without its headers: there the few calls are declared here (UB_UFS_TOOL). Nothing here opens
 * /dev/sdX: raw reads live only in the tool (tools/ufs/ufs3_disk.c). */
#if defined(UB_UFS_TOOL) && !defined(UB_HOST_TEST)
typedef long ub_ssize;
extern int open(const char *path, int flags, ...);
extern int close(int fd);
extern ub_ssize read(int fd, void *buf, unsigned long n);
extern ub_ssize readlink(const char *path, char *buf, unsigned long n);
extern int *__errno_location(void);
#define UB_O_RDONLY  0
#define UB_O_CLOEXEC 0x80000      /* ARM */
#define UB_ERRNO     (*__errno_location())
#define UB_ENOENT    2
#else
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
typedef ssize_t ub_ssize;
#define UB_O_RDONLY  O_RDONLY
#define UB_O_CLOEXEC O_CLOEXEC
#define UB_ERRNO     errno
#define UB_ENOENT    ENOENT
#endif
#include "platform/store/ident.h"

/* out = root + a + letter + b; -1 if it does not fit. */
static int join(char *out, unsigned cap, const char *root, const char *a, char letter, const char *b) {
 unsigned n = 0, i;
 const char *p[3] = {root, a, b};
 for (i = 0; i < 3; i++) {
  for (const char *c = p[i]; *c; c++) { if (n + 2 >= cap) return -1; out[n++] = *c; }
  if (i == 1) out[n++] = letter;
 }
 out[n] = 0;
 return 0;
}
/* A decimal number from a small file (sysfs size). 0 ok. */
static int read_number(const char *path, uint64_t *v) {
 char buf[32];
 int fd = open(path, UB_O_RDONLY | UB_O_CLOEXEC);
 ub_ssize n;
 uint64_t x = 0;
 int digits = 0;
 if (fd < 0) return -1;
 n = read(fd, buf, sizeof buf - 1);
 close(fd);
 if (n <= 0) return -1;
 for (ub_ssize i = 0; i < n && buf[i] >= '0' && buf[i] <= '9'; i++) {
  if (x > 0x0FFFFFFFFFFFFFFFull) return -1;
  x = x * 10u + (uint64_t)(buf[i] - '0');
  digits++;
 }
 if (!digits) return -1;
 *v = x;
 return 0;
}
/* The host number H of a link ".../H:C:T:L". 0 parsed. */
static int host_of(const char *link, unsigned n, uint32_t *h) {
 unsigned i = n, digits = 0;
 uint32_t x = 0;
 while (i && link[i - 1] != '/') i--;
 for (; i < n && link[i] >= '0' && link[i] <= '9'; i++) {
  if (x > 0x0FFFFFFFu) return -1;
  x = x * 10u + (uint32_t)(link[i] - '0');
  digits++;
 }
 if (!digits || i >= n || link[i] != ':') return -1;
 *h = x;
 return 0;
}

int ub_ident_sysfs(const char *root, struct ub_ufs_media *m) {
 char path[160], link[256];
 unsigned disks = 0, disk = 0, link_n = 0;
 uint8_t *z = (uint8_t *)m;
 for (unsigned i = 0; i < sizeof *m; i++) z[i] = 0;
 m->version = 3;
 for (unsigned d = 0; d < 5; d++) {
  char l[256];
  ub_ssize n;
  if (join(path, sizeof path, root, "/sys/block/sd", (char)('a' + d), "/device")) return UB_IDENT_UNREADABLE;
  n = readlink(path, l, sizeof l - 1);
  if (n < 0 && UB_ERRNO == UB_ENOENT) continue;            /* no such disk */
  if (n <= 0) return UB_IDENT_UNREADABLE;                  /* another failure or an empty link: fail-closed */
  disks++;
  disk = d;
  link_n = (unsigned)n;
  for (unsigned i = 0; i < link_n; i++) link[i] = l[i];
 }
 if (!disks) return UB_IDENT_NONE;
 if (disks > 1) return UB_IDENT_AMBIGUOUS;
 m->disk = (uint8_t)disk;
 if (!host_of(link, link_n, &m->host_no)) m->flags |= UB_UFS_ID_HOST;
 if (join(path, sizeof path, root, "/sys/block/sd", (char)('a' + disk), "/size") ||
     read_number(path, &m->disk_sectors) || !m->disk_sectors || m->disk_sectors > (1ull << 54)) {
  /* (2^54 sectors = 8 EiB: any real disk; it keeps every byte offset below 2^63 for pread64) */
  m->disk_sectors = 0;
  return UB_IDENT_UNREADABLE;
 }
 return UB_IDENT_READABLE;
}
/* Same sysfs part: disk, host number (and whether it parsed), size. */
int ub_ident_sysfs_same(const struct ub_ufs_media *a, const struct ub_ufs_media *b) {
 return a->disk == b->disk && (a->flags & UB_UFS_ID_HOST) == (b->flags & UB_UFS_ID_HOST) && a->host_no == b->host_no &&
        a->disk_sectors == b->disk_sectors;
}
