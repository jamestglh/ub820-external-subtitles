/* The blob lane (blob.h): immutable, content-addressed documents owned by their publisher.
 *
 * The publisher's table (one per process, used only by its bus handling thread) holds one
 * reference count per (sha256, size) and at most UB_BUS_BLOB_LIVE_MAX distinct documents:
 * put() of content already held adds a reference and writes nothing; drop() removes the
 * file when the last reference goes. A file is written whole under a private temporary
 * name (O_EXCL, O_NOFOLLOW, 0600) and renamed into place, so a reader never sees a part.
 * A reader opens the name of the publisher it knows, with O_NOFOLLOW, and takes only a
 * regular file of its uid with mode 0600 and the ref's size whose SHA-256 is the ref's.
 */
#include "platform/bus/sys.h"
#include "platform/bus/blob.h"
#include "platform/os/sha256.h"

static struct {
 UB_BUS_OWNER_T owner;
 uint32_t pid, birth32, tmp_n;
 uint32_t tmp_stale;   /* n + 1 of a temporary whose unlink failed: removed before another is made */
 /* count 0 with stale set: the last drop could not unlink the file; the publisher still owns
  * its cleanup and tries again before the slot is reused (the reaper keeps a live publisher's) */
 struct { uint8_t sha[32]; uint32_t size, count; uint8_t stale; } e[UB_BUS_BLOB_LIVE_MAX];
} pub;

