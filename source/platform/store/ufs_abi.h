/* The ufs tool's interface with the store.
 *
 * tools/ufs/ufs3.c (linked against the player's libc 2.20 and libufs, no libc
 * headers; built with the project include root) and platform/store/store.c
 * (engage) both include this header, so it is freestanding: <stdint.h> and
 * <stddef.h> only, no division, no syscalls.
 *
 * One child process = one run = 1..UB_UFS_OPS_MAX ops in one MODE, all against
 * the one attachment named by the expected identity:
 *   mode "r" (readable): every check is the sysfs CONTINUITY check (sysfs
 *     sample, vendor presence, sysfs sample: disk, host number, size); it never
 *     opens /dev/sdX; allowed ops: probe, read, load without the .old fallback;
 *   mode "v" (verified): every check compares the full identity (sysfs plus the
 *     raw volume record read from /dev/sdX); the run's first check is the full
 *     TIE (plus the anchor comparison, below) and records P_PROBE; all
 *     ops allowed. An expected identity without UB_UFS_ID_VOLUME is accepted in
 *     mode v only for a run whose first op is probe: that probe DISCOVERS the
 *     volume (sysfs sample, raw locate, vendor presence, tie, full sample) and
 *     reports it with P_VOLUME right before P_PROBE (every raw disk read
 *     happens in this child, never in engage).
 * The child:
 *   - calls UFS_Init only when the first op needs the provider (a write's size
 *     check comes first); UFS_Init failing writes no record and exits
 *     UB_UFS_NO_LAYER;
 *   - checks before UFS_Init that fd UB_UFS_FD_LOCK is the store's lock (same
 *     inode as UB_UFS_LOCK_PATH, flock(LOCK_EX|LOCK_NB) succeeds on it) and fd
 *     UB_UFS_FD_RECORDS a FIFO, and every argv path; else exits UB_UFS_USAGE;
 *   - ignores SIGPIPE;
 *   - checks before every path-resolved provider call, after every handle-bound
 *     sequence, and after its last call; a failed check ends its provider calls;
 *     a presence step is one bracket: one check
 *     before its first call and one after its last, like a handle-bound sequence;
 *     its calls (UFS_Stat, a raw walk of the parent folder) have no effect on the
 *     stick;
 *   - never retries a provider call (the store's job backoff is the
 *     retry); every nonzero libufs result is a failure;
 *   - never opens, reads or closes a libufs directory handle (presence by
 *     UFS_Stat and the raw view, never by enumeration);
 *   - writes and makes folders only at owned destinations (ub_ufs_owned below);
 *   - writes every record with one write() before the call it announces,
 *     retrying on EINTR, ignoring EPIPE (no reader: the parent is gone); any
 *     other error or a short write ends the run at once: no further provider
 *     call and no further record (exit 14 before the op's first target rename,
 *     10 after);
 *   - closes an open handle before recording that a call on it failed;
 *   - exits 0 when every executed op ended DONE or ABSENT; otherwise with the
 *     class of the op that stopped the run. Per-op results are in the records.
 *
 * argv: ufs v3 <mode r|v> <token:8 hex> <expect:64 hex> <op>[!] <args>... (<= 4 ops)
 *   probe                         identity check only (the probe run, the scenario's probe)
 *   read  <stick path> <ram path> a file Helper only reads (no .old fallback)
 *   load  <stick path> <ram path> a file "write" produces (.old fallback in mode v only)
 *   write <ram path> <stick path> .new / read-back / .old replacement (mode v)
 *   mkdir <stick dir>             one directory level (mode v; the /mnt/usb/ub820 layout)
 * "!" stops the run unless that op ends DONE (ABSENT stops it too). Stick paths
 * start with "/mnt/usb/", RAM paths with UB_UFS_RAM_PREFIX; every component is
 * [A-Za-z0-9._-]{1,64}, not "." or ".."; a stick path plus ".new"/".old" fits
 * UB_UFS_PATH_MAX; a write's <stick path> and a mkdir's <stick dir> satisfy
 * ub_ufs_owned(). Anything else is UB_UFS_USAGE before UFS_Init.
 */
#ifndef UB_STORE_UFS_ABI_H
#define UB_STORE_UFS_ABI_H
#include <stddef.h>
#include <stdint.h>

