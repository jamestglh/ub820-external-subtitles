/* The helper's side of pre-main delivery (platform/delivery/premain.c), with the real
 * plan builder and real embedded payload/patch data re-pinned to stand-in
 * program files (UB_PREMAIN_BIN_DIR): plan composition from parts (payload
 * units, plan() callbacks adding patch units, the legacy-flag rule),
 * ub_premain_only in this process and from the plan file in another one,
 * unchanged plans not rewritten, a monotonic generation across a restart,
 * clear and sweep; a payload whose hooks lie in a library, and
 * the launch requests of plan() callbacks (LR1-LR6). */
#define _GNU_SOURCE
#include "platform/delivery/premain.h"
#include "platform/delivery/plan_build.h"
#include "generated/payloads.h"
#include "platform/supervisor/ub.h"
#include "platform/delivery/bd_launch.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL premain_helper_test:%d: %s\n",__LINE__,#c);failures++;}}while(0)
static char bdv_sha[65],set_sha[65];
static struct ub_payload_variant clock_variant,settings_variant;
static struct ub_payload clock_payload,settings_payload;
static struct ub_patch_variant region_variant;
static int clock_on=1,region_choice=1; /* index into the site's choices: "2" */

static int region_plan(struct ub_part *p,struct ub_plan_builder *b,const char *sha){
 unsigned char ch[3];(void)p;
 if(strcmp(sha,bdv_sha)||region_choice<0)return 1;
 for(unsigned i=0;i<3;i++)ch[i]=(unsigned char)region_choice;
 ub_plan_add_patch(b,"region_bd_source",&region_variant,ch);
 return 1;
}
static int clock_plan(struct ub_part *p,struct ub_plan_builder *b,const char *sha){(void)p;(void)b;(void)sha;return clock_on;}
static struct ub_part bdv_parts[]={
 {"clock","apl_bdv",bdv_sha,&clock_payload,0,0,0,{0},0,0,clock_plan},
 {"region","apl_bdv",bdv_sha,0,0,0,0,{0},0,0,region_plan},
};
static struct ub_part set_parts[]={{"settings","apl_setting",set_sha,&settings_payload,0,0,0,{0},0,0,0}};
static struct ub_part dvd_parts[]={{"dvd","apl_meda_dvdv",0,0,0,0,0,{0},0,0,0}};      /* no payload, no plan: may patch live */
static struct ub_module bdvm={"bdv","test",1,0,0,bdv_parts,2,0,0,0,0,0};
static struct ub_module setm={"set","test",1,0,0,set_parts,1,0,0,0,0,0};
static struct ub_module dvdm={"dvd","test",1,0,0,dvd_parts,1,0,0,0,0,0};
/* a pre-main payload with its hooks in a library, asking for a launch flag (off until LR1) */
static struct ub_payload_variant navi_variant;static struct ub_payload navi_payload;static char navi_lib_sha[65];
static int navi_wants=1;
static int navi_plan(struct ub_part *p,struct ub_plan_builder *b,const char *sha){(void)p;(void)sha;ub_plan_request_launch(b,UB_BD_LAUNCH_DVD_PAL);return navi_wants;}
static struct ub_part navi_parts[]={{"navi","apl_meda_dvdv",0,&navi_payload,0,0,0,{0},0,0,navi_plan}};
static struct ub_module navim={"navi","test",0,0,0,navi_parts,1,0,0,0,0,0};
struct ub_module *const ub_modules[]={&bdvm,&setm,&dvdm,&navim,0};

