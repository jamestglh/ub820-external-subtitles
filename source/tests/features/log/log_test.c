/* Host test of the log module: level gate, saving as store jobs (engage's loop faked,
 * tests/platform/supervisor/engage_fakes.h: the job specs it submits and the JOB_DONE events the
 * test delivers) on request (SYS_ACTION LOG_SAVE, test A1, A1b) and continuously (the rotation per
 * attachment and the snapshots, A1c; a rotated RAM segment of the same size is a change, LG4), the
 * RAM log's rotation by its owner, the heartbeat (LG3), the mount record, and the diagnostics
 * parsers: ARM core notes, memory maps, process exit events, /proc stat lines, the kernel log, and a
 * busy thread found by the scan. */
#define DIAG_BUSY_SECONDS 2
#define UB_LOG_BOOT_ID "/tmp/ub820-log-test-boot-id"
struct ub_dir;
static const char *isolated_proc_next(struct ub_dir *d);
#define ub_dir_next isolated_proc_next
#include "platform/os/sys.h"
/* the module's clock, moved by the test (the submit give-up of A1b) */
static unsigned long long test_clock_offset;
static unsigned long long test_now_ms(void){return ub_now_ms()+test_clock_offset;}
static void now_add(unsigned long long ms){test_clock_offset+=ms;}
#include "tests/platform/supervisor/engage_fakes.h"
#define ub_now_ms test_now_ms
#include "features/log/module.c"
#undef ub_now_ms
#undef ub_dir_next
extern const char *ub_dir_next(struct ub_dir *d);
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>

/* Keep the real /proc scanner and real child lifecycles, but enumerate only
 * this test executable's processes. Unrelated host starts/ends otherwise
 * consume the shared eight-line budget and make exact burst assertions flaky. */
static const char *extra_proc_entry;
static const char *isolated_proc_next(struct ub_dir *d){
 struct stat root,here,self,other;const char *entry;char path[80];
 if(stat("/proc",&root)||fstat(d->fd,&here)||root.st_dev!=here.st_dev||root.st_ino!=here.st_ino)return ub_dir_next(d);
 if(stat("/proc/self/exe",&self))return 0;
 while((entry=ub_dir_next(d))){
  int pid=atoi(entry);if(pid<=0)continue;
  snprintf(path,sizeof path,"/proc/%d/exe",pid);
  if(!stat(path,&other)&&self.st_dev==other.st_dev&&self.st_ino==other.st_ino)return entry;
 }
 entry=extra_proc_entry;extra_proc_entry=0;return entry;
}

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#c);failures++;}}while(0)
static void test_unreadable_pid(void){
 const int pid=99999999; /* listed once, with an unreadable stat */
 struct diag_proc *p=proc_add(procs,pid);
 CHECK(p);if(!p)return;
 *p=(struct diag_proc){.pid=pid,.born=123,.ours=1};
 extra_proc_entry="99999999";diag_scan(1000);
 p=proc_find(procs,pid);CHECK(p&&p->born==123);
 diag_scan(1000);CHECK(!proc_find(procs,pid));
}
struct ub_module *const ub_modules[]={&ub_module_log,0};

static size_t slurp(const char *path,char *buf,size_t cap){FILE *f=fopen(path,"r");size_t n=f?fread(buf,1,cap-1,f):0;if(f)fclose(f);buf[n]=0;return n;}
static unsigned count(const char *text,const char *needle){unsigned n=0;for(const char *p=text;(p=strstr(p,needle));p++)n++;return n;}
static char ram[1<<21];
/* The RAM log as a reader sees it: the predecessor segment, then the current one. */
static const char *log_text(void){size_t n=slurp(UB_LOG_PREV,ram,sizeof ram/2);slurp(UB_LOG_FILE,ram+n,sizeof ram-n);return ram;}
/* engage's loop and core, as the heartbeat reads them */
static struct ub_engage_vitals fake_vitals={"verified",4,2};
static int fake_bdplay;
void ub_engage_vitals(struct ub_engage_vitals *out){*out=fake_vitals;}
int ub_process_pid(const char *process){return !strcmp(process,"apl_meda_bdplay")?fake_bdplay:0;}

static void put32(unsigned char *p,uint32_t v){p[0]=(unsigned char)v;p[1]=(unsigned char)(v>>8);p[2]=(unsigned char)(v>>16);p[3]=(unsigned char)(v>>24);}
static void put16(unsigned char *p,uint16_t v){p[0]=(unsigned char)v;p[1]=(unsigned char)(v>>8);}
static size_t note(unsigned char *p,uint32_t type,const void *desc,uint32_t size){
 put32(p,5);put32(p+4,size);put32(p+8,type);memcpy(p+12,"CORE\0\0\0",8);memcpy(p+20,desc,size);
 return 20+((size+3)&~3u);
}
/* An ARM ELF core as the kernel writes it: header, one PT_NOTE, notes, then
 * memory (here: filler). */
