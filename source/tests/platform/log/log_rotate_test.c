/* The one RAM log's rotation (platform/log):
 *   concurrent  four appending processes x 10 000 lines while the owner rotates once: every line is
 *               in UB_LOG_PREV or the current segment exactly once, never split, and the new segment
 *               begins with the owner's identity line "... pid <p> seg 1";
 *   stalled     a writer stopped between its open and its write across two rotations writes into an
 *               unlinked inode: its line is lost, and a reader that last saw segment 0 finds
 *               segments 1 and 2 named by their identity lines, so it reports the gap;
 *   numbering   each rotation's identity line carries the next segment number and this pid, and is
 *               within the first lines of its segment; a failed rename is said once.
 * The job builds it with a small UB_LOG_SEGMENT (run_tests.py). */
#define _GNU_SOURCE
#define UB_CASE_TEST "log_rotate_test"
#include "platform/log/log.h"
#include "tests/ub_test_case.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#c);failures++;}}while(0)
extern void (*ub_log_test_stall)(const char *bytes,size_t len);

static char *slurp(const char *path,size_t *len){
 struct stat st;char *b;int fd=open(path,O_RDONLY);size_t got=0;
 *len=0;
 if(fd<0)return calloc(1,1);
 if(fstat(fd,&st)){close(fd);return calloc(1,1);}
 b=malloc((size_t)st.st_size+1);
 while(b&&got<(size_t)st.st_size){ssize_t n=read(fd,b+got,(size_t)st.st_size-got);if(n<=0)break;got+=(size_t)n;}
 close(fd);if(b)b[got]=0;*len=got;return b;
}
static void fresh(void){unlink(UB_LOG_FILE);unlink(UB_LOG_PREV);}
static char identity[128];
static void own(void){
 ub_log_open();
 snprintf(identity,sizeof identity,UB_LOG_IDENTITY "test build 0x00000001 fw unknown engage 0123456789abcdef pid %d",(int)getpid());
 ub_log_identity_set(identity);
}
/* The segment number of the first identity line of this owner in path, or -1. */
static int seg_of(const char *path){
 size_t n;char *t=slurp(path,&n),*p;int seg=-1;
 if((p=strstr(t,identity))&&!strncmp(p+strlen(identity)," seg ",5))seg=atoi(p+strlen(identity)+5);
 free(t);return seg;
}

#define WRITERS 4
#define LINES 10000
/* every line "<stamp> w<k>: <i> <pad>": present once across both segments, and whole */
static void concurrent(void){
 static unsigned char seen[WRITERS][LINES];pid_t kid[WRITERS];int whole=1,dup=0,missing=0;
 fresh();own();memset(seen,0,sizeof seen);
 for(int k=0;k<WRITERS;k++){
  kid[k]=fork();
  if(!kid[k]){char ch[8];snprintf(ch,sizeof ch,"w%d",k);
   for(int i=0;i<LINES;i++)ub_log_line(ch,"%05d %s",i,"abcdefghijklmnopqrstuvwxyz0123456789");
   _exit(ub_log_lost()?3:0);}
 }
 for(int done=0;done<WRITERS;){
  int status;pid_t p=waitpid(-1,&status,WNOHANG);
  if(p>0){CHECK(WIFEXITED(status)&&!WEXITSTATUS(status));done++;continue;}
  ub_log_tick();                       /* the owner's tick, as engage's loop runs it */
 }
 ub_log_tick();
 CHECK(ub_log_segment()==1);            /* exactly one rotation: the job's segment holds 1.5 of them */
 CHECK(seg_of(UB_LOG_FILE)==1);
 {size_t n[2];char *t[2]={slurp(UB_LOG_PREV,&n[0]),slurp(UB_LOG_FILE,&n[1])};
  CHECK(n[0]>UB_LOG_SEGMENT&&n[1]>0);
  for(int f=0;f<2;f++){
   char *p=t[f],*end=t[f]+n[f];
   if(n[f]&&end[-1]!='\n')whole=0;
   while(p<end){
    char *nl=memchr(p,'\n',(size_t)(end-p)),*c;int k,i;
    if(!nl)break;
    *nl=0;
    if((c=strstr(p," w"))&&sscanf(c," w%d: %d ",&k,&i)==2){
     if(k<0||k>=WRITERS||i<0||i>=LINES||strlen(c)!=5+6+36)whole=0;
     else if(seen[k][i]++)dup++;
    }else if(!strstr(p," core: "))whole=0;   /* a split line would show as neither */
    p=nl+1;
   }
  }
  free(t[0]);free(t[1]);}
 for(int k=0;k<WRITERS;k++)for(int i=0;i<LINES;i++)if(!seen[k][i])missing++;
 CHECK(whole);CHECK(!dup);CHECK(!missing);
 if(dup||missing)printf("log_rotate_test: %d duplicated, %d missing lines\n",dup,missing);
}

