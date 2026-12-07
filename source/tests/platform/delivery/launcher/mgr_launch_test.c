#define _GNU_SOURCE
#define UB_BD_RAM_DIR "/tmp/ub820-mgr-launch-test"
#define UB_NATIVE_MGR_LAUNCH
#define execve mgr_test_execve
#define fork mgr_test_fork
#define sleep mgr_test_sleep
#include "platform/delivery/launcher/launch.c"
#undef execve
#undef fork
#undef sleep
#include <assert.h>
#include <sys/stat.h>
#include <sys/wait.h>
extern pid_t fork(void);
static unsigned delegated,started,waited;static uint32_t notified;
static int fork_error;
/* State 3 in time: the parent's SIGCHLD handling sets the state to after
 * seconds of sleep (at_second 0 = never); sleeping logs the calls. */
static uintptr_t *state_of;static unsigned slept,at_second;static uintptr_t becomes;
static int publish_at;static struct ub_bd_launch_config published;
static void write_config(const struct ub_bd_launch_config *c){int fd=open(UB_BD_LAUNCH_CONFIG,O_WRONLY|O_CREAT|O_TRUNC,0600);assert(fd>=0&&write(fd,c,sizeof *c)==sizeof *c);close(fd);}
unsigned mgr_test_sleep(unsigned s){assert(s==1);slept++;if(at_second&&slept==at_second)state_of[7]=becomes;if(publish_at&&slept==(unsigned)publish_at)write_config(&published);errno=EINTR;return 0;}
static int original(uintptr_t *d){(void)d;delegated++;return 42;}
static void did_start(uint32_t id){started++;notified=id;}
static void did_wait(uint32_t id){waited++;notified=id;}
pid_t mgr_test_fork(void){if(fork_error){errno=EAGAIN;return -1;}return fork();}
int mgr_test_execve(const char *p,char *const *argv,char *const *env){
 int preload=0,marker=0,old=0,debug=0;
 if(strcmp(p,"/usr/dtvrec/bin/apl_setting")||strcmp(argv[0],"apl_setting"))_exit(91);
 for(;*env;env++){
  if(!strncmp(*env,"LD_PRELOAD=" UB_BD_PRELOAD,11+sizeof(UB_BD_PRELOAD)-1))preload++;
  if(!strcmp(*env,"UB820_PREMAIN=v1"))marker++;
  if(!strncmp(*env,"EV_DEBUG=",9))debug+=!strcmp(*env,"EV_DEBUG=1")?1:100;
  if(!strncmp(*env,"ENABLE_PAL=",11)&&strcmp(*env,"ENABLE_PAL=N"))_exit(93);   /* never ours: apl_setting keeps the parent's */
  if(!strncmp(*env,"UB820_BD_POLICY=",16)||!strncmp(*env,UB_NATIVE_WAIT_ENV "=",sizeof(UB_NATIVE_WAIT_ENV)))old++;
 }
 /* "OK": the pre-main environment; "DB": the same with EV_DEBUG=1 (launch.cfg v3 flag);
  * "ST": exactly stock (no loader, no marker, no EV_DEBUG of ours) */
 if(old||(preload!=marker)||preload>1||debug>1||(debug&&!preload)||write(50,debug?"DB":preload?"OK":"ST",2)!=2)_exit(92);
 errno=ENOENT;return -1;
}
int main(void){
 uintptr_t d[8]={0};char *argv[]={"apl_setting",0};struct ub_bd_launch_config c;
 int fd,p[2],status;char token[2];
 ub_bd_launch_make(&c,7,UB_PREMAIN_SETTING,0);
 mkdir(UB_BD_RAM_DIR,0700);unlink(UB_BD_LAUNCH_CONFIG);unsetenv("LD_PRELOAD");unsetenv("EV_DEBUG");
 ub_original_launch=original;ub_debug_name="debug";ub_mgr_started=did_start;ub_mgr_started_wait=did_wait;
 d[1]=0xc353;d[3]=(uintptr_t)"/usr/dtvrec/bin/apl_setting";d[4]=(uintptr_t)argv;d[5]=(uintptr_t)"normal";
 assert(ub_hook_launch(0)==-1);
 /* no launch configuration: the stock start (same fork/exec, no loader) */
 assert(!pipe(p));assert(dup2(p[1],50)==50);close(p[1]);
 assert(!ub_hook_launch(d)&&d[7]==1&&started==1);close(50);
 assert(waitpid((pid_t)d[6],&status,0)==(pid_t)d[6]&&WIFEXITED(status)&&!WEXITSTATUS(status));
 assert(read(p[0],token,2)==2&&!memcmp(token,"ST",2));close(p[0]);started=0;d[7]=0;
 fd=open(UB_BD_LAUNCH_CONFIG,O_WRONLY|O_CREAT|O_TRUNC,0600);assert(fd>=0&&write(fd,&c,sizeof c)==sizeof c);close(fd);
 d[7]=1;assert(!ub_hook_launch(d));d[7]=2;assert(!ub_hook_launch(d));d[7]=0;
 d[5]=(uintptr_t)"debug";assert(ub_hook_launch(d)==42);d[5]=(uintptr_t)"normal";
 d[3]=(uintptr_t)"/usr/dtvrec/bin/apl_dispsrv";assert(ub_hook_launch(d)==42);d[3]=(uintptr_t)"/usr/dtvrec/bin/apl_setting";
 fork_error=1;errno=0;assert(ub_hook_launch(d)==-1&&d[6]==(uintptr_t)-1&&!d[7]&&!started&&!waited&&errno==EAGAIN);fork_error=0; /* fork's errno survives our log */
 for(unsigned i=0;i<2;i++){
  d[0]=i?0x100:2;d[7]=0;assert(!pipe(p));assert(dup2(p[1],50)==50);close(p[1]);
  assert(!ub_hook_launch(d)&&d[7]==(i?2u:1u));close(50);
  assert(waitpid((pid_t)d[6],&status,0)==(pid_t)d[6]&&WIFEXITED(status)&&!WEXITSTATUS(status));
  assert(read(p[0],token,2)==2&&!memcmp(token,"OK",2));close(p[0]);
  assert(notified==0xc353&&started==1&&waited==i);
  assert(!getenv("LD_PRELOAD"));
 }
 assert(delegated==2);
 /* State 3 (0x140b8): the wait of stock, then the pre-main start. */
 {static const struct { unsigned at; uintptr_t to; int rc; unsigned slept; const char *child; } seq[]={
   {2,0,0,2,"OK"},    /* 3 -> 0 after 2 s: started with the loader */
   {1,1,0,1,"OK"},    /* 3 -> 1 after 1 s: started all the same (1 is not checked again) */
   {5,0,-1,5,0},      /* 3 -> 0 only at the fifth second: retry over, no fork */
   {4,0,0,4,"OK"},    /* the fourth: still started */
   {0,0,-1,5,0},      /* 3 for ever: -1 after five sleeps, no fork */
  };
  state_of=d;d[0]=2;
  for(unsigned k=0;k<sizeof seq/sizeof *seq;k++){
   unsigned before=started;
   slept=0;at_second=seq[k].at;becomes=seq[k].to;d[7]=3;d[6]=0;
   if(seq[k].child){assert(!pipe(p));assert(dup2(p[1],50)==50);close(p[1]);}
   assert(ub_hook_launch(d)==seq[k].rc&&slept==seq[k].slept);
   if(seq[k].child){
    close(50);assert(d[7]==1&&started==before+1);
    assert(waitpid((pid_t)d[6],&status,0)==(pid_t)d[6]&&WIFEXITED(status)&&!WEXITSTATUS(status));
    assert(read(p[0],token,2)==2&&!memcmp(token,seq[k].child,2));close(p[0]);
   }else assert(!d[6]&&started==before);  /* no fork, no notification */
  }
  assert(delegated==2);at_second=0;}
 /* Without a plan bit after the wait: the stock start, by this hook (the
  * original would read a state of 1 as "running" and start nothing). */
 {struct ub_bd_launch_config none=c;unsigned before=started;none.programs=0;
  fd=open(UB_BD_LAUNCH_CONFIG,O_WRONLY|O_CREAT|O_TRUNC,0600);assert(fd>=0&&write(fd,&none,sizeof none)==sizeof none);close(fd);
  slept=0;at_second=1;becomes=1;d[7]=3;assert(!pipe(p));assert(dup2(p[1],50)==50);close(p[1]);
  assert(!ub_hook_launch(d)&&slept==1&&d[7]==1&&started==before+1);close(50);
  assert(waitpid((pid_t)d[6],&status,0)==(pid_t)d[6]&&WIFEXITED(status)&&!WEXITSTATUS(status));
  assert(read(p[0],token,2)==2&&!memcmp(token,"ST",2));close(p[0]);
  unlink(UB_BD_LAUNCH_CONFIG);d[7]=0;slept=0;assert(!pipe(p));assert(dup2(p[1],50)==50);close(p[1]);
  assert(!ub_hook_launch(d)&&started==before+2);close(50);
  assert(waitpid((pid_t)d[6],&status,0)==(pid_t)d[6]&&WIFEXITED(status)&&!WEXITSTATUS(status));
  assert(read(p[0],token,2)==2&&!memcmp(token,"ST",2));close(p[0]);
  assert(delegated==2&&!slept);}
 /* launch.cfg read after the wait: a plan published during it counts */
 {unsigned before=started;published=c;publish_at=2;
  slept=0;at_second=3;becomes=0;d[7]=3;d[0]=2;assert(!pipe(p));assert(dup2(p[1],50)==50);close(p[1]);
  assert(!ub_hook_launch(d)&&slept==3&&d[7]==1&&started==before+1);close(50);
  assert(waitpid((pid_t)d[6],&status,0)==(pid_t)d[6]&&WIFEXITED(status)&&!WEXITSTATUS(status));
  assert(read(p[0],token,2)==2&&!memcmp(token,"OK",2));close(p[0]);
  publish_at=0;at_second=0;unlink(UB_BD_LAUNCH_CONFIG);}
 /* D1: the v3 flag gives the Settings child EV_DEBUG=1; a v2 record (an older
  * engage: magic BRD2, version 2, 16 bytes) or an unknown flag is no configuration: the stock start */
 {static const struct { uint32_t flags; int v2; const char *child; } run[]={
   {UB_BD_LAUNCH_EV_DEBUG,0,"DB"},{0,0,"OK"},{UB_BD_LAUNCH_EV_DEBUG,1,"ST"},{4,0,"ST"},
   {UB_BD_LAUNCH_DVD_PAL,0,"OK"},{UB_BD_LAUNCH_DVD_PAL|UB_BD_LAUNCH_EV_DEBUG,0,"DB"}};   /* DVD_PAL is apl_meda_dvdv's only */
  setenv("ENABLE_PAL","N",1);
  for(unsigned k=0;k<sizeof run/sizeof *run;k++){
   struct ub_bd_launch_config v=c;uint32_t v2[4]={0x32445242u,2,7,UB_PREMAIN_SETTING};unsigned before=started;
   v.flags=run[k].flags;
   fd=open(UB_BD_LAUNCH_CONFIG,O_WRONLY|O_CREAT|O_TRUNC,0600);
   assert(fd>=0&&(run[k].v2?write(fd,v2,sizeof v2)==sizeof v2:write(fd,&v,sizeof v)==sizeof v));close(fd);
   d[0]=2;d[7]=0;slept=0;assert(!pipe(p));assert(dup2(p[1],50)==50);close(p[1]);
   assert(!ub_hook_launch(d)&&d[7]==1&&started==before+1);close(50);
   assert(waitpid((pid_t)d[6],&status,0)==(pid_t)d[6]&&WIFEXITED(status)&&!WEXITSTATUS(status));
   assert(read(p[0],token,2)==2&&!memcmp(token,run[k].child,2));close(p[0]);
   assert(!getenv("EV_DEBUG")&&!strcmp(getenv("ENABLE_PAL"),"N"));
  }
  unlink(UB_BD_LAUNCH_CONFIG);unsetenv("ENABLE_PAL");}
 puts("mgr_launch_test passed: Settings only, debug fallback, stock's state-3 wait (3->0, 3->1, fifth second, for ever), plan read after the wait, stock start without a plan, fork/exec environment and both native parent notifications, launch.cfg v3 only with its EV_DEBUG flag, DVD_PAL never for apl_setting");return 0;
}
