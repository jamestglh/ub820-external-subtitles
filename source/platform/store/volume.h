/* Raw volume access for the store's identity and anchors.
 *
 * Pure logic over a sector-read callback: no syscalls, no allocation, no
 * division, no libc (one static buffer: the GPT entries, read once). Linked
 * only into the ufs tool (its discovery, checks and anchor comparison; engage
 * reads sysfs only) and external diagnostic probes, so it
 * stays freestanding.
 *
 * All file-system knowledge sits behind struct ub_vol_fs: the
 * boot-sector probe, opening a volume, looking a name up in a directory,
 * reading a file and walking a directory's names. FAT32 is the one
 * implementation (Helper requires FAT32); a new file system is one more entry
 * in ub_vol_fs_table and one value of enum ub_ufs_fs. Nothing outside this file
 * branches on the file system.
 *
 * FAT32 evidence rules: with two FATs mirroring
 * must be on (BPB_ExtFlags bit 7 clear), with one FAT its active-FAT bits are 0;
 * every FAT entry read is read from both copies and must be equal; every
 * consumed cluster's entry is read, the last one included: a file of N clusters
 * has a valid link after each of its first N-1 and end-of-chain after the N-th,
 * also when only a prefix is read; a directory's whole chain is followed and
 * checked, past its end-of-directory mark. A per-walk cache holds the last FAT
 * sector of each copy and never survives a lookup, read or walk.
 */
#ifndef UB_STORE_VOLUME_H
#define UB_STORE_VOLUME_H
#include <stddef.h>
#include <stdint.h>
#include "platform/store/ufs_abi.h"

#define UB_VOL_SECTOR 512u

/* The disk: read `count` 512-byte sectors at `lba` into buf. 0 ok, -1 error. */
struct ub_vol_dev {
 int (*read)(void *ctx, uint64_t lba, uint32_t count, uint8_t *buf);
 void *ctx;
 uint64_t sectors;              /* disk size in 512-byte sectors */
};

/* A directory entry or file found by lookup. */
struct ub_vol_entry { uint32_t first, size; uint8_t dir, reserved[3]; };

/* Why the last operation on a volume failed (struct ub_vol.err), for the tool's diagnostics. */
enum ub_vol_err {
 UB_VOL_E_NONE = 0,
 UB_VOL_E_IO = 1,               /* a sector could not be read */
 UB_VOL_E_STRUCT = 2,           /* malformed: a link out of range, a free or bad cluster in a chain, a loop,
                                 * a chain shorter or longer than the size, an entry outside the volume */
 UB_VOL_E_MIRROR = 3,           /* the two FATs disagree on an entry */
 UB_VOL_E_CAP = 4               /* a walk bound: WALK_MAX clusters or 65,536 entries */
};

/* An opened volume; geometry is the implementation's (FAT32 fields below). */
struct ub_vol {
 const struct ub_vol_dev *dev;
 const struct ub_vol_fs *fs;
 uint64_t lba;                  /* first sector of the volume */
 uint32_t spc_shift;            /* log2 sectors per cluster */
 uint32_t fat_lba, data_lba;    /* relative to lba */
 uint32_t root, clusters;
 uint32_t fat_sz;               /* sectors per FAT; FAT2 starts at fat_lba + fat_sz */
 uint8_t nfat;                  /* 1 or 2 */
 uint8_t err;                   /* enum ub_vol_err of the last failure (reset by every lookup, read, walk) */
 uint8_t reserved[2];
 uint64_t fat_lba_cached[2];    /* the per-walk FAT cache: the sector held for FAT1, FAT2 (~0: none) */
 uint8_t sector[UB_VOL_SECTOR]; /* scratch for one sector */
 uint8_t fat_sector[2][UB_VOL_SECTOR];
};

/* One name of a directory walk: lfn the entry's valid long name ("" and 0 when it has none; non-ASCII
 * characters as 0x01), sfn its 8.3 name "NAME.EXT" upper-case; e its first cluster, size and kind.
 * Volume labels, ".", ".." and deleted entries are not reported. Returns 0 to go on; anything else
 * stops the walk, which then fails. Called from inside the walk: it must not use the volume. */
typedef int (*ub_vol_walk_cb)(void *ctx, const char *lfn, size_t lfn_len, const char *sfn, size_t sfn_len,
                              const struct ub_vol_entry *e);

struct ub_vol_fs {
 uint8_t id;                    /* enum ub_ufs_fs */
 /* 1 this file system; *sectors = the volume's size from its boot sector */
 int (*probe)(const uint8_t bs[UB_VOL_SECTOR], uint64_t *sectors);
 int (*open)(struct ub_vol *v, const uint8_t bs[UB_VOL_SECTOR]);      /* 0 ok */
 int (*root)(struct ub_vol *v, struct ub_vol_entry *out);
 /* 0 found, 1 absent, -1 error (I/O, malformed, chain loop) */
 int (*lookup)(struct ub_vol *v, const struct ub_vol_entry *dir, const char *name, size_t len,
               struct ub_vol_entry *out);
 /* Reads up to cap bytes from the start of the file; *got = bytes. 0 ok, -1 error. */
 int (*read)(struct ub_vol *v, const struct ub_vol_entry *f, uint8_t *buf, uint32_t cap, uint32_t *got);
 /* Every name of the directory, in order, through cb. 0 complete, -1 error (v->err says why). */
 int (*walk)(struct ub_vol *v, const struct ub_vol_entry *dir, ub_vol_walk_cb cb, void *ctx);
};
extern const struct ub_vol_fs *const ub_vol_fs_table[];
extern const unsigned ub_vol_fs_count;

/* The locator's result: the one volume of a supported file system, if exactly one exists. */
struct ub_vol_found {
 uint8_t fs;                    /* enum ub_ufs_fs; UB_UFS_FS_NONE unless exactly one volume */
 uint8_t candidates;            /* supported volumes seen (0, 1, more) */
 uint8_t incomplete;            /* the structure is malformed or partly outside the disk: uniqueness unknown
                                 * (sticky: nothing later clears it) */
 uint8_t io_error;              /* a sector could not be read: the raw device failed, not the structure */
 uint32_t lba;                  /* below 2^32 */
 uint32_t vbr_digest;           /* FNV-1a of its boot sector, 0 stored as 1 */
};
/* Reads the partition structure (MBR any slot, EBR chain, protective MBR -> GPT with CRC,
 * partitionless) and probes every candidate. A partition must lie inside the disk and a volume
 * inside its partition. fs is set only when exactly one was found and the structure was read whole.
 * 0 read (found may be none: a malformed structure is "no verifiable volume"); -1 a sector could not
 * be read anywhere in the walk (io_error: the device failed; the caller may retry).
 * buf: one sector of scratch. */
int ub_vol_locate(const struct ub_vol_dev *d, struct ub_vol_found *found, uint8_t buf[UB_VOL_SECTOR]);
/* Opens the located volume. 0 ok, -1 error. */
int ub_vol_open(struct ub_vol *v, const struct ub_vol_dev *d, const struct ub_vol_found *found);
/* "sub/name" (components separated by '/', from the root). 0 found, 1 absent, -1 error. */
int ub_vol_lookup_path(struct ub_vol *v, const char *path, struct ub_vol_entry *out);
/* Walks the directory "sub" ("" the root). 0 complete (also when the directory does not exist: it has
 * no names), -1 error (v->err), -2 the path exists but is a file. */
int ub_vol_walk_path(struct ub_vol *v, const char *dir_rel, ub_vol_walk_cb cb, void *ctx);
uint32_t ub_vol_crc32(const uint8_t *p, size_t n, uint32_t crc);
#endif
