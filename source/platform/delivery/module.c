/* Shared native-loader support: the pre-main loader (premain.c) for every
 * Class A child, its launch plans (platform/delivery/premain.c) and the launchers in
 * apl_medm and apl_mgr that start the children with it. Region policy and
 * the precise clock are clients: their units are in apl_bdv's plan. A child
 * whose plan has no ptrace parts left is never stopped (injector refusal).
 *
 * launch.cfg (bd_launch.h) is one record {policy, programs, flags}; its key is
 * the file itself: the record is rewritten unless the file on disk is exactly
 * the record of now (a private regular file of its size, read back), and
 * always by a full publication. flags carries the launch requests of the
 * plans just published (ub_premain_launch: a flag only beside the plan whose
 * unit asked for it, so the record is written after the plans) and this
 * module's one state, the native EV debug request: in a diagnostic build (UB_CTL_MUTATIONS)
 * the CTL mutation SYS_DIAG_NATIVE_EV sets it and is answered only after the
 * record that carries it was renamed into place (REFUSED, nothing changed,
 * when it cannot be); a public build has no such op (E_OP) and writes 0. The
 * state lives as long as this engage: a restart publishes 0 again. */
#define _GNU_SOURCE
#include "platform/supervisor/ub.h"
#include "generated/assets.h"
#include "generated/payloads.h"
#include "native_wait.h"
#include "bd_launch.h"
#include "premain.h"
#include "platform/os/private_record.h"   /* the record on disk, read back exactly */
#include "platform/supervisor/system.h"   /* UB_SYS_R_* */
#include "platform/bus/bus.h"
#include "platform/bus/ops.h"
#include <signal.h>
#include <sys/stat.h>

extern struct ub_module ub_module_native_events;
static int native_ready,native_policy,native_failed,native_programs=-1;
/* the record this engage last wrote (native_programs >= 0), for the dump */
static struct ub_bd_launch_config native_cfg;
#ifdef UB_CTL_MUTATIONS
static int native_ev_debug;   /* SYS_DIAG_NATIVE_EV: EV_DEBUG for future protected children */
static uint32_t launch_flags(void){return ub_premain_launch()|(native_ev_debug?UB_BD_LAUNCH_EV_DEBUG:0u);}
#else
static uint32_t launch_flags(void){return ub_premain_launch();}   /* a public build sets no flag of its own */
#endif
/* The write primitive of the loader: /proc/self/mem (default, never changes
 * page protections) or mprotect (the path qemu tests exercise). */
static int premain_write;
static const char *const write_names[]={"mem","mprotect",0};
static const struct ub_option native_options[]={{"write",0,1,&premain_write,write_names,0},{0,0,0,0,0,0}};
static void native_sweep(void){
 static unsigned wait;unsigned removed;
 if(wait){wait--;return;}
 wait=59; /* about once a minute */
 if((removed=ub_premain_sweep()))ub_log("native_events",UB_INFO,"removed %u stale receipt(s)",removed);
}
static void native_disabled(struct ub_module *m){
 static int reported;(void)m;native_ready=0;
 native_sweep(); /* receipts of a previous enabled run are still cleaned up */
 ub_premain_clear();native_programs=-1;
#ifdef UB_CTL_MUTATIONS
 native_ev_debug=0;   /* no request outlives the module being on */
#endif
 /* An already resident launcher must not keep using a previous helper's
  * policy when this service is disabled on a same-boot helper restart. */
 if(unlink(UB_BD_LAUNCH_CONFIG)&&errno!=ENOENT){
  if(!reported++)ub_log("native_events",UB_ALWAYS,"cannot remove disabled launch configuration: %s",strerror(errno));
 }else reported=0;
}
/* A new regular file of this call, renamed over path: a leftover at the
 * temporary name (an earlier engage of this pid number) is removed first and
 * never written through, so a link to the current file or a FIFO there can
 * neither change the old file nor be renamed into place; on any failure only
 * the file this call created is removed. */