static size_t make_core(unsigned char *core,size_t filler){
 unsigned char prs[148],psi[124],sig[128];size_t off=52+32;
 memset(core,0,84);memcpy(core,"\177ELF\1\1\1",7);put16(core+16,4);put16(core+18,40);put32(core+28,52);put16(core+42,32);put16(core+44,1);
 memset(prs,0,sizeof prs);put16(prs+12,11);put32(prs+24,4321);
 for(unsigned r=0;r<18;r++)put32(prs+72+4*r,0x1000+r);
 put32(prs+72+4*15,0x2a38a6d4);put32(prs+72+4*14,0x0000a010);
 memset(psi,0,sizeof psi);memcpy(psi+28,"apl_test",8);memcpy(psi+44,"/usr/dtvrec/bin/apl_test -x",27);
 memset(sig,0,sizeof sig);put32(sig,11);put32(sig+8,1);put32(sig+12,0x10);
 off+=note(core+off,1,prs,sizeof prs);
 off+=note(core+off,3,psi,sizeof psi);
 off+=note(core+off,0x53494749,sig,sizeof sig);
 put32(core+52,4);put32(core+52+4,84);put32(core+52+16,(uint32_t)(off-84));
 memset(core+off,0xab,filler);
 return off+filler;
}

/* The newest job's ops and the classes of its JOB_DONE. */
static struct fx_job *job(void){return fx_last();}
static void done(struct fx_job *j,const uint8_t *cls,unsigned n,uint32_t gen,uint8_t reason){
 struct ub_store_result r=fx_result(UB_STORE_C_DURABLE,reason,gen,cls,n,0,0);fx_event(j,UB_STORE_EV_JOB_DONE,&r);
}
static char snap[(1<<20)+1];
static uint32_t act(void){static uint32_t chg;uint32_t retry=0;int r=action(0,UB_SYS_A_LOG_SAVE,0,&retry);if(r)return (uint32_t)r|0x80000000u;action(0,UB_SYS_A_LOG_SAVE,++chg,0);return chg;}
/* A1: "Save log to USB": one snapshot job writing a frozen copy to the canonical name; the action's
 * record by that write's own class; refused with writes off here, save=off/always; one job at a time;
 * A1b: a store that never takes it ends FAILED after 10 s, without a spin. */
static void test_saving(void){
 const uint8_t ok[1]={UB_UFS_DONE},failed[1]={UB_UFS_FAILED},unknown[1]={UB_UFS_UNKNOWN};uint32_t a;
 fx_reset();save=SAVE_MENU;fx.write_enabled=1;
 /* no request: nothing */
 step(0,0);CHECK(!fx.job_count);
 a=act();CHECK(a==1&&fx.kicks==1);pass(&ub_module_log);
 CHECK(fx.job_count==1&&job()->spec.op_count==1&&job()->spec.ops[0].op==UB_UFS_OP_WRITE&&!strcmp(job()->stick[0],"/mnt/usb/sub/ub820_submenu.log"));
 CHECK(!strncmp(job()->ram[0],UB_UFS_RAM_PREFIX "log.",sizeof UB_UFS_RAM_PREFIX+3)&&slurp(job()->ram[0],snap,sizeof snap)>0&&strstr(snap,"kept error"));
 CHECK(act()==(0x80000000u|(uint32_t)-1));   /* busy: one log job at a time */
 done(job(),ok,1,3,0);step(0,0);
 CHECK(fx.act[UB_SYS_A_LOG_SAVE].act==1&&fx.act[UB_SYS_A_LOG_SAVE].outcome==UB_SYS_OC_OK&&fx.act[UB_SYS_A_LOG_SAVE].saved==UB_STORE_SAVED&&fx.act[UB_SYS_A_LOG_SAVE].gen==3);
 CHECK(strstr(fx.act_note[UB_SYS_A_LOG_SAVE],"saved as sub/ub820_submenu.log"));
 unlink(job()->ram[0]);
 /* a failed write: FAILED, not saved, with the store's reason */
 a=act();pass(&ub_module_log);done(job(),failed,1,0,UB_STORE_W_NO_MEDIA);step(0,0);
 CHECK(fx.act[UB_SYS_A_LOG_SAVE].act==a&&fx.act[UB_SYS_A_LOG_SAVE].outcome==UB_SYS_OC_FAILED&&fx.act[UB_SYS_A_LOG_SAVE].saved==UB_STORE_NOT_SAVED&&fx.act[UB_SYS_A_LOG_SAVE].reason==UB_STORE_W_NO_MEDIA);
 unlink(job()->ram[0]);
 /* an unknown write: UNKNOWN, never replayed */
 a=act();pass(&ub_module_log);done(job(),unknown,1,0,0);step(0,0);
 CHECK(fx.act[UB_SYS_A_LOG_SAVE].outcome==UB_SYS_OC_UNKNOWN&&fx.act[UB_SYS_A_LOG_SAVE].saved==UB_STORE_UNKNOWN&&fx.job_count==3);
 unlink(job()->ram[0]);
 /* refusals: writes not enabled on this firmware, save=off, save=always */
 fx.write_enabled=0;CHECK(act()==(0x80000000u|UB_SYS_R_GATE));fx.write_enabled=1;
 save=SAVE_OFF;CHECK(act()==(0x80000000u|UB_SYS_R_UNAVAILABLE));
 save=SAVE_ALWAYS;CHECK(act()==(0x80000000u|UB_SYS_R_UNAVAILABLE));save=SAVE_MENU;
 /* A1b: the store's pool never takes it: tried again (no spin), FAILED after 10 s */
 fx.submit_rc=-1;a=act();pass(&ub_module_log);CHECK(fx.job_count==3&&save_act==a);
 now_add(5000);step(0,0);CHECK(save_act==a&&fx.act[UB_SYS_A_LOG_SAVE].act!=a);
 now_add(6000);step(0,0);CHECK(!save_act&&fx.act[UB_SYS_A_LOG_SAVE].act==a&&fx.act[UB_SYS_A_LOG_SAVE].outcome==UB_SYS_OC_FAILED);
 fx.submit_rc=0;
}
/* A1c: save=always: the previous log of each attachment is kept first, by one run that reads and
 * writes on one generation; a snapshot goes to the canonical name only on the generation that rotation
 * ran on; on another (a stick swap) it rotates first and meanwhile writes to this run's name. */
