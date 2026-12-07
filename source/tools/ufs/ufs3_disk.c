/* Raw reads of the stick's disk for the ufs tool; see ufs3_disk.h.
 *
 * Linked only into the tool, which binds the player's libc 2.20 without its headers: the few
 * calls are declared here (host tests use the host's headers). */
#if !defined(UB_HOST_TEST)
typedef long ub_ssize;
extern int open(const char *path, int flags, ...);
extern int close(int fd);
extern ub_ssize pread64(int fd, void *buf, unsigned long n, long long off);
extern int *__errno_location(void);
#define UB_EINTR 4
#define UB_O_RDONLY  0
#define UB_O_CLOEXEC 0x80000      /* ARM */
#define UB_O_DIRECT  0x10000      /* ARM */
#else
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
typedef ssize_t ub_ssize;
#define UB_EINTR EINTR
#define UB_O_RDONLY  O_RDONLY
#define UB_O_CLOEXEC O_CLOEXEC
#define UB_O_DIRECT  0            /* the test's disk images are regular files on tmpfs */
#endif
#include "platform/store/ident.h"
#include "tools/ufs/ufs3_disk.h"

/* One 512-byte sector through an aligned 4 KiB read of the containing block, so O_DIRECT works
 * for 512- and 4096-byte logical blocks alike. Sizes beyond 2^54 sectors are refused by the
 * sysfs reader, so every byte offset stays below 2^63.
 * The read must return the whole block, or exactly the bytes up to the disk's end (the kernel's
 * blkdev_read_iter truncates there), which then hold the sector; any other short
 * read is an error, and there is no second read. EINTR is the only retry. */
static uint8_t raw_block[4096] __attribute__((aligned(4096)));
#define RAW_SECTORS_MAX (1ull << 54)                         /* the sysfs reader's bound: byte offsets < 2^63 */
#ifdef UB_HOST_TEST
int ufs3_raw_fail_lba = -1;                                  /* tests: the sector whose read fails once */
long long ufs3_raw_short_at = -1;                            /* tests: the block read at this offset comes back short, once */
int ufs3_raw_eintr = 0;                                      /* tests: this many reads fail EINTR first */
unsigned ufs3_raw_preads;                                    /* tests: reads issued */
#endif
static ub_ssize pread_retry(int fd, void *b, unsigned long n, long long off) {
 ub_ssize got;
 do {
#ifdef UB_HOST_TEST
  ufs3_raw_preads++;
  if (ufs3_raw_fail_lba >= 0 && off <= (long long)ufs3_raw_fail_lba * 512 && (long long)ufs3_raw_fail_lba * 512 < off + (long long)n) {
   ufs3_raw_fail_lba = -1;
   return -1;
  }
  if (ufs3_raw_eintr > 0) { ufs3_raw_eintr--; *__errno_location() = UB_EINTR; got = -1; continue; }
  if (ufs3_raw_short_at >= 0 && off == ufs3_raw_short_at) { ufs3_raw_short_at = -1; n = 1024; }
#endif
  got = pread64(fd, b, n, off);
 } while (got < 0 && *__errno_location() == UB_EINTR);
 return got;
}
static int raw_read(void *ctx, uint64_t lba, uint32_t count, uint8_t *buf) {
 struct ufs3_raw *r = ctx;
 uint64_t end = r->sectors << 9;
 if (lba >= r->sectors || count > r->sectors - lba) return -1;  /* the whole range, by subtraction */
 for (uint32_t k = 0; k < count; k++) {
  uint64_t at = (lba + k) << 9, base = at & ~4095ull;
  ub_ssize got = pread_retry(r->fd, raw_block, 4096, (long long)base);
  if (got < 0) return -1;                                    /* an error is an error */
  if ((uint64_t)got != 4096u && base + (uint64_t)got != end) return -1;   /* short, not at the disk's end */
  if ((uint64_t)got < at - base + 512u) return -1;           /* the sector was not delivered */
  for (unsigned i = 0; i < 512u; i++) buf[k * 512u + i] = raw_block[at - base + i];
 }
 return 0;
}
int ufs3_raw_open(const char *root, unsigned disk, uint64_t sectors, struct ufs3_raw *r) {
 char path[160];
 unsigned n = 0;
 r->fd = -1;
 if (disk > 4 || !sectors || sectors > RAW_SECTORS_MAX) return -1;
 for (const char *c = root; *c; c++) { if (n + 16 >= sizeof path) return -1; path[n++] = *c; }
 for (const char *c = "/dev/sd"; *c; c++) path[n++] = *c;
 path[n++] = (char)('a' + disk);
 path[n] = 0;
 r->fd = open(path, UB_O_RDONLY | UB_O_DIRECT | UB_O_CLOEXEC);
 if (r->fd < 0) return -1;
 r->sectors = sectors;
 r->dev.read = raw_read; r->dev.ctx = r; r->dev.sectors = sectors;
 return 0;
}
void ufs3_raw_close(struct ufs3_raw *r) {
 if (r->fd >= 0) close(r->fd);
 r->fd = -1;
}
int ufs3_identity(const char *root, struct ub_ufs_media *m, int *raw_ok) {
 int st = ub_ident_sysfs(root, m);
 struct ufs3_raw r;
 struct ub_vol_found f;
 uint8_t sector[UB_VOL_SECTOR];
 *raw_ok = 0;
 if (st != UB_IDENT_READABLE) return st;
 if (ufs3_raw_open(root, m->disk, m->disk_sectors, &r)) return st;
 if (!ub_vol_locate(&r.dev, &f, sector)) {
  *raw_ok = 1;
  if (f.fs != UB_UFS_FS_NONE) {
   m->flags |= UB_UFS_ID_VOLUME;
   m->fs = f.fs; m->vol_lba = f.lba; m->vbr_digest = f.vbr_digest;
  }
 }
 ufs3_raw_close(&r);
 return st;
}
#ifdef UB_HOST_TEST
int (*ufs3_vol_open_hook)(void);
#endif
int ufs3_vol_open(const char *root, const struct ub_ufs_media *m, struct ufs3_raw *raw, struct ub_vol *vol) {
 struct ub_vol_found f;
 raw->fd = -1;
#ifdef UB_HOST_TEST
 if (ufs3_vol_open_hook && ufs3_vol_open_hook()) return UB_VOL_E_IO;
#endif
 if (!(m->flags & UB_UFS_ID_VOLUME)) return UB_VOL_E_STRUCT;
 f.fs = m->fs; f.lba = m->vol_lba; f.vbr_digest = m->vbr_digest; f.candidates = 1; f.incomplete = 0; f.io_error = 0;
 if (ufs3_raw_open(root, m->disk, m->disk_sectors, raw)) return UB_VOL_E_IO;
 if (ub_vol_open(vol, &raw->dev, &f)) { ufs3_raw_close(raw); return vol->err ? vol->err : UB_VOL_E_STRUCT; }
 return 0;
}
