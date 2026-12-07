/* Logging: how much goes into the RAM log, saving it to the stick, detailed
 * diagnostics of the player itself, a record of mounts, and engage's heartbeat.
 *
 * Errors and essential events are always kept in the RAM log, even with this
 * module off. With it on, informational lines (level=info) or everything
 * (level=debug) are added. The stick is not mounted in Linux; the log reaches
 * it as store jobs (platform/store/store.h):
 *   save=menu    when a menu asks (SYS_ACTION LOG_SAVE): one snapshot job
 *                that writes a frozen copy of the RAM log to
 *                sub/ub820_submenu.log; the action's record says how it ended,
 *                by that write's own result;
 *   save=always  during startup, then periodically and after crash reports.
 *                Once per attachment the previous run's log is kept first: a
 *                rotation job reads sub/ub820_submenu.log and writes it to
 *                sub/ub820_submenu.prev.log in one run, on one generation. A
 *                snapshot goes to the canonical name only when it is admitted
 *                on the generation that rotation ran on; on any other one a
 *                new rotation runs first and snapshots meanwhile go to a name
 *                of this run (sub/ub820_submenu.<boot>.<pid>.<ms>.log,
 *                shortened), so another stick's log is never overwritten
 *                before it was kept. A rotation that fails is tried again
 *                a minute later on the same generation (at once on another
 *                one); the snapshots to this run's name go on meanwhile.
 * One log job is in flight at a time. A job the store does not take (its pool
 * full) is tried again on the next tick and given up after 10 s; with writes
 * not enabled on this firmware nothing is submitted and the log stays in RAM.
 * diagnostics=1 adds crash reports, hangs, process exits and kernel messages
 * (diag.h, crash.h). The native event library's EV_DEBUG details are not part
 * of it: a diagnostic build asks for them with engage ctl (native_events
 * module). */
#define _GNU_SOURCE
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "platform/supervisor/engage_bus.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define ID "log"
#define LOG_STICK UB_UFS_STICK_PREFIX "sub/ub820_submenu.log"
#define PREV_STICK UB_UFS_STICK_PREFIX "sub/ub820_submenu.prev.log"
#ifndef UB_LOG_BOOT_ID
#define UB_LOG_BOOT_ID "/proc/sys/kernel/random/boot_id"
#endif
#include "crash.h"
#include "diag.h"

enum { SAVE_OFF, SAVE_MENU, SAVE_ALWAYS };
#define SAVE_PAUSE 5      /* seconds between continuous saves */
#define SAVE_RETRY 60     /* after a failed save */
#define SAVE_URGENT_GAP 2 /* urgent saves: at least this far apart, coalesced */

static int level=UB_INFO,save=SAVE_MENU,diagnostics=0;
static const char *const level_names[]={"errors","info","debug",0};
static const char *const save_names[]={"off","menu","always",0};
static const struct ub_option options[]={
 {"level",0,2,&level,level_names,0},
 {"save",0,2,&save,save_names,0},
 {"diagnostics",0,1,&diagnostics,0,0},
 {0,0,0,0,0,0}
};
struct ub_module ub_module_log;

/* ---- the log's store jobs ---------------------------------------- */
#define SUBMIT_GIVE_UP_MS 10000u
/* A snapshot is the newest part of the RAM log's two segments that fits the tool's file limit
 * (ufs_abi.h UB_UFS_FILE_MAX; platform/log ub_log_snapshot). */
#define SNAP_MAX (1024u*1024u)
enum { J_NONE, J_ROTATE, J_SNAPSHOT };
static struct {
 struct ub_engage_job job;
 int kind;                       /* J_* in flight (submitted, JOB_DONE not taken) */
 uint32_t id,serial,act;         /* the store's id; this module's file serial; the LOG_SAVE run it answers */
 uint32_t gen;                   /* the generation current when it was admitted (a rotation's) */
 int canonical;                  /* the snapshot goes to the canonical name */
 struct ub_log_snap snap;        /* the snapshot's current segment (ino, size) and bytes */
 char dest[UB_UFS_PATH_MAX+1],ram[2][UB_UFS_PATH_MAX+1];
 struct ub_store_result res;int done;   /* JOB_DONE recorded by the handler, acted on by the step */
} lj;
static uint32_t rotated_gen;          /* the generation whose previous log was kept (0: none yet) */
/* A rotation that did not qualify waits SAVE_RETRY seconds before it is tried again on the same
 * generation (another generation tries at once); meanwhile snapshots go to this run's name. */
