/* text_publish.h: the helper writes the embedded engine library to RAM
 * (0500, directory 0700, by content: kept when the bytes match, replaced
 * when another build left different bytes under the name) and makes the
 * handoff record the payload reads (engines/text_handoff.h): field contents, NUL
 * termination, sizes; and the payload's reader accepts it (private record
 * checks, ub_text_verify's hash check against the published file).
 * The record's bytes and paths are an exception to one mechanism per concern and fixed:
 * a golden record (the bytes the writer makes for fixed inputs) and the
 * production paths as strings. */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#include "features/subtitles/helper/text_publish.h"
#include "platform/os/private_record.h"
#include <assert.h>
#include <stdlib.h>
#include <sys/stat.h>

#define CHECK(c) do { if (!(c)) { printf("text_publish_test FAILED: %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

#ifndef UB_TEXT_PUBLISH_TEST_DIR
#define UB_TEXT_PUBLISH_TEST_DIR "/tmp/ub820-text-publish-test"
#endif
/* ub_text_handoff_make(OWN, UB_TEXT_DIR "/" UB_TEXT_LIB_PREFIX "0123456789abcdef.so", "0123..cdef" x4, 0x12345, 122, 1, 0):
 * the 356 bytes, little-endian, that engage writes and TEXT reads */
static const char golden_handoff[] =
  "555854480100000064010000020000002f746d702f2e75623832305f74657874"
  "2f6c69627562737562746578742d303132333435363738396162636465662e73"
  "6f00000000000000000000000000000000000000000000000000000000000000"
  "0000000000000000000000000000000000000000000000000000000000000000"
  "0000000000000000000000000000000030313233343536373839616263646566"
  "3031323334353637383961626364656630313233343536373839616263646566"
  "3031323334353637383961626364656600000000452301007a00000001000000"
  "0000000000000000000000000000000000000000000000000000000000000000"
  "0000000000000000000000000000000000000000000000000000000000000000"
  "0000000000000000000000000000000000000000000000000000000000000000"
  "0000000000000000000000000000000000000000000000000000000000000000"
  "00000000";
