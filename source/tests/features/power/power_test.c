/* Actual supervisor state machine; only own temporary files and mocked child,
 * library identity, SYSTEM owner and CONFIG stage (tests/platform/supervisor/engage_fakes.h). No
 * EV/native code execution. A choice comes as SYS_SET_OPTION(AUTO_OFF) does: the module's check,
 * then its set, then the module pass; its outcome is the effect the module reports for that change
 * (ub_sys_effect) and its save the CONFIG stage it makes. The manager's REPORT reaches the module
 * through its bus handler (bus_request) with a fake call: the authenticated peer, the op and the
 * 48-byte body that policy.c encodes (tests E1-E6, and
 * rows E1-E4). */
#define _GNU_SOURCE
#ifndef UB_HOST_TEST
#error "Power supervisor fixtures require UB_HOST_TEST"
#endif
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "platform/supervisor/ub.h"
#include "tests/platform/supervisor/engage_fakes.h"
#include "features/power/power_lane.h"
#include "platform/bus/frame.h"
#undef UB_POWER_TOKEN
#undef UB_POWER_PACKET
#undef UB_POWER_TOOL
static char directory[96],token_file[128],packet_file[128],tool_file[128];
static uint32_t test_expiry;   /* the next packet's expiry (0: the module's own window) */
#define UB_POWER_EXPIRY(now) (test_expiry?test_expiry:(now)+15u)
#define UB_POWER_TOKEN token_file
#define UB_POWER_PACKET packet_file
#define UB_POWER_TOOL tool_file
static unsigned seconds=1000,forks,reaps,hashes,maps,kills;
static int fork_failure,wait_ready,wait_code,wait_missing,cohort185,wrong_manager,wrong_base,wrong_path,wrong_library,save_error;
static pid_t virtual_child=10000;
static void fixture_now(struct timespec *out){out->tv_sec=seconds;out->tv_nsec=0;}
static unsigned long long fixture_now_ms(void){return (unsigned long long)seconds*1000;}
static pid_t fixture_fork(void){forks++;if(fork_failure){errno=EAGAIN;return -1;}return ++virtual_child;}
static pid_t fixture_waitpid(pid_t pid,int *status,int options){
 assert(pid>10000&&options==WNOHANG);
 if(wait_missing){errno=ECHILD;return -1;}
 if(!wait_ready)return 0;
 reaps++;*status=wait_code<<8;return pid;
}
/* Virtual children only: a real kill() of these PIDs could hit host processes. */
static int fixture_kill(pid_t pid,int sig){assert(pid>10000&&sig==SIGKILL);kills++;return 0;}
#define ub_now fixture_now
#define ub_now_ms fixture_now_ms
#define fork fixture_fork
#define waitpid fixture_waitpid
#define kill fixture_kill
#include "features/power/module.c"
#undef kill
#undef waitpid
#undef fork
#undef ub_now_ms
#undef ub_now
/* engage.sock's call as the server hands it over (bus.h): the authenticated peer, the op, the body */
struct ub_bus_call { const struct ub_bus_op *op; struct ub_bus_peer peer; const uint8_t *body; uint16_t len; };
const struct ub_bus_op *ub_bus_call_op(const struct ub_bus_call *c){return c->op;}
const struct ub_bus_peer *ub_bus_call_peer(const struct ub_bus_call *c){return &c->peer;}
const uint8_t *ub_bus_call_body(const struct ub_bus_call *c,uint16_t *len){*len=c->len;return c->body;}