static struct { uint32_t gen;unsigned pause; } rot_failed;
static int gate_said;
/* both segments as the last saved snapshot read them: a change is a new (ino, size) of either, since
 * a rotated segment can have the size the previous one had and a writer that opened the predecessor
 * before the rename appends there; gen: the snapshot that set pause */
static struct { unsigned long long ino,prev_ino;long long size,prev_size;unsigned pause;int failures;unsigned gap;uint32_t gen; } kept={0,0,-1,-1,0,0,0,0};
/* The log's segments now: (ino, size) of each, (0, -1) for one that is absent. */
static void segments_now(struct ub_log_snap *now){
 struct ub_stat st;
 memset(now,0,sizeof *now);now->size=now->prev_size=-1;
 if(!ub_stat(UB_LOG_FILE,&st)){now->ino=st.ino;now->size=st.size;}
 if(!ub_stat(UB_LOG_PREV,&st)){now->prev_ino=st.ino;now->prev_size=st.size;}
}
static uint32_t save_act;             /* an admitted LOG_SAVE not submitted yet */
static uint64_t save_since;
static char fallback_path[UB_UFS_PATH_MAX+1];
/* A name of this run (boot id, pid, start time), shortened to the tool's
 * 64-character limit. */
static int fallback_name(void){
 char boot[40];ssize_t n;int i,w;
 if(fallback_path[0])return 0;
 n=ub_read_file(UB_LOG_BOOT_ID,boot,sizeof boot);
 if(n==37&&boot[36]=='\n')boot[--n]=0;
 if(n!=36)return -1;
 for(i=0;i<36;i++){
  if(i==8||i==13||i==18||i==23){if(boot[i]!='-')return -1;}
  else if(!((boot[i]>='0'&&boot[i]<='9')||(boot[i]>='a'&&boot[i]<='f')||(boot[i]>='A'&&boot[i]<='F')))return -1;
 }
 w=snprintf(fallback_path,sizeof fallback_path,UB_UFS_STICK_PREFIX "sub/ub820_submenu.%.8s.%ld.%llu.log",boot,(long)getpid(),ub_now_ms());
 if(w<0||w>=(int)sizeof fallback_path){fallback_path[0]=0;return -1;}
 return 0;
}
/* A frozen copy of the RAM log at path (the job's source; appends during the transfer never reach
 * it): the newest part of its two segments within SNAP_MAX, from a line on. 0, or -1. */
