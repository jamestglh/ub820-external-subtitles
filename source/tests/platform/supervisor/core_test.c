/* Host test of the supervisor (platform/): config, process tracking, hash gate, circuit breaker.
 * Fake modules run against forked children named "fake_ui", whose
 * /proc/<pid>/exe is this test binary. Built by tests/run_tests.py. */
#define _GNU_SOURCE
#include "platform/supervisor/ub.h"
#include "platform/os/sys.h"
#include "platform/delivery/premain.h"
#include "platform/delivery/native_wait.h"
#include "platform/bus/blob.h"
#include "generated/build_info.h"
#include <unistd.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <dirent.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#c);failures++;}}while(0)
static char self_sha[65];

/* Options for the config test, under the ids the legacy keys map to. */
static int font=122,position=-8,usb=1,level=1,count=3;
static const char *const levels[]={"errors","info","debug",0};
static const struct ub_option ext_options[]={{"font_percent",90,150,&font,0,0},{"position",-10,10,&position,0,0},{0,0,0,0,0,0}};
static const struct ub_option log_options[]={{"save",0,2,&usb,0,0},{"level",0,2,&level,levels,0},{"count",0,9,&count,0,0},{0,0,0,0,0,0}};

static int steps[4];
static int clock_steps;
static int enabled_starts,disabled_starts,disabled_calls,enabled_disabled_calls;
static int disabled_part_calls,disabled_pending,disabled_completed;
static void enabled_start(struct ub_module *m){CHECK(m->enabled);enabled_starts++;}
static void forbidden_disabled_start(struct ub_module *m){(void)m;disabled_starts++;}
static void disabled_part(struct ub_part *p,struct ub_target *t){(void)p;(void)t;disabled_part_calls++;}
static void disabled_housekeeping(struct ub_module *m){
 if(m->enabled){enabled_disabled_calls++;return;}
 disabled_calls++;
 if(disabled_calls==1){disabled_pending=1;return;}
 if(disabled_pending){disabled_pending=0;disabled_completed++;}
}
static void step_a(struct ub_part *p,struct ub_target *t){steps[0]++;if(!t->state[0]++)ub_changed(p);}
static void step_b(struct ub_part *p,struct ub_target *t){steps[1]++;if(t->state[0]++==1)ub_changed(p);}
static void step_c(struct ub_part *p,struct ub_target *t){(void)p;(void)t;steps[2]++;}
static void step_d(struct ub_part *p,struct ub_target *t){steps[3]++;if(!t->state[0]++)ub_changed(p);}
static void clock_step(struct ub_part *p,struct ub_target *t){clock_steps++;if(!t->state[0]++)ub_changed(p);}
static void prepare_defer(struct ub_part *p,struct ub_target *t){
 (void)p;if(!t->state[0]++)t->retry=1;else t->failed=1;
}
static void prepare_fail(struct ub_part *p,struct ub_target *t){(void)p;t->failed=1;}
static const struct ub_payload_variant fixture_variant={.firmware="1.82",.sha256=self_sha};
static const struct ub_payload fixture_payload={.process="fake_ui",.sha256=self_sha,.variants=&fixture_variant,.variant_count=1};

static struct ub_part ext_parts[]={
 {"a","fake_ui",self_sha,0,1,0,step_a,{0},0,0,0},
 {"b","fake_ui",self_sha,0,1,0,step_b,{0},0,0,0},
 {"c","fake_ui","0000000000000000000000000000000000000000000000000000000000000000",0,1,0,step_c,{0},0,0,0},
};
static struct ub_part plain_parts[]={
 {"d","fake_ui",self_sha,0,0,0,step_d,{0},0,0,0},
 {"defer","fake_ui",self_sha,&fixture_payload,0,prepare_defer,0,{0},0,0,0},
 {"refuse","fake_ui",self_sha,&fixture_payload,0,prepare_fail,0,{0},0,0,0},
};
static struct ub_part disabled_parts[]={{"disabled",0,0,0,0,0,disabled_part,{0},0,0,0}};
/* Same lifecycle policy as the per-disc precise clock; the real module's
 * descriptor is checked by subtitle_startup_test. */
static struct ub_part clock_parts[]={{"per-disc clock","fake_clock",self_sha,0,0,0,clock_step,{0},0,0,0}};
static struct ub_module ext={"external_subtitles","test",1,ext_options,enabled_start,ext_parts,3,0,0,0,0,0};
static struct ub_module logm={"log","test",1,log_options,0,0,0,0,0,0,0,0};
static struct ub_module plain={"plain","test",1,0,0,plain_parts,3,0,disabled_housekeeping,0,0,0};
static struct ub_module off={"other","test",1,0,forbidden_disabled_start,disabled_parts,1,0,disabled_housekeeping,0,0,0};
static struct ub_module clockm={"clock","test",1,0,0,clock_parts,1,0,0,0,0,0};
/* Hook sites of a process that already carries changed code (an earlier
 * helper run): refused once, before any stop and before prepare. */
