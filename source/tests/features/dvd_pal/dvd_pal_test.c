/* The PAL DVD module (features/dvd_pal/module.c) with its real code: the decision per apl_medm
 * instance, the row's availability, the row's switching and apl_meda_dvdv's plan. Built twice:
 * dvd_pal_test (public) and dvd_pal_private_test (UB_CTL_MUTATIONS: unit=ntsc).
 *   M0 defaults: the module on, the row Off, bound to SYSTEM option DVD_PAL (off, on)
 *   M1 apl_medm's start environment says ENABLE_PAL=N: the gate goes in; the row is offered once
 *      the gate is installed; Off: no unit in the plan; On: the unit with its DVD_PAL request
 *   M2 a change of the row: one plan refresh in the next pass, its note "applies from the next DVD
 *      on", nothing more in later passes (a disc that plays keeps its process: no other effect)
 *   M3 Y (a unit that plays PAL itself) / M4 unreadable / cut off: the gate stays out, the row is
 *      never offered, no plan carries anything even with the row On
 *   M5 diagnostic build: unit=ntsc acts as NTSC-only on a Y unit; public build: no such option
 *   M6 native_events off: out, nothing read
 *   M7 the decision is once per instance; a new instance decides again (the row hidden meanwhile)
 *   M8 a tripped gate: the row hidden, the unit out
 *   E1 apl_medm's environment read as apl_medm reads it (N, Y, empty, missing, cut off, first wins) */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "platform/supervisor/ub.h"
#include "platform/delivery/injector.h"
#include "features/dvd_pal/module.c"
/* the payloads build.py embeds (generated/payloads.c): stand-ins */
const struct ub_payload ub_payload_dvd_pal_gate={0},ub_payload_dvd_pal_navi={0};

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL dvd_pal_test:%d: %s\n",__LINE__,#c);failures++;}}while(0)
/* engage around it */
static int native_on=1,refreshes,refresh_rc=5,kicks,avail=-1;static char note[128];
static struct ub_part native_part;
struct ub_part *ub_native_bd_part(void){return native_on?&native_part:0;}
int ub_native_plans_refresh(void){refreshes++;return refresh_rc;}
void ub_log(const char *module,int level,const char *format,...){(void)module;(void)level;(void)format;}
void ub_sys_avail(uint16_t option,int a){if(option==UB_SYS_O_DVD_PAL)avail=a!=0;}
void ub_sys_option_note(uint16_t option,const char *fmt,...){va_list ap;if(option!=UB_SYS_O_DVD_PAL)return;va_start(ap,fmt);vsnprintf(note,sizeof note,fmt,ap);va_end(ap);}
void ub_engage_kick(struct ub_module *m){if(m==&ub_module_dvd_pal)kicks++;}

static void environ_file(int pid,const char *bytes,size_t n){
 char path[64];FILE *f;snprintf(path,sizeof path,UB_DVD_PAL_ENVIRON,pid);
 f=fopen(path,"wb");CHECK(f!=0);if(f){CHECK(fwrite(bytes,1,n,f)==n);fclose(f);}
}
/* a new apl_medm instance: the PAL gate's target and the launcher's (installed in that same instance) */
static void instance(struct ub_part *g,int pid){
 memset(&g->target,0,sizeof g->target);g->target.pid=pid;g->target.born=1;g->target.verified=1;
 memset(&native_part.target,0,sizeof native_part.target);native_part.target.pid=pid;native_part.target.born=1;native_part.target.installed=1;
}
/* the plan of apl_meda_dvdv as premain.c's build() asks it */
static int plan(uint32_t *launch){
 struct ub_plan_builder b;int in;memset(&b,0,sizeof b);
 in=navi_plan(&parts[1],&b,"x");*launch=b.launch_request;return in;
}
/* one core tick: the module's process-less part steps (as core.c act() runs them every tick); the bus
 * pass is only a prompt extra after a kick and is not relied on */