#define UB_UFS_ABI            3u
#define UB_UFS_OPS_MAX        4u
#define UB_UFS_PATH_MAX       255u                   /* bytes, without NUL, suffix included */
#define UB_UFS_FILE_MAX       (1024u * 1024u)        /* largest file a run copies */
#define UB_UFS_RAM_PREFIX     "/tmp/.ub820/store/job/"
#define UB_UFS_STICK_PREFIX   "/mnt/usb/"
#define UB_UFS_LOCK_PATH      "/tmp/.ub820/store/usb_owner.lock"
#define UB_UFS_FD_RECORDS     3                      /* pipe write end */
#define UB_UFS_FD_LOCK        4                      /* usb_owner.lock: the job's open file description */

/* Anchors for the full tie: Helper's own files, compared byte for byte as read
 * through the libufs mount and as located from the raw volume. At most UB_UFS_ANCHOR_MAX present
 * ones are compared, each up to UB_UFS_ANCHOR_BYTES, in this order (paths below /mnt/usb). */
#define UB_UFS_ANCHOR_MAX     3u
#define UB_UFS_ANCHOR_BYTES   (64u * 1024u)
#define UB_UFS_ANCHOR_LIST(X) \
 X("sub/ub820_menu.cfg") X("sub/ub820_subtitles.cfg") X("sub/ub820_encodings.cfg") \
 X("sub/subtitle_style.cfg") X("sub/engage")

enum ub_ufs_mode { UB_UFS_MODE_READABLE = 'r', UB_UFS_MODE_VERIFIED = 'v' };
enum ub_ufs_op {
 UB_UFS_OP_PROBE = 1,
 UB_UFS_OP_READ  = 2,
 UB_UFS_OP_LOAD  = 3,
 UB_UFS_OP_WRITE = 4,
 UB_UFS_OP_MKDIR = 5
};
/* Write-ness is a property of the opcode alone (the store's gate is derived from it). */
static inline int ub_ufs_op_writes(unsigned op) { return op == UB_UFS_OP_WRITE || op == UB_UFS_OP_MKDIR; }

/* Op results (P_END rc) and run exit statuses. 1, 4..8, 11 are never used; 127 is the parent's
 * "exec failed" code from the forked child. */
enum ub_ufs_class {
 UB_UFS_DONE       = 0,   /* complete; checks passed, the last one after the last call */
 UB_UFS_USAGE      = 2,   /* argv, mode/op mismatch or inherited descriptors refused; no provider call */
 UB_UFS_NO_LAYER   = 3,   /* UFS_Init failed; no provider call on the stick */
 UB_UFS_TOO_LARGE  = 9,   /* a source exceeds UB_UFS_FILE_MAX (checked by fstat before the stick is touched) */
 UB_UFS_UNKNOWN    = 10,  /* this op issued a target rename and did not end verified */
 UB_UFS_ABSENT     = 12,  /* read/load: the presence step shows no such name (an op result) */
 UB_UFS_CONTINUITY = 13,  /* this op's check failed before its first target rename; staging may remain */
 UB_UFS_FAILED     = 14,  /* provider error, a failed read-back, or a lost mandatory record, before this
                           * op's first target rename; staging removed when the check still passed */
 UB_UFS_RESTORED   = 15,  /* write: R2 failed after R1, R_BACK returned 0 and the check after it passed */
 UB_UFS_EXEC       = 127  /* parent side: the tool could not be executed */
};