#define SITE 0x13000000u
static const unsigned char stock_site[4]={0x2d,0xe9,0xf0,0x41},hooked_site[4]={0xdf,0xf8,0x00,0xf0};
static const struct ub_hook_spec site_hook={SITE,4,"r","o",stock_site,stock_site,0};
static const struct ub_payload_variant site_variant={.firmware="1.82",.sha256=self_sha,.hooks=&site_hook,.hook_count=1};
static const struct ub_payload site_payload={.process="fake_hooked",.sha256=self_sha,.variants=&site_variant,.variant_count=1};
static int site_prepares;
static void prepare_count(struct ub_part *p,struct ub_target *t){(void)p;(void)t;site_prepares++;}
static struct ub_part site_parts[]={{"engine","fake_hooked",self_sha,&site_payload,1,prepare_count,0,{0},0,0,0}};
static struct ub_module sitem={"sites","test",1,0,0,site_parts,1,0,0,0,0,0};
/* A pre-main part (M1): adopted from the loader's receipt, never installed. */
static const struct ub_payload premain_payload={.process="fake_pm",.sha256=self_sha,.variants=&site_variant,.variant_count=1,.name="test_pm",.premain=1};
static int premain_prepares;
static void premain_prepare(struct ub_part *p,struct ub_target *t){(void)p;(void)t;premain_prepares++;}
static struct ub_part premain_parts[]={{"clock","fake_pm",self_sha,&premain_payload,0,premain_prepare,0,{0},0,0,0}};
static struct ub_module premainm={"premain","test",1,0,0,premain_parts,1,0,0,0,0,0};
/* M5: three stop payloads of one process; one transaction, a late part held
 * up to the wait, then alone. The transaction is the test's own. */
extern int (*ub_core_install_batch)(int,const struct ub_payload *const *,unsigned,int *);
static const struct ub_payload_variant batch_variant={.firmware="1.82",.sha256=self_sha};
static const struct ub_payload batch_payload[3]={{.process="fake_batch",.sha256=self_sha,.variants=&batch_variant,.variant_count=1,.name="b0"},
 {.process="fake_batch",.sha256=self_sha,.variants=&batch_variant,.variant_count=1,.name="b1"},
 {.process="fake_batch",.sha256=self_sha,.variants=&batch_variant,.variant_count=1,.name="b2"}};
/* The bus directories (platform/bus/setup.h): each a directory of this euid with mode 0700. */
static int bus_dirs_ready(void){
 static const char *const d[3]={UB_BUS_ROOT,UB_BUS_RUN_DIR,UB_BUS_BLOB_DIR};struct stat st;
 for(unsigned i=0;i<3;i++)if(lstat(d[i],&st)||!S_ISDIR(st.st_mode)||(st.st_mode&07777)!=0700||st.st_uid!=geteuid())return 0;
 return 1;
}
static int install_without_bus_dirs;   /* an install was attempted while the bus directories were missing */
static int batch_calls,batch_sizes[8],batch_late,batch_rc[3];
static int fake_batch(int pid,const struct ub_payload *const *p,unsigned n,int *rc){
 int ok=0;(void)pid;if(batch_calls<8)batch_sizes[batch_calls]=(int)n;batch_calls++;
 if(!bus_dirs_ready())install_without_bus_dirs++;
 for(unsigned i=0;i<n;i++){rc[i]=batch_rc[p[i]-batch_payload];ok+=!rc[i];}
 return ok;
}
static void late_prepare(struct ub_part *p,struct ub_target *t){(void)p;if(batch_late>0){batch_late--;t->retry=1;}}
static struct ub_part batch_parts[]={
 {"b0","fake_batch",self_sha,&batch_payload[0],0,0,0,{0},0,0,0},
 {"b1","fake_batch",self_sha,&batch_payload[1],0,0,0,{0},0,0,0},
 {"b2","fake_batch",self_sha,&batch_payload[2],0,late_prepare,0,{0},0,0,0}};
