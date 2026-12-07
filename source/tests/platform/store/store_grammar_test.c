/* The record grammar (platform/store/ufs_grammar.h), exhaustively.
 *
 * What it covers, and no more: exhaustive over its fixture (the decision scripts, the stick and RAM
 * states below, runs of 1..NMAX ops) and over the mutations listed in 3.
 * 1. Emission: the real tool (tools/ufs/ufs3.c, in-process, its exit caught) runs against a fake libufs
 *    driven by a decision script: every provider call (UFS_Stat included), every vendor presence check
 *    and every read-back of a staged .new may succeed or fail (or return other bytes); every in-op raw
 *    view (a presence walk, mkdir's lookup, W1b's raw read-back) may fail, or differ from the mount (a
 *    raw-only parking name, a staged file with another byte, the folder missing), so presence views may
 *    disagree. The raw image follows the mount (fake_stick.h). No folder handle exists: the fake has none.
 *    No call record repeats within an op. A depth-first search over
 *    the scripts enumerates every record sequence each op can emit (up to MAXFAIL failures per op),
 *    per opcode, per mode, with a known volume and after a discovery probe, as the run's first checking
 *    op or a later one, over the stick and RAM states that change its path (an oversized stick file
 *    included). Every emitted run is re-parsed by a fresh grammar and must be complete with the exit
 *    code the tool gave.
 * 2. Composition: runs of up to NMAX ops are built from those op segments by the dispatcher rules
 *    (ub_ufs_gram_stops, ub_ufs_gram_exit: the same functions the tool's dispatcher uses, so this part
 *    checks the grammar against itself; the rules are checked against the tool's behaviour in 1 and in
 *    store_ufs3_test), plus argv refused (exit 2, no record) and UFS_Init failing at the first op that
 *    needs the provider (exit 3). Each is a valid trace with an outcome computed from its own records
 *    (not by the classifier); the classifier must return exactly that outcome.
 * 3. Mutation: every valid trace gets every single-record deletion, duplication, adjacent swap and
 *    truncation (keeping its exit status, and as a signal death), every other exit status of a fixed
 *    set (127 included) also on every cut at an op boundary, every record with a field out of its domain
 *    (one-op runs: also every other phase and call), every other END class, and after a dispatcher stop
 *    every emitted segment of the next op as a tail. Unless the mutant is itself a valid trace (then:
 *    exactly its outcome), the grammar must not accept it as a complete run, the classifier must never
 *    publish VERIFIED, never DONE/ABSENT for an op unless the mutant's records up to that op's END are
 *    an emittable prefix with that END, and never FAILED (before replace) for a write that reached its
 *    intent in the original, except where truncation by a signal makes that the truth. A substituted
 *    END class is judged leniently (the table may admit a class this fixture never produced, and the
 *    END is then the claim itself): only the VERIFIED and FAILED-past-intent rules apply.
 * GT_DUMP=1 prints the emitted op segments instead (a diagnostic). Runs in a private /tmp (bwrap). */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include "tests/platform/store/fat32_image.h"
#include "tests/platform/store/fake_stick.h"
#include "platform/store/ufs_grammar.h"
#include "tools/ufs/ufs3_disk.h"
#include "platform/store/ident.h"

int ufs3_main(int argc, char **argv);
extern const char *ufs3_root;
static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL store_grammar_test:%d: %s\n", __LINE__, #c); failures++; } } while (0)
#define ROOT "/tmp/gram"
#define MNT ROOT "/mnt"
#define JOB UB_UFS_RAM_PREFIX
#define VOL_SECTORS 70000u
#define MAXFAIL 4
#define MAXREC 64
#define NMAX 2

/* ---- the tool's exit, caught ------------------------------------------------------------------- */
static jmp_buf jb;
static int exit_code;
void ufs3_exit(int code) __attribute__((noreturn));
void ufs3_exit(int code) { exit_code = code; longjmp(jb, 1); }

/* ---- the decision script and the fake libufs ----------------------------------------------------- */
static uint8_t script[128];
static int script_len, pos, points, fails_in_run, init_fail;
static int decide(void) {
 int f = pos < script_len ? script[pos] : 0;
 pos++;
 if (pos > points) points = pos;
 if (f) fails_in_run++;
 return f;
}
static int map(const char *path, char *out) {
 if (strncmp(path, "/mnt/usb", 8)) return -1;
 snprintf(out, 300, "%s%s", MNT, path + 8);
 return 0;
}
static int dirty = 1;                            /* the raw image no longer follows the mount */
int UFS_Init(void) { return init_fail ? -1 : 0; }
int UFS_Open(const char *path, unsigned flags, unsigned mode, unsigned *h) {
 char p[300]; int fd;
 struct stat st;
 (void)mode;
 if (decide() || map(path, p)) return -1;
 if (!stat(p, &st) && S_ISDIR(st.st_mode)) return -1;              /* a folder is no file */
 fd = open(p, flags ? (O_WRONLY | O_CREAT | O_TRUNC) : O_RDONLY, 0644);
 if (fd < 0) return -1;
 if (flags) dirty = 1;
 *h = (unsigned)fd;
 return 0;
}
int UFS_Read(unsigned h, void *buf, unsigned long long n, unsigned long long *done) {
 ssize_t r;
 if (decide()) return -1;
 r = read((int)h, buf, n > 65536 ? 65536 : n);
 if (r < 0) return -1;
 if (r > 0) {                                    /* a staged .new may read back different bytes */
  char link[64], target[300]; ssize_t k;
  snprintf(link, sizeof link, "/proc/self/fd/%u", h);
  k = readlink(link, target, sizeof target - 1);
  if (k > 4 && !memcmp(target + k - 4, ".new", 4) && decide()) ((unsigned char *)buf)[0] ^= 0x20;
 }
 *done = (unsigned long long)r;
 return 0;
}
int UFS_Write(unsigned h, const void *buf, unsigned long long n, unsigned long long *done) {
 ssize_t r;
 if (decide()) return -1;
 r = write((int)h, buf, n);
 if (r < 0) return -1;
 dirty = 1;
 *done = (unsigned long long)r;
 return 0;
}
int UFS_Close(unsigned h) { int f = decide(); close((int)h); return f ? -1 : 0; }
int UFS_Rename(const char *a, const char *b) {
 char p[300], q[300];
 if (decide() || map(a, p) || map(b, q)) return -1;
 dirty = 1;
 return rename(p, q) ? -1 : 0;
}
int UFS_Unlink(const char *a) { char p[300]; if (decide() || map(a, p)) return -1; dirty = 1; return unlink(p) ? -1 : 0; }
int UFS_MkDir(const char *a, unsigned mode) { char p[300]; if (decide() || map(a, p)) return -1; dirty = 1; return mkdir(p, mode) ? -1 : 0; }
int UFS_GetMediaInfo(const char *path, void *out) { (void)path; (void)out; return decide() ? -1 : 0; }
/* stock F13: no such name 0xffffd886; a failure is any other nonzero code */
int UFS_Stat(const char *path, void *out) {
 char p[300]; struct stat st; uint8_t *o = out;
 if (decide() || map(path, p)) return (int)0xffffd75fu;
 if (stat(p, &st)) return (int)0xffffd886u;
 memset(o, 0, 104);
 ub_ufs_put32(o + 0x10, S_ISDIR(st.st_mode) ? 0x41ffu : 0x81ffu);
 ub_ufs_put32(o + 0x30, (uint32_t)st.st_size);
 return 0;
}
/* Every in-op raw view: it may fail (an I/O error), or differ from the mount; else the image follows
 * the mount. Two decision points. */
