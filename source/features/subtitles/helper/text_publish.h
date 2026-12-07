/* Helper side of TEXT mode (engines/text_handoff.h): the engine library embedded in
 * engage written to RAM, and the handoff record each bdplay TEXT session
 * reads. Used by module.c (text_globals); host-tested by text_publish_test.c.
 * The helper runs with glibc 2.39 statically on Linux 4.4: only plain
 * open/write/fchmod/rename/unlink here (platform/os/sys.h covers what needs care). */
#ifndef UB_TEXT_PUBLISH_H
#define UB_TEXT_PUBLISH_H
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "features/subtitles/engines/text_handoff.h"
#include "platform/os/sha256.h"
#include "platform/os/sys.h"

/* Atomic private-record writer (temporary file with a per-process name, then rename; 0600): the handoff record
 * below (one writer in engage, build.py's one-owner rule). */
static inline int ub_br_private_write(const char *path,const void *input,size_t size){
 static unsigned serial;char temp[192];int fd=-1,rc=0;size_t used=0;ssize_t n;
 for(unsigned attempt=0;attempt<16&&fd<0;attempt++){
  int length=snprintf(temp,sizeof temp,"%s.tmp-%ld-%u",path,(long)getpid(),++serial);
  if(length<0||(size_t)length>=sizeof temp)return -1;
  fd=open(temp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
  if(fd<0&&errno!=EEXIST)return -1;
 }
 if(fd<0)return -1;
 while(used<size){n=write(fd,(const char *)input+used,size-used);if(n<0&&errno==EINTR)continue;if(n<=0){rc=-1;break;}used+=(size_t)n;}
 if(close(fd))rc=-1;
 if(!rc&&rename(temp,path))rc=-1;
 if(rc)unlink(temp);
 return rc;
}

/* SHA-256 of a file's whole content; 0 ok. */
static int ub_text_file_sha(const char *path, char out[65]) {
 struct ub_sha256 h;
 unsigned char buf[8192];
 ssize_t n;
 int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
 if (fd < 0) return -1;
 ub_sha256_init(&h);
 while ((n = read(fd, buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR)) if (n > 0) ub_sha256_feed(&h, buf, (size_t)n);
 close(fd);
 if (n < 0) return -1;
 ub_sha256_end(&h, out);
 return 0;
}
/* The library as dir/file (0500, dir 0700): kept when that name already
 * holds these bytes (a live player may have it mapped; another build has
 * another name), else written to a temporary name, then renamed. 0 ok. */
static int ub_text_publish_library(const char *dir, const char *file, const unsigned char *data, size_t size, const char *sha,
                                   char *path, size_t cap) {
 char got[65], tmp[UB_TEXT_PATH_BYTES + 32];
 size_t done = 0;
 int fd, bad;
 if ((size_t)snprintf(path, cap, "%s/%s", dir, file) >= cap) return -1;
 if (mkdir(dir, 0700) && errno != EEXIST) return -1;
 {
  /* an existing directory must be ours and private, not a link;
   * ub_fstat: the 4.4 kernel's own call, no statx (platform/os/sys.h) */
  struct ub_stat st;
  int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC), bad;
  if (dfd < 0) return -1;
  bad = ub_fstat(dfd, &st) || !S_ISDIR(st.mode) || st.uid != (unsigned)geteuid() || (st.mode & 077);
  close(dfd);
  if (bad) return -1;
 }
 if (!ub_text_file_sha(path, got) && !strcmp(got, sha)) return 0;
 if ((size_t)snprintf(tmp, sizeof tmp, "%s.tmp-%ld", path, (long)getpid()) >= sizeof tmp) return -1;
 unlink(tmp);
 fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
 if (fd < 0) return -1;
 while (done < size) {
  ssize_t w = write(fd, data + done, size - done);
  if (w < 0 && errno == EINTR) continue;
  if (w <= 0) break;
  done += (size_t)w;
 }
 bad = done != size;
 if (!bad && fchmod(fd, 0500)) bad = 1;
 if (close(fd)) bad = 1;
 if (bad || rename(tmp, path)) { unlink(tmp); return -1; }
 return ub_text_file_sha(path, got) || strcmp(got, sha) ? -1 : 0;
}
/* The handoff record for mode (UB_TEXT_SHADOW / UB_TEXT_OWN). style: the RAM
 * copy of subtitle_style.cfg or 0 (Classic). */
static void ub_text_handoff_make(struct ub_text_handoff *h, int mode, const char *library, const char *sha, size_t bytes,
                                 int font_percent, int bottom_align, const char *style) {
 memset(h, 0, sizeof *h);
 h->magic = UB_TEXT_HANDOFF_MAGIC; h->version = UB_TEXT_HANDOFF_VERSION; h->size = sizeof *h; h->mode = (uint32_t)mode;
 snprintf(h->library, sizeof h->library, "%s", library);
 snprintf(h->sha256, sizeof h->sha256, "%s", sha);
 h->library_bytes = (uint32_t)bytes;
 h->font_percent = font_percent; h->bottom_align = bottom_align;
 if (style) snprintf(h->style, sizeof h->style, "%s", style);
}
#endif
