/* Auto power-off policy. All native changes execute on the manager's own EV
 * thread. The supervisor sends one command per change; no keep-alive timer,
 * repeated key, EEPROM write or periodic reapplication.
 *
 * The choice is the SYSTEM option AUTO_OFF of class EFFECT:
 * SYS_SET_OPTION admits it (check: busy while a request is in flight
 * or its producer is not reaped yet), set records it, and the module pass
 * starts the effect. The request goes down the EV wake lane (power_lane.h): a
 * packet in RAM that names its apl_mgr by process id, sent by the producer
 * tools/events. The result comes back as the REPORT UB_SYS_POWER_REPORT on
 * engage.sock (power_report.h). The bus handler only records a report; the
 * module's step acts on it:
 *  - a report is taken only from the apl_mgr incarnation the packet was aimed
 *    at, for the packet's token, seq and choice, and only once: a later one
 *    for the same packet (a replay's cached re-send) is counted, no effect;
 *  - the report settles whenever it arrives; the producer's exit is not the
 *    outcome, its reaping only frees the next packet write;
 *  - a producer reaped without a report is run again on the same packet
 *    after 1 s, at most 3 times, while the packet is unexpired and its
 *    target unchanged;
 *  - no report by the packet's expiry + 1 s, judged when the report arrived:
 *    unknown (DEADLINE). A later OK for that very packet from the same target
 *    still sets the value and saves it once; a later non-OK leaves it
 *    unknown. The late-OK record is retired by every newer request and by a
 *    new manager instance, which retires the request (unknown, REPLACED) and
 *    gets the configured policy.
 * Only a confirmed OK of a choice made through the bus is saved
 * (ub_config_stage); the policy sent at start or to a new manager is not. */
#define _GNU_SOURCE
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "platform/supervisor/engage_bus.h"
#include "generated/payloads.h"
#include "generated/tools.h"
#include "platform/bus/bus.h"
#include "platform/bus/ops.h"
#include "power_lane.h"
#include "power_report.h"
#include "library_guards.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define ID "power"
#define OPT UB_SYS_O_AUTO_OFF
static int auto_off=1,effective=-1,available,blocked,initial_sent,owner_pid;
static unsigned long long owner_born;
static unsigned char token[16];static uint32_t serial;
#define REPLAY_MAX 3u          /* producer runs of one packet after the first */
#ifndef UB_POWER_EXPIRY
#define UB_POWER_EXPIRY(now) ((now)+15u)   /* a packet's expiry: its window for the manager's EV thread */
#endif
#define REPLAY_GAP_MS 1000u    /* after the previous run was reaped */
#define RAM_PATH 160
static struct {
 int active,unknown,mode,producer_done,producer_status;uint32_t serial,expires;
 uint32_t chg;                                    /* the SYSTEM change it carries (0: the module's own) */
 int target_pid;unsigned long long target_born;   /* the manager instance the packet names */
 unsigned replays;unsigned long long reaped_ms;   /* runs after the first; when the last was reaped */
 int reported;struct ub_power_report report;      /* recorded by the bus handler for the step */
 uint32_t reported_s;                             /* when it was recorded (the deadline is judged then) */
} pending;
/* An admitted choice the module pass has not started yet (set). */
static struct { int waiting,value;uint32_t chg; } wanted;
/* The EV producer of the latest request. Kept apart from pending, which is
 * cleared on a new manager instance: the child must still be reaped, and no
 * new packet is written while an older producer can still read one. */
static struct { pid_t pid; uint32_t serial; int killed; } producer;
/* For "engage ctl dump engage": reports recorded, counted without effect
 * (the last settled packet again, from its own target), and dropped (no such
 * packet, another target, an older engage run's token, malformed, or a
 * duplicate of a packet older than the last settled one); the identity of the
 * last settled packet. */