static int raw_view(void) {
 if (decide()) return 1;
 if (decide()) {
  struct fs_ovs d;
  d.n = 0;
  fs_ov_add(&d, FS_EXTRA, "sub/ub820_t.tp0", 0);                     /* a parking name only the raw volume shows */
  fs_ov_add(&d, FS_FLIP, "sub/ub820_t.cfg.new", 0);                  /* the staged file differs */
  fs_ov_add(&d, FS_HIDE, "ub820", 0);                                /* the folder is missing */
  fs_sync(MNT, ROOT "/dev/sda", &d);
  dirty = 1;
  return 0;
 }
 if (dirty) { fs_sync(MNT, ROOT "/dev/sda", 0); dirty = 0; }
 return 0;
}

/* ---- the world ----------------------------------------------------------------------------------- */
static struct ub_ufs_media EXPECT, SYSFS;
static const char *MENU = "[external_subtitles]\nposition=-8\n";
static int sh(const char *c) { return system(c); }
static void put(const char *rel, const char *text) {
 char p[300]; FILE *f;
 snprintf(p, sizeof p, "%s/%s", MNT, rel);
 f = fopen(p, "w"); if (f) { fputs(text, f); fclose(f); }
}
static void world_once(void) {
 int raw_ok;
 sh("rm -rf " ROOT " /tmp/.ub820 && mkdir -p " ROOT "/sys/block/sda " ROOT "/dev " MNT "/sub /tmp/.ub820/store/job && chmod 700 /tmp/.ub820 /tmp/.ub820/store /tmp/.ub820/store/job");
 if (symlink("../../../0:0:0:0", ROOT "/sys/block/sda/device")) perror("symlink");
 { FILE *s = fopen(ROOT "/sys/block/sda/size", "w"); fprintf(s, "%u\n", VOL_SECTORS + 4096u); fclose(s); }
 put("sub/ub820_menu.cfg", MENU);
 fs_sync(MNT, ROOT "/dev/sda", 0); dirty = 0;
 ufs3_root = ROOT;
 ufs3_vol_open_hook = raw_view;
 ufs3_identity(ROOT, &EXPECT, &raw_ok);
 ub_ident_sysfs(ROOT, &SYSFS);
}
/* stick states that change an op's path */
enum { ENV_PRESENT = 0, ENV_ABSENT, ENV_OLD_ONLY, ENV_ABSENT_OLD, ENV_PRESENT_OLD, ENV_RAM_BLOCKED, ENV_RAM_BLOCKED_OLD,
       ENV_STICK_LARGE, ENV_SRC_MISSING, ENV_SRC_LARGE, ENV_COUNT };
/* Empties a folder tree (two levels are all the worlds use), without a shell: the reset runs per tool run. */
static void empty_dir(const char *dir, int remove_self) {
 DIR *d = opendir(dir);
 struct dirent *e;
 char p[400];
 while (d && (e = readdir(d))) {
  if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
  snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
  if (unlink(p)) empty_dir(p, 1);
 }
 if (d) closedir(d);
 if (remove_self) rmdir(dir);
}
static void world_reset(int env) {
 empty_dir(MNT, 0); empty_dir(JOB, 0);
 mkdir(MNT "/sub", 0755);
 put("sub/ub820_menu.cfg", MENU);
 dirty = 1;
 if (env == ENV_PRESENT || env == ENV_PRESENT_OLD || env == ENV_RAM_BLOCKED) { put("sub/ub820_t.cfg", "target\n"); mkdir(MNT "/ub820", 0755); }
 if (env == ENV_OLD_ONLY || env == ENV_ABSENT_OLD || env == ENV_PRESENT_OLD || env == ENV_RAM_BLOCKED_OLD) put("sub/ub820_t.cfg.old", "older\n");
 if (env == ENV_STICK_LARGE) {                                                /* a stick source over 1 MiB */
  char p[300]; int fd;
  snprintf(p, sizeof p, "%s/sub/ub820_t.cfg", MNT);
  fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0 || ftruncate(fd, UB_UFS_FILE_MAX + 1)) perror("stick large");
  if (fd >= 0) close(fd);
 }
 if (env == ENV_RAM_BLOCKED || env == ENV_RAM_BLOCKED_OLD)                    /* a read's output cannot be published */
  for (int i = 0; i < 2; i++) { char p[64]; snprintf(p, sizeof p, JOB "o%d", i); mkdir(p, 0700); snprintf(p, sizeof p, JOB "o%d/x", i); mkdir(p, 0700); }
 if (env != ENV_SRC_MISSING) { FILE *s = fopen(JOB "src", "w"); fputs("payload\n", s); fclose(s); }
 if (env == ENV_SRC_LARGE) { int fd = open(JOB "src", O_WRONLY); if (ftruncate(fd, UB_UFS_FILE_MAX + 1)) perror("big"); close(fd); }
}

