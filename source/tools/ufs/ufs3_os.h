/* The few kernel calls the ufs tool makes through platform/os/linux44.h (the player's 4.4 numbers:
 * fstat64 197, fcntl64 221), kept in their own file so the tool proper needs no libc header. */
#ifndef UB_UFS3_OS_H
#define UB_UFS3_OS_H
#include <stdint.h>

struct ufs3_stat { uint64_t dev, ino; int64_t size; uint32_t mode; };
#define UFS3_S_IFMT  0170000u
#define UFS3_S_IFREG 0100000u
#define UFS3_S_IFIFO 0010000u
int ufs3_fstat(int fd, struct ufs3_stat *s);         /* 0 / -1 */
int ufs3_access_mode(int fd);                         /* F_GETFL & O_ACCMODE (0 r, 1 w, 2 rw), or -1 */
int ufs3_open_nofollow_rw(const char *path);          /* open(O_RDWR | O_NOFOLLOW | O_CLOEXEC) */
int ufs3_errno(void);
#define UFS3_EWOULDBLOCK 11
#endif