/* Every provider call the tool makes, enumerated (record field "call"). */
enum ub_ufs_call {
 UB_UFS_C_NONE         = 0,
 UB_UFS_C_INIT         = 1,   /* UFS_Init */
 UB_UFS_C_MEDIAINFO    = 2,   /* UFS_GetMediaInfo("/mnt/usb"): vendor presence inside a check */
 UB_UFS_C_ANCHOR_OPEN  = 3,   /* full tie: an anchor opened through the mount */
 UB_UFS_C_ANCHOR_READ  = 4,
 UB_UFS_C_ANCHOR_CLOSE = 5,
 UB_UFS_C_OPENDIR      = 6,   /* reserved: never emitted; no grammar row, so any */
 UB_UFS_C_READDIR      = 7,   /* record naming them is a gap (presence never enumerates a folder) */
 UB_UFS_C_CLOSEDIR     = 8,
 UB_UFS_C_OPEN_SRC     = 9,   /* read/load: the file itself */
 UB_UFS_C_READ         = 10,
 UB_UFS_C_CLOSE_SRC    = 11,
 UB_UFS_C_OPEN_OLD     = 12,  /* load (mode v): <to>.old after a verified presence step */
 UB_UFS_C_OPEN_NEW     = 13,  /* write: <to>.new, create + truncate */
 UB_UFS_C_WRITE        = 14,
 UB_UFS_C_CLOSE_NEW    = 15,
 UB_UFS_C_OPEN_BACK    = 16,  /* write: <to>.new opened again read-only for the read-back */
 UB_UFS_C_READ_BACK    = 17,
 UB_UFS_C_CLOSE_BACK   = 18,
 UB_UFS_C_UNLINK_NEW   = 19,  /* staging cleanup */
 UB_UFS_C_OPEN_TO      = 20,  /* write: does <to> exist (read-only open) */
 UB_UFS_C_CLOSE_TO     = 21,
 UB_UFS_C_UNLINK_STALE = 22,  /* write: stale <to>.old, only while <to> opens */
 UB_UFS_C_RENAME_R1    = 23,  /* write: <to> -> <to>.old   (first target rename) */
 UB_UFS_C_RENAME_R2    = 24,  /* write: <to>.new -> <to>   (the first target rename when <to> was absent) */
 UB_UFS_C_RENAME_BACK  = 25,  /* write: <to>.old -> <to>   (rollback after R2 failed) */
 UB_UFS_C_UNLINK_OLD   = 26,  /* write: <to>.old after R2 verified (cleanup, advisory) */
 UB_UFS_C_MKDIR        = 27,
 UB_UFS_C_STAT         = 28,  /* UFS_Stat inside a presence step or mkdir's confirmation */
 UB_UFS_C_RAW          = 29,  /* a raw volume read inside an op: a presence walk, mkdir's lookup, W1b's
                               * read-back (not a provider call: it owes no check) */
 UB_UFS_C_COUNT        = 30   /* failed_calls stays a 32-bit mask */
};

_Static_assert(UB_UFS_C_COUNT <= 32u, "a call is a bit of a 32-bit mask");

/* UFS_Stat (stock libufs): 104 bytes out; the mode at +0x10 (0x4000|... a directory,
 * 0x8000|... a file), the 64-bit size at +0x30. "No such name, or a malformed folder on the way" is
 * exactly UB_UFS_ENOENT; any other nonzero result is a failure (never test < 0). */
#define UB_UFS_STAT_BYTES    104u
#define UB_UFS_STAT_MODE_OFF 0x10u
#define UB_UFS_STAT_SIZE_OFF 0x30u
#define UB_UFS_S_IFMT        0xF000u
#define UB_UFS_S_IFDIR       0x4000u
#define UB_UFS_S_IFREG       0x8000u
#define UB_UFS_ENOENT        ((int32_t)0xffffd886)

/* Owned destinations: the only stick paths Helper writes or makes as folders.
 * True iff the path is /mnt/usb/ub820 or below it, or one name directly in /mnt/usb/sub/
 * that starts with "ub820_" or "subtitle_style", or is "ssh_hostkey" or starts with "ssh_hostkey.";
 * and its last name does not end in ".new", ".old" or ".tp0".."tp9" (any case: the tool's own staging
 * and backup names and the firmware's parking names are never a destination). Reads stay free. */
static inline int ub_ufs_owned(const char *p) {
 static const char root[] = "/mnt/usb/";
 const char *s, *name;
 size_t n = 0, i;
 for (i = 0; root[i]; i++) if (p[i] != root[i]) return 0;
 s = p + i;
 name = s;
 for (const char *c = s; *c; c++) if (*c == '/') name = c + 1;
 while (name[n]) n++;
 if (!n) return 0;
 if (n >= 4 && name[n - 4] == '.') {
  char a = (char)(name[n - 3] | 0x20), b = (char)(name[n - 2] | 0x20), c = (char)(name[n - 1] | 0x20);
  if ((a == 'n' && b == 'e' && c == 'w') || (a == 'o' && b == 'l' && c == 'd')) return 0;
  if (a == 't' && b == 'p' && name[n - 1] >= '0' && name[n - 1] <= '9') return 0;
 }
 if (s[0] == 'u' && s[1] == 'b' && s[2] == '8' && s[3] == '2' && s[4] == '0' && (!s[5] || s[5] == '/')) return 1;
 if (!(s[0] == 's' && s[1] == 'u' && s[2] == 'b' && s[3] == '/') || name != s + 4) return 0;
 {
  static const char *const pre[] = {"ub820_", "subtitle_style", "ssh_hostkey."};
  for (unsigned k = 0; k < 3; k++) {
   for (i = 0; pre[k][i] && name[i] == pre[k][i]; i++) {}
   if (!pre[k][i]) return 1;
  }
  for (i = 0; "ssh_hostkey"[i] && name[i] == "ssh_hostkey"[i]; i++) {}
  return !"ssh_hostkey"[i] && !name[i];
 }
}