static const char SHA185[]="1111111111111111111111111111111111111111111111111111111111111111";
static const struct ub_payload_variant variants[]={
 {"1.82",UB_SHA256_APL_MGR,0,0,0,0,0,0,0},{"1.85",SHA185,0,0,0,0,0,0,0}
};
const struct ub_payload ub_payload_power_policy={"apl_mgr",UB_SHA256_APL_MGR,0,0,variants,2,0,0};
const unsigned char ub_tool_events[]={0x7f,'O','W','N'};
const size_t ub_tool_events_size=sizeof ub_tool_events;
const struct ub_payload_variant *ub_payload_variant(const struct ub_payload *p,const char *sha){
 assert(p==&ub_payload_power_policy);
 for(unsigned i=0;i<2;i++)if(!strcmp(sha,variants[i].sha256))return &variants[i];
 return 0;
}
int ub_hash_file(const char *path,char sha[65]){
 hashes++;
 if(!strncmp(path,"/proc/",6)){strcpy(sha,wrong_manager?SHA185:(cohort185?SHA185:UB_SHA256_APL_MGR));if(wrong_manager)sha[0]='x';return 0;}
 const char *name=strrchr(path,'/');assert(name);name++;
 for(unsigned i=0;i<UB_POWER_LIBRARY_GUARD_COUNT;i++)if(!strcmp(name,ub_power_library_guards[i].name)){
  const struct ub_power_library_guard *g=&ub_power_library_guards[i];strcpy(sha,cohort185?g->sha185:g->sha182);
  if(wrong_library)sha[0]='x';
  return 0;
 }
 assert(!"unexpected hash path");return -1;
}
uint32_t ub_map_base(int pid,const char *suffix,char *path,size_t size){
 assert(pid==77);maps++;
 for(unsigned i=0;i<UB_POWER_LIBRARY_GUARD_COUNT;i++)if(!strcmp(suffix+1,ub_power_library_guards[i].name)){
  snprintf(path,size,"%s/%s",wrong_path?"/unexpected":"/usr2/dtvrec/lib",ub_power_library_guards[i].name);
  return ub_power_library_guards[i].base+(wrong_base?4096u:0u);
 }
 assert(!"unexpected library suffix");return 0;
}
/* saves: the CONFIG stages of auto_off (each is a save of a confirmed choice) */
static unsigned stages_of_auto_off(void){unsigned n=0;for(unsigned i=0;i<fx.stages&&i<FX_STAGES;i++)if(fx.stage[i].o==&options[0])n++;return n;}
void ub_log(const char *module,int level,const char *format,...){(void)module;(void)level;(void)format;}

#define saves stages_of_auto_off()
static void remove_files(void){
 struct ub_dir d;const char *name;char path[256];
 assert(!ub_dir_open(&d,directory));
 while((name=ub_dir_next(&d)))if(!strncmp(name,"power.",6)){
  snprintf(path,sizeof path,"%s/%s",directory,name);assert(!unlink(path));
 }
 ub_dir_close(&d);
}
static void reset(void){
 remove_files();memset(&pending,0,sizeof pending);memset(&producer,0,sizeof producer);memset(&reports,0,sizeof reports);memset(token,0,sizeof token);
 memset(&parts[0].target,0,sizeof parts[0].target);parts[0].tripped=0;
 auto_off=1;effective=-1;available=blocked=initial_sent=owner_pid=0;owner_born=0;serial=0;memset(&wanted,0,sizeof wanted);
 fork_failure=wait_ready=wait_code=wait_missing=cohort185=wrong_manager=wrong_base=wrong_path=wrong_library=save_error=0;
 forks=reaps=hashes=maps=kills=0;seconds=1000;test_expiry=0;fx_reset();
}
/* The manager's REPORT for (token, seq, choice) as policy.c encodes it, from a given apl_mgr
 * incarnation, through the module's bus handler. */