static int snapshot_copy(const char *path,struct ub_log_snap *snap){
 int out=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW,0600),rc;
 if(out<0)return -1;
 rc=ub_log_snapshot(out,SNAP_MAX,snap);
 if(close(out))rc=-1;
 if(rc)unlink(path);
 return rc;
}
static void job_event(struct ub_engage_job *job,const struct ub_store_event *ev){
 (void)job;
 if(ev->kind==UB_STORE_EV_JOB_BETWEEN){ub_store_continue(ub_engage_store(),ev->u.job.job_id,UB_STORE_CONT_DONE,0,0);return;}
 if(ev->kind!=UB_STORE_EV_JOB_DONE||ev->u.job.job_id!=lj.id)return;
 lj.res=ev->u.job.res;lj.done=1;   /* the step acts on it, never the event handler */
}
/* 0 submitted; -1 not taken now (pool full, no store: tried again); -2 writes not enabled here. */
static int submit(int kind,const char *dest){
 struct ub_store_job_spec sp;int rc;
 memset(&sp,0,sizeof sp);
 lj.serial++;
 snprintf(lj.ram[0],sizeof lj.ram[0],UB_UFS_RAM_PREFIX "log.%u.%s",lj.serial,kind==J_ROTATE?"prev":"snap");
 sp.kind=kind==J_ROTATE?UB_STORE_J_COMPOSED:UB_STORE_J_FLUSH;sp.run_count=1;
 if(kind==J_ROTATE){
  /* one run on one generation: the previous log read and kept together (store model 6.2) */
  sp.op_count=2;
  sp.ops[0].op=UB_UFS_OP_LOAD;sp.ops[0].flags=UB_STORE_OP_STOP_ON_FAIL;sp.ops[0].stick=LOG_STICK;sp.ops[0].ram=lj.ram[0];
  sp.ops[1].op=UB_UFS_OP_WRITE;sp.ops[1].stick=PREV_STICK;sp.ops[1].ram=lj.ram[0];
 }else{
  if(snapshot_copy(lj.ram[0],&lj.snap))return -3;
  sp.op_count=1;sp.ops[0].op=UB_UFS_OP_WRITE;sp.ops[0].stick=dest;sp.ops[0].ram=lj.ram[0];
 }
 lj.job.on_event=job_event;
 rc=ub_engage_submit(&sp,&lj.job,&lj.id);
 if(rc){if(kind==J_SNAPSHOT)unlink(lj.ram[0]);return rc;}
 lj.kind=kind;lj.done=0;
 snprintf(lj.dest,sizeof lj.dest,"%s",dest?dest:PREV_STICK);
 return 0;
}
static const char *stick_name(const char *p){return !strncmp(p,UB_UFS_STICK_PREFIX,sizeof UB_UFS_STICK_PREFIX-1)?p+sizeof UB_UFS_STICK_PREFIX-1:p;}
/* A finished job (its JOB_DONE taken): by the class of the write op it needed (store model 5). */
static void job_finished(void){
 const struct ub_store_result *r=&lj.res;
 int kind=lj.kind;uint8_t load=r->op_class[0][0],write=kind==J_ROTATE?r->op_class[0][1]:r->op_class[0][0];
 lj.kind=J_NONE;lj.done=0;
 if(kind==J_ROTATE){
  if(load==UB_UFS_ABSENT||write==UB_UFS_DONE||write==UB_UFS_UNKNOWN){
   rotated_gen=r->media_gen;
   ub_log(ID,UB_INFO,"%s",load==UB_UFS_ABSENT?"no earlier log on the stick; nothing to keep":write==UB_UFS_DONE?"previous run's log kept as sub/ub820_submenu.prev.log":"keeping the previous log may not have completed; counted as kept");
   rot_failed.gen=0;rot_failed.pause=0;
  }else{
   rot_failed.gen=lj.gen;rot_failed.pause=SAVE_RETRY;   /* its own retry: the fallback snapshots run meanwhile */
   ub_log(ID,UB_ALWAYS,"cannot keep the previous log as sub/ub820_submenu.prev.log (%s); canonical USB log left untouched; tried again in %d s",ub_store_reason_name(r->reason),SAVE_RETRY);
  }
  return;
 }
 {
  int saved=write==UB_UFS_DONE,unknown=write==UB_UFS_UNKNOWN;
  if(lj.act){
   uint8_t outcome=saved?UB_SYS_OC_OK:unknown?UB_SYS_OC_UNKNOWN:UB_SYS_OC_FAILED;
   uint8_t st=saved?UB_STORE_SAVED:unknown?UB_STORE_UNKNOWN:UB_STORE_NOT_SAVED;
   if(saved)ub_sys_action_note(UB_SYS_A_LOG_SAVE,"saved as %s",stick_name(lj.dest));
   else ub_sys_action_note(UB_SYS_A_LOG_SAVE,"%s",unknown?"USB save may not have completed":ub_store_reason_name(r->reason));
   ub_sys_action_end(UB_SYS_A_LOG_SAVE,lj.act,outcome,st,saved?0:r->reason,write==0xff?0:write,r->media_gen);
   ub_log(ID,saved?UB_INFO:UB_ALWAYS,"log %s %s",saved?"saved to":"not saved to",stick_name(lj.dest));
   lj.act=0;
   return;
  }
  kept.gen=lj.gen;
  if(saved){
   if(kept.failures)ub_log(ID,UB_ALWAYS,"the log is saved to the stick again (after %d failed attempts)",kept.failures);
   kept.failures=0;kept.ino=lj.snap.ino;kept.size=lj.snap.size;kept.prev_ino=lj.snap.prev_ino;kept.prev_size=lj.snap.prev_size;kept.pause=SAVE_PAUSE;
  }else{
   if(!kept.failures++)ub_log(ID,UB_ALWAYS,"cannot save the log to the stick (%s); trying again every minute",unknown?"outcome unknown":ub_store_reason_name(r->reason));
   kept.pause=SAVE_RETRY;
  }
 }
}
/* LOG_SAVE (SYS_ACTION): only with save=menu and writes enabled here; one log job at a time. */
static int action(struct ub_module *m,uint16_t id,uint32_t act_chg,uint32_t *retry_ms){
 (void)m;
 if(id!=UB_SYS_A_LOG_SAVE)return UB_SYS_R_ACTION;
 if(!act_chg){
  if(save!=SAVE_MENU)return UB_SYS_R_UNAVAILABLE;
  if(!ub_engage_write_enabled())return UB_SYS_R_GATE;
  if(lj.kind!=J_NONE||save_act){*retry_ms=250;return -1;}
  return 0;
 }
 save_act=act_chg;save_since=ub_now_ms();
 ub_engage_kick(&ub_module_log);
 return 0;
}
/* The menu's save (module pass or step). */
static void save_requested(void){
 int rc;
 if(!save_act||lj.kind!=J_NONE)return;
 rc=submit(J_SNAPSHOT,LOG_STICK);
 if(!rc){lj.act=save_act;save_act=0;ub_log(ID,UB_INFO,"saving the log to %s",stick_name(LOG_STICK));return;}
 if(rc==-1&&ub_now_ms()-save_since<SUBMIT_GIVE_UP_MS)return;   /* the store's pool: tried again */
 {struct ub_store_state_hdr st;ub_engage_status(&st);
  ub_sys_action_note(UB_SYS_A_LOG_SAVE,"%s",rc==-2?"saving to USB is not enabled for this firmware":rc==-3?"the RAM log could not be copied":ub_store_reason_name(st.media_reason));
  ub_sys_action_end(UB_SYS_A_LOG_SAVE,save_act,UB_SYS_OC_FAILED,rc==-2?UB_STORE_APPLIED_ONLY:UB_STORE_NOT_SAVED,rc==-2?UB_STORE_W_GATE:(uint8_t)st.media_reason,0,0);}
 save_act=0;
}
/* save=always: write the RAM log to the stick when it changed, at most every
 * SAVE_PAUSE seconds unless something urgent was logged; urgent saves are at
 * least SAVE_URGENT_GAP apart, and urgency raised meanwhile waits for the next
 * one. The previous run's log on this attachment is kept first. */
