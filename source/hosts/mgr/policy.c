/* Native automatic-standby policy. Control runs only at the manager's post-EV
 * message classifier; all other calls retain native behavior. No periodic thread, fake
 * key, EEPROM write, or FPC call from the helper/producer.
 *
 * The request arrives on the power wake lane (features/power/power_lane.h); every
 * outcome goes back to engage as one REPORT on engage.sock (features/power/power_report.h,
 * ub_bus_report: connect, send, close, never waits). A report that cannot be delivered
 * is left to engage's replay of the same packet, which this file answers from its cache. */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/syscall.h>
#include "features/power/power_lane.h"
#include "features/power/power_report.h"
#include "platform/bus/bus.h"
#include "platform/bus/ops.h"
#include "platform/os/payload_time.h"
#include "platform/log/log.h"
#include "generated/build_info.h"

int (*ub_original_power_dispatch)(void *);
int (*ub_original_power_eep_read)(void *,unsigned,unsigned);
int (*ub_original_power_fpc_auto)(unsigned,unsigned);
void (*ub_native_power_configure)(void *);
uintptr_t ub_power_owner_return;

#define CTX_MESSAGE 0x34b4u
#define CTX_ACTIVE_MESSAGE 0x3cc4u
#define CTX_QUEUE 0x5534u
#define CTX_ARMED 0x750u
#define EEP_AUTO_OFF 0x70c3u
struct power_observation {int eep_seen,eep_rc,fpc_seen,fpc_rc,fpc_bad;unsigned enable,code;};
static uint32_t desired_off,apply_tid;
static struct power_observation observation;
static unsigned char cached_token[16];
static uint32_t cached_seq,cached_choice;
static int cached_result,have_cache;
static struct power_observation cached_observation;

#ifdef UB_POWER_POLICY_TEST
extern int ub_power_test_token(unsigned char [16]);
extern int ub_power_test_now(uint32_t *);
extern uint32_t ub_power_test_tid(void);
extern uint32_t ub_power_test_pid(void);
extern uintptr_t ub_power_test_caller(void);
extern int ub_power_test_send(const uint8_t body[UB_POWER_REPORT_BYTES]);
#define read_token ub_power_test_token
#define power_now ub_power_test_now
#define power_tid ub_power_test_tid
#define power_pid ub_power_test_pid
#define send_report ub_power_test_send
#else
static uint32_t power_tid(void){return (uint32_t)syscall(SYS_gettid);}
/* The kernel's thread-group id, not a libc cache: the process the packet must name. */
static uint32_t power_pid(void){return (uint32_t)syscall(SYS_getpid);}
static int power_now(uint32_t *now){return ub_payload_now(now);}
static int read_token(unsigned char token[16]){
 int fd=open(UB_POWER_TOKEN,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);size_t done=0;ssize_t n;unsigned char extra;
 if(fd<0)return -1;
 while(done<16){do{n=read(fd,token+done,16-done);}while(n<0&&errno==EINTR);if(n<=0){close(fd);return -1;}done+=(size_t)n;}
 do{n=read(fd,&extra,1);}while(n<0&&errno==EINTR);
 {int rc=n!=0;if(close(fd))rc=1;return rc?-1:0;}
}
static int send_report(const uint8_t body[UB_POWER_REPORT_BYTES]){
 return ub_bus_report(UB_BUS_SVC_ENGAGE,UB_BUS_ROLE_MGR,UB_BUS_ROLE_ENGAGE,UB_SYS_POWER_REPORT,body,UB_POWER_REPORT_BYTES);
}
#endif
/* One REPORT for this packet; not delivered (-1) is left to engage's replay. */
static void report(const struct ub_power_packet *p,int result,const struct power_observation *o,int cached){
 struct ub_power_report r;uint8_t body[UB_POWER_REPORT_BYTES];
 memcpy(r.token,p->token,sizeof r.token);r.seq=p->seq;r.choice=p->auto_off;r.result=result;
 r.eep_seen=(uint32_t)o->eep_seen;r.eep_rc=o->eep_rc;r.fpc_seen=(uint32_t)o->fpc_seen;r.fpc_rc=o->fpc_rc;r.cached=cached?1u:0u;
 ub_power_report_encode(body,&r);
 (void)send_report(body);
}

static int observing(void){uint32_t tid=__atomic_load_n(&apply_tid,__ATOMIC_ACQUIRE);return tid&&tid==power_tid();}
int ub_hook_power_eep_read(void *out,unsigned length,unsigned key){
 int rc=ub_original_power_eep_read?ub_original_power_eep_read(out,length,key):-1;
 if(key==EEP_AUTO_OFF&&length==1){
  if(observing()){observation.eep_seen++;observation.eep_rc=rc;}
  if(!rc&&out&&__atomic_load_n(&desired_off,__ATOMIC_ACQUIRE))*(unsigned char *)out=2;
 }
 return rc;
}
int ub_hook_power_fpc_auto(unsigned enabled,unsigned code){
 int rc=ub_original_power_fpc_auto?ub_original_power_fpc_auto(enabled,code):-1;
 if(observing()){
  observation.fpc_seen++;if(!observation.fpc_bad)observation.fpc_rc=rc;observation.fpc_bad|=rc!=0;
  observation.enable=enabled;observation.code=code;
 }
 return rc;
}

