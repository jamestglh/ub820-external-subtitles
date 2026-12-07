/* The storage set of the running player (storage_set.h). */
#define _GNU_SOURCE
#include "platform/store/storage_set.h"
#include "platform/log/log.h"
#include "platform/os/sha256.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define UB_STORAGE_SET_ROW(set, label, build_id, ...) {set, label, build_id, {__VA_ARGS__}},
const struct ub_storage_set_row ub_storage_set_rows[] = { UB_STORAGE_SET_ROWS(UB_STORAGE_SET_ROW) };
const unsigned ub_storage_set_row_count = sizeof ub_storage_set_rows / sizeof ub_storage_set_rows[0];
#define UB_STORAGE_SET_PATH(path) path,
const char *const ub_storage_set_paths[UB_STORAGE_SET_FILE_COUNT] = { UB_STORAGE_SET_FILES(UB_STORAGE_SET_PATH) };
_Static_assert(sizeof ub_storage_set_paths / sizeof ub_storage_set_paths[0] == UB_STORAGE_SET_FILE_COUNT,
               "UB_STORAGE_SET_FILE_COUNT names every file");

#ifdef UB_HOST_TEST
/* Test seams: the player's "/" and table for ub_storage_set_running, the read call, and the once-cache. */
const char *ub_storage_set_test_root;
const struct ub_storage_set_row *ub_storage_set_test_rows;
unsigned ub_storage_set_test_count;
ssize_t (*ub_storage_set_test_read)(int fd, void *buf, size_t n) = read;
static int running_done;
void ub_storage_set_test_reset(void) { running_done = 0; }
#define READ ub_storage_set_test_read
#else
#define READ read
#endif

static ssize_t read_some(int fd, void *buf, size_t n) {
 ssize_t got;
 do got = READ(fd, buf, n); while (got < 0 && errno == EINTR);
 return got;
}
/* SHA-256 of a whole regular file as lowercase hex; out "" when it cannot be read to its end. */
static void hash_file(const char *path, char out[UB_STORAGE_SET_ID_MAX]) {
 unsigned char buf[8192];
 struct ub_sha256 h;
 ssize_t got;
 int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOCTTY);
 out[0] = 0;
 if (fd < 0) return;
 ub_sha256_init(&h);
 while ((got = read_some(fd, buf, sizeof buf)) > 0) ub_sha256_feed(&h, buf, (size_t)got);
 close(fd);
 if (got == 0) ub_sha256_end(&h, out);                       /* only a read that reached EOF names the file */
}
static uint32_t le32(const unsigned char *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
/* The kernel's GNU build id from its notes (sysfs ksysfs.c "notes": the bytes __start_notes..__stop_notes,
 * one 36-byte note on both analysed kernels) as lowercase hex. The whole blob must be well formed (every
 * note inside it) and hold exactly one nonempty NT_GNU_BUILD_ID (type 3, name "GNU"); else out "". */
static void kernel_build_id(const char *path, char out[UB_STORAGE_SET_ID_MAX]) {
 unsigned char notes[1024];
 size_t n = 0, off = 0, id = 0, id_len = 0;
 unsigned ids = 0;
 ssize_t got = 0;
 int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOCTTY);
 out[0] = 0;
 if (fd < 0) return;
 while (n < sizeof notes && (got = read_some(fd, notes + n, sizeof notes - n)) > 0) n += (size_t)got;
 close(fd);
 if (got < 0 || n == sizeof notes) return;                     /* an error, or a blob of 1 KiB or more: no kernel's */
 while (off < n) {
  uint32_t namesz, descsz, type;
  size_t name, desc, next;
  if (n - off < 12) return;                                    /* a truncated header */
  namesz = le32(notes + off); descsz = le32(notes + off + 4); type = le32(notes + off + 8);
  if (namesz > n || descsz > n) return;
  name = off + 12; desc = name + ((namesz + 3u) & ~3u); next = desc + ((descsz + 3u) & ~3u);
  if (next > n) return;                                        /* a note past the end */
  if (type == 3 && namesz == 4 && !memcmp(notes + name, "GNU", 4)) { ids++; id = desc; id_len = descsz; }
  off = next;
 }
 if (ids != 1 || !id_len || id_len * 2 >= UB_STORAGE_SET_ID_MAX) return;
 for (size_t i = 0; i < id_len; i++) snprintf(out + 2 * i, 3, "%02x", notes[id + i]);
}

