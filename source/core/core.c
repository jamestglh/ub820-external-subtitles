#define _GNU_SOURCE
#include "ub.h"
#include "poke.h"
#include "storage.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/syscall.h>
#include <unistd.h>

#define UB_LOCK "/tmp/ub820_submenu.supervisor.lock"
#define UB_NAMES 16
#define UB_HASHES 8

struct linux_dirent64 {unsigned long long d_ino;long long d_off;unsigned short d_reclen;unsigned char d_type;char d_name[];};

/* One /proc scan per second for every process name a part asks for. */
static struct { const char *name; int pid; } names[UB_NAMES];
static unsigned name_count;
static void want(const char *name){
 for(unsigned i=0;i<name_count;i++)if(!strcmp(names[i].name,name))return;
 if(name_count<UB_NAMES)names[name_count++].name=name;
}
/* /proc/<pid>/stat after the command name: field 3 state, 20 threads, 22
 * start time. 0 when unreadable. */
static int proc_stat(int pid,char *state,unsigned long *threads,unsigned long long *start){
 char p[64],buf[2048],*q,*save;int fd;ssize_t n;unsigned field=3;
 snprintf(p,sizeof p,"/proc/%d/stat",pid);fd=open(p,O_RDONLY|O_CLOEXEC);if(fd<0)return 0;
 n=read(fd,buf,sizeof buf-1);close(fd);if(n<=0)return 0;buf[n]=0;
 q=strrchr(buf,')');if(!q)return 0;
 for(q=strtok_r(q+1," ",&save);q;q=strtok_r(0," ",&save),field++){
  if(field==3&&state)*state=q[0];
  if(field==20&&threads)*threads=strtoul(q,0,10);
  if(field==22){if(start)*start=strtoull(q,0,10);return 1;}
 }
 return 0;
}
/* Ended but not yet reaped by its parent (apl_medm reaps the players on its
 * own schedule): a zombie keeps its comm, start time and kill(0) success.
 * A leader whose main thread alone has exited is also shown as Z, but still
 * counts its live threads; only a lone zombie is a finished process. */
static int finished(int pid){
 char state=0;unsigned long threads=0;
 if(!proc_stat(pid,&state,&threads,0))return 0;
 return state=='X'||(state=='Z'&&threads<=1);
}
static void scan(void){
 char buf[4096] __attribute__((aligned(8))),p[64],comm[64];int n,fd;unsigned i;
 for(i=0;i<name_count;i++)names[i].pid=0;
 fd=open("/proc",O_RDONLY|O_DIRECTORY|O_CLOEXEC);if(fd<0)return;
 for(;;){
  n=(int)syscall(SYS_getdents64,fd,buf,sizeof buf);
  if(n<0&&errno==EINTR)continue;
  if(n<=0)break;
  int off=0;
  while(off<n){
   struct linux_dirent64 *e=(void *)(buf+off);int pid,cfd;ssize_t k;
   if(e->d_reclen<20||off+e->d_reclen>n)break;
   off+=e->d_reclen;pid=atoi(e->d_name);if(pid<=0)continue;
   snprintf(p,sizeof p,"/proc/%d/comm",pid);cfd=open(p,O_RDONLY);if(cfd<0)continue;
   k=read(cfd,comm,sizeof comm-1);close(cfd);if(k<=0)continue;
   comm[k]=0;comm[strcspn(comm,"\r\n")]=0;
   /* A finished instance must not shadow its live successor. */
   for(i=0;i<name_count;i++)if(!names[i].pid&&!strcmp(comm,names[i].name)&&!finished(pid))names[i].pid=pid;
  }
 }
 close(fd);
}
static int pid_of(const char *name){for(unsigned i=0;i<name_count;i++)if(!strcmp(names[i].name,name))return names[i].pid;return 0;}
static unsigned long long birth(int pid){unsigned long long start=0;return proc_stat(pid,0,0,&start)?start:0;}
/* Executable hash per process instance, shared by all parts. */
static struct { int pid; unsigned long long born; char sha[65]; } hashes[UB_HASHES];
static const char *exe_hash(int pid,unsigned long long born){
 static unsigned next;char path[64];unsigned i;
 for(i=0;i<UB_HASHES;i++)if(hashes[i].pid==pid&&hashes[i].born==born)return hashes[i].sha;
 i=next++%UB_HASHES;snprintf(path,sizeof path,"/proc/%d/exe",pid);
 if(ub_hash_file(path,hashes[i].sha))return 0;
 hashes[i].pid=pid;hashes[i].born=born;return hashes[i].sha;
}