static void test_continuous(void){
 const uint8_t rot_ok[2]={UB_UFS_DONE,UB_UFS_DONE},rot_fail[2]={UB_UFS_DONE,UB_UFS_FAILED},ok[1]={UB_UFS_DONE};
 fx_reset();save=SAVE_ALWAYS;fx.write_enabled=1;fx.status.media_gen=4;fx.status.media_state=UB_STORE_M_VERIFIED;
 start(&ub_module_log);
 CHECK(fx.log_mode==UB_SYS_LOG_ALWAYS&&fx.job_count==1);
 CHECK(job()->spec.op_count==2&&job()->spec.ops[0].op==UB_UFS_OP_LOAD&&(job()->spec.ops[0].flags&UB_STORE_OP_STOP_ON_FAIL)&&
       !strcmp(job()->stick[0],"/mnt/usb/sub/ub820_submenu.log")&&job()->spec.ops[1].op==UB_UFS_OP_WRITE&&
       !strcmp(job()->stick[1],"/mnt/usb/sub/ub820_submenu.prev.log")&&!strcmp(job()->ram[0],job()->ram[1]));
 done(job(),rot_ok,2,4,0);step(0,0);
 CHECK(rotated_gen==4&&strstr(log_text(),"previous run's log kept as sub/ub820_submenu.prev.log"));
 CHECK(fx.job_count==2&&!strcmp(job()->stick[0],"/mnt/usb/sub/ub820_submenu.log"));   /* the first snapshot: canonical */
 done(job(),ok,1,4,0);unlink(job()->ram[0]);
 for(int i=0;i<SAVE_PAUSE+1;i++)step(0,0);
 ub_log("t",UB_ALWAYS,"more");for(int i=0;i<SAVE_PAUSE+1;i++)step(0,0);
 CHECK(fx.job_count==3&&!strcmp(job()->stick[0],"/mnt/usb/sub/ub820_submenu.log"));
 done(job(),ok,1,4,0);unlink(job()->ram[0]);
 /* another stick (generation 5): rotation first, and that stick's log is never overwritten before it */
 fx.status.media_gen=5;ub_log("t",UB_ALWAYS,"swap");for(int i=0;i<SAVE_PAUSE+1;i++)step(0,0);
 CHECK(fx.job_count==4&&job()->spec.op_count==2&&job()->spec.ops[0].op==UB_UFS_OP_LOAD);
 done(job(),rot_fail,2,5,UB_STORE_W_IO);step(0,0);
 CHECK(rotated_gen==4&&strstr(log_text(),"cannot keep the previous log"));
 /* while that rotation waits for its own retry (a minute), the very next save is this
  * run's fallback snapshot, never another rotation, and never the canonical name */
 CHECK(fx.job_count==5&&job()->spec.op_count==1&&!strncmp(job()->stick[0],"/mnt/usb/sub/ub820_submenu.12345678.",36)&&
       strlen(strrchr(job()->stick[0],'/')+1)<=64u);
 done(job(),ok,1,5,0);unlink(job()->ram[0]);
 {unsigned rotations=0,canonical=0,fallback=0,first_rot=0;
  /* the rotation fails a second time on 5: it waits again, the fallback snapshots go on */
  for(int i=1;i<=2*SAVE_RETRY+2*SAVE_PAUSE+2;i++){
   unsigned before;
   fx.job_count=0;before=0;   /* the fake's table holds 32: every job here is answered in its own tick */
   ub_log("t",UB_ALWAYS,"tick %d",i);step(0,0);
   if(fx.job_count==before)continue;
   if(job()->spec.op_count==2){rotations++;if(!first_rot)first_rot=(unsigned)i;done(job(),rot_fail,2,5,UB_STORE_W_IO);}
   else{if(!strcmp(job()->stick[0],"/mnt/usb/sub/ub820_submenu.log"))canonical++;else fallback++;done(job(),ok,1,5,0);unlink(job()->ram[0]);}
  }
  CHECK(rotations==2&&first_rot>=SAVE_RETRY-1&&first_rot<=SAVE_RETRY+SAVE_PAUSE+1&&!canonical&&fallback>=SAVE_RETRY/SAVE_PAUSE);
  CHECK(rotated_gen==4);}
 /* another attachment while generation 5's rotation waits: its own rotation goes at once */
 fx.job_count=0;fx.status.media_gen=6;
 {unsigned before=fx.job_count;for(int i=0;i<SAVE_PAUSE+2&&fx.job_count==before;i++)step(0,0);}
 CHECK(job()->spec.op_count==2&&!job()->done);
 done(job(),rot_ok,2,6,0);step(0,0);CHECK(rotated_gen==6);
 if(!job()->done){done(job(),ok,1,6,0);unlink(job()->ram[0]);}
 /* a failed fallback snapshot's minute does not hold another attachment's
  * rotation */
 fx.job_count=0;fx.status.media_gen=7;ub_log("t",UB_ALWAYS,"seven");
 {unsigned before=fx.job_count;for(int i=0;i<SAVE_PAUSE+2&&fx.job_count==before;i++)step(0,0);}
 if(job()->spec.op_count==2)done(job(),rot_fail,2,7,UB_STORE_W_IO);else{done(job(),ok,1,7,0);unlink(job()->ram[0]);}
 {unsigned before=fx.job_count;for(int i=0;i<SAVE_PAUSE+2&&fx.job_count==before;i++)step(0,0);}   /* rotation failed on 7: the fallback snapshot goes next */
 CHECK(job()->spec.op_count==1&&!job()->done);
 {const uint8_t fail1[1]={UB_UFS_FAILED};done(job(),fail1,1,7,UB_STORE_W_IO);unlink(job()->ram[0]);}
 step(0,0);CHECK(kept.pause>=SAVE_RETRY-1);   /* the snapshot failed: a minute's pause on 7 */
 fx.status.media_gen=8;{unsigned before=fx.job_count;step(0,0);CHECK(fx.job_count==before+1&&job()->spec.op_count==2);}
 done(job(),rot_ok,2,8,0);step(0,0);CHECK(rotated_gen==8);
 if(!job()->done){done(job(),ok,1,8,0);unlink(job()->ram[0]);}
 /* back on 5 (no rotation qualified there since the swap): rotated first, then canonical */
 fx.status.media_gen=5;
 for(int i=0;i<2*SAVE_RETRY+2*SAVE_PAUSE&&rotated_gen!=5;i++){fx.job_count=0;ub_log("t",UB_ALWAYS,"wait %d",i);step(0,0);
  if(fx.job_count&&!job()->done){if(job()->spec.op_count==2)done(job(),rot_ok,2,5,0);else{CHECK(rotated_gen==5||strcmp(job()->stick[0],"/mnt/usb/sub/ub820_submenu.log"));done(job(),ok,1,5,0);unlink(job()->ram[0]);}}}
 CHECK(rotated_gen==5);
 ub_log("t",UB_ALWAYS,"after");{unsigned before=fx.job_count;for(int i=0;i<SAVE_RETRY+SAVE_PAUSE+2&&fx.job_count==before;i++)step(0,0);}
 CHECK(job()->spec.op_count==1&&!strcmp(job()->stick[0],"/mnt/usb/sub/ub820_submenu.log"));
 done(job(),ok,1,5,0);unlink(job()->ram[0]);
 /* writes not enabled on this firmware: nothing submitted, said once */
 {unsigned said=count(log_text(),"is saved to sub/ub820_submenu.log continuously");
  fx_reset();save=SAVE_ALWAYS;fx.write_enabled=0;fx.status.media_gen=4;start(&ub_module_log);
  for(int i=0;i<3*SAVE_PAUSE;i++)step(0,0);
  CHECK(!fx.job_count&&count(log_text(),"Log kept in RAM only: saving to USB is not enabled for this firmware")==1);
  /* no "saved continuously" line while the gate is closed */
  CHECK(count(log_text(),"is saved to sub/ub820_submenu.log continuously")==said&&!strstr(fx.act_note[UB_SYS_A_LOG_SAVE],"automatically"));}
 save=SAVE_MENU;
}
/* Kernel lines are urgent on whole words only. */
static void test_urgent_words(void){
 CHECK(!kernel_urgent("usb 1-1: DEBUG: port reset",6));CHECK(!kernel_urgent("no room left in queue",6));
 CHECK(!kernel_urgent("boomerang",6));
 CHECK(kernel_urgent("BUG: scheduling while atomic",6));CHECK(kernel_urgent("apl invoked oom-killer: gfp_mask=0x0",6));
 CHECK(kernel_urgent("Out of memory: Kill process 12",6));CHECK(kernel_urgent("[ 1.0] Oops: 17 [#1]",6));
 CHECK(kernel_urgent("anything",3));
}
/* A full process table ends a lookup instead of probing forever. */
static void test_tables(void){
 static struct diag_proc full[DIAG_PROCS];static struct diag_thread tfull[DIAG_THREADS];
 alarm(10);
 for(int i=0;i<DIAG_PROCS;i++)full[i].pid=i+1;
 for(int i=0;i<DIAG_THREADS;i++)tfull[i].tid=i+1;
 CHECK(!proc_find(full,DIAG_PROCS+7));CHECK(!proc_add(full,DIAG_PROCS+7));CHECK(proc_find(full,5)==&full[5-1]);
 CHECK(!thread_find(tfull,DIAG_THREADS+7));CHECK(!thread_add(tfull,DIAG_THREADS+7));
 alarm(0);
}
/* Module off: nothing of its own to settle (the native EV debug request is the native_events
 * module's state). */