/* Phases (record field "phase"). Each record is written before the call it announces. */
enum ub_ufs_phase {
 UB_UFS_P_BEGIN          = 1,  /* op starts; aux = enum ub_ufs_op */
 UB_UFS_P_PROBE          = 2,  /* emitted exactly once per run, by its first check when it passes:
                                * mode v: the full tie passed (rc = enum ub_ufs_fs of the volume,
                                * aux = anchors compared, 1..UB_UFS_ANCHOR_MAX);
                                * mode r: the continuity check passed (rc = 0, aux = 0) */
 UB_UFS_P_CHECK_FAIL     = 3,  /* a check before/after "call" failed; aux = enum ub_ufs_mismatch */
 UB_UFS_P_CALL_FAIL      = 4,  /* "call" returned rc != 0 */
 UB_UFS_P_STAGED         = 5,  /* write: <to>.new written, closed, read back equal, verified; aux = bytes */
 UB_UFS_P_REPLACE_INTENT = 6,  /* write: verified; the next call is this op's first target rename */
 UB_UFS_P_REPLACED       = 7,  /* write: R2 returned 0 and the check after it passed */
 UB_UFS_P_FROM_OLD       = 8,  /* load: reading <to>.old (interrupted replacement), mode v */
 UB_UFS_P_END            = 9,  /* op ended; rc = its enum ub_ufs_class; aux = UB_UFS_END_* flags */
 UB_UFS_P_VOLUME         = 10  /* mode v probe op, right before P_PROBE: the volume the tie used
                                * (call = C_NONE, rc = (int32_t)vol_lba, aux = vbr_digest, never 0);
                                * engage pins it at T2 (store.c) */
};
#define UB_UFS_END_CLEANUP_UNVERIFIED 1u   /* write DONE: replacement verified, the advisory unlink of
                                            * <to>.old was not (its check after failed) */
enum ub_ufs_mismatch {
 UB_UFS_MM_DISKS        = 1,  /* not exactly one sd disk */
 UB_UFS_MM_KERNEL       = 2,  /* disk, host number, size or volume record differs from expected */
 UB_UFS_MM_VENDOR       = 3,  /* UFS_GetMediaInfo("/mnt/usb") failed: nothing mounted there */
 UB_UFS_MM_BRACKET      = 4,  /* the kernel sample after the vendor calls differs from the one before */
 UB_UFS_MM_ANCHOR       = 5,  /* an anchor differs between the mount and the raw volume */
 UB_UFS_MM_UNVERIFIABLE = 6,  /* not exactly one volume of a supported file system, or no anchor present:
                               * the tie cannot be shown (READABLE only) */
 UB_UFS_MM_RAW          = 7   /* the raw read of /dev/sdX failed */
};

/* One progress record, 16 bytes, little-endian on the pipe (byte-wise codec):
 *   +0 u32 token   +4 u8 n (0, 1, 2, ...)   +5 u8 op   +6 u8 phase   +7 u8 call
 *   +8 i32 rc      +12 u32 aux */
#define UB_UFS_RECORD_BYTES 16u
#define UB_UFS_RECORDS_PER_OP 12u    /* bound per op; the longest write path is 9: BEGIN, PROBE, STAGED,
                                      * CALL_FAIL (stale unlink), REPLACE_INTENT, CALL_FAIL (R2),
                                      * CALL_FAIL (R_BACK), CHECK_FAIL, END; a probe is 4 (BEGIN, VOLUME,
                                      * PROBE, END); store_grammar_test recomputes the table's bound */
