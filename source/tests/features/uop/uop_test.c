/* The disc-controls module (features/uop/module.c) with its real code and the real plan builder
 * (platform/delivery/plan_build.c), the patch sets standing in for the generated ones.
 *   M0 defaults: the module on, unlock Off, bound to SYSTEM option UOP (off, on); one part per
 *      program with a plan and a step, and the process-less part "row"
 *   P1 Off: no unit in either plan, the library not even looked up
 *   P2 On: apl_bdv's plan carries uop_bd with the "unlock" choice at every site; apl_meda_dvdv's
 *      carries uop_dvd in libnavi_api.so (the module index ub_premain_library gave)
 *   P3 another build of the program (no variant): no unit, the plan otherwise unchanged
 *   P4 another libnavi_api.so (ub_premain_library refuses): no DVD unit
 *   P5 a site without an "unlock" choice: no unit at all (never part of a unit)
 *   R1 a receipt "installed": said once per process; a new process is asked again
 *   R2 "not in the plan": silent while Off, said while On; a loader refusal is always said
 *   R3 no receipt: asked RECEIPT_TICKS times, then given up as "status unknown" (said only while On)
 *   A1 the row is offered only while the launcher is installed (not tripped, a process) and the last
 *      plan build knew apl_bdv or apl_meda_dvdv; nothing is hashed for it (flags from the plans)
 *   A2 a change of the row: one plan refresh in the next pass, its note "applies from the next disc
 *      on", nothing more later; a refresh that fails is said and retried until it succeeds */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "platform/supervisor/ub.h"
#include "platform/delivery/injector.h"
#include "platform/delivery/plan_build.h"
#include "features/uop/module.c"
/* generated/payloads.c defines these: stand-ins */

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL uop_test:%d: %s\n",__LINE__,#c);failures++;}}while(0)

/* two sites per set are enough for the module: it never counts them */
static const unsigned char st0[]={0x11,0x68},un0[]={0x00,0x21},st1[]={0x9b,0x07},un1[]={0x00,0x23};
static const char *const names[]={"stock","unlock"};
static const unsigned char *const ch0[]={st0,un0},*const ch1[]={st1,un1},*const only_stock[]={st1};
static const struct ub_patch_site sites[]={{"a",0x1000,2,st0,names,ch0,2},{"b",0x2000,2,st1,names,ch1,2}};
static const struct ub_patch_site no_unlock[]={{"a",0x1000,2,st0,names,ch0,2},{"b",0x2000,2,st1,names,only_stock,1}};
#define SHA_BD "1111111111111111111111111111111111111111111111111111111111111111"
#define SHA_DVD "2222222222222222222222222222222222222222222222222222222222222222"
#define SHA_OTHER "3333333333333333333333333333333333333333333333333333333333333333"
static struct ub_patch_variant bd_variant={"1.82",SHA_BD,sites,2,0,0};
static struct ub_patch_variant dvd_variant={"1.82",SHA_DVD,sites,2,"/usr/dtvrec/lib/libnavi_api.so","4444444444444444444444444444444444444444444444444444444444444444"};
const struct ub_patch_set ub_patches_uop_bd={"uop_bd","apl_bdv",&bd_variant,1};
const struct ub_patch_set ub_patches_uop_dvd={"uop_dvd","apl_meda_dvdv",&dvd_variant,1};

/* engage around the module */
static int library_rc=1,library_calls,adopt_rc=-1,adopt_calls,logs;static char adopt_why[64],last_log[256];
int ub_premain_library(struct ub_plan_builder *b,const struct ub_patch_variant *v){
 library_calls++;
 if(library_rc<0||v!=&dvd_variant)return -1;
 return ub_plan_add_module(b,"libnavi_api.so",(struct ub_plan_identity){1,2,3},0,UB_PLAN_ROLE_NONE);
}
int ub_premain_adopt(int pid,unsigned long long born,const char *unit,char *why,size_t why_size){
 (void)pid;(void)born;adopt_calls++;
 snprintf(why,why_size,"%s",adopt_why);
 if(adopt_rc==0&&!strcmp(adopt_why,"not in the plan"))return 0;
 (void)unit;return adopt_rc;
}
static int native_on=1,refreshes,refresh_rc=5,kicks,avail=-1;static char note[128];
static struct ub_part native_part;
struct ub_part *ub_native_bd_part(void){return native_on?&native_part:0;}
int ub_native_plans_refresh(void){refreshes++;return refresh_rc;}
void ub_sys_avail(uint16_t option,int a){if(option==UB_SYS_O_UOP)avail=a!=0;}
void ub_sys_option_note(uint16_t option,const char *fmt,...){va_list ap;if(option!=UB_SYS_O_UOP)return;va_start(ap,fmt);vsnprintf(note,sizeof note,fmt,ap);va_end(ap);}
void ub_engage_kick(struct ub_module *m){if(m==&ub_module_uop)kicks++;}
void ub_log(const char *module,int level,const char *format,...){va_list ap;(void)module;(void)level;va_start(ap,format);vsnprintf(last_log,sizeof last_log,format,ap);va_end(ap);logs++;}

