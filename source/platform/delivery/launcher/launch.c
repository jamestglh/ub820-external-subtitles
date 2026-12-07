/* apl_medm's native process launcher, intercepted after its null/state guards.
 * Only verified on-demand children use this branch. All preparation occurs
 * before fork; the child performs the same close range, exec and _exit as stock.
 * No global environment is changed in the multithreaded media manager.
 * A child whose program has a launch plan (launch.cfg bit) is started with the
 * pre-main loader first in LD_PRELOAD and UB820_PREMAIN=v1; the loader removes
 * both before main. Without a plan the child starts exactly stock. The
 * record's flags add variables for such a child, nothing else is read for
 * it: EV_DEBUG adds EV_DEBUG=1 (a diagnostic build's engage ctl mutation),
 * DVD_PAL adds ENABLE_PAL=Y for apl_meda_dvdv only (bd_launch.h). */
#define _GNU_SOURCE
#include "platform/delivery/bd_launch.h"
#include "platform/delivery/native_wait.h"
#include "platform/log/log.h"   /* UB_LOG_FILE only */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int (*ub_original_launch)(uintptr_t *);
const char *ub_debug_name;
extern char **environ;
#ifdef UB_NATIVE_MGR_LAUNCH
void (*ub_mgr_started_wait)(uint32_t),(*ub_mgr_started)(uint32_t);
#endif
/* No EV_wait_message entry hook covers apl_medm's seven PCA/FLC waits:
 * apl_medm is stopped exactly once, in the transaction that installs its
 * payloads, and an entry hook cannot cover a wait already in flight during
 * that stop. */

/* The launch.cfg bit of an exact child path, 0 for any other program. */
static uint32_t launch_target(const char *path){
 if(!path)return 0;
#ifdef UB_NATIVE_MGR_LAUNCH
 return !strcmp(path,"/usr/dtvrec/bin/apl_setting")?UB_PREMAIN_SETTING:0;
#else
 if(!strcmp(path,"/usr/dtvrec/bin/apl_bdv"))return UB_PREMAIN_BDV;
 if(!strcmp(path,"/usr/dtvrec/bin/apl_meda_bdplay"))return UB_PREMAIN_BDPLAY;
 return !strcmp(path,"/usr/dtvrec/bin/apl_meda_dvdv")?UB_PREMAIN_DVDV:0;
#endif
}

static void launch_log(const char *s){
 int fd=open(UB_LOG_FILE,O_WRONLY|O_APPEND|O_CLOEXEC);size_t n=strlen(s);
 if(fd>=0){ssize_t r;do{r=write(fd,s,n);}while(r<0&&errno==EINTR);close(fd);}
}
/* The child's environment: the loader first in LD_PRELOAD (so its EV shield
 * comes before any inherited preload), every unrelated preload kept
 * in order, our marker, and none of our older variables. The allocation holds
 * the pointers and the two new strings; the parent's strings are shared. */