static void report_from(int pid,unsigned long long born,const unsigned char *from_token,unsigned seq,unsigned mode,int result,uint16_t len){
 struct ub_power_report r;uint8_t body[UB_POWER_REPORT_BYTES+1];struct ub_bus_call call;
 memset(&r,0,sizeof r);memcpy(r.token,from_token,16);r.seq=seq;r.choice=mode;r.result=result;r.eep_seen=1;r.fpc_seen=1;
 ub_power_report_encode(body,&r);
 call.op=&bus_ops[0];call.peer.role=UB_BUS_ROLE_MGR;call.peer.pid=(uint32_t)pid;call.peer.birth=born;call.body=body;call.len=len;
 ub_module_power.bus->request(&ub_module_power,&call);
}
/* From the manager instance the module tracks now. */
static void native_ack(const unsigned char *from_token,unsigned seq,unsigned mode,int result){
 report_from(parts[0].target.pid,parts[0].target.born,from_token,seq,mode,result,UB_POWER_REPORT_BYTES);
}
static const unsigned char other_token[16]={0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff};
/* SYS_SET_OPTION(AUTO_OFF) as engage's SYSTEM owner runs it: the check (0 admitted, -1 busy, a
 * refusal), then set with change chg; the packet's expiry for this request. */
static int request(uint32_t chg,int value,uint32_t expiry){
 uint32_t retry=0;int r=check(&options[0],value,&retry);
 if(r)return r;
 test_expiry=expiry;set(&options[0],value,chg);
 return 0;
}
/* The effect reported for change chg. */
static int effect_of(uint32_t chg,uint8_t effect){return fx.eff[UB_SYS_O_AUTO_OFF].chg==chg&&fx.eff[UB_SYS_O_AUTO_OFF].effect==effect;}
static int saved_as(uint32_t chg,int value){for(unsigned i=0;i<fx.stages&&i<FX_STAGES;i++)if(fx.stage[i].o==&options[0]&&fx.stage[i].chg==chg&&fx.stage[i].value==value)return 1;return 0;}
static struct ub_power_packet packet_now(void){
 struct ub_power_packet packet;int fd=open(UB_POWER_PACKET,O_RDONLY);
 assert(fd>=0&&read(fd,&packet,sizeof packet)==sizeof packet);close(fd);return packet;
}
static const char *dump_text(void){
 static char text[1024];struct ub_bus_json j;
 ub_bus_json_init(&j,(uint8_t *)text,0,sizeof text-1);ub_bus_json_begin(&j,0);ub_module_power.bus->dump(&ub_module_power,&j);ub_bus_json_end(&j);
 text[j.pos<sizeof text-1?j.pos:sizeof text-1]=0;return text;
}
static void boot_ready(void){
 start(&ub_module_power);assert(available&&!access(UB_POWER_TOKEN,F_OK)&&!access(UB_POWER_TOOL,F_OK));
 parts[0].target=(struct ub_target){.pid=77,.born=99,.verified=1};
 prepare(&parts[0],&parts[0].target);assert(parts[0].target.state[0]&&!parts[0].target.failed);
 parts[0].target.installed=1;control_step(0,0);assert(pending.active&&pending.mode==1&&forks==1&&effective<0);
 assert(packet_now().target_pid==77&&pending.target_pid==77&&pending.target_born==99);
 native_ack(token,pending.serial,1,UB_POWER_OK);assert(pending.reported&&effective<0);
 wait_ready=1;control_step(0,0);wait_ready=0;
 assert(!pending.active&&effective==1&&fx.avail[UB_SYS_O_AUTO_OFF]&&(fx.flags&UB_SYS_F_POWER_READY)&&reaps==1&&!kills&&!saves);
}
int main(void){
 char template[]="/tmp/ub820-power-supervisor-XXXXXX";unsigned cases=0;
 assert(mkdtemp(template));snprintf(directory,sizeof directory,"%s",template);
 snprintf(token_file,sizeof token_file,"%s/power.token",directory);
 snprintf(packet_file,sizeof packet_file,"%s/power.packet",directory);
 snprintf(tool_file,sizeof tool_file,"%s/power.tool",directory);
 reset();boot_ready();cases++;
 for(unsigned i=0;i<100;i++)control_step(0,0);
 assert(forks==1);cases++;
 /* E1: the effect starts only in the module pass, after the handler returned */
 assert(!request(7,0,seconds+4)&&!pending.active&&forks==1&&fx.kicks==1&&wanted.waiting);cases++;
 control_step(0,0);
 assert(pending.active&&pending.mode==0&&pending.chg==7&&pending.expires==seconds+4&&effective==1&&forks==2&&effect_of(7,UB_SYS_E_APPLYING));cases++;
 {struct ub_power_packet packet=packet_now();assert(packet.auto_off==0&&packet.expires==seconds+4&&packet.seq==pending.serial&&packet.target_pid==77&&ub_power_packet_valid(&packet));}
 /* E2: a second choice while the first is in flight is busy */
 {uint32_t retry=0;assert(check(&options[0],1,&retry)==-1&&retry);}cases++;
 /* E3: only the packet's own report from its own manager instance is taken */
 native_ack(other_token,pending.serial,0,UB_POWER_OK);control_step(0,0);assert(pending.active&&!pending.reported&&effective==1);cases++;
 native_ack(token,pending.serial+1,0,UB_POWER_OK);control_step(0,0);assert(pending.active&&!pending.reported&&effective==1);cases++;
 native_ack(token,pending.serial,1,UB_POWER_OK);control_step(0,0);assert(pending.active&&!pending.reported&&effective==1);cases++;
 report_from(78,99,token,pending.serial,0,UB_POWER_OK,UB_POWER_REPORT_BYTES);assert(!pending.reported);
 report_from(77,100,token,pending.serial,0,UB_POWER_OK,UB_POWER_REPORT_BYTES);assert(!pending.reported);
 report_from(77,99,token,pending.serial,0,UB_POWER_OK,UB_POWER_REPORT_BYTES-1);assert(!pending.reported&&reports.strays==6);cases++;
 native_ack(token,pending.serial,0,UB_POWER_OK);assert(pending.reported&&reports.recorded==2);
 native_ack(token,pending.serial,0,UB_POWER_OK);assert(reports.duplicates==1);   /* a cached re-send before the step */
 wait_ready=1;control_step(0,0);wait_ready=0;
 assert(!pending.active&&effective==0&&saves==1&&effect_of(7,UB_SYS_E_OK)&&saved_as(7,0));
 native_ack(token,reports.settled,0,UB_POWER_OK);control_step(0,0);   /* and after it: counted, no second save */
 assert(saves==1&&reports.duplicates==2&&reports.recorded==2&&strstr(dump_text(),"\"duplicates\":2")&&strstr(dump_text(),"\"dropped\":6"));cases++;
 /* the value already in effect: confirmed and saved for this change, no packet */
 assert(!request(8,0,seconds+4));control_step(0,0);assert(forks==2&&!pending.active&&effect_of(8,UB_SYS_E_OK)&&saved_as(8,0));cases++;
 /* a native non-OK is unknown with the producer's result, never a verified value */
 assert(!request(9,1,seconds+4));control_step(0,0);assert(pending.active&&forks==3);
 native_ack(token,pending.serial,1,UB_POWER_FPC_ERROR);control_step(0,0);
 assert(!pending.active&&blocked&&effective<0&&producer.pid>0&&kills==1&&effect_of(9,UB_SYS_E_UNKNOWN)&&fx.eff[UB_SYS_O_AUTO_OFF].code==UB_POWER_FPC_ERROR);cases++;
 wait_ready=1;control_step(0,0);assert(producer.pid==0&&kills==1&&reaps==3);cases++;
 /* E6: deadline at expiry + 1 s (DEADLINE), then a late OK of this very packet sets and saves once */
 reset();boot_ready();
 assert(!request(12,0,seconds+2));control_step(0,0);seconds+=2;control_step(0,0);
 assert(!blocked&&!pending.unknown&&pending.active&&effective==1&&kills==1);   /* at the expiry the producer is ended */
 seconds++;control_step(0,0);
 assert(blocked&&pending.unknown&&pending.active&&effective<0&&kills==1&&effect_of(12,UB_SYS_E_UNKNOWN)&&fx.eff[UB_SYS_O_AUTO_OFF].code==UB_SYS_EC_DEADLINE);cases++;
 native_ack(token,pending.serial,0,UB_POWER_OK);wait_ready=1;control_step(0,0);wait_ready=0;
 assert(!pending.active&&!blocked&&effective==0&&saves==1&&saved_as(12,0)&&effect_of(12,UB_SYS_E_OK)&&forks==2&&kills==1);
 native_ack(token,reports.settled,0,UB_POWER_OK);control_step(0,0);assert(saves==1&&reports.duplicates==1);cases++;
 /* a late non-OK leaves it unknown and saves nothing */
 reset();boot_ready();assert(!request(18,0,seconds+2));control_step(0,0);seconds+=3;control_step(0,0);
 assert(blocked&&pending.unknown&&pending.active);
 native_ack(token,pending.serial,0,UB_POWER_EXPIRED);wait_ready=1;control_step(0,0);wait_ready=0;
 assert(!pending.active&&blocked&&effective<0&&!saves&&effect_of(18,UB_SYS_E_UNKNOWN));cases++;
 /* E3: a newer choice after the deadline is admitted and retires the late-OK record, so a
  * late OK of the old packet never describes the newer choice */
 reset();boot_ready();assert(!request(19,0,seconds+2));control_step(0,0);seconds+=3;control_step(0,0);
 assert(pending.unknown&&pending.active);{uint32_t old=pending.serial;
  wait_ready=1;control_step(0,0);wait_ready=0;   /* the old producer reaped */
  assert(!request(20,1,seconds+9));control_step(0,0);assert(pending.active&&!pending.unknown&&pending.chg==20&&pending.mode==1&&pending.serial==old+1);
  native_ack(token,old,0,UB_POWER_OK);wait_ready=1;control_step(0,0);wait_ready=0;
  assert(pending.active&&!pending.reported&&effective<0&&!saves&&reports.strays==1);}cases++;
 reset();parts[0].target=(struct ub_target){.pid=77,.born=99,.verified=1};prepare(&parts[0],&parts[0].target);assert(parts[0].target.failed&&!hashes&&!maps);cases++;
 for(unsigned kind=0;kind<4;kind++){
  reset();start(&ub_module_power);parts[0].target=(struct ub_target){.pid=77,.born=99,.verified=1};
  wrong_manager=kind==0;wrong_base=kind==1;wrong_path=kind==2;wrong_library=kind==3;
  prepare(&parts[0],&parts[0].target);assert(parts[0].target.failed&&!parts[0].target.state[0]&&!forks);cases++;
 }
 reset();cohort185=1;boot_ready();assert(!parts[0].target.failed&&effective==1);cases++;
 reset();start(&ub_module_power);parts[0].target=(struct ub_target){.pid=77,.born=99,.verified=1};
 control_step(0,0);assert(!forks&&!initial_sent&&effective<0&&!fx.avail[UB_SYS_O_AUTO_OFF]);cases++;
 reset();boot_ready();parts[0].target.failed=1;control_step(0,0);
 assert(blocked&&effective<0&&forks==1&&!fx.avail[UB_SYS_O_AUTO_OFF]&&fx.eff[UB_SYS_O_AUTO_OFF].code==UB_SYS_EC_REPLACED);cases++;
 /* begin() could not start: FAILED (NOT_STARTED), the value in effect unchanged */
 reset();boot_ready();assert(!request(10,0,seconds+5));fork_failure=1;control_step(0,0);
 assert(!pending.active&&effective==1&&effect_of(10,UB_SYS_E_FAILED)&&fx.eff[UB_SYS_O_AUTO_OFF].code==UB_SYS_EC_NOT_STARTED&&!saves);cases++;
 reset();boot_ready();assert(!request(17,0,seconds+5));control_step(0,0);
 native_ack(token,pending.serial,0,UB_POWER_OK);wait_ready=1;wait_code=7;control_step(0,0);
 assert(effective==0&&!blocked&&!pending.active&&pending.producer_status==7);cases++;
 /* E5: a request of the old manager is given up (REPLACED); the new instance gets the configured policy */
 reset();boot_ready();parts[0].target.born=100;assert(!request(13,0,seconds+5));control_step(0,0);
 assert(pending.active);test_expiry=0;parts[0].target.born=101;control_step(0,0);
 assert(!pending.active&&!blocked&&effective<0&&kills==1&&!initial_sent&&forks==2&&fx.eff[UB_SYS_O_AUTO_OFF].code==UB_SYS_EC_REPLACED);
 control_step(0,0);assert(forks==2&&!initial_sent);
 wait_ready=1;control_step(0,0);wait_ready=0;assert(initial_sent&&pending.active&&pending.mode==1&&!pending.chg&&forks==3&&producer.pid>0);
 /* the replaced instance's report for this packet is dropped (its birth differs); the packet names the new one */
 report_from(77,100,token,pending.serial,1,UB_POWER_OK,UB_POWER_REPORT_BYTES);control_step(0,0);assert(pending.active&&!pending.reported&&effective<0);
 assert(packet_now().target_pid==77&&pending.target_born==101);
 native_ack(token,pending.serial,1,UB_POWER_OK);wait_ready=1;control_step(0,0);wait_ready=0;
 assert(!blocked&&effective==1&&!pending.active&&!saves);cases++;
 /* the previous wedge: deadline elapsed (unknown), then the manager restarts and gets the policy again */
 reset();boot_ready();assert(!request(14,0,seconds+2));control_step(0,0);seconds+=3;control_step(0,0);
 assert(blocked&&pending.unknown&&pending.active&&kills==1);
 test_expiry=0;parts[0].target.pid=78;parts[0].target.born=102;control_step(0,0);assert(!blocked&&!pending.active&&effective<0);
 wait_ready=1;control_step(0,0);wait_ready=0;assert(initial_sent&&pending.active&&pending.mode==1&&owner_pid==78&&packet_now().target_pid==78);
 report_from(77,99,token,pending.serial-1,0,UB_POWER_OK,UB_POWER_REPORT_BYTES);assert(!pending.reported&&effective<0);   /* the old instance's late OK */
 native_ack(token,pending.serial,1,UB_POWER_OK);wait_ready=1;control_step(0,0);wait_ready=0;
 assert(!pending.active&&!blocked&&effective==1);
 assert(!request(15,0,seconds+5));control_step(0,0);assert(pending.active&&pending.mode==0);cases++;
 /* E2b: a report before the producer is reaped settles at once; the next choice is busy until the
  * producer is reaped (no packet is written while it can still read one) */
 reset();boot_ready();assert(!request(51,0,seconds+9));control_step(0,0);assert(pending.active&&forks==2);
 native_ack(token,pending.serial,0,UB_POWER_OK);control_step(0,0);
 assert(!pending.active&&effective==0&&saves==1&&saved_as(51,0)&&producer.pid>0);
 assert(request(52,1,seconds+9)==-1);cases++;
 wait_ready=1;control_step(0,0);wait_ready=0;assert(!request(52,1,seconds+9));control_step(0,0);
 assert(producer.pid>0&&producer.serial==pending.serial&&forks==3&&pending.active&&pending.mode==1&&pending.chg==52);cases++;
 /* E4: the producer reaped without a report: the same packet again after 1 s, at most 3 times */
 reset();boot_ready();assert(!request(53,0,seconds+20));control_step(0,0);assert(forks==2);
 {struct ub_power_packet first=packet_now();
  wait_ready=1;control_step(0,0);assert(producer.pid==0&&pending.producer_done&&forks==2);   /* reaped: no replay within 1 s */
  for(unsigned i=1;i<=3;i++){seconds++;control_step(0,0);assert(forks==2+i&&pending.replays==i);seconds++;control_step(0,0);assert(producer.pid==0);}
  seconds+=2;control_step(0,0);assert(forks==5&&pending.replays==3&&pending.active);
  {struct ub_power_packet again=packet_now();assert(!memcmp(&first,&again,sizeof first));}}
 assert(strstr(dump_text(),"\"replays\":3"));
 native_ack(token,pending.serial,0,UB_POWER_OK);control_step(0,0);wait_ready=0;
 assert(!pending.active&&effective==0&&saves==1&&saved_as(53,0));cases++;
 /* no replay of an expired packet, nor for a replaced manager */
 reset();boot_ready();assert(!request(54,0,seconds+2));control_step(0,0);
 wait_ready=1;control_step(0,0);seconds+=2;control_step(0,0);assert(forks==2&&!pending.replays);
 reset();boot_ready();assert(!request(55,0,seconds+20));control_step(0,0);
 wait_ready=1;control_step(0,0);parts[0].target.born=200;seconds+=2;control_step(0,0);
 assert(pending.serial!=0&&pending.mode==1&&!pending.replays&&pending.target_born==200);cases++;
 /* E2: an OK recorded just before the manager is replaced is that manager's outcome:
  * settled (saved) before the owner change retires the request; the replacement gets the new choice */
 reset();boot_ready();assert(!request(61,0,seconds+9));control_step(0,0);
 native_ack(token,pending.serial,0,UB_POWER_OK);parts[0].target.born=300;wait_ready=1;control_step(0,0);wait_ready=0;
 assert(saves==1&&saved_as(61,0)&&auto_off==0);
 assert(owner_born==300&&pending.active&&pending.mode==0&&pending.target_born==300&&packet_now().auto_off==0);cases++;
 /* E1: the deadline is judged when the report arrived, not when the step settles it */
 reset();boot_ready();assert(!request(62,0,seconds+2));control_step(0,0);
 seconds+=3;native_ack(token,pending.serial,0,UB_POWER_OK);seconds++;wait_ready=1;control_step(0,0);wait_ready=0;
 assert(!pending.active&&effective==0&&saves==1&&!blocked);   /* late: unknown first, then the late OK set it */
 assert(strstr(fx.opt_note[UB_SYS_O_AUTO_OFF],"after its deadline"));
 reset();boot_ready();assert(!request(63,0,seconds+2));control_step(0,0);
 seconds+=2;native_ack(token,pending.serial,0,UB_POWER_OK);seconds+=2;wait_ready=1;control_step(0,0);wait_ready=0;
 assert(!pending.active&&effective==0&&saves==1&&effect_of(63,UB_SYS_E_OK)&&fx.eff[UB_SYS_O_AUTO_OFF].calls>=2);
 assert(!strstr(fx.opt_note[UB_SYS_O_AUTO_OFF],"after its deadline"));   /* in time: never unknown in between */
 cases++;
 /* m5: a duplicate is the last settled packet from its own target, all four fields */
 {unsigned seq=reports.settled,d=reports.duplicates,x=reports.strays;
  native_ack(token,seq,1,UB_POWER_OK);report_from(77,98,token,seq,0,UB_POWER_OK,UB_POWER_REPORT_BYTES);report_from(76,99,token,seq,0,UB_POWER_OK,UB_POWER_REPORT_BYTES);
  assert(reports.duplicates==d&&reports.strays==x+3);
  native_ack(token,seq,0,UB_POWER_OK);assert(reports.duplicates==d+1&&saves==1);}cases++;
 /* switched off (start never ran): every report is dropped; a choice is unavailable */
 reset();parts[0].target=(struct ub_target){.pid=77,.born=99,.verified=1};
 native_ack(token,1,1,UB_POWER_OK);assert(!pending.reported&&reports.strays==1&&!reports.recorded);
 {uint32_t retry=0;assert(check(&options[0],0,&retry)==UB_SYS_R_UNAVAILABLE);}cases++;
 remove_files();assert(!rmdir(directory));
 printf("power_test passed (%u scenarios)\n",cases);return 0;
}