static unsigned change_order;
void ub_changed(struct ub_part *part){if(!part->target.changed)part->target.changed=++change_order;}

#define FOR_PARTS(m,p) for(struct ub_module *const *mm=ub_modules;(m=*mm);mm++) for(unsigned pi=0;pi<m->part_count&&(p=&m->parts[pi]);pi++)

int ub_settled(const char *process){
 struct ub_module *m;struct ub_part *p;int pid=pid_of(process);
 FOR_PARTS(m,p){
  if(!m->enabled||p->tripped||!p->payload||!p->process||strcmp(p->process,process))continue;
  if(p->target.pid!=pid||!p->target.verified)return 0;
  if(p->target.verified==1&&!p->target.installed&&!p->target.failed)return 0;
 }
 return 1;
}

/* A process instance ended: switch off the guarded part that changed it most
 * recently, then forget the instance for every part that tracked it. The end
 * and the breaker's choice are logged apart: the process may end for reasons
 * of its own (its parent reaps it, so no exit status is left in /proc), and
 * the choice is a heuristic by order of first change. */
static void ended(const char *process,int pid,unsigned long long born,const char *how){
 struct ub_module *m;struct ub_part *p,*newest=0;
 FOR_PARTS(m,p){
  if(!p->process||strcmp(p->process,process)||p->target.pid!=pid||p->target.born!=born)continue;
  if(p->guarded&&!p->tripped&&p->target.changed&&(!newest||p->target.changed>newest->target.changed))newest=p;
 }
 ub_log("core",newest?UB_ALWAYS:UB_INFO,"%s PID%d ended (%s)",process,pid,how);
 if(newest){newest->tripped=1;ub_log(newest->module,UB_ALWAYS,"circuit breaker: part '%s' made the latest guarded change (#%u) to %s PID%d; that part is off until power cycle",newest->name,newest->target.changed,process,pid);}
 FOR_PARTS(m,p)if(p->process&&!strcmp(p->process,process)&&p->target.pid==pid&&p->target.born==born){memset(&p->target,0,sizeof p->target);}
}

static void install(struct ub_part *p,struct ub_target *t){
 int rc;const char *h;
 if(t->retry){t->retry--;return;}
 /* Hook sites are read first, without stopping the process. Code that is not
  * stock (hooks of an earlier helper run, or any other change) is refused once:
  * no stop, no prepare (which may reset a live backend's files), no adoption. */
 h=exe_hash(t->pid,t->born);rc=h?ub_hook_sites(t->pid,p->payload,h):-1;
 if(!rc){
  if(p->prepare)p->prepare(p,t);
  /* Preparation may still be draining an earlier owner of this process.
   * Never publish hooks until that handoff is complete. */
  if(t->failed||t->retry)return;
  rc=ub_install_payload(t->pid,p->payload);
  if(rc==0){t->installed=1;ub_changed(p);return;}
  if(rc==-2){t->failed=1;return;}
 }
 if(rc==1){t->failed=1;t->changed_code=1;ub_log(p->module,UB_ALWAYS,"%s PID%d already has changed code (%s); part '%s' makes no changes in this process",p->process,t->pid,ub_install_stage(),p->name);return;}
 /* Bounded retries; a persistent incompatibility fails closed. */
 t->attempts++;t->retry=1;
 if(t->attempts>=20){t->failed=1;ub_log(p->module,UB_ALWAYS,"giving up installing %s in PID%d (stalled at %s)",p->process,t->pid,ub_install_stage());}
 else ub_log(p->module,UB_INFO,"install attempt %d for '%s' in %s PID%d did not complete (%s); retrying",t->attempts,p->name,p->process,t->pid,ub_install_stage());
}

