/* Host test of the ssh module:
 * - its self-contained $6$ SHA-512-crypt matches the standard
 *   (glibc/musl/openssl), which is what the patched dropbear verifies;
 *   vectors generated with `openssl passwd -6 -salt <salt> <pw>`;
 * - the session guard ends a runaway chain of processes below a stand-in
 *   for the dropbear master (one that keeps starting itself, like the shell
 *   chain that took the player down), leaves none behind, and keeps the
 *   master; a normal session is left alone;
 * - programs are started with no blocked or ignored signals and no inherited
 *   file descriptors (clean_exec), whatever the helper itself inherited;
 * - a PID counts as dropbear only while it runs our dropbear binary, an ended
 *   dropbear is reaped and logged, and SSH_STOP ends it (the lifecycle and its
 *   store jobs: hostkey_job_test.c). */
#define _GNU_SOURCE
#include "platform/supervisor/ub.h"
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include "tests/platform/supervisor/engage_fakes.h"
#include "features/ssh/module.c"

struct ub_module *const ub_modules[]={&ub_module_ssh,0};
static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#c);failures++;}}while(0)

static int check(const char *pw,const char *salt,const char *want){
 char out[128];ub_sha512_crypt(pw,salt,out);
 int ok=!strcmp(out,want);
 printf("  %-18s %s\n    got  %s\n",pw,ok?"OK":"MISMATCH",out);
 if(!ok)printf("    want %s\n",want);
 return ok?0:1;
}

/* Below the master: "sh" processes, each starting the next after a pause,
 * up to limit deep (a bounded stand-in for the runaway). */
__attribute__((noreturn)) static void chain(int depth,int limit,unsigned pause_ms){
 prctl(PR_SET_NAME,"sh");
 if(depth<limit){ub_sleep_ms(pause_ms);if(!fork())chain(depth+1,limit,pause_ms);}
 for(;;)pause();
}
static pid_t master_with(int sessions,int limit,unsigned pause_ms){
 pid_t m=fork();
 if(!m){
  if(setpgid(0,0))_exit(1);
  prctl(PR_SET_NAME,".ub820_dropbear");
  signal(SIGCHLD,SIG_IGN); /* like dropbear, reap the sessions */
  for(int i=0;i<sessions;i++)if(!fork())chain(1,limit,pause_ms);
  for(;;)pause();
 }
 if(m>0&&setpgid(m,m)<0){
  kill(m,SIGKILL);while(waitpid(m,0,0)<0&&errno==EINTR){}
  return -1;
 }
 return m;
}
/* All synthetic sessions inherit the master's group. The test is their
 * subreaper, so cleanup also collects descendants orphaned during teardown. */
static void end_fixture_group(pid_t master){
 CHECK(master>0);
 if(master<=0)return;
 CHECK(!kill(-master,SIGKILL));
 while(waitpid(-master,0,0)>0||errno==EINTR){}
 CHECK(errno==ECHILD);
}
static unsigned below(pid_t master,int *deepest){
 static struct tree_proc t[GUARD_PROCS];const char *comm;
 return tree_below(t,tree_read(t,GUARD_PROCS),master,deepest,&comm);
}
/* The fixture waits for the condition a check needs, never for a time: the
 * bound (10 s) is only reached when the condition never comes, which fails
 * the check that follows. */
#define SETTLE_MS 10000
#define WAIT_UNTIL(cond) do{unsigned long long until_=ub_now_ms()+SETTLE_MS;while(!(cond)&&ub_now_ms()<until_)ub_sleep_ms(2);}while(0)
/* Processes of the fixture's group other than the master, after collecting
 * the terminated orphans (the test is their subreaper). A surviving session
 * keeps the group even when it has a new parent. */
static unsigned group_left(pid_t master){
 static struct tree_proc t[GUARD_PROCS];unsigned n,left=0;
 while(waitpid(-master,0,WNOHANG)>0){}
 n=tree_read(t,GUARD_PROCS);
 for(unsigned k=0;k<n;k++)if(t[k].pid!=master&&getpgid(t[k].pid)==master)left++;
 return left;
}
/* The child runs the stand-in dropbear binary (its exec is done). */
static int exec_done(pid_t c){WAIT_UNTIL(is_our_dropbear(c));return is_our_dropbear(c);}
/* The child was killed by sig and is not reaped yet (a zombie): waitid
 * WNOWAIT, polled within the common bound. */
