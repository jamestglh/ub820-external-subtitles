/* The one RAM log's lines (platform/log):
 *   envelope   ub_log, ub_log_line: "<sec>.<tenth> <channel>: <body>\n", trailing newlines dropped,
 *              cut to UB_LOG_LINE_MAX; ub_log's level gate (UB_ALWAYS always);
 *   channels   records of the engines' legacy formatters (383- and 447-byte lines, a record with an
 *              embedded newline, non-UTF-8 bytes) through ub_log_channel, mixed with other lines: a
 *              byte demux (keep a channel's lines, strip exactly the envelope) gives back the
 *              producer's bytes unchanged; the lines are whole;
 *   lost       a short or failed write (a file size limit) is counted per process and returns -1;
 *   errno      every entry point keeps the caller's errno, on success and on failure;
 *   identity   the owner's identity line "core: UB820 Helper ... pid <p> seg 0".
 * log_lines_test --mix PGS TEXT OUT: the device tools' fixture:
 * the producers' bytes of PGS and TEXT (one record per line, as their formatters wrote them) written
 * through ub_log_channel, interleaved with engage lines, and the mixed log copied to OUT. */
#define _GNU_SOURCE
#define UB_CASE_TEST "log_lines_test"
#include "platform/log/log.h"
#include "tests/ub_test_case.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include "tests/platform/log/log_demux.h"

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#c);failures++;}}while(0)

static size_t slurp(const char *path,char *b,size_t cap){int fd=open(path,O_RDONLY);ssize_t n=fd>=0?read(fd,b,cap-1):0;if(fd>=0)close(fd);n=n>0?n:0;b[n]=0;return (size_t)n;}
static void fresh(void){unlink(UB_LOG_FILE);unlink(UB_LOG_PREV);}
/* the demux of one channel: the tests' one reader (log_demux.h) */
#define demux ub_test_log_demux
#define envelope ub_test_log_envelope

static void envelope_lines(void){
 static char t[1<<16];char big[700];
 fresh();ub_log_level=UB_INFO;
 ub_log("mod",UB_INFO,"one %d",1);ub_log("mod",UB_DEBUG,"hidden");ub_log_level=UB_ALWAYS;ub_log("mod",UB_INFO,"hidden too");
 ub_log("mod",UB_ALWAYS,"always\n\n");ub_log(0,UB_ALWAYS,"core's");ub_log_line("chan","line %s","x");
 memset(big,'b',sizeof big-1);big[sizeof big-1]=0;ub_log_line("chan","%s",big);
 slurp(UB_LOG_FILE,t,sizeof t);
 {char *p=t;size_t e;
  e=envelope(p,strlen(p),"mod");CHECK(e&&!strncmp(p+e,"one 1\n",6));p=strchr(p,'\n')+1;
  e=envelope(p,strlen(p),"mod");CHECK(e&&!strncmp(p+e,"always\n",7));p=strchr(p,'\n')+1;
  e=envelope(p,strlen(p),"core");CHECK(e&&!strncmp(p+e,"core's\n",7));p=strchr(p,'\n')+1;
  e=envelope(p,strlen(p),"chan");CHECK(e&&!strncmp(p+e,"line x\n",7));p=strchr(p,'\n')+1;
  e=envelope(p,strlen(p),"chan");CHECK(e&&strchr(p,'\n')-p+1==UB_LOG_LINE_MAX-1);   /* cut, '\n' kept */
  CHECK(!strstr(t,"hidden"));}
 ub_log_level=UB_INFO;
}