/* ---- running the tool in-process ------------------------------------------------------------------ */
struct rec { uint8_t op, phase, call; int32_t rc; uint32_t aux; };
struct trace { uint8_t n, code; struct rec r[MAXREC]; };
static int pipefd[2];
static void descriptors(void) {
 int p[2], lock = open(UB_UFS_LOCK_PATH, O_CREAT | O_RDWR, 0600);
 if (pipe2(p, O_NONBLOCK)) perror("pipe");
 pipefd[0] = fcntl(p[0], F_DUPFD, 20); pipefd[1] = fcntl(p[1], F_DUPFD, 20); lock = fcntl(lock, F_DUPFD, 20);   /* clear of 3 and 4 */
 close(p[0]); close(p[1]);
 dup2(pipefd[1], 3); dup2(lock, 4);
 flock(4, LOCK_EX | LOCK_NB);
 { int dn = open("/dev/null", O_WRONLY); dup2(dn, 2); close(dn); }   /* the tool's stderr lines (P6 tests them) */
}
static const char *opname[6] = {"", "probe", "read", "load", "write", "mkdir"};
static void run_tool(char mode, const struct ub_ufs_media *expect, const uint8_t *opc, const uint8_t *stop, int count, struct trace *t) {
 char hex[65], m[2] = {mode, 0}, names[4][8];
 char *argv[24];
 int argc = 0;
 uint8_t raw[32], b[16];
 ub_ufs_media_put(raw, expect); ub_ufs_hex_put(hex, raw); hex[64] = 0;
 argv[argc++] = (char *)"ufs"; argv[argc++] = (char *)"v3"; argv[argc++] = m; argv[argc++] = (char *)"0badc0de"; argv[argc++] = hex;
 for (int i = 0; i < count; i++) {
  snprintf(names[i], sizeof names[i], "%s%s", opname[opc[i]], stop[i] ? "!" : "");
  argv[argc++] = names[i];
  switch (opc[i]) {
  case UB_UFS_OP_READ: case UB_UFS_OP_LOAD: argv[argc++] = (char *)"/mnt/usb/sub/ub820_t.cfg"; argv[argc++] = i ? (char *)JOB "o1" : (char *)JOB "o0"; break;
  case UB_UFS_OP_WRITE: argv[argc++] = (char *)JOB "src"; argv[argc++] = (char *)"/mnt/usb/sub/ub820_t.cfg"; break;
  case UB_UFS_OP_MKDIR: argv[argc++] = (char *)"/mnt/usb/ub820"; break;
  default: break;
  }
 }
 argv[argc] = 0;
 pos = 0; fails_in_run = 0; exit_code = -1;
 if (!setjmp(jb)) exit_code = ufs3_main(argc, argv);
 memset(t, 0, sizeof *t);
 t->code = (uint8_t)exit_code;
 while (read(pipefd[0], b, 16) == 16) {
  struct ub_ufs_record r;
  ub_ufs_record_get(b, 0x0badc0deu, &r);
  if (t->n < MAXREC) { t->r[t->n].op = r.op; t->r[t->n].phase = r.phase; t->r[t->n].call = r.call; t->r[t->n].rc = r.rc; t->r[t->n].aux = r.aux; }
  t->n++;
 }
}

/* ---- contexts and the grammar ----------------------------------------------------------------------- */
struct ctx { char mode; uint8_t known; };
static struct ub_ufs_gram_ctx gctx(const struct ctx *c, const uint8_t *opc, const uint8_t *stop, int count) {
 struct ub_ufs_gram_ctx g;
 const struct ub_ufs_media *e = c->known ? &EXPECT : &SYSFS;
 memset(&g, 0, sizeof g);
 g.mode = (uint8_t)c->mode; g.count = (uint8_t)count; g.known = c->known;
 g.pinned_fs = e->fs; g.pinned_lba = e->vol_lba; g.pinned_digest = e->vbr_digest; g.disk_sectors = e->disk_sectors;
 for (int i = 0; i < count; i++) { g.opc[i] = opc[i]; g.stop[i] = stop[i]; }
 return g;
}
/* feeds a trace; status: exit code 0..255, or -1 for a signal */
static void parse(const struct ub_ufs_gram_ctx *gc, const struct rec *r, int n, int status, uint8_t cls[4], uint8_t *verified, struct ub_ufs_gram *out) {
 struct ub_ufs_gram g;
 ub_ufs_gram_init(&g, gc, 0x0badc0deu);
 for (int i = 0; i < n; i++) {
  struct ub_ufs_record x = {0x0badc0deu, (uint8_t)i, r[i].op, r[i].phase, r[i].call, r[i].rc, r[i].aux};
  if (ub_ufs_gram_step(&g, &x)) break;
 }
 ub_ufs_gram_classify(&g, status >= 0, status >= 0 ? status : 0, cls, verified);
 if (out) *out = g;
}

/* ---- 1. emission: the segments each op can emit ----------------------------------------------------- */
struct seg { uint8_t opc, n, first_checking, checked_run, cls, cleanup; struct rec r[24]; };
struct segset { int n, cap; struct seg *s; };
static struct segset sets[2][2][2][6];          /* [mode v][known][later][opc] */
#define NSEG(v, k, l, o) (sets[v][k][l][o].n)
#define SEG(v, k, l, o, i) (&sets[v][k][l][o].s[i])
static long tool_runs, emitted_runs;
static int seg_same(const struct seg *a, const struct seg *b) {
 if (a->n != b->n || a->cls != b->cls || a->cleanup != b->cleanup) return 0;
 for (int i = 0; i < a->n; i++) if (a->r[i].phase != b->r[i].phase || a->r[i].call != b->r[i].call || a->r[i].rc != b->r[i].rc || a->r[i].aux != b->r[i].aux) return 0;
 return 1;
}
static void add_seg(int v, int known, int later, uint8_t opc, const struct trace *t, int opi) {
 struct seg s;
 memset(&s, 0, sizeof s);
 s.opc = opc;
 for (int i = 0; i < t->n && i < MAXREC; i++) {
  if (t->r[i].op != opi) continue;
  if (s.n >= 24) { printf("segment too long\n"); failures++; return; }
  if (t->r[i].phase == UB_UFS_P_CALL_FAIL)                            /* no call record repeated within an op */
   for (int j = 0; j < s.n; j++) if (s.r[j].phase == UB_UFS_P_CALL_FAIL && s.r[j].call == t->r[i].call) { printf("FAIL a call record repeated\n"); failures++; }
  if (t->r[i].call == UB_UFS_C_OPENDIR || t->r[i].call == UB_UFS_C_READDIR || t->r[i].call == UB_UFS_C_CLOSEDIR) { printf("FAIL a retired call\n"); failures++; }
  s.r[s.n] = t->r[i]; s.r[s.n].op = 0; s.n++;
  if (t->r[i].phase == UB_UFS_P_PROBE || t->r[i].phase == UB_UFS_P_CHECK_FAIL) s.checked_run = 1;
  if (t->r[i].phase == UB_UFS_P_END) { s.cls = (uint8_t)t->r[i].rc; s.cleanup = t->r[i].aux != 0; }
 }
 if (!s.n || s.r[s.n - 1].phase != UB_UFS_P_END) return;              /* the op did not end here */
 for (int i = 0; i < s.n; i++) if (s.r[i].phase == UB_UFS_P_PROBE) s.first_checking = 1;
 {
  struct segset *ss = &sets[v][known][later][opc];
  for (int i = 0; i < ss->n; i++) if (seg_same(&ss->s[i], &s)) return;
  if (ss->n == ss->cap) { ss->cap = ss->cap ? ss->cap * 2 : 64; ss->s = realloc(ss->s, (size_t)ss->cap * sizeof *ss->s); }
  ss->s[ss->n++] = s;
 }
}
/* Does any emitted segment of opcode opc (mode v when v >= 0 is 1, mode r when 0) hold a record (phase,
 * call), after a P_STAGED (staged 1), before any (0) or either (-1)? */
