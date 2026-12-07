/* Disc controls: the disc's own bans on keys (user-operation prohibitions, UOP/PUO) off. The
 * "Unlock disc controls" row of Helper's menus: SYSTEM option UOP, CONFIG [uop] unlock=off|on,
 * Off by default. RAM only.
 *
 * Stock 1.82 and 1.85: a disc forbids keys (skip, scan, chapter or time search, menu call,
 * audio and subtitle change...) through masks its navigation files carry. Every mask reaches
 * the players through a few readers, and every check (engine, key layer, GUI, the Java side)
 * reads what they produce:
 *   apl_bdv: the PlayList's and the PlayItem's UO_mask_table, the mask of a new interactive
 *     graphics page, the menu-call and title-search masks of a MovieObject and of a BD-J
 *     title's TerminalInfo (bd_patches.json);
 *   libnavi_api.so in apl_meda_dvdv: the VOBU's and the PGC's UOP_CTL in the one UOP check,
 *     the title's UOP0/UOP1 in time and PTT search, and the mask DVD_Current_UOP_CTL reports
 *     (apl_meda_dvdv refuses keys from that report itself) (dvd_patches.json).
 * With Helper and the row On the launch plans of both programs carry one patch unit each that
 * makes those readers produce zero: the player then acts as for a disc without masks. Checks
 * of the player's own state (a key that makes no sense now), hidden titles and the DVD cell
 * access restriction stay stock. Nothing runs in the player's processes but the pre-main
 * loader. On and Off are a plan refresh: from the next disc on; a disc already playing keeps
 * the process it started with. Anything that does not match (another firmware build, another
 * libnavi_api.so, a site not stock) leaves that program stock: the loader refuses the whole
 * unit and the receipt, logged once per process, says why.
 *
 * The row is offered while the launcher is installed in the running apl_medm and the last
 * plan build found a variant for at least one of the two programs (the builder hashes each
 * program once per boot; a tick reads only these flags). */
#define _GNU_SOURCE
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "platform/supervisor/engage_bus.h"
#include "generated/payloads.h"
#include "platform/delivery/native_wait.h"
#include "platform/delivery/plan_build.h"
#include "platform/delivery/premain.h"
#include <stdio.h>
#include <string.h>

#define ID "uop"
#define BDV_SHA256 "0eed5038db1c678b14cf666752c1c02db6c884ec1229329b9867f4342544714d"
#define DVDV_SHA256 "8ab24aac32c99775c2452d87cd5864b25f66e092cdebef3411100735df75835e"
/* A receipt is written before the child's main(): one missing after this many ticks will not come. */
#define RECEIPT_TICKS 10
static const char *const unlock_words[]={UB_SYS_VALUES_UOP(UB_SYS_VALUE_NAME) 0};

/* The module's one context (engage's thread only). */
static struct {
 int unlock;     /* option unlock: UB_SYS_OFF / UB_SYS_ON */
 int followup;   /* a change of the row whose plan refresh is still due */
 int known[2];   /* the last plan build of apl_bdv [0] / apl_meda_dvdv [1] found a variant */
} uop={UB_SYS_OFF,0,{0,0}};

