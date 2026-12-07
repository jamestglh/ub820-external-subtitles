#define _GNU_SOURCE
#include "ub.h"
#include "platform/delivery/poke.h"
#include "platform/supervisor/engage_bus.h"
#include "platform/delivery/premain.h"
#include "platform/delivery/native_wait.h"
#include "platform/bus/sys.h"
#include "platform/bus/setup.h"
#include "generated/build_info.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/syscall.h>
#include <limits.h>
#include <unistd.h>

#ifndef UB_LOCK
#define UB_LOCK "/tmp/ub820_submenu.supervisor.lock"
#endif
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
int ub_process_pid(const char *process){want(process);return pid_of(process);}   /* scanned from the next tick on */
static unsigned long long birth(int pid){unsigned long long start=0;return proc_stat(pid,0,0,&start)?start:0;}
/* Executable hash per process instance, shared by all parts. */
static struct { int pid; unsigned long long born; char sha[65]; } hashes[UB_HASHES];
/* The player's programs live on the read-only romfs/cramfs: within a boot a
 * file's (dev, ino, size) names its content, so each file is hashed once, not
 * once per process (apl_bdv alone is 9 MB, and every BD start runs it). */
static struct { unsigned long long dev,ino; long long size; char sha[65]; } files[UB_HASHES];
static const char *exe_hash(int pid,unsigned long long born){
 static unsigned next,next_file;char path[64];unsigned i;struct ub_stat st;
 for(i=0;i<UB_HASHES;i++)if(hashes[i].pid==pid&&hashes[i].born==born)return hashes[i].sha;
 snprintf(path,sizeof path,"/proc/%d/exe",pid);
 if(ub_stat(path,&st))return 0;
 for(i=0;i<UB_HASHES;i++)if(files[i].size&&files[i].dev==st.dev&&files[i].ino==st.ino&&files[i].size==st.size)break;
 if(i==UB_HASHES){
  i=next_file++%UB_HASHES;files[i].size=0;
  if(ub_hash_file(path,files[i].sha))return 0;
  files[i].dev=st.dev;files[i].ino=st.ino;files[i].size=st.size;
 }
 {unsigned j=next++%UB_HASHES;memcpy(hashes[j].sha,files[i].sha,65);hashes[j].pid=pid;hashes[j].born=born;return hashes[j].sha;}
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

/* The kernel's lines about a task a fault killed (as the player's kernel writes them):
 *   "<comm>[<pid>]: unhandled level 3 translation fault (11) at 0x…, esr …"
 *   "pc : [<0000000000011766>] lr : [<000000000001175d>] pstate: …"
 * /dev/kmsg is read without blocking at every tick, from its end at the
 * first open; the last few crashes are kept until their process ends. */
#ifndef UB_KMSG
#define UB_KMSG "/dev/kmsg"
#endif
/* One fault: the task (thread id), its process (tgid, read from /proc while
 * the dying process may still be there; else the tid), the kernel's time of
 * the record (µs since boot) and the faulting pc/lr. */
static struct { int tid,tgid; char comm[16]; uint32_t pc,lr; int have_pc; unsigned long long ts,ms; } crashes[8];
static unsigned crash_next;
static int kmsg_fd=-1,kmsg_pending=-1;   /* the record whose pc line may follow next */
/* 16 hex digits, the upper 32 bits zero (a compat task's address): 0 ok. */
static int kmsg_reg(const char *p,uint32_t *out){
 unsigned long long v=0;int k;
 for(k=0;k<16;k++){int d=p[k]>='0'&&p[k]<='9'?p[k]-'0':p[k]>='a'&&p[k]<='f'?p[k]-'a'+10:-1;if(d<0)return -1;v=v*16+(unsigned)d;}
 if(p[16]!='>'||p[17]!=']'||v>>32)return -1;
 *out=(uint32_t)v;return 0;
}
static int kmsg_tgid(int tid){
 char path[48],text[1024];const char *t;unsigned long long v;
 snprintf(path,sizeof path,"/proc/%d/status",tid);
 if(ub_read_file(path,text,sizeof text)<0||!(t=strstr(text,"\nTgid:")))return tid;
 for(t+=6;*t==' '||*t=='\t';t++){}
 return ub_native_wait_number(&t,10,&v)||!v||v>INT_MAX?tid:(int)v;
}
static void kmsg_line(const char *line){
 const char *u=strstr(line,"]: unhandled "),*text=strchr(line,';'),*pc,*lr;unsigned long long ts=0;
 {const char *c=line;unsigned long long prio,seq;   /* "prio,seq,ts,flags;" */
  if(text&&!ub_native_wait_number(&c,10,&prio)&&*c++==','&&!ub_native_wait_number(&c,10,&seq)&&*c++==',')(void)ub_native_wait_number(&c,10,&ts);}
 text=text?text+1:line;
 if(u){
  const char *b=u;unsigned i=crash_next++%8;unsigned long long pid=0;size_t n;
  kmsg_pending=-1;
  while(b>text&&*b!='[')b--;
  if(*b!='['||b==text)return;
  {const char *d=b+1;if(ub_native_wait_number(&d,10,&pid)||d!=u||!pid||pid>INT_MAX)return;}
  n=(size_t)(b-text);if(n>15)n=15;
  memset(&crashes[i],0,sizeof crashes[i]);crashes[i].tid=(int)pid;crashes[i].tgid=kmsg_tgid((int)pid);
  memcpy(crashes[i].comm,text,n);crashes[i].ts=ts;crashes[i].ms=ub_now_ms();
  kmsg_pending=(int)i;
  return;
 }
 pc=strstr(text,"pc : [<");lr=strstr(text,"lr : [<");
 /* only the very next record after the fault line belongs to it */
 if(kmsg_pending>=0&&pc&&lr){
  unsigned i=(unsigned)kmsg_pending;
  if(!kmsg_reg(pc+7,&crashes[i].pc)&&!kmsg_reg(lr+7,&crashes[i].lr))crashes[i].have_pc=1;
 }
 kmsg_pending=-1;
}
static void kmsg_poll(void){
 char buf[8193];
 if(kmsg_fd<0){kmsg_fd=open(UB_KMSG,O_RDONLY|O_NONBLOCK|O_CLOEXEC);if(kmsg_fd>=0)lseek(kmsg_fd,0,SEEK_END);}  /* again until it opens */
 if(kmsg_fd<0)return;
 for(int i=0;i<64;i++){
  ssize_t n=read(kmsg_fd,buf,sizeof buf-1);
  if(n<0&&(errno==EPIPE||errno==EINTR))continue;   /* EPIPE: records overwritten meanwhile */
  if(n<=0)break;
  buf[n]=0;
  for(char *line=buf,*next;line&&*line;line=next){next=strchr(line,'\n');if(next)*next++=0;kmsg_line(line);}
 }
}
/* The part whose code (image with trampolines, gateway pages) holds the
 * faulting pc of a crash of exactly this instance: switched off until power
 * cycle (a pre-main part leaves the plan: the next start runs stock for it).
 * Evidence required: the record's process is this pid, the record
 * is younger than 10 s and not older than the instance (kernel time vs start
 * time), the pc (not the lr alone) lies in one part's code. Anything less is
 * logged only. 1 when a part was switched off. */
static int crash_breaker(const char *process,int pid,unsigned long long born){
 struct ub_module *m;struct ub_part *p,*hit=0;
 long hz=sysconf(_SC_CLK_TCK);unsigned long long start_us=hz>0?born*(1000000ull/(unsigned long long)hz):0;
 for(unsigned i=0;i<8;i++){
  if(!crashes[i].tid||crashes[i].tgid!=pid)continue;
  if(!crashes[i].have_pc||ub_now_ms()-crashes[i].ms>10000||(crashes[i].ts&&crashes[i].ts<start_us)){crashes[i].tid=0;continue;}
  uint32_t pc=crashes[i].pc,lr=crashes[i].lr;unsigned hits=0;crashes[i].tid=0;
  FOR_PARTS(m,p){
   if(!p->process||strcmp(p->process,process)||p->target.pid!=pid||p->target.born!=born||p->tripped)continue;
   if(ub_code_contains(&p->target.code,pc)){hit=p;hits++;}
   else if(ub_code_contains(&p->target.code,lr))ub_log(p->module,UB_ALWAYS,"%s PID%d crashed with pc %08x; its lr %08x returns into part '%s' (not switched off: the pc is outside it)",process,pid,pc,lr,p->name);
  }
  if(hits==1){
   hit->tripped=1;
   ub_log(hit->module,UB_ALWAYS,"circuit breaker: %s PID%d crashed with pc %08x lr %08x inside part '%s' (its code at %08x); that part is off until power cycle",process,pid,pc,lr,hit->name,hit->target.code.image);
   return 1;
  }
  ub_log("core",UB_ALWAYS,"%s PID%d crashed with pc %08x lr %08x %s",process,pid,pc,lr,hits?"inside more than one part (none switched off)":"outside Helper code");
  return 0;
 }
 return 0;
}
/* A process instance ended: switch off the part whose code a kernel crash
 * line points into, else the guarded part that changed it most
 * recently; then forget the instance for every part that tracked it. The
 * end and the breaker's choice are logged apart: the process may end for
 * reasons of its own (its parent reaps it, so no exit status is left in
 * /proc), and without a crash line the choice is a heuristic by order of
 * first change. */
static void ended(const char *process,int pid,unsigned long long born,const char *how){
 struct ub_module *m;struct ub_part *p,*newest=0;
 if(crash_breaker(process,pid,born)){
  ub_log("core",UB_ALWAYS,"%s PID%d ended (%s)",process,pid,how);
  FOR_PARTS(m,p)if(p->process&&!strcmp(p->process,process)&&p->target.pid==pid&&p->target.born==born){memset(&p->target,0,sizeof p->target);}
  return;
 }
 FOR_PARTS(m,p){
  if(!p->process||strcmp(p->process,process)||p->target.pid!=pid||p->target.born!=born)continue;
  if(p->guarded&&!p->tripped&&p->target.changed&&(!newest||p->target.changed>newest->target.changed))newest=p;
 }
 ub_log("core",newest?UB_ALWAYS:UB_INFO,"%s PID%d ended (%s)",process,pid,how);
 if(newest){newest->tripped=1;ub_log(newest->module,UB_ALWAYS,"circuit breaker: part '%s' made the latest guarded change (#%u) to %s PID%d; that part is off until power cycle",newest->name,newest->target.changed,process,pid);}
 FOR_PARTS(m,p)if(p->process&&!strcmp(p->process,process)&&p->target.pid==pid&&p->target.born==born){memset(&p->target,0,sizeof p->target);}
}

/* The result of one part's install attempt. */
static void installed_or_retry(struct ub_part *p,struct ub_target *t,int rc,const char *stage){
 if(rc==0){t->installed=1;ub_changed(p);return;}
 if(rc==-2){t->failed=1;return;}
 if(rc==1){t->failed=1;t->changed_code=1;ub_log(p->module,UB_ALWAYS,"%s PID%d already has changed code (%s); part '%s' makes no changes in this process",p->process,t->pid,stage,p->name);return;}
 /* Bounded retries; a persistent incompatibility fails closed. */
 t->attempts++;t->retry=1;
 if(t->attempts>=20){t->failed=1;ub_log(p->module,UB_ALWAYS,"giving up installing %s in PID%d (stalled at %s)",p->process,t->pid,stage);}
 else ub_log(p->module,UB_INFO,"install attempt %d for '%s' in %s PID%d did not complete (%s); retrying",t->attempts,p->name,p->process,t->pid,stage);
}
/* 1 ready for the transaction, 0 not yet (deferred), -1 out (failed now). */
static int install_ready(struct ub_part *p,struct ub_target *t){
 int rc;const char *h;
 if(t->retry){t->retry--;return 0;}
 /* Hook sites are read first, without stopping the process. Code that is not
  * stock (hooks of an earlier helper run, or any other change) is refused once:
  * no stop, no prepare (which may reset a live backend's files), no adoption. */
 h=exe_hash(t->pid,t->born);rc=h?ub_hook_sites(t->pid,p->payload,h):-1;
 if(rc){installed_or_retry(p,t,rc,ub_install_stage());return t->failed?-1:0;}
 if(p->prepare)p->prepare(p,t);
 /* Preparation may still be draining an earlier owner of this process, or
  * wait for a dependency. Never publish hooks until that is complete. */
 if(t->failed)return -1;
 return t->retry?0:1;
}
static int batch_quarantined(int pid,unsigned long long born);
static int stop_part(struct ub_module *m,struct ub_part *p){
 const struct ub_target *t=&p->target;
 return m->enabled&&!p->tripped&&p->process&&p->payload&&!p->payload->premain&&t->pid&&t->born&&t->verified==1&&!t->installed&&!t->failed;
}
/* The stop payloads of one process go in ONE transaction (one ptrace
 * stop). A part that is not ready yet holds the transaction for up to
 * UB_BATCH_WAIT_MS after the first part was ready; then the ready ones go
 * and the late part gets its own transaction later (logged). */
#ifndef UB_BATCH_WAIT_MS
#define UB_BATCH_WAIT_MS 10000
#endif
#ifdef UB_HOST_TEST
/* tests replace the transaction itself (no ARM process to stop on the host) */
int (*ub_core_install_batch)(int,const struct ub_payload *const *,unsigned,int *)=ub_install_batch;
#define ub_install_batch ub_core_install_batch
#endif
/* Per process instance: since when its first part was ready (the wait's
 * deadline, kept across install retries), and a quarantine (a batch member
 * whose remote call could not be undone: nothing more is tried in it). */
static struct { int pid; unsigned long long born,since; int quarantined; } batch_wait[16];
static int batch_slot(int pid,unsigned long long born){
 unsigned i,free_slot=16;
 for(i=0;i<16;i++){if(batch_wait[i].pid==pid&&batch_wait[i].born==born)return (int)i;if(!batch_wait[i].pid&&free_slot==16)free_slot=i;}
 if(free_slot==16)return -1;
 batch_wait[free_slot].pid=pid;batch_wait[free_slot].born=born;batch_wait[free_slot].since=0;batch_wait[free_slot].quarantined=0;return (int)free_slot;
}
static int batch_quarantined(int pid,unsigned long long born){
 for(unsigned i=0;i<16;i++)if(batch_wait[i].pid==pid&&batch_wait[i].born==born)return batch_wait[i].quarantined;
 return 0;
}
static void batch_install(void){
 struct ub_module *m,*mq;struct ub_part *p,*q;int done[16];unsigned ndone=0;
 /* instances that ended or have nothing left to install retire their slot */
 for(unsigned i=0;i<16;i++){
  int live=0;if(!batch_wait[i].pid)continue;
  FOR_PARTS(m,p)if(p->process&&p->target.pid==batch_wait[i].pid&&p->target.born==batch_wait[i].born&&(batch_wait[i].quarantined||stop_part(m,p)))live=1;
  if(!live)memset(&batch_wait[i],0,sizeof batch_wait[i]);
 }
 FOR_PARTS(m,p){
  struct ub_part *group[UB_BATCH_MAX];const struct ub_payload *payloads[UB_BATCH_MAX];int rc[UB_BATCH_MAX];
  unsigned n=0,waiting=0,seen=0,k;int pid,slot,quarantine=0;unsigned long long born,now;
  if(!stop_part(m,p))continue;
  pid=p->target.pid;born=p->target.born;
  for(k=0;k<ndone&&done[k]!=pid;k++){}
  if(k<ndone)continue;
  if(ndone<16)done[ndone++]=pid;
  if(batch_quarantined(pid,born)){                 /* nothing more in a quarantined instance */
   FOR_PARTS(mq,q)if(stop_part(mq,q)&&q->target.pid==pid&&q->target.born==born)q->target.failed=1;
   continue;
  }
  FOR_PARTS(mq,q){
   int r;
   if(!stop_part(mq,q)||q->target.pid!=pid||q->target.born!=born)continue;
   seen++;r=install_ready(q,&q->target);
   if(r==0)waiting++;
   else if(r>0&&n<UB_BATCH_MAX){group[n]=q;payloads[n]=q->payload;n++;}
  }
  if(!n)continue;
  slot=batch_slot(pid,born);now=ub_now_ms();
  if(slot>=0&&!batch_wait[slot].since)batch_wait[slot].since=now;
  if(waiting&&slot>=0&&now-batch_wait[slot].since<UB_BATCH_WAIT_MS){
   /* prepared parts prepare again next tick (their prepare is idempotent) */
   continue;
  }
  if(waiting)ub_log("core",UB_ALWAYS,"%s PID%d: %u part(s) still not ready after %u s; the %u ready one(s) go now, the rest later",p->process,pid,waiting,UB_BATCH_WAIT_MS/1000,n);
  ub_install_batch(pid,payloads,n,rc);
  {char names[160];size_t used=0;names[0]=0;
   for(k=0;k<n;k++)used+=(size_t)snprintf(names+used,used<sizeof names?sizeof names-used:0,"%s%s:%s",k?", ":"",group[k]->name,rc[k]?ub_batch_stage(k):"ok");
   ub_log("core",n>1?UB_ALWAYS:UB_INFO,"%s PID%d: one transaction for %u part(s) (%s)",p->process,pid,n,names);}
  for(k=0;k<n;k++){if(!rc[k])ub_batch_code(k,&group[k]->target.code);installed_or_retry(group[k],&group[k]->target,rc[k],ub_batch_stage(k));if(rc[k]==-2)quarantine=1;}
  if(quarantine){
   /* the whole instance is left alone: deferred parts too */
   if(slot>=0)batch_wait[slot].quarantined=1;
   FOR_PARTS(mq,q)if(stop_part(mq,q)&&q->target.pid==pid&&q->target.born==born)q->target.failed=1;
   ub_log("core",UB_ALWAYS,"%s PID%d quarantined: no further installs in this process",p->process,pid);
  }
  /* the deadline stays until nothing waits any more (an install retry keeps it) */
  if(!waiting&&slot>=0)batch_wait[slot].since=0;
  (void)seen;
 }
}

/* A pre-main payload is never installed here: the loader put it in before
 * main and left a receipt; nothing stops the process. No receipt within a
 * few seconds: the process was started without the plan (before the helper,
 * or the launcher refused) and the part stays off until the next start. */
static void adopt(struct ub_part *p,struct ub_target *t){
 char why[96];int rc=ub_premain_adopt_code(t->pid,t->born,p->payload->name,why,sizeof why,&t->code);
 if(rc>0){t->installed=1;ub_changed(p);ub_log(p->module,UB_INFO,"%s PID%d: part '%s' installed before main (no ptrace)",p->process,t->pid,p->name);return;}
 if(!rc){
  /* "not in the plan": the part's plan() left it out (an option is off), not a failure */
  int left_out=!strcmp(why,"not in the plan");
  t->failed=1;ub_log(p->module,left_out?UB_INFO:UB_ALWAYS,"%s PID%d: part '%s' not installed before main (%s); this process stays stock for it, no ptrace",p->process,t->pid,p->name,why);return;}
 if(++t->attempts>=5){t->failed=1;ub_log(p->module,UB_ALWAYS,"%s PID%d: no pre-main receipt (started without the launch plan); part '%s' inactive until the next start, no ptrace",p->process,t->pid,p->name);}
}
static void tick(struct ub_part *p){
 struct ub_target *t=&p->target;int pid;unsigned long long born;
 if(!p->process)return;      /* its step runs in act(), in declared order */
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
 if(t->verified)return;
 {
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
 (void)0;
}
/* After every part was tracked and the stop transactions ran: receipts of
 * pre-main payloads, then the parts' steps. */
static void act(struct ub_part *p){
 struct ub_target *t=&p->target;
 if(!p->process){if(p->step)p->step(p,t);return;}
 if(!t->pid||!t->born||p->tripped||t->verified!=1)return;
 if(p->payload&&!t->installed){if(!t->failed&&p->payload->premain)adopt(p,t);if(!t->installed)return;}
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
static void bus_log(void *ctx,const char *line){(void)ctx;ub_log("core",UB_ALWAYS,"%s",line);}
/* The identity line: what runs, written first and after every rotation of
 * the log with its segment number (platform/log/log.h). */
static void identity(void){
 char sha[65],text[200];
 if(ub_hash_file("/proc/self/exe",sha))snprintf(sha,sizeof sha,"unknown");
 snprintf(text,sizeof text,UB_LOG_IDENTITY "%s build 0x%08x fw %s engage %.16s pid %d",
          UB_HELPER_VERSION,(unsigned)UB_BUILD_ID,ub_engage_firmware(),sha,(int)getpid());
 ub_log_identity_set(text);
}
void ub_core_start(void){
 struct ub_module *m;struct ub_part *p;
 identity();
 detach_log();
 inherited();
 if(ub_child_wait_init()){ub_log("core",UB_ALWAYS,"cannot initialize child exit handling; startup stopped");exit(1);}
 /* the bus directories before any payload is installed: the key channel and every service
  * socket live there (platform/bus/setup.h); without them Helper's windows stay shut and the
  * player's own keys work as stock */
 ub_bus_set_log(bus_log,0);
 if(ub_bus_dirs_create())ub_log("core",UB_ALWAYS,"the bus directories are not ready: Helper's windows and remote keys stay off");
 /* engage's loop (the one stick store and engage.sock) before the first stick read: the
  * configuration below is read through it */
 ub_engage_bus_open();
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
 ub_log_tick();
 ub_injector_poll();
 kmsg_poll();
 scan();
 for(struct ub_module *const *mm=ub_modules;(m=*mm);mm++)
  if(!m->enabled&&m->disabled_step)m->disabled_step(m);
 FOR_PARTS(m,p)if(m->enabled)tick(p);
 batch_install();
 FOR_PARTS(m,p)if(m->enabled)act(p);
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
/* The start path's one decision (a second start, for example the loader played again while
 * Helper is engaged). The running helper holds the lock for its whole life and writes its PID
 * into the lock file; a second start finds the lock taken, appends one line to the running
 * helper's log (append only: no rotation, no trim, no other file) and ends before anything
 * else: no configuration, no module, no injector, no SSH, no process touched. The lock's
 * descriptor for the one helper, or -1 for the start that must end. */
int ub_core_enter(const char *path);
int ub_core_enter(const char *path){
 int fd=ub_core_lock(path);
 if(fd<0){
  char text[32]="";int holder=0,in=open(path,O_RDONLY|O_CLOEXEC);ssize_t n=-1;
  if(in>=0){n=read(in,text,sizeof text-1);close(in);}
  text[n>0?n:0]=0;holder=atoi(text);
  ub_log_attach();
  if(holder>0&&!kill(holder,0))ub_log("core",UB_ALWAYS,"started again (PID%d) while the helper runs as PID%d: this start changes nothing and ends",(int)getpid(),holder);
  else ub_log("core",UB_ALWAYS,"started again (PID%d) while another helper holds %s: this start changes nothing and ends",(int)getpid(),path);
  return -1;
 }
 {char text[32];int n=snprintf(text,sizeof text,"%d\n",(int)getpid());
  if(!ftruncate(fd,0)&&n>0&&pwrite(fd,text,(size_t)n,0)!=n){}}   /* the holder, for a second start's line */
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
 /* engage ctl dump | trace: a CTL client of the running engage, never a second start */
 {int rc=ub_bus_ctl_main(argc,argv);if(rc>=0)return rc;}
 for(struct ub_module *const *mm=ub_modules;(m=*mm);mm++){int rc;if(m->command&&(rc=m->command(argc,argv))>=0)return rc;}
 detach=ub_core_detach(0,0);                        /* nothing of the starting player process is kept */
 lock=ub_core_enter(UB_LOCK);if(lock<0)return 0;   /* a second start ends here (see ub_core_enter) */
 ub_log_open();
 if(detach){                                        /* see ub_core_detach: better no helper than a frozen USB video */
  detach_log();
  ub_log("core",UB_ALWAYS,"the starting process's descriptors could not all be closed: the helper does not start");
  return 1;
 }
 ub_core_start();
 ub_engage_bus_open();
 for(;;){ub_core_tick();ub_engage_idle(1000);}   /* the second between ticks serves the store and engage.sock */
}
#endif
