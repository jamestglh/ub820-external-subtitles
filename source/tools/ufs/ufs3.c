/* ufs, version 3: the store's stick tool (ABI: platform/store/ufs_abi.h;
 * record grammar:
 * platform/store/ufs_grammar.h).
 *
 *   ufs v3 <mode r|v> <token:8 hex> <expect:64 hex> <op>[!] <args>... (<= 4 ops)
 *
 * One run = one process = the ops below, all against the attachment named by the expected
 * identity. Every path-resolved provider call is preceded by a check.
 *
 * Three structural rules make the tool's records and exits correct by construction:
 *   - every record goes out through record(), which steps the shared grammar on the tool's own copy
 *     of the run first: a record the grammar refuses is never written (the run ends as if it were
 *     lost); a record that cannot be delivered ends the run at once: leave(), no further provider
 *     call and no further record;
 *   - every op ends through op_end(), which runs the post-check whenever a provider call happened
 *     since the last passing check (pv_* mark it), then writes P_END: a failed post-check makes the
 *     class 13 before the op's first target rename, 10 after it, and CLEANUP_UNVERIFIED after a
 *     verified replacement;
 *   - every exit after argv and descriptors were accepted goes through leave(), which settles the
 *     exit code by the grammar's rule (ub_ufs_gram_exit), 3 for a failed UFS_Init (no record), and
 *     10 or 14 after a lost record. tests/platform/store/ufs3_exit_scan.py enforces it on the source.
 * A handle is closed before its failure is recorded. fd 4 is the job's usb_owner.lock. The tool
 * never kills, never waits for anyone, never retries a call (the store's job backoff is the retry)
 * and is never killed by the store.
 *
 * Presence: "may this exact name exist" is never asked by enumerating a folder through
 * libufs (stock directory handles are shared, leak with their process and block
 * renames). It is one bracketed step: in mode v check, one raw walk of the parent folder on the
 * pinned volume, UFS_Stat of the name and of its .old, check; in mode r check, the two Stats, check.
 * A name counts as possibly present when either view shows it (stock Stat reports a malformed folder
 * as "no such name"). Writes and folders go only to owned destinations (ub_ufs_owned). Every
 * terminal failure prints one line on stderr (at most 8 per run) with the call's native code; an
 * expected answer prints none (W3's stale unlink finding no .old: the usual overwrite).
 *
 * All raw disk reads of the store happen here (tools/ufs/ufs3_disk.c): mode v compares the full
 * identity (sysfs plus the raw volume record) at every check; a mode-v probe whose expected
 * identity names no volume discovers it and reports it (P_VOLUME right before P_PROBE). Mode r
 * compares the sysfs identity only and never opens /dev/sdX.
 *
 * Built against the stock libc 2.20 and libufs.so, no libc headers, its own _start; with
 * platform/store/{volume,ident}.c and tools/ufs/ufs3_{disk,os}.c. It is the one ufs tool the
 * store runs (generated/tools.c embeds it).
 */
#include <stddef.h>
#include <stdint.h>
#include "platform/store/ufs_abi.h"
#include "platform/store/ufs_grammar.h"
#include "platform/store/ident.h"
#include "platform/store/volume.h"
#include "tools/ufs/ufs3_disk.h"
#include "tools/ufs/ufs3_os.h"

typedef unsigned int u32;
typedef unsigned long long u64;
extern int UFS_Init(void);
extern int UFS_Open(const char *path, u32 flags, u32 mode, u32 *handle);
extern int UFS_Read(u32 handle, void *buf, u64 size, u64 *done);
extern int UFS_Write(u32 handle, const void *buf, u64 size, u64 *done);
extern int UFS_Close(u32 handle);
extern int UFS_Stat(const char *path, void *st);
extern int UFS_Rename(const char *from, const char *to);
extern int UFS_Unlink(const char *path);
extern int UFS_MkDir(const char *path, u32 mode);
extern int UFS_GetMediaInfo(const char *path, void *out);
extern int open(const char *path, int flags, ...);
extern long read(int fd, void *buf, unsigned long n);
extern long write(int fd, const void *buf, unsigned long n);
extern int close(int fd);
extern int rename(const char *from, const char *to);
extern int unlink(const char *path);
extern int flock(int fd, int op);
extern int *__errno_location(void);
extern void (*signal(int sig, void (*handler)(int)))(int);
/* exit_group: the _start block below on the player; the host test supplies its own */
extern void ufs3_exit(int code) __attribute__((noreturn));

#define T_O_RDONLY 0
#define T_O_WRONLY 1
#define T_O_CREAT 0x40
#define T_O_TRUNC 0x200
#define T_O_NONBLOCK 0x800
#define T_LOCK_EX 2
#define T_LOCK_NB 4
#define T_EINTR 4
#define T_EPIPE 32
#define T_SIGPIPE 13
#define U_RDONLY 0u
#define U_WRONLY 1u
#define U_CREAT 0x40u
#define U_TRUNC 0x200u
#define CHUNK 4096u

/* host tests point the identity at a directory standing for "/" */
#ifdef UB_HOST_TEST
const char *ufs3_root = "";
#else
static const char *const ufs3_root = "";
#endif

/* ---- run state --------------------------------------------------------------------------- */
struct run {
 char mode;
 u32 token;
 struct ub_ufs_media expect;  /* a discovering probe fills the volume in */
 struct ub_ufs_gram g;        /* the run as the store will parse it */
 uint8_t no_reader;           /* EPIPE seen: nobody classifies, records are no longer written */
 uint8_t op, op_code;         /* current op index and its enum ub_ufs_op */
 uint8_t renamed;             /* this op issued a target rename */
 uint8_t replaced;            /* this op recorded P_REPLACED */
 uint8_t check_failed;        /* a check failed: no further provider call in this run */
 uint8_t unchecked;           /* a provider call since the last passing check */
 uint8_t last_call;           /* that call */
 uint8_t inited;              /* UFS_Init done */
 uint8_t diags;               /* stderr lines written (at most DIAG_MAX) */
};
static struct run R;
static uint8_t src_buf[UB_UFS_FILE_MAX + 1], cmp_buf[UB_UFS_FILE_MAX + 1];
static uint8_t raw_buf[UB_UFS_ANCHOR_BYTES], lib_buf[UB_UFS_ANCHOR_BYTES];
static uint8_t provider_buf[1024] __attribute__((aligned(8)));   /* GetMediaInfo output (model-level, unused) */
static uint8_t stat_buf[UB_UFS_STAT_BYTES] __attribute__((aligned(8)));   /* UFS_Stat output, read byte-wise */

