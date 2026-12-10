/* The saved copy of the one RAM log (platform/log ub_log_snapshot;
 * and 10 LG4):
 *   newest     predecessor and current larger than the budget: all of the current segment and the
 *              newest part of the predecessor that fills the rest, in file order, starting at a line;
 *              the last line of the current segment (a crash line) is always in it;
 *   big        a current segment larger than the budget alone: its newest part from a line on;
 *   cut        the same with fixed line lengths, whatever the host's uptime: the bytes the cut
 *              leaves (less than a line) hold a short line of the predecessor, which stays out;
 *   dedup      a rotation between the two opens (the same inode twice): the segment once;
 *   identity   no identity line of this owner in what was kept: the current one goes first (with
 *              the current segment number); one kept: nothing is added;
 *   exact      the identity kept: the whole budget used, segments of exactly the budget whole;
 *   failure    a segment cut shorter than its size between its open and its read: the copy fails;
 *   small      both segments within the budget: both whole, the predecessor first; (ino, size) are
 *              the current segment's at its open. */
#define _GNU_SOURCE
#define UB_CASE_TEST "log_snapshot_test"
#include "platform/log/log.h"
#include "tests/ub_test_case.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#c);failures++;}}while(0)
extern void (*ub_log_test_between_opens)(void);

#define BUDGET (64u*1024u)
#define OUT UB_LOG_FILE ".snap"
static char snap[4*BUDGET],buf[8*BUDGET];
static size_t slurp(const char *path,char *b,size_t cap){
 int fd=open(path,O_RDONLY);size_t got=0;ssize_t n;
 while(fd>=0&&got<cap-1&&(n=read(fd,b+got,cap-1-got))>0)got+=(size_t)n;
 if(fd>=0)close(fd);
 b[got]=0;return got;
}
static void fresh(void){unlink(UB_LOG_FILE);unlink(UB_LOG_PREV);unlink(OUT);}
/* n lines "<stamp> <ch>: <tag> <i> <pad>" through the primitive (the owner never rotates here:
 * the job's segment is larger than anything these cases write) */
static void lines(const char *ch,const char *tag,int n,int pad){
 char p[400];memset(p,'.',sizeof p);p[pad<(int)sizeof p?pad:(int)sizeof p-1]=0;
 for(int i=0;i<n;i++)ub_log_line(ch,"%s %d %s",tag,i,p);
}
static void rotate_by_hand(void){CHECK(!rename(UB_LOG_FILE,UB_LOG_PREV));}
static size_t take(struct ub_log_snap *s,int *rc){
 int fd=open(OUT,O_WRONLY|O_CREAT|O_TRUNC,0600);*rc=ub_log_snapshot(fd,BUDGET,s);close(fd);
 return slurp(OUT,snap,sizeof snap);
}
/* every line of t[0..n) starts with an envelope ("<spaces><digits>.<digit> ") and ends with '\n' */
static int whole_lines(const char *t,size_t n){
 for(size_t at=0;at<n;){
  const char *nl=memchr(t+at,'\n',n-at);size_t i=at;
  if(!nl)return 0;
  while(t[i]==' ')i++;
  if(t[i]<'0'||t[i]>'9')return 0;
  at=(size_t)(nl-t)+1;
 }
 return 1;
}
static char identity[160];
static void own(void){
 ub_log_open();
 snprintf(identity,sizeof identity,UB_LOG_IDENTITY "test build 0x00000001 fw unknown engage 0123456789abcdef pid %d",(int)getpid());
}