static int seg_has(int v, uint8_t opc, uint8_t phase, uint8_t call, int staged) {
 for (int a = 0; a < 2; a++) for (int b = 0; b < 2; b++) for (int l = 0; l < 2; l++) {
  if (v >= 0 && a != v) continue;
  for (int i = 0; i < NSEG(a, b, l, opc); i++) {
   const struct seg *q = SEG(a, b, l, opc, i);
   int st = 0;
   for (int j = 0; j < q->n; j++) {
    if (q->r[j].phase == UB_UFS_P_STAGED) st = 1;
    if (q->r[j].phase == phase && q->r[j].call == call && (staged < 0 || staged == st)) return 1;
   }
  }
 }
 return 0;
}
/* A segment that ends cls with no failure record at all. */
static int seg_clean_end(uint8_t opc, uint8_t cls) {
 for (int a = 0; a < 2; a++) for (int b = 0; b < 2; b++) for (int l = 0; l < 2; l++)
  for (int i = 0; i < NSEG(a, b, l, opc); i++) {
   const struct seg *q = SEG(a, b, l, opc, i);
   int bad = 0;
   for (int j = 0; j < q->n; j++) bad |= q->r[j].phase == UB_UFS_P_CALL_FAIL || q->r[j].phase == UB_UFS_P_CHECK_FAIL;
   if (!bad && q->cls == cls) return 1;
  }
 return 0;
}
/* every new row of the table is emitted by the real tool in this fixture. */
static void new_rows_emitted(void) {
 static const uint8_t rd[3] = {UB_UFS_OP_READ, UB_UFS_OP_LOAD, UB_UFS_OP_MKDIR};
 int missing = 0;
 for (int k = 0; k < 3; k++) {
  uint8_t o = rd[k];
  if (!seg_has(1, o, UB_UFS_P_CALL_FAIL, UB_UFS_C_RAW, -1)) { printf("  not emitted: %s CF RAW\n", opname[o]); missing++; }
  if (!seg_has(-1, o, UB_UFS_P_CALL_FAIL, UB_UFS_C_STAT, -1)) { printf("  not emitted: %s CF STAT\n", opname[o]); missing++; }
  if (!seg_has(1, o, UB_UFS_P_CHECK_FAIL, UB_UFS_C_RAW, -1)) { printf("  not emitted: %s KF RAW\n", opname[o]); missing++; }
  if (!seg_has(-1, o, UB_UFS_P_CHECK_FAIL, UB_UFS_C_STAT, -1)) { printf("  not emitted: %s KF STAT\n", opname[o]); missing++; }
 }
 for (int k = 0; k < 2; k++)                                        /* mode r's presence: two Stats, its own checks */
  if (!seg_has(0, rd[k], UB_UFS_P_CALL_FAIL, UB_UFS_C_STAT, -1) || !seg_has(0, rd[k], UB_UFS_P_CHECK_FAIL, UB_UFS_C_STAT, -1)) { printf("  not emitted: mode r %s STAT\n", opname[rd[k]]); missing++; }
 if (!seg_has(1, UB_UFS_OP_WRITE, UB_UFS_P_CALL_FAIL, UB_UFS_C_RAW, 0)) { printf("  not emitted: write W1b CF RAW\n"); missing++; }
 if (!seg_has(1, UB_UFS_OP_WRITE, UB_UFS_P_CALL_FAIL, UB_UFS_C_RAW, 1)) { printf("  not emitted: write W3 CF RAW\n"); missing++; }
 if (!seg_has(1, UB_UFS_OP_WRITE, UB_UFS_P_CALL_FAIL, UB_UFS_C_STAT, 1)) { printf("  not emitted: write CF STAT\n"); missing++; }
 if (!seg_has(1, UB_UFS_OP_WRITE, UB_UFS_P_CHECK_FAIL, UB_UFS_C_RAW, 1)) { printf("  not emitted: write KF RAW\n"); missing++; }
 if (!seg_has(1, UB_UFS_OP_WRITE, UB_UFS_P_CHECK_FAIL, UB_UFS_C_STAT, 1)) { printf("  not emitted: write KF STAT\n"); missing++; }
 if (!seg_has(1, UB_UFS_OP_LOAD, UB_UFS_P_FROM_OLD, UB_UFS_C_OPEN_OLD, -1)) { printf("  not emitted: load FROM_OLD\n"); missing++; }
 if (!seg_clean_end(UB_UFS_OP_MKDIR, UB_UFS_FAILED)) { printf("  not emitted: mkdir END 14 without a failure record\n"); missing++; }
 if (!seg_clean_end(UB_UFS_OP_WRITE, UB_UFS_FAILED)) { printf("  not emitted: write END 14 by a view (no failure record)\n"); missing++; }
 CHECK(missing == 0);
}
/* Enumerates every decision path of a run (DFS over scripts; MAXFAIL failures at most). */
static void enumerate(const struct ctx *c, const uint8_t *opc, int count, int env, int later) {
 static uint8_t stack[20000][128];
 static uint8_t stack_len[20000];
 int sp = 0;
 uint8_t stop[4] = {0, 0, 0, 0};
 struct trace t;
 struct ub_ufs_gram_ctx gc = gctx(c, opc, stop, count);
 stack_len[sp++] = 0;
 while (sp) {
  int fails = 0;
  sp--;
  memcpy(script, stack[sp], stack_len[sp]); script_len = stack_len[sp];
  for (int i = 0; i < script_len; i++) fails += script[i];
  world_reset(env);
  points = 0;
  run_tool(c->mode, c->known ? &EXPECT : &SYSFS, opc, stop, count, &t);
  tool_runs++;
  {
   uint8_t cls[4], ver;
   struct ub_ufs_gram g;
   parse(&gc, t.r, t.n, t.code, cls, &ver, &g);
   /* everything the tool emits is a complete run of the grammar with the code it exited with */
   if (!ub_ufs_gram_complete(&g, 1, t.code) || t.n > MAXREC) {
    if (failures++ < 5) { printf("FAIL emission: mode %c op %s env %d: %d records, exit %d, gap %d\n", c->mode, opname[opc[count - 1]], env, t.n, t.code, g.gap);
     for (int i = 0; i < t.n && i < MAXREC; i++) printf("   %d.%d.%d.%d.%u\n", t.r[i].phase, t.r[i].op, t.r[i].call, t.r[i].rc, t.r[i].aux); }
   } else emitted_runs++;
  }
  add_seg(c->mode == 'v', c->known, later, opc[count - 1], &t, count - 1);
  for (int i = script_len; i < points && fails < MAXFAIL; i++) {     /* fail each later decision point once */
   if (sp >= 20000) { printf("DFS stack full\n"); failures++; return; }
   memcpy(stack[sp], script, (size_t)script_len);
   memset(stack[sp] + script_len, 0, (size_t)(i - script_len));
   stack[sp][i] = 1;
   stack_len[sp] = (uint8_t)(i + 1);
   sp++;
  }
 }
}
static void emission(void) {
 static const struct ctx ctxs[3] = {{'v', 1}, {'v', 0}, {'r', 1}};
 for (int ci = 0; ci < 3; ci++) {
  const struct ctx *c = &ctxs[ci];
  for (uint8_t opc = UB_UFS_OP_PROBE; opc <= UB_UFS_OP_MKDIR; opc++) {
   if (c->mode == 'r' && ub_ufs_op_writes(opc)) continue;
   for (int env = 0; env < ENV_COUNT; env++) {
    uint8_t one[1] = {opc}, two[2] = {UB_UFS_OP_PROBE, opc};
    if (opc != UB_UFS_OP_WRITE && env >= ENV_SRC_MISSING) continue;
    if (opc == UB_UFS_OP_PROBE && env) continue;
    if (env == ENV_STICK_LARGE && opc != UB_UFS_OP_READ && opc != UB_UFS_OP_LOAD) continue;
    if (c->known) enumerate(c, one, 1, env, 0);                      /* the run's first op */
    else if (opc == UB_UFS_OP_PROBE) enumerate(c, one, 1, env, 0);   /* discovery: op 0 is the probe */
    enumerate(c, two, 2, env, 1);                                    /* after a probe that checked (or discovered) */
   }
  }
 }
}