static int native_blob(const char *path,const void *data,size_t size){
 char temp[256];size_t used=0;ssize_t n;int fd,rc=-1;
 if(snprintf(temp,sizeof temp,"%s.%d.tmp",path,(int)getpid())>=(int)sizeof temp)return -1;
 if(unlink(temp)&&errno!=ENOENT)return -1;
 fd=open(temp,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK,0600);if(fd<0)return -1;
 while(used<size){n=write(fd,(const char *)data+used,size-used);if(n<0&&errno==EINTR)continue;if(n<=0)break;used+=(size_t)n;}
 if(used==size&&!fchmod(fd,0600))rc=0;
 if(close(fd))rc=-1;
 if(!rc&&rename(temp,path))rc=-1;
 if(rc)unlink(temp);
 return rc;
}
/* launch.cfg after the plans: a launcher never adds the loader for a program
 * whose plan is missing. The record of now (policy, programs, flags) is
 * written when force is set or when the file on disk is not exactly it
 * (missing, replaced, another field: the whole record is the key, read back
 * from the file, never from a copy); 0 when the file carries it. A failed
 * write leaves the previous file in place (the rename is the last step). */
static int native_config(int programs,int force){
 struct ub_bd_launch_config c,disk;
 ub_bd_launch_make(&c,native_policy,(uint32_t)programs,launch_flags());
 if(force||ub_br_private_read(UB_BD_LAUNCH_CONFIG,&disk,sizeof disk)||memcmp(&c,&disk,sizeof c))
  if(native_blob(UB_BD_LAUNCH_CONFIG,&c,sizeof c))return -1;
 native_cfg=c;native_programs=programs;return 0;
}
int ub_native_bd_publish(int policy){
 struct ub_stat st;char hash[65];int programs;
 native_ready=0;
 if(!ub_module_native_events.enabled){native_disabled(&ub_module_native_events);return -1;}
 if(!ub_bd_valid_policy(policy))goto fail;
 native_policy=policy;
 if((mkdir(UB_BD_RAM_DIR,0700)&&errno!=EEXIST)||ub_stat(UB_BD_RAM_DIR,&st)||!S_ISDIR(st.mode))goto fail;
 if(ub_hash_file(UB_BD_PRELOAD,hash)||strcmp(hash,ub_asset_native_events_premain_sha256)){
  if(native_blob(UB_BD_PRELOAD,ub_asset_native_events_premain,ub_asset_native_events_premain_size)||
     ub_hash_file(UB_BD_PRELOAD,hash)||strcmp(hash,ub_asset_native_events_premain_sha256))goto fail;
 }
 if((programs=ub_premain_publish(!premain_write))<0||native_config(programs,1))goto fail;
 native_ready=1;
 if(native_failed){native_failed=0;ub_log("native_events",UB_ALWAYS,"native EV wait support and BD policy published again");}
 return 0;
 fail:
 unlink(UB_BD_LAUNCH_CONFIG);native_programs=-1;
 if(!native_failed++)ub_log("native_events",UB_ALWAYS,"pre-main loader unavailable; children start stock until it is published");
 return -1;
}
static void native_launch_step(struct ub_part *p,struct ub_target *t){
 if(t->state[0]||!native_ready)return;
 t->state[0]=1;
 ub_log("native_events",UB_ALWAYS,"native EV wait launcher armed in apl_medm PID%d; future BD/DVD children get pre-main protection; an already-in-flight boot-daemon wait is not covered",t->pid);
 (void)p;
}
/* Plans follow the configuration and the parts' state (menu choices, a
 * tripped part, a new disc for region auto); unchanged plans are not
 * rewritten. */