static int apply_control(const struct ub_power_packet *p,void *ctx){
 uint32_t previous=__atomic_load_n(&desired_off,__ATOMIC_ACQUIRE),tid=power_tid();int result=UB_POWER_OK;
 memset(&observation,0,sizeof observation);
 if(!tid||!ub_native_power_configure||!ub_original_power_eep_read||!ub_original_power_fpc_auto)return UB_POWER_CONTEXT_ERROR;
 __atomic_store_n(&desired_off,p->auto_off?0u:1u,__ATOMIC_RELEASE);
 __atomic_store_n(&apply_tid,tid,__ATOMIC_RELEASE);
 ub_native_power_configure(ctx);
 __atomic_store_n(&apply_tid,0u,__ATOMIC_RELEASE);
 if(observation.eep_seen&&observation.eep_rc)result=UB_POWER_EEP_ERROR;
 else if(observation.fpc_bad)result=UB_POWER_FPC_ERROR;
 else if(!p->auto_off&&(!observation.fpc_seen||observation.enable||observation.code||*(uint32_t *)((unsigned char *)ctx+CTX_ARMED)))result=UB_POWER_FPC_ERROR;
 else if(p->auto_off&&!observation.eep_seen&&!observation.fpc_seen)result=UB_POWER_CONTEXT_ERROR;
 /* Failed native outcome is not a reason to invent a second FPC operation.
  * Restore our software policy only; physical/native state remains unknown. */
 if(result)__atomic_store_n(&desired_off,previous,__ATOMIC_RELEASE);
 return result;
}

/* Returns 1 for our private sender namespace, including malformed controls: such
 * bytes must never be handed to the stock message dispatcher. The order:
 * (1) namespace, queue, length, owner return; (2) a well-formed
 * packet of this engage run's token, else dropped silently; (3) the native
 * context, the packet's target being this process included, else a CONTEXT report
 * and no effect; (4) the cached result of this very packet, re-sent even after its
 * expiry, while an older or contradicting one gets nothing; (5) expiry, an EXPIRED
 * report; (6) only now a new apply, cached and reported. */
static int consume_control(void *ctx,void *message,uintptr_t caller){
 uint32_t *header=message,now;unsigned char token[16];struct ub_power_packet packet;int result;
 static const struct power_observation none;
 if(!message||header[1]!=UB_POWER_SENDER)return 0;
 if(header[0]!=UB_POWER_QUEUE)return 1;
 if(header[2]!=sizeof packet)return 1;
 if(!ctx||!ub_power_owner_return||(caller&~(uintptr_t)1)!=(ub_power_owner_return&~(uintptr_t)1))return 1;
 memcpy(&packet,(unsigned char *)message+16,sizeof packet);
 if(read_token(token))return 1;
 if(!ub_power_packet_valid(&packet)||memcmp(packet.token,token,16))return 1;
 /* Validate every delivery, including duplicates: a cached acknowledgement
  * must not conceal a current native context mismatch. */
 if(packet.target_pid!=power_pid()||message!=(unsigned char *)ctx+CTX_MESSAGE||
    *(uint32_t *)((unsigned char *)ctx+CTX_QUEUE)!=UB_POWER_QUEUE){
  report(&packet,UB_POWER_CONTEXT_ERROR,&none,0);return 1;
 }
 if(have_cache&&memcmp(cached_token,token,16))have_cache=0;
 if(have_cache&&packet.seq<=cached_seq){
  if(packet.seq==cached_seq&&packet.auto_off==cached_choice)report(&packet,cached_result,&cached_observation,1);
  return 1;
 }
 /* the clock only now: a context report and a cached re-send need none; a new apply does */
 if(power_now(&now))return 1;
 if(!packet.expires||(int32_t)(now-packet.expires)>=0){report(&packet,UB_POWER_EXPIRED,&none,0);return 1;}
 result=apply_control(&packet,ctx);
 memcpy(cached_token,token,16);cached_seq=packet.seq;cached_choice=packet.auto_off;
 cached_result=result;cached_observation=observation;have_cache=1;
 report(&packet,result,&observation,0);
 return 1;
}

/* the payload's identity line in the one RAM log, once, at its first Helper code path */
static uint32_t identity_said;
static void payload_identity(void){
 if(!__atomic_load_n(&identity_said,__ATOMIC_ACQUIRE)&&!__atomic_exchange_n(&identity_said,1,__ATOMIC_ACQ_REL))
  (void)ub_log_payload_identity("mgr","power_policy",UB_HELPER_VERSION,(unsigned)UB_BUILD_ID);
}
int ub_hook_power_dispatch(void *ctx){
 uintptr_t caller;void *message;
 payload_identity();   /* errno kept by the primitive */
#ifdef UB_POWER_POLICY_TEST
 caller=ub_power_test_caller();
#else
 caller=(uintptr_t)__builtin_return_address(0);
#endif
 if(!ub_original_power_dispatch)return -1;
 if(!ctx)return ub_original_power_dispatch(ctx);
 memcpy(&message,(unsigned char *)ctx+CTX_ACTIVE_MESSAGE,sizeof message);   /* the native word, by bytes on any host */
 /* Unlike an EV_get_message entry hook, this boundary also sees a packet
  * returned by a receive call already in progress when hooks were installed.
  * Native return0 means handled: the unchanged owner loop proceeds normally. */
 if(consume_control(ctx,message,caller))return 0;
 return ub_original_power_dispatch(ctx);
}