#define UB_UFS_RECORDS_MAX  128u     /* 2 KiB per run; the pipe holds 64 KiB */
struct ub_ufs_record { uint32_t token; uint8_t n, op, phase, call; int32_t rc; uint32_t aux; };
_Static_assert(sizeof(struct ub_ufs_record) == UB_UFS_RECORD_BYTES, "ufs record 16 B");
_Static_assert(offsetof(struct ub_ufs_record, rc) == 8 && offsetof(struct ub_ufs_record, aux) == 12, "ufs record");
_Static_assert(UB_UFS_OPS_MAX * UB_UFS_RECORDS_PER_OP <= UB_UFS_RECORDS_MAX, "worst-case records fit");
_Static_assert(UB_UFS_RECORDS_MAX * UB_UFS_RECORD_BYTES <= 4096u, "a run's records never fill the pipe");

/* The kernel-side identity (32 bytes; 64 lowercase hex characters on argv), read the same way by
 * engage and the child:
 *   +0  u16 version        3
 *   +2  u8  disk           0..4 = sda..sde, the only present sd disk
 *   +3  u8  flags          UB_UFS_ID_HOST: host_no parsed; UB_UFS_ID_VOLUME: exactly one volume of a
 *                          supported file system located, starting below 2^32 sectors
 *   +4  u32 host_no        SCSI host number H of readlink(/sys/block/sdX/device) ".../H:C:T:L", or 0
 *   +8  u32 vol_lba        first sector of the located volume (0: partitionless, or none)
 *   +12 u32 vbr_digest     FNV-1a 32 of the located volume's 512-byte boot sector (0 without ID_VOLUME;
 *                          a computed 0 is stored as 1)
 *   +16 u64 disk_sectors   /sys/block/sdX/size
 *   +24 u8  fs             enum ub_ufs_fs of that volume (UB_UFS_FS_NONE without ID_VOLUME)
 *   +25 u8[3], +28 u32     reserved, 0
 * Readable: version 3, disk < 5, disk_sectors != 0. Same: every field equal. */
#define UB_UFS_MEDIA_BYTES 32u
#define UB_UFS_MEDIA_HEX   64u
#define UB_UFS_ID_HOST     1u
#define UB_UFS_ID_VOLUME   2u
/* File systems the tool can verify (the one extension point). Only FAT32 is implemented
 * (Helper requires FAT32); a new file system is a new value here plus one implementation of the
 * tool's internal interface. */
enum ub_ufs_fs { UB_UFS_FS_NONE = 0, UB_UFS_FS_FAT32 = 1 /* 2..255 reserved (2: exFAT, planned) */ };
struct ub_ufs_media {
 uint16_t version; uint8_t disk, flags;
 uint32_t host_no, vol_lba, vbr_digest;
 uint64_t disk_sectors;
 uint8_t fs, reserved8[3];
 uint32_t reserved32;
};
_Static_assert(sizeof(struct ub_ufs_media) == UB_UFS_MEDIA_BYTES, "media identity 32 B");
_Static_assert(offsetof(struct ub_ufs_media, host_no) == 4 && offsetof(struct ub_ufs_media, disk_sectors) == 16,
               "media identity");
_Static_assert(offsetof(struct ub_ufs_media, fs) == 24 && offsetof(struct ub_ufs_media, reserved32) == 28, "media identity");

static inline int ub_ufs_media_readable(const struct ub_ufs_media *m) {
 return m->version == 3u && m->disk < 5u && m->disk_sectors != 0u && !m->reserved8[0] && !m->reserved8[1] &&
        !m->reserved8[2] && m->reserved32 == 0u && ((m->flags & UB_UFS_ID_VOLUME) != 0u) == (m->fs != UB_UFS_FS_NONE);
}
/* The tie can be attempted: one volume of a supported file system located (else VERIFIED is unreachable:
 * the generic "no safe save on this stick" state). No caller branches on which file system it is. */
static inline int ub_ufs_media_verifiable(const struct ub_ufs_media *m) {
 return ub_ufs_media_readable(m) && (m->flags & UB_UFS_ID_VOLUME) != 0u && m->fs != UB_UFS_FS_NONE;
}
static inline int ub_ufs_media_same(const struct ub_ufs_media *a, const struct ub_ufs_media *b) {
 return ub_ufs_media_readable(a) && ub_ufs_media_readable(b) && a->disk == b->disk && a->flags == b->flags &&
        a->host_no == b->host_no && a->vol_lba == b->vol_lba && a->vbr_digest == b->vbr_digest && a->fs == b->fs &&
        a->disk_sectors == b->disk_sectors;
}

static inline uint32_t ub_ufs_fnv1a(const uint8_t *p, size_t n) {
 uint32_t h = 2166136261u;
 for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
 return h;
}

