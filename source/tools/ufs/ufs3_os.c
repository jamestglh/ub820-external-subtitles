/* See ufs3_os.h. On ARM the calls go through the player's libc 2.20 syscall() with the 4.4 numbers
 * (linux44_check sees no call site of its own); host tests use the host's calls. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include "platform/os/linux44.h"
#include "tools/ufs/ufs3_os.h"

int ufs3_fstat(int fd, struct ufs3_stat *s) {
 struct ub_kstat64 k;
 if (ub_k_fstat(fd, &k)) return -1;
 s->dev = k.dev; s->ino = k.ino; s->size = k.size; s->mode = k.mode;
 return 0;
}
int ufs3_access_mode(int fd) {
#if defined(__arm__)
 long fl = syscall(UB_NR_FCNTL64, fd, 3 /* F_GETFL */);
#else
 long fl = fcntl(fd, F_GETFL);
#endif
 return fl < 0 ? -1 : (int)(fl & 3);
}
int ufs3_open_nofollow_rw(const char *path) { return open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC); }
int ufs3_errno(void) { return errno; }