static int killed_by(pid_t c,int sig){
 siginfo_t si;int r;
 memset(&si,0,sizeof si);
 WAIT_UNTIL((r=waitid(P_PID,(id_t)c,&si,WEXITED|WNOHANG|WNOWAIT))<0||si.si_pid==c);
 return r==0&&si.si_pid==c&&si.si_code==CLD_KILLED&&si.si_status==sig;
}
/* No child c left to reap (it was reaped, or never ours): right now. */
static int reaped(pid_t c){siginfo_t si;return waitid(P_PID,(id_t)c,&si,WEXITED|WNOHANG|WNOWAIT)<0&&errno==ECHILD;}
static void test_guard(void){
 int deepest,was_subreaper;pid_t m;unsigned i;
 if(prctl(PR_GET_CHILD_SUBREAPER,&was_subreaper)||prctl(PR_SET_CHILD_SUBREAPER,1)){
  CHECK(0);return;
 }
 ub_log_open();unlink(UB_LOG_URGENT);
 /* a normal session: left alone */
 m=master_with(2,3,1);CHECK(m>0);if(m<=0)goto done;
 WAIT_UNTIL(below(m,&deepest)==6);
 CHECK(below(m,&deepest)==6);CHECK(deepest==3);
 CHECK(!guard_check(m));CHECK(below(m,&deepest)==6);
 CHECK(!guard_check(m)); /* each process is traced once */
 end_fixture_group(m);
 /* a chain that keeps growing (every 2 ms) until it is ended */
 m=master_with(1,400,2);CHECK(m>0);if(m<=0)goto done;
 for(i=0;i<100&&!guard_check(m);i++)ub_sleep_ms(GUARD_POLL_MS);
 CHECK(i<100);
 /* the killed sessions disappear; one the guard missed keeps running (and
  * starting more), so the bounded wait ends without the condition */
 WAIT_UNTIL(below(m,&deepest)==0&&group_left(m)==0);
 CHECK(below(m,&deepest)==0);           /* nothing left below the master */
 CHECK(!kill(m,0));                     /* the master still runs */
 CHECK(group_left(m)==0);               /* nothing of the fixture's group escaped */
 CHECK(!access(UB_LOG_URGENT,F_OK));
 end_fixture_group(m);
 {static char log[65536];int fd=open(UB_LOG_FILE,O_RDONLY);if(fd>=0){if(read(fd,log,sizeof log-1)<0){}close(fd);}
  CHECK(strstr(log,"an ssh session ran away (a chain "));CHECK(strstr(log,"of 'sh'"));
  CHECK(strstr(log,"exe '"));
  {unsigned traced=0;for(const char *q=log;(q=strstr(q,"session trace: PID"));q++)traced++;CHECK(traced>=6&&traced<=6+GUARD_TRACE_LINES);}
  CHECK(strstr(log,"parent PID"));CHECK(strstr(log,", depth 3, exe '"));CHECK(strstr(log,"state T"));CHECK(strstr(log,"SigBlk:"));CHECK(strstr(log,"sent SIGKILL to "));}
done:
 CHECK(!prctl(PR_SET_CHILD_SUBREAPER,was_subreaper));
}

static char log_buf[1<<16];
static const char *log_now(void){int fd=open(UB_LOG_FILE,O_RDONLY);ssize_t n=fd>=0?read(fd,log_buf,sizeof log_buf-1):0;if(fd>=0)close(fd);log_buf[n>0?n:0]=0;return log_buf;}

