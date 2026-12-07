/* The stick's raw disk, read only by the ufs tool (engage never opens /dev/sdX).
 * O_RDONLY | O_DIRECT, 4 KiB aligned, never a vendor node. */
#ifndef UB_UFS3_DISK_H
#define UB_UFS3_DISK_H
#include <stdint.h>
#include "platform/store/ufs_abi.h"
#include "platform/store/volume.h"

struct ufs3_raw { int fd; uint64_t sectors; struct ub_vol_dev dev; };
/* Opens /dev/sd<disk> under root ("" on the player). 0 ok. */
int  ufs3_raw_open(const char *root, unsigned disk, uint64_t sectors, struct ufs3_raw *r);
void ufs3_raw_close(struct ufs3_raw *r);
/* The full identity: the sysfs part (platform/store/ident.h) plus the volume located from raw
 * sectors (ID_VOLUME, fs, vol_lba, vbr_digest when exactly one supported volume was found and the
 * partition structure was read whole). Returns enum ub_ident_state; *raw_ok 0 when /dev/sdX could
 * not be opened or read. */
int  ufs3_identity(const char *root, struct ub_ufs_media *m, int *raw_ok);
/* An op's raw view (a presence walk, mkdir's lookup, W1b's read-back): opens the
 * pinned volume of the expected identity m (UB_UFS_ID_VOLUME). 0 open (close with ufs3_raw_close),
 * else the enum ub_vol_err of the failure (nothing left open). */
int  ufs3_vol_open(const char *root, const struct ub_ufs_media *m, struct ufs3_raw *raw, struct ub_vol *vol);
#ifdef UB_HOST_TEST
extern int (*ufs3_vol_open_hook)(void);   /* tests: runs first; nonzero fails the open as an I/O error */
#endif
#endif
