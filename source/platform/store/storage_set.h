/* The storage set of the running player: the
 * number the store's raw and write gates (write_gate.h) are keyed on, instead of a firmware version.
 *
 * A storage set is the class of firmware whose storage components (the 7 user-space files of
 * storage_sets.h and the kernel's storage functions) are identical modulo prelink metadata and
 * relocation, as the private storage-set tool proves offline from the extracts. At engage
 * start (with Helper) the player is sampled once: the SHA-256 of each file as the player holds it, and
 * the kernel's GNU build id from /sys/kernel/notes (the linker's hash of the running image, read
 * through sysfs: never /dev/mem, never /proc/kcore). The set is that of the one row of storage_sets.h
 * all eight identities equal; otherwise 0, and the store keeps raw reads and writes off. No version
 * string is read or compared.
 */
#ifndef UB_STORE_STORAGE_SET_H
#define UB_STORE_STORAGE_SET_H
#include <stdint.h>
#include "platform/store/storage_sets.h"

#define UB_STORAGE_SET_PARTS   (UB_STORAGE_SET_FILE_COUNT + 1u)   /* the files, then the kernel */
#define UB_STORAGE_SET_KERNEL  UB_STORAGE_SET_FILE_COUNT          /* index of the kernel's build id */
#define UB_STORAGE_SET_ID_MAX  129u                                /* hex of a build id up to 64 bytes, NUL */

/* One analysed firmware (storage_sets.h UB_STORAGE_SET_ROWS). label is for logs only. */
struct ub_storage_set_row {
 uint32_t set;
 const char *label;
 const char *build_id;                              /* lowercase hex */
 const char *sha256[UB_STORAGE_SET_FILE_COUNT];     /* lowercase hex, UB_STORAGE_SET_FILES order */
};
/* What the player showed: each identity as lowercase hex, "" when it could not be read. */
struct ub_storage_set_sample { char id[UB_STORAGE_SET_PARTS][UB_STORAGE_SET_ID_MAX]; };
/* The match. set 0: no row matched all parts; row is then the nearest row (most parts equal, the first
 * of a tie) and differ has a bit per part that differs from it (bit UB_STORAGE_SET_KERNEL: the kernel);
 * unread has a bit per part the player did not show. row -1: no row at all. */
struct ub_storage_set_report { uint32_t set; int row; uint32_t differ, unread; };

/* The rows storage_sets.h declares, and their number. */
extern const struct ub_storage_set_row ub_storage_set_rows[];
extern const unsigned ub_storage_set_row_count;
extern const char *const ub_storage_set_paths[UB_STORAGE_SET_FILE_COUNT];

/* Reads every part under root ("" on the player; a directory standing for "/" in host tests): the files
 * at their UB_STORAGE_SET_FILES paths, the kernel's notes at <root>/sys/kernel/notes. Never fails as a
 * whole: a part that cannot be read stays "". */
void ub_storage_set_sample(const char *root, struct ub_storage_set_sample *out);
/* Pure. The set of the row whose every part equals the sample's (an unread part equals nothing). */
uint32_t ub_storage_set_match(const struct ub_storage_set_row *rows, unsigned count,
                              const struct ub_storage_set_sample *s, struct ub_storage_set_report *r);
/* engage: samples the player once per incarnation, matches storage_sets.h, logs one line, and returns the
 * set (0: none) for struct ub_store_cfg.firmware. */
uint32_t ub_storage_set_running(void);
#endif
