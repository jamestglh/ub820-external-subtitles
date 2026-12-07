/* platform/store/storage_set.c: the storage set of the running player, one case per
 * transition of the check, in worlds under /tmp/ss (a directory standing for "/"):
 *   S1  every part equals a row: that row's set (the 1.82-like row)
 *   S2  every part equals another row of the same set: the same set (1.85 opens through 1.82's set)
 *   S3  one file differs, each of the 7 in turn: set 0, that file's bit, the nearest row named
 *   S4  the kernel build id differs: set 0, the kernel's bit
 *   S5  a file missing (unreadable): set 0, its unread bit
 *   S6  no /sys/kernel/notes: set 0, the kernel's unread bit
 *   S7  files of one row with the kernel of another (both of one set): set 0 (one row must match whole)
 *   S8  the notes parser: the build id after another note; a GNU note of another type; a truncated note;
 *       a 0-byte id; a blob of 1 KiB or more; an empty file; a valid id followed by a truncated note; two
 *       build ids: "" for every malformed one (the whole blob is checked, exactly one id)
 *   S9  the generated table (storage_sets.h) well-formed: 7 absolute unique paths, every row 7 SHA-256 of
 *       64 lowercase hex and an even-length hex build id, labels unique, every row's set has a digest and
 *       every digest a row
 *   S10 ub_storage_set_running on this host (none of the player's files): 0, computed once, one log line;
 *       with the test root and table: the matched set and its row in the log line
 *   S11 a read error after a prefix whose hash a row holds: the file is unread, set 0 (no partial hash)
 *   S12 the label is for logs only: relabelled rows match the same way
 *   X   with argv "<v182> <v185>" (store_jobs.py, the gate job storage_set_extracts): the 7 files of each
 *       firmware extract, at their player paths, hash to the generated row of that firmware; the row's
 *       build id is the one GNU build-id note of that kernel image other than the vDSO's, and those 36 image
 *       bytes as /sys/kernel/notes give set 1 for both.
 * The write_gate.h entries against the known sets: tests/contracts/store/store_abi_check.c. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "platform/store/storage_set.h"
#include "platform/os/sha256.h"

extern const char *ub_storage_set_test_root;
extern const struct ub_storage_set_row *ub_storage_set_test_rows;
extern unsigned ub_storage_set_test_count;
extern ssize_t (*ub_storage_set_test_read)(int fd, void *buf, size_t n);
void ub_storage_set_test_reset(void);
static int failures, log_lines;
static char last_log[1024];
#define CHECK(c) do { if (!(c)) { printf("FAIL storage_set_test:%d: %s\n", __LINE__, #c); failures++; } } while (0)
void ub_log(const char *module, int level, const char *format, ...) {
 va_list ap; (void)module; (void)level;
 va_start(ap, format); vsnprintf(last_log, sizeof last_log, format, ap); va_end(ap);
 log_lines++;
}

#define ROOT "/tmp/ss"
static void mkdirs(const char *path) {
 char p[512];
 snprintf(p, sizeof p, "%s", path);
 for (char *s = p + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(p, 0700); *s = '/'; }
 mkdir(p, 0700);
}
static void put(const char *rel, const void *data, size_t n) {
 char p[512], d[512];
 FILE *f;
 snprintf(p, sizeof p, ROOT "%s", rel);
 snprintf(d, sizeof d, "%s", p); *strrchr(d, '/') = 0; mkdirs(d);
 f = fopen(p, "wb"); if (!f) { printf("cannot write %s\n", p); exit(1); }
 if (n && fwrite(data, 1, n, f) != n) exit(1);
 fclose(f);
}
static void hex_of(const char *text, char out[65]) { struct ub_sha256 h; ub_sha256_init(&h); ub_sha256_feed(&h, text, strlen(text)); ub_sha256_end(&h, out); }
static size_t note(unsigned char *at, uint32_t type, const char *name, uint32_t namesz, const unsigned char *desc, uint32_t descsz) {
 size_t n = 12;
 memcpy(at, &namesz, 4); memcpy(at + 4, &descsz, 4); memcpy(at + 8, &type, 4);
 memset(at + 12, 0, (namesz + 3u) & ~3u); memcpy(at + 12, name, namesz); n += (namesz + 3u) & ~3u;
 memset(at + n, 0, (descsz + 3u) & ~3u); if (descsz) memcpy(at + n, desc, descsz); n += (descsz + 3u) & ~3u;
 return n;
}
static void notes_with_id(const char *hex) {           /* a kernel's notes: one GNU build-id note */
 unsigned char id[64], blob[128];
 size_t len = strlen(hex) / 2;
 for (size_t i = 0; i < len; i++) { unsigned v; sscanf(hex + 2 * i, "%2x", &v); id[i] = (unsigned char)v; }
 put("/sys/kernel/notes", blob, note(blob, 3, "GNU", 4, id, (uint32_t)len));
}