static struct ub_module batchm={"batch","test",1,0,0,batch_parts,3,0,0,0,0,0};
struct ub_module *const ub_modules[]={&logm,&ext,&plain,&off,&clockm,&sitem,&premainm,&batchm,0};
int ub_core_lock(const char *path);
int ub_core_enter(const char *path);
int ub_core_detach(unsigned *closed,unsigned *evk);
/* Lines of the RAM log that contain `text`. */
static unsigned log_count(const char *text){
 static char buf[1<<17];unsigned count=0;char *p,*line;
 int in=open(UB_LOG_FILE,O_RDONLY);ssize_t n=in>=0?read(in,buf,sizeof buf-1):-1;if(in>=0)close(in);
 buf[n>0?n:0]=0;
 for(line=buf;line&&*line;line=p?p+1:0){p=strchr(line,'\n');if(p)*p=0;if(strstr(line,text))count++;if(p)*p='\n';}
 return count;
}

/* A child the core finds by its name: returned once /proc shows that name
 * (not after a fixed time, which a loaded machine can outlast; bounded, 10 s). */
static int has_name(int pid,const char *name){
 char p[64],b[32];snprintf(p,sizeof p,"/proc/%d/comm",pid);int fd=open(p,O_RDONLY);
 ssize_t n=fd>=0?read(fd,b,sizeof b-1):-1;if(fd>=0)close(fd);
 if(n<=0)return 0;
 b[n]=0;b[strcspn(b,"\n")]=0;return !strcmp(b,name);
}
static int named_child(const char *name){
 pid_t pid=fork();
 if(!pid){prctl(PR_SET_NAME,name);for(;;)pause();}
 for(unsigned long long until=ub_now_ms()+10000;pid>0&&!has_name(pid,name)&&ub_now_ms()<until;)usleep(1000);
 return pid;
}
static int child(void){return named_child("fake_ui");}
/* A child as the loader leaves it: a receipt with its CLOEXEC lease (fd >= 64)
 * for unit test_pm in status, or none. */
static int premain_child(const char *status){
 int ready[2];char c;pid_t pid;
 if(pipe(ready))return -1;
 pid=fork();
 if(!pid){
  close(ready[0]);prctl(PR_SET_NAME,"fake_pm");
  if(status){
   char st[4096],path[160];unsigned long long born;int fd,high;
   born=ub_native_wait_read("/proc/self/stat",st,sizeof st)>0?ub_native_wait_birth(st):0;
   snprintf(path,sizeof path,UB_PREMAIN_DIR "/r/%d",(int)getpid());
   fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);high=fcntl(fd,F_DUPFD_CLOEXEC,64);close(fd);
   dprintf(high,"UBR1 %d %llu %d gen=1 threads=1 us=1 write=mem shield=0 unit=test_pm:%s:40100000:1:1:4000:40200000\n",(int)getpid(),born,high,status);
  }
  if(write(ready[1],"1",1)!=1)_exit(2);
  for(;;)pause();
 }
 close(ready[1]);if(read(ready[0],&c,1)!=1)c=0;close(ready[0]);
 return pid;
}
static int log_has(const char *text){
 /* the newest 64 KiB: the debug-level log outgrows one buffer */
 static char buf[65536];FILE *f=fopen(UB_LOG_FILE,"r");size_t n=0;
 if(f){if(!fseek(f,0,SEEK_END)&&ftell(f)>(long)sizeof buf-1)fseek(f,-(long)(sizeof buf-1),SEEK_END);else rewind(f);n=fread(buf,1,sizeof buf-1,f);fclose(f);}
 buf[n]=0;return strstr(buf,text)!=0;
}
static void stop(int pid){kill(pid,SIGKILL);waitpid(pid,0,0);}
/* A ready handshake avoids timing assumptions; EOF requests an ordinary
 * successful exit, just as ending a disc session ends its player process. */
static int clock_child(int *finish){
 int ready[2],command[2];char value;pid_t pid;
 if(pipe(ready)||pipe(command))return -1;
 pid=fork();
 if(!pid){
  close(ready[0]);close(command[1]);prctl(PR_SET_NAME,"fake_clock");
  if(write(ready[1],"1",1)!=1)_exit(2);
  close(ready[1]);
  _exit(read(command[0],&value,1)==0?0:3);
 }
 close(ready[1]);close(command[0]);
 CHECK(pid>0);CHECK(read(ready[0],&value,1)==1);close(ready[0]);
 *finish=command[1];return pid;
}
static void clock_finish(int pid,int finish){
 int status;close(finish);CHECK(waitpid(pid,&status,0)==pid);
 CHECK(WIFEXITED(status)&&WEXITSTATUS(status)==0);
}
static int wait_state(int pid,char want){
 for(unsigned long long until=ub_now_ms()+10000;ub_now_ms()<until;){
  char p[64],b[512];snprintf(p,sizeof p,"/proc/%d/stat",pid);FILE *f=fopen(p,"r");
  size_t n=f?fread(b,1,sizeof b-1,f):0;if(f)fclose(f);b[n]=0;
  char *q=strrchr(b,')');if(q&&q[1]==' '&&q[2]==want)return 1;
  usleep(5000);
 }
 return 0;
}
/* A "fake_clock" whose main thread exits while a second thread keeps the
 * process running. */
