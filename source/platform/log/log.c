/* engage's side of the one RAM log (log.h): the level gate, the owner's rotation and identity line,
 * and the saved copy. The append itself is the primitive's (line.c). */
#define _GNU_SOURCE
#include "log.h"
#include "platform/os/linux44.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

int ub_log_level=UB_INFO;

/* Only the process that opened the log as its owner rotates it. Forked helper children (BD watcher,
 * DVD guard) and the crash reporter only append, so two renames can never interleave. */
static pid_t owner;
static unsigned segment;
static char identity[256];
static int rotating,rename_said;

/* stderr becomes the RAM log so stray library messages land there too. */
void ub_log_attach(void){
 int fd=open(UB_LOG_FILE,O_WRONLY|O_CREAT|O_APPEND|O_NOFOLLOW|O_CLOEXEC,0600);
 if(fd>=0){if(fd!=2){dup2(fd,2);close(fd);}else fcntl(2,F_SETFD,0);}
 setvbuf(stderr,0,_IONBF,0);
}
void ub_log_open(void){ub_log_attach();owner=getpid();segment=0;rename_said=0;identity[0]=0;}
unsigned ub_log_segment(void){return segment;}
static int is_owner(void){return owner&&getpid()==owner;}
static void identity_line(void){if(identity[0])ub_log_line("core","%s seg %u",identity,segment);}
void ub_log_identity_set(const char *text){
 snprintf(identity,sizeof identity,"%s",text?text:"");
 identity_line();
}

/* The segment the owner wrote into is above the limit: it becomes the predecessor, the next one
 * starts with the identity line, and stderr follows it. A failed rename is said once and tried
 * again at the next check. */
static void rotate(void){
 if(rotating)return;
 rotating=1;
 if(!rename(UB_LOG_FILE,UB_LOG_PREV)){
  segment++;rename_said=0;
  identity_line();
  ub_log_attach();
 }else if(!rename_said){
  int e=errno;rename_said=1;
  ub_log_line("core","the RAM log cannot be rotated (%s); it grows until the next try succeeds",strerror(e));
 }
 rotating=0;
}
static void measure(int fd,void *ctx){
 struct ub_kstat64 k;
 if(!ub_k_fstat(fd,&k))*(long long *)ctx=(long long)k.size;
}
void ub_log_tick(void){
 long long size=-1;int fd;
 if(!is_owner())return;
 fd=open(UB_LOG_FILE,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
 if(fd<0)return;
 measure(fd,&size);close(fd);
 if(size>UB_LOG_SEGMENT)rotate();
}

void ub_log(const char *module,int level,const char *format,...){
 char line[UB_LOG_LINE_MAX];va_list args;int n,m,saved=errno,own;long long size=-1;
 if(level>ub_log_level&&level!=UB_ALWAYS)return;
 n=ub_log_envelope(line,sizeof line,module);
 if(n<0){errno=saved;return;}
 va_start(args,format);m=vsnprintf(line+n,sizeof line-(size_t)n,format,args);va_end(args);
 if(m<0){errno=saved;return;}
 n+=m;if(n>(int)sizeof line-2)n=(int)sizeof line-2;
 while(n>0&&line[n-1]=='\n')n--;
 line[n++]='\n';
 own=is_owner()&&!rotating;
 ub_log_append(line,(size_t)n,own?measure:0,&size);
 if(own&&size>UB_LOG_SEGMENT)rotate();
 errno=saved;
}

/* ---- the saved copy ----------------------------------------------------------------------------- */
struct seg { int fd; unsigned long long ino; long long size; };
static int seg_open(const char *path,struct seg *s){
 struct ub_kstat64 k;
 s->fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);s->size=0;s->ino=0;
 if(s->fd<0)return -1;
 if(ub_k_fstat(s->fd,&k)||(k.mode&0170000)!=0100000){close(s->fd);s->fd=-1;return -1;}
 s->ino=(unsigned long long)k.ino;s->size=(long long)k.size;
 return 0;
}
static ssize_t pread_all(int fd,char *buf,size_t n,long long at){
 size_t got=0;
 while(got<n){ssize_t r=pread(fd,buf+got,n-got,(off_t)(at+(long long)got));if(r<0&&errno==EINTR)continue;if(r<=0)break;got+=(size_t)r;}
 return (ssize_t)got;
}
/* The first line start at or after from in s (0 is one; so is the byte after a '\n'): its
 * offset, s->size when none, or -1 when s cannot be read up to its size. */
static long long line_start(const struct seg *s,long long from){
 char buf[4096];
 if(from<=0)return 0;
 for(long long at=from-1;at<s->size;){
  size_t want=s->size-at<(long long)sizeof buf?(size_t)(s->size-at):sizeof buf;
  ssize_t n=pread_all(s->fd,buf,want,at);char *nl;
  if(n<(ssize_t)want)return -1;              /* a read error or an end before the size it had */
  if((nl=memchr(buf,'\n',(size_t)n)))return at+(nl-buf)+1;
  at+=n;
 }
 return s->size;
}
static int write_all(int fd,const char *p,size_t n){
 while(n){ssize_t w=write(fd,p,n);if(w<0&&errno==EINTR)continue;if(w<=0)return -1;p+=w;n-=(size_t)w;}
 return 0;
}
/* Walks [from, s->size) of s: copies it to out (out < 0: only looks), and returns 1 when needle
 * (when given) occurs in it, 0 when not, -1 on a read or write failure. */