/* choice[i] = the "unlock" replacement of every site of v; -1 when a site lacks it */
static int unlock_choices(const struct ub_patch_variant *v,unsigned char *choice){
 if(!v->site_count||v->site_count>UB_PLAN_MAX_SITES)return -1;
 for(unsigned i=0;i<v->site_count;i++){int c=ub_patch_choice(&v->sites[i],"unlock");if(c<0)return -1;choice[i]=(unsigned char)c;}
 return 0;
}
/* apl_bdv's launch plan: the five readers at zero while the row is On */
static int bd_plan(struct ub_part *p,struct ub_plan_builder *b,const char *sha){
 const struct ub_patch_variant *v=ub_patch_variant(&ub_patches_uop_bd,sha);unsigned char choice[UB_PLAN_MAX_SITES];
 (void)p;
 uop.known[0]=v!=0;
 if(uop.unlock==UB_SYS_ON&&v&&!unlock_choices(v,choice))ub_plan_add_patch(b,"uop_bd",v,choice);
 return 1;
}
/* apl_meda_dvdv's: the same in libnavi_api.so, named by its identity and hash */
static int dvd_plan(struct ub_part *p,struct ub_plan_builder *b,const char *sha){
 const struct ub_patch_variant *v=ub_patch_variant(&ub_patches_uop_dvd,sha);unsigned char choice[UB_PLAN_MAX_SITES];int m;
 (void)p;
 uop.known[1]=v!=0;
 if(uop.unlock!=UB_SYS_ON||!v||unlock_choices(v,choice))return 1;
 if((m=ub_premain_library(b,v))<0)return 1;
 ub_plan_add_patch_in(b,"uop_dvd",v,choice,m);
 return 1;
}
/* Each process once: what its loader did with our unit (state[0] 1 when said, [1] ticks waited). */
static void receipt_step(struct ub_part *p,struct ub_target *t){
 char why[96];int rc;const char *unit=strcmp(p->process,"apl_bdv")?"uop_dvd":"uop_bd";
 if(t->state[0])return;
 rc=ub_premain_adopt(t->pid,t->born,unit,why,sizeof why);
 if(rc<0){if(++t->state[1]>=RECEIPT_TICKS){t->state[0]=1;if(uop.unlock==UB_SYS_ON)ub_log(ID,UB_ALWAYS,"%s PID%d: no pre-main receipt; disc controls status unknown",p->process,t->pid);}return;}
 t->state[0]=1;
 if(rc)ub_log(ID,UB_ALWAYS,"%s PID%d: disc controls unlocked",p->process,t->pid);
 else if(uop.unlock==UB_SYS_ON||strcmp(why,"not in the plan"))ub_log(ID,UB_ALWAYS,"%s PID%d: disc controls as the disc says (%s)",p->process,t->pid,why);
}
/* the launcher in place in the running apl_medm and a known build of at least one program */
static int offered(void){
 const struct ub_part *launcher=ub_native_bd_part();
 return launcher&&!launcher->tripped&&launcher->target.installed&&launcher->target.pid&&(uop.known[0]||uop.known[1]);
}
/* SYS_SET_OPTION (class RAM): the SYSTEM owner has applied and staged the value; the plans
 * follow in reconcile (set never fails). */
static struct ub_module *self(void);
static void set(const struct ub_option *o,int value,uint32_t chg){
 (void)o;(void)value;(void)chg;
 uop.followup=1;ub_engage_kick(self());
}
/* Every core tick (the process-less part "row") and every pass after a kick: the row's
 * availability, and a change of the row reaching the plans (from the next disc on); a
 * publication that fails is said and tried again. */
static void reconcile(void){
 ub_sys_avail(UB_SYS_O_UOP,offered());
 if(!uop.followup)return;
 if(ub_native_plans_refresh()<0){ub_sys_option_note(UB_SYS_O_UOP,"not in place yet; retrying");return;}
 uop.followup=0;
 ub_sys_option_note(UB_SYS_O_UOP,"applies from the next disc on");
 ub_log(ID,UB_ALWAYS,"disc controls unlock %s; it applies from the next disc on",unlock_words[uop.unlock==UB_SYS_ON]);
}
static void pass(struct ub_module *m){(void)m;reconcile();}
static void row_step(struct ub_part *p,struct ub_target *t){(void)p;(void)t;reconcile();}
static const struct ub_option options[]={
 {"unlock",UB_SYS_OFF,UB_SYS_ON,&uop.unlock,unlock_words,UB_SYS_O_UOP},
 {0,0,0,0,0,0}
};
static const struct ub_module_bus bus={0,0,0,0,0,0,0,0,0,pass};
static struct ub_part parts[3]={
 {"bd","apl_bdv",BDV_SHA256,0,0,0,receipt_step,{0},0,0,bd_plan},
 {"dvd","apl_meda_dvdv",DVDV_SHA256,0,0,0,receipt_step,{0},0,0,dvd_plan},
 {"row",0,0,0,0,0,row_step,{0},0,0,0},
};
struct ub_module ub_module_uop={
 ID,"Disc controls: the disc's bans on skip, scan, search, menu and stream changes off (unlock), from the next disc on",
 1,options,0,parts,sizeof parts/sizeof *parts,0,0,&bus,0,set
};
static struct ub_module *self(void){return &ub_module_uop;}