static struct ub_plan_builder b;
static int plan_of(struct ub_part *p,const char *sha){
 struct ub_plan_identity exe={7,8,9};
 memset(&b,0,sizeof b);
 if(ub_plan_begin(&b,sha,exe,0,0,1))return -1;
 return p->plan(p,&b,sha);
}
static void new_process(struct ub_part *p,int pid){memset(&p->target,0,sizeof p->target);p->target.pid=pid;p->target.born=5;}
static void tick(void){for(unsigned i=0;i<sizeof parts/sizeof *parts;i++)if(!parts[i].process&&parts[i].step)parts[i].step(&parts[i],&parts[i].target);}
static const struct ub_option *option(const char *key){for(const struct ub_option *o=options;o->key;o++)if(!strcmp(o->key,key))return o;return 0;}

int main(void){
 struct ub_part *bd=&parts[0],*dvd=&parts[1];const struct ub_option *o=option("unlock");
 /* M0 */
 CHECK(ub_module_uop.enabled&&uop.unlock==UB_SYS_OFF&&o&&o->bus==UB_SYS_O_UOP&&o->min==UB_SYS_OFF&&o->max==UB_SYS_ON&&!strcmp(o->names[0],"off")&&!strcmp(o->names[1],"on")&&!o->names[2]);
 CHECK(ub_module_uop.set==set&&!ub_module_uop.check&&ub_module_uop.bus&&ub_module_uop.bus->pass==pass&&!parts[2].process&&parts[2].step==row_step);
 CHECK(ub_module_uop.part_count==3&&!strcmp(bd->process,"apl_bdv")&&!strcmp(dvd->process,"apl_meda_dvdv")&&bd->plan&&dvd->plan&&bd->step&&dvd->step&&!bd->payload&&!dvd->payload);
 /* P1 */
 CHECK(plan_of(bd,SHA_BD)==1&&b.units==0);
 CHECK(plan_of(dvd,SHA_DVD)==1&&b.units==0&&library_calls==0);
 /* P2 */
 uop.unlock=UB_SYS_ON;
 CHECK(plan_of(bd,SHA_BD)==1&&b.units==1&&!strcmp(b.unit[0].name,"uop_bd")&&b.unit[0].patches==&bd_variant&&b.unit[0].module==0&&b.unit[0].choice[0]==1&&b.unit[0].choice[1]==1);
 CHECK(plan_of(dvd,SHA_DVD)==1&&b.units==1&&!strcmp(b.unit[0].name,"uop_dvd")&&b.unit[0].patches==&dvd_variant&&b.unit[0].module==1&&b.modules==2&&b.unit[0].choice[0]==1&&b.unit[0].choice[1]==1&&library_calls==1);
 /* P3 */
 CHECK(plan_of(bd,SHA_OTHER)==1&&b.units==0);
 CHECK(plan_of(dvd,SHA_OTHER)==1&&b.units==0);
 /* P4 */
 library_rc=-1;CHECK(plan_of(dvd,SHA_DVD)==1&&b.units==0&&b.modules==1);library_rc=1;
 /* P5 */
 bd_variant.sites=no_unlock;dvd_variant.sites=no_unlock;
 CHECK(plan_of(bd,SHA_BD)==1&&b.units==0);CHECK(plan_of(dvd,SHA_DVD)==1&&b.units==0);
 bd_variant.sites=sites;dvd_variant.sites=sites;
 /* R1 */
 new_process(bd,301);adopt_rc=1;logs=0;
 bd->step(bd,&bd->target);CHECK(logs==1&&strstr(last_log,"PID301: disc controls unlocked")&&bd->target.state[0]==1);
 bd->step(bd,&bd->target);CHECK(logs==1&&adopt_calls==1);
 new_process(bd,302);bd->step(bd,&bd->target);CHECK(logs==2&&adopt_calls==2&&strstr(last_log,"apl_bdv PID302"));
 /* R2 */
 uop.unlock=UB_SYS_OFF;adopt_rc=0;snprintf(adopt_why,sizeof adopt_why,"not in the plan");
 new_process(dvd,401);dvd->step(dvd,&dvd->target);CHECK(logs==2&&dvd->target.state[0]==1);
 uop.unlock=UB_SYS_ON;new_process(dvd,402);dvd->step(dvd,&dvd->target);CHECK(logs==3&&strstr(last_log,"apl_meda_dvdv PID402: disc controls as the disc says (not in the plan)"));
 uop.unlock=UB_SYS_OFF;snprintf(adopt_why,sizeof adopt_why,"site-not-stock");new_process(dvd,403);dvd->step(dvd,&dvd->target);CHECK(logs==4&&strstr(last_log,"(site-not-stock)"));
 /* R3 */
 adopt_rc=-1;adopt_calls=0;uop.unlock=UB_SYS_ON;new_process(bd,501);
 for(int i=0;i<RECEIPT_TICKS-1;i++)bd->step(bd,&bd->target);
 CHECK(adopt_calls==RECEIPT_TICKS-1&&!bd->target.state[0]&&logs==4);
 bd->step(bd,&bd->target);CHECK(bd->target.state[0]==1&&logs==5&&strstr(last_log,"no pre-main receipt; disc controls status unknown"));
 bd->step(bd,&bd->target);CHECK(adopt_calls==RECEIPT_TICKS);
 uop.unlock=UB_SYS_OFF;new_process(bd,502);for(int i=0;i<RECEIPT_TICKS;i++)bd->step(bd,&bd->target);CHECK(bd->target.state[0]==1&&logs==5);
 /* A1: availability from the flags of the last plans and the launcher */
 uop.known[0]=uop.known[1]=0;memset(&native_part,0,sizeof native_part);
 tick();CHECK(avail==0);
 CHECK(plan_of(bd,SHA_BD)==1&&plan_of(dvd,SHA_DVD)==1&&uop.known[0]&&uop.known[1]);
 tick();CHECK(avail==0);                                               /* the launcher not installed */
 native_part.target.installed=1;native_part.target.pid=77;tick();CHECK(avail==1);
 native_part.tripped=1;tick();CHECK(avail==0);native_part.tripped=0;
 native_on=0;tick();CHECK(avail==0);native_on=1;
 native_part.target.pid=0;tick();CHECK(avail==0);native_part.target.pid=77;
 CHECK(plan_of(bd,SHA_OTHER)==1&&!uop.known[0]);tick();CHECK(avail==1);       /* apl_meda_dvdv still known */
 CHECK(plan_of(dvd,SHA_OTHER)==1&&!uop.known[1]);tick();CHECK(avail==0);      /* neither: no row */
 CHECK(plan_of(dvd,SHA_DVD)==1);tick();CHECK(avail==1);
 /* A2 */
 refreshes=0;kicks=0;note[0]=0;
 uop.unlock=UB_SYS_ON;set(o,UB_SYS_ON,7);CHECK(kicks==1&&refreshes==0);
 pass(&ub_module_uop);CHECK(refreshes==1&&!strcmp(note,"applies from the next disc on"));tick();CHECK(refreshes==1);
 refresh_rc=-1;set(o,UB_SYS_OFF,8);tick();CHECK(refreshes==2&&strstr(note,"not in place yet"));
 tick();CHECK(refreshes==3);refresh_rc=5;tick();CHECK(refreshes==4&&!strcmp(note,"applies from the next disc on"));tick();CHECK(refreshes==4);
 if(failures){printf("uop_test FAILED: %d\n",failures);return 1;}
 printf("uop_test passed: Off adds nothing; On adds uop_bd and uop_dvd (libnavi_api.so) with the unlock choice at every site; another build, another library or a missing choice adds nothing; each process's receipt said once; the row offered only with the launcher in place and a known build; On/Off one plan refresh, from the next disc on\n");
 return 0;
}
