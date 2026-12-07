/* bdplay_ufs_imports' negative control: a libufs call outside the gate (must be reported) */
#include <stdint.h>
extern int UFS_OpenDir(const char *, uint32_t *);
int ub_fixture_direct(void) { uint32_t h = 0; return UFS_OpenDir("/mnt/usb", &h); }