static int plan_of(const char *program,struct ub_plan_view *v,unsigned char *buf,size_t cap,struct stat *st){
 char path[256];FILE *f;size_t n;
 snprintf(path,sizeof path,UB_PREMAIN_DIR "/%s.plan",program);
 if(stat(path,st)||!(f=fopen(path,"rb")))return -1;
 n=fread(buf,1,cap,f);fclose(f);
 return ub_plan_validate(v,buf,n);
}
static void copy(const char *from,const char *to){
 static char b[1<<20];FILE *i=fopen(from,"rb"),*o=fopen(to,"wb");size_t n;
 if(!i||!o){CHECK(0);if(i)fclose(i);if(o)fclose(o);return;}
 while((n=fread(b,1,sizeof b,i))>0)fwrite(b,1,n,o);
 fclose(i);fclose(o);
}
static void setup(void){
 mkdir(UB_PREMAIN_BIN_DIR,0700);
 copy("/bin/true",UB_PREMAIN_BIN_DIR "/apl_bdv");copy("/bin/false",UB_PREMAIN_BIN_DIR "/apl_setting");
 copy("/bin/true",UB_PREMAIN_BIN_DIR "/apl_meda_dvdv");
 CHECK(!ub_hash_file(UB_PREMAIN_BIN_DIR "/apl_bdv",bdv_sha));CHECK(!ub_hash_file(UB_PREMAIN_BIN_DIR "/apl_setting",set_sha));
 clock_variant=ub_payload_external_subtitles_precision_source.variants[0];clock_variant.sha256=bdv_sha;
 clock_payload=ub_payload_external_subtitles_precision_source;clock_payload.variants=&clock_variant;clock_payload.variant_count=1;clock_payload.sha256=bdv_sha;
 settings_variant=ub_payload_ui_settings.variants[0];settings_variant.sha256=set_sha;
 settings_payload=ub_payload_ui_settings;settings_payload.variants=&settings_variant;settings_payload.variant_count=1;settings_payload.sha256=set_sha;settings_payload.premain=0;
 region_variant=ub_patches_region_bd_source.variants[0];region_variant.sha256=bdv_sha;
}
int main(int argc,char **argv){
 static unsigned char buf[1<<20] __attribute__((aligned(8)));struct ub_plan_view v;struct stat st,st2;int bits;uint32_t gen;
 if(argc>1&&!strcmp(argv[1],"--restart")){
  /* another process (engage --probe, a restarted helper): the plan file decides */
  setup();
  if(ub_premain_only("apl_bdv")!=1||ub_premain_only("apl_setting")!=1||ub_premain_only("apl_mgr")!=0)return 3;
  gen=(uint32_t)strtoul(argv[2],0,10);
  clock_on=0;bits=ub_premain_publish(1);
  if(bits<0||plan_of("apl_bdv",&v,buf,sizeof buf,&st))return 4;
  return v.h->generation>gen?0:5;
 }
 setup();
 bits=ub_premain_publish(1);
 CHECK(bits==(int)(UB_PREMAIN_BDV|UB_PREMAIN_DVDV|UB_PREMAIN_SETTING));  /* no stand-in for bdplay: no plan */
 /* apl_bdv: payload + patch, never stopped */
 CHECK(!plan_of("apl_bdv",&v,buf,sizeof buf,&st));
 CHECK(v.h&&v.h->unit_count==2&&v.h->flags==UB_PLAN_WRITE_MEM&&v.h->shield==UB_PLAN_SHIELD_DB);
 if(v.h&&v.h->unit_count==2){CHECK(ub_plan_unit_at(&v,0)->kind==UB_UNIT_PAYLOAD&&ub_plan_unit_at(&v,1)->kind==UB_UNIT_PATCH);}
 CHECK(ub_premain_only("apl_bdv")==1&&ub_premain_only("apl_bdv (deleted)")==1);
 /* apl_setting with a payload that is not pre-main (build.py refuses such a
  * manifest for a Class A child): it is not in the plan, the child is never
  * stopped either; dvdv: a part without payload or plan() adds nothing */
 CHECK(!plan_of("apl_setting",&v,buf,sizeof buf,&st2)&&v.h->flags==UB_PLAN_WRITE_MEM&&v.h->unit_count==0);
 CHECK(ub_premain_only("apl_setting")==1);
 CHECK(!plan_of("apl_meda_dvdv",&v,buf,sizeof buf,&st2)&&!(v.h->flags&~UB_PLAN_WRITE_MEM)&&v.h->unit_count==0);CHECK(ub_premain_only("apl_meda_dvdv")==1);
 CHECK(ub_premain_only("apl_meda_bdplay")==0&&ub_premain_only("apl_mgr")==0);
 /* unchanged configuration: nothing rewritten, same generation */
 CHECK(!plan_of("apl_bdv",&v,buf,sizeof buf,&st));gen=v.h->generation;
 CHECK(ub_premain_publish(1)==bits);CHECK(!plan_of("apl_bdv",&v,buf,sizeof buf,&st2));CHECK(st2.st_ino==st.st_ino&&v.h->generation==gen);
 /* a change (region stock, write primitive): a new generation */
 region_choice=-1;CHECK(ub_premain_publish(0)==bits);
 CHECK(!plan_of("apl_bdv",&v,buf,sizeof buf,&st2)&&v.h->generation>gen&&v.h->unit_count==1&&!(v.h->flags&UB_PLAN_WRITE_MEM));gen=v.h->generation;
 /* a part tripped by the breaker leaves the plan */
 bdv_parts[0].tripped=1;CHECK(ub_premain_publish(0)==bits);CHECK(!plan_of("apl_bdv",&v,buf,sizeof buf,&st2)&&v.h->unit_count==0&&v.h->generation>gen);
 bdv_parts[0].tripped=0;CHECK(ub_premain_publish(0)==bits);CHECK(!plan_of("apl_bdv",&v,buf,sizeof buf,&st2));gen=v.h->generation;
 /* restart in the same boot: another process sees the plan files and continues the generation */
 {char g[16],self[512];ssize_t n=readlink("/proc/self/exe",self,sizeof self-1);int status;pid_t pid;
  CHECK(n>0);self[n>0?n:0]=0;snprintf(g,sizeof g,"%u",gen);
  pid=fork();if(!pid){execl(self,self,"--restart",g,(char *)0);_exit(9);}
  CHECK(waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
  if(!WIFEXITED(status)||WEXITSTATUS(status))printf("restart status %#x\n",status);}
 /* sweep: receipts of ended processes go, live ones stay */
 {char path[160];pid_t dead=fork();if(!dead)_exit(0);waitpid(dead,0,0);
  snprintf(path,sizeof path,UB_PREMAIN_RECEIPTS "/%d",(int)dead);FILE *f=fopen(path,"w");if(f){fputs("UBR1\n",f);fclose(f);}
  snprintf(path,sizeof path,UB_PREMAIN_RECEIPTS "/%d",(int)getpid());f=fopen(path,"w");if(f){fputs("UBR1\n",f);fclose(f);}
  CHECK(ub_premain_sweep()==1);CHECK(!access(path,F_OK));unlink(path);}
 /* a library patch variant's module: by identity, its hash checked once, one index per file (M4) */
 {static char libsha[65];struct ub_plan_builder b;struct ub_plan_identity id={1,2,3};int m;
  struct ub_patch_variant lib={"1.82",bdv_sha,0,0,UB_PREMAIN_BIN_DIR "/libstand.so.0",libsha};
  copy("/bin/true",UB_PREMAIN_BIN_DIR "/libstand.so.0");CHECK(!ub_hash_file(UB_PREMAIN_BIN_DIR "/libstand.so.0",libsha));
  CHECK(!ub_plan_begin(&b,bdv_sha,id,0,0,1));
  CHECK((m=ub_premain_library(&b,&lib))==1&&ub_premain_library(&b,&lib)==1&&b.modules==2&&!strcmp(b.module[1].name,"libstand.so.0"));
  libsha[0]^=1;CHECK(ub_premain_library(&b,&lib)<0);libsha[0]^=1;
  lib.module=UB_PREMAIN_BIN_DIR "/absent.so";CHECK(ub_premain_library(&b,&lib)<0);}
 /* LR1 a library payload with a launch request: its unit in the dvdv plan with every hook in that
  * library's module, and the flag in ub_premain_launch; LR2 the library is another build: the unit
  * and its flag stay out, the plan stays; LR3 plan() leaves it out: no flag; LR4 no variant for this
  * program: no flag; LR5 a tripped part: no flag; LR6 a plan not published: none of its flags */
 {char dvdv_sha[65];
  CHECK(!ub_hash_file(UB_PREMAIN_BIN_DIR "/apl_meda_dvdv",dvdv_sha));
  copy("/bin/true",UB_PREMAIN_BIN_DIR "/libnavi_stand.so");CHECK(!ub_hash_file(UB_PREMAIN_BIN_DIR "/libnavi_stand.so",navi_lib_sha));
  navi_variant=ub_payload_external_subtitles_engine.variants[0];navi_variant.sha256=dvdv_sha;
  navi_variant.module=UB_PREMAIN_BIN_DIR "/libnavi_stand.so";navi_variant.module_sha256=navi_lib_sha;
  navi_payload=ub_payload_external_subtitles_engine;navi_payload.variants=&navi_variant;navi_payload.variant_count=1;navi_payload.sha256=dvdv_sha;navi_payload.premain=1;
  CHECK(ub_premain_launch()==0);
  navim.enabled=1;CHECK(ub_premain_publish(0)==bits);
  CHECK(!plan_of("apl_meda_dvdv",&v,buf,sizeof buf,&st2)&&v.h->unit_count==1&&v.h->module_count>=2);
  if(v.h&&v.h->unit_count==1){const struct ub_plan_unit *u=ub_plan_unit_at(&v,0);uint32_t lib=v.h->module_count-1;
   CHECK(u->kind==UB_UNIT_PAYLOAD&&!strncmp((const char *)v.raw+ub_plan_module_at(&v,lib)->name_offset,"libnavi_stand.so",16));
   for(uint32_t k=0;k<u->site_count;k++)CHECK(ub_plan_hooks(&v,u)[k].module==lib);}
  CHECK(ub_premain_launch()==UB_BD_LAUNCH_DVD_PAL);                                          /* LR1 */
  navi_lib_sha[0]^=1;CHECK(ub_premain_publish(0)==bits);
  CHECK(!plan_of("apl_meda_dvdv",&v,buf,sizeof buf,&st2)&&v.h->unit_count==0&&ub_premain_launch()==0);   /* LR2 */
  navi_lib_sha[0]^=1;CHECK(ub_premain_publish(0)==bits&&ub_premain_launch()==UB_BD_LAUNCH_DVD_PAL);
  navi_wants=0;CHECK(ub_premain_publish(0)==bits&&ub_premain_launch()==0);navi_wants=1;   /* LR3 */
  navi_variant.sha256=set_sha;CHECK(ub_premain_publish(0)==bits&&ub_premain_launch()==0);navi_variant.sha256=dvdv_sha;   /* LR4 */
  navi_parts[0].tripped=1;CHECK(ub_premain_publish(0)==bits&&ub_premain_launch()==0);navi_parts[0].tripped=0;   /* LR5 */
  CHECK(ub_premain_publish(0)==bits&&ub_premain_launch()==UB_BD_LAUNCH_DVD_PAL);
  unlink(UB_PREMAIN_BIN_DIR "/apl_meda_dvdv");CHECK(ub_premain_publish(0)==(bits&~(int)UB_PREMAIN_DVDV)&&ub_premain_launch()==0);   /* LR6 */
  copy("/bin/true",UB_PREMAIN_BIN_DIR "/apl_meda_dvdv");navim.enabled=0;}
 /* clear: no plans, nothing refused any more */
 ub_premain_clear();CHECK(plan_of("apl_bdv",&v,buf,sizeof buf,&st)<0);CHECK(ub_premain_only("apl_bdv")==0);
 printf("premain_helper_test %s\n",failures?"FAILED":"passed: plan composition, refusal in and across processes, no rewrite when unchanged, generation across restart, sweep, clear");
 return failures?1:0;
}
