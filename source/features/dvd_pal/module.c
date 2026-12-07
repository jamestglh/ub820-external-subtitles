/* PAL DVD-Video on NTSC-only units: the "PAL DVD" row of Helper's menus
 * (SYSTEM option DVD_PAL, CONFIG [dvd_pal] play_pal=off|on, Off by default).
 * RAM only: no EEPROM, nothing in mocserver or hdmi_tx.
 *
 * Stock 1.82 and 1.85 on a unit whose ENABLE_PAL is N (pal_env.h), three
 * places refuse a PAL disc and one more spoils the picture:
 *   apl_medm ActChk_Play refuses it before apl_meda_dvdv starts (hosts/medm/pal_gate.c);
 *   libnavi_api.so DVD_Player_Open (0x2a378db8) leaves out the 625/50 bit
 *     (DVD_Core_Init 0x2a374384 reads ENABLE_PAL) and refuses PAL titles;
 *   apl_meda_dvdv 0x13cc8 sets the decoder for 480 lines;
 *   mocserver, which read ENABLE_PAL=N at boot, turns the library's
 *     FORCE_PAL into FORCE_NTSC and outputs 480i/59.94 (hosts/dvdv/pal_moc.h).
 * With Helper and the row On: the gate admits a refused PAL disc, the
 * launcher gives apl_meda_dvdv ENABLE_PAL=Y (every reader in that process
 * then acts as on a PAL unit), and the translation unit (hosts/dvdv/pal_moc.c)
 * asks mocserver for PAL the way stock apl_bdv does for 50 Hz Blu-ray.
 *
 * One fact, one order: the gate is installed in the running apl_medm of an
 * NTSC-only unit (in the one stop that installs the launcher, whatever the
 * row says: it answers stock without the flag); with the row On the
 * apl_meda_dvdv plan carries the unit with its launch request (DVD_PAL);
 * native_events writes launch.cfg with that flag after the plan. On and Off
 * are a plan refresh: they apply from the next DVD on; a disc already playing
 * keeps the process it started with (its environment, its unit, its restore
 * at close). The row is offered only while the gate is in place on an
 * NTSC-only unit; on a unit that plays PAL itself it is never offered, so the
 * menus leave it out. Anything missing (another firmware build, native_events
 * off, an unreadable environment, a tripped part) leaves the player stock.
 *
 * A diagnostic build (UB_CTL_MUTATIONS) also takes [dvd_pal] unit=ntsc: it
 * acts as an NTSC-only unit on a PAL-capable one. */
#define _GNU_SOURCE
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "platform/supervisor/engage_bus.h"
#include "generated/payloads.h"
#include "platform/delivery/bd_launch.h"
#include "platform/delivery/native_wait.h"
#include "platform/delivery/plan_build.h"
#include "features/dvd_pal/pal_env.h"
#include <stdio.h>

#define ID "dvd_pal"
#ifndef UB_DVD_PAL_ENVIRON
#define UB_DVD_PAL_ENVIRON "/proc/%d/environ"   /* tests point it at a fixture */
#endif
#define MEDM_SHA256 "c092d29f3a16df117ae36d9ac915dd2dad87d1ea1fb9ca29bfcc7bb48d9971a4"
#define DVDV_SHA256 "8ab24aac32c99775c2452d87cd5864b25f66e092cdebef3411100735df75835e"
static const char *const play_pal_words[]={UB_SYS_VALUES_DVD_PAL(UB_SYS_VALUE_NAME) 0};
#ifdef UB_CTL_MUTATIONS
enum { UNIT_AUTO, UNIT_NTSC };
static const char *const unit_names[]={"auto","ntsc",0};
#endif

/* The module's one context (engage's thread only). */
static struct {
 int play;        /* option play_pal: UB_SYS_OFF / UB_SYS_ON */
 int unit;        /* diagnostic builds: UNIT_NTSC acts as an NTSC-only unit */
 int ntsc_only;   /* the running apl_medm: 1 NTSC-only, 0 plays PAL itself, -1 not known */
 int followup;    /* a change of the row whose plan refresh is still due */
 char env[32768]; /* apl_medm's start environment, read once per instance */
} pal={UB_SYS_OFF,0,-1,0,{0}};

static int medm_ntsc_only(int pid){
 char path[48];int n;
#ifdef UB_CTL_MUTATIONS
 if(pal.unit==UNIT_NTSC)return 1;
#endif
 snprintf(path,sizeof path,UB_DVD_PAL_ENVIRON,pid);
 n=ub_native_wait_read(path,pal.env,sizeof pal.env);
 return n>0?ub_pal_env_ntsc_only(pal.env,(size_t)n):-1;
}
/* apl_medm, before the one stop that installs the launcher: decide for this
 * instance, once (state[0]); everything but NTSC-only leaves the gate out. */