static void *forever(void *unused){(void)unused;for(;;)pause();return 0;}
static int threaded_leader(void){
 pid_t pid=fork();
 if(!pid){pthread_t t;prctl(PR_SET_NAME,"fake_clock");if(pthread_create(&t,0,forever,0))_exit(2);pthread_exit(0);}
 return pid;
}
/* engage's loop (the store and engage.sock), counted (tests/platform/supervisor/engage_stub.c; the
 * loop itself: engage_bus_test). */
extern unsigned ub_engage_stub_opened;
static void write_file(const char *path,const char *text){FILE *f=fopen(path,"w");fputs(text,f);fclose(f);}

int main(void){
 int pid,finish;
 if(ub_hash_file("/proc/self/exe",self_sha)){puts("cannot hash self");return 1;}
 /* Config: legacy keys first, modules.cfg wins; names, ranges, unknown keys. */
 write_file(UB_CONFIG_DIR "/disc_style.cfg","font_percent=130\nposition=-5 # comment\nusb_log=0\nnative_options=1\n");
 /* A 255-character comment line fills the parser's buffer; its remainder
  * "count=9" must not be read as a setting of its own. */
 {char cfg[1024],comment[256];memset(comment,'x',sizeof comment);comment[0]='#';comment[1]=' ';comment[255]=0;
  snprintf(cfg,sizeof cfg,"# test\n[external_subtitles]\nposition=-3\nfont_percent=500\n[log]\nlevel=debug\ncount=7\n%scount=9\nbogus=1\n[other]\nenabled=0\n[missing]\nenabled=1\n",comment);
  write_file(UB_CONFIG_DIR "/modules.cfg",cfg);}
 ub_log_open();
 signal(SIGCHLD,SIG_IGN);sigset_t blocked;sigemptyset(&blocked);sigaddset(&blocked,SIGCHLD);sigprocmask(SIG_BLOCK,&blocked,0);
 /* engage's start creates the bus directories before any payload is installed */
 rmdir(UB_BUS_BLOB_DIR);rmdir(UB_BUS_RUN_DIR);rmdir(UB_BUS_ROOT);CHECK(!bus_dirs_ready());
 ub_core_start();
 CHECK(bus_dirs_ready());
 /* the identity line first: version, build id, firmware, engage's hash, pid, segment */
 {char want[200];snprintf(want,sizeof want," core: UB820 Helper %s build 0x%08x fw unknown engage %.16s pid %d seg 0",UB_HELPER_VERSION,(unsigned)UB_BUILD_ID,self_sha,(int)getpid());
  CHECK(log_count(want)==1);CHECK(!log_count("QoL helper starting"));}
 /* engage's loop (the store, engage.sock) is opened once, at the start, before the configuration */
 CHECK(ub_engage_stub_opened==1);
 struct sigaction disposition;sigaction(SIGCHLD,0,&disposition);CHECK(disposition.sa_handler==SIG_DFL);
 sigset_t current;sigprocmask(SIG_SETMASK,0,&current);CHECK(!sigismember(&current,SIGCHLD));
 CHECK(font==130);CHECK(position==-3);CHECK(usb==0);CHECK(level==2);CHECK(count==7);CHECK(!off.enabled);CHECK(ext.enabled);
 CHECK(ub_module_enabled("plain"));CHECK(!ub_module_enabled("other"));CHECK(!ub_module_enabled("missing"));
 /* Disabled housekeeping runs after configuration, without starting its
  * feature or parts. Enabled modules retain their normal lifecycle. */
 CHECK(enabled_starts==1);CHECK(!disabled_starts);CHECK(!disabled_part_calls);
 CHECK(disabled_calls==1&&disabled_pending&&!disabled_completed);CHECK(!enabled_disabled_calls);

 /* First instance: a then b change it; c's hash does not match. */
 pid=child();
 for(int i=0;i<3;i++)ub_core_tick();
 CHECK(steps[0]==3);CHECK(steps[1]==3);CHECK(steps[2]==0);CHECK(steps[3]==3);
 CHECK(disabled_calls==4&&disabled_completed==1&&!disabled_pending);
 CHECK(!disabled_starts&&!disabled_part_calls&&!enabled_disabled_calls&&enabled_starts==1);
 CHECK(ext_parts[2].target.verified==-1);
 CHECK(plain_parts[1].target.state[0]==2&&plain_parts[1].target.failed);
 CHECK(!plain_parts[1].target.attempts&&!plain_parts[1].target.installed);
 CHECK(plain_parts[2].target.failed&&!plain_parts[2].target.attempts&&!plain_parts[2].target.installed);
 CHECK(ext_parts[0].target.changed&&ext_parts[1].target.changed>ext_parts[0].target.changed);
 CHECK(ub_settled("fake_ui"));
 stop(pid);ub_core_tick();
 /* b changed it last, so b is switched off; a and the unguarded d stay. */
 CHECK(ext_parts[1].tripped);CHECK(!ext_parts[0].tripped);CHECK(!plain_parts[0].tripped);
 /* The end and the breaker's choice are separate log lines. */
 {char want[96];snprintf(want,sizeof want,"fake_ui PID%d ended (no longer running)",pid);CHECK(log_has(want));}
 CHECK(log_has("circuit breaker: part 'b' made the latest guarded change"));

 /* Second instance: fresh state for a, nothing for b; a is next in line. */
 pid=child();
 for(int i=0;i<2;i++)ub_core_tick();
 CHECK(steps[0]==5);CHECK(steps[1]==3);CHECK(ext_parts[0].target.state[0]==2);
 stop(pid);ub_core_tick();
 CHECK(ext_parts[0].tripped);CHECK(!plain_parts[0].tripped);

 /* Third instance: only the unguarded part still runs. */
 pid=child();ub_core_tick();
 CHECK(steps[0]==5);CHECK(steps[3]==6); /* d: 3 + 2 + 1 ticks */
 stop(pid);ub_core_tick();
 CHECK(!plain_parts[0].tripped); /* unguarded parts are never blamed */
 CHECK(disabled_completed==1&&!disabled_pending); /* finite cleanup stays finished */
 CHECK(!disabled_starts&&!disabled_part_calls&&!enabled_disabled_calls&&enabled_starts==1);

 /* An ordinary disc-process exit resets its instance without disabling the
  * unguarded clock. The next disc gets freshly verified state and runs. */
 pid=clock_child(&finish);CHECK(pid>0);
 ub_core_tick();ub_core_tick();
 CHECK(clock_steps==2&&clock_parts[0].target.pid==pid);
 CHECK(clock_parts[0].target.verified==1&&clock_parts[0].target.state[0]==2);
 CHECK(clock_parts[0].target.changed&&!clock_parts[0].tripped);
 clock_finish(pid,finish);ub_core_tick();
 CHECK(!clock_parts[0].target.pid&&!clock_parts[0].tripped);
 pid=clock_child(&finish);CHECK(pid>0);ub_core_tick();
 CHECK(clock_steps==3&&clock_parts[0].target.pid==pid);
 CHECK(clock_parts[0].target.verified==1&&clock_parts[0].target.state[0]==1);
 CHECK(clock_parts[0].target.changed&&!clock_parts[0].tripped);
 clock_finish(pid,finish);ub_core_tick();
 CHECK(!clock_parts[0].target.pid&&!clock_parts[0].tripped);

 /* A finished instance its parent has not reaped yet (a zombie) counts as
  * ended and never shadows the next instance; a leader whose main thread
  * alone has exited (also shown as Z) still runs. */
 {int old=clock_child(&finish),next,next_finish;CHECK(old>0);
  ub_core_tick();CHECK(clock_parts[0].target.pid==old);
  close(finish);CHECK(wait_state(old,'Z'));
  ub_core_tick();CHECK(!clock_parts[0].target.pid&&!clock_parts[0].tripped);
  next=clock_child(&next_finish);CHECK(next>0);
  ub_core_tick();CHECK(clock_parts[0].target.pid==next); /* the zombie is still listed */
  {int status;CHECK(waitpid(old,&status,0)==old);}
  clock_finish(next,next_finish);ub_core_tick();CHECK(!clock_parts[0].target.pid);
  int leader=threaded_leader();CHECK(leader>0&&wait_state(leader,'Z'));
  for(int i=0;i<3;i++)ub_core_tick();
  CHECK(clock_parts[0].target.pid==leader);
  stop(leader);ub_core_tick();CHECK(!clock_parts[0].target.pid&&!clock_parts[0].tripped);}

 /* Already hooked (not stock): one refusal, no prepare, no retries. */
 {unsigned char *site=mmap((void *)(uintptr_t)SITE,4096,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);CHECK(site==(void *)(uintptr_t)SITE);
  memcpy(site,hooked_site,4);pid=named_child("fake_hooked");
  for(int i=0;i<4;i++)ub_core_tick();
  CHECK(site_parts[0].target.pid==pid&&site_parts[0].target.failed);CHECK(!site_parts[0].target.attempts&&!site_parts[0].target.installed);
  CHECK(!site_prepares);CHECK(log_has("already has changed code (hook-sites: 13000000 is not stock code)"));
  stop(pid);ub_core_tick();
  /* Stock code: prepare runs and installation is attempted (this fixture has
   * no payload image, so the attempt fails and is retried). */
  memcpy(site,stock_site,4);pid=named_child("fake_hooked");ub_core_tick();
  CHECK(site_prepares==1);CHECK(site_parts[0].target.attempts==1&&!site_parts[0].target.failed);
  stop(pid);ub_core_tick();munmap(site,4096);}

 /* M5: all three ready: one transaction for the process */
 {int (*real)(int,const struct ub_payload *const *,unsigned,int *)=ub_core_install_batch;ub_core_install_batch=fake_batch;
  pid=named_child("fake_batch");ub_core_tick();
  CHECK(batch_calls==1&&batch_sizes[0]==3);CHECK(!install_without_bus_dirs);for(int i=0;i<3;i++)CHECK(batch_parts[i].target.installed);
  CHECK(log_has("one transaction for 3 part(s) (b0:ok, b1:ok, b2:ok)"));stop(pid);ub_core_tick();
  /* one part not ready: the others wait for it (UB_BATCH_WAIT_MS), then go
   * without it; it follows alone */
  batch_calls=0;batch_late=1000;pid=named_child("fake_batch");ub_core_tick();CHECK(batch_calls==0);
  usleep(UB_BATCH_WAIT_MS*1000+50000);ub_core_tick();CHECK(batch_calls==1&&batch_sizes[0]==2);
  CHECK(batch_parts[0].target.installed&&batch_parts[1].target.installed&&!batch_parts[2].target.installed);
  CHECK(log_has("1 part(s) still not ready"));
  batch_late=0;ub_core_tick();ub_core_tick();CHECK(batch_calls==2&&batch_sizes[1]==1&&batch_parts[2].target.installed);
  /* a late part that becomes ready within the wait: still one transaction */
  stop(pid);ub_core_tick();batch_calls=0;batch_late=1;pid=named_child("fake_batch");
  ub_core_tick();CHECK(batch_calls==0);ub_core_tick();ub_core_tick();CHECK(batch_calls==1&&batch_sizes[0]==3);
  stop(pid);ub_core_tick();
  /* a member that quarantines the process: nothing more is tried in it, the
   * deferred part included; the member that succeeded stays installed */
  batch_calls=0;batch_late=1000;batch_rc[1]=-2;pid=named_child("fake_batch");ub_core_tick();
  usleep(UB_BATCH_WAIT_MS*1000+50000);ub_core_tick();CHECK(batch_calls==1&&batch_sizes[0]==2);
  CHECK(batch_parts[0].target.installed&&batch_parts[1].target.failed&&batch_parts[2].target.failed);
  CHECK(log_has("quarantined: no further installs"));
  batch_late=0;for(int i=0;i<3;i++)ub_core_tick();CHECK(batch_calls==1);
  stop(pid);ub_core_tick();batch_rc[1]=0;
  /* an install retry keeps the deadline: after it, no new wait */
  batch_calls=0;batch_late=1000;batch_rc[0]=-1;pid=named_child("fake_batch");ub_core_tick();
  usleep(UB_BATCH_WAIT_MS*1000+50000);ub_core_tick();CHECK(batch_calls==1&&batch_sizes[0]==2&&batch_parts[0].target.attempts==1);
  batch_rc[0]=0;ub_core_tick();ub_core_tick();CHECK(batch_calls==2&&batch_sizes[1]==1&&batch_parts[0].target.installed);
  batch_late=0;ub_core_tick();ub_core_tick();CHECK(batch_calls==3&&batch_parts[2].target.installed);
  stop(pid);ub_core_tick();ub_core_install_batch=real;}

 /* Pre-main parts (M1): installed from a valid receipt, refused
  * with the loader's reason, no receipt = off after 5 ticks; never prepare,
  * install or a stop. */
 {int level=ub_log_level;ub_log_level=UB_INFO;           /* the install line is info */
  mkdir(UB_PREMAIN_DIR,0700);mkdir(UB_PREMAIN_DIR "/r",0700);
  pid=premain_child("installed");for(int i=0;i<2;i++)ub_core_tick();
  CHECK(premain_parts[0].target.pid==pid&&premain_parts[0].target.installed&&!premain_parts[0].target.failed);
  CHECK(log_has("part 'clock' installed before main (no ptrace)"));stop(pid);ub_core_tick();
  pid=premain_child("site-not-stock");for(int i=0;i<2;i++)ub_core_tick();
  CHECK(premain_parts[0].target.failed&&!premain_parts[0].target.installed);CHECK(log_has("not installed before main (site-not-stock)"));stop(pid);ub_core_tick();
  pid=premain_child(0);for(int i=0;i<4;i++)ub_core_tick();CHECK(!premain_parts[0].target.failed);
  for(int i=0;i<3;i++)ub_core_tick();
  CHECK(premain_parts[0].target.failed&&!premain_parts[0].target.installed);CHECK(log_has("no pre-main receipt"));
  CHECK(!premain_prepares);CHECK(!log_has("STOP PID"));stop(pid);ub_core_tick();ub_log_level=level;}

 /* M6: a crash line of the kernel pointing into a pre-main part's image (or
  * its gateway page) switches off exactly that part, even an unguarded one;
  * a crash outside Helper code leaves it on. */
 {int level=ub_log_level;ub_log_level=UB_INFO;FILE *k=fopen(UB_KMSG,"w");
  if(k){fputs("6,1,1,-;an older line\n",k);fclose(k);}
  ub_core_tick();                                 /* /dev/kmsg (here a file) opened at its end */
  /* rounds: pc in the gateway page; pc outside; lr alone inside; the pc line
   * not right after the fault line; a record of another process */
  static const uint32_t pcs[5]={0x40200008u,0x00011770u,0x00011774u,0x40100010u,0x40100010u},lrs[5]={0x11766u,0x11766u,0x40100020u,0x11766u,0x11766u};
  for(int round=0;round<5;round++){
   pid=premain_child("installed");for(int i=0;i<2;i++)ub_core_tick();
   CHECK(premain_parts[0].target.installed&&premain_parts[0].target.code.image==0x40100000u&&premain_parts[0].target.code.span==0x4000&&
         premain_parts[0].target.code.gateways==1&&premain_parts[0].target.code.gateway[0]==0x40200000u);
   k=fopen(UB_KMSG,"a");CHECK(k!=0);
   if(k){fprintf(k,"3,101,999999999999999,-;fake_pm[%d]: unhandled level 3 translation fault (11) at 0x00000010, esr 0x92000047\n",round==4?pid+100000:pid);
    if(round==3)fprintf(k,"6,102,999999999999999,-;another line in between\n");
    fprintf(k,"3,103,999999999999999,-;pc : [<%016x>] lr : [<%016x>] pstate: 00070030\n",pcs[round],lrs[round]);fclose(k);}
   ub_core_tick();stop(pid);ub_core_tick();
   if(!round){CHECK(premain_parts[0].tripped);CHECK(log_has("crashed with pc 40200008 lr 00011766 inside part 'clock'"));premain_parts[0].tripped=0;}
   else CHECK(!premain_parts[0].tripped);
   if(round==1)CHECK(log_has("crashed with pc 00011770 lr 00011766 outside Helper code"));
   if(round==2)CHECK(log_has("its lr 40100020 returns into part 'clock' (not switched off"));
   if(round>=3)CHECK(!log_has("crashed with pc 40100010"));
  }
  ub_log_level=level;}

 /* A core tick never drives the store: engage's loop does, between the ticks (engage_bus.h). */
 {unsigned before=ub_engage_stub_opened;ub_core_tick();ub_core_tick();CHECK(ub_engage_stub_opened==before);}

 /* The single-instance lock is close-on-exec and exclusive. */
 {int fd=ub_core_lock(UB_CONFIG_DIR "/test.lock");CHECK(fd>=0);CHECK(fd>=0&&(fcntl(fd,F_GETFD)&FD_CLOEXEC));
  CHECK(ub_core_lock(UB_CONFIG_DIR "/test.lock")==-1);if(fd>=0)close(fd);
  fd=ub_core_lock(UB_CONFIG_DIR "/test.lock");CHECK(fd>=0);if(fd>=0)close(fd);}
 /* Started with stdin closed: fd 0 is filled, the lock lies above 2. */
 {int saved=dup(0),fd;close(0);fd=ub_core_lock(UB_CONFIG_DIR "/test.lock");
  CHECK(fd>2&&fcntl(0,F_GETFD)>=0&&!(fcntl(0,F_GETFD)&FD_CLOEXEC));if(fd>=0)close(fd);
  close(0);dup2(saved,0);close(saved);}

 /* Two starts (a past incident: LOADER.MKV played while Helper was engaged): the first
  * holds the lock and names itself in it; the second, a separate process, ends at once with
  * one line in the running helper's log and nothing else; once the first ends, a start runs */
 {int fd=ub_core_enter(UB_CONFIG_DIR "/start.lock"),status=-1;unsigned lines_before;pid_t c;char t[64]="",want[128];
  static char logtext[1<<17];
  CHECK(fd>=0);
  {int in=open(UB_CONFIG_DIR "/start.lock",O_RDONLY);ssize_t n=in>=0?read(in,t,sizeof t-1):-1;if(in>=0)close(in);t[n>0?n:0]=0;}
  CHECK(atoi(t)==(int)getpid());
  lines_before=log_count("started again");
  /* the second start runs as engage's main does: detach first (it closes every inherited
   * descriptor, so it reports by its exit status), then the lock */
  c=fork();
  if(!c){ub_core_detach(0,0);_exit(ub_core_enter(UB_CONFIG_DIR "/start.lock")==-1?0:1);}
  CHECK(c>0&&waitpid(c,&status,0)==c&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
  snprintf(want,sizeof want,"started again (PID%d) while the helper runs as PID%d: this start changes nothing and ends",(int)c,(int)getpid());
  {int in=open(UB_LOG_FILE,O_RDONLY);ssize_t n=in>=0?read(in,logtext,sizeof logtext-1):-1;if(in>=0)close(in);logtext[n>0?n:0]=0;}
  CHECK(strstr(logtext,want)!=0);
  CHECK(log_count("started again")==lines_before+1);   /* exactly one line, nothing else from it */
  if(fd>=0)close(fd);
  fd=ub_core_enter(UB_CONFIG_DIR "/start.lock");CHECK(fd>=0);if(fd>=0)close(fd);}

 /* Started from inside a player process (the stock file server): engage is a grandchild of a process
  * group leader (fmpsrv) that holds extra descriptors, two of them on the EV device. The start
  * path's detach leaves that session and group, keeps only 0-2 (stdin on /dev/null, stdout
  * the same file as before) and counts what it closed. The child reports by exit status. */
 {pid_t a=fork();int status=-1;
  if(!a){
   int pipefd[2],evk,evk2,b_status=-1;pid_t b;
   setpgid(0,0);
   if(pipe(pipefd))_exit(90);
   evk=open(UB_EVK_PATH,O_RDWR|O_CREAT,0600);if(evk<0)_exit(91);
   evk2=fcntl(evk,F_DUPFD,40);if(evk2<0)_exit(92);
   b=fork();
   if(!b){
    struct stat before,after;unsigned closed=0,evks=0,bad=0;char target[64];ssize_t n;int fds=0;
    struct ub_dir d;const char *name;unsigned open_before=0;
    if(fstat(1,&before))_exit(93);
    if(getsid(0)==getpid()||getpgid(0)!=getppid())_exit(94);   /* really inside the foreign group (its leader: the parent) */
    if(ub_dir_open(&d,"/proc/self/fd"))_exit(96);
    while((name=ub_dir_next(&d)))if(name[0]>='0'&&name[0]<='9'&&atoi(name)>2&&atoi(name)!=d.fd)open_before++;
    if(d.err)_exit(96);
    ub_dir_close(&d);
    if(ub_core_detach(&closed,&evks))bad|=1;
    if(getsid(0)!=getpid()||getpgid(0)!=getpid())bad|=2;
    if(evks!=2||closed!=open_before||closed<4)bad|=4;
    if(!ub_dir_open(&d,"/proc/self/fd")){
     while((name=ub_dir_next(&d)))if(name[0]>='0'&&name[0]<='9'&&atoi(name)!=d.fd){fds++;if(atoi(name)>2)bad|=8;}
     ub_dir_close(&d);
    }else bad|=8;
    if(fds!=3)bad|=8;
    n=readlink("/proc/self/fd/0",target,sizeof target-1);target[n>0?n:0]=0;
    if(strcmp(target,"/dev/null"))bad|=16;
    if(fstat(1,&after)||after.st_ino!=before.st_ino||after.st_dev!=before.st_dev)bad|=32;
    _exit((int)bad);
   }
   close(pipefd[0]);close(pipefd[1]);close(evk);close(evk2);
   if(b<0||waitpid(b,&b_status,0)!=b||!WIFEXITED(b_status))_exit(95);
   _exit(WEXITSTATUS(b_status));
  }
  CHECK(a>0&&waitpid(a,&status,0)==a&&WIFEXITED(status));
  if(WIFEXITED(status)&&WEXITSTATUS(status))printf("detach check failed: code %d\n",WEXITSTATUS(status));
  CHECK(WIFEXITED(status)&&WEXITSTATUS(status)==0);
  unlink(UB_EVK_PATH);}

 printf("%s (%d failures)\n",failures?"core_test FAILED":"core_test passed",failures);
 return failures!=0;
}