/* the legacy formatters' records: "<ms> <body>\n", at most 383 (PGS) and 447 (TEXT) bytes */
static size_t record(char *out,size_t max_total,unsigned long long ms,const char *body,char fill){
 int n=snprintf(out,max_total,"%llu %s",ms,body);size_t len=(size_t)n;
 if(fill)while(len<max_total-1)out[len++]=fill;
 if(len>max_total-1)len=max_total-1;
 out[len++]='\n';return len;                       /* fill: exactly max_total bytes */
}
static void channels(void){
 static char log[1<<17],out[1<<16],want_pgs[1<<16],want_text[1<<16];size_t np=0,nt=0,n;char r[512];
 fresh();
 for(int i=0;i<40;i++){
  size_t len;
  len=record(r,383,1000+i,"commit set 1 pts 2 objects 1: due 3, ",i%3==0?'p':0);    /* up to 383 bytes */
  if(i%3==0)CHECK(len==383);
  memcpy(want_pgs+np,r,len);np+=len;CHECK(!ub_log_channel("pgs",r,len));
  ub_log("core",UB_ALWAYS,"between %d",i);
  len=record(r,447,2000+i,"show 900: 1 regions, due 5, shown +1 ms ",i%4==0?'t':0); /* up to 447 bytes */
  if(i%4==0)CHECK(len==447);
  if(i==5){r[10]=(char)0xff;r[11]=(char)0x80;r[12]=(char)0xc3;}                      /* not UTF-8 */
  memcpy(want_text+nt,r,len);nt+=len;CHECK(!ub_log_channel("text",r,len));
 }
 /* a record with an embedded newline: each physical line its own envelope, nothing re-split */
 {static const char two[]="3000 present: first part\nsecond part\n";
  memcpy(want_pgs+np,two,sizeof two-1);np+=sizeof two-1;CHECK(!ub_log_channel("pgs",two,sizeof two-1));}
 /* a record without its final newline gets one */
 {static const char open[]="3001 present: no newline";
  memcpy(want_pgs+np,open,sizeof open-1);np+=sizeof open-1;want_pgs[np++]='\n';CHECK(!ub_log_channel("pgs",open,sizeof open-1));}
 n=slurp(UB_LOG_FILE,log,sizeof log);
 CHECK(demux(log,n,"pgs",out)==np&&!memcmp(out,want_pgs,np));
 CHECK(demux(log,n,"text",out)==nt&&!memcmp(out,want_text,nt));
 /* every physical line of the log is whole: an envelope of one of the three channels */
 {size_t at=0,bad=0;
  while(at<n){const char *nl=memchr(log+at,'\n',n-at);size_t end=nl?(size_t)(nl-log)+1:n;
   if(!nl||end-at>UB_LOG_LINE_MAX||!(envelope(log+at,end-at,"pgs")||envelope(log+at,end-at,"text")||envelope(log+at,end-at,"core")))bad++;
   at=end;}
  CHECK(!bad);}
 CHECK(!ub_log_lost());
}

static void lost(void){
 struct rlimit old,lim;struct stat st;unsigned before=ub_log_lost();char body[400];
 fresh();ub_log_line("x","first");
 CHECK(!stat(UB_LOG_FILE,&st));
 signal(SIGXFSZ,SIG_IGN);
 CHECK(!getrlimit(RLIMIT_FSIZE,&old));lim=old;lim.rlim_cur=(rlim_t)st.st_size+100;CHECK(!setrlimit(RLIMIT_FSIZE,&lim));
 memset(body,'z',sizeof body-1);body[sizeof body-1]=0;
 CHECK(ub_log_line("x","%s",body)==-1);           /* short: 100 of ~410 bytes */
 CHECK(ub_log_lost()==before+1);
 CHECK(ub_log_line("x","%s",body)==-1);           /* nothing fits: failed */
 CHECK(ub_log_lost()==before+2);
 CHECK(ub_log_channel("pgs","1 a\n2 b\n",8)==-1); /* a record's lines too */
 CHECK(ub_log_lost()==before+4);                  /* two lines in one failed write: two lost */
 /* errno of the caller kept by the low-level entries too */
 errno=EDOM;CHECK(ub_log_append("1 c"+0,3,0,0)==-1&&errno==EDOM);
 CHECK(ub_log_lost()==before+5);                  /* a cut line without its newline is one */
 CHECK(!setrlimit(RLIMIT_FSIZE,&old));
 CHECK(!ub_log_line("x","fine again"));
 { char env[64];errno=EDOM;CHECK(ub_log_envelope(env,sizeof env,"x")>0&&errno==EDOM);
   errno=EDOM;CHECK(ub_log_envelope(env,4,"x")==-1&&errno==EDOM); }
}

