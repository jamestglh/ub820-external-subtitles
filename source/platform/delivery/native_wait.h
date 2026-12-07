/* Native EV waits are indefinite APIs returning positive error numbers.
 * Readiness is process-instance specific and also requires the DSO mapping:
 * a stale file must not authorize stopping a process after exec/reuse. */
#ifndef UB_NATIVE_WAIT_H
#define UB_NATIVE_WAIT_H
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifndef UB_NATIVE_WAIT_DIR
#define UB_NATIVE_WAIT_DIR "/tmp/.ub820_native_events"
#endif
#ifndef UB_NATIVE_WAIT_LIBRARY
#define UB_NATIVE_WAIT_LIBRARY "/tmp/.ub820_premain/libub_premain.so" /* the pre-main loader (native_events) */
#endif
#define UB_NATIVE_WAIT_ENV "UB820_NATIVE_WAIT"
#define UB_NATIVE_WAIT_VALUE "v2"
#define UB_NATIVE_DB_QUEUE 0x90c45000u
static inline int ub_native_wait_process(const char *name){
 static const char *const names[]={"apl_bdv","apl_setting","apl_meda_bdplay","apl_meda_dvdv"};
 for(unsigned i=0;i<sizeof names/sizeof *names;i++){
  size_t n=strlen(names[i]);
  if(!strncmp(name,names[i],n)&&(!name[n]||!strcmp(name+n," (deleted)")))return 1;
 }
 return 0;
}

static inline unsigned long long ub_native_wait_birth(const char *stat){
 const char *p=strrchr(stat,')');unsigned field=3;
 if(!p)return 0;
 for(p++;*p;){
  while(*p==' ')p++;
  if(!*p)break;
  if(field==22){
   unsigned long long n=0;if(*p<'0'||*p>'9')return 0;
   while(*p>='0'&&*p<='9'){unsigned d=(unsigned)(*p++-'0');if(n>(ULLONG_MAX-d)/10)return 0;n=10*n+d;}
   return *p==' '||*p=='\n'||!*p?n:0;
  }
  while(*p&&*p!=' ')p++;
  field++;
 }
 return 0;
}
static inline int ub_native_wait_read(const char *path,char *out,size_t capacity){
 int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);ssize_t n;size_t used=0;
 if(fd<0)return -1;
 while(used+1<capacity){n=read(fd,out+used,capacity-1-used);if(n<0&&errno==EINTR)continue;if(n<0){close(fd);return -1;}if(!n)break;used+=(size_t)n;}
 close(fd);out[used]=0;return (int)used;
}
static inline int ub_native_wait_number(const char **cursor,unsigned base,unsigned long long *value){
 const char *p=*cursor;unsigned long long n=0;int any=0;
 while(*p>='0'&&(unsigned)(*p-'0')<base){
  unsigned d=(unsigned)(*p++-'0');if(n>(ULLONG_MAX-d)/base)return -1;
  n=base*n+d;any=1;
 }
 if(!any)return -1;
 *cursor=p;*value=n;return 0;
}

struct ub_part;
/* One shared native-loader service, independent of region settings. */
int ub_native_bd_publish(int policy);
struct ub_part *ub_native_bd_part(void);
/* Rebuild the launch plans now rather than at the next tick: a decision
 * that a plan carries changed (region auto saw a new disc). The bit mask of
 * published programs, or -1 when the service is not published. */
int ub_native_plans_refresh(void);
#endif