/* the stalled writer: it opened the segment of the moment, then waits for "go" before its write */
static int ready[2],go[2];
static void stall(const char *bytes,size_t len){char b=0;(void)bytes;(void)len;if(write(ready[1],&b,1)<0){}if(read(go[0],&b,1)<0){}}
/* The owner's lines until its segment changes, at most a segment and a bit. */
static void owner_fill(void){
 char pad[300];unsigned s=ub_log_segment();memset(pad,'p',sizeof pad-1);pad[sizeof pad-1]=0;
 for(int i=0;i<UB_LOG_SEGMENT/300+64&&ub_log_segment()==s;i++)ub_log("fill",UB_ALWAYS,"%d %s",i,pad);
}
static void stalled(void){
 pid_t kid;int status;size_t n[2];char *t[2];int reader_seg;
 fresh();own();
 CHECK(!pipe(ready)&&!pipe(go));
 /* across exactly one rotation: the line lands in the predecessor, once */
 kid=fork();
 if(!kid){ub_log_test_stall=stall;_exit(ub_log_line("late","across one rotation")?4:0);}
 {char b;CHECK(read(ready[0],&b,1)==1);}
 owner_fill();CHECK(ub_log_segment()==1);
 {char b=1;CHECK(write(go[1],&b,1)==1);}
 CHECK(waitpid(kid,&status,0)==kid&&WIFEXITED(status)&&!WEXITSTATUS(status));
 t[0]=slurp(UB_LOG_PREV,&n[0]);t[1]=slurp(UB_LOG_FILE,&n[1]);
 {unsigned k=0;for(char *p=t[0];(p=strstr(p,"late: across one rotation\n"));p++)k++;CHECK(k==1);}
 CHECK(!strstr(t[1],"across one rotation"));
 free(t[0]);free(t[1]);
 fresh();own();
 reader_seg=seg_of(UB_LOG_FILE);CHECK(reader_seg==0);   /* a reader holding segment 0 */
 kid=fork();
 if(!kid){ub_log_test_stall=stall;_exit(ub_log_line("late","the stalled line")?4:0);}
 {char b;CHECK(read(ready[0],&b,1)==1);}               /* it holds segment 0 open */
 owner_fill();owner_fill();                              /* two rotations: segment 0 is unlinked */
 CHECK(ub_log_segment()==2);
 {char b=1;CHECK(write(go[1],&b,1)==1);}
 CHECK(waitpid(kid,&status,0)==kid&&WIFEXITED(status)&&!WEXITSTATUS(status));   /* its write succeeded */
 t[0]=slurp(UB_LOG_PREV,&n[0]);t[1]=slurp(UB_LOG_FILE,&n[1]);
 CHECK(!strstr(t[0],"the stalled line")&&!strstr(t[1],"the stalled line"));     /* into the unlinked inode */
 /* the gap is visible from the numbers: the reader last saw 0, the segments now are 1 and 2 */
 CHECK(seg_of(UB_LOG_PREV)==1&&seg_of(UB_LOG_FILE)==2);
 CHECK(seg_of(UB_LOG_PREV)-reader_seg==1);               /* one segment the reader did not hold: 1 */
 free(t[0]);free(t[1]);
 close(ready[0]);close(ready[1]);close(go[0]);close(go[1]);
}

/* every rotation: "... pid <p> seg <r>" within the first lines of the new segment, r counting up */
static void numbering(void){
 fresh();own();
 CHECK(seg_of(UB_LOG_FILE)==0);
 for(unsigned r=1;r<=3;r++){
  size_t n;char *t,want[200];
  owner_fill();CHECK(ub_log_segment()==r);
  t=slurp(UB_LOG_FILE,&n);
  snprintf(want,sizeof want," core: %s seg %u\n",identity,r);
  CHECK(n&&strstr(t,want)&&(size_t)(strstr(t,want)-t)<2u*UB_LOG_LINE_MAX);   /* among its first lines */
  CHECK(strstr(t,"pid ")!=0);
  free(t);
 }
 /* a rename that fails: said once, the log goes on growing, the next rename works */
 {size_t n;char *t;int said;
  unlink(UB_LOG_PREV);CHECK(!mkdir(UB_LOG_PREV,0700));{int fd=open(UB_LOG_PREV "/x",O_WRONLY|O_CREAT,0600);if(fd>=0)close(fd);}
  owner_fill();CHECK(ub_log_segment()==3);
  t=slurp(UB_LOG_FILE,&n);said=0;for(char *p=t;(p=strstr(p,"cannot be rotated"));p++)said++;
  CHECK(said==1);free(t);
  unlink(UB_LOG_PREV "/x");CHECK(!rmdir(UB_LOG_PREV));
  ub_log_tick();CHECK(ub_log_segment()==4);}
}

int main(void){
 UB_CASE(0,concurrent);
 UB_CASE(0,stalled);
 UB_CASE(0,numbering);
 if(ub_case_finish())failures++;
 printf("%s (%d failures)\n",failures?"log_rotate_test FAILED":"log_rotate_test passed",failures);
 return failures!=0;
}