static void test_clean_exec(void){
 static const char out[]=UB_LOG_FILE ".clean";char text[2048];pid_t c;int status;sigset_t usr1;
 unlink(out);
 c=fork();
 if(!c){
  /* what a loader might leave behind */
  sigemptyset(&usr1);sigaddset(&usr1,SIGUSR1);sigaddset(&usr1,SIGCHLD);sigprocmask(SIG_BLOCK,&usr1,0);
  signal(SIGINT,SIG_IGN);signal(SIGCHLD,SIG_IGN);
  umask(000);
  /* Stress cleanup beyond the old 256-descriptor collection limit. */
  for(int i=0;i<600;i++)if(open("/dev/null",O_RDONLY)<0)_exit(100);
  dup2(open("/dev/null",O_RDONLY),9);
  char *argv[]={"/bin/sh","-c","grep -E 'SigBlk|SigIgn' /proc/self/status > " UB_LOG_FILE ".clean; ls /proc/$$/fd >> " UB_LOG_FILE ".clean; umask >> " UB_LOG_FILE ".clean",0};
  clean_exec(argv,0);
 }
 waitpid(c,&status,0);CHECK(WIFEXITED(status));
 {int fd=open(out,O_RDONLY);ssize_t n=fd>=0?read(fd,text,sizeof text-1):0;if(fd>=0)close(fd);text[n>0?n:0]=0;}
 CHECK(strstr(text,"SigBlk:\t0000000000000000"));CHECK(strstr(text,"SigIgn:\t0000000000000000"));
 CHECK(strstr(text,"\n0\n1\n")); /* 10 is the shell saving stdout for >> */CHECK(!strstr(text,"\n9\n"));
 CHECK(strstr(text,"\n0022\n"));
 for(char *line=text;line&&*line;){
  char *end;long fd=strtol(line,&end,10);
  if(end!=line&&(*end=='\n'||!*end)&&strcmp(line,"0022\n"))CHECK(fd<20);
  line=strchr(line,'\n');if(line)line++;
 }
}
static void test_dropbear_pid(void){
 pid_t c;
 /* a stand-in at the dropbear path: only that binary counts */
 {int in=open("/bin/sleep",O_RDONLY),o=open(DROPBEAR_BIN,O_WRONLY|O_CREAT|O_TRUNC,0700);char b[65536];ssize_t n;
  while(in>=0&&o>=0&&(n=read(in,b,sizeof b))>0)if(write(o,b,(size_t)n)!=n)break;
  if(in>=0)close(in);
  if(o>=0)close(o);}
 CHECK(!is_our_dropbear(getpid()));
 c=fork();
 if(!c){char *argv[]={DROPBEAR_BIN,"30",0};clean_exec(argv,1);}
 CHECK(exec_done(c));
 dropbear_pid=getpid();CHECK(dropbear_poll()==DB_LOST);CHECK(!dropbear_pid);   /* alive, but not our child */
 dropbear_pid=c;CHECK(is_our_dropbear(c));CHECK(dropbear_poll()==DB_PENDING);
 CHECK(!kill(c,SIGKILL));CHECK(killed_by(c,SIGKILL));
 CHECK(dropbear_poll()==DB_ENDED);CHECK(!dropbear_pid);CHECK(reaped(c));   /* reaped */
 CHECK(strstr(log_now(),"ended by signal 9"));
 c=fork();
 if(!c){char *argv[]={DROPBEAR_BIN,"30",0};clean_exec(argv,1);}
 CHECK(exec_done(c));dropbear_pid=c;state=S_RUNNING;
 /* the sessions' sweep runs in a child, not in this pass: the pass returns with the
  * sweep under way (STOPPING, phase -1), the server is ended after it */
 {unsigned long long t0=ub_now_ms();
  action(&ub_module_ssh,UB_SYS_A_SSH_STOP,1,0);pass(&ub_module_ssh);
  CHECK(state==S_STOPPING&&stop_phase==-1&&sweeper_pid>0&&dropbear_pid==c&&!kill(c,0));(void)t0;
  WAIT_UNTIL(tree_held(c)||state!=S_STOPPING);CHECK(tree_held(c)||state!=S_STOPPING);}   /* no new session meanwhile */
 for(int i=0;i<300&&state!=S_STOPPED;i++){ub_sleep_ms(10);pass(&ub_module_ssh);}
 CHECK(!sweeper_pid);
 /* ended and reaped by the stop, before anything else could reap it */
 CHECK(state==S_STOPPED);CHECK(!dropbear_pid);CHECK(reaped(c));CHECK(kill(c,0));
 CHECK(!strcmp(last_note,"stopped"));CHECK(fx.act[UB_SYS_A_SSH_STOP].outcome==UB_SYS_OC_OK);
 CHECK(strstr(log_now(),"ended by signal 15"));        /* SIGTERM was enough: no SIGKILL */
 unlink(DROPBEAR_BIN);
}
static void test_lost_child_ownership(void){
 struct sigaction ignored,old;unsigned long long started;char *argv[]={"/bin/true",0};
 memset(&ignored,0,sizeof ignored);ignored.sa_handler=SIG_IGN;sigemptyset(&ignored.sa_mask);
 CHECK(!sigaction(SIGCHLD,&ignored,&old));started=ub_now_ms();
 {pid_t p=spawn(argv,0);int st=0;CHECK(p>0);
  while(p>0&&!child_gone(&p,&st)&&ub_now_ms()-started<5000)ub_sleep_ms(5);
  CHECK(!p&&st==-1);}   /* auto-reaped (ECHILD): gone, not ours to signal, no wait */
 CHECK(!sigaction(SIGCHLD,&old,0));
 /* A stale non-child PID is never a guard the helper owns or may signal. */
 guard_pid=getpid();guard_stop();CHECK(!guard_pid);CHECK(!kill(getpid(),0));
}

/* the guard ended as later passes end it (bounded, 5 s) */
static void guard_stop_reaped(void){for(int i=0;i<500&&guard_pid;i++){guard_stop();if(guard_pid)ub_sleep_ms(10);}CHECK(!guard_pid&&!guard_ending);}
static void fake_dropbear_binary(void){
 int in=open("/bin/sleep",O_RDONLY),o=open(DROPBEAR_BIN,O_WRONLY|O_CREAT|O_TRUNC,0700);char b[65536];ssize_t n;
 while(in>=0&&o>=0&&(n=read(in,b,sizeof b))>0)if(write(o,b,(size_t)n)!=n)break;
 if(in>=0)close(in);
 if(o>=0)close(o);
}
static pid_t fake_dropbear(void){
 pid_t c=fork();
 if(!c){char *argv[]={DROPBEAR_BIN,"30",0};clean_exec(argv,1);}
 CHECK(exec_done(c));return c;
}
/* The guard is forked without exec: it must not keep the helper's
 * single-instance lock (or any other descriptor above stderr). */