static void digest(const void *data, uint32_t size, uint8_t out[32]) {
 struct ub_sha256 s; uint64_t bits; uint8_t pad = 0x80;
 ub_sha256_init(&s);
 ub_sha256_feed(&s, data, size);
 bits = s.n * 8u;
 ub_sha256_feed(&s, &pad, 1); pad = 0;
 while (s.used != 56u) ub_sha256_feed(&s, &pad, 1);
 for (unsigned i = 0; i < 8u; i++) s.b[56 + i] = (uint8_t)(bits >> (56u - 8u * i));
 ub_sha256_block(&s, s.b);
 for (unsigned i = 0; i < 8u; i++) {
  out[4 * i] = (uint8_t)(s.h[i] >> 24); out[4 * i + 1] = (uint8_t)(s.h[i] >> 16);
  out[4 * i + 2] = (uint8_t)(s.h[i] >> 8); out[4 * i + 3] = (uint8_t)s.h[i];
 }
}
/* <dir>/.tmp-<pid>.<birth32>-<n> */
static void tmp_name(char out[160], uint32_t n) {
 char *o = ub_bus_cat(out, out + 160, UB_BUS_BLOB_DIR "/.tmp-");
 o = ub_bus_dec32(o, pub.pid); *o++ = '.';
 o = ub_bus_dec32(o, pub.birth32); *o++ = '-';
 ub_bus_dec32(o, n);
}
/* <dir>/<pid>.<birth32>.<sha256 hex> */
static void blob_name(char out[160], uint32_t pid, uint32_t birth32, const uint8_t sha[32]) {
 char *o = ub_bus_cat(out, out + 160, UB_BUS_BLOB_DIR "/");
 o = ub_bus_dec32(o, pid); *o++ = '.';
 o = ub_bus_dec32(o, birth32); *o++ = '.';
 for (unsigned i = 0; i < 32u; i++) o = ub_bus_hex32(o, sha[i], 2);
}
static int self(void) {
 uint64_t b;
 if (pub.pid == (uint32_t)getpid() && pub.birth32) return 0;
 if (ub_bus_proc_birth((uint32_t)getpid(), &b)) return -1;
 memset(&pub, 0, sizeof pub);   /* a new process (a fork) holds no document */
 pub.pid = (uint32_t)getpid(); pub.birth32 = (uint32_t)b; pub.owner = UB_BUS_OWNER_SELF();
 return 0;
}
static int write_all(int fd, const uint8_t *p, uint32_t n) {
 while (n) {
  ssize_t w = write(fd, p, n);
  if (w < 0 && errno == EINTR) continue;
  if (w <= 0) return -1;
  p += w; n -= (uint32_t)w;
 }
 return 0;
}
int ub_bus_blob_put(const void *data, uint32_t size, struct ub_bus_blob_ref *ref) {
 uint8_t sha[32]; char name[160], tmp[160]; int fd; unsigned slot = UB_BUS_BLOB_LIVE_MAX;
 if (!size || size > UB_BUS_BLOB_MAX || !data || !ref || self()) return -1;
 UB_BUS_OWNER_CHECK(pub.owner, "blob lane used from a second thread");
 digest(data, size, sha);
 int fresh = 1;
 for (unsigned i = 0; i < UB_BUS_BLOB_LIVE_MAX; i++) {
  /* the same document, held (one more reference) or stale (its file is rewritten into the
   * same slot, so no other slot can ever name it) */
  if ((pub.e[i].count || pub.e[i].stale) && pub.e[i].size == size && !memcmp(pub.e[i].sha, sha, 32)) {
   slot = i; fresh = !pub.e[i].count; break;
  }
 }
 if (fresh) {
  for (unsigned i = 0; i < UB_BUS_BLOB_LIVE_MAX && slot == UB_BUS_BLOB_LIVE_MAX; i++) {
   if (pub.e[i].count) continue;
   if (pub.e[i].stale) {   /* the earlier unlink failed: retried before the slot is reused */
    blob_name(name, pub.pid, pub.birth32, pub.e[i].sha);
    if (unlink(name) && errno != ENOENT) continue;
    pub.e[i].stale = 0;
   }
   slot = i;
  }
  if (slot == UB_BUS_BLOB_LIVE_MAX) return -1;
  if (!ub_bus_dir_ok(UB_BUS_ROOT) || !ub_bus_dir_ok(UB_BUS_BLOB_DIR)) return -1;
  if (pub.tmp_stale) {   /* one orphaned temporary at most: its cleanup first */
   tmp_name(tmp, pub.tmp_stale - 1u);
   if (unlink(tmp) && errno != ENOENT) return -1;
   pub.tmp_stale = 0;
  }
  blob_name(name, pub.pid, pub.birth32, sha);
  uint32_t n = pub.tmp_n++;
  tmp_name(tmp, n);
  fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) return -1;
  int bad = write_all(fd, data, size);
  if (close(fd) || bad || rename(tmp, name)) {
   if (unlink(tmp) && errno != ENOENT) pub.tmp_stale = n + 1u;
   return -1;
  }
  memcpy(pub.e[slot].sha, sha, 32); pub.e[slot].size = size; pub.e[slot].stale = 0;
 }
 pub.e[slot].count++;
 memcpy(ref->sha256, sha, 32); ref->size = size; ref->reserved = 0;
 return 0;
}
void ub_bus_blob_drop(const struct ub_bus_blob_ref *ref) {
 char name[160];
 if (!ref || self()) return;
 UB_BUS_OWNER_CHECK(pub.owner, "blob lane used from a second thread");
 for (unsigned i = 0; i < UB_BUS_BLOB_LIVE_MAX; i++) {
  if (!pub.e[i].count || pub.e[i].size != ref->size || memcmp(pub.e[i].sha, ref->sha256, 32)) continue;
  if (--pub.e[i].count) return;
  blob_name(name, pub.pid, pub.birth32, ref->sha256);
  pub.e[i].stale = unlink(name) && errno != ENOENT;
  return;
 }
 ub_bus_log("blob drop of a document this process does not hold (size %u)", ref->size, 0, 0);
}
int32_t ub_bus_blob_get(const struct ub_bus_peer *publisher, const struct ub_bus_blob_ref *ref, void *buf, uint32_t cap) {
 char name[160]; uint8_t sha[32], extra; uint32_t got = 0; ssize_t r; int fd;
 if (!publisher || !ref || !buf || ref->reserved || !ref->size || ref->size > UB_BUS_BLOB_MAX || ref->size > cap) return -1;
 blob_name(name, publisher->pid, (uint32_t)publisher->birth, ref->sha256);
 /* O_NONBLOCK: a FIFO squatting the name must not block the reader before the type check */
 fd = open(name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
 if (fd < 0) return -1;
 if (!ub_bus_file_ok(fd, (int64_t)ref->size)) { close(fd); return -1; }
 while (got < ref->size) {
  r = read(fd, (uint8_t *)buf + got, ref->size - got);
  if (r < 0 && errno == EINTR) continue;
  if (r <= 0) break;
  got += (uint32_t)r;
 }
 do r = read(fd, &extra, 1); while (r < 0 && errno == EINTR);
 close(fd);
 if (got != ref->size || r != 0) return -1;
 digest(buf, got, sha);
 return memcmp(sha, ref->sha256, 32) ? -1 : (int32_t)got;
}