/* Two rows of set 5 and one of set 6, over synthetic files (content "<row>:<file>"). */
static char sha[3][UB_STORAGE_SET_FILE_COUNT][65];
static const char *ids[3] = {"9c250dfe2071f91a1c14f8a139d3c34b7e293c03", "061991168d2a8dbe72dea52488c82c598cb3f5be", "aa"};
static struct ub_storage_set_row rows[3];
static void tables(void) {
 static const uint32_t set[3] = {5, 5, 6};
 static const char *label[3] = {"A", "B", "C"};
 for (unsigned r = 0; r < 3; r++) {
  rows[r].set = set[r]; rows[r].label = label[r]; rows[r].build_id = ids[r];
  for (unsigned i = 0; i < UB_STORAGE_SET_FILE_COUNT; i++) {
   char text[64]; snprintf(text, sizeof text, "%u:%u", r, i);
   hex_of(text, sha[r][i]); rows[r].sha256[i] = sha[r][i];
  }
 }
}
static void world(unsigned files_row, const char *kernel) {
 if (system("rm -rf " ROOT)) {}
 mkdirs(ROOT);
 for (unsigned i = 0; i < UB_STORAGE_SET_FILE_COUNT; i++) {
  char text[64]; snprintf(text, sizeof text, "%u:%u", files_row, i);
  put(ub_storage_set_paths[i], text, strlen(text));
 }
 if (kernel) notes_with_id(kernel);
}
static uint32_t check(struct ub_storage_set_report *r) {
 struct ub_storage_set_sample s;
 ub_storage_set_sample(ROOT, &s);
 return ub_storage_set_match(rows, 3, &s, r);
}