static void test_disabled(void){
 CHECK(ub_module_log.disabled_step==0);
}

/* The owner rotates the RAM log (platform/log): a forked child (BD watcher, DVD guard) appends past
 * the segment limit but never renames; the owner's next line moves the segment to UB_LOG_PREV, and
 * the new segment starts with the owner's identity line with the next segment number. Nothing of
 * the child's lines is lost or cut. */
static void test_rotation(void){
 char line[400];unsigned seg=ub_log_segment();
 memset(line,'x',sizeof line-1);line[sizeof line-1]=0;
 ub_log_identity_set(UB_LOG_IDENTITY "test build 0x00000001 fw unknown engage 0123456789abcdef pid 1");
 {pid_t child=fork();int status;CHECK(child>=0);
  if(!child){for(int i=0;i<1500;i++)ub_log("c",UB_ALWAYS,"%04d %s",i,line);_exit(0);}
  CHECK(waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status));}
 CHECK(ub_log_segment()==seg);
 {struct stat st;CHECK(!stat(UB_LOG_FILE,&st)&&st.st_size>UB_LOG_SEGMENT);}
 ub_log("t",UB_ALWAYS,"after child");
 CHECK(ub_log_segment()==seg+1);
 {char want[160],cur[4096];snprintf(want,sizeof want,"core: " UB_LOG_IDENTITY "test build 0x00000001 fw unknown engage 0123456789abcdef pid 1 seg %u\n",seg+1);
  slurp(UB_LOG_FILE,cur,sizeof cur);CHECK(strstr(cur,want)!=0);CHECK(!strstr(cur," c: "));}
 log_text();
 CHECK(strstr(ram,"c: 0000 xxx")&&strstr(ram,"c: 1499 xxx")&&strstr(ram,"t: after child"));
 {unsigned whole=0;for(const char *p=ram;(p=strstr(p," c: "));p++){const char *e=strchr(p,'\n');if(e&&e-p==(long)(4+5+sizeof line-1))whole++;}
  CHECK(whole==1500);}
 /* the owner's tick rotates too (above the limit), and does nothing below it */
 {struct stat st;seg=ub_log_segment();ub_log_tick();CHECK(ub_log_segment()==seg);
  for(int i=0;i<1400;i++)ub_log("t",UB_ALWAYS,"%04d %s",i,line);
  CHECK(ub_log_segment()==seg+1);CHECK(!stat(UB_LOG_FILE,&st)&&st.st_size<UB_LOG_SEGMENT);}
}
/* LG3: the heartbeat: one line a minute whatever the level, with the store, bdplay and the sessions;
 * a late tick moves the next one (never two within a minute). */
