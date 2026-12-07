/* The sysfs part of the stick's kernel identity: the one
 * sd disk, its size and its SCSI host number. Read by engage (its only view of the stick: it never
 * opens /dev/sdX) and by the ufs tool, which adds the raw volume record (tools/ufs/ufs3_disk.h). */
#ifndef UB_STORE_IDENT_H
#define UB_STORE_IDENT_H
#include <stdint.h>
#include "platform/store/ufs_abi.h"

enum ub_ident_state {
 UB_IDENT_NONE = 0,        /* no sd disk */
 UB_IDENT_AMBIGUOUS = 1,   /* two or more */
 UB_IDENT_UNREADABLE = 2,  /* one disk, its size unreadable, 0 or beyond 2^54 sectors */
 UB_IDENT_READABLE = 3     /* one disk; m filled (no volume: ID_VOLUME 0, fs NONE) */
};
/* root: "" on the player; a directory standing for "/" in host tests. */
int ub_ident_sysfs(const char *root, struct ub_ufs_media *m);
/* The sysfs fields equal: disk, ID_HOST, host number, size. */
int ub_ident_sysfs_same(const struct ub_ufs_media *a, const struct ub_ufs_media *b);
#endif