/* 1 when pid holds a descriptor for path (by target: freed numbers get reused). */
static int holds(pid_t pid,const char *path){
 char dir[48],link[320],target[512],canonical[1024];struct dirent *e;int found=0;ssize_t n;
 if(!realpath(path,canonical))return -1;
 snprintf(dir,sizeof dir,"/proc/%d/fd",(int)pid);
 __typeof__(opendir(dir)) d=opendir(dir); /* DIR is the module's directory macro here */
 if(!d)return -1;
 while((e=readdir(d))){
  if(e->d_name[0]=='.')continue;
  snprintf(link,sizeof link,"%s/%s",dir,e->d_name);
  if((n=readlink(link,target,sizeof target-1))>0){target[n]=0;if(!strcmp(target,canonical))found=1;}
 }
 closedir(d);return found;
}
static void test_guard_descriptors(void){
 char path[64],target[256];int lock=open(UB_LOG_FILE ".lock",O_RDWR|O_CREAT,0600);pid_t c;
 CHECK(lock>2);CHECK(holds(getpid(),UB_LOG_FILE ".lock")==1);fake_dropbear_binary();c=fake_dropbear();
 guard_pid=0;guard_start(c);CHECK(guard_pid>0);
 WAIT_UNTIL(holds(guard_pid,UB_LOG_FILE ".lock")!=1);   /* the forked guard closes it first thing */
 CHECK(holds(guard_pid,UB_LOG_FILE ".lock")==0);
 snprintf(path,sizeof path,"/proc/%d/fd/2",(int)guard_pid);CHECK(readlink(path,target,sizeof target)>0); /* the log stays */
 /* the stop never waits: SIGKILL sent, the guard still tracked; a later pass reaps it */
 guard_stop();CHECK(guard_pid>0&&guard_ending);
 guard_stop_reaped();
 kill(c,SIGKILL);waitpid(c,0,0);close(lock);unlink(UB_LOG_FILE ".lock");
 /* A dead server that is not reaped yet (a zombie) is not a server to guard. */
 c=fake_dropbear();CHECK(!kill(c,SIGKILL));CHECK(killed_by(c,SIGKILL));
 {pid_t r=0;int st=-1;guard_start(c);CHECK(guard_pid>0);
  WAIT_UNTIL((r=waitpid(guard_pid,&st,WNOHANG))!=0);
  CHECK(r==guard_pid);CHECK(r==guard_pid&&WIFEXITED(st)&&WEXITSTATUS(st)==0);   /* it watched and left, not 126 */
  if(r!=guard_pid)guard_stop_reaped();
  guard_pid=0;}
 waitpid(c,0,0);unlink(DROPBEAR_BIN);
}
/* A server that ends on its own is reaped and the facts follow on the next
 * step, without a request. */
static void test_dead_server_status(void){
 pid_t c;
 fake_dropbear_binary();c=fake_dropbear();dropbear_pid=c;guard=0;state=S_RUNNING;facts();CHECK(fx.ssh_running==1);
 CHECK(!kill(c,SIGKILL));CHECK(killed_by(c,SIGKILL));step(0,0);
 CHECK(!dropbear_pid);CHECK(state==S_STOPPED);CHECK(!fx.ssh_running&&fx.ssh_code==-1);
 CHECK(strstr(last_note,"dropbear ended"));
 unlink(DROPBEAR_BIN);
}
int main(void){
 int f=0;
 f+=check("testpass123","ub820salt",
   "$6$ub820salt$WE84zVU4TfFhcDFp.9u4knweIvM.viScKK.uysS27L.Xu8IP7VULSi8KXfmWOkgpk9s2W3Yjdx9kDVZszbd3h.");
 f+=check("x","saltsaltsaltsa16",
   "$6$saltsaltsaltsa16$092U8cCE0tpzYFFaDTSj4X4b4t2PKvl1CaQ86hcMg1eCmBTtzmDQxzIkRYdHU9SXhhS95w.Bfl.PBlsS3xJcK1");
 failures+=f;
 test_guard();
 test_clean_exec();
 test_dropbear_pid();
 test_lost_child_ownership();
 test_guard_descriptors();
 test_dead_server_status();
 printf("%s (%d failures)\n",failures?"ssh_test FAILED":"ssh_test passed",failures);
 return failures!=0;
}