static void tick(struct ub_part *p){
 struct ub_target *t=&p->target;int pid;unsigned long long born;
 if(!p->process){if(p->step)p->step(p,t);return;}
 pid=pid_of(p->process);born=pid?birth(pid):0;
 if(pid&&pid==t->pid&&!born)return; /* /proc/<pid>/stat briefly unreadable: keep state */
 if(pid!=t->pid||born!=t->born){
  if(t->pid&&t->born){
   unsigned long long now=birth(t->pid);
   int missing=(kill(t->pid,0)&&errno==ESRCH)||finished(t->pid);
   if(!missing&&!(now&&now!=t->born))return; /* the tracked instance still runs; a missed scan is not an end */
   ended(p->process,t->pid,t->born,missing?"no longer running":"its PID belongs to a newer process");
  }
  if(t->pid!=pid||t->born!=born){memset(t,0,sizeof *t);t->pid=pid;t->born=born;}
 }
 if(!t->pid||!t->born||p->tripped)return;
 if(!t->verified){
  const char *h=exe_hash(t->pid,t->born);if(!h)return;
  /* A part with a payload runs where the payload has a variant (its own
   * addresses, or the 1.82 ones for a code-identical 1.85 build); a part
   * without one where ub_firmware_match accepts the file. */
  const struct ub_payload_variant *v=p->payload?ub_payload_variant(p->payload,h):0;
  int match=p->payload?(v?(strcmp(h,p->sha256)?185:182):0):ub_firmware_match(h,p->sha256);
  t->verified=match?1:-1;
  if(t->verified<0)ub_log(p->module,UB_ALWAYS,"%s PID%d hash is not a supported 1.82 or 1.85 build; part '%s' makes no changes",p->process,t->pid,p->name);
  else if(match==185)ub_log(p->module,UB_ALWAYS,"%s PID%d is a supported 1.85 build%s; part '%s' runs (not confirmed on a player)",p->process,t->pid,v&&v!=p->payload->variants?" (its own 1.85 addresses)":"",p->name);
 }
 if(t->verified!=1)return;
 if(p->payload&&!t->installed){if(!t->failed)install(p,t);if(!t->installed)return;}
 if(p->step)p->step(p,t);
}

/* The helper is started from inside a player process; what it inherited
 * there (blocked and ignored signals) is logged once, since every program it
 * starts would get it too unless reset (the ssh module resets it). */
static void inherited(void){
 char text[4096],out[160],*line,*save;size_t used=0;
 if(ub_read_file("/proc/self/status",text,sizeof text)<0)return;
 for(line=strtok_r(text,"\n",&save);line;line=strtok_r(0,"\n",&save)){
  if(strncmp(line,"SigBlk:",7)&&strncmp(line,"SigIgn:",7))continue;
  for(char *c=line;*c;c++)if(*c=='\t')*c=' ';
  used+=(size_t)snprintf(out+used,used<sizeof out?sizeof out-used:0,"%s%s",used?", ":"",line);
 }
 if(used)ub_log("core",UB_ALWAYS,"inherited signal state: %s",out);
}
/* The helper is started from inside a player process: the stock file server fmpsrv,
 * which plays LOADER.MKV. Everything that process had open came
 * along, among it the /dev/dtvrec/evk descriptor its EV queue 0x90a05a00 is bound to.
 * Apart from an explicit destroy request (which fmpsrv's normal end makes), the evk
 * driver releases a bound queue only when the last descriptor of that open file is
 * closed (evk_close, 1.82/1.85 kernel 0xffffffc00061f8d0). The fmpsrv that started the
 * helper does not end normally, so while the helper kept the descriptor the queue
 * outlived fmpsrv: every later fmpsrv stopped with "queue 90a05a00 already exists"
 * (fmpsrv main:458), and a USB video's player found the queue, sent its FMP requests
 * into it and waited for a reply without a time limit (libfmp pthread_cond_wait),
 * freezing the stock UI until a restart. So the start path first leaves the starter's session
 * and process group (setsid) and closes every descriptor above 2 (ub_close_inherited,
 * the one mechanism forked children use too); stdin becomes /dev/null. stdout (the
 * console) stays, stderr is pointed at the RAM log by ub_log_attach. It runs before the
 * single-instance lock, so a second start lets go of the player's files at once too.
 * The helper opens none of the inherited files itself (evk, ucd, pie, exmem, fb0, mem).
 * When the descriptors could not all be closed, the helper does not start (main): a
 * helper holding them would freeze the next USB video. */
