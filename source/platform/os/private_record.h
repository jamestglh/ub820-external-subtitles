/* Reading a small private RAM record and a process's birth (with Helper: the helper, its payloads and the
 * legacy records under /tmp). Stateless, so that a payload's units may share it: the atomic writer of such
 * records, with its per-process name counter, is the TEXT handoff's in engage
 * (features/subtitles/helper/text_publish.h; one writer, build.py's one-owner rule). */
#ifndef UB_OS_PRIVATE_RECORD_H
#define UB_OS_PRIVATE_RECORD_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#include "platform/os/linux44.h"

/* Fixed small RAM records only. fstat64 itself (platform/os/linux44.h): payloads bind the
 * player's glibc 2.20, which has no fstat symbol, and the 4.4 kernel has no statx. */
static inline int ub_br_private_size(int fd,size_t expected){
 struct ub_kstat64 k;unsigned mode,uid;int64_t size;
 if(ub_k_fstat(fd,&k))return -1;
 mode=k.mode;uid=k.uid;size=k.size;
 return S_ISREG(mode)&&!(mode&077)&&uid==(unsigned)geteuid()&&size==(int64_t)expected?0:-1;
}
/* 0 valid,1 definitely absent at open, -1 existing/unknown/invalid. Callers
 * must not treat a damaged persistence claim as permission for another save. */
static inline int ub_br_private_read(const char *path,void *output,size_t expected){
 int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK),rc=-1;size_t used=0;ssize_t n;unsigned char extra;
 if(fd<0)return errno==ENOENT?1:-1;
 if(ub_br_private_size(fd,expected))goto done;
 while(used<expected){n=read(fd,(char *)output+used,expected-used);if(n<0&&errno==EINTR)continue;if(n<=0)goto done;used+=(size_t)n;}
 do{n=read(fd,&extra,1);}while(n<0&&errno==EINTR);
 if(!n)rc=0;
done:
 if(close(fd))rc=-1;
 return rc;
}
static inline int ub_br_birth(unsigned pid,uint64_t *born){
 char path[64],text[2048],*p,*save;unsigned field=3;ssize_t n;int fd;
 if(!pid||pid>INT32_MAX||!born)return -1;
 snprintf(path,sizeof path,"/proc/%u/stat",pid);
 fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);if(fd<0)return -1;
 do{n=read(fd,text,sizeof text-1);}while(n<0&&errno==EINTR);
 close(fd);if(n<=0||n==(ssize_t)sizeof text-1)return -1;text[n]=0;
 p=strrchr(text,')');if(!p)return -1;
 for(p=strtok_r(p+1," ",&save);p;p=strtok_r(0," ",&save),field++){
  if(field==3&&(p[0]=='Z'||p[0]=='X'||p[0]=='x'))return -2;
  if(field==22){
  uint64_t value=0;if(!*p)return -1;
  for(const char *digit=p;*digit;digit++){
   unsigned d=(unsigned char)*digit-'0';
   if(d>9||value>UINT64_C(1844674407370955161)||
      (value==UINT64_C(1844674407370955161)&&d>5))return -1;
   value=value*10u+d;
  }
  if(!value)return -1;
  *born=value;return 0;
  }
 }
 return -1;
}
#endif