static void errno_kept(void){
 fresh();
 errno=EAGAIN;ub_log_line("x","a");CHECK(errno==EAGAIN);
 errno=EINTR;ub_log_channel("x","1 b\n",4);CHECK(errno==EINTR);
 errno=ENOENT;ub_log("x",UB_ALWAYS,"c");CHECK(errno==ENOENT);
 /* on failure too: the log's path cannot be opened for writing (a directory there) */
 unlink(UB_LOG_FILE);CHECK(!mkdir(UB_LOG_FILE,0700));
 errno=EBADF;CHECK(ub_log_line("x","lost")==-1);CHECK(errno==EBADF);
 errno=ERANGE;CHECK(ub_log_channel("x","1 c\n",4)==-1);CHECK(errno==ERANGE);
 CHECK(!rmdir(UB_LOG_FILE));
}

static void identity(void){
 char t[4096],want[200];
 fresh();ub_log_open();
 snprintf(want,sizeof want,UB_LOG_IDENTITY "0.4-test build 0x12345678 fw 1.82 engage 0123456789abcdef pid %d",(int)getpid());
 ub_log_identity_set(want);
 slurp(UB_LOG_FILE,t,sizeof t);
 {char line[240];snprintf(line,sizeof line," core: %s seg 0\n",want);CHECK(strstr(t,line)!=0);}
 CHECK(envelope(t,strlen(t),"core"));
 CHECK(ub_log_segment()==0);
}

/* --mix: the producers' bytes through the real primitive, for the device tools' demux fixture */
static int mix(const char *pgs,const char *text,const char *out){
 static char a[1<<20],b[1<<20],log[1<<22];size_t na=slurp(pgs,a,sizeof a),nb=slurp(text,b,sizeof b),ia=0,ib=0,n;int k=0,fd;
 fresh();
 while(ia<na||ib<nb){
  if(ia<na){const char *nl=memchr(a+ia,'\n',na-ia);size_t e=nl?(size_t)(nl-a)+1:na;if(ub_log_channel("pgs",a+ia,e-ia))return 1;ia=e;}
  if(ib<nb&&(k%3==0||ia>=na)){const char *nl=memchr(b+ib,'\n',nb-ib);size_t e=nl?(size_t)(nl-b)+1:nb;if(ub_log_channel("text",b+ib,e-ib))return 1;ib=e;}
  if(++k%7==0)ub_log("core",UB_ALWAYS,"alive up %d s, store none gen 0, bdplay none, sessions 0",k);
 }
 n=slurp(UB_LOG_FILE,log,sizeof log);
 fd=open(out,O_WRONLY|O_CREAT|O_TRUNC,0644);if(fd<0||write(fd,log,n)!=(ssize_t)n)return 1;close(fd);
 printf("log_lines_test --mix: %zu bytes\n",n);
 return 0;
}

/* A FIFO at the log's path (m1): the line is lost at once, counted, never a writer blocked on it */
static void fifo(void){
 unsigned before=ub_log_lost();
 fresh();CHECK(!mkfifo(UB_LOG_FILE,0600));
 CHECK(ub_log_line("chan","into a fifo")==-1&&ub_log_lost()==before+1);
 fresh();
}
int main(int argc,char **argv){
 if(argc==5&&!strcmp(argv[1],"--mix"))return mix(argv[2],argv[3],argv[4]);
 UB_CASE(0,envelope_lines);
 UB_CASE(0,channels);
 UB_CASE(0,lost);
 UB_CASE(0,errno_kept);
 UB_CASE(0,identity);
 UB_CASE(0,fifo);
 if(ub_case_finish())failures++;
 printf("%s (%d failures)\n",failures?"log_lines_test FAILED":"log_lines_test passed",failures);
 return failures!=0;
}
