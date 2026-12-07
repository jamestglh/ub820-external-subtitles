/* Host test of the SSH lifecycle and its store jobs (tests A2, A2b, A3).
 * The module's own source with engage's loop and the SYSTEM owner faked (engage_fakes.h): job 1 and
 * the persistence job are submitted to the fake store, their results and JOB_BETWEEN are delivered
 * as engage's loop hands them over, and what the module answers (continue DONE / RUN with which ops,
 * ABORT) is recorded. The tools are shell fixtures: dropbear sleeps, dropbearkey copies a fixture key
 * (or sleeps, for a key child still running). Nothing waits in the module: the test steps its pass.
 *   A2   valid stick key -> dropbear (gate closed too); absent -> key child -> dropbear -> the
 *        persistence job: run 1 absent -> RUN writes the key; damaged at run 1 -> .bad from this
 *        run 1's bytes, then the key; the outcome by op; gate closed -> not submitted, a RAM note.
 *   A2b  run 1 on another stick holding a valid key -> continue DONE, nothing written; that stick's
 *        damaged key -> .bad holds its bytes, not job 1's.
 *   A3   every lifecycle cell: STOP in READ (job 1 fenced), KEYGEN (child ended and reaped, no
 *        dropbear), LAUNCH (STOPPING); START in RUNNING and STOP in STOPPED settle at once; START
 *        while the persistence job runs is busy; job 1 / job 2 RAM names distinct; a pass returns
 *        while the key child runs. Password auth: only the $6$ hash stays in RAM. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifndef UB_SSH_DIR
#define UB_SSH_DIR "/tmp/ub820-hostkey-job-test"
#endif
#define UB_SSH_KEYGEN_BIN UB_SSH_DIR "/keygen-fixture"
#define UB_TOOLS_H
#include "tests/platform/supervisor/engage_fakes.h"
/* busybox --install -s <dir>: links one applet; slow: still running (its own PID); fail: exit 9 */
const unsigned char ub_tool_busybox[]="#!/bin/sh\ntest \"$1\" = --install && test \"$2\" = -s || exit 8\n"
 "test -f '" UB_SSH_DIR "/install-fail' && exit 9\ntest -f '" UB_SSH_DIR "/install-slow' && exec sleep 30\nln -sf busybox \"$3/uname\"\n";
const size_t ub_tool_busybox_size=sizeof ub_tool_busybox-1;
const unsigned char ub_tool_sftp_server[]="sftp fixture\n";
const size_t ub_tool_sftp_server_size=sizeof ub_tool_sftp_server-1;
const unsigned char ub_tool_scp[]="scp fixture\n";
const size_t ub_tool_scp_size=sizeof ub_tool_scp-1;
const unsigned char ub_tool_dbclient[]="ssh fixture\n";
const size_t ub_tool_dbclient_size=sizeof ub_tool_dbclient-1;
/* dropbear: runs (as sleep, its own PID) unless told to fail at startup */
const unsigned char ub_tool_dropbear[]="#!/bin/sh\ntest -f '" UB_SSH_DIR "/dropbear-fail' && exit 3\nexec sleep 30\n";
const size_t ub_tool_dropbear_size=sizeof ub_tool_dropbear-1;
/* dropbearkey -t ed25519 -f <path>: counts its calls; slow: still running (its own PID) */
const unsigned char ub_tool_dropbearkey[]="#!/bin/sh\nprintf x >> '" UB_SSH_DIR "/keygen-calls'\n"
 "test -f '" UB_SSH_DIR "/keygen-slow' && exec sleep 30\ncat '" UB_SSH_DIR "/fixture-key' > \"$4\"\n";
const size_t ub_tool_dropbearkey_size=sizeof ub_tool_dropbearkey-1;
/* never touch the host's /dev/pts */
#define mount(a,b,c,d,e) (errno=EPERM,-1)
/* the module's clock: the real one plus what the test adds (its deadlines under the test's control;
 * a pass that would wait is caught by the outer alarm, never by measuring host time) */
static unsigned long long test_clock;
static unsigned long long test_now_ms(void){return ub_now_ms()+test_clock;}
#define ub_now_ms test_now_ms
#include "features/ssh/module.c"
#undef ub_now_ms
#undef mount

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#c);failures++;}}while(0)
struct ub_module *const ub_modules[]={&ub_module_ssh,0};
static char logs[1<<15];static size_t log_len;
void ub_log(const char *module,int level,const char *format,...){
 va_list ap;int n;(void)module;(void)level;
 va_start(ap,format);n=vsnprintf(logs+log_len,sizeof logs-log_len,format,ap);va_end(ap);
 if(n>0&&log_len+(size_t)n+1<sizeof logs){log_len+=(size_t)n;logs[log_len++]='\n';logs[log_len]=0;}
}
static void log_clear(void){log_len=0;logs[0]=0;}