static void tick(void){for(unsigned i=0;i<sizeof parts/sizeof *parts;i++)if(!parts[i].process&&parts[i].step)parts[i].step(&parts[i],&parts[i].target);}
static const struct ub_option *option(const char *key){for(const struct ub_option *o=options;o->key;o++)if(!strcmp(o->key,key))return o;return 0;}
int main(void){
 static const char n_env[]="HOME=/\0ENABLE_PAL=N\0",y_env[]="ENABLE_PAL=Y\0",cut[]="A=1\0ENABLE_PAL=N";
 struct ub_part *g=&parts[0];uint32_t launch;const struct ub_option *o=option("play_pal");
 /* M0 */
 CHECK(ub_module_dvd_pal.enabled&&pal.play==UB_SYS_OFF&&o&&o->bus==UB_SYS_O_DVD_PAL&&o->min==0&&o->max==1&&!strcmp(o->names[0],"off")&&!strcmp(o->names[1],"on"));
 CHECK(parts[1].plan==navi_plan&&!parts[1].guarded&&g->guarded&&g->prepare==gate_prepare&&ub_module_dvd_pal.set==set&&!ub_module_dvd_pal.check);
 tick();CHECK(avail==0);
 /* M1 */
 environ_file(101,n_env,sizeof n_env-1);instance(g,101);
 gate_prepare(g,&g->target);CHECK(!g->target.failed&&pal.ntsc_only==1);
 tick();CHECK(avail==0);pal.play=UB_SYS_ON;CHECK(!plan(&launch)&&!launch);pal.play=UB_SYS_OFF;   /* not installed yet */
 g->target.installed=1;tick();CHECK(avail==1);
 CHECK(!plan(&launch)&&!launch);                                     /* Off */
 /* M2 */
 pal.play=UB_SYS_ON;set(o,UB_SYS_ON,7);CHECK(kicks==1&&refreshes==0);
 tick();CHECK(refreshes==1&&!strcmp(note,"applies from the next DVD on"));tick();CHECK(refreshes==1);
 CHECK(plan(&launch)==1&&launch==UB_BD_LAUNCH_DVD_PAL);
 pal.play=UB_SYS_OFF;set(o,UB_SYS_OFF,8);tick();CHECK(refreshes==2&&!plan(&launch)&&!launch);pal.play=UB_SYS_ON;
 gate_step(g,&g->target);gate_step(g,&g->target);CHECK(refreshes==3);
 /* M7 */
 environ_file(101,y_env,sizeof y_env-1);gate_prepare(g,&g->target);CHECK(pal.ntsc_only==1&&!g->target.failed);
 /* M8 */
 g->tripped=1;tick();CHECK(avail==0&&!plan(&launch)&&!launch);g->tripped=0;tick();CHECK(avail==1);
 instance(g,102);tick();CHECK(avail==0&&!plan(&launch));            /* a new apl_medm: nothing until decided and installed */
 /* M3 */
 environ_file(102,y_env,sizeof y_env-1);gate_prepare(g,&g->target);g->target.installed=0;
 CHECK(g->target.failed&&pal.ntsc_only==0);tick();CHECK(avail==0&&!plan(&launch)&&!launch);
 /* M4 */
 {char path[64];instance(g,103);snprintf(path,sizeof path,UB_DVD_PAL_ENVIRON,103);unlink(path);
  gate_prepare(g,&g->target);CHECK(g->target.failed&&pal.ntsc_only==-1);g->target.installed=1;tick();CHECK(avail==0&&!plan(&launch));}
 instance(g,104);environ_file(104,cut,sizeof cut-1);gate_prepare(g,&g->target);CHECK(g->target.failed&&pal.ntsc_only==-1);
 /* M9: the launcher not installed in this apl_medm instance (its install failed, or another instance):
  * the row is not offered and no plan carries the unit, even with the gate in */
 environ_file(107,n_env,sizeof n_env-1);instance(g,107);gate_prepare(g,&g->target);g->target.installed=1;pal.play=UB_SYS_ON;
 native_part.target.installed=0;tick();CHECK(avail==0&&!plan(&launch));
 native_part.target.installed=1;native_part.target.born=2;tick();CHECK(avail==0&&!plan(&launch));
 native_part.target.born=1;tick();CHECK(avail==1&&plan(&launch)==1);
 /* M10: a change whose plans cannot be published says so and is retried until they are */
 refresh_rc=-1;refreshes=0;set(o,UB_SYS_ON,9);tick();CHECK(refreshes==1&&strstr(note,"not in place yet"));
 tick();CHECK(refreshes==2);refresh_rc=5;tick();CHECK(refreshes==3&&!strcmp(note,"applies from the next DVD on"));tick();CHECK(refreshes==3);
 /* M5 */
#ifdef UB_CTL_MUTATIONS
 CHECK(option("unit")!=0);
 pal.unit=UNIT_NTSC;instance(g,105);environ_file(105,y_env,sizeof y_env-1);gate_prepare(g,&g->target);CHECK(!g->target.failed&&pal.ntsc_only==1);
 g->target.installed=1;tick();CHECK(avail==1&&plan(&launch)==1&&launch==UB_BD_LAUNCH_DVD_PAL);pal.unit=UNIT_AUTO;
#else
 CHECK(option("unit")==0);
#endif
 /* M6 */
 native_on=0;instance(g,106);environ_file(106,n_env,sizeof n_env-1);gate_prepare(g,&g->target);CHECK(g->target.failed&&pal.ntsc_only==-1);
 tick();CHECK(avail==0&&!plan(&launch));
 /* E1 */
 {static const char a[]="HOME=/\0ENABLE_PAL=N\0ENABLE_BD=Y\0",b[]="ENABLE_PAL=Y\0",c[]="ENABLE_PAL=\0",d[]="ENABLE_PALX=N\0XENABLE_PAL=N\0",
   e[]="A=1\0ENABLE_PAL=N",f[]="ENABLE_PAL=Y\0ENABLE_PAL=N\0",h[]="ENABLE_PAL=NO\0";
  CHECK(ub_pal_env_ntsc_only(a,sizeof a-1)==1);CHECK(ub_pal_env_ntsc_only(b,sizeof b-1)==0);CHECK(ub_pal_env_ntsc_only(c,sizeof c-1)==0);
  CHECK(ub_pal_env_ntsc_only(d,sizeof d-1)==-1);CHECK(ub_pal_env_ntsc_only(e,sizeof e-1)==-1);CHECK(ub_pal_env_ntsc_only(f,sizeof f-1)==0);
  CHECK(ub_pal_env_ntsc_only(h,sizeof h-1)==1);CHECK(ub_pal_env_ntsc_only("",0)==-1);}
 if(failures){printf("dvd_pal_test FAILED: %d\n",failures);return 1;}
 printf("dvd_pal_test passed: the gate only for an NTSC-only apl_medm, once per instance; the row offered only while that gate is installed and not tripped (never on a unit that plays PAL itself); On/Off one plan refresh from the next DVD on; the unit and DVD_PAL request only with the row On%s\n",
#ifdef UB_CTL_MUTATIONS
        "; diagnostic build: unit=ntsc");
#else
        "; public build: no unit option");
#endif
 return 0;
}