static struct { unsigned recorded,duplicates,strays,replays; uint32_t settled,choice,pid; unsigned long long birth; } reports;
static struct ub_part parts[];
static const struct ub_option options[];
struct ub_module ub_module_power;
static uint32_t now_seconds(void){return (uint32_t)(ub_now_ms()/1000u);}
static const char *mode_name(int mode){return mode?"on":"off";}
static int ram_file(const char *path,const void *data,size_t size,int mode){
 char temp[RAM_PATH];int fd,rc=0;size_t used=0;
 if(snprintf(temp,sizeof temp,"%s.tmp-%ld",path,(long)getpid())>=(int)sizeof temp)return -1;
 unlink(temp);fd=open(temp,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,mode);if(fd<0)return -1;
 while(used<size){ssize_t n=write(fd,(const char *)data+used,size-used);if(n<0&&errno==EINTR)continue;if(n<=0){rc=-1;break;}used+=(size_t)n;}
 if(close(fd))rc=-1;
 if(rc||rename(temp,path)){unlink(temp);return -1;}return 0;
}
/* The option row: offered while native control is ready (the hook installed in a verified manager). */
static void publish_avail(void){
 struct ub_target *t=&parts[0].target;
 int ready=available&&t->installed&&!t->failed&&t->verified==1&&!parts[0].tripped;
 ub_sys_avail(OPT,ready);ub_sys_flag(UB_SYS_F_POWER_READY,ready);
}
static void unknown(const char *why,uint16_t code){
 if(effective<0&&blocked&&pending.unknown)return;
 effective=-1;blocked=1;pending.unknown=1;
 ub_sys_effect(OPT,pending.chg,UB_SYS_E_UNKNOWN,-1,code);ub_sys_option_note(OPT,"%s",why);
 ub_log(ID,UB_ALWAYS,"auto power-off result unknown: %s; no automatic resend",why);
}
static void clean_producer(void){
 if(ub_child_sanitize(0))_exit(126);
 umask(077);
 execl(UB_POWER_TOOL,"events",UB_POWER_PACKET,(char *)0);_exit(127);
}
/* One run of the producer on the packet file as it is. */
static int run_producer(void){
 pid_t child=fork();
 if(!child)clean_producer();
 if(child<0)return -1;
 producer.pid=child;producer.serial=pending.serial;producer.killed=0;
 return 0;
}
/* A new packet for the manager instance checked now (owner_pid, owner_born), carrying change chg.
 * A late-OK record (an unknown request) is retired first: a late OK never describes a newer choice. */
static int begin(int mode,uint32_t chg,uint32_t expires){
 struct ub_power_packet packet;
 if((pending.active&&!pending.unknown)||!available||producer.pid>0||mode<0||mode>1||owner_pid<=0)return -1;
 if(pending.active)memset(&pending,0,sizeof pending);
 if(!expires)expires=now_seconds()+15u;
 if((int32_t)(now_seconds()-expires)>=0)return -1;
 if(serial==UINT32_MAX){unknown("control sequence exhausted",UB_SYS_EC_NOT_STARTED);return -1;}
 memset(&packet,0,sizeof packet);packet.magic=UB_POWER_MAGIC;packet.version=UB_POWER_VERSION;
 memcpy(packet.token,token,sizeof token);packet.seq=++serial;packet.auto_off=(uint32_t)mode;packet.expires=expires;
 packet.target_pid=(uint32_t)owner_pid;
 if(ram_file(UB_POWER_PACKET,&packet,sizeof packet,0600))return -1;
 memset(&pending,0,sizeof pending);pending.active=1;pending.mode=mode;pending.serial=serial;pending.expires=expires;pending.chg=chg;
 pending.target_pid=owner_pid;pending.target_born=owner_born;
 if(run_producer()){memset(&pending,0,sizeof pending);return -1;}
 ub_sys_effect(OPT,chg,UB_SYS_E_APPLYING,effective,0);
 ub_log(ID,UB_INFO,"queued native policy request %u: %s (owner PID%d)",serial,mode_name(mode),owner_pid);return 0;
}
static void producer_poll(void){
 int status,code;pid_t rc;if(producer.pid<=0)return;
 do{rc=waitpid(producer.pid,&status,WNOHANG);}while(rc<0&&errno==EINTR);
 if(rc==producer.pid)code=WIFEXITED(status)?WEXITSTATUS(status):128+WTERMSIG(status);
 else if(rc<0&&errno==ECHILD)code=-1;
 else return;
 if(pending.active&&pending.serial==producer.serial){pending.producer_done=1;pending.producer_status=code;pending.reaped_ms=ub_now_ms();}
 if(code&&!producer.killed)ub_log(ID,UB_ALWAYS,"EV producer ended with status %d; the manager's report remains authoritative",code);
 producer.pid=0;
}
/* A producer past its request's deadline, or of a request already settled or
 * given up, cannot help any more: end it so the next request is not held back. */