static void gate_prepare(struct ub_part *p,struct ub_target *t){
 (void)p;
 if(t->state[0])return;
 t->state[0]=1;pal.ntsc_only=-1;
 if(!ub_native_bd_part()){t->failed=1;ub_log(ID,UB_ALWAYS,"apl_medm has no launcher; PAL DVD not offered");return;}
 pal.ntsc_only=medm_ntsc_only(t->pid);
 if(pal.ntsc_only==1){ub_log(ID,UB_ALWAYS,"apl_medm PID%d: NTSC-only player; the PAL admission is installed with the launcher",t->pid);return;}
 t->failed=1;
 ub_log(ID,UB_ALWAYS,pal.ntsc_only?"apl_medm PID%d: ENABLE_PAL not readable; PAL DVD not offered":"apl_medm PID%d: this player plays PAL DVDs itself; PAL DVD not offered",t->pid);
}
static struct ub_part parts[3];
/* the gate in place in the running apl_medm of an NTSC-only unit, beside the
 * launcher installed in that same instance (no launcher: no ENABLE_PAL=Y, no
 * plan; the batch reports each payload on its own) */
static int gate_ready(void){
 const struct ub_part *gate=&parts[0],*launcher=ub_native_bd_part();
 return pal.ntsc_only==1&&!gate->tripped&&gate->target.installed&&gate->target.pid&&
        launcher&&!launcher->tripped&&launcher->target.installed&&
        launcher->target.pid==gate->target.pid&&launcher->target.born==gate->target.born;
}
/* the gate in place: the plans follow the row (at once, not at the next tick) */
static void gate_step(struct ub_part *p,struct ub_target *t){
 (void)p;
 if(t->state[1])return;
 t->state[1]=1;
 ub_log(ID,UB_ALWAYS,"PAL admission in apl_medm PID%d (PAL DVD %s); plans refreshed: %d",t->pid,play_pal_words[pal.play],ub_native_plans_refresh());
}
/* apl_meda_dvdv's plan: the translation unit and its launch request while
 * the row is On and the gate is in place. */
static int navi_plan(struct ub_part *p,struct ub_plan_builder *b,const char *sha){
 (void)p;(void)sha;
 if(pal.play!=UB_SYS_ON||!gate_ready())return 0;
 ub_plan_request_launch(b,UB_BD_LAUNCH_DVD_PAL);
 return 1;
}
/* SYS_SET_OPTION (class RAM): the SYSTEM owner has applied and staged the
 * value; the plans follow in reconcile (set never fails). */
static struct ub_module *self(void);
static void set(const struct ub_option *o,int value,uint32_t chg){
 (void)o;(void)value;(void)chg;
 pal.followup=1;ub_engage_kick(self());
}
/* Every core tick (the process-less part "row", after installs and process
 * ends) and every pass after a kick: the row is offered exactly while the gate
 * is in place, and a change of the row reaches the plans and launch.cfg (from
 * the next DVD on); a publication that fails is said and tried again. */
static void reconcile(void){
 ub_sys_avail(UB_SYS_O_DVD_PAL,gate_ready());
 if(!pal.followup)return;
 if(ub_native_plans_refresh()<0){ub_sys_option_note(UB_SYS_O_DVD_PAL,"not in place yet; retrying");return;}
 pal.followup=0;
 ub_sys_option_note(UB_SYS_O_DVD_PAL,"applies from the next DVD on");
 ub_log(ID,UB_ALWAYS,"PAL DVD %s; it applies from the next DVD on",play_pal_words[pal.play]);
}
static void pass(struct ub_module *m){(void)m;reconcile();}
static void row_step(struct ub_part *p,struct ub_target *t){(void)p;(void)t;reconcile();}
static const struct ub_option options[]={
 {"play_pal",UB_SYS_OFF,UB_SYS_ON,&pal.play,play_pal_words,UB_SYS_O_DVD_PAL},
#ifdef UB_CTL_MUTATIONS
 {"unit",UNIT_AUTO,UNIT_NTSC,&pal.unit,unit_names,0},
#endif
 {0,0,0,0,0,0}
};
static const struct ub_module_bus bus={0,0,0,0,0,0,0,0,0,pass};
static struct ub_part parts[3]={
 {"gate","apl_medm",MEDM_SHA256,&ub_payload_dvd_pal_gate,1,gate_prepare,gate_step,{0},0,0,0},
 {"navi","apl_meda_dvdv",DVDV_SHA256,&ub_payload_dvd_pal_navi,0,0,0,{0},0,0,navi_plan},
 {"row",0,0,0,0,0,row_step,{0},0,0,0},
};
struct ub_module ub_module_dvd_pal={
 ID,"PAL DVD: PAL DVD-Video on NTSC-only units (play_pal), from the next DVD on",1,options,0,parts,sizeof parts/sizeof *parts,0,0,&bus,0,set
};
static struct ub_module *self(void){return &ub_module_dvd_pal;}