#ifndef UB_EVK_PATH
#define UB_EVK_PATH "/dev/dtvrec/evk"
#endif
static struct { int done,session,session_errno,close_rc,stdin_rc,incomplete; unsigned closed,evk; } detached;
/* -> 0, or -1 when the inherited descriptors could not all be closed (the stdin
 * redirect is only logged); *closed and *evk (optional) count the descriptors above 2
 * the first scan saw and those on UB_EVK_PATH (a lower bound when the scan or a
 * readlink failed: then the log says the count is incomplete). */
int ub_core_detach(unsigned *closed,unsigned *evk);
int ub_core_detach(unsigned *closed,unsigned *evk){
 struct ub_dir d;const char *name;int nul;unsigned lost=0;
 detached.done=1;detached.closed=detached.evk=0;detached.incomplete=1;
 if(!ub_dir_open(&d,"/proc/self/fd")){
  while((name=ub_dir_next(&d)))if(name[0]>='0'&&name[0]<='9'){
   int fd=atoi(name);char path[64],target[64];ssize_t n;
   if(fd<=2||fd==d.fd)continue;
   detached.closed++;
   snprintf(path,sizeof path,"/proc/self/fd/%d",fd);
   n=readlink(path,target,sizeof target-1);
   if(n>0){target[n]=0;if(!strcmp(target,UB_EVK_PATH))detached.evk++;}
   else lost++;
  }
  detached.incomplete=d.err!=0||lost;
  ub_dir_close(&d);
 }
 detached.session=(int)setsid();detached.session_errno=detached.session<0?errno:0;
 detached.close_rc=ub_close_inherited();
 detached.stdin_rc=-1;
 nul=open("/dev/null",O_RDONLY);
 if(nul>=0){detached.stdin_rc=nul==0?0:dup2(nul,0)<0?-1:0;if(nul>0)close(nul);}
 if(closed)*closed=detached.closed;
 if(evk)*evk=detached.evk;
 return detached.close_rc?-1:0;
}
static void detach_log(void){
 char session[96];
 if(!detached.done)return;
 if(detached.session>0)snprintf(session,sizeof session,"own session %d",detached.session);
 else snprintf(session,sizeof session,"no new session (setsid: %s)",strerror(detached.session_errno));
 ub_log("core",UB_ALWAYS,"left the starting process: %s; %u inherited descriptors %s (%u of them %s)%s%s",
  session,detached.closed,detached.close_rc?"found, NOT all closed":"closed",detached.evk,UB_EVK_PATH,
  detached.incomplete?"; the count is incomplete":"",detached.stdin_rc?"; stdin not on /dev/null":"");
}
void ub_core_start(void){
 struct ub_module *m;struct ub_part *p;
 ub_log("core",UB_ALWAYS,"UB820 QoL helper starting (RAM only)");
 detach_log();
 inherited();
 if(ub_child_wait_init()){ub_log("core",UB_ALWAYS,"cannot initialize child exit handling; startup stopped");exit(1);}
 ub_config_load();
 ub_log_level=UB_ALWAYS; /* raised by the log module when it is enabled */
 FOR_PARTS(m,p){p->module=m->id;if(m->enabled&&p->process)want(p->process);}
 for(struct ub_module *const *mm=ub_modules;(m=*mm);mm++){
  char opts[256];size_t n=0;opts[0]=0;
  for(const struct ub_option *o=m->options;o&&o->key&&n<sizeof opts;o++)n+=(size_t)snprintf(opts+n,sizeof opts-n," %s=%d",o->key,*o->value);
  if(m->enabled&&m->start)m->start(m);
  if(!m->enabled&&m->disabled_step)m->disabled_step(m);
  ub_log("core",UB_ALWAYS,"module %s %s%s",m->id,m->enabled?"on":"off",opts);
 }
}
void ub_core_tick(void){
 struct ub_module *m;struct ub_part *p;
 ub_injector_poll();
 /* A USB tool kept past its deadline is reaped here, whatever modules are
  * enabled: its exit removes the private RAM copies it may still hold. */
 ub_stick_reap();
 scan();
 for(struct ub_module *const *mm=ub_modules;(m=*mm);mm++)
  if(!m->enabled&&m->disabled_step)m->disabled_step(m);
 FOR_PARTS(m,p)if(m->enabled)tick(p);
}