static void keep_saved(void){
 struct ub_log_snap st;struct ub_store_state_hdr ss;int now_urgent,rc,canonical,same;const char *dest;
 if(kept.pause)kept.pause--;
 if(kept.gap)kept.gap--;
 if(rot_failed.pause)rot_failed.pause--;
 if(lj.kind!=J_NONE)return;                      /* one log job at a time */
 if(!ub_engage_write_enabled()){
  if(!gate_said){gate_said=1;ub_log(ID,UB_ALWAYS,"Log kept in RAM only: saving to USB is not enabled for this firmware");}
  ub_sys_action_note(UB_SYS_A_LOG_SAVE,"Log kept in RAM only: saving to USB is not enabled for this firmware");
  return;
 }
 ub_engage_status(&ss);
 canonical=ub_engage_gen_current(rotated_gen);
 /* this attachment's previous log first; a pause set by another attachment's snapshot does not hold it */
 if(!canonical&&ss.media_gen&&(!kept.pause||ss.media_gen!=kept.gen)&&(ss.media_gen!=rot_failed.gen||!rot_failed.pause)){
  if(!submit(J_ROTATE,0)){lj.gen=ss.media_gen;return;}
 }
 segments_now(&st);
 if(st.size<0&&st.prev_size<0)return;
 now_urgent=urgent||!access(UB_LOG_URGENT,F_OK);
 same=st.ino==kept.ino&&st.size==kept.size&&st.prev_ino==kept.prev_ino&&st.prev_size==kept.prev_size;
 if(same&&!(now_urgent&&!kept.gap))return;
 if(kept.pause&&!(now_urgent&&!kept.failures&&!kept.gap))return;
 dest=canonical?LOG_STICK:(fallback_name()?0:fallback_path);
 if(!dest){if(!kept.failures++)ub_log(ID,UB_ALWAYS,"safe per-run USB log name unavailable; log retained in RAM");kept.pause=SAVE_RETRY;return;}
 urgent=0;unlink(UB_LOG_URGENT);
 rc=submit(J_SNAPSHOT,dest);
 if(!rc)lj.gen=ss.media_gen;
 kept.gap=SAVE_URGENT_GAP;
 if(rc){
  /* Consume only the old urgency; concurrent crash reporters may have
   * published another marker meanwhile. A failure retains this one. */
  if(now_urgent){int fd;urgent=1;fd=open(UB_LOG_URGENT,O_WRONLY|O_CREAT|O_CLOEXEC|O_NONBLOCK,0600);if(fd>=0)close(fd);}
  kept.pause=rc==-1?1:SAVE_RETRY;
 }
 else if(!canonical)ub_log(ID,UB_INFO,"current run's log uses %s while the previous USB log is not kept yet",stick_name(dest));
}
static void start(struct ub_module *m){
 (void)m;ub_log_level=level;
 ub_sys_log_mode((uint8_t)(save==SAVE_ALWAYS?UB_SYS_LOG_ALWAYS:save==SAVE_MENU?UB_SYS_LOG_MENU:UB_SYS_LOG_OFF));
 if(save==SAVE_OFF)ub_sys_action_note(UB_SYS_A_LOG_SAVE,"saving is off ([log] save=off)");
 if(save==SAVE_ALWAYS){
  kept.ino=kept.prev_ino=0;kept.size=kept.prev_size=-1;kept.pause=kept.gap=0;kept.failures=0;rotated_gen=0;rot_failed.gen=0;rot_failed.pause=0;
  if(ub_engage_write_enabled()){   /* with writes not enabled here keep_saved says "kept in RAM only" instead */
   ub_sys_action_note(UB_SYS_A_LOG_SAVE,"the log is saved to the USB stick automatically");
   ub_log(ID,UB_INFO,"the log is saved to %s continuously",stick_name(LOG_STICK));
  }
  /* Startup evidence first: the first save is submitted now (before the other modules start). */
  keep_saved();
 }
 if(diagnostics)diag_start();
}