/* ---- 2 and 3. composition, classification, mutation ------------------------------------------------------ */
struct exp { uint8_t cls[4], verified; };
#define HSLOTS (1u << 22)
static uint64_t *hkey; static struct exp *hval;
static uint64_t thash(char mode, uint8_t known, const uint8_t *opc, const uint8_t *stop, int count, const struct rec *r, int n, int status) {
 uint64_t h = 1469598103934665603ull;
#define H(x) do { h ^= (uint64_t)(uint32_t)(x); h *= 1099511628211ull; } while (0)
 H(mode); H(known); H(count); H(status);
 for (int i = 0; i < count; i++) { H(opc[i]); H(stop[i]); }
 for (int i = 0; i < n; i++) { H(r[i].op); H(r[i].phase); H(r[i].call); H(r[i].rc); H(r[i].aux); }
#undef H
 return h | 1;
}
/* valid prefixes through an op's END (any status): the evidence a DONE/ABSENT claim may rest on */
#define PSLOTS (1u << 22)
static uint64_t *pkey; static uint8_t *pcls;
static void pput(uint64_t k, uint8_t cls) {
 uint64_t i = k & (PSLOTS - 1);
 while (pkey[i] && pkey[i] != k) i = (i + 1) & (PSLOTS - 1);
 pkey[i] = k; pcls[i] = cls;
}
static int pget(uint64_t k, uint8_t *cls) {
 uint64_t i = k & (PSLOTS - 1);
 while (pkey[i]) { if (pkey[i] == k) { *cls = pcls[i]; return 1; } i = (i + 1) & (PSLOTS - 1); }
 return 0;
}
static void hput(uint64_t k, const struct exp *e) {
 uint64_t i = k & (HSLOTS - 1);
 while (hkey[i] && hkey[i] != k) i = (i + 1) & (HSLOTS - 1);
 hkey[i] = k; hval[i] = *e;
}
static const struct exp *hget(uint64_t k) {
 uint64_t i = k & (HSLOTS - 1);
 while (hkey[i]) { if (hkey[i] == k) return &hval[i]; i = (i + 1) & (HSLOTS - 1); }
 return 0;
}
struct comp { char mode; uint8_t known, count, opc[4], stop[4], code; int n; struct rec r[MAXREC]; int end_at[4]; uint8_t reached_intent[4]; struct exp e; };
static long valid_traces, mutants, mutant_valid, tail_mutants;
static int lenient;     /* a substituted END class: the table may admit it although this fixture never produced it */
static int bad_reports;
static void report(const char *what, const struct comp *c, const struct rec *m, int mn, int status) {
 if (bad_reports++ >= 6) return;
 printf("FAIL %s: mode %c ops", what, c->mode);
 for (int i = 0; i < c->count; i++) printf(" %s%s", opname[c->opc[i]], c->stop[i] ? "!" : "");
 printf(" status %d\n  valid:", status);
 for (int i = 0; i < c->n; i++) printf(" %d.%d.%d.%d.%u", c->r[i].phase, c->r[i].op, c->r[i].call, c->r[i].rc, c->r[i].aux);
 printf("\n  given:");
 for (int i = 0; i < mn; i++) printf(" %d.%d.%d.%d.%u", m[i].phase, m[i].op, m[i].call, m[i].rc, m[i].aux);
 printf("\n");
}
/* the checks on one mutant (its first difference from the valid trace at mpos; truncated by a signal: sig) */
static void judge(const struct comp *c, const struct rec *m, int mn, int status, int mpos, int sig) {
 struct ub_ufs_gram_ctx gc;
 struct ub_ufs_gram g;
 uint8_t cls[4], ver;
 int end_in_m[4] = {-1, -1, -1, -1};
 const struct exp *e;
 struct ctx cx = {c->mode, c->known};
 gc = gctx(&cx, c->opc, c->stop, c->count);
 ub_ufs_gram_init(&g, &gc, 0x0badc0deu);
 for (int i = 0; i < mn; i++) {
  struct ub_ufs_record x = {0x0badc0deu, (uint8_t)i, m[i].op, m[i].phase, m[i].call, m[i].rc, m[i].aux};
  if (ub_ufs_gram_step(&g, &x)) break;
  if (m[i].phase == UB_UFS_P_END && m[i].op < 4) end_in_m[m[i].op] = i;
 }
 ub_ufs_gram_classify(&g, status >= 0, status >= 0 ? status : 0, cls, &ver);
 mutants++;
 e = hget(thash(c->mode, c->known, c->opc, c->stop, c->count, m, mn, status));
 if (e) {                                                            /* itself a valid trace */
  mutant_valid++;
  if (memcmp(cls, e->cls, 4) || ver != e->verified) { failures++; report("valid mutant misclassified", c, m, mn, status); }
  return;
 }
 if (ver) { failures++; report("VERIFIED from an invalid stream", c, m, mn, status); }
 if (!lenient && !g.gap && ub_ufs_gram_complete(&g, status >= 0, status >= 0 ? status : 0)) {
  failures++; report("an invalid trace accepted as a complete run", c, m, mn, status);
 }
 for (int k = 0; k < c->count; k++) {
  int writes = ub_ufs_op_writes(c->opc[k]);
  int intact = c->end_at[k] >= 0 && c->end_at[k] < mpos;           /* op k's END unchanged before the mutation */
  if (!lenient && (cls[k] == UB_UFS_DONE || cls[k] == UB_UFS_ABSENT)) {   /* lenient: the END class is the claim itself */
   uint8_t pc = 0xee;
   int ok = end_in_m[k] >= 0 && pget(thash(c->mode, c->known, c->opc, c->stop, c->count, m, end_in_m[k] + 1, 1000), &pc) && pc == cls[k];
   if (!ok) { failures++; report("DONE/ABSENT not resting on an emittable prefix", c, m, mn, status); }
  }
  if (writes && c->reached_intent[k] && cls[k] == UB_UFS_FAILED && !sig && !(intact && c->e.cls[k] == UB_UFS_FAILED)) {
   failures++; report("FAILED for a write past its intent", c, m, mn, status);
  }
 }
}
static void mutate(const struct comp *c) {
 static const int statuses[] = {0, 2, 3, 9, 10, 12, 13, 14, 15, 127, -1};
 struct rec m[MAXREC + 1];
 int n = c->n;
 for (int i = 0; i < n; i++) {                                       /* deletion */
  int k = 0;
  for (int j = 0; j < n; j++) if (j != i) m[k++] = c->r[j];
  judge(c, m, k, c->code, i, 0);
 }
 for (int i = 0; i < n && n < MAXREC; i++) {                         /* duplication */
  int k = 0;
  for (int j = 0; j < n; j++) { m[k++] = c->r[j]; if (j == i) m[k++] = c->r[j]; }
  judge(c, m, k, c->code, i + 1, 0);
 }
 for (int i = 0; i + 1 < n; i++) {                                   /* reordering: adjacent swap */
  if (!memcmp(&c->r[i], &c->r[i + 1], sizeof c->r[i])) continue;
  memcpy(m, c->r, sizeof c->r[0] * (size_t)n);
  m[i] = c->r[i + 1]; m[i + 1] = c->r[i];
  judge(c, m, n, c->code, i, 0);
 }
 for (int i = 0; i < n; i++) {                                       /* truncation: same status, and a signal */
  judge(c, c->r, i, c->code, i, 0);
  judge(c, c->r, i, -1, i, 1);
 }
 for (unsigned s = 0; s < sizeof statuses / sizeof statuses[0]; s++) /* another exit status */
  if (statuses[s] != c->code) judge(c, c->r, n, statuses[s], n, statuses[s] < 0);
 for (int i = 0; i < n; i++)                                          /* cut at an op boundary, any status */
  if (!i || c->r[i - 1].phase == UB_UFS_P_END)
   for (unsigned s = 0; s < sizeof statuses / sizeof statuses[0]; s++)
    if (statuses[s] != c->code) judge(c, c->r, i, statuses[s], i, statuses[s] < 0);
 /* field corruption: every record with each field out of its domain (the values the tool never
  * emits there); in one-op runs also every other phase and every other call */
 for (int i = 0; i < n; i++) {
  const struct rec *x = &c->r[i];
  struct rec alt[64];
  int na = 0;
#define ALT(field, val) do { alt[na] = *x; alt[na].field = (val); if (memcmp(&alt[na], x, sizeof *x)) na++; } while (0)
  if (x->phase != UB_UFS_P_VOLUME) ALT(rc, x->phase == UB_UFS_P_CALL_FAIL ? 0 : 1);   /* a volume's lba: any below the disk size */
  if (x->phase != UB_UFS_P_VOLUME && x->phase != UB_UFS_P_PROBE && x->phase != UB_UFS_P_STAGED && x->phase != UB_UFS_P_CHECK_FAIL)
   ALT(aux, x->aux + 1u);                                     /* else a value from a free range (digest, count, length, mismatch) */
  if (x->phase == UB_UFS_P_VOLUME) { ALT(rc, (int32_t)(VOL_SECTORS + 4096u)); ALT(aux, 0); }
  if (x->phase == UB_UFS_P_PROBE) { ALT(aux, 0); ALT(aux, UB_UFS_ANCHOR_MAX + 1u); ALT(rc, x->rc ? 0 : UB_UFS_FS_FAT32); }
  if (x->phase == UB_UFS_P_END) { ALT(rc, 77); ALT(aux, 2); }
  if (x->phase == UB_UFS_P_STAGED) ALT(aux, UB_UFS_FILE_MAX + 1u);        /* a length the tool cannot stage */
  if (x->phase == UB_UFS_P_END && x->rc == UB_UFS_CONTINUITY) ALT(rc, UB_UFS_FAILED);   /* 14 after a failed check */
  if (x->phase == UB_UFS_P_CHECK_FAIL) { ALT(aux, 0); ALT(aux, UB_UFS_MM_RAW + 1u); }
  if (c->count > 1) ALT(op, (uint8_t)(x->op ^ 1u));
  if (c->count == 1) {
   for (uint8_t p = UB_UFS_P_BEGIN; p <= UB_UFS_P_VOLUME && na < 60; p++) ALT(phase, p);
   for (uint8_t k = 0; k < UB_UFS_C_COUNT && na < 60; k++) ALT(call, k);
  }
#undef ALT
  for (int a = 0; a < na; a++) {
   memcpy(m, c->r, sizeof c->r[0] * (size_t)n);
   m[i] = alt[a];
   judge(c, m, n, c->code, i, 0);
   if (x->phase == UB_UFS_P_END && alt[a].rc != x->rc) judge(c, m, n, (uint8_t)alt[a].rc, i, 0);   /* and the status it implies */
  }
  if (x->phase == UB_UFS_P_END) {                                    /* every other class: never DONE or VERIFIED wrongly */
   static const uint8_t classes[] = {0, 2, 9, 10, 12, 13, 14, 15};
   lenient = 1;
   for (unsigned k = 0; k < sizeof classes; k++) {
    if (classes[k] == (uint8_t)x->rc) continue;
    memcpy(m, c->r, sizeof c->r[0] * (size_t)n);
    m[i].rc = classes[k];
    judge(c, m, n, c->code, i, 0);
   }
   lenient = 0;
  }
 }
}
static int phase_count;
static void finish_trace(struct comp *c, int code) {
 struct ub_ufs_gram_ctx gc;
 uint8_t cls[4], ver;
 struct ctx cx = {c->mode, c->known};
 int last = -1, skipped_ok = 0;
 c->code = (uint8_t)code;
 /* the outcome from the trace itself */
 for (int k = 0; k < c->count; k++) if (c->end_at[k] >= 0) last = k;
 if (code != UB_UFS_NO_LAYER && last >= 0 && last + 1 < c->count) {
  uint8_t lc = c->e.cls[last];
  skipped_ok = c->stop[last] && lc == UB_UFS_ABSENT;
 }
 for (int k = 0; k < 4; k++) {
  if (k >= c->count) c->e.cls[k] = UB_UFS_GRAM_SKIPPED;
  else if (c->end_at[k] < 0) c->e.cls[k] = skipped_ok ? UB_UFS_GRAM_SKIPPED : UB_UFS_FAILED;
 }
 c->e.verified = 0;
 if (c->mode == 'v' && c->opc[0] == UB_UFS_OP_PROBE && c->end_at[0] >= 0 && c->e.cls[0] == UB_UFS_DONE && code == 0)
  for (int i = 0; i < c->n; i++) if (c->r[i].phase == UB_UFS_P_VOLUME) c->e.verified = 1;
 hput(thash(c->mode, c->known, c->opc, c->stop, c->count, c->r, c->n, code), &c->e);
 for (int k = 0; k < c->count; k++) if (c->end_at[k] >= 0) pput(thash(c->mode, c->known, c->opc, c->stop, c->count, c->r, c->end_at[k] + 1, 1000), c->e.cls[k]);
 valid_traces++;
 gc = gctx(&cx, c->opc, c->stop, c->count);
 parse(&gc, c->r, c->n, code, cls, &ver, 0);
 if (memcmp(cls, c->e.cls, 4) || ver != c->e.verified) { failures++; report("valid trace misclassified", c, c->r, c->n, code); }
 phase_count++;
}
/* builds every run of `count` ops for (mode, known) from the segments; pass 0 stores and classifies,
 * pass 1 mutates (the valid set is complete by then) */