static void test_heartbeat(void){
 unsigned before,lines;
 alive_start=0;fake_bdplay=0;ub_log_level=UB_ALWAYS;
 alive_step(0,0);
 before=count(log_text(),"core: alive up ");
 for(int i=0;i<600;i++){now_add(1000);alive_step(0,0);}
 lines=count(log_text(),"core: alive up ")-before;CHECK(lines==10);
 CHECK(strstr(ram,"core: alive up 60 s, store verified gen 4, bdplay none, sessions 2\n"));
 fake_bdplay=4321;now_add(150000);alive_step(0,0);now_add(1000);alive_step(0,0);
 CHECK(count(log_text(),"core: alive up ")-before==11);CHECK(strstr(ram,"bdplay 4321, sessions 2\n"));
 for(int i=0;i<58;i++){now_add(1000);alive_step(0,0);}
 CHECK(count(log_text(),"core: alive up ")-before==11);
 now_add(1000);alive_step(0,0);
 CHECK(count(log_text(),"core: alive up ")-before==12);
 ub_log_level=UB_INFO;
}
/* LG4, save=always: a rotated segment of the size the saved one had is a change, (ino, size). */
static void test_rotated_same_size(void){
 const uint8_t rot_ok[2]={UB_UFS_DONE,UB_UFS_DONE},ok[1]={UB_UFS_DONE};struct stat st;
 fx_reset();save=SAVE_ALWAYS;fx.write_enabled=1;fx.status.media_gen=9;fx.status.media_state=UB_STORE_M_VERIFIED;
 start(&ub_module_log);
 CHECK(fx.job_count==1&&job()->spec.op_count==2);done(job(),rot_ok,2,9,0);step(0,0);
 CHECK(fx.job_count==2&&job()->spec.op_count==1);done(job(),ok,1,9,0);unlink(job()->ram[0]);
 for(int i=0;i<SAVE_PAUSE+1;i++)step(0,0);
 CHECK(fx.job_count==2);                                  /* nothing changed: nothing saved */
 CHECK(!stat(UB_LOG_FILE,&st));
 /* the segment is rotated, and the next one has exactly its size */
 CHECK(!rename(UB_LOG_FILE,UB_LOG_PREV));
 {int fd=open(UB_LOG_FILE,O_WRONLY|O_CREAT|O_TRUNC,0600);char b[4096];long long left=st.st_size;memset(b,'y',sizeof b);
  while(left>0){size_t n=left<(long long)sizeof b?(size_t)left:sizeof b;if(write(fd,b,n)!=(ssize_t)n)break;left-=(long long)n;}
  close(fd);}
 {struct stat now;CHECK(!stat(UB_LOG_FILE,&now)&&now.st_size==st.st_size&&now.st_ino!=st.st_ino);}
 for(int i=0;i<SAVE_PAUSE+1;i++)step(0,0);
 CHECK(fx.job_count==3&&job()->spec.op_count==1&&!strcmp(job()->stick[0],"/mnt/usb/sub/ub820_submenu.log"));
 done(job(),ok,1,9,0);unlink(job()->ram[0]);
 for(int i=0;i<SAVE_PAUSE+1;i++)step(0,0);
 CHECK(fx.job_count==3);
 /* a writer that opened the predecessor before the rename appends there: also a change */
 {int fd=open(UB_LOG_PREV,O_WRONLY|O_APPEND);CHECK(fd>=0&&write(fd,"late"+0,4)==4);if(fd>=0)close(fd);}
 for(int i=0;i<SAVE_PAUSE+1;i++)step(0,0);
 CHECK(fx.job_count==4&&job()->spec.op_count==1);
 done(job(),ok,1,9,0);unlink(job()->ram[0]);
 save=SAVE_MENU;
}