static void put(const char *path,const char *text){int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);CHECK(fd>=0);if(fd<0)return;CHECK(write(fd,text,strlen(text))==(ssize_t)strlen(text));CHECK(!close(fd));}
static void put_bytes(const char *path,const unsigned char *data,size_t n){
 int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);CHECK(fd>=0);if(fd<0)return;
 CHECK(write(fd,data,n)==(ssize_t)n);CHECK(!close(fd));
}
static size_t read_bytes(const char *path,unsigned char *data,size_t cap){
 int fd=open(path,O_RDONLY);ssize_t n=fd>=0?read(fd,data,cap):-1;if(fd>=0)close(fd);return n>0?(size_t)n:0;
}
static int holds(const char *path,const unsigned char *data,size_t n){
 unsigned char b[256];return read_bytes(path,b,sizeof b)==n&&!memcmp(b,data,n);
}
static void make_key(unsigned char k[HOSTKEY_BYTES],unsigned seed){
 static const unsigned char head[19]={0,0,0,11,'s','s','h','-','e','d','2','5','5','1','9',0,0,0,64};
 memcpy(k,head,sizeof head);
 for(unsigned i=0;i<32;i++)k[19+i]=(unsigned char)(seed*37+i*11+1);
 ub_ed25519_public(k+19,k+51);
}
static unsigned keygen_calls(void){unsigned char b[64];return (unsigned)read_bytes(DIR "/keygen-calls",b,sizeof b);}

static void run_until(int want){for(int i=0;i<500&&state!=want;i++){ub_sleep_ms(10);pass(&ub_module_ssh);}}
/* PREPARE (the applet installer, a child) to its end, as later passes take it (bounded, 5 s) */
static void prepared_now(void){for(int i=0;i<500&&state==S_PREPARE;i++){ub_sleep_ms(10);pass(&ub_module_ssh);}}
/* SYS_ACTION as the SYSTEM owner brings it: admission (0 or the refusal; -1 busy), then the commit,
 * then the module pass engage's drain runs (and, for a START, the passes that take PREPARE). */
static uint32_t chg_seq;
static int act(uint16_t id){
 uint32_t retry=0;int r=action(&ub_module_ssh,id,0,&retry);
 if(r)return r;
 action(&ub_module_ssh,id,++chg_seq,0);pass(&ub_module_ssh);
 prepared_now();
 return 0;
}
static struct fx_job *job_at(unsigned i){return i<fx.job_count?&fx.jobs[i]:0;}
/* job 1's JOB_DONE: the secret's and the key's classes; the store's RAM outputs written first. */
static void job1_done(struct fx_job *j,uint8_t secret_cls,const char *secret,uint8_t key_cls,const unsigned char *key,size_t keyn){
 uint8_t c[2]={secret_cls,key_cls};struct ub_store_result r;
 if(secret)put(j->ram[0],secret);
 if(key)put_bytes(j->ram[1],key,keyn);
 r=fx_result(UB_STORE_C_DURABLE,secret_cls==UB_UFS_DONE?0:UB_STORE_W_IO,1,c,j->spec.op_count,0,0);
 fx_event(j,UB_STORE_EV_JOB_DONE,&r);
 pass(&ub_module_ssh);
}
/* The persistence job's run 1 (BETWEEN): what it read (class, and bytes when DONE). */
static void persist_between(struct fx_job *j,uint8_t cls,const unsigned char *cur,size_t n){
 uint8_t c[1]={cls};struct ub_store_result r=fx_result(UB_STORE_C_DURABLE,0,1,c,1,0,0);
 if(cur)put_bytes(j->ram[0],cur,n);
 fx_event(j,UB_STORE_EV_JOB_BETWEEN,&r);
}
static void persist_done(struct fx_job *j,const uint8_t *run2,unsigned n2){
 uint8_t c[1]={UB_UFS_DONE};struct ub_store_result r=fx_result(n2?UB_STORE_C_DURABLE:UB_STORE_C_NOT_RUN,0,1,c,1,run2,n2);
 fx_event(j,UB_STORE_EV_JOB_DONE,&r);
 pass(&ub_module_ssh);
}
static void stop_now(void){CHECK(!act(UB_SYS_A_SSH_STOP));run_until(S_STOPPED);CHECK(state==S_STOPPED);}
static void fresh_fixture(void){
 fx_reset();fx.status.media_gen=1;log_clear();   /* the stick job 1 reads from (gen 1) is the one in */
 unlink(DIR "/dropbear-fail");unlink(DIR "/keygen-slow");unlink(DIR "/install-slow");unlink(DIR "/install-fail");
 auth=AUTH_KEY;hostkey_store=HOSTKEY_STICK;guard=0;autostart=0;port=2222;
}

