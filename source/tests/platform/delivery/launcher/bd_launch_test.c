/* Real launcher environment/fork branch; no player executable is launched.
 * D1: launch.cfg v3 only (a v2 record, a wrong size,
 * unknown flags: stock); flags bit 0 puts EV_DEBUG=1 in the child, flag 0
 * keeps it out, whatever file sits where the old request marker lived.
 * DVD_PAL (bit 1): ENABLE_PAL=Y, exactly once, in apl_meda_dvdv only (DP1-DP6);
 * every other child keeps the parent's value; the parent's never changes. */
#define _GNU_SOURCE
#define UB_BD_RAM_DIR "/tmp/ub820-bd-launch-test"
#define execve bd_test_execve
#define fork bd_test_fork
#include "platform/delivery/launcher/launch.c"
#undef execve
#undef fork
#include <sys/stat.h>
#include <sys/wait.h>
extern pid_t fork(void);
static int failures,original_calls,fork_fail,expect_debug;
static const char *expect_pal;   /* the child's ENABLE_PAL; 0: the parent's, unchanged */
static const char *expect_name="apl_bdv";
#define CHECK(c) do{if(!(c)){printf("FAIL bd_launch_test:%d: %s\n",__LINE__,#c);failures++;}}while(0)
static int original(uintptr_t *d){(void)d;original_calls++;return 42;}
static const char *envvalue(char *const *e,const char *key){size_t n=strlen(key);for(;*e;e++)if(!strncmp(*e,key,n)&&(*e)[n]=='=')return *e+n+1;return 0;}
pid_t bd_test_fork(void){if(fork_fail){errno=EAGAIN;return -1;}return fork();}
int bd_test_execve(const char *p,char *const *argv,char *const *env){
 const char *preload=envvalue(env,"LD_PRELOAD"),*marker=envvalue(env,"UB820_PREMAIN");
 const char *name=strrchr(p,'/');if(!name||strcmp(name+1,expect_name)||strcmp(argv[0],expect_name))_exit(91);
 /* the loader comes first, with its marker; none of the old variables */
 if(!preload||strncmp(preload,UB_BD_PRELOAD,sizeof(UB_BD_PRELOAD)-1)||!marker||strcmp(marker,"v1"))_exit(93);
 if(envvalue(env,"UB820_BD_POLICY")||envvalue(env,UB_NATIVE_WAIT_ENV)||envvalue(env,"UB820_BD_PRELOAD_OLD"))_exit(95);
 const char *debug=envvalue(env,"EV_DEBUG");
 if(expect_debug&&(!debug||strcmp(debug,"1")))_exit(94);
 if(!expect_debug&&debug)_exit(96);
 {const char *want=expect_pal?expect_pal:getenv("ENABLE_PAL"),*pal=envvalue(env,"ENABLE_PAL");unsigned n=0;
  for(char *const *x=env;*x;x++)n+=!strncmp(*x,"ENABLE_PAL=",11);
  if(want?!pal||strcmp(pal,want)||n!=1:n!=0)_exit(97);}
 if(write(50,"EXEC_OK",7)!=7)_exit(92);
 errno=ENOENT;return -1;
}
static void raw_config(const void *c,size_t n,int extra){
 int fd=open(UB_BD_LAUNCH_CONFIG,O_WRONLY|O_CREAT|O_TRUNC,0600);
 CHECK(fd>=0);if(fd>=0){CHECK(write(fd,c,n)==(ssize_t)n);if(extra)CHECK(write(fd,"x",1)==1);close(fd);}
}
static void config_flags(int policy,uint32_t programs,uint32_t flags,int extra){
 struct ub_bd_launch_config c;ub_bd_launch_make(&c,policy,programs,flags);raw_config(&c,sizeof c,extra);
}
static void config(int policy,uint32_t programs,int extra){config_flags(policy,programs,0,extra);}
static void launch_ok(uintptr_t *desc){
 int p[2],status;char b[16]={0};desc[7]=0;
 CHECK(!pipe(p));CHECK(dup2(p[1],50)==50);close(p[1]);
 CHECK(ub_hook_launch(desc)==0&&desc[7]==1&&(pid_t)desc[6]>0);close(50);
 CHECK(waitpid((pid_t)desc[6],&status,0)==(pid_t)desc[6]&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
 CHECK(read(p[0],b,sizeof b)==7&&!strcmp(b,"EXEC_OK"));close(p[0]);
}
int main(void){
 char **e;char *argv[]={"apl_bdv","50002","0",0};uintptr_t desc[8]={0};int calls;
 mkdir(UB_BD_RAM_DIR,0700);unlink(UB_BD_LAUNCH_CONFIG);ub_original_launch=original;ub_debug_name="debug";
 desc[2]=(uintptr_t)"normal";desc[3]=(uintptr_t)"/usr/dtvrec/bin/apl_bdv";desc[4]=(uintptr_t)argv;
 /* environment: loader first, others kept in order, ours once */
 unsetenv("LD_PRELOAD");e=launch_environment();CHECK(e&&!strcmp(envvalue(e,"LD_PRELOAD"),UB_BD_PRELOAD)&&!strcmp(envvalue(e,"UB820_PREMAIN"),"v1"));free(e);CHECK(!getenv("LD_PRELOAD"));
 setenv("LD_PRELOAD","user-first.so:" UB_BD_PRELOAD " user-second.so",1);
 e=launch_environment();CHECK(e&&!strcmp(envvalue(e,"LD_PRELOAD"),UB_BD_PRELOAD " user-first.so user-second.so"));free(e);
 CHECK(!strcmp(getenv("LD_PRELOAD"),"user-first.so:" UB_BD_PRELOAD " user-second.so"));
 /* old private variables are dropped; large environments are preserved */
 setenv("UB820_BD_POLICY","stale",1);setenv("UB820_BD_PRELOAD_OLD","stale",1);setenv(UB_NATIVE_WAIT_ENV,"v2",1);setenv("UB820_PREMAIN","stale",1);
 for(int i=0;i<1200;i++){char key[32];snprintf(key,sizeof key,"BD_TEST_VAR_%d",i);setenv(key,"value",1);}
 e=launch_environment();CHECK(e&&!strcmp(envvalue(e,"BD_TEST_VAR_1199"),"value")&&!envvalue(e,"UB820_BD_POLICY")&&!envvalue(e,UB_NATIVE_WAIT_ENV)&&!strcmp(envvalue(e,"UB820_PREMAIN"),"v1"));
 {unsigned count=0;for(char **x=e;x&&*x;x++)if(!strncmp(*x,"UB820_PREMAIN=",14))count++;CHECK(count==1);}free(e);
 unsetenv("UB820_BD_POLICY");unsetenv("UB820_BD_PRELOAD_OLD");unsetenv(UB_NATIVE_WAIT_ENV);unsetenv("UB820_PREMAIN");unsetenv("LD_PRELOAD");
 CHECK(ub_hook_launch(0)==-1);
 desc[7]=1;CHECK(ub_hook_launch(desc)==0&&!original_calls);desc[7]=0;
 desc[3]=(uintptr_t)"/usr/dtvrec/bin/other";CHECK(ub_hook_launch(desc)==42);desc[3]=(uintptr_t)"/usr/dtvrec/bin/apl_bdv";
 desc[2]=(uintptr_t)"debug";CHECK(ub_hook_launch(desc)==42);desc[2]=(uintptr_t)"normal";
 unlink(UB_BD_LAUNCH_CONFIG);CHECK(ub_hook_launch(desc)==42);
 {int fd=open(UB_BD_LAUNCH_CONFIG,O_WRONLY|O_CREAT|O_TRUNC,0600);CHECK(fd>=0);if(fd>=0){CHECK(write(fd,"BRD2",4)==4);close(fd);}CHECK(ub_hook_launch(desc)==42);}
 unlink(UB_BD_LAUNCH_CONFIG);CHECK(!mkfifo(UB_BD_LAUNCH_CONFIG,0600));CHECK(ub_hook_launch(desc)==42);unlink(UB_BD_LAUNCH_CONFIG);
 config(7,15,1);CHECK(ub_hook_launch(desc)==42);config(3,15,0);CHECK(ub_hook_launch(desc)==42);
 {struct ub_bd_launch_config c;ub_bd_launch_make(&c,7,UB_PREMAIN_BDV,0);c.version=2;raw_config(&c,sizeof c,0);CHECK(ub_hook_launch(desc)==42);} /* version 2 */
 {/* the v2 record exactly as an older engage wrote it: magic BRD2, version 2, 16 bytes */
  uint32_t v2[4]={0x32445242u,2,7,UB_PREMAIN_BDV};calls=original_calls;raw_config(v2,sizeof v2,0);
  CHECK(ub_hook_launch(desc)==42&&original_calls==calls+1);
  v2[0]=UB_BD_LAUNCH_MAGIC;raw_config(v2,sizeof v2,0);CHECK(ub_hook_launch(desc)==42);   /* new magic, old size */
  {uint32_t v3w[5]={0x32445242u,3,7,UB_PREMAIN_BDV,0};raw_config(v3w,sizeof v3w,0);CHECK(ub_hook_launch(desc)==42);}}   /* old magic */
 config(7,16,0);CHECK(ub_hook_launch(desc)==42);                    /* unknown program bit */
 config_flags(7,UB_PREMAIN_BDV,4,0);CHECK(ub_hook_launch(desc)==42); /* unknown flag */
 config_flags(7,UB_PREMAIN_BDV,UB_BD_LAUNCH_EV_DEBUG,1);CHECK(ub_hook_launch(desc)==42); /* a byte too many */
 /* no plan for this program: exactly stock */
 calls=original_calls;config(7,UB_PREMAIN_BDPLAY|UB_PREMAIN_DVDV,0);CHECK(ub_hook_launch(desc)==42&&original_calls==calls+1);
 config(7,UB_PREMAIN_BDV,0);fork_fail=1;CHECK(ub_hook_launch(desc)==-1&&desc[6]==(uintptr_t)-1&&desc[7]==0);fork_fail=0;
 launch_ok(desc);
 /* native error logging from the record's flag, the parent's environment unchanged */
 {/* the older request marker (/tmp/ub820_native_ev_debug, "EV1\n") is no input */
  int fd=open("/tmp/ub820_native_ev_debug",O_WRONLY|O_CREAT|O_TRUNC,0600);
  CHECK(fd>=0);if(fd>=0){CHECK(write(fd,"EV1\n",4)==4);close(fd);}
  config(0,UB_PREMAIN_BDV,0);expect_debug=0;launch_ok(desc);unlink("/tmp/ub820_native_ev_debug");}
 setenv("EV_DEBUG","previous",1);expect_debug=1;
 {const char *x[]={"EV_DEBUG=1",0};e=extra_environment(environ,x);CHECK(e&&!strcmp(envvalue(e,"EV_DEBUG"),"1"));free(e);CHECK(!strcmp(getenv("EV_DEBUG"),"previous"));}
 config_flags(0,UB_PREMAIN_BDV,UB_BD_LAUNCH_EV_DEBUG,0);launch_ok(desc);CHECK(!strcmp(getenv("EV_DEBUG"),"previous")&&!getenv("LD_PRELOAD"));
 /* the flag on a program without a plan: stock, no EV_DEBUG added */
 calls=original_calls;config_flags(0,UB_PREMAIN_DVDV,UB_BD_LAUNCH_EV_DEBUG,0);desc[7]=0;CHECK(ub_hook_launch(desc)==42&&original_calls==calls+1);
 /* the flag off again: the inherited EV_DEBUG is the parent's, ours is not added */
 unsetenv("EV_DEBUG");expect_debug=0;config(0,UB_PREMAIN_BDV,0);launch_ok(desc);
 /* the same native parent starts both UFS clients with their own bits */
 const char *children[]={"apl_meda_bdplay","apl_meda_dvdv"};const uint32_t bits[]={UB_PREMAIN_BDPLAY,UB_PREMAIN_DVDV};
 for(unsigned i=0;i<2;i++){
  char path[100];snprintf(path,sizeof path,"/usr/dtvrec/bin/%s",children[i]);
  expect_name=children[i];argv[0]=(char *)expect_name;desc[3]=(uintptr_t)path;
  calls=original_calls;config(7,UB_PREMAIN_BDV,0);desc[7]=0;CHECK(ub_hook_launch(desc)==42&&original_calls==calls+1);
  config(7,bits[i],0);launch_ok(desc);
 }
 /* DVD_PAL: the parent is an NTSC-only unit's apl_medm (ENABLE_PAL=N) */
 setenv("ENABLE_PAL","N",1);
 {char dvdv[]="/usr/dtvrec/bin/apl_meda_dvdv",bdplay[]="/usr/dtvrec/bin/apl_meda_bdplay",bdv[]="/usr/dtvrec/bin/apl_bdv";
  expect_name="apl_meda_dvdv";argv[0]=(char *)expect_name;desc[3]=(uintptr_t)dvdv;
  expect_pal="Y";config_flags(0,UB_PREMAIN_DVDV,UB_BD_LAUNCH_DVD_PAL,0);launch_ok(desc);CHECK(!strcmp(getenv("ENABLE_PAL"),"N"));   /* DP1 */
  expect_debug=1;config_flags(0,UB_PREMAIN_DVDV,UB_BD_LAUNCH_DVD_PAL|UB_BD_LAUNCH_EV_DEBUG,0);launch_ok(desc);expect_debug=0;            /* DP2 both */
  expect_pal=0;config(0,UB_PREMAIN_DVDV,0);launch_ok(desc);                                                                             /* DP3 no flag */
  calls=original_calls;config_flags(0,UB_PREMAIN_BDV,UB_BD_LAUNCH_DVD_PAL,0);desc[7]=0;CHECK(ub_hook_launch(desc)==42&&original_calls==calls+1);   /* DP4 no plan */
  expect_name="apl_meda_bdplay";argv[0]=(char *)expect_name;desc[3]=(uintptr_t)bdplay;
  config_flags(0,UB_PREMAIN_BDPLAY|UB_PREMAIN_DVDV,UB_BD_LAUNCH_DVD_PAL,0);launch_ok(desc);                                            /* DP5 another child */
  expect_name="apl_bdv";argv[0]=(char *)expect_name;desc[3]=(uintptr_t)bdv;
  config_flags(0,UB_PREMAIN_BDV|UB_PREMAIN_DVDV,UB_BD_LAUNCH_DVD_PAL,0);launch_ok(desc);
  unsetenv("ENABLE_PAL");expect_name="apl_meda_dvdv";argv[0]=(char *)expect_name;desc[3]=(uintptr_t)dvdv;
  expect_pal="Y";config_flags(0,UB_PREMAIN_DVDV,UB_BD_LAUNCH_DVD_PAL,0);launch_ok(desc);CHECK(!getenv("ENABLE_PAL"));expect_pal=0;}   /* DP6 none inherited */
 printf("bd_launch_test %s\n",failures?"FAILED":"passed");return failures?1:0;
}