static void test_crash(void){
 static unsigned char core[300000];
 static const char maps_text[]="00008000-0000c000 r-xp 00000000 1f:06 123 /usr/dtvrec/bin/apl_test\n"
  "2a340000-2a3a0000 r-xp 00000000 1f:06 5   /usr/dtvrec/lib/libnavi_api.so\n"
  "2a3a0000-2a3b0000 rw-p 00060000 1f:06 5   /usr/dtvrec/lib/libnavi_api.so\n"
  "be800000-be821000 rw-p 00000000 00:00 0   [stack]\n";
 struct crash_map maps[8];struct crash_info ci;char at[80];unsigned n;size_t len=make_core(core,200000);
 int fds[2],status;pid_t victim,feeder;
 CHECK(crash_need(core,52)==84);CHECK(crash_need(core,84)==len-200000);
 CHECK(!crash_parse(core,len,&ci));
 CHECK(ci.tid==4321);CHECK(ci.signo==11);CHECK(ci.code==1);CHECK(ci.have_addr&&ci.addr==0x10);
 CHECK(ci.reg[15]==0x2a38a6d4);CHECK(ci.reg[0]==0x1000);CHECK(!strcmp(ci.fname,"apl_test"));CHECK(!strcmp(ci.args,"/usr/dtvrec/bin/apl_test -x"));
 core[18]=3;CHECK(crash_parse(core,len,&ci));core[18]=40; /* not ARM */
 n=maps_parse(maps_text,maps,8);CHECK(n==4);
 where(maps,n,0x2a38a6d4,at,sizeof at);CHECK(!strcmp(at,"0x2a38a6d4 libnavi_api.so+0x4a6d4"));
 where(maps,n,0x2a3a0010,at,sizeof at);CHECK(!strcmp(at,"0x2a3a0010 libnavi_api.so+0x60010"));
 where(maps,n,0xbe810000,at,sizeof at);CHECK(!strcmp(at,"0xbe810000 [stack]+0x10000"));
 where(maps,n,0x100,at,sizeof at);CHECK(!strcmp(at,"0x00000100"));
 CHECK(!strcmp(signal_name(11),"SIGSEGV"));CHECK(!strcmp(signal_name(77),"signal 77"));
 /* The whole command, as the kernel runs it: core on stdin, for a process
  * that still exists. */
 victim=fork();if(!victim){pause();_exit(0);}
 if(pipe(fds))return;
 feeder=fork();if(!feeder){close(fds[0]);for(size_t o=0;o<len;){ssize_t w=write(fds[1],core+o,len-o);if(w<=0)_exit(1);o+=(size_t)w;}_exit(0);}
 close(fds[1]);
 {
  int saved=dup(0);char pid[16];char *argv[]={"engage","--core",pid,"11","apl","test",0};
  snprintf(pid,sizeof pid,"%d",victim);unlink(UB_LOG_URGENT);
  dup2(fds[0],0);close(fds[0]);
  CHECK(ub_module_log.command(6,argv)==0);
  alarm(0);
  dup2(saved,0);close(saved);
  argv[1]="--other";CHECK(ub_module_log.command(6,argv)==-1);
 }
 waitpid(feeder,&status,0);CHECK(WIFEXITED(status)&&!WEXITSTATUS(status)); /* the whole core was read */
 kill(victim,SIGKILL);waitpid(victim,0,0);
 log_text();
 {char want[120];snprintf(want,sizeof want,"crash: apl test PID%d crashed: SIGSEGV at address 0x00000010 (code 1), thread '' TID4321",victim);CHECK(strstr(ram,want));}
 CHECK(strstr(ram,"crash:   pc 0x2a38a6d4"));CHECK(strstr(ram,"crash:   r0 00001000 r1 00001001"));CHECK(strstr(ram,"crash:   command: /usr/dtvrec/bin/apl_test -x"));
 CHECK(access(UB_LOG_URGENT,F_OK)==0);unlink(UB_LOG_URGENT);
}