static unsigned slen(const char *s) { unsigned n = 0; while (s[n]) n++; return n; }
static int same(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int prefix(const char *s, const char *p) { while (*p) if (*s++ != *p++) return 0; return 1; }
static int suffixed(char *out, unsigned cap, const char *a, const char *b) {
 unsigned n = slen(a), k = slen(b);
 if (n + k >= cap) return -1;
 for (unsigned i = 0; i < n; i++) out[i] = a[i];
 for (unsigned i = 0; i <= k; i++) out[n + i] = b[i];
 return 0;
}

/* ---- the one exit ----------------------------------------------------------------------------- */
enum { LEAVE_RUN = 0, LEAVE_LOST, LEAVE_NO_LAYER };
static int op_end(int cls, u32 aux);
/* Every exit after argv and descriptors were accepted. RUN: an op left open is ended first (its
 * post-check runs in op_end), then the code is the grammar's rule over the recorded ends; LOST: a
 * record could not be delivered or was refused: 10 after a target rename, else 14, nothing more;
 * NO_LAYER: UFS_Init failed (no record of this op). */
static void leave(int how) __attribute__((noreturn));
static void leave(int how) {
 if (how == LEAVE_LOST) ufs3_exit(R.renamed ? UB_UFS_UNKNOWN : UB_UFS_FAILED);
 if (how == LEAVE_NO_LAYER) ufs3_exit(UB_UFS_NO_LAYER);
 if (R.g.in_op) op_end(R.renamed ? UB_UFS_UNKNOWN : UB_UFS_FAILED, 0);
 ufs3_exit(ub_ufs_gram_exit(&R.g));
}

/* One record, whole, through the grammar, before the call it announces. Returns only when it was
 * written (or nobody reads any more: EPIPE). */
static void record(uint8_t phase, uint8_t call, int32_t rc, u32 aux) {
 struct ub_ufs_record r;
 uint8_t b[UB_UFS_RECORD_BYTES];
 long w;
 r.token = R.token; r.n = R.g.n; r.op = R.op; r.phase = phase; r.call = call; r.rc = rc; r.aux = aux;
 if (ub_ufs_gram_step(&R.g, &r)) leave(LEAVE_LOST);        /* never emit what the grammar refuses */
 if (R.no_reader) return;
 ub_ufs_record_put(b, &r);
 for (;;) {
  w = write(UB_UFS_FD_RECORDS, b, UB_UFS_RECORD_BYTES);
  if (w == (long)UB_UFS_RECORD_BYTES) return;
  if (w < 0 && *__errno_location() == T_EINTR) continue;
  if (w < 0 && *__errno_location() == T_EPIPE) { R.no_reader = 1; return; }
  leave(LEAVE_LOST);
 }
}
/* ---- diagnostics: one stderr line per terminal failure, at most DIAG_MAX ------------------------ */
#define DIAG_MAX 8u
static const char *const op_names[6] = {"?", "probe", "read", "load", "write", "mkdir"};
static const char *const call_names[UB_UFS_C_COUNT] = {
 "NONE", "INIT", "MEDIAINFO", "ANCHOR_OPEN", "ANCHOR_READ", "ANCHOR_CLOSE", "OPENDIR", "READDIR", "CLOSEDIR",
 "OPEN_SRC", "READ", "CLOSE_SRC", "OPEN_OLD", "OPEN_NEW", "WRITE", "CLOSE_NEW", "OPEN_BACK", "READ_BACK",
 "CLOSE_BACK", "UNLINK_NEW", "OPEN_TO", "CLOSE_TO", "UNLINK_STALE", "RENAME_R1", "RENAME_R2", "RENAME_BACK",
 "UNLINK_OLD", "MKDIR", "STAT", "RAW"};
static const char *const raw_kinds[5] = {"io", "io", "struct", "mirror", "cap"};   /* enum ub_vol_err */
struct line { unsigned n; char b[UB_UFS_PATH_MAX + 96]; };
static void put_s(struct line *l, const char *s) { while (*s && l->n < sizeof l->b - 1) l->b[l->n++] = *s++; }
static void put_u(struct line *l, u32 v) {                /* decimal without a division (no libgcc helper) */
 static const u32 pow10[10] = {1000000000u, 100000000u, 10000000u, 1000000u, 100000u, 10000u, 1000u, 100u, 10u, 1u};
 int started = 0;
 for (int i = 0; i < 10; i++) {
  char d = '0';
  while (v >= pow10[i]) { v -= pow10[i]; d++; }
  if (d != '0' || started || i == 9) { started = 1; if (l->n < sizeof l->b - 1) l->b[l->n++] = d; }
 }
}
static void put_hex(struct line *l, u32 v) {
 for (int i = 28; i >= 0 && l->n < sizeof l->b - 1; i -= 4) l->b[l->n++] = "0123456789abcdef"[(v >> i) & 15u];
}
/* "ufs3: op<i> <op> " (0 when the run's lines are spent) */
static int diag_begin(struct line *l) {
 if (R.diags >= DIAG_MAX) return 0;
 R.diags++;
 l->n = 0;
 put_s(l, "ufs3: op"); put_u(l, R.op); put_s(l, " "); put_s(l, op_names[R.op_code <= 5 ? R.op_code : 0]); put_s(l, " ");
 return 1;
}
static void diag_end(struct line *l, const char *path) {
 put_s(l, " "); put_s(l, path);
 l->b[l->n++] = '\n';
 if (write(2, l->b, l->n) < 0) {}                         /* best effort: stderr may be gone */
}
/* "ufs3: op<i> <op> <CALL> rc=<dec> (0x<hex>) <path>": the call's own native code */
static void diag_call(uint8_t call, int32_t rc, const char *path) {
 struct line l;
 if (!diag_begin(&l)) return;
 put_s(&l, call_names[call]); put_s(&l, " rc=");
 if (rc < 0) { put_s(&l, "-"); put_u(&l, 0u - (u32)rc); } else put_u(&l, (u32)rc);
 put_s(&l, " (0x"); put_hex(&l, (u32)rc); put_s(&l, ")");
 diag_end(&l, path);
}
/* "ufs3: op<i> <op> <what> <path>": a terminal failure without a failing call (a read-back that
 * differs, a RAM file that cannot be read or published) */
static void diag_note(const char *what, const char *path) {
 struct line l;
 if (diag_begin(&l)) { put_s(&l, what); diag_end(&l, path); }
}
/* A provider call failed: its line, then its record (rc -1, aux 0: the frozen record). */
static void call_fail(uint8_t call, int32_t rc, const char *path) {
 diag_call(call, rc, path);
 record(UB_UFS_P_CALL_FAIL, call, -1, 0);
}
/* The same record without a line, for a failure that is the expected answer rather than a terminal
 * one: W3's stale unlink when the stick has no <to>.old ("no such name"). */
static void call_fail_quiet(uint8_t call) { record(UB_UFS_P_CALL_FAIL, call, -1, 0); }
/* A raw volume read inside an op failed: "ufs3: op<i> <op> RAW <io|struct|mirror|cap> <path>", then
 * its record. No check follows inside the step: nothing happened on the stick since its check. */
static void raw_fail(int kind, const char *path) {
 struct line l;
 if (diag_begin(&l)) { put_s(&l, "RAW "); put_s(&l, raw_kinds[kind >= 1 && kind <= 4 ? kind : 0]); diag_end(&l, path); }
 record(UB_UFS_P_CALL_FAIL, UB_UFS_C_RAW, -1, 0);
}
/* UFS_Init once, when the first op needs the provider. Failing: no record, exit 3. */
static void provider(void) {
 if (R.inited) return;
 if (UFS_Init()) leave(LEAVE_NO_LAYER);
 R.inited = 1;
}

/* ---- provider calls of the ops (each marks that a check is owed) --------------------------------- */
static void owe(uint8_t call) { R.unchecked = 1; R.last_call = call; }
static int pv_open(uint8_t call, const char *p, u32 fl, u32 mode, u32 *h) { owe(call); return UFS_Open(p, fl, mode, h); }
static int pv_read(uint8_t call, u32 h, void *b, u64 n, u64 *d) { owe(call); return UFS_Read(h, b, n, d); }
static int pv_write(u32 h, const void *b, u64 n, u64 *d) { owe(UB_UFS_C_WRITE); return UFS_Write(h, b, n, d); }
static int pv_close(uint8_t call, u32 h) { owe(call); return UFS_Close(h); }
static int pv_stat(const char *p, void *st) { owe(UB_UFS_C_STAT); return UFS_Stat(p, st); }
static int pv_rename(uint8_t call, const char *a, const char *b) { owe(call); return UFS_Rename(a, b); }
static int pv_unlink(uint8_t call, const char *p) { owe(call); return UFS_Unlink(p); }
static int pv_mkdir(const char *p) { owe(UB_UFS_C_MKDIR); return UFS_MkDir(p, 0700u); }

/* ---- checks -------------------------------------------------------- */
/* The identity now against the expected one: mode r the sysfs part, mode v the full identity.
 * 1 same; else *mm. */
static int same_identity(int *mm) {
 struct ub_ufs_media k;
 int raw_ok = 1, st;
 if (R.mode == UB_UFS_MODE_VERIFIED && (R.expect.flags & UB_UFS_ID_VOLUME)) st = ufs3_identity(ufs3_root, &k, &raw_ok);
 else st = ub_ident_sysfs(ufs3_root, &k);
 if (st == UB_IDENT_NONE || st == UB_IDENT_AMBIGUOUS) { *mm = UB_UFS_MM_DISKS; return 0; }
 if (st != UB_IDENT_READABLE || !ub_ident_sysfs_same(&R.expect, &k)) { *mm = UB_UFS_MM_KERNEL; return 0; }
 if (!raw_ok) { *mm = UB_UFS_MM_RAW; return 0; }
 if ((R.expect.flags & UB_UFS_ID_VOLUME) && R.mode == UB_UFS_MODE_VERIFIED && !ub_ufs_media_same(&R.expect, &k)) {
  *mm = UB_UFS_MM_KERNEL; return 0;
 }
 return 1;
}
/* A discovering probe: the volume of the disk the sysfs sample named. 0 found (R.expect now names
 * it), else a mismatch code (a raw read error MM_RAW, retried; a structure without exactly one
 * supported volume MM_UNVERIFIABLE). */
static int discover(void) {
 struct ub_ufs_media k;
 int raw_ok, st = ufs3_identity(ufs3_root, &k, &raw_ok);
 if (st == UB_IDENT_NONE || st == UB_IDENT_AMBIGUOUS) return UB_UFS_MM_DISKS;
 if (st != UB_IDENT_READABLE || !ub_ident_sysfs_same(&R.expect, &k)) return UB_UFS_MM_KERNEL;
 if (!raw_ok) return UB_UFS_MM_RAW;
 if (!ub_ufs_media_verifiable(&k)) return UB_UFS_MM_UNVERIFIABLE;
 R.expect = k;
 return 0;
}
static const char *const anchors[] = {
#define UB_A(p) p,
 UB_UFS_ANCHOR_LIST(UB_A)
#undef UB_A
};
/* Reads up to cap bytes of /mnt/usb/<rel> through the mount (part of a check): 1 read (*got),
 * 0 absent, -1 error. */
static int mount_read(const char *rel, uint8_t *buf, u32 cap, u32 *got) {
 char path[UB_UFS_PATH_MAX + 1];
 u32 h;
 u64 done;
 int bad = 0;
 *got = 0;
 if (suffixed(path, sizeof path, "/mnt/usb/", rel)) return -1;
 if (UFS_Open(path, U_RDONLY, 0, &h)) return 0;   /* the raw side decides presence; see the tie */
 for (;;) {
  done = 0;
  if (UFS_Read(h, buf + *got, (u64)(cap - *got), &done) || done > (u64)(cap - *got)) { bad = 1; break; }
  if (!done) break;
  *got += (u32)done;
  if (*got == cap) break;
 }
 return UFS_Close(h) || bad ? -1 : 1;
}
/* The full tie's anchor comparison: 0 pass (*compared >= 1), else a mismatch code. */
static int anchor_tie(u32 *compared) {
 struct ufs3_raw raw;
 struct ub_vol vol;
 struct ub_vol_found f;
 *compared = 0;
 if (!ub_ufs_media_verifiable(&R.expect)) return UB_UFS_MM_UNVERIFIABLE;
 f.fs = R.expect.fs; f.lba = R.expect.vol_lba; f.vbr_digest = R.expect.vbr_digest; f.candidates = 1;
 f.incomplete = 0; f.io_error = 0;
 if (ufs3_raw_open(ufs3_root, R.expect.disk, R.expect.disk_sectors, &raw)) return UB_UFS_MM_RAW;
 if (ub_vol_open(&vol, &raw.dev, &f)) { ufs3_raw_close(&raw); return UB_UFS_MM_RAW; }   /* the check's own view, never hooked */
 for (unsigned i = 0; i < sizeof anchors / sizeof anchors[0] && *compared < UB_UFS_ANCHOR_MAX; i++) {
  struct ub_vol_entry e;
  u32 rawn = 0, libn = 0;
  int rp = ub_vol_lookup_path(&vol, anchors[i], &e), lp;
  if (rp < 0) { ufs3_raw_close(&raw); return UB_UFS_MM_RAW; }
  if (rp == 0 && (e.dir || vol.fs->read(&vol, &e, raw_buf, UB_UFS_ANCHOR_BYTES, &rawn))) {
   ufs3_raw_close(&raw);
   return UB_UFS_MM_RAW;
  }
  lp = mount_read(anchors[i], lib_buf, UB_UFS_ANCHOR_BYTES, &libn);
  if (lp < 0) { ufs3_raw_close(&raw); return UB_UFS_MM_VENDOR; }
  if ((rp == 0) != (lp == 1)) { ufs3_raw_close(&raw); return UB_UFS_MM_ANCHOR; }
  if (rp != 0) continue;                         /* absent on both sides */
  if (rawn != libn) { ufs3_raw_close(&raw); return UB_UFS_MM_ANCHOR; }
  for (u32 k = 0; k < rawn; k++) if (raw_buf[k] != lib_buf[k]) { ufs3_raw_close(&raw); return UB_UFS_MM_ANCHOR; }
  (*compared)++;
 }
 ufs3_raw_close(&raw);
 return *compared ? 0 : UB_UFS_MM_UNVERIFIABLE;
}
/* The check before or after `call`: 1 passed. The run's first check is its probe: in mode v the
 * full tie (discovering the volume first when the expected identity names none); it records
 * P_PROBE (a probe op: P_VOLUME right before it). A failure records P_CHECK_FAIL; the run then
 * makes no further provider call. */
static int check(uint8_t call) {
 int mm = 0;
 u32 compared = 0;
 int full = !R.g.probe_seen && R.mode == UB_UFS_MODE_VERIFIED;
 if (R.check_failed) return 0;
 if (!same_identity(&mm)) goto fail;                       /* K1 (sysfs only while discovering) */
 if (full && !(R.expect.flags & UB_UFS_ID_VOLUME) && (mm = discover()) != 0) goto fail;
 if (UFS_GetMediaInfo("/mnt/usb", provider_buf)) { mm = UB_UFS_MM_VENDOR; goto fail; }
 if (full && (mm = anchor_tie(&compared)) != 0) goto fail;
 if (!same_identity(&mm)) { if (mm == UB_UFS_MM_KERNEL || mm == UB_UFS_MM_DISKS) mm = UB_UFS_MM_BRACKET; goto fail; }
 if (!R.g.probe_seen) {
  if (full && R.op_code == UB_UFS_OP_PROBE) record(UB_UFS_P_VOLUME, UB_UFS_C_NONE, (int32_t)R.expect.vol_lba, R.expect.vbr_digest);
  record(UB_UFS_P_PROBE, call, full ? (int32_t)R.expect.fs : 0, full ? compared : 0);
 }
 R.unchecked = 0;
 return 1;
fail:
 R.check_failed = 1;
 record(UB_UFS_P_CHECK_FAIL, call, 0, (u32)mm);
 return 0;
}
/* The class when the op stops on a failed check: 13 before its first target rename, 10 after. */
static int lost(void) { return R.renamed ? UB_UFS_UNKNOWN : UB_UFS_CONTINUITY; }
/* Every op ends here: the post-check of any provider call since the last passing check, then P_END. */
static int op_end(int cls, u32 aux) {
 if (R.unchecked && !R.check_failed && !check(R.last_call)) {
  if (R.replaced) aux = UB_UFS_END_CLEANUP_UNVERIFIED;   /* DONE stays: the replacement was verified */
  else cls = lost();
 }
 R.unchecked = 0;
 record(UB_UFS_P_END, UB_UFS_C_NONE, cls, aux);
 return cls;
}

/* ---- names (and the firmware's two parking families) ---------------------------------------------- */
static char upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }
static int same_name(const char *a, const char *b) { while (*a && upper(*a) == upper(*b)) { a++; b++; } return !*a && !*b; }
static const char *extension(const char *s) { const char *dot = 0; for (; *s; s++) if (*s == '.') dot = s + 1; return dot ? dot : s; }
static int same_ext(const char *a, const char *b) { for (int i = 0; i < 3; i++) { if (upper(a[i]) != upper(b[i])) return 0; if (!a[i]) return 1; } return 1; }
static int is_tp(const char *e) { return upper(e[0]) == 'T' && upper(e[1]) == 'P' && e[2] >= '0' && e[2] <= '9' && !e[3]; }
static int short_stem(const char *entry, const char *name, const char *end) {
 unsigned n = 0;
 while (name < end && n < 8) { char c = *name++; if (c == '.' || c == ' ') continue; if (upper(entry[n]) != upper(c)) return 0; n++; }
 return n && entry[n] == '.';
}
static int hex_digit(char c) { c = upper(c); return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'); }
static int tail_alias(const char *entry, const char *name, const char *end) {
 char stem[16]; unsigned n = 0, t, k, j, p;
 for (const char *c = name; c < end && n < sizeof stem; c++) if (*c != '.' && *c != ' ') stem[n++] = upper(*c);
 for (t = 0; entry[t] && entry[t] != '.' && entry[t] != '~'; t++) {}
 if (!t || entry[t] != '~' || entry[t + 1] < '1' || entry[t + 1] > '9') return 0;
 for (k = t + 1; entry[k] >= '0' && entry[k] <= '9'; k++) {}
 if ((entry[k] && entry[k] != '.') || k > 8) return 0;
 for (j = 0; j < t && j < n && upper(entry[j]) == stem[j]; j++) {}
 if (j == t) return 1;
 if (!j || t > 6) return 0;
 for (p = j < 2 ? j : 2; p < t && hex_digit(entry[p]); p++) {}
 return p == t && t - (j < 2 ? j : 2) <= 4;
}
static int short_83(const char *entry) {
 unsigned stem = 0, ext = 0, dots = 0;
 for (; *entry; entry++) { if (*entry == '.') { if (++dots > 1) return 0; continue; } if (dots) ext++; else stem++; }
 return stem >= 1 && stem <= 8 && ext <= 3;
}
enum { TARGET = 1, PREVIOUS = 2, PARKED = 4 };
/* The exact names (any case): n (TARGET), n.old (PREVIOUS) and both parking families of DFAT's
 * replacing rename: stem(n).tpD, stem cut at n's last '.', and n.tpD (PARKED). */
static int exact_names(const char *entry, const char *name) {
 const char *a = entry, *b = name, *dot = 0;
 if (same_name(entry, name)) return TARGET;
 while (*b && upper(*a) == upper(*b)) { a++; b++; }
 if (!*b && same_name(a, ".old")) return PREVIOUS;
 if (!*b && a[0] == '.' && is_tp(a + 1)) return PARKED;                  /* n.tpD (also "foo.cfg.old" parked) */
 for (b = name; *b; b++) if (*b == '.') dot = b;
 if (dot) {
  unsigned k = (unsigned)(dot - name), j;
  for (j = 0; j < k && entry[j] && upper(entry[j]) == upper(name[j]); j++) {}
  if (j == k && entry[k] == '.' && is_tp(entry + k + 1)) return PARKED;  /* stem(n).tpD */
 }
 return 0;
}
/* The bits a listed name may stand for: the exact names, and for a short name (an entry without a
 * valid long name) every 8.3 alias it may be of n, n.old or a parking name. */
static int matching_names(const char *entry, const char *name) {
 const char *e, *dot = 0;
 int exact = exact_names(entry, name);
 if (exact) return exact;
 for (e = name; *e; e++) if (*e == '.') dot = e;
 if (!short_83(entry) || upper(entry[0]) != upper(name[0])) return 0;
 e = extension(entry);
 const char *stem_end = dot ? dot : name + slen(name);
 int base = tail_alias(entry, name, stem_end) || short_stem(entry, name, stem_end);
 int backup = tail_alias(entry, name, name + slen(name)) || short_stem(entry, name, name + slen(name));
 return (base && same_ext(e, extension(name)) ? TARGET : 0) | (backup && same_ext(e, "OLD") ? PREVIOUS : 0) |
        (base && is_tp(e) ? PARKED : 0) | (backup && is_tp(e) ? PARKED : 0);
}

/* ---- presence ----------------------------------------------------------------------------------- */
struct seen { const char *name; int bits; };
/* The raw walk's leaf matcher: the display name (the valid long name, else the 8.3 name: what a
 * listing shows) through matching_names, and the 8.3 name exactly. Never touches the volume. */
static int raw_name(void *ctx, const char *lfn, size_t lfn_len, const char *sfn, size_t sfn_len, const struct ub_vol_entry *e) {
 struct seen *m = ctx;
 (void)sfn_len; (void)e;
 m->bits |= lfn_len ? exact_names(lfn, m->name) | exact_names(sfn, m->name) : matching_names(sfn, m->name);
 return 0;
}
/* Stat of one name: rc 0 sets bit (*mode its type bits), UB_UFS_ENOENT sets nothing, anything else is
 * a failure (recorded; -1). */
static int stat_bits(const char *path, int bit, int *bits, u32 *mode) {
 int rc;
 for (unsigned i = 0; i < sizeof stat_buf; i++) stat_buf[i] = 0;
 rc = pv_stat(path, stat_buf);
 if (rc == UB_UFS_ENOENT) return 0;
 if (rc) { call_fail(UB_UFS_C_STAT, rc, path); return -1; }
 *bits |= bit;
 if (mode) *mode = ub_ufs_get32(stat_buf + UB_UFS_STAT_MODE_OFF) & UB_UFS_S_IFMT;
 return 0;
}
/* The folder of a stick path relative to /mnt/usb ("" the root) and its last name. */
static int split(const char *path, char *dir, const char **name) {
 unsigned n = slen(path), i, base = sizeof UB_UFS_STICK_PREFIX - 1;
 for (i = n; i > base && path[i - 1] != '/'; i--) {}
 if (i < base || i >= n || i - base > UB_UFS_PATH_MAX) return -1;
 for (unsigned j = base; j + 1 < i; j++) dir[j - base] = path[j];
 dir[i > base ? i - base - 1 : 0] = 0;
 *name = path + i;
 return 0;
}
/* The presence line: "ufs3: op<i> presence <path> raw=<bits> stat=<bits>" */
static void diag_views(const char *path, int raw, int st) {
 struct line l;
 l.n = 0;
 if (R.diags >= DIAG_MAX) return;
 R.diags++;
 put_s(&l, "ufs3: op"); put_u(&l, R.op); put_s(&l, " presence "); put_s(&l, path);
 put_s(&l, " raw="); put_u(&l, (u32)raw); put_s(&l, " stat="); put_u(&l, (u32)st);
 l.b[l.n++] = '\n';
 if (write(2, l.b, l.n) < 0) {}
}
/* May path exist? *bits = raw view | Stat view (TARGET, PREVIOUS; PARKED from the raw view only);
 * *prev_mode: the type bits Stat gave n.old (0 when absent). 0 decided; -1 a call failed (recorded:
 * a Stat failure owes the caller's op_end or unstage its check, a raw failure owes nothing);
 * -2 a check failed (recorded). The presence line goes out when the views disagree, or when
 * the answer shows a bit of `blocking` (the caller then unstages: the line is why). */
static int presence(const char *path, int blocking, int *bits, u32 *prev_mode) {
 char old[UB_UFS_PATH_MAX + 1], dir[UB_UFS_PATH_MAX + 1];
 const char *name;
 struct seen raw = {0, 0};
 int st = 0;
 *bits = 0; *prev_mode = 0;
 if (suffixed(old, sizeof old, path, ".old") || split(path, dir, &name)) return -1;   /* fit: checked by parse */
 raw.name = name;
 if (R.mode == UB_UFS_MODE_VERIFIED) {
  struct ufs3_raw dev;
  struct ub_vol vol;
  int kind, rc;
  if (!check(UB_UFS_C_RAW)) return -2;
  kind = ufs3_vol_open(ufs3_root, &R.expect, &dev, &vol);
  if (kind) { raw_fail(kind, path); return -1; }
  rc = ub_vol_walk_path(&vol, dir, raw_name, &raw);
  kind = vol.err;
  ufs3_raw_close(&dev);
  if (rc == -1) { raw_fail(kind, path); return -1; }      /* -2: the folder is a file: no names under it */
 } else if (!check(UB_UFS_C_STAT)) return -2;
 if (stat_bits(path, TARGET, &st, 0) || stat_bits(old, PREVIOUS, &st, prev_mode)) return -1;
 if (!check(UB_UFS_C_STAT)) return -2;
 *bits = raw.bits | st;
 if (R.mode == UB_UFS_MODE_VERIFIED && ((raw.bits & (TARGET | PREVIOUS)) != st || (*bits & blocking))) diag_views(path, raw.bits, st);
 return 0;
}
/* W1b's raw read-back: the staged file on the raw volume. 0 equal to src_buf, 1 absent, not a
 * regular file, another size or other bytes, -1 a raw error (*kind). Reads into cmp_buf. */
static int raw_readback(const char *temp, u32 len, int *kind) {
 struct ufs3_raw dev;
 struct ub_vol vol;
 struct ub_vol_entry e;
 u32 got = 0;
 int rc;
 *kind = ufs3_vol_open(ufs3_root, &R.expect, &dev, &vol);
 if (*kind) return -1;
 rc = ub_vol_lookup_path(&vol, temp + sizeof UB_UFS_STICK_PREFIX - 1, &e);
 if (rc == 0 && !e.dir && e.size == len) rc = vol.fs->read(&vol, &e, cmp_buf, len, &got) ? -1 : 0;
 else if (rc == 0) rc = 1;
 *kind = vol.err;
 ufs3_raw_close(&dev);
 if (rc) return rc < 0 ? -1 : 1;
 if (got != len) return 1;
 for (u32 i = 0; i < len; i++) if (cmp_buf[i] != src_buf[i]) return 1;
 return 0;
}

/* ---- RAM side ------------------------------------------------------------------------------ */
/* W1a: the RAM source whole, before the stick and before UFS_Init: a regular file (a FIFO, device
 * or folder is refused without reading), at most 1 MiB by its 64-bit size; the read stays bounded
 * whatever the size said. Bytes, or -1 unreadable / not a regular file, -2 over the limit. */
static long ram_load(const char *path, uint8_t *buf) {
 int fd = open(path, T_O_RDONLY | T_O_NONBLOCK);      /* a FIFO never blocks the open */
 struct ufs3_stat st;
 long n, total = 0;
 if (fd < 0) return -1;
 if (ufs3_fstat(fd, &st) || (st.mode & UFS3_S_IFMT) != UFS3_S_IFREG) { close(fd); return -1; }
 if (st.size > (int64_t)UB_UFS_FILE_MAX) { close(fd); return -2; }
 while ((n = read(fd, buf + total, (unsigned long)(UB_UFS_FILE_MAX + 1 - (u32)total))) > 0) {
  total += n;
  if (total > (long)UB_UFS_FILE_MAX) { close(fd); return -2; }
 }
 close(fd);
 return n < 0 ? -1 : total;
}
/* Publishes buf as path (temp + rename). 0 ok. */
static int ram_store(const char *path, const uint8_t *buf, u32 n) {
 char temp[UB_UFS_PATH_MAX + 8];
 int fd;
 u32 done = 0;
 if (suffixed(temp, sizeof temp, path, ".ufs")) return -1;
 fd = open(temp, T_O_WRONLY | T_O_CREAT | T_O_TRUNC, 0600);
 if (fd < 0) return -1;
 while (done < n) { long w = write(fd, buf + done, n - done); if (w <= 0) { close(fd); unlink(temp); return -1; } done += (u32)w; }
 if (close(fd) || rename(temp, path)) { unlink(temp); return -1; }
 return 0;
}

/* ---- ops: each ends only through op_end ---------------------------------------------------------- */
/* Reads the whole open stick file into cmp_buf. 0 ok (*n), 1 too large, -1 error (*native: the read's
 * code). Records nothing: the caller closes the handle first, then records. */
static int stick_read(uint8_t call, u32 h, u32 *n, int *native) {
 u64 done;
 *n = 0;
 *native = 0;
 for (;;) {
  done = 0;
  if ((*native = pv_read(call, h, cmp_buf + *n, (u64)(UB_UFS_FILE_MAX + 1 - *n), &done)) != 0) return -1;
  if (!done) return 0;
  if (done > (u64)(UB_UFS_FILE_MAX + 1 - *n)) return -1;
  *n += (u32)done;
  if (*n > UB_UFS_FILE_MAX) return 1;
 }
}
static int op_read(const char *from, const char *to, int load) {
 char old[UB_UFS_PATH_MAX + 1];
 const char *src = from;
 u32 h, n, prev_mode;
 int rc, closed, native, bits, p;
 if (!check(UB_UFS_C_OPEN_SRC)) return op_end(lost(), 0);
 if ((rc = pv_open(UB_UFS_C_OPEN_SRC, from, U_RDONLY, 0, &h)) != 0) {
  p = presence(from, 0, &bits, &prev_mode);              /* its check is the open's post-check */
  if (p == -2) return op_end(lost(), 0);
  if (p == -1) return op_end(UB_UFS_FAILED, 0);
  if (!bits) return op_end(UB_UFS_ABSENT, 0);
  if (!load || R.mode != UB_UFS_MODE_VERIFIED || bits != PREVIOUS || prev_mode != UB_UFS_S_IFREG ||
      suffixed(old, sizeof old, from, ".old")) {
   diag_call(UB_UFS_C_OPEN_SRC, rc, from);                 /* it may be there and did not open */
   return op_end(UB_UFS_FAILED, 0);
  }
  if (!check(UB_UFS_C_OPEN_OLD)) return op_end(lost(), 0);
  record(UB_UFS_P_FROM_OLD, UB_UFS_C_OPEN_OLD, 0, 0);
  src = old;
  if ((rc = pv_open(UB_UFS_C_OPEN_OLD, old, U_RDONLY, 0, &h)) != 0) { call_fail(UB_UFS_C_OPEN_OLD, rc, old); return op_end(UB_UFS_FAILED, 0); }
 }
 rc = stick_read(UB_UFS_C_READ, h, &n, &native);
 closed = pv_close(UB_UFS_C_CLOSE_SRC, h);                 /* the handle first, then its records */
 if (rc < 0) call_fail(UB_UFS_C_READ, native, src);
 if (closed) call_fail(UB_UFS_C_CLOSE_SRC, closed, src);
 if (!check(UB_UFS_C_CLOSE_SRC)) return op_end(lost(), 0);
 if (rc || closed) return op_end(rc == 1 && !closed ? UB_UFS_TOO_LARGE : UB_UFS_FAILED, 0);
 if (ram_store(to, cmp_buf, n)) { diag_note("RAM", to); return op_end(UB_UFS_FAILED, 0); }
 return op_end(UB_UFS_DONE, 0);
}
/* Removes the staged <to>.new under a passing check; op_end checks again; 14 (13 if a check fails). */
static int unstage(const char *temp) {
 int rc;
 if (!check(UB_UFS_C_UNLINK_NEW)) return op_end(lost(), 0);
 if ((rc = pv_unlink(UB_UFS_C_UNLINK_NEW, temp)) != 0) call_fail(UB_UFS_C_UNLINK_NEW, rc, temp);
 return op_end(UB_UFS_FAILED, 0);
}
/* W0..W6 for a source already loaded by W1a (len bytes in src_buf), UFS_Init done. */
static int op_write(const char *to, long len) {
 char temp[UB_UFS_PATH_MAX + 1], old[UB_UFS_PATH_MAX + 1];
 u32 h, n, done32 = 0, prev_mode;
 u64 done;
 int exists = 0, had_old = 0, bits, p, rc;
 suffixed(temp, sizeof temp, to, ".new"); suffixed(old, sizeof old, to, ".old");   /* fit: checked at W1a */
 if (!check(UB_UFS_C_OPEN_NEW)) return op_end(lost(), 0);                 /* W0 */
 if ((rc = pv_open(UB_UFS_C_OPEN_NEW, temp, U_WRONLY | U_CREAT | U_TRUNC, 0644, &h)) != 0) {
  call_fail(UB_UFS_C_OPEN_NEW, rc, temp);
  return op_end(UB_UFS_FAILED, 0);
 }
 while (done32 < (u32)len) {                                             /* W1 */
  u32 part = (u32)len - done32 < CHUNK ? (u32)len - done32 : CHUNK;
  done = 0;
  if ((rc = pv_write(h, src_buf + done32, part, &done)) != 0 || done != part) {
   pv_close(UB_UFS_C_CLOSE_NEW, h);                                      /* the handle first */
   call_fail(UB_UFS_C_WRITE, rc, temp);
   return unstage(temp);
  }
  done32 += part;
 }
 if ((rc = pv_close(UB_UFS_C_CLOSE_NEW, h)) != 0) { call_fail(UB_UFS_C_CLOSE_NEW, rc, temp); return unstage(temp); }
 if (!check(UB_UFS_C_OPEN_BACK)) return op_end(lost(), 0);                /* W1b: read back */
 if ((rc = pv_open(UB_UFS_C_OPEN_BACK, temp, U_RDONLY, 0, &h)) != 0) { call_fail(UB_UFS_C_OPEN_BACK, rc, temp); return unstage(temp); }
 {
  int native, kind, closed;
  rc = stick_read(UB_UFS_C_READ_BACK, h, &n, &native);
  closed = pv_close(UB_UFS_C_CLOSE_BACK, h);
  if (rc < 0) call_fail(UB_UFS_C_READ_BACK, native, temp);
  if (closed) call_fail(UB_UFS_C_CLOSE_BACK, closed, temp);
  if (rc < 0 || closed) return unstage(temp);
  {
   int differs = rc || n != (u32)len;                                   /* too large, or another size */
   for (u32 i = 0; !differs && i < n; i++) differs = cmp_buf[i] != src_buf[i];
   if (differs) { diag_note("READ_BACK differs", temp); return unstage(temp); }
  }
  /* the same file of the same bytes on the raw volume (the anchors of every later tie are
   * Helper's own files: a staged file the two views disagree on is never put in place) */
  p = raw_readback(temp, (u32)len, &kind);
  if (p < 0) { raw_fail(kind, temp); return unstage(temp); }
  if (p) { diag_note("RAW differs", temp); return unstage(temp); }
 }
 if (!check(UB_UFS_C_CLOSE_BACK)) return op_end(lost(), 0);
 record(UB_UFS_P_STAGED, UB_UFS_C_CLOSE_BACK, 0, (u32)len);
 if (!check(UB_UFS_C_OPEN_TO)) return op_end(lost(), 0);                  /* W2 */
 if (!pv_open(UB_UFS_C_OPEN_TO, to, U_RDONLY, 0, &h)) {
  exists = 1;
  if ((rc = pv_close(UB_UFS_C_CLOSE_TO, h)) != 0) { call_fail(UB_UFS_C_CLOSE_TO, rc, to); return unstage(temp); }
 }
 if (exists) {                                                           /* W3 */
  had_old = 1;
  if (!check(UB_UFS_C_UNLINK_STALE)) return op_end(lost(), 0);
  if ((rc = pv_unlink(UB_UFS_C_UNLINK_STALE, old)) != 0) {
   if (rc == UB_UFS_ENOENT) call_fail_quiet(UB_UFS_C_UNLINK_STALE);     /* no .old: the usual overwrite */
   else call_fail(UB_UFS_C_UNLINK_STALE, rc, old);
   p = presence(to, PREVIOUS, &bits, &prev_mode);                        /* its check is the unlink's post-check */
   if (p == -2) return op_end(lost(), 0);
   if (p == -1 || (bits & PREVIOUS)) return unstage(temp);
  }
 } else {                                                                /* W3' */
  p = presence(to, ~PREVIOUS, &bits, &prev_mode);
  if (p == -2) return op_end(lost(), 0);
  if (p == -1 || (bits & ~PREVIOUS)) return unstage(temp);
  had_old = (bits & PREVIOUS) != 0;                                      /* a previous copy may be there */
 }
 if (exists) {                                                           /* W4 */
  if (!check(UB_UFS_C_RENAME_R1)) return op_end(lost(), 0);
  record(UB_UFS_P_REPLACE_INTENT, UB_UFS_C_RENAME_R1, 0, 0);
  R.renamed = 1;
  if ((rc = pv_rename(UB_UFS_C_RENAME_R1, to, old)) != 0) { call_fail(UB_UFS_C_RENAME_R1, rc, to); return op_end(UB_UFS_UNKNOWN, 0); }
 }
 if (!check(UB_UFS_C_RENAME_R2)) return op_end(lost(), 0);               /* W5 */
 if (!exists) {
  record(UB_UFS_P_REPLACE_INTENT, UB_UFS_C_RENAME_R2, 0, 0);
  R.renamed = 1;
 }
 if ((rc = pv_rename(UB_UFS_C_RENAME_R2, temp, to)) != 0) {              /* <to>.new -> <to> */
  call_fail(UB_UFS_C_RENAME_R2, rc, to);
  if (!exists) return op_end(UB_UFS_UNKNOWN, 0);
  if (!check(UB_UFS_C_RENAME_BACK)) return op_end(UB_UFS_UNKNOWN, 0);
  if ((rc = pv_rename(UB_UFS_C_RENAME_BACK, old, to)) != 0) { call_fail(UB_UFS_C_RENAME_BACK, rc, to); return op_end(UB_UFS_UNKNOWN, 0); }
  if (!check(UB_UFS_C_RENAME_BACK)) return op_end(UB_UFS_UNKNOWN, 0);
  return op_end(UB_UFS_RESTORED, 0);
 }
 if (!check(UB_UFS_C_RENAME_R2)) return op_end(UB_UFS_UNKNOWN, 0);       /* W6 */
 record(UB_UFS_P_REPLACED, UB_UFS_C_RENAME_R2, 0, 0);
 R.replaced = 1;
 if (had_old && (rc = pv_unlink(UB_UFS_C_UNLINK_OLD, old)) != 0) {       /* advisory; none when none was there */
  call_fail(UB_UFS_C_UNLINK_OLD, rc, old);
  return op_end(UB_UFS_DONE, UB_UFS_END_CLEANUP_UNVERIFIED);            /* the run ends after it */
 }
 return op_end(UB_UFS_DONE, 0);                                          /* its post-check: CLEANUP_UNVERIFIED on failure */
}
/* mkdir (mode v): UFS_MkDir; an error may mean "already there", so the folder is confirmed by both
 * views in one bracket: check, the raw lookup, UFS_Stat, check. DONE iff both show a folder. Every
 * FAILED end after a failed MkDir prints MkDir's own native code last: the record carries none. */
static int op_mkdir(const char *dir) {
 struct ufs3_raw dev;
 struct ub_vol vol;
 struct ub_vol_entry e;
 int kind, rc, mk, raw_dir, st_dir;
 if (!check(UB_UFS_C_MKDIR)) return op_end(lost(), 0);
 if (!(mk = pv_mkdir(dir))) return op_end(UB_UFS_DONE, 0);
 if (!check(UB_UFS_C_RAW)) return op_end(lost(), 0);
 kind = ufs3_vol_open(ufs3_root, &R.expect, &dev, &vol);
 if (kind) { raw_fail(kind, dir); diag_call(UB_UFS_C_MKDIR, mk, dir); return op_end(UB_UFS_FAILED, 0); }
 rc = ub_vol_lookup_path(&vol, dir + sizeof UB_UFS_STICK_PREFIX - 1, &e);
 kind = vol.err;
 ufs3_raw_close(&dev);
 if (rc < 0) { raw_fail(kind, dir); diag_call(UB_UFS_C_MKDIR, mk, dir); return op_end(UB_UFS_FAILED, 0); }
 raw_dir = rc == 0 && e.dir;
 for (unsigned i = 0; i < sizeof stat_buf; i++) stat_buf[i] = 0;
 rc = pv_stat(dir, stat_buf);
 if (rc && rc != UB_UFS_ENOENT) { call_fail(UB_UFS_C_STAT, rc, dir); diag_call(UB_UFS_C_MKDIR, mk, dir); return op_end(UB_UFS_FAILED, 0); }
 st_dir = !rc && (ub_ufs_get32(stat_buf + UB_UFS_STAT_MODE_OFF) & UB_UFS_S_IFMT) == UB_UFS_S_IFDIR;
 if (!check(UB_UFS_C_STAT)) return op_end(lost(), 0);
 if (raw_dir != st_dir) diag_views(dir, raw_dir, st_dir);
 if (!raw_dir || !st_dir) diag_call(UB_UFS_C_MKDIR, mk, dir);              /* not confirmed: why MkDir failed */
 return op_end(raw_dir && st_dir ? UB_UFS_DONE : UB_UFS_FAILED, 0);
}

/* ---- argv and descriptors -------------------------------------------------------------------- */
static int path_ok(const char *p, const char *pre) {
 unsigned n = slen(p), comp = 0;
 if (!prefix(p, pre) || n + 4 > UB_UFS_PATH_MAX) return 0;
 for (const char *c = p + slen(pre);; c++) {
  if (*c == '/' || !*c) {
   if (!comp) return 0;
   if (comp <= 2 && c[-1] == '.' && (comp == 1 || c[-2] == '.')) return 0;   /* "." and ".." */
   comp = 0;
   if (!*c) return 1;
   continue;
  }
  if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '.' || *c == '_' || *c == '-')) return 0;
  if (++comp > 64) return 0;
 }
}
static int hex8(const char *s, u32 *v) {
 u32 x = 0;
 for (int i = 0; i < 8; i++) {
  char c = s[i];
  x <<= 4;
  if (c >= '0' && c <= '9') x |= (u32)(c - '0'); else if (c >= 'a' && c <= 'f') x |= (u32)(c - 'a' + 10); else return -1;
 }
 if (s[8]) return -1;
 *v = x;
 return 0;
}
/* fd 3: a FIFO open for writing. fd 4: the lock file's inode (device and inode equal those of a
 * fresh no-follow open of UB_UFS_LOCK_PATH, so a replaced path or another file fails), held by
 * someone (the fresh description's flock fails with EWOULDBLOCK, any other error refuses), and that
 * someone is fd 4's description (flock on it succeeds). */