void ub_storage_set_sample(const char *root, struct ub_storage_set_sample *out) {
 char path[512];
 memset(out, 0, sizeof *out);
 for (unsigned i = 0; i < UB_STORAGE_SET_FILE_COUNT; i++)
  if (snprintf(path, sizeof path, "%s%s", root, ub_storage_set_paths[i]) < (int)sizeof path) hash_file(path, out->id[i]);
 if (snprintf(path, sizeof path, "%s/sys/kernel/notes", root) < (int)sizeof path) kernel_build_id(path, out->id[UB_STORAGE_SET_KERNEL]);
}

uint32_t ub_storage_set_match(const struct ub_storage_set_row *rows, unsigned count,
                              const struct ub_storage_set_sample *s, struct ub_storage_set_report *r) {
 unsigned best = 0;
 memset(r, 0, sizeof *r);
 r->row = -1;
 for (unsigned p = 0; p < UB_STORAGE_SET_PARTS; p++) if (!s->id[p][0]) r->unread |= 1u << p;
 for (unsigned i = 0; i < count; i++) {
  uint32_t differ = 0;
  unsigned equal = 0;
  for (unsigned p = 0; p < UB_STORAGE_SET_PARTS; p++) {
   const char *want = p == UB_STORAGE_SET_KERNEL ? rows[i].build_id : rows[i].sha256[p];
   if (s->id[p][0] && want && !strcmp(s->id[p], want)) equal++;
   else differ |= 1u << p;
  }
  if (r->row < 0 || equal > best) { best = equal; r->row = (int)i; r->differ = differ; }
  if (!differ && rows[i].set) { r->set = rows[i].set; r->row = (int)i; r->differ = 0; return r->set; }
 }
 return 0;
}

uint32_t ub_storage_set_running(void) {
#ifndef UB_HOST_TEST
 static int running_done;
#endif
 static uint32_t set;
 const char *root = "";
 const struct ub_storage_set_row *rows = ub_storage_set_rows;
 unsigned count = ub_storage_set_row_count;
 struct ub_storage_set_sample s;
 struct ub_storage_set_report r;
 char parts[512];
 size_t n = 0;
 if (running_done) return set;
 running_done = 1;
#ifdef UB_HOST_TEST
 if (ub_storage_set_test_root) root = ub_storage_set_test_root;
 if (ub_storage_set_test_rows) { rows = ub_storage_set_test_rows; count = ub_storage_set_test_count; }
#endif
 ub_storage_set_sample(root, &s);
 set = ub_storage_set_match(rows, count, &s, &r);
 if (set) {
  ub_log("storage", UB_ALWAYS, "storage set %u: the 7 storage files and the kernel build id equal the %s row of storage_sets.h",
         (unsigned)set, rows[r.row].label);
  return set;
 }
 parts[0] = 0;
 for (unsigned p = 0; p < UB_STORAGE_SET_PARTS && n < sizeof parts; p++) {
  const char *name = p == UB_STORAGE_SET_KERNEL ? "kernel build id" : strrchr(ub_storage_set_paths[p], '/') + 1;
  if (r.differ & (1u << p))
   n += (size_t)snprintf(parts + n, sizeof parts - n, " %s %s;", name, (r.unread & (1u << p)) ? "unreadable" : s.id[p]);
 }
 ub_log("storage", UB_ALWAYS, "storage set 0 (none known): raw stick reads and writes stay off; differs from the %s row:%s",
        r.row >= 0 ? rows[r.row].label : "(no row)", parts);
 return 0;
}