static void test_events(void){
 unsigned char buf[256] __attribute__((aligned(8)));struct nlmsghdr *h=(void *)buf;struct cn_msg *cn;struct proc_event event={0},*ev=&event;int status;char how[64];
 memset(buf,0,sizeof buf);
 h->nlmsg_len=NLMSG_LENGTH(sizeof *cn+sizeof *ev);h->nlmsg_type=NLMSG_DONE;
 cn=NLMSG_DATA(h);cn->id.idx=CN_IDX_PROC;cn->id.val=CN_VAL_PROC;cn->len=sizeof *ev;
 ev->what=PROC_EVENT_EXIT;ev->event_data.exit.process_pid=777;ev->event_data.exit.process_tgid=777;ev->event_data.exit.exit_code=0x8b;
 memcpy(cn->data,ev,sizeof *ev);
 CHECK(netlink_parse(buf,h->nlmsg_len)==1);
 ev->event_data.exit.process_pid=778; /* a thread, not a process */
 memcpy(cn->data,ev,sizeof *ev);
 CHECK(netlink_parse(buf,h->nlmsg_len)==0);
 CHECK(netlink_parse(buf,10)==0);
 CHECK(exit_take(777,&status)&&status==0x8b);CHECK(!exit_take(777,&status));
 exit_text(0x8b,how,sizeof how);CHECK(!strcmp(how,"killed by SIGSEGV (core dumped)"));
 exit_text(0x100,how,sizeof how);CHECK(!strcmp(how,"exit code 1"));
 exit_text(9,how,sizeof how);CHECK(!strcmp(how,"killed by SIGKILL"));
}

static void test_stat_and_kernel(void){
 struct diag_stat s;const char *line="<3>[  12.5] mmc0: timeout";
 CHECK(!stat_parse("123 (a) b (c)) D 45 1 1 0 -1 4194560 10 0 0 0 7 3 0 0 20 0 5 0 999 1048576 100 4294967295 32768 40000 3200000000 3199999000 717344 0 0 0 0 0 0 0 0 17 1 0 0 0 0 0",&s));
 CHECK(!strcmp(s.comm,"a) b (c)"));CHECK(s.state=='D');CHECK(s.ppid==45);CHECK(s.ticks==10);CHECK(s.born==999);CHECK(s.vsize==1048576);CHECK(s.pc==717344);
 CHECK(stat_parse("garbage",&s));
 {char truncated[]="123 (name)";CHECK(stat_parse(truncated,&s));}
 CHECK(kernel_level(&line)==3&&!strcmp(line,"[  12.5] mmc0: timeout"));
 {
  static const char boot[]="<6>[    0.0] Booting Linux\n<4>[    1.0] warning at boot\n<6>[    2.0] usb ready\n";
  static const char later[]="<6>[    0.0] Booting Linux\n<4>[    1.0] warning at boot\n<6>[    2.0] usb ready\n<6>[    3.0] new info\n<7>[    3.1] debug noise\n<3>[    4.0] I/O error\n<6>[    4.5] unfinished";
  static const char wrapped[]="<6>[    9.0] after wrap\n";
  urgent=0;
  CHECK(klog_lines(boot,sizeof boot-1,1)==1);CHECK(strstr(log_text(),"kernel: [    1.0] warning at boot"));CHECK(!strstr(ram,"Booting Linux"));
  CHECK(klog_lines(later,sizeof later-1,0)==2);log_text();
  CHECK(strstr(ram,"kernel: [    3.0] new info"));CHECK(strstr(ram,"kernel: [    4.0] I/O error"));CHECK(!strstr(ram,"debug noise"));CHECK(!strstr(ram,"unfinished"));
  CHECK(urgent==1);CHECK(count(ram,"usb ready")==0);
  CHECK(klog_lines(later,sizeof later-1,0)==0);
  {static const char finished[]="<6>[    0.0] Booting Linux\n<4>[    1.0] warning at boot\n<6>[    2.0] usb ready\n<6>[    3.0] new info\n<7>[    3.1] debug noise\n<3>[    4.0] I/O error\n<6>[    4.5] unfinished line\n";
   CHECK(klog_lines(finished,sizeof finished-1,0)==1);CHECK(strstr(log_text(),"kernel: [    4.5] unfinished line"));}
  CHECK(klog_lines(wrapped,sizeof wrapped-1,0)==1);CHECK(strstr(log_text(),"newest lines follow"));CHECK(strstr(ram,"after wrap"));
 }
}

/* CPU ticks (utime+stime) of a process, from /proc/<pid>/stat; 0 when gone. */
static unsigned long cpu_ticks(int pid){
 char path[64],buf[512];snprintf(path,sizeof path,"/proc/%d/stat",pid);
 int fd=open(path,O_RDONLY);ssize_t n=fd>=0?read(fd,buf,sizeof buf-1):-1;if(fd>=0)close(fd);
 if(n<=0)return 0;
 buf[n]=0;char *r=strrchr(buf,')');unsigned long u=0,st=0;
 if(!r||sscanf(r+2,"%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu",&u,&st)!=2)return 0;
 return u+st;
}
/* Processes of this test named comm (the scan sees the same set: isolated_proc_next). */
static unsigned named(const char *comm){
 DIR *d=opendir("/proc");struct dirent *e;unsigned n=0;
 while(d&&(e=readdir(d))){
  char path[64],c[32];int pid=atoi(e->d_name);if(pid<=0)continue;
  snprintf(path,sizeof path,"/proc/%d/comm",pid);int fd=open(path,O_RDONLY);ssize_t k=fd>=0?read(fd,c,sizeof c-1):-1;if(fd>=0)close(fd);
  if(k<=0)continue;
  c[k]=0;c[strcspn(c,"\n")]=0;if(!strcmp(c,comm))n++;
 }
 if(d)closedir(d);
 return n;
}
/* A process spinning on the CPU (not our child: diagnostics ignore the
 * helper's own children) is reported once it has been busy long enough, and
 * its end is noticed. Each scan is given, as the time since the last one, the
 * CPU time the spinner had in it: on a loaded machine a spinner gets less than
 * a whole CPU of wall time (its share), and the 90% rule under test would then
 * see an idle machine's spinner as not busy. The spinner runs at least half a
 * second of CPU between scans (bounded wait, 30 s). */