static int walk(const struct seg *s,long long from,int out,const char *needle){
 char buf[UB_LOG_LINE_MAX+8192];size_t carry=0,len=needle?strlen(needle):0;int found=0;
 for(long long at=from;at<s->size;){
  size_t want=s->size-at<8192?(size_t)(s->size-at):8192,have;
  ssize_t n=pread_all(s->fd,buf+carry,want,at);
  if(n<(ssize_t)want)return -1;
  if(out>=0&&write_all(out,buf+carry,(size_t)n))return -1;
  at+=n;have=carry+(size_t)n;
  if(len&&!found&&memmem(buf,have,needle,len))found=1;
  carry=len&&!found?(have<UB_LOG_LINE_MAX?have:UB_LOG_LINE_MAX):0;   /* a match across two reads */
  if(carry)memmove(buf,buf+have-carry,carry);
 }
 return found;
}
/* Where each part starts for budget: all of the current segment (its newest bytes from a line when
 * larger), then the newest lines of the predecessor that fill the rest. A current segment cut at a
 * line leaves no room for the predecessor: what the cut left over (less than a line) would let one
 * old line in before the current tail, a gap with nothing to show it. 0, or -1 on a read failure. */
static int select_parts(const struct seg *cur,const struct seg *prev,unsigned long long budget,long long *cur_from,long long *prev_from){
 unsigned long long left=budget;
 *cur_from=0;*prev_from=0;
 if(cur->fd>=0){
  if((unsigned long long)cur->size>left&&(*cur_from=line_start(cur,cur->size-(long long)left))<0)return -1;
  left-=(unsigned long long)(cur->size-*cur_from);
  if(*cur_from>0){*prev_from=prev->fd>=0?prev->size:0;return 0;}
 }
 if(prev->fd>=0&&(unsigned long long)prev->size>left&&(*prev_from=line_start(prev,prev->size-(long long)left))<0)return -1;
 return 0;
}
#ifdef UB_HOST_TEST
/* Tests: runs between the snapshot's two opens (a rotation there). */
void (*ub_log_test_between_opens)(void);
#endif
int ub_log_snapshot(int out,unsigned long long budget,struct ub_log_snap *snap){
 struct seg cur,prev;char needle[sizeof identity+16],first[UB_LOG_LINE_MAX];
 long long cur_from=0,prev_from=0;int found=0,rc=-1,head=0;
 memset(snap,0,sizeof *snap);
 if(budget<2u*UB_LOG_LINE_MAX)return -1;
 seg_open(UB_LOG_FILE,&cur);    /* the current first: a rotation before the next open shows as one inode twice */
#ifdef UB_HOST_TEST
 if(ub_log_test_between_opens)ub_log_test_between_opens();
#endif
 seg_open(UB_LOG_PREV,&prev);
 if(cur.fd>=0&&prev.fd>=0&&cur.ino==prev.ino){close(prev.fd);prev.fd=-1;}
 if(cur.fd<0&&prev.fd<0)return -1;
 snap->ino=cur.ino;snap->size=cur.fd>=0?cur.size:-1;
 snap->prev_ino=prev.fd>=0?prev.ino:0;snap->prev_size=prev.fd>=0?prev.size:-1;
 needle[0]=0;
 if(identity[0]){
  /* this owner's identity lines: the envelope's channel, then the body up to " seg " */
  snprintf(needle,sizeof needle,"core: %s seg ",identity);
  head=ub_log_envelope(first,sizeof first,"core");
  if(head>=0){int m=snprintf(first+head,sizeof first-(size_t)head,"%s seg %u\n",identity,segment);head=m<0||m>=(int)sizeof first-head?0:head+m;}
  else head=0;
 }
 /* the newest bytes within the whole budget; only when no identity line of this owner is among them
  * is the selection made again within the budget less the line that then goes first */
 if(select_parts(&cur,&prev,budget,&cur_from,&prev_from))goto done;
 if(head){
  int f=prev.fd>=0?walk(&prev,prev_from,-1,needle):0;
  if(f<0||(!f&&cur.fd>=0&&(f=walk(&cur,cur_from,-1,needle))<0))goto done;
  found=f>0;
  if(!found){
   if(select_parts(&cur,&prev,budget-(unsigned long long)head,&cur_from,&prev_from)||write_all(out,first,(size_t)head))goto done;
   snap->bytes+=(unsigned long long)head;snap->identity_added=1;
  }
 }
 if(prev.fd>=0){if(walk(&prev,prev_from,out,0)<0)goto done;snap->bytes+=(unsigned long long)(prev.size-prev_from);}
 if(cur.fd>=0){if(walk(&cur,cur_from,out,0)<0)goto done;snap->bytes+=(unsigned long long)(cur.size-cur_from);}
 rc=0;
 done:
 if(cur.fd>=0)close(cur.fd);
 if(prev.fd>=0)close(prev.fd);
 return rc;
}