static void s1_s2_match(void) {
 struct ub_storage_set_report r;
 world(0, ids[0]);
 CHECK(check(&r) == 5 && r.row == 0 && !r.differ && !r.unread);
 world(1, ids[1]);
 CHECK(check(&r) == 5 && r.row == 1 && !r.differ);
 world(2, ids[2]);
 CHECK(check(&r) == 6 && r.row == 2);
}
static void s3_one_file(void) {
 for (unsigned i = 0; i < UB_STORAGE_SET_FILE_COUNT; i++) {
  struct ub_storage_set_report r;
  char p[512];
  world(1, ids[1]);
  snprintf(p, sizeof p, "%s", ub_storage_set_paths[i]);
  put(p, "changed", 7);
  CHECK(check(&r) == 0 && r.row == 1 && r.differ == 1u << i && !r.unread);
 }
}
static void s4_kernel(void) {
 struct ub_storage_set_report r;
 world(0, "9c250dfe2071f91a1c14f8a139d3c34b7e293c04");
 CHECK(check(&r) == 0 && r.row == 0 && r.differ == 1u << UB_STORAGE_SET_KERNEL && !r.unread);
}
static void s5_s6_unread(void) {
 struct ub_storage_set_report r;
 char p[512];
 world(0, ids[0]);
 snprintf(p, sizeof p, ROOT "%s", ub_storage_set_paths[4]); unlink(p);
 CHECK(check(&r) == 0 && r.differ == 1u << 4 && r.unread == 1u << 4);
 world(0, 0);
 CHECK(check(&r) == 0 && r.differ == 1u << UB_STORAGE_SET_KERNEL && r.unread == 1u << UB_STORAGE_SET_KERNEL);
 world(0, ids[0]);
 snprintf(p, sizeof p, ROOT "%s", ub_storage_set_paths[0]); unlink(p); mkdir(p, 0700);   /* a folder, not a file */
 CHECK(check(&r) == 0 && (r.unread & 1u));
}
static void s7_mixed(void) {
 struct ub_storage_set_report r;
 world(0, ids[1]);                                       /* A's files, B's kernel: both set 5 */
 CHECK(check(&r) == 0 && r.row == 0 && r.differ == 1u << UB_STORAGE_SET_KERNEL);
}
static void s8_notes(void) {
 struct ub_storage_set_sample s;
 unsigned char blob[2048], id[20];
 size_t n;
 for (unsigned i = 0; i < sizeof id; i++) id[i] = (unsigned char)(0x10 + i);
 world(0, 0);
 n = note(blob, 1, "Xen", 4, id, 8);                     /* another note first */
 n += note(blob + n, 3, "GNU", 4, id, sizeof id);
 put("/sys/kernel/notes", blob, n);
 ub_storage_set_sample(ROOT, &s);
 CHECK(!strcmp(s.id[UB_STORAGE_SET_KERNEL], "101112131415161718191a1b1c1d1e1f20212223"));
 n = note(blob, 4, "GNU", 4, id, sizeof id);             /* a GNU note that is not a build id */
 put("/sys/kernel/notes", blob, n);
 ub_storage_set_sample(ROOT, &s);
 CHECK(!s.id[UB_STORAGE_SET_KERNEL][0]);
 n = note(blob, 3, "GNU", 4, id, sizeof id);             /* truncated inside the id */
 put("/sys/kernel/notes", blob, n - 8);
 ub_storage_set_sample(ROOT, &s);
 CHECK(!s.id[UB_STORAGE_SET_KERNEL][0]);
 n = note(blob, 3, "GNU", 4, id, 0);                      /* an empty id */
 put("/sys/kernel/notes", blob, n);
 ub_storage_set_sample(ROOT, &s);
 CHECK(!s.id[UB_STORAGE_SET_KERNEL][0]);
 n = note(blob, 3, "GNU", 4, id, sizeof id);             /* a valid id, then a truncated note */
 n += note(blob + n, 1, "Xen", 4, id, 8);
 put("/sys/kernel/notes", blob, n - 4);
 ub_storage_set_sample(ROOT, &s);
 CHECK(!s.id[UB_STORAGE_SET_KERNEL][0]);
 n = note(blob, 3, "GNU", 4, id, sizeof id);             /* two build ids */
 n += note(blob + n, 3, "GNU", 4, id, sizeof id);
 put("/sys/kernel/notes", blob, n);
 ub_storage_set_sample(ROOT, &s);
 CHECK(!s.id[UB_STORAGE_SET_KERNEL][0]);
 memset(blob, 0, sizeof blob);                           /* 1 KiB or more: no kernel's notes, even well formed */
 n = note(blob, 3, "GNU", 4, id, sizeof id);
 n += note(blob + n, 1, "Xen", 4, blob + 1024, (uint32_t)(1024 - n - 16));   /* filler from the zeroed upper half */
 CHECK(n == 1024);
 put("/sys/kernel/notes", blob, 1024);
 ub_storage_set_sample(ROOT, &s);
 CHECK(!s.id[UB_STORAGE_SET_KERNEL][0]);
 put("/sys/kernel/notes", blob, 0);
 ub_storage_set_sample(ROOT, &s);
 CHECK(!s.id[UB_STORAGE_SET_KERNEL][0]);
 (void)n;
}
static int hex(const char *s, size_t want) {
 size_t n = 0;
 for (; s[n]; n++) if (!((s[n] >= '0' && s[n] <= '9') || (s[n] >= 'a' && s[n] <= 'f'))) return 0;
 return want ? n == want : n && n % 2 == 0 && n < UB_STORAGE_SET_ID_MAX;
}
static void s9_generated(void) {
 static const struct { uint32_t set; const char *digest; } digests[] = {
#define DIGEST(n, d) {n, d},
  UB_STORAGE_SET_DIGESTS(DIGEST)
 };
 unsigned nd = sizeof digests / sizeof digests[0];
 CHECK(ub_storage_set_row_count >= 2);
 for (unsigned i = 0; i < UB_STORAGE_SET_FILE_COUNT; i++) {
  CHECK(ub_storage_set_paths[i] && ub_storage_set_paths[i][0] == '/');
  for (unsigned j = 0; j < i; j++) CHECK(strcmp(ub_storage_set_paths[i], ub_storage_set_paths[j]));
 }
 for (unsigned d = 0; d < nd; d++) {
  unsigned used = 0;
  CHECK(digests[d].set && hex(digests[d].digest, 64));
  for (unsigned e = 0; e < d; e++) CHECK(digests[e].set != digests[d].set && strcmp(digests[e].digest, digests[d].digest));
  for (unsigned r = 0; r < ub_storage_set_row_count; r++) used += ub_storage_set_rows[r].set == digests[d].set;
  CHECK(used);
 }
 for (unsigned r = 0; r < ub_storage_set_row_count; r++) {
  const struct ub_storage_set_row *w = &ub_storage_set_rows[r];
  unsigned known = 0;
  for (unsigned d = 0; d < nd; d++) known += digests[d].set == w->set;
  CHECK(known == 1 && w->label && w->label[0] && hex(w->build_id, 0));
  for (unsigned i = 0; i < UB_STORAGE_SET_FILE_COUNT; i++) CHECK(w->sha256[i] && hex(w->sha256[i], 64));
  for (unsigned q = 0; q < r; q++) CHECK(strcmp(ub_storage_set_rows[q].label, w->label) && strcmp(ub_storage_set_rows[q].build_id, w->build_id));
 }
}
static void s10_running(void) {
 int before = log_lines;
 ub_storage_set_test_reset();
 CHECK(ub_storage_set_running() == 0);
 CHECK(log_lines == before + 1 && strstr(last_log, "storage set 0 (none known): raw stick reads and writes stay off"));
 CHECK(ub_storage_set_running() == 0 && log_lines == before + 1);   /* once per incarnation */
 world(1, ids[1]);                                       /* the test root and table: row B, set 5 */
 ub_storage_set_test_root = ROOT; ub_storage_set_test_rows = rows; ub_storage_set_test_count = 3;
 ub_storage_set_test_reset();
 CHECK(ub_storage_set_running() == 5 && log_lines == before + 2 && strstr(last_log, "storage set 5:") && strstr(last_log, "the B row"));
 ub_storage_set_test_root = 0; ub_storage_set_test_rows = 0; ub_storage_set_test_count = 0;
 ub_storage_set_test_reset();
}
/* S11: the reader fails after its first chunk */
static int reads;
static ssize_t failing_read(int fd, void *buf, size_t n) {
 if (reads++ == 0) return read(fd, buf, n);
 errno = EIO;
 return -1;
}
static void s11_read_error(void) {
 static char big[8192 + 100];
 char prefix[65];
 struct ub_sha256 h;
 struct ub_storage_set_report r;
 struct ub_storage_set_sample s;
 struct ub_storage_set_row row = rows[0];
 memset(big, 'a', sizeof big);
 ub_sha256_init(&h); ub_sha256_feed(&h, big, 8192); ub_sha256_end(&h, prefix);
 world(0, ids[0]);
 put(ub_storage_set_paths[2], big, sizeof big);
 row.sha256[2] = prefix;                                  /* the row holds the hash of the first 8 KiB only */
 {
  struct ub_storage_set_sample whole;
  ub_storage_set_sample(ROOT, &whole);
  CHECK(whole.id[2][0] && strcmp(whole.id[2], prefix));  /* read whole, the file is not its prefix */
 }
 /* only file 2 is left, so the failing reader's first read is its first chunk */
 for (unsigned i = 0; i < UB_STORAGE_SET_FILE_COUNT; i++) if (i != 2) { char p[512]; snprintf(p, sizeof p, ROOT "%s", ub_storage_set_paths[i]); unlink(p); }
 reads = 0;
 ub_storage_set_test_read = failing_read;
 ub_storage_set_sample(ROOT, &s);
 ub_storage_set_test_read = read;
 CHECK(!s.id[2][0]);                                     /* unread, not the prefix's hash */
 CHECK(ub_storage_set_match(&row, 1, &s, &r) == 0 && (r.unread & 1u << 2));
}
static void s12_label(void) {
 struct ub_storage_set_row again[3];
 struct ub_storage_set_report r;
 memcpy(again, rows, sizeof again);
 again[0].label = "other"; again[1].label = "1.82"; again[2].label = "";
 world(1, ids[1]);
 CHECK(check(&r) == 5 && r.row == 1);
 {
  struct ub_storage_set_sample s;
  ub_storage_set_sample(ROOT, &s);
  CHECK(ub_storage_set_match(again, 3, &s, &r) == 5 && r.row == 1);
 }
}
/* X: the extracts' files at the player's paths (symlinks), the generated rows. */
/* The GNU build-id notes in a kernel image (36 bytes each: the vDSO's and the kernel's). */
static unsigned image_notes(const char *root, unsigned char out[4][36]) {
 static const unsigned char head[16] = {4,0,0,0, 20,0,0,0, 3,0,0,0, 'G','N','U',0};
 char path[1024];
 unsigned found = 0;
 long size;
 unsigned char *img;
 FILE *f;
 snprintf(path, sizeof path, "%s/decoded/MAIN/fma4-kernel-uncompressed.bin", root);
 f = fopen(path, "rb");
 if (!f) return 0;
 fseek(f, 0, SEEK_END); size = ftell(f); fseek(f, 0, SEEK_SET);
 img = malloc((size_t)size);
 if (img && fread(img, 1, (size_t)size, f) == (size_t)size)
  for (long i = 0; i + 36 <= size; i += 4) if (!memcmp(img + i, head, 16) && found < 4) memcpy(out[found++], img + i, 36);
 free(img);
 fclose(f);
 return found;
}
static void x_extracts(const char *v182, const char *v185) {
 const char *roots[2] = {v182, v185}, *labels[2] = {"1.82", "1.85"};
 for (unsigned f = 0; f < 2; f++) {
  struct ub_storage_set_sample s;
  struct ub_storage_set_report r;
  const struct ub_storage_set_row *row = 0;
  for (unsigned i = 0; i < ub_storage_set_row_count; i++) if (!strcmp(ub_storage_set_rows[i].label, labels[f])) row = &ub_storage_set_rows[i];
  CHECK(row != 0);
  if (!row) continue;
  if (system("rm -rf " ROOT)) {}
  for (unsigned i = 0; i < UB_STORAGE_SET_FILE_COUNT; i++) {
   const char *p = ub_storage_set_paths[i];
   char from[1024], to[512], d[512];
   if (!strncmp(p, "/usr/", 5)) snprintf(from, sizeof from, "%s/appfs/%s", roots[f], p + 5);
   else snprintf(from, sizeof from, "%s/rootfs%s", roots[f], p);
   snprintf(to, sizeof to, ROOT "%s", p);
   snprintf(d, sizeof d, "%s", to); *strrchr(d, '/') = 0; mkdirs(d);
   CHECK(!symlink(from, to));
  }
  {
   unsigned char notes[4][36];
   unsigned n = image_notes(roots[f], notes), hits = 0, at = 0;
   char hex[41];
   for (unsigned i = 0; i < n; i++) {
    for (unsigned j = 0; j < 20; j++) snprintf(hex + 2 * j, 3, "%02x", notes[i][16 + j]);
    if (!strcmp(hex, row->build_id)) { hits++; at = i; }
   }
   CHECK(n == 2 && hits == 1);                          /* the vDSO's note and the kernel's */
   if (hits == 1) put("/sys/kernel/notes", notes[at], 36);
  }
  ub_storage_set_sample(ROOT, &s);
  for (unsigned i = 0; i < UB_STORAGE_SET_FILE_COUNT; i++) CHECK(!strcmp(s.id[i], row->sha256[i]));
  CHECK(ub_storage_set_match(ub_storage_set_rows, ub_storage_set_row_count, &s, &r) == 1 && r.set == row->set);
  printf("storage_set_test extract %s: the 7 files hash to the %s row, set %u\n", roots[f], labels[f], (unsigned)r.set);
 }
}

int main(int argc, char **argv) {
 tables();
 s1_s2_match();
 s3_one_file();
 s4_kernel();
 s5_s6_unread();
 s7_mixed();
 s8_notes();
 s9_generated();
 s10_running();
 s11_read_error();
 s12_label();
 if (argc == 3) x_extracts(argv[1], argv[2]);
 if (system("rm -rf " ROOT)) {}
 if (failures) { printf("storage_set_test FAILED: %d\n", failures); return 1; }
 printf("storage_set_test passed: whole-row match, a set across rows, each file and the kernel differing, unreadable parts, "
        "mixed rows, the notes parser, the generated table, once per incarnation, a read error, labels%s\n",
        argc == 3 ? ", the 1.82 and 1.85 extracts in set 1" : "");
 return 0;
}