static void producer_expire(void){
 if(producer.pid<=0||producer.killed)return;
 if(pending.active&&!pending.reported&&pending.serial==producer.serial&&(int32_t)(now_seconds()-pending.expires)<0)return;
 if(!kill(producer.pid,SIGKILL)||errno==ESRCH){
  producer.killed=1;
  ub_log(ID,reports.settled==producer.serial?UB_INFO:UB_ALWAYS,"EV producer PID%d for request %u stopped: its request is settled or past its deadline",(int)producer.pid,producer.serial);
 }
}
/* The same packet again: its producer was reaped, no report
 * came, the packet is unexpired and its manager instance unchanged (a change
 * clears pending first), at least REPLAY_GAP_MS after the reaping. */
static void replay(void){
 if(!pending.active||pending.reported||pending.unknown||!pending.producer_done||producer.pid>0)return;
 if(pending.replays>=REPLAY_MAX||(int32_t)(now_seconds()-pending.expires)>=0)return;
 if(pending.target_pid!=owner_pid||pending.target_born!=owner_born)return;
 if(ub_now_ms()-pending.reaped_ms<REPLAY_GAP_MS)return;
 if(run_producer())return;                 /* tried again on the next tick */
 pending.replays++;pending.producer_done=0;reports.replays++;
 ub_log(ID,UB_ALWAYS,"no report for native policy request %u: its packet sent again (%u of %u)",pending.serial,pending.replays,REPLAY_MAX);
}
/* The step's half of a report the bus handler recorded. */
static void settle(void){
 const struct ub_power_report *r=&pending.report;int late;
 if(!pending.active||!pending.reported)return;
 late=pending.unknown;
 pending.active=0;reports.settled=pending.serial;reports.choice=(uint32_t)pending.mode;
 reports.pid=(uint32_t)pending.target_pid;reports.birth=pending.target_born;
 if(r->result!=UB_POWER_OK){
  if(late)ub_log(ID,UB_ALWAYS,"late native report for request %u: result %d; the outcome stays unknown",pending.serial,(int)r->result);
  else{
   /* a native non-OK is unknown, never a verified value */
   effective=-1;blocked=1;
   ub_sys_effect(OPT,pending.chg,UB_SYS_E_UNKNOWN,-1,(uint16_t)(r->result&0xff));
   ub_sys_option_note(OPT,"native policy change was not confirmed (result %d)",(int)r->result);
   ub_log(ID,UB_ALWAYS,"auto power-off result unknown: native result %d; no automatic resend",(int)r->result);
  }
  return;
 }
 effective=pending.mode;auto_off=effective;blocked=0;
 ub_sys_effect(OPT,pending.chg,UB_SYS_E_OK,effective,0);
 ub_sys_option_note(OPT,"%s",late?"confirmed after its deadline":"");
 /* only a choice made through the bus is saved, once, also when its OK came late */
 if(pending.chg)ub_config_stage(&options[0],effective,UB_STORE_NOW,pending.chg);
 ub_log(ID,UB_ALWAYS,"auto power-off %s confirmed by manager thread%s (EEP %u/%d, FPC %u/%d)",mode_name(effective),late?" after its deadline":"",
        (unsigned)r->eep_seen,(int)r->eep_rc,(unsigned)r->fpc_seen,(int)r->fpc_rc);
}
/* No report by the packet's expiry + 1 s: unknown; pending stays as the late-OK record. A report
 * is judged by when the bus handler recorded it, not by when the step comes round to it. */
static void deadline(void){
 uint32_t at=pending.reported?pending.reported_s:now_seconds();
 if(pending.active&&!pending.unknown&&(int32_t)(at-(pending.expires+1u))>=0)unknown("native acknowledgement deadline elapsed",UB_SYS_EC_DEADLINE);
}
/* The module pass: an admitted choice starts once no request is in flight and no producer runs.
 * The value already in effect needs no packet: it is confirmed and saved at once. */