static int descriptors_ok(void) {
 struct ufs3_stat a, b;
 int fresh, other, err;
 if (ufs3_fstat(UB_UFS_FD_RECORDS, &a) || (a.mode & UFS3_S_IFMT) != UFS3_S_IFIFO) return 0;
 if (ufs3_access_mode(UB_UFS_FD_RECORDS) != 1) return 0;
 if (ufs3_fstat(UB_UFS_FD_LOCK, &a) || (a.mode & UFS3_S_IFMT) != UFS3_S_IFREG) return 0;
 fresh = ufs3_open_nofollow_rw(UB_UFS_LOCK_PATH);
 if (fresh < 0) return 0;
 if (ufs3_fstat(fresh, &b) || a.dev != b.dev || a.ino != b.ino) { close(fresh); return 0; }
 other = flock(fresh, T_LOCK_EX | T_LOCK_NB);
 err = other ? ufs3_errno() : 0;
 close(fresh);
 if (other == 0 || err != UFS3_EWOULDBLOCK) return 0;    /* nobody held it, or it could not be asked */
 return flock(UB_UFS_FD_LOCK, T_LOCK_EX | T_LOCK_NB) == 0;
}
static int ends_old(const char *p) {
 unsigned n = slen(p);
 return n >= 4 && upper(p[n - 4]) == '.' && upper(p[n - 3]) == 'O' && upper(p[n - 2]) == 'L' && upper(p[n - 1]) == 'D';
}
struct parsed { uint8_t op, stop; const char *a, *b; };
static int parse(int argc, char **argv, struct parsed *ops, unsigned *count) {
 uint8_t raw[UB_UFS_MEDIA_BYTES];
 int i = 5;
 if (argc < 6 || !same(argv[1], "v3") || (argv[2][0] != 'r' && argv[2][0] != 'v') || argv[2][1] ||
     hex8(argv[3], &R.token) || slen(argv[4]) != UB_UFS_MEDIA_HEX || ub_ufs_hex_get(raw, argv[4])) return -1;
 R.mode = argv[2][0];
 ub_ufs_media_get(raw, &R.expect);
 if (!ub_ufs_media_readable(&R.expect)) return -1;
 *count = 0;
 while (i < argc) {
  struct parsed *p = &ops[*count];
  const char *name = argv[i];
  unsigned n = slen(name);
  if (*count == UB_UFS_OPS_MAX) return -1;
  p->stop = n && name[n - 1] == '!';
  p->a = p->b = 0;
  {
   static const struct { const char *name; uint8_t op, args; } known[] = {
    {"probe", UB_UFS_OP_PROBE, 0}, {"read", UB_UFS_OP_READ, 2}, {"load", UB_UFS_OP_LOAD, 2},
    {"write", UB_UFS_OP_WRITE, 2}, {"mkdir", UB_UFS_OP_MKDIR, 1}};
   unsigned k;
   for (k = 0; k < 5; k++) if (prefix(name, known[k].name) && n == slen(known[k].name) + p->stop) break;
   if (k == 5 || i + known[k].args >= argc) return -1;
   p->op = known[k].op;
   if (known[k].args >= 1) p->a = argv[i + 1];
   if (known[k].args >= 2) p->b = argv[i + 2];
   i += 1 + known[k].args;
  }
  if (ub_ufs_op_writes(p->op) && R.mode != UB_UFS_MODE_VERIFIED) return -1;
  if (R.mode != UB_UFS_MODE_VERIFIED && p->a && ends_old(p->a)) return -1;     /* .old is read only in mode v */
  if ((p->op == UB_UFS_OP_READ || p->op == UB_UFS_OP_LOAD) &&
      (!p->a || !p->b || !path_ok(p->a, UB_UFS_STICK_PREFIX) || !path_ok(p->b, UB_UFS_RAM_PREFIX))) return -1;
  if (p->op == UB_UFS_OP_WRITE && (!p->a || !p->b || !path_ok(p->a, UB_UFS_RAM_PREFIX) || !path_ok(p->b, UB_UFS_STICK_PREFIX) ||
                                   !ub_ufs_owned(p->b))) return -1;                 /* owned destinations only */
  if (p->op == UB_UFS_OP_MKDIR && (!p->a || !path_ok(p->a, UB_UFS_STICK_PREFIX) || !ub_ufs_owned(p->a))) return -1;
  (*count)++;
 }
 /* mode v without a known volume: only a run that discovers it first (its op 0 a probe) */
 if (R.mode == UB_UFS_MODE_VERIFIED && !(R.expect.flags & UB_UFS_ID_VOLUME) && (!*count || ops[0].op != UB_UFS_OP_PROBE)) return -1;
 return *count ? 0 : -1;
}