static void golden_test(const char *dir) {
 struct ub_text_handoff h, back;
 unsigned char want[sizeof h];
 char hp[240];
 unsigned i;
 /* the paths the reader and the writer agree on (production values: this test does not override UB_TEXT_DIR) */
 CHECK(!strcmp(UB_TEXT_DIR, "/tmp/.ub820_text") && !strcmp(UB_TEXT_HANDOFF, "/tmp/.ub820_text/handoff"));
 CHECK(!strcmp(UB_TEXT_LIB_PREFIX, "libubsubtext-") && UB_TEXT_PATH_BYTES == 128u);
 CHECK(UB_TEXT_HANDOFF_MAGIC == 0x48545855u && UB_TEXT_HANDOFF_VERSION == 1u && sizeof h == 356u);
 CHECK(UB_TEXT_NATIVE == 0 && UB_TEXT_SHADOW == 1 && UB_TEXT_OWN == 2 && UB_TEXT_HANDOFF_VERBOSE == 1u);
 CHECK(sizeof golden_handoff == 2u * sizeof h + 1u);
 for (i = 0; i < sizeof want; i++) {
  unsigned v;
  CHECK(sscanf(golden_handoff + 2u * i, "%2x", &v) == 1);
  want[i] = (unsigned char)v;
 }
 ub_text_handoff_make(&h, UB_TEXT_OWN, UB_TEXT_DIR "/" UB_TEXT_LIB_PREFIX "0123456789abcdef.so",
                      "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", 0x00012345u, 122, 1, 0);
 CHECK(!memcmp(&h, want, sizeof want));
 /* through the file as engage writes it and TEXT reads it */
 snprintf(hp, sizeof hp, "%s/handoff.golden", dir);
 CHECK(!ub_br_private_write(hp, &h, sizeof h));
 CHECK(!ub_br_private_read(hp, &back, sizeof back) && !memcmp(&back, want, sizeof want));
 CHECK(!unlink(hp));
}
int main(void) {
 static unsigned char lib[100000];
 char dir[80], path[UB_TEXT_PATH_BYTES], sha[65], got[65];
 struct ub_sha256 h;
 struct stat st;
 struct ub_text_handoff ho, back;
 unsigned i;
 mkdir(UB_TEXT_PUBLISH_TEST_DIR, 0700);
 snprintf(dir, sizeof dir, "%s/ram", UB_TEXT_PUBLISH_TEST_DIR);
 for (i = 0; i < sizeof lib; i++) lib[i] = (unsigned char)(i * 131u + 7u);
 ub_sha256_init(&h); ub_sha256_feed(&h, lib, sizeof lib); ub_sha256_end(&h, sha);
 /* first publication */
 CHECK(!ub_text_publish_library(dir, "libubsubtext-0123456789abcdef.so", lib, sizeof lib, sha, path, sizeof path));
 CHECK(!stat(dir, &st) && (st.st_mode & 0777) == 0700);
 CHECK(!stat(path, &st) && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0500 && st.st_size == (off_t)sizeof lib);
 CHECK(!ub_text_file_sha(path, got) && !strcmp(got, sha));
 /* again: the same bytes are kept (same inode: a live mapping is never replaced) */
 {
  ino_t ino = st.st_ino;
  CHECK(!ub_text_publish_library(dir, "libubsubtext-0123456789abcdef.so", lib, sizeof lib, sha, path, sizeof path));
  CHECK(!stat(path, &st) && st.st_ino == ino);
 }
 /* other bytes under the name (a damaged copy): replaced by rename, a new inode */
 {
  ino_t ino = st.st_ino;
  CHECK(!chmod(path, 0600));
  { FILE *f = fopen(path, "r+b"); CHECK(f && fputc('X', f) != EOF && !fclose(f)); }
  CHECK(!ub_text_publish_library(dir, "libubsubtext-0123456789abcdef.so", lib, sizeof lib, sha, path, sizeof path));
  CHECK(!stat(path, &st) && st.st_ino != ino && (st.st_mode & 0777) == 0500);
  CHECK(!ub_text_file_sha(path, got) && !strcmp(got, sha));
 }
 /* a wrong expected hash is a failure, never a published library */
 CHECK(ub_text_publish_library(dir, "libubsubtext-ffffffffffffffff.so", lib, sizeof lib, "00", path, sizeof path) == -1);
 /* a path that does not fit */
 { char small[16]; CHECK(ub_text_publish_library(dir, "libubsubtext-0123456789abcdef.so", lib, sizeof lib, sha, small, sizeof small) == -1); }
 /* the handoff */
 snprintf(path, sizeof path, "%s/libubsubtext-0123456789abcdef.so", dir);
 ub_text_handoff_make(&ho, UB_TEXT_SHADOW, path, sha, sizeof lib, 122, 1, 0);
 CHECK(ho.magic == UB_TEXT_HANDOFF_MAGIC && ho.version == UB_TEXT_HANDOFF_VERSION && ho.size == sizeof ho && ho.mode == UB_TEXT_SHADOW);
 CHECK(!strcmp(ho.library, path) && !strcmp(ho.sha256, sha) && ho.library_bytes == sizeof lib && ho.font_percent == 122 && ho.bottom_align == 1 && !ho.style[0]);
 CHECK(memchr(ho.library, 0, sizeof ho.library) && memchr(ho.sha256, 0, sizeof ho.sha256) && memchr(ho.style, 0, sizeof ho.style));
 {
  char hp[240];
  snprintf(hp, sizeof hp, "%s/handoff", dir);
  CHECK(!ub_br_private_write(hp, &ho, sizeof ho));
  CHECK(!ub_br_private_read(hp, &back, sizeof back) && !memcmp(&ho, &back, sizeof ho));
  CHECK(!stat(hp, &st) && !(st.st_mode & 077));
 }
 ub_text_handoff_make(&ho, UB_TEXT_OWN, path, sha, sizeof lib, 90, 0, "/tmp/x/subtitle_style.cfg");
 CHECK(ho.mode == UB_TEXT_OWN && !strcmp(ho.style, "/tmp/x/subtitle_style.cfg") && ho.font_percent == 90 && !ho.bottom_align);
 golden_test(dir);
 printf("text_publish_test passed: library written 0500 by content (kept, replaced, refused), handoff record made and read back, "
        "its 356 bytes and paths equal to the golden record (the TEXT bootstrap pair)\n");
 return 0;
}