static void step(struct ub_part *p,struct ub_target *t){
 (void)p;(void)t;
 if(lj.done)job_finished();
 save_requested();
 if(save==SAVE_ALWAYS)keep_saved();
}
static void pass(struct ub_module *m){(void)m;if(lj.done)job_finished();save_requested();}
/* Mount table: listed once, then every change, so it is visible when and
 * where the stick and the disc are mounted (the player mounts on demand). */
#define MOUNT_LINES 48
#define MOUNT_TEXT 160
static char mounts[MOUNT_LINES][MOUNT_TEXT];
static unsigned mount_count;
static int mounts_listed;
static int mount_known(char (*list)[MOUNT_TEXT],unsigned n,const char *line){
 for(unsigned i=0;i<n;i++)if(!strcmp(list[i],line))return 1;
 return 0;
}
static void mount_step(struct ub_part *p,struct ub_target *t){
 static char now[MOUNT_LINES][MOUNT_TEXT];
 static char text[16384];
 char *buf,*save,dev[200],dir[200],type[40],opts[200];unsigned n=0,i;
 (void)p;(void)t;
 if(ub_read_file("/proc/mounts",text,sizeof text)<0)return;
 for(buf=strtok_r(text,"\n",&save);n<MOUNT_LINES&&buf;buf=strtok_r(0,"\n",&save)){
  if(sscanf(buf,"%199s %199s %39s %199s",dev,dir,type,opts)!=4)continue;
  snprintf(now[n++],MOUNT_TEXT,"%.60s %.60s %.12s %.20s",dev,dir,type,opts);
 }
 if(!mounts_listed){mounts_listed=1;for(i=0;i<n;i++)ub_log(ID,UB_INFO,"mount: %s",now[i]);}
 else{
  for(i=0;i<n;i++)if(!mount_known(mounts,mount_count,now[i]))ub_log(ID,UB_INFO,"mounted: %s",now[i]);
  for(i=0;i<mount_count;i++)if(!mount_known(now,n,mounts[i]))ub_log(ID,UB_INFO,"unmounted: %s",mounts[i]);
 }
 memcpy(mounts,now,sizeof mounts);mount_count=n;
}