static void compose(struct comp *c, int k, int probed, int inited, int pass, struct ub_ufs_gram *g) {
 int v = c->mode == 'v';
 if (k == c->count) {
  int code = ub_ufs_gram_exit(g);
  if (pass == 0) finish_trace(c, code); else { c->code = (uint8_t)code; mutate(c); }
  return;
 }
 /* UFS_Init fails at the first op that needs the provider: no record of it, exit 3 */
 if (!inited) {
  struct comp d = *c;
  for (int j = k; j < c->count; j++) d.end_at[j] = -1;
  if (pass == 0) finish_trace(&d, UB_UFS_NO_LAYER); else { d.code = UB_UFS_NO_LAYER; mutate(&d); }
 }
 /* argv or descriptors refused: no record, exit 2 */
 if (k == 0) {
  struct comp d = *c;
  for (int j = 0; j < c->count; j++) d.end_at[j] = -1;
  if (pass == 0) finish_trace(&d, UB_UFS_USAGE); else { d.code = UB_UFS_USAGE; mutate(&d); }
 }
 {
  int later = probed;
  int ns = NSEG(v, c->known, later, c->opc[k]);
  for (int si = 0; si < ns; si++) {
   const struct seg *s = SEG(v, c->known, later, c->opc[k], si);
   struct comp d = *c;
   struct ub_ufs_gram g2 = *g;
   int needs_init = !(s->opc == UB_UFS_OP_WRITE && !s->checked_run);   /* a write's W1a end needs no provider */
   if (d.n + s->n > MAXREC) continue;
   d.end_at[k] = d.n + s->n - 1;
   d.reached_intent[k] = 0;
   for (int i = 0; i < s->n; i++) {
    struct ub_ufs_record x;
    d.r[d.n] = s->r[i]; d.r[d.n].op = (uint8_t)k;
    if (s->r[i].phase == UB_UFS_P_REPLACE_INTENT) d.reached_intent[k] = 1;
    x.token = 0x0badc0deu; x.n = (uint8_t)d.n; x.op = (uint8_t)k; x.phase = s->r[i].phase; x.call = s->r[i].call; x.rc = s->r[i].rc; x.aux = s->r[i].aux;
    if (ub_ufs_gram_step(&g2, &x)) { if (pass == 0) { failures++; printf("FAIL a composed segment breaks the grammar\n"); } goto next; }
    d.n++;
   }
   d.e.cls[k] = s->cls;
   if (k + 1 < c->count && !ub_ufs_gram_stops(&g2.c, (unsigned)k, s->cls, s->cleanup)) {
    compose(&d, k + 1, probed || s->checked_run, inited || needs_init, pass, &g2);
   } else {
    for (int j = k + 1; j < c->count; j++) d.end_at[j] = -1;
    {
     int code = ub_ufs_gram_exit(&g2);
     if (pass == 0) finish_trace(&d, code); else { d.code = (uint8_t)code; mutate(&d); }
     if (pass == 1 && k + 1 < c->count) {                           /* the run stopped: a valid-looking tail after it */
      int later2 = probed || s->checked_run, nt = NSEG(v, c->known, later2, c->opc[k + 1]);
      for (int ti = 0; ti < nt; ti++) {
       const struct seg *t2 = SEG(v, c->known, later2, c->opc[k + 1], ti);
       struct rec m[MAXREC + 1];
       if (d.n + t2->n > MAXREC) continue;
       memcpy(m, d.r, sizeof d.r[0] * (size_t)d.n);
       for (int j = 0; j < t2->n; j++) { m[d.n + j] = t2->r[j]; m[d.n + j].op = (uint8_t)(k + 1); }
       tail_mutants++;
       judge(&d, m, d.n + t2->n, code, d.n, 0);
      }
     }
    }
   }
  next:;
  }
 }
}
static void composition(void) {
 static const struct ctx ctxs[3] = {{'v', 1}, {'v', 0}, {'r', 1}};
 hkey = calloc(HSLOTS, sizeof *hkey); hval = calloc(HSLOTS, sizeof *hval);
 pkey = calloc(PSLOTS, sizeof *pkey); pcls = calloc(PSLOTS, 1);
 for (int pass = 0; pass < 2; pass++)
  for (int ci = 0; ci < 3; ci++)
   for (int count = 1; count <= NMAX; count++) {
    uint8_t opcs[5] = {UB_UFS_OP_PROBE, UB_UFS_OP_READ, UB_UFS_OP_LOAD, UB_UFS_OP_WRITE, UB_UFS_OP_MKDIR};
    int combos = 1;
    for (int i = 0; i < count; i++) combos *= 10;
    for (int x = 0; x < combos; x++) {
     struct comp c;
     struct ub_ufs_gram g;
     struct ub_ufs_gram_ctx gc;
     int y = x, ok = 1;
     memset(&c, 0, sizeof c);
     c.mode = ctxs[ci].mode; c.known = ctxs[ci].known; c.count = (uint8_t)count;
     for (int i = 0; i < count; i++) { c.opc[i] = opcs[y % 5]; y /= 5; c.stop[i] = (uint8_t)(y % 2); y /= 2; c.end_at[i] = -1; }
     for (int i = 0; i < count; i++) {
      if (c.mode == 'r' && ub_ufs_op_writes(c.opc[i])) ok = 0;
      if (!c.known && c.opc[0] != UB_UFS_OP_PROBE) ok = 0;          /* the tool refuses (argv): op 0 discovers */
     }
     if (!ok) continue;
     gc = gctx(&ctxs[ci], c.opc, c.stop, count);
     ub_ufs_gram_init(&g, &gc, 0x0badc0deu);
     compose(&c, 0, 0, 0, pass, &g);
    }
   }
}
/* 4. The table's own bound: the longest op the grammar admits over every record it could be given (each
 * phase and call, the rc/aux values each phase can carry). Shorter than UB_UFS_RECORDS_PER_OP, the cap
 * never decides a valid op (an over-cap END can only follow records the table already refused). */
