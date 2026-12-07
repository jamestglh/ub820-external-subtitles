/* The log's primitive (log.h): a line by path, no lock, no buffer. Only libc's open, write, close,
 * snprintf, vsnprintf, getpid and the raw clock_gettime of linux44.h, so every process Helper runs
 * code in can link it (each payload's imports pinned in boundaries.json undefined_imports). */
#define _GNU_SOURCE
#include "log.h"
#include "platform/os/linux44.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static unsigned lost;
unsigned ub_log_lost(void){return __atomic_load_n(&lost,__ATOMIC_RELAXED);}
static void count_lost(unsigned n){if(n)__atomic_add_fetch(&lost,n,__ATOMIC_RELAXED);}
/* The lines in bytes[0..len) a write did not complete: each '\n' in the unwritten part (a cut
 * line's '\n' is unwritten too). */
static unsigned lines_in(const char *bytes,size_t len){
 unsigned n=0;
 for(size_t i=0;i<len;i++)n+=bytes[i]=='\n';
 return n?n:1;
}

int ub_log_envelope(char *out,size_t cap,const char *channel){
 struct ub_ktime32 t={0,0};int n,saved=errno;
 ub_k_clock_gettime(CLOCK_MONOTONIC,&t);
 n=snprintf(out,cap,"%5ld.%01ld %s: ",(long)t.sec,(long)(t.nsec/100000000),channel?channel:"core");
 errno=saved;
 return n<0||(size_t)n>=cap?-1:n;
}

#ifdef UB_HOST_TEST
/* Tests: runs between the open and the write (a writer stalled there), with the bytes to be written. */
void (*ub_log_test_stall)(const char *bytes,size_t len);
#endif
int ub_log_append(const char *bytes,size_t len,void (*measure)(int fd,void *ctx),void *ctx){
 int fd,saved=errno;ssize_t w;
 /* O_NONBLOCK: a FIFO put at the path fails at once (ENXIO without a reader) instead of blocking the writer's
  * thread; a regular file on tmpfs ignores it */
 fd=open(UB_LOG_FILE,O_WRONLY|O_APPEND|O_CREAT|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK,0600);
 if(fd<0){count_lost(lines_in(bytes,len));errno=saved;return -1;}
#ifdef UB_HOST_TEST
 if(ub_log_test_stall)ub_log_test_stall(bytes,len);
#endif
 do w=write(fd,bytes,len);while(w<0&&errno==EINTR);
 if(w!=(ssize_t)len){
  size_t done=w>0?(size_t)w:0;
  count_lost(lines_in(bytes+done,len-done));
  /* a cut line ends here, so the next line of any process starts a line of its own (best effort:
   * the file system that cut it may refuse this byte too) */
  if(done&&bytes[done-1]!='\n'){ssize_t r;do r=write(fd,"\n",1);while(r<0&&errno==EINTR);}
 }
 if(measure)measure(fd,ctx);
 close(fd);
 errno=saved;
 return w==(ssize_t)len?0:-1;
}

int ub_log_vline(const char *channel,const char *fmt,va_list ap){
 char line[UB_LOG_LINE_MAX];int n,m,saved=errno,rc=-1;
 n=ub_log_envelope(line,sizeof line,channel);
 if(n>=0){
  m=vsnprintf(line+n,sizeof line-(size_t)n,fmt,ap);
  if(m>=0){
   n+=m;if(n>(int)sizeof line-2)n=(int)sizeof line-2;
   while(n>0&&line[n-1]=='\n')n--;
   line[n++]='\n';
   rc=ub_log_append(line,(size_t)n,0,0);
  }
 }
 errno=saved;
 return rc;
}
int ub_log_line(const char *channel,const char *fmt,...){
 va_list ap;int rc;
 va_start(ap,fmt);rc=ub_log_vline(channel,fmt,ap);va_end(ap);
 return rc;
}

int ub_log_payload_identity(const char *proc,const char *payload,const char *version,unsigned build_id){
 char channel[48];int saved=errno,rc=-1;
 if(snprintf(channel,sizeof channel,"%s[%d]",proc?proc:"payload",(int)getpid())<(int)sizeof channel)
  rc=ub_log_line(channel,"Helper %s build 0x%08x payload %s",version?version:"?",build_id,payload?payload:"?");
 else count_lost(1);
 errno=saved;
 return rc;
}

int ub_log_channel(const char *channel,const char *record,size_t len){
 char out[2*UB_LOG_LINE_MAX];size_t used=0,at=0;int rc=0,saved=errno;
 while(at<len){
  const char *nl=memchr(record+at,'\n',len-at);
  size_t body=nl?(size_t)(nl-(record+at)):len-at;   /* without its '\n' */
  char env[64];int e=ub_log_envelope(env,sizeof env,channel);
  if(e<0){count_lost(lines_in(record+at,len-at));rc=-1;break;}
  if(body>UB_LOG_LINE_MAX-1-(size_t)e)body=UB_LOG_LINE_MAX-1-(size_t)e;   /* room for the envelope and '\n' */
  if(used+(size_t)e+body+1>sizeof out){if(ub_log_append(out,used,0,0))rc=-1;used=0;}
  memcpy(out+used,env,(size_t)e);used+=(size_t)e;
  memcpy(out+used,record+at,body);used+=body;
  out[used++]='\n';
  at=nl?(size_t)(nl-record)+1:len;
 }
 if(used&&ub_log_append(out,used,0,0))rc=-1;
 errno=saved;
 return rc;
}