int ub_native_plans_refresh(void){
 int programs;
 if(!native_ready)return -1;
 programs=ub_premain_publish(!premain_write);
 if(programs<0||native_config(programs,0)){native_ready=0;unlink(UB_BD_LAUNCH_CONFIG);native_programs=-1;return -1;}
 return programs;
}
static void native_retry(struct ub_part *p,struct ub_target *t){
 static unsigned retry;(void)p;(void)t;
 native_sweep();
 if(native_ready){ub_native_plans_refresh();return;}
 if(!retry){ub_native_bd_publish(native_policy);retry=9;}else retry--;
}
#ifdef UB_CTL_MUTATIONS
/* SYS_DIAG_NATIVE_EV (role CTL, diagnostic builds): body {on}. DONE once
 * launch.cfg on disk carries the new flag; REFUSED with nothing changed when
 * the module is off or not published, or the record cannot be written. */
static void native_request(struct ub_module *m,struct ub_bus_call *call){
 uint16_t len=0;const uint8_t *b=ub_bus_call_body(call,&len);int was=native_ev_debug;(void)m;
 if(len!=UB_SYS_DIAG_NATIVE_EV_BYTES||b[0]>1){ub_bus_refuse(call,UB_SYS_R_VALUE);return;}
 if(!ub_module_native_events.enabled||!native_ready||native_programs<0){ub_bus_refuse(call,UB_SYS_R_UNAVAILABLE);return;}
 native_ev_debug=b[0];
 if(native_config(native_programs,0)){
  native_ev_debug=was;ub_bus_refuse(call,UB_SYS_R_UNAVAILABLE);
  ub_log("native_events",UB_ALWAYS,"native EV debug request not published: launch configuration not written");
  return;
 }
 ub_bus_done(call,0,0,0);
 ub_log("native_events",UB_ALWAYS,"native EV debug %s for future protected children (engage ctl); native output stays on its console/log route",native_ev_debug?"on":"off");
}
static const struct ub_bus_op native_ops[]={
 {UB_SYS_DIAG_NATIVE_EV,UB_BUS_K_MUTATE,0,UB_SYS_DIAG_NATIVE_EV_BYTES,UB_SYS_DIAG_NATIVE_EV_BYTES,UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL),0},
};
#endif
/* engage ctl dump: the record on disk as this engage wrote it (pure) */
static void native_dump(struct ub_module *m,struct ub_bus_json *j){
 (void)m;
 ub_bus_json_bool(j,"ready",native_ready);
 ub_bus_json_bool(j,"published",native_programs>=0);
 ub_bus_json_i32(j,"policy",native_programs>=0?native_cfg.policy:0);
 ub_bus_json_u32(j,"programs",native_programs>=0?native_cfg.programs:0u);
 ub_bus_json_u32(j,"flags",native_programs>=0?native_cfg.flags:0u);
}
#ifdef UB_CTL_MUTATIONS
static const struct ub_module_bus native_bus={native_ops,sizeof native_ops/sizeof *native_ops,native_request,native_dump,0,0,0,0,0,0};
#else
static const struct ub_module_bus native_bus={0,0,0,native_dump,0,0,0,0,0,0};
#endif
static struct ub_part native_parts[]={
 {"native BD launcher","apl_medm","c092d29f3a16df117ae36d9ac915dd2dad87d1ea1fb9ca29bfcc7bb48d9971a4",&ub_payload_native_events_launch,1,0,native_launch_step,{0},0,0,0},
 {"native Settings launcher","apl_mgr","5ba307fa43e18ee0aa72576ff4e5a49b316f7f239794fb84579f638ec00ba6a9",&ub_payload_native_events_mgr_launch,1,0,0,{0},0,0,0},
 {"native assets",0,0,0,0,0,native_retry,{0},0,0,0}
};
struct ub_part *ub_native_bd_part(void){return ub_module_native_events.enabled?&native_parts[0]:0;}
static void native_start(struct ub_module *m){(void)m;ub_native_bd_publish(0);}
struct ub_module ub_module_native_events={
 "native_events","Pre-main loader and launch plans for BD/DVD/Settings children, scoped native EV waits",1,native_options,native_start,
 native_parts,sizeof native_parts/sizeof *native_parts,0,native_disabled,&native_bus,0,0
};