int ufs3_main(int argc, char **argv) {
 struct parsed ops[UB_UFS_OPS_MAX];
 struct ub_ufs_gram_ctx gc;
 unsigned count = 0;
 uint8_t *z = (uint8_t *)&R;
 for (unsigned i = 0; i < sizeof R; i++) z[i] = 0;
 signal(T_SIGPIPE, (void (*)(int))1);                                  /* SIG_IGN */
 if (parse(argc, argv, ops, &count) || !descriptors_ok()) return UB_UFS_USAGE;
 z = (uint8_t *)&gc;
 for (unsigned i = 0; i < sizeof gc; i++) z[i] = 0;
 gc.mode = (uint8_t)R.mode; gc.count = (uint8_t)count; gc.known = (R.expect.flags & UB_UFS_ID_VOLUME) != 0;
 gc.pinned_fs = R.expect.fs; gc.pinned_lba = R.expect.vol_lba; gc.pinned_digest = R.expect.vbr_digest;
 gc.disk_sectors = R.expect.disk_sectors;
 for (unsigned i = 0; i < count; i++) { gc.opc[i] = ops[i].op; gc.stop[i] = ops[i].stop; }
 ub_ufs_gram_init(&R.g, &gc, R.token);
 for (unsigned i = 0; i < count; i++) {
  int cls;
  R.op = (uint8_t)i; R.op_code = ops[i].op; R.renamed = 0; R.replaced = 0;
  if (ops[i].op == UB_UFS_OP_WRITE) {
   /* W1a before the provider and before BEGIN: a source that cannot be written ends the op here */
   char t[UB_UFS_PATH_MAX + 1];
   long len = -3;
   if (!suffixed(t, sizeof t, ops[i].b, ".new") && !suffixed(t, sizeof t, ops[i].b, ".old")) len = ram_load(ops[i].a, src_buf);
   if (len < 0) {
    record(UB_UFS_P_BEGIN, UB_UFS_C_NONE, 0, ops[i].op);
    if (len == -1) diag_note("RAM", ops[i].a);                         /* unreadable, or not a regular file */
    cls = op_end(len == -2 ? UB_UFS_TOO_LARGE : len == -3 ? UB_UFS_USAGE : UB_UFS_FAILED, 0);
   } else {
    provider();
    record(UB_UFS_P_BEGIN, UB_UFS_C_NONE, 0, ops[i].op);
    cls = op_write(ops[i].b, len);
   }
  } else {
   provider();
   record(UB_UFS_P_BEGIN, UB_UFS_C_NONE, 0, ops[i].op);
   switch (ops[i].op) {
   case UB_UFS_OP_PROBE: cls = check(UB_UFS_C_MEDIAINFO) ? op_end(UB_UFS_DONE, 0) : op_end(lost(), 0); break;
   case UB_UFS_OP_READ: cls = op_read(ops[i].a, ops[i].b, 0); break;
   case UB_UFS_OP_LOAD: cls = op_read(ops[i].a, ops[i].b, 1); break;
   default: cls = op_mkdir(ops[i].a); break;
   }
  }
  if (R.check_failed || ub_ufs_gram_stops(&gc, i, (uint8_t)cls, R.g.op[i].cleanup)) break;
 }
 leave(LEAVE_RUN);
}

/* Entry without libc start files (as v1), and the run's one exit (exit_group). */
#ifndef UB_HOST_TEST
__asm__(
 ".text\n.arm\n.align 2\n.global _start\n.type _start,%function\n"
 "_start:\n"
 " mov fp,#0\n"
 " mov lr,#0\n"
 " ldr r0,[sp]\n"
 " add r1,sp,#4\n"
 " bic sp,sp,#7\n"
 " blx ufs3_main\n"
 ".global ufs3_exit\n.type ufs3_exit,%function\n"
 "ufs3_exit:\n"
 " mov r7,#248\n"
 " svc #0\n"
);
#endif