static int longest_op;
static void gram_dfs(const struct ub_ufs_gram *g, uint8_t op, int depth) {
 static const uint8_t classes[] = {0, 2, 9, 10, 12, 13, 14, 15};
 if (depth > longest_op) longest_op = depth;
 if (depth >= 24) return;
 for (uint8_t ph = UB_UFS_P_PROBE; ph <= UB_UFS_P_VOLUME; ph++)
  for (uint8_t call = 0; call < UB_UFS_C_COUNT; call++)
   for (int v = 0; v < 8; v++) {
    struct ub_ufs_record r = {0x0badc0deu, g->n, op, ph, call, 0, 0};
    struct ub_ufs_gram h = *g;
    if (ph == UB_UFS_P_VOLUME) { if (v > 1) break; r.rc = (int32_t)EXPECT.vol_lba; r.aux = v ? EXPECT.vbr_digest : 0xabcdu; }
    else if (ph == UB_UFS_P_PROBE) { if (v > 1) break; r.rc = v ? UB_UFS_FS_FAT32 : 0; r.aux = v ? 1 : 0; }
    else if (ph == UB_UFS_P_CALL_FAIL) { if (v) break; r.rc = -1; }
    else if (ph == UB_UFS_P_CHECK_FAIL) { if (v) break; r.aux = UB_UFS_MM_VENDOR; }
    else if (ph == UB_UFS_P_STAGED) { if (v) break; r.aux = 8; }
    else if (ph == UB_UFS_P_END) { if (call) break; r.rc = classes[v]; r.aux = 0; }
    else if (v) break;
    if (ub_ufs_gram_step(&h, &r)) continue;
    if (ph == UB_UFS_P_END) { if (depth + 1 > longest_op) longest_op = depth + 1; if (r.rc == 0 && call == 0 && v == 0) { struct ub_ufs_gram k = *g; r.aux = 1; if (!ub_ufs_gram_step(&k, &r) && depth + 1 > longest_op) longest_op = depth + 1; } continue; }
    gram_dfs(&h, op, depth + 1);
   }
}
static void grammar_bound(void) {
 static const struct ctx ctxs[3] = {{'v', 1}, {'v', 0}, {'r', 1}};
 for (int ci = 0; ci < 3; ci++)
  for (uint8_t opc = UB_UFS_OP_PROBE; opc <= UB_UFS_OP_MKDIR; opc++)
   for (int later = 0; later < 2; later++) {
    uint8_t ops[2] = {UB_UFS_OP_PROBE, opc}, stop[2] = {0, 0};
    struct ub_ufs_gram_ctx gc = gctx(&ctxs[ci], later ? ops : ops + 1, stop, later ? 2 : 1);
    struct ub_ufs_gram g;
    struct ub_ufs_record b = {0x0badc0deu, 0, 0, UB_UFS_P_BEGIN, 0, 0, 0};
    ub_ufs_gram_init(&g, &gc, 0x0badc0deu);
    if (later) {                                                     /* op 0: a probe that checked */
     struct ub_ufs_record p[4] = {{0x0badc0deu, 0, 0, UB_UFS_P_BEGIN, 0, 0, UB_UFS_OP_PROBE},
                                  {0x0badc0deu, 1, 0, UB_UFS_P_VOLUME, 0, (int32_t)EXPECT.vol_lba, EXPECT.vbr_digest},
                                  {0x0badc0deu, 2, 0, UB_UFS_P_PROBE, UB_UFS_C_MEDIAINFO, UB_UFS_FS_FAT32, 1},
                                  {0x0badc0deu, 3, 0, UB_UFS_P_END, 0, 0, 0}};
     int k = 0;
     if (ctxs[ci].mode == 'r') { p[1] = p[2]; p[1].n = 1; p[1].rc = 0; p[1].aux = 0; p[2] = p[3]; p[2].n = 2; }
     if (!ctxs[ci].known) continue;                                  /* discovery runs one probe */
     for (; k < (ctxs[ci].mode == 'r' ? 3 : 4); k++) if (ub_ufs_gram_step(&g, &p[k])) { printf("grammar_bound: op 0 refused\n"); failures++; }
     b.n = g.n; b.op = 1;
    }
    if (!ctxs[ci].known && opc != UB_UFS_OP_PROBE) continue;
    if (ctxs[ci].mode == 'r' && ub_ufs_op_writes(opc)) continue;
    b.aux = opc;
    if (ub_ufs_gram_step(&g, &b)) { printf("grammar_bound: BEGIN refused\n"); failures++; continue; }
    gram_dfs(&g, b.op, 1);
   }
 printf("grammar bound: the longest op the table admits has %d records (cap %u)\n", longest_op, UB_UFS_RECORDS_PER_OP);
 CHECK(longest_op > 0 && longest_op < (int)UB_UFS_RECORDS_PER_OP);
}