static void diag_step(struct ub_part *p,struct ub_target *t){(void)p;(void)t;if(diagnostics)diag_tick();}

/* engage's heartbeat: once a minute, whatever the level, what a field report
 * needs to place the lines around it: how long engage has run, the store, Helper's bdplay, the
 * connections on engage.sock, and this process's lost log lines when there are any. */
#define ALIVE_EVERY_MS 60000ull
#define ALIVE_PROCESS "apl_meda_bdplay"
static unsigned long long alive_start,alive_next;
static void alive_line(unsigned long long now){
 struct ub_engage_vitals v;char bdplay[16],lost[40]="";int pid=ub_process_pid(ALIVE_PROCESS);unsigned n=ub_log_lost();
 ub_engage_vitals(&v);
 if(pid>0)snprintf(bdplay,sizeof bdplay,"%d",pid);else snprintf(bdplay,sizeof bdplay,"none");
 if(n)snprintf(lost,sizeof lost,", log lines lost %u",n);
 ub_log("core",UB_ALWAYS,"alive up %llu s, store %s gen %u, bdplay %s, sessions %u%s",
        (now-alive_start)/1000ull,v.media,(unsigned)v.media_gen,bdplay,v.sessions,lost);
}
static void alive_step(struct ub_part *p,struct ub_target *t){
 unsigned long long now=ub_now_ms();
 (void)p;(void)t;
 if(!alive_start){alive_start=now?now:1;alive_next=alive_start+ALIVE_EVERY_MS;return;}
 if(now<alive_next)return;
 alive_line(now);
 alive_next=now+ALIVE_EVERY_MS;   /* a late tick moves the next one: never two within a minute */
}

static struct ub_part parts[]={
 {"heartbeat",0,0,0,0,0,alive_step,{0},0,0,0},
 {"diagnostics",0,0,0,0,0,diag_step,{0},0,0,0},
 {"mounts",0,0,0,0,0,mount_step,{0},0,0,0},
 {"save",0,0,0,0,0,step,{0},0,0,0}, /* last: saves what the others logged */
};
static const uint16_t actions[]={UB_SYS_A_LOG_SAVE};
static const struct ub_module_bus bus={0,0,0,0,actions,1,action,0,0,pass};
struct ub_module ub_module_log={
 ID,"Log detail, saving the log to the USB stick (on request or always), detailed diagnostics, mount record, heartbeat",
 1,options,start,parts,sizeof parts/sizeof *parts,crash_command,0,&bus,0,0
};