static void test_busy(void){
 int fds[2],spinner=0;pid_t middle;char want[96];
 if(pipe(fds))return;
 hz=sysconf(_SC_CLK_TCK);
 diag_scans=0;diag_scan(0);
 middle=fork();
 if(!middle){pid_t g=fork();if(!g){for(volatile unsigned long i=0;;i++){}}if(write(fds[1],&g,sizeof g)<0){}_exit(0);}
 waitpid(middle,0,0);if(read(fds[0],&spinner,sizeof spinner)!=sizeof spinner){CHECK(0);return;}
 {unsigned long last=cpu_ticks(spinner);
  for(int i=0;i<DIAG_BUSY_SECONDS+2;i++){
   unsigned long now=last;unsigned long long until=now_ms()+30000;
   while((now=cpu_ticks(spinner))<last+(unsigned long)hz/2&&now_ms()<until){struct timespec t={0,20000000};nanosleep(&t,0);}
   diag_scan((now-last)*1000ULL/(unsigned long long)hz);last=now;
  }}
 snprintf(want,sizeof want,"PID%d started",spinner);CHECK(strstr(log_text(),want));
 snprintf(want,sizeof want,"PID%d thread",spinner);CHECK(strstr(ram,want));CHECK(strstr(ram,"has used a whole CPU for 2 s"));
 /* ended: gone from /proc (its parent is gone, the reaper collects it), bounded */
 kill(spinner,SIGKILL);
 for(unsigned long long until=now_ms()+10000;!kill(spinner,0)&&now_ms()<until;){struct timespec t={0,5000000};nanosleep(&t,0);}
 diag_scan(1000);
 snprintf(want,sizeof want,"PID%d ended after",spinner);CHECK(strstr(log_text(),want));
 snapshot(60000);CHECK(strstr(log_text(),"processes"));CHECK(strstr(ram,"CPU in the last 60 s:"));
}

/* A program starting itself over and over shows as one "runaway" line and a
 * summary instead of a line per process. */
__attribute__((noreturn)) static void chain(int depth){
 prctl(PR_SET_NAME,"chainproc");prctl(PR_SET_PDEATHSIG,SIGKILL);
 if(depth<14){struct timespec ms={0,1000000};nanosleep(&ms,0);if(!fork())chain(depth+1);}
 for(;;)pause();
}
static void test_chain(void){
 struct timespec second={1,0};pid_t top=fork();
 if(!top){prctl(PR_SET_PDEATHSIG,SIGKILL);if(!fork())chain(1);for(;;)pause();}
 /* the whole chain exists before the first scan (a loaded machine needs longer
  * than a second for 14 starts), so the second scan announces all of it */
 for(unsigned long long until=now_ms()+10000;named("chainproc")<14&&now_ms()<until;){struct timespec t={0,5000000};nanosleep(&t,0);}
 CHECK(named("chainproc")==14);
 diag_scan(1000);nanosleep(&second,0);diag_scan(1000);
 log_text();
 CHECK(strstr(ram,"runaway: a chain of 14 'chainproc' processes, each started by the one before"));
 CHECK(strstr(ram,"... and 6 more processes started in the last second (chainproc x6)"));
 CHECK(count(ram,"diag: chainproc PID")==8);
 kill(top,SIGKILL);waitpid(top,0,0);
}

int main(void){
 mkdir("/tmp/.ub820",0700);mkdir("/tmp/.ub820/store",0700);mkdir(UB_STORE_JOB_DIR,0700);   /* the store's job directory: the jobs' sources */
 {FILE *f=fopen(UB_LOG_BOOT_ID,"w");if(!f)return 1;fputs("12345678-1234-1234-1234-123456789abc\n",f);fclose(f);}
 ub_log_open();
 ub_log_level=UB_ALWAYS;ub_log("t",UB_INFO,"hidden info");ub_log("t",UB_ALWAYS,"kept error");
 start(&ub_module_log); /* level=info, save=menu, diagnostics=0 by default */
 ub_log("t",UB_INFO,"visible info");ub_log("t",UB_DEBUG,"hidden debug");
 log_text();
 CHECK(!strstr(ram,"hidden info"));CHECK(strstr(ram,"kept error"));CHECK(strstr(ram,"visible info"));CHECK(!strstr(ram,"hidden debug"));
 CHECK(!strstr(ram,"diag:"));
 test_saving();
 /* Mount table: listed on the first call, silent while unchanged. */
 mount_step(0,0);log_text();
 {unsigned listed=count(ram,"log: mount: ");CHECK(listed>0);mount_step(0,0);log_text();CHECK(count(ram,"log: mount: ")==listed);CHECK(!strstr(ram,"mounted: "));}
 test_continuous();
 test_urgent_words();
 test_tables();
 test_disabled();
 test_crash();
 test_events();
 test_stat_and_kernel();
 test_busy();
 test_unreadable_pid();
 test_chain();
 test_rotated_same_size();
 test_heartbeat();
 test_rotation();
 printf("%s (%d failures)\n",failures?"log_test FAILED":"log_test passed",failures);
 return failures!=0;
}