static void newest(void){
 struct ub_log_snap s;int rc;size_t n,ncur;
 fresh();own();
 lines("old","prev",400,200);rotate_by_hand();          /* ~90 KiB of predecessor */
 lines("new","cur",100,200);ub_log_line("crash","the last line before the crash");
 ncur=slurp(UB_LOG_FILE,buf,sizeof buf);
 n=take(&s,&rc);
 CHECK(!rc&&n<=BUDGET&&n==s.bytes&&!s.identity_added);   /* no identity set: nothing to add */
 CHECK(n>BUDGET-400);                                     /* filled up to a line of the budget */
 CHECK(n>=ncur&&!memcmp(snap+n-ncur,buf,ncur));          /* all of the current segment, last */
 CHECK(strstr(snap,"crash: the last line before the crash\n")&&snap[n-1]=='\n');
 CHECK(!strstr(snap,"prev 0 ")&&strstr(snap,"prev 399 "));   /* the newest of the predecessor, not the oldest */
 CHECK(whole_lines(snap,n));
 {struct stat st;CHECK(!stat(UB_LOG_FILE,&st)&&s.ino==(unsigned long long)st.st_ino&&s.size==(long long)st.st_size);}
}
static void big(void){
 struct ub_log_snap s;int rc;size_t n;
 fresh();own();
 lines("old","prev",10,50);rotate_by_hand();
 lines("new","cur",400,200);ub_log_line("crash","tail");
 n=take(&s,&rc);
 CHECK(!rc&&n<=BUDGET&&n>BUDGET-400&&whole_lines(snap,n));
 CHECK(!strstr(snap,"prev ")&&!strstr(snap,"cur 0 ")&&strstr(snap,"cur 399 ")&&strstr(snap,"crash: tail\n"));
}
/* path: n lines of exactly len bytes ("<stamp> <tag> <i> ...\n", the envelope whole_lines reads) */
static void fixed_lines(const char *path,const char *tag,int n,int len){
 FILE *f=fopen(path,"w");char l[200];
 for(int i=0;f&&i<n;i++){
  int k=snprintf(l,sizeof l,"%7d.0 %s %05d ",i,tag,i);
  memset(l+k,'.',(size_t)(len-1-k));l[len-1]='\n';fwrite(l,1,(size_t)len,f);
 }
 CHECK(f&&!fclose(f));
}
static void cut(void){
 struct ub_log_snap s;int rc;size_t n;
 fresh();own();
 /* 700 lines of 100 bytes: the budget's cut is at 4464, the next line at 4500, so the current
  * part is 65500 bytes and 36 are left, room for one 20-byte line of the predecessor */
 fixed_lines(UB_LOG_PREV,"p",10,20);fixed_lines(UB_LOG_FILE,"cur",700,100);
 n=take(&s,&rc);
 CHECK(!rc&&n==65500u&&whole_lines(snap,n));
 CHECK(!strstr(snap," p ")&&!strncmp(snap,"     45.0 cur 00045 ",20));
}
static void rotate_now(void){rotate_by_hand();lines("after","late",3,10);}
static void dedup(void){
 struct ub_log_snap s;int rc;size_t n;
 fresh();own();
 lines("older","gone",20,10);rotate_by_hand();            /* the predecessor the rotation replaces */
 lines("mid","once",20,10);
 ub_log_test_between_opens=rotate_now;
 n=take(&s,&rc);
 ub_log_test_between_opens=0;
 CHECK(!rc&&whole_lines(snap,n));
 {unsigned k=0;for(const char *p=snap;(p=strstr(p,"once 0 "));p++)k++;CHECK(k==1);}   /* once, not twice */
 CHECK(strstr(snap,"once 19 ")&&!strstr(snap,"gone ")&&!strstr(snap,"late "));
}
static void identity_rule(void){
 struct ub_log_snap s;int rc;size_t n;char want[240];
 /* kept: the identity line is in the current segment's first lines and the budget holds it */
 fresh();own();ub_log_identity_set(identity);lines("new","cur",20,10);
 n=take(&s,&rc);
 snprintf(want,sizeof want,"core: %s seg 0\n",identity);
 {unsigned k=0;for(const char *p=snap;(p=strstr(p,want));p++)k++;CHECK(!rc&&k==1&&!s.identity_added);}
 (void)n;
 /* trimmed out: the identity line went with the oldest part, so the current one comes first */
 lines("new","more",400,200);
 n=take(&s,&rc);
 CHECK(!rc&&s.identity_added&&n<=BUDGET&&whole_lines(snap,n));
 {const char *nl=strchr(snap,'\n');CHECK(nl&&strstr(snap,want)==nl-strlen(want)+1);}   /* the first line */
 CHECK(strstr(snap,"more 399 ")&&!strstr(snap,"cur 0 "));
 /* nothing set: nothing to add */
 fresh();own();ub_log_identity_set(0);lines("new","bare",3,10);
 n=take(&s,&rc);CHECK(!rc&&!s.identity_added&&n&&!strstr(snap,UB_LOG_IDENTITY));
 /* an identity line of another engage (another pid) does not count */
 fresh();own();ub_log_identity_set(identity);unlink(UB_LOG_FILE);
 ub_log_line("core",UB_LOG_IDENTITY "test build 0x00000001 fw unknown engage 0123456789abcdef pid 1 seg 7");
 n=take(&s,&rc);
 {const char *nl=strchr(snap,'\n');CHECK(!rc&&s.identity_added&&nl&&strstr(snap,want)==nl-strlen(want)+1&&strstr(snap,"pid 1 seg 7"));}
}
/* the whole budget is used when this owner's identity line is kept: segments of exactly the budget
 * come out whole; a segment cut shorter than its size between its open and its read fails the copy */