static char **launch_environment(void){
 size_t count=0,i,n=0,oldlen,bytes,capacity,cleanlen=0;char **env,*old="",*preload,*clean;
 if(environ)while(environ[count]){if(!strncmp(environ[count],"LD_PRELOAD=",11))old=environ[count]+11;count++;}
 oldlen=strlen(old);
 if(count>(SIZE_MAX/sizeof(char *))-4||oldlen>(SIZE_MAX-2*sizeof(UB_BD_PRELOAD)-64)/2)return 0;
 bytes=(count+4)*sizeof(char *);
 capacity=2*oldlen+2*sizeof(UB_BD_PRELOAD)+64;
 if(bytes>SIZE_MAX-capacity)return 0;
 env=malloc(bytes+capacity);if(!env)return 0;
 preload=(char *)env+bytes;clean=preload+sizeof("LD_PRELOAD=" UB_BD_PRELOAD)+oldlen+2;
 /* Remove only our exact token if the environment already contains it, with
  * the loader's whitespace/colon token semantics. */
 for(i=0;i<oldlen;){
  size_t start,length;
  while(i<oldlen&&(old[i]==':'||old[i]==' '||old[i]=='\t'))i++;
  start=i;while(i<oldlen&&old[i]!=':'&&old[i]!=' '&&old[i]!='\t')i++;length=i-start;
  if(!length||(length==sizeof(UB_BD_PRELOAD)-1&&!memcmp(old+start,UB_BD_PRELOAD,length)))continue;
  if(cleanlen)clean[cleanlen++]=' ';
  memcpy(clean+cleanlen,old+start,length);cleanlen+=length;
 }
 clean[cleanlen]=0;
 memcpy(preload,"LD_PRELOAD=" UB_BD_PRELOAD,sizeof("LD_PRELOAD=" UB_BD_PRELOAD)-1);
 i=sizeof("LD_PRELOAD=" UB_BD_PRELOAD)-1;
 if(cleanlen){preload[i++]=' ';memmove(preload+i,clean,cleanlen);i+=cleanlen;}
 preload[i]=0;
 for(i=0;i<count;i++)if(strncmp(environ[i],"LD_PRELOAD=",11)&&strncmp(environ[i],"UB820_BD_POLICY=",16)&&strncmp(environ[i],"UB820_BD_PRELOAD_OLD=",21)&&
    strncmp(environ[i],UB_NATIVE_WAIT_ENV "=",sizeof(UB_NATIVE_WAIT_ENV))&&strncmp(environ[i],"UB820_PREMAIN=",14))env[n++]=environ[i];
 env[n++]=preload;env[n++]=(char *)"UB820_PREMAIN=v1";env[n]=0;
 return env;
}
/* The record's flags as variables for a child of kind (NAME=value, null
 * terminated): EV_DEBUG=1 for any child with a plan; ENABLE_PAL=Y only for
 * apl_meda_dvdv, and never from apl_mgr's launcher (apl_setting). */
static unsigned launch_extras(const struct ub_bd_launch_config *c,uint32_t kind,const char *out[3]){
 unsigned n=0;
 if(c->flags&UB_BD_LAUNCH_EV_DEBUG)out[n++]="EV_DEBUG=1";
#ifndef UB_NATIVE_MGR_LAUNCH
 if(kind==UB_PREMAIN_DVDV&&(c->flags&UB_BD_LAUNCH_DVD_PAL))out[n++]="ENABLE_PAL=Y";
#else
 (void)kind;
#endif
 out[n]=0;return n;
}
/* original with each variable of extras present once, with the extras'
 * value (an inherited one of the same name is left out). */
static char **extra_environment(char *const *original,const char *const *extras){
 size_t count=0,n=0,k=0;char **copy;
 if(original)while(original[count])count++;
 while(extras[k])k++;
 if(count>SIZE_MAX/sizeof(char *)-k-1)return 0;
 copy=malloc((count+k+1)*sizeof(char *));if(!copy)return 0;
 for(size_t i=0;i<count;i++){
  int same=0;
  for(size_t j=0;j<k&&!same;j++){size_t name=0;while(extras[j][name]!='=')name++;same=!strncmp(original[i],extras[j],name+1);}
  if(!same)copy[n++]=original[i];
 }
 for(size_t j=0;j<k;j++)copy[n++]=(char *)extras[j];
 copy[n]=0;return copy;
}
#ifdef UB_NATIVE_MGR_LAUNCH
/* The state word as apl_mgr 0x140b8 reads it (32 bits at desc+0x1c), every time
 * from memory: the parent's SIGCHLD handling changes it during the wait. */