static void start_wanted(void){
 if(!wanted.waiting||(pending.active&&!pending.unknown)||producer.pid>0)return;
 if(!available||owner_pid<=0)return;      /* the manager is not ready: it waits for the instance */
 wanted.waiting=0;initial_sent=1;   /* a choice sent to this instance is its policy */
 if(wanted.value==effective&&!pending.active){
  ub_sys_effect(OPT,wanted.chg,UB_SYS_E_OK,effective,0);ub_sys_option_note(OPT,"already applied");
  ub_config_stage(&options[0],effective,UB_STORE_NOW,wanted.chg);
  return;
 }
 if(begin(wanted.value,wanted.chg,UB_POWER_EXPIRY(now_seconds()))){
  ub_sys_effect(OPT,wanted.chg,UB_SYS_E_FAILED,effective,UB_SYS_EC_NOT_STARTED);
  ub_sys_option_note(OPT,"request could not be sent");
  ub_log(ID,UB_ALWAYS,"auto power-off %s: request could not be sent",mode_name(wanted.value));
 }
}
static void prepare(struct ub_part *part,struct ub_target *target){
 char program_sha[65],program_path[64];const struct ub_payload_variant *variant;int firmware185;
 if(!available){target->failed=1;return;}
 if(target->state[0])return;
 snprintf(program_path,sizeof program_path,"/proc/%d/exe",target->pid);
 if(ub_hash_file(program_path,program_sha)||(variant=ub_payload_variant(part->payload,program_sha))==0){target->failed=1;ub_log(ID,UB_ALWAYS,"native power control unavailable: manager build differs");return;}
 firmware185=!strcmp(variant->firmware,"1.85");
 for(unsigned i=0;i<UB_POWER_LIBRARY_GUARD_COUNT;i++){
  const struct ub_power_library_guard *guard=&ub_power_library_guards[i];char suffix[64],mapped[256],sha[65],allowed[256];uint32_t base;
  snprintf(suffix,sizeof suffix,"/%s",guard->name);base=ub_map_base(target->pid,suffix,mapped,sizeof mapped);
  if(base!=guard->base)goto rejected;
  snprintf(allowed,sizeof allowed,"/usr2/dtvrec/lib/%s",guard->name);
  if(strcmp(mapped,allowed)){snprintf(allowed,sizeof allowed,"/usr/dtvrec/lib/%s",guard->name);if(strcmp(mapped,allowed))goto rejected;}
  if(ub_hash_file(mapped,sha)||strcmp(sha,firmware185?guard->sha185:guard->sha182))goto rejected;
  continue;
 rejected:
  target->failed=1;ub_log(ID,UB_ALWAYS,"native power control unavailable: %s mapping or exact library hash differs",guard->name);return;
 }
 target->state[0]=1;
}
static void control_step(struct ub_part *part,struct ub_target *unused){
 struct ub_target *target=&parts[0].target;(void)part;(void)unused;
 producer_poll();
 if(!available)return;
 /* A report recorded from the instance its packet named is that instance's outcome even if the
  * instance has gone since: settle it before the owner checks retire the request. */
 deadline();
 settle();
 publish_avail();
 if(!target->installed||target->failed||target->verified!=1||parts[0].tripped){
  if(!blocked&&(effective>=0||initial_sent))unknown("manager hook is not available",UB_SYS_EC_REPLACED);
  return;
 }
 if(owner_pid!=target->pid||owner_born!=target->born){
  /* The request belonged to the previous manager. Its outcome stays unknown,
   * but it must not block the new instance: that one starts from its stock
   * policy and receives the configured one like any new manager. */
  if(pending.active){if(!pending.unknown)unknown("manager instance changed during request",UB_SYS_EC_REPLACED);memset(&pending,0,sizeof pending);}
  owner_pid=target->pid;owner_born=target->born;effective=-1;initial_sent=0;blocked=0;
 }
 if(!initial_sent&&producer.pid<=0&&!wanted.waiting){
  initial_sent=1;
  if(begin(auto_off,0,UB_POWER_EXPIRY(now_seconds())))unknown("initial policy request could not be sent",UB_SYS_EC_NOT_STARTED);
 }
 start_wanted();
 replay();
 producer_expire();
}
static void pass(struct ub_module *m){(void)m;control_step(0,0);}
static void start(struct ub_module *module){
 int fd;size_t done=0;(void)module;
 fd=open("/dev/urandom",O_RDONLY|O_CLOEXEC);if(fd<0)goto failed;
 while(done<sizeof token){ssize_t n=read(fd,token+done,sizeof token-done);if(n<0&&errno==EINTR)continue;if(n<=0){close(fd);goto failed;}done+=(size_t)n;}
 close(fd);
 if(ram_file(UB_POWER_TOKEN,token,sizeof token,0600)||ram_file(UB_POWER_TOOL,ub_tool_events,ub_tool_events_size,0700))goto failed;
 available=1;return;
 failed:available=0;ub_log(ID,UB_ALWAYS,"native power control unavailable: RAM preparation failed");
 ub_sys_option_note(OPT,"native power control unavailable");
}
/* The bus handler: records a report for the step (settle), nothing else. It runs between module
 * ticks (platform/supervisor/engage_bus.c), also while the module is off (available 0: dropped). */