static void exact(void){
 struct ub_log_snap s;int rc;size_t n,np,nc,total;
 fresh();own();ub_log_identity_set(identity);lines("a","first",100,200);rotate_by_hand();
 ub_log_identity_set(identity);lines("b","second",20,100);
 np=slurp(UB_LOG_PREV,buf,sizeof buf);nc=slurp(UB_LOG_FILE,buf+np,sizeof buf-np);total=np+nc;
 { int fd=open(OUT,O_WRONLY|O_CREAT|O_TRUNC,0600);rc=ub_log_snapshot(fd,total,&s);close(fd);n=slurp(OUT,snap,sizeof snap); }
 CHECK(!rc&&!s.identity_added&&n==total&&!memcmp(snap,buf,n));
}
static void cut_short(void){ if(truncate(UB_LOG_FILE,100)){} }
static void read_failure(void){
 struct ub_log_snap s;int rc;size_t n;
 fresh();own();lines("new","cur",400,200);
 ub_log_test_between_opens=cut_short;
 n=take(&s,&rc);
 ub_log_test_between_opens=0;
 CHECK(rc==-1);(void)n;
}
static void small(void){
 struct ub_log_snap s;int rc;size_t n,np,nc;
 fresh();own();lines("a","first",10,10);rotate_by_hand();lines("b","second",10,10);
 np=slurp(UB_LOG_PREV,buf,sizeof buf);nc=slurp(UB_LOG_FILE,buf+np,sizeof buf-np);
 n=take(&s,&rc);
 CHECK(!rc&&n==np+nc&&!memcmp(snap,buf,n));
 /* only a predecessor (the current segment not created yet): it alone */
 unlink(UB_LOG_FILE);n=take(&s,&rc);CHECK(!rc&&n==np&&s.ino==0&&s.size==-1&&s.prev_size==(long long)np);
 /* nothing at all */
 unlink(UB_LOG_PREV);n=take(&s,&rc);CHECK(rc==-1&&!n);
}

int main(void){
 UB_CASE(0,newest);
 UB_CASE(0,big);
 UB_CASE(0,cut);
 UB_CASE(0,dedup);
 UB_CASE(0,identity_rule);
 UB_CASE(0,exact);
 UB_CASE(0,read_failure);
 UB_CASE(0,small);
 if(ub_case_finish())failures++;
 printf("%s (%d failures)\n",failures?"log_snapshot_test FAILED":"log_snapshot_test passed",failures);
 return failures!=0;
}