/* The single-instance lock: the descriptor, or -1 when another helper holds
 * it. Close-on-exec, so programs the helper starts never inherit it; a child
 * that does not exec must close it itself. fd 0-2 are made valid first (on
 * /dev/null when the helper was started with them closed), and the lock never
 * sits on one of them: the log or a child's setup would reuse or close it. */
int ub_core_lock(const char *path);
int ub_core_lock(const char *path){
 int fd;
 while((fd=open("/dev/null",O_RDWR|O_CLOEXEC))>=0&&fd<3)fcntl(fd,F_SETFD,0);
 if(fd>=3)close(fd);
 fd=open(path,O_CREAT|O_RDWR|O_CLOEXEC,0600);
 if(fd<0)return -1;
 if(fd<3){int high=fcntl(fd,F_DUPFD_CLOEXEC,3);close(fd);if(high<0)return -1;fd=high;}
 if(flock(fd,LOCK_EX|LOCK_NB)){close(fd);return -1;}
 return fd;
}

#ifndef UB_HOST_TEST
int main(int argc,char **argv){
 struct ub_module *m;int lock,detach;
 if(argc==3&&!strcmp(argv[1],"--hash")){char h[65];if(ub_hash_file(argv[2],h))return 2;puts(h);return 0;}
 if(argc==2&&!strcmp(argv[1],"--selftest")){char h[65];if(ub_hash_file("/proc/self/exe",h))return 2;printf("ARM native supervisor self-test: SHA256=%s\n",h);return 0;}
 if(argc==2&&!strcmp(argv[1],"--modules")){
  for(struct ub_module *const *mm=ub_modules;(m=*mm);mm++){
   printf("[%s] %s (default %s)\n",m->id,m->summary,m->enabled?"on":"off");
   for(const struct ub_option *o=m->options;o&&o->key;o++)printf("  %s=%d (%d..%d)\n",o->key,*o->value,o->min,o->max);
  }
  return 0;
 }
 if(argc>=3&&!strcmp(argv[1],"--probe")){
  int pid=atoi(argv[2]),count=argc>=4?atoi(argv[3]):1,i;
  for(i=0;i<count;i++){ub_probe(pid);ub_sleep_ms(30);}
  return 0;
 }
 if(argc>=4&&!strcmp(argv[1],"--peek")){
  int pid=atoi(argv[2]);uint32_t a=(uint32_t)strtoul(argv[3],0,0),n=argc>=5?(uint32_t)strtoul(argv[4],0,0):4,i;
  unsigned char b[256];if(n>sizeof b)n=sizeof b;
  if(ub_mem_read(pid,a,b,n)){fprintf(stderr,"peek PID%d @%08x failed\n",pid,a);return 1;}
  printf("%08x:",a);for(i=0;i<n;i++)printf(" %02x",b[i]);printf("\n");return 0;
 }
 if(argc>=2&&!strcmp(argv[1],"--poke")){
  return ub_poke_command(argc,argv,ub_mem_write,ub_mem_read,stdout,stderr);
 }
 for(struct ub_module *const *mm=ub_modules;(m=*mm);mm++){int rc;if(m->command&&(rc=m->command(argc,argv))>=0)return rc;}
 detach=ub_core_detach(0,0);                        /* nothing of the starting player process is kept */
 lock=ub_core_lock(UB_LOCK);if(lock<0)return 0;
 ub_log_open();
 if(detach){                                        /* see ub_core_detach: better no helper than a frozen USB video */
  detach_log();
  ub_log("core",UB_ALWAYS,"the starting process's descriptors could not all be closed: the helper does not start");
  return 1;
 }
 ub_core_start();
 for(;;){ub_core_tick();ub_sleep_ms(1000);}
}
#endif