static uintptr_t mgr_state(const uintptr_t *desc){return ((const volatile uintptr_t *)desc)[7];}
#endif
int ub_hook_launch(uintptr_t *desc){
 struct ub_bd_launch_config c;char **env=0,**extra_env=0;const char *extras[3]={0};pid_t pid;int saved;uint32_t kind;
#ifdef UB_NATIVE_MGR_LAUNCH
 uintptr_t state;int waited_errno;
 /* This hook is apl_mgr's launcher entry (0x140b8, 1.82 and 1.85, the
  * same control flow). Other programs and the debug branch (pgdbserver) go
  * to the original before anything is read, its own state wait included. */
 if(!desc)return -1;
 kind=launch_target((const char *)desc[3]);
 if(!kind||!desc[5]||!ub_debug_name||!strcmp((const char *)desc[5],ub_debug_name))return ub_original_launch(desc);
 /* the state read once, as stock does, for both checks below */
 state=mgr_state(desc);
 if(state==1||state==2)return 0;
 /* State 3 (the previous instance still ending, a fast reopen of Player
  * Settings): stock's own wait. Up to five plain sleep(1) (SIGCHLD ends one
  * early, as in stock); the fifth ends the attempt with -1 without reading
  * the state again; any other state after the wait starts the child (1 and
  * 2 are not checked again). Before, this branch went to the original and
  * the child started without the loader. */
 for(unsigned budget=5;state==3;state=mgr_state(desc)){
  sleep(1);
  if(!--budget){launch_log("native_events: Player Settings start retry over (state 3 for 5 s), as stock\n");return -1;}
 }
 /* The plan decides after the wait (it may have been published meanwhile).
  * Without it the start is stock's: the same fork and execv environment.
  * Our own probing leaves errno as the wait left it. */
 waited_errno=errno;
 if(!ub_bd_launch_read(&c)&&(c.programs&kind)){
  env=launch_environment();
  if(launch_extras(&c,kind,extras))extra_env=extra_environment(env?env:environ,extras);
  if(!env||(extras[0]&&!extra_env)){free(extra_env);free(env);env=extra_env=0;extras[0]=0;launch_log("native_events: environment allocation failed; Player Settings starts stock\n");}
 }
 errno=waited_errno;
#else
 /* The native prelude precedes this hook, so desc is non-NULL and state is
  * neither 1 nor 2. Keep guards here as well for isolated tests and clarity. */
 if(!desc||desc[7]==1||desc[7]==2)return desc?0:-1;
 kind=launch_target((const char *)desc[3]);
 if(!kind||!desc[2]||!ub_debug_name||!strcmp((const char *)desc[2],ub_debug_name))return ub_original_launch(desc);
 if(ub_bd_launch_read(&c)){
  launch_log("native_events: launch configuration unavailable; native launch retained\n");return ub_original_launch(desc);
 }
 if(!(c.programs&kind))return ub_original_launch(desc); /* no plan for it: stock */
 env=launch_environment();
 if(launch_extras(&c,kind,extras))extra_env=extra_environment(env?env:environ,extras);
 if(!env||(extras[0]&&!extra_env)){
  free(extra_env);free(env);launch_log("native_events: environment allocation failed; native launch retained\n");return ub_original_launch(desc);
 }
#endif
 pid=fork();saved=errno;desc[6]=(uintptr_t)pid;
 if(pid==0){
  int fd;for(fd=3;fd<50;fd++)close(fd);
  execve((const char *)desc[3],(char *const *)desc[4],extra_env?extra_env:env?env:environ);
#ifdef UB_NATIVE_MGR_LAUNCH
  exit(0); /* preserve apl_mgr's native exec-failure cleanup */
#else
  _exit(0);
#endif
 }
 /* The state right after the PID, as stock: nothing of ours between them
  * (the parent's SIGCHLD handling reads both). */
 if(pid>0){
#ifdef UB_NATIVE_MGR_LAUNCH
  /* Native parent-side lifecycle notifications, including the wait flag. */
  if(desc[0]&0x100u){desc[7]=2;ub_mgr_started_wait((uint32_t)desc[1]);}
  else{desc[7]=1;ub_mgr_started((uint32_t)desc[1]);}
#else
  desc[7]=1;
#endif
 }
 free(extra_env);free(env);
 if(pid<0)launch_log("native_events: launch fork failed\n");
 else for(unsigned i=0;extras[i];i++)
  launch_log(extras[i][0]=='E'&&extras[i][1]=='V'?"diag: EV_DEBUG=1 supplied to protected native child; native wait errors use the existing output route\n":
             "dvd_pal: ENABLE_PAL=Y supplied to apl_meda_dvdv, whose plan carries the PAL request translation\n");
 errno=saved;                       /* fork's errno, as stock leaves it */
 return pid<0?-1:0;
}