/* ---- byte-wise codecs (no casts over buffers, any alignment) ------------- */
static inline uint32_t ub_ufs_get32(const uint8_t *p) {
 return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void ub_ufs_put32(uint8_t *p, uint32_t v) {
 p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static inline void ub_ufs_record_put(uint8_t out[UB_UFS_RECORD_BYTES], const struct ub_ufs_record *r) {
 ub_ufs_put32(out, r->token);
 out[4] = r->n; out[5] = r->op; out[6] = r->phase; out[7] = r->call;
 ub_ufs_put32(out + 8, (uint32_t)r->rc);
 ub_ufs_put32(out + 12, r->aux);
}
/* 0 decoded; -1 not a record of this run (token) or out-of-range fields. */
static inline int ub_ufs_record_get(const uint8_t in[UB_UFS_RECORD_BYTES], uint32_t token, struct ub_ufs_record *r) {
 r->token = ub_ufs_get32(in);
 r->n = in[4]; r->op = in[5]; r->phase = in[6]; r->call = in[7];
 r->rc = (int32_t)ub_ufs_get32(in + 8);
 r->aux = ub_ufs_get32(in + 12);
 if (r->token != token || r->op >= UB_UFS_OPS_MAX || r->phase < UB_UFS_P_BEGIN || r->phase > UB_UFS_P_VOLUME ||
     r->call >= UB_UFS_C_COUNT) return -1;
 return 0;
}
static inline void ub_ufs_media_put(uint8_t out[UB_UFS_MEDIA_BYTES], const struct ub_ufs_media *m) {
 out[0] = (uint8_t)m->version; out[1] = (uint8_t)(m->version >> 8); out[2] = m->disk; out[3] = m->flags;
 ub_ufs_put32(out + 4, m->host_no); ub_ufs_put32(out + 8, m->vol_lba); ub_ufs_put32(out + 12, m->vbr_digest);
 ub_ufs_put32(out + 16, (uint32_t)m->disk_sectors); ub_ufs_put32(out + 20, (uint32_t)(m->disk_sectors >> 32));
 out[24] = m->fs; out[25] = m->reserved8[0]; out[26] = m->reserved8[1]; out[27] = m->reserved8[2];
 ub_ufs_put32(out + 28, m->reserved32);
}
static inline void ub_ufs_media_get(const uint8_t in[UB_UFS_MEDIA_BYTES], struct ub_ufs_media *m) {
 m->version = (uint16_t)(in[0] | (in[1] << 8)); m->disk = in[2]; m->flags = in[3];
 m->host_no = ub_ufs_get32(in + 4); m->vol_lba = ub_ufs_get32(in + 8); m->vbr_digest = ub_ufs_get32(in + 12);
 m->disk_sectors = (uint64_t)ub_ufs_get32(in + 16) | ((uint64_t)ub_ufs_get32(in + 20) << 32);
 m->fs = in[24]; m->reserved8[0] = in[25]; m->reserved8[1] = in[26]; m->reserved8[2] = in[27];
 m->reserved32 = ub_ufs_get32(in + 28);
}
/* 64 lowercase hex characters (no NUL written) <-> 32 bytes. 0 ok, -1 bad character or length. */
static inline void ub_ufs_hex_put(char out[UB_UFS_MEDIA_HEX], const uint8_t in[UB_UFS_MEDIA_BYTES]) {
 static const char d[] = "0123456789abcdef";
 for (unsigned i = 0; i < UB_UFS_MEDIA_BYTES; i++) { out[2 * i] = d[in[i] >> 4]; out[2 * i + 1] = d[in[i] & 15u]; }
}
static inline int ub_ufs_hex_get(uint8_t out[UB_UFS_MEDIA_BYTES], const char *in) {
 for (unsigned i = 0; i < UB_UFS_MEDIA_HEX; i++) {
  char c = in[i]; unsigned v;
  if (c >= '0' && c <= '9') v = (unsigned)(c - '0');
  else if (c >= 'a' && c <= 'f') v = (unsigned)(c - 'a' + 10);
  else return -1;
  if (i & 1u) out[i >> 1] = (uint8_t)(out[i >> 1] | v); else out[i >> 1] = (uint8_t)(v << 4);
 }
 return in[UB_UFS_MEDIA_HEX] == 0 ? 0 : -1;
}
#endif