int main(void) {
 signal(SIGPIPE, SIG_IGN);
 world_once();
 descriptors();
 emission();
 {
  long total = 0;
  for (int a = 0; a < 2; a++) for (int b = 0; b < 2; b++) for (int l = 0; l < 2; l++) for (int o = 0; o < 6; o++) total += NSEG(a, b, l, o);
  printf("emission: %ld tool runs (up to %d failures per op), %ld complete; %ld distinct op segments\n", tool_runs, MAXFAIL, emitted_runs, total);
  CHECK(tool_runs == emitted_runs);
  CHECK(NSEG(1, 1, 0, UB_UFS_OP_WRITE) > 20 && NSEG(1, 1, 1, UB_UFS_OP_WRITE) > 20 && NSEG(1, 0, 0, UB_UFS_OP_PROBE) >= 2);
  CHECK(NSEG(1, 0, 1, UB_UFS_OP_READ) > 0 && NSEG(1, 0, 1, UB_UFS_OP_MKDIR) > 0);   /* ops after a discovery */
  {                                                                   /* a read's END 9 from an oversized stick file */
   int big = 0;
   for (int i = 0; i < NSEG(1, 1, 0, UB_UFS_OP_READ); i++) if (SEG(1, 1, 0, UB_UFS_OP_READ, i)->cls == UB_UFS_TOO_LARGE) big = 1;
   CHECK(big);
  }
  for (int o = 1; o < 6; o++) printf("  mode v, first op, %s: %d segments; later: %d\n", opname[o], NSEG(1, 1, 0, o), NSEG(1, 1, 1, o));
  new_rows_emitted();
 }
 if (getenv("GT_DUMP")) {                                            /* GT_DUMP_BEGIN */
  for (int a = 0; a < 2; a++) for (int b = 0; b < 2; b++) for (int l = 0; l < 2; l++) for (int o = 0; o < 6; o++)
   for (int i = 0; i < NSEG(a, b, l, o); i++) { const struct seg *q = SEG(a, b, l, o, i);
    printf("SEG %d%d%d %s:", a, b, l, opname[o]); for (int j = 0; j < q->n; j++) printf(" %d.%d.%d.%u", q->r[j].phase, q->r[j].call, q->r[j].rc, q->r[j].aux); printf("\n"); }
  return 0;
 }                                                                    /* GT_DUMP_END */
 grammar_bound();
 composition();
 printf("composition: %ld valid traces of 1..%d ops; %ld mutants (%ld of them valid traces themselves; %ld tails after a stop)\n", valid_traces, NMAX, mutants, mutant_valid, tail_mutants);
 sh("rm -rf " ROOT);
 printf("store_grammar_test %s (%d failures): the tool's emissions complete under the grammar; every valid trace classified as its records say; no mutant verified, DONE or FAILED-past-intent; presence by Stat and the raw view, every new row emitted, no folder handle, no call repeated\n",
        failures ? "FAILED" : "passed", failures);
 return failures != 0;
}