static unsigned char k1[HOSTKEY_BYTES],k2[HOSTKEY_BYTES],k3[HOSTKEY_BYTES];

/* A2: a valid stick key, with saving not enabled: dropbear starts with it, nothing else submitted. */
static void test_valid_key(void){
 struct fx_job *j;
 fresh_fixture();unlink(HOSTKEY);fx.write_enabled=0;
 start(&ub_module_ssh);CHECK(fx.flags&UB_SYS_F_SSH_ENABLED);CHECK(!fx.job_count);
 CHECK(!act(UB_SYS_A_SSH_START));CHECK(state==S_READ);
 j=job_at(0);CHECK(j&&fx.job_count==1);
 if(!j)return;
 CHECK(j->spec.kind==UB_STORE_J_READ&&j->spec.run_count==1&&j->spec.op_count==2);
 CHECK(j->spec.ops[0].op==UB_UFS_OP_READ&&!strcmp(j->stick[0],STICK_AUTHKEYS));
 CHECK(j->spec.ops[1].op==UB_UFS_OP_LOAD&&!strcmp(j->stick[1],STICK_HOSTKEY));
 CHECK(strcmp(j->ram[0],j->ram[1]));
 job1_done(j,UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",UB_UFS_DONE,k1,sizeof k1);
 CHECK(state==S_LAUNCH);CHECK(holds(HOSTKEY,k1,sizeof k1));CHECK(access(HOSTKEY_COPY,F_OK));
 CHECK(holds(AUTHKEYS,(const unsigned char *)"ssh-ed25519 AAAAfixture user\n",29));
 CHECK(strstr(logs,"(from sub/ssh_hostkey)"));
 run_until(S_RUNNING);CHECK(state==S_RUNNING);
 CHECK(fx.act[UB_SYS_A_SSH_START].ends==1&&fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_OK);
 CHECK(fx.ssh_running==1);CHECK(strstr(fx.act_note[UB_SYS_A_SSH_START],"key auth"));
 CHECK(fx.job_count==1);   /* a valid key: no persistence job */
 /* START in RUNNING settles at once */
 CHECK(!act(UB_SYS_A_SSH_START));CHECK(fx.act[UB_SYS_A_SSH_START].ends==2&&fx.act[UB_SYS_A_SSH_START].act==chg_seq&&fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_OK);
 CHECK(fx.job_count==1&&state==S_RUNNING);
 stop_now();CHECK(fx.act[UB_SYS_A_SSH_STOP].outcome==UB_SYS_OC_OK);CHECK(!fx.ssh_running);
 CHECK(access(AUTHKEYS,F_OK));CHECK(!dropbear_pid);
 /* STOP in STOPPED settles at once */
 {unsigned ends=fx.act[UB_SYS_A_SSH_STOP].ends;CHECK(!act(UB_SYS_A_SSH_STOP));CHECK(fx.act[UB_SYS_A_SSH_STOP].ends==ends+1&&fx.act[UB_SYS_A_SSH_STOP].act==chg_seq);}
}

/* A2: no key on the stick: the key child, dropbear, then the persistence job writes the new key. */
static void test_absent_key(void){
 struct fx_job *j,*p;unsigned calls=keygen_calls();
 fresh_fixture();unlink(HOSTKEY);fx.write_enabled=1;put_bytes(DIR "/fixture-key",k2,sizeof k2);
 CHECK(!act(UB_SYS_A_SSH_START));j=job_at(0);CHECK(j!=0);
 if(!j)return;
 job1_done(j,UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",UB_UFS_ABSENT,0,0);
 CHECK(state==S_KEYGEN||state==S_LAUNCH);
 run_until(S_RUNNING);CHECK(state==S_RUNNING);CHECK(keygen_calls()==calls+1);
 CHECK(holds(HOSTKEY,k2,sizeof k2));CHECK(access(HOSTKEY ".new",F_OK));
 p=job_at(1);CHECK(p&&fx.job_count==2);
 if(!p)return;
 CHECK(p->spec.kind==UB_STORE_J_COMPOSED&&p->spec.run_count==2&&p->spec.op_count==1);
 CHECK(p->spec.ops[0].op==UB_UFS_OP_LOAD&&!strcmp(p->stick[0],STICK_HOSTKEY));
 CHECK(strcmp(p->ram[0],j->ram[0])&&strcmp(p->ram[0],j->ram[1]));   /* job 1 / job 2 RAM names distinct */
 persist_between(p,UB_UFS_ABSENT,0,0);
 CHECK(p->answer==UB_STORE_CONT_RUN&&p->ops2_count==1);
 CHECK(p->ops2[0].op==UB_UFS_OP_WRITE&&!strcmp(p->stick2[0],STICK_HOSTKEY)&&holds(p->ram2[0],k2,sizeof k2));
 CHECK(strcmp(p->ram2[0],p->ram[0]));
 /* START while job 2 is in flight: stopped, then busy */
 stop_now();
 {uint32_t retry=0;CHECK(action(&ub_module_ssh,UB_SYS_A_SSH_START,0,&retry)==-1&&retry);}
 {uint8_t c[1]={UB_UFS_DONE};persist_done(p,c,1);}
 CHECK(strstr(logs,"host key: saved to sub/ssh_hostkey ("));
 {uint32_t retry=0;CHECK(!action(&ub_module_ssh,UB_SYS_A_SSH_START,0,&retry));}
}

/* A2 / A2b: the persistence job decides from its own run 1, on whatever stick it reads. */
static struct fx_job *persist_round(const unsigned char *job1_key,size_t job1_n){
 struct fx_job *p;
 fresh_fixture();fx.write_enabled=1;CHECK(!write_blob(HOSTKEY,k2,sizeof k2,0600));
 CHECK(!act(UB_SYS_A_SSH_START));
 if(!fx.job_count)return 0;
 job1_done(job_at(0),UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",job1_key?UB_UFS_DONE:UB_UFS_ABSENT,job1_key,job1_n);
 CHECK(state==S_LAUNCH);CHECK(holds(HOSTKEY,k2,sizeof k2));   /* this power cycle's RAM key, no key child */
 p=job_at(1);CHECK(p!=0);
 return p;
}
static void test_persistence(void){
 unsigned char damaged_a[HOSTKEY_BYTES],damaged_b[40];struct fx_job *p;unsigned calls=keygen_calls();
 memcpy(damaged_a,k1,sizeof damaged_a);damaged_a[60]^=1;memset(damaged_b,0x5a,sizeof damaged_b);
 /* A2b: job 1 on stick A found none; run 1 reads stick B's valid key: nothing written */
 p=persist_round(0,0);
 if(p){
  persist_between(p,UB_UFS_DONE,k3,sizeof k3);
  CHECK(p->answer==UB_STORE_CONT_DONE&&!p->ops2_count);
  persist_done(p,0,0);CHECK(strstr(logs,"a valid key is already on the USB stick"));
 }
 stop_now();
 /* damaged on job 1's stick A, run 1 reads B's damaged bytes: .bad holds B's bytes, then the key */
 p=persist_round(damaged_a,sizeof damaged_a);
 if(p){
  persist_between(p,UB_UFS_DONE,damaged_b,sizeof damaged_b);
  CHECK(p->answer==UB_STORE_CONT_RUN&&p->ops2_count==2);
  CHECK(p->ops2[0].op==UB_UFS_OP_WRITE&&(p->ops2[0].flags&UB_STORE_OP_STOP_ON_FAIL)&&!strcmp(p->stick2[0],STICK_HOSTKEY_BAD));
  CHECK(holds(p->ram2[0],damaged_b,sizeof damaged_b));CHECK(!holds(p->ram2[0],damaged_a,sizeof damaged_a));
  CHECK(p->ops2[1].op==UB_UFS_OP_WRITE&&!(p->ops2[1].flags&UB_STORE_OP_STOP_ON_FAIL)&&!strcmp(p->stick2[1],STICK_HOSTKEY)&&holds(p->ram2[1],k2,sizeof k2));
  {uint8_t c[2]={UB_UFS_DONE,UB_UFS_DONE};persist_done(p,c,2);}
  CHECK(strstr(logs,"saved to sub/ssh_hostkey; the damaged file was kept as sub/ssh_hostkey.bad"));
 }
 stop_now();
 /* the outcome by op */
 {
  static const struct {uint8_t run2[2];const char *text;} cases[]={
   {{UB_UFS_FAILED,0xff},"damaged key kept, not replaced"},
   {{UB_UFS_UNKNOWN,0xff},"keeping the damaged key aside may not have completed"},
   {{UB_UFS_DONE,UB_UFS_FAILED},"damaged key kept aside; new key in RAM only"},
   {{UB_UFS_DONE,UB_UFS_UNKNOWN},"host key: USB save may not have completed"},
  };
  for(unsigned c=0;c<sizeof cases/sizeof *cases;c++){
   p=persist_round(damaged_a,sizeof damaged_a);
   if(!p)continue;
   persist_between(p,UB_UFS_DONE,damaged_a,sizeof damaged_a);CHECK(p->ops2_count==2);
   persist_done(p,cases[c].run2,cases[c].run2[1]==0xff?1:2);
   CHECK(strstr(logs,cases[c].text));
   stop_now();
  }
 }
 /* run 1 cannot read the stick: ABORT, never a write */
 p=persist_round(0,0);
 if(p){
  persist_between(p,UB_UFS_FAILED,0,0);CHECK(p->answer==UB_STORE_CONT_ABORT&&!p->ops2_count);
  persist_done(p,0,0);CHECK(strstr(logs,"the stick's key could not be read again"));
 }
 stop_now();
 /* run 1 read the stick (DONE) but its RAM copy cannot be read here: ABORT, neither the
  * .bad copy nor the key is written */
 p=persist_round(0,0);
 if(p){
  persist_between(p,UB_UFS_DONE,0,0);CHECK(p->answer==UB_STORE_CONT_ABORT&&!p->ops2_count&&pj.decision==3);
  persist_done(p,0,0);
 }
 stop_now();
 /* absent, saving not enabled: not submitted, the RAM note */
 fresh_fixture();fx.write_enabled=0;CHECK(!write_blob(HOSTKEY,k2,sizeof k2,0600));
 CHECK(!act(UB_SYS_A_SSH_START));
 if(fx.job_count)job1_done(job_at(0),UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",UB_UFS_ABSENT,0,0);
 CHECK(fx.job_count==1);CHECK(state==S_LAUNCH);CHECK(strstr(fx.act_note[UB_SYS_A_SSH_START],"saving to USB is not enabled"));
 stop_now();
 CHECK(keygen_calls()==calls);   /* the RAM key was reused every time */
}

/* A3: STOP in READ, KEYGEN and LAUNCH; a pass returns while the key child runs. */
static void test_lifecycle(void){
 struct fx_job *j;
 /* READ: job 1 fenced, its JOB_DONE only releases its outputs */
 fresh_fixture();unlink(HOSTKEY);
 CHECK(!act(UB_SYS_A_SSH_START));CHECK(state==S_READ);j=job_at(0);
 CHECK(!act(UB_SYS_A_SSH_STOP));CHECK(state==S_STOPPED);
 CHECK(fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_SUPERSEDED&&fx.act[UB_SYS_A_SSH_STOP].outcome==UB_SYS_OC_OK);
 {uint32_t retry=0;CHECK(action(&ub_module_ssh,UB_SYS_A_SSH_START,0,&retry)==-1);}   /* job 1 still in the store */
 if(j)job1_done(j,UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",UB_UFS_DONE,k1,sizeof k1);
 CHECK(state==S_STOPPED);CHECK(access(AUTHKEYS,F_OK));CHECK(access(HOSTKEY,F_OK));CHECK(!dropbear_pid);
 /* STOP and START admitted in one drain while job 1 is out: the start waits for the fenced job's
  * JOB_DONE (one job 1 record at a time), then submits its own */
 fresh_fixture();unlink(HOSTKEY);
 CHECK(!act(UB_SYS_A_SSH_START));CHECK(state==S_READ);j=job_at(0);
 {uint32_t retry=0;
  CHECK(!action(&ub_module_ssh,UB_SYS_A_SSH_STOP,0,&retry));action(&ub_module_ssh,UB_SYS_A_SSH_STOP,++chg_seq,0);
  CHECK(!action(&ub_module_ssh,UB_SYS_A_SSH_START,0,&retry));action(&ub_module_ssh,UB_SYS_A_SSH_START,++chg_seq,0);}
 pass(&ub_module_ssh);
 CHECK(state==S_STOPPED&&fx.job_count==1&&start_wanted);
 pass(&ub_module_ssh);CHECK(fx.job_count==1);
 if(j)job1_done(j,UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",UB_UFS_DONE,k1,sizeof k1);   /* fenced: released only */
 prepared_now();
 CHECK(fx.job_count==2&&state==S_READ&&!start_wanted&&access(AUTHKEYS,F_OK));
 if(fx.job_count==2)job1_done(job_at(1),UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",UB_UFS_DONE,k1,sizeof k1);
 CHECK(state==S_LAUNCH);stop_now();
 /* KEYGEN: the child is ended and reaped, no dropbear */
 fresh_fixture();unlink(HOSTKEY);put(DIR "/keygen-slow","slow");
 CHECK(!act(UB_SYS_A_SSH_START));j=job_at(0);
 if(j)job1_done(j,UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",UB_UFS_ABSENT,0,0);
 CHECK(state==S_KEYGEN);CHECK(keygen_pid>0);
 pass(&ub_module_ssh);CHECK(state==S_KEYGEN);   /* nothing waits: a waiting pass would hang (alarm) */
 {pid_t child=keygen_pid;
  CHECK(!act(UB_SYS_A_SSH_STOP));CHECK(state==S_STOPPED);CHECK(!dropbear_pid);
  for(int i=0;i<300&&keygen_pid;i++){ub_sleep_ms(10);pass(&ub_module_ssh);}
  CHECK(!keygen_pid);CHECK(kill(child,0)&&errno==ESRCH);}
 CHECK(fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_SUPERSEDED);CHECK(access(HOSTKEY,F_OK));
 unlink(DIR "/keygen-slow");
 /* LAUNCH: STOPPING, then STOPPED */
 fresh_fixture();CHECK(!write_blob(HOSTKEY,k2,sizeof k2,0600));
 CHECK(!act(UB_SYS_A_SSH_START));j=job_at(0);
 if(j)job1_done(j,UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",UB_UFS_DONE,k2,sizeof k2);
 CHECK(state==S_LAUNCH);
 {pid_t db=dropbear_pid;CHECK(db>0);
  CHECK(!act(UB_SYS_A_SSH_STOP));CHECK(state==S_STOPPING||state==S_STOPPED);
  run_until(S_STOPPED);CHECK(state==S_STOPPED);CHECK(!dropbear_pid);CHECK(kill(db,0)&&errno==ESRCH);}
 CHECK(fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_SUPERSEDED&&fx.act[UB_SYS_A_SSH_STOP].outcome==UB_SYS_OC_OK);
 /* dropbear that exits at startup: the start fails */
 fresh_fixture();put(DIR "/dropbear-fail","fail");
 CHECK(!act(UB_SYS_A_SSH_START));j=job_at(0);
 if(j)job1_done(j,UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",UB_UFS_DONE,k2,sizeof k2);
 run_until(S_STOPPED);CHECK(fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_FAILED);
 CHECK(strstr(fx.act_note[UB_SYS_A_SSH_START],"dropbear exited at startup"));
 unlink(DIR "/dropbear-fail");
 /* no secret on the stick: the start fails with the reason, nothing launched */
 fresh_fixture();
 CHECK(!act(UB_SYS_A_SSH_START));j=job_at(0);
 if(j)job1_done(j,UB_UFS_ABSENT,0,UB_UFS_DONE,k2,sizeof k2);
 CHECK(state==S_STOPPED);CHECK(fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_FAILED);
 CHECK(strstr(fx.act_note[UB_SYS_A_SSH_START],"no sub/authorized_keys on the stick"));CHECK(!dropbear_pid);
 /* autostart runs the same lifecycle */
 fresh_fixture();autostart=1;start(&ub_module_ssh);CHECK(state==S_PREPARE&&!fx.job_count);prepared_now();CHECK(state==S_READ&&fx.job_count==1);
 CHECK(strstr(logs,"ssh autostart"));
 CHECK(!act(UB_SYS_A_SSH_STOP));CHECK(state==S_STOPPED);
 if(fx.job_count)job1_done(job_at(0),UB_UFS_DONE,"x\n",UB_UFS_DONE,k2,sizeof k2);
 autostart=0;
}

/* the applet installer is a child of the lifecycle (PREPARE): a pass returns while it runs;
 * STOP ends it and a new START waits until it is reaped (one installer at a time); past its deadline
 * the start fails and the child is ended; a failing installer fails the start; nothing waits. */
static void test_prepare(void){
 pid_t child;uint32_t retry=0;
 fresh_fixture();put(DIR "/install-slow","slow");
 start(&ub_module_ssh);
 action(&ub_module_ssh,UB_SYS_A_SSH_START,0,&retry);action(&ub_module_ssh,UB_SYS_A_SSH_START,++chg_seq,0);
 pass(&ub_module_ssh);
 CHECK(state==S_PREPARE&&installer_pid>0&&!fx.job_count);child=installer_pid;
 pass(&ub_module_ssh);CHECK(state==S_PREPARE&&installer_pid==child);   /* nothing waits: the child sleeps 30 s, the pass returns */
 /* STOP: stopped at once, the installer ended and reaped by later passes; a START meanwhile waits */
 CHECK(!action(&ub_module_ssh,UB_SYS_A_SSH_STOP,0,&retry));action(&ub_module_ssh,UB_SYS_A_SSH_STOP,++chg_seq,0);
 CHECK(!action(&ub_module_ssh,UB_SYS_A_SSH_START,0,&retry));action(&ub_module_ssh,UB_SYS_A_SSH_START,++chg_seq,0);
 pass(&ub_module_ssh);
 CHECK(state==S_STOPPED||(state==S_PREPARE&&installer_pid!=child));
 CHECK(fx.act[UB_SYS_A_SSH_STOP].outcome==UB_SYS_OC_OK);
 for(int i=0;i<300&&kill(child,0)==0;i++){ub_sleep_ms(10);pass(&ub_module_ssh);}
 CHECK(kill(child,0)&&errno==ESRCH);              /* ended and reaped, not left a zombie */
 CHECK(state==S_PREPARE&&installer_pid>0&&installer_pid!=child&&!start_wanted);   /* the waiting START: a new installer */
 /* past its deadline: the start fails, the child ended */
 child=installer_pid;
 pass(&ub_module_ssh);CHECK(state==S_PREPARE);
 test_clock+=UB_SSH_INSTALL_MS;pass(&ub_module_ssh);   /* the deadline, by the module's clock */
 CHECK(state==S_STOPPED&&fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_FAILED&&strstr(fx.act_note[UB_SYS_A_SSH_START],"not installed in time"));
 for(int i=0;i<300&&installer_pid;i++){ub_sleep_ms(10);pass(&ub_module_ssh);}
 CHECK(!installer_pid&&kill(child,0)&&errno==ESRCH&&!fx.job_count);
 unlink(DIR "/install-slow");
 /* an installer that fails: the start fails, nothing submitted */
 put(DIR "/install-fail","fail");
 CHECK(!act(UB_SYS_A_SSH_START));
 CHECK(state==S_STOPPED&&fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_FAILED&&strstr(fx.act_note[UB_SYS_A_SSH_START],"cannot install the SSH shell/tool links")&&!fx.job_count);
 unlink(DIR "/install-fail");
}

/* job 1's outputs are used only on the stick they were read from;
 * M7: one record per action at a time, and a STOP settles the START it interrupts while that record is
 * current. */
static void test_records_and_generation(void){
 struct fx_job *j;uint32_t retry=0,first;
 /* a START that waits for an earlier job that never ends settles FAILED at its
  * deadline instead of staying accepted forever */
 fresh_fixture();CHECK(!act(UB_SYS_A_SSH_START));j=job_at(0);CHECK(state==S_READ&&j);
 CHECK(!action(&ub_module_ssh,UB_SYS_A_SSH_STOP,0,&retry));action(&ub_module_ssh,UB_SYS_A_SSH_STOP,++chg_seq,0);
 CHECK(!action(&ub_module_ssh,UB_SYS_A_SSH_START,0,&retry));action(&ub_module_ssh,UB_SYS_A_SSH_START,++chg_seq,0);
 pass(&ub_module_ssh);pass(&ub_module_ssh);CHECK(state==S_STOPPED&&start_wanted);   /* job 1 still out */
 test_clock+=UB_SSH_ACTION_WAIT_MS;pass(&ub_module_ssh);
 CHECK(!start_wanted&&fx.act[UB_SYS_A_SSH_START].act==chg_seq&&fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_FAILED&&strstr(fx.act_note[UB_SYS_A_SSH_START],"has not ended yet"));
 if(j)job1_done(j,UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",UB_UFS_DONE,k1,sizeof k1);   /* released late: nothing starts */
 CHECK(state==S_STOPPED&&fx.job_count==1);
 /* the stick changed between job 1's JOB_DONE and its use: the start fails, nothing of A stays */
 fresh_fixture();CHECK(!write_blob(HOSTKEY,k2,sizeof k2,0600));
 CHECK(!act(UB_SYS_A_SSH_START));j=job_at(0);CHECK(state==S_READ&&j);
 fx.status.media_gen=2;
 if(j)job1_done(j,UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",UB_UFS_DONE,k1,sizeof k1);
 CHECK(state==S_STOPPED&&fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_FAILED&&strstr(fx.act_note[UB_SYS_A_SSH_START],"USB stick changed"));
 CHECK(access(AUTHKEYS,F_OK)&&access(HOSTKEY_COPY,F_OK)&&!dropbear_pid);
 /* the stick changes while the key child runs (KEYGEN): the start fails at its
  * last use of job 1's input, dropbear never starts with it */
 fresh_fixture();unlink(HOSTKEY);
 CHECK(!act(UB_SYS_A_SSH_START));j=job_at(0);
 if(j)job1_done(j,UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",UB_UFS_ABSENT,0,0);
 CHECK(state==S_KEYGEN);fx.status.media_gen=2;
 run_until(S_STOPPED);
 CHECK(state==S_STOPPED&&!dropbear_pid&&fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_FAILED&&strstr(fx.act_note[UB_SYS_A_SSH_START],"USB stick changed")&&access(AUTHKEYS,F_OK));
 /* START, START: the second is busy while the first runs; STOP, STOP likewise */
 fresh_fixture();CHECK(!act(UB_SYS_A_SSH_START));first=chg_seq;CHECK(state==S_READ&&start_act==first);
 CHECK(action(&ub_module_ssh,UB_SYS_A_SSH_START,0,&retry)==-1);
 /* START, STOP, START in one drain: the STOP's commit settles the first START (its record still
  * current), the second START is admitted after it and runs once job 1 is released */
 CHECK(!action(&ub_module_ssh,UB_SYS_A_SSH_STOP,0,&retry));action(&ub_module_ssh,UB_SYS_A_SSH_STOP,++chg_seq,0);
 CHECK(fx.act[UB_SYS_A_SSH_START].act==first&&fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_SUPERSEDED&&!start_act);
 CHECK(action(&ub_module_ssh,UB_SYS_A_SSH_STOP,0,&retry)==-1);   /* a second STOP while this one runs */
 CHECK(!action(&ub_module_ssh,UB_SYS_A_SSH_START,0,&retry));action(&ub_module_ssh,UB_SYS_A_SSH_START,++chg_seq,0);
 pass(&ub_module_ssh);CHECK(state==S_STOPPED&&start_wanted&&fx.act[UB_SYS_A_SSH_STOP].outcome==UB_SYS_OC_OK);
 if((j=job_at(0)))job1_done(j,UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",UB_UFS_DONE,k1,sizeof k1);
 prepared_now();CHECK(state==S_READ&&start_act==chg_seq&&fx.job_count==2);
 if((j=job_at(1)))job1_done(j,UB_UFS_DONE,"ssh-ed25519 AAAAfixture user\n",UB_UFS_DONE,k1,sizeof k1);
 run_until(S_RUNNING);CHECK(fx.act[UB_SYS_A_SSH_START].act==chg_seq&&fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_OK);
 stop_now();
}

/* Password auth: the plaintext job 1 copied becomes the $6$ hash; the plaintext never stays. */
static void test_password(void){
 struct fx_job *j;char hash[160];
 fresh_fixture();auth=AUTH_PASSWORD;CHECK(!write_blob(HOSTKEY,k2,sizeof k2,0600));
 CHECK(!act(UB_SYS_A_SSH_START));j=job_at(0);CHECK(j&&!strcmp(j->stick[0],STICK_PASSWORD));
 if(j)job1_done(j,UB_UFS_DONE,"secret\n",UB_UFS_DONE,k2,sizeof k2);
 CHECK(state==S_LAUNCH);CHECK(access(PLAIN,F_OK));
 {size_t n=read_bytes(PWHASH,(unsigned char *)hash,sizeof hash-1);hash[n]=0;CHECK(!strncmp(hash,"$6$",3));}
 stop_now();CHECK(access(PWHASH,F_OK));
 /* an empty password file: the start fails, nothing stays */
 fresh_fixture();auth=AUTH_PASSWORD;
 CHECK(!act(UB_SYS_A_SSH_START));j=job_at(0);
 if(j)job1_done(j,UB_UFS_DONE,"\n",UB_UFS_DONE,k2,sizeof k2);
 CHECK(state==S_STOPPED);CHECK(fx.act[UB_SYS_A_SSH_START].outcome==UB_SYS_OC_FAILED);CHECK(access(PLAIN,F_OK));
 auth=AUTH_KEY;
}

int main(void){
 alarm(120);umask(022);
 mkdir("/tmp/.ub820",0700);mkdir("/tmp/.ub820/store",0700);mkdir(UB_STORE_JOB_DIR,0700);
 mkdir(DIR,0700);put(DIR "/keygen-calls","");
 make_key(k1,1);make_key(k2,2);make_key(k3,3);
 test_valid_key();
 test_absent_key();
 test_persistence();
 test_lifecycle();
 test_prepare();
 test_records_and_generation();
 test_password();
 alarm(0);
 printf("hostkey_job_test %s (%d failures): A2 valid/absent/damaged/gate, A2b other stick, A3 lifecycle cells, password hash\n",
        failures?"FAILED":"passed",failures);
 return failures!=0;
}