static void on_report(const struct ub_bus_peer *peer,const uint8_t *body,uint16_t len){
 struct ub_power_report r;
 if(!available||ub_power_report_decode(&r,body,len)||memcmp(r.token,token,sizeof token)){reports.strays++;return;}
 if(pending.active&&peer->pid==(uint32_t)pending.target_pid&&peer->birth==pending.target_born&&
    r.seq==pending.serial&&r.choice==(uint32_t)pending.mode){
  if(pending.reported){reports.duplicates++;return;}
  pending.reported=1;pending.report=r;pending.reported_s=now_seconds();reports.recorded++;return;
 }
 if(r.seq==reports.settled&&r.choice==reports.choice&&peer->pid==reports.pid&&peer->birth==reports.birth)reports.duplicates++;
 else reports.strays++;
}
static void bus_request(struct ub_module *module,struct ub_bus_call *call){
 uint16_t len=0;const uint8_t *body=ub_bus_call_body(call,&len);(void)module;
 if(ub_bus_call_op(call)->op==UB_SYS_POWER_REPORT)on_report(ub_bus_call_peer(call),body,len);
}
static void bus_dump(struct ub_module *module,struct ub_bus_json *j){
 (void)module;
 ub_bus_json_i32(j,"effective",effective);
 ub_bus_json_bool(j,"blocked",blocked);
 ub_bus_json_u32(j,"seq",pending.active?pending.serial:0u);
 ub_bus_json_u32(j,"chg",pending.active?pending.chg:0u);
 ub_bus_json_bool(j,"late",pending.active&&pending.unknown);
 ub_bus_json_u32(j,"target_pid",pending.active?(uint32_t)pending.target_pid:0u);
 ub_bus_json_u32(j,"reports",reports.recorded);
 ub_bus_json_u32(j,"duplicates",reports.duplicates);
 ub_bus_json_u32(j,"dropped",reports.strays);
 ub_bus_json_u32(j,"replays",reports.replays);
}
/* SYS_SET_OPTION(AUTO_OFF): busy while a request is in flight (a late-OK record is not one: a newer
 * request retires it) or its producer is not reaped yet (no packet is replaced before that). */
static int check(const struct ub_option *o,int value,uint32_t *retry_ms){
 (void)o;(void)value;
 if(!available)return UB_SYS_R_UNAVAILABLE;
 if(wanted.waiting||(pending.active&&!pending.unknown)||producer.pid>0){*retry_ms=500;return -1;}
 return 0;
}
static void set(const struct ub_option *o,int value,uint32_t chg){
 (void)o;wanted.waiting=1;wanted.value=value;wanted.chg=chg;
 ub_engage_kick(&ub_module_power);
}
static const struct ub_bus_op bus_ops[]={
 {UB_SYS_POWER_REPORT,UB_BUS_K_REPORT,0,UB_POWER_REPORT_BYTES,UB_POWER_REPORT_BYTES,UB_BUS_ROLE_BIT(UB_BUS_ROLE_MGR),0},
};
static const struct ub_module_bus bus={bus_ops,sizeof bus_ops/sizeof *bus_ops,bus_request,bus_dump,0,0,0,0,0,pass};
static const char *const names[]={UB_SYS_VALUES_AUTO_OFF(UB_SYS_VALUE_NAME) 0};
static const struct ub_option options[]={{"auto_off",0,1,&auto_off,names,UB_SYS_O_AUTO_OFF},{0,0,0,0,0,0}};
static struct ub_part parts[]={
 {"policy","apl_mgr",UB_SHA256_APL_MGR,&ub_payload_power_policy,1,prepare,0,{0},0,0,0},
 {"control",0,0,0,0,0,control_step,{0},0,0,0},
};
struct ub_module ub_module_power={ID,"Idle auto power-off: stock policy or disabled; manual power unchanged",1,options,start,parts,2,0,0,&bus,check,set};
