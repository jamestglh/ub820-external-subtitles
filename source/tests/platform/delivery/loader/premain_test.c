/* The pre-main loader's own logic on the host, natively (no emulation):
 * the environment restored in place, the write primitive and its
 * complete undo on real executable pages of this binary, with a site across
 * a page boundary and the kernel's partial mprotect modelled, the
 * /proc/self/mem primitive, and the receipt with its CLOEXEC lease read back
 * by the helper (platform/delivery/premain.c). Real ARM installs: premain_loader_test.py. */
#define _GNU_SOURCE
#define UB_PREMAIN_TEST
#include "platform/delivery/loader/premain.c"
#include "platform/delivery/premain.h"
#include "platform/delivery/plan_build.h"
#include "generated/payloads.h"
#include "platform/supervisor/ub.h"
#include <sys/wait.h>

struct ub_module *const ub_modules[]={0};
static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL premain_test:%d: %s\n",__LINE__,#c);failures++;}}while(0)
/* Two pages of never executed code: a write site across their boundary. */
__asm__(".section .text.ub_victim,\"ax\",@progbits\n.balign 4096\nub_victim:\n.fill 8192,1,0x90\n.previous\n");
extern char ub_victim[];

static int prot_of(uint32_t a){if(read_maps())return -1;const struct ub_vma *v=vma_at(a);return v?v->prot:-1;}
static void reset_writes(void){write_count=0;fault_kind=0;fault_count=0;fault_at=0;}
static void set_fault(const char *spec){setenv("UB820_PREMAIN_FAULT",spec,1);fault_init();fault_count=0;}
static void write_case(int mem,const char *fault_spec,int expect_ok){
 uint32_t at=(uint32_t)(uintptr_t)(ub_victim+4094);unsigned char want[4]={0xde,0xad,0xbe,0xef},before[4];
 reset_writes();use_mem=mem;CHECK(!read_maps());
 memcpy(before,(void *)(uintptr_t)at,4);
 CHECK(prot_of(at)==(PROT_READ|PROT_EXEC)&&prot_of(at+4)==(PROT_READ|PROT_EXEC));CHECK(!read_maps());
 if(mem){memfd=open("/proc/self/mem",O_RDWR|O_CLOEXEC);CHECK(memfd>=0);}
 CHECK(!stage(at,want,4));
 if(fault_spec)set_fault(fault_spec);
 int rc=put_bytes(&writes[0],want);
 CHECK(expect_ok?rc==0:rc!=0);
 if(expect_ok)CHECK(!memcmp((void *)(uintptr_t)at,want,4));
 /* the undo of a committed or failed write: bytes and both pages' protections */
 fault_kind=0;
 CHECK(!undo(0,1));
 CHECK(!memcmp((void *)(uintptr_t)at,before,4));
 CHECK(prot_of(at)==(PROT_READ|PROT_EXEC));CHECK(prot_of(at+4)==(PROT_READ|PROT_EXEC));
 if(memfd>=0){close(memfd);memfd=-1;}
 unsetenv("UB820_PREMAIN_FAULT");
}
int main(void){
 char *env[8],a[]="HOME=/root",b[96],c[]="UB820_PREMAIN=v1",d[]="OTHER=1",*bp;
 /* F5: our token leaves LD_PRELOAD in its own string; others keep order */
 int was=snprintf(b,sizeof b,"LD_PRELOAD=first.so:%s second.so\tthird.so",UB_PREMAIN_LOADER);bp=b;
 env[0]=a;env[1]=b;env[2]=c;env[3]=d;env[4]=0;environ=env;
 environment_restore();
 CHECK(!strcmp(getenv("LD_PRELOAD"),"first.so second.so third.so"));CHECK(env[1]==bp);CHECK(!getenv("UB820_PREMAIN")&&!strcmp(getenv("OTHER"),"1"));
 /* the tail the compaction freed holds no part of the old value */
 {int zero=1;for(int k=(int)strlen(b);k<was;k++)zero&=b[k]==0;CHECK(zero);}
 /* the dropped strings are blanked in the block itself (/proc/<pid>/environ, device M1) */
 {int zero=1;for(size_t k=0;k<sizeof c-1;k++)zero&=c[k]==0;CHECK(zero);}
 strcpy(c,"UB820_PREMAIN=v1");
 was=snprintf(b,sizeof b,"LD_PRELOAD=%s",UB_PREMAIN_LOADER);env[0]=a;env[1]=b;env[2]=c;env[3]=0;environ=env;
 environment_restore();CHECK(!getenv("LD_PRELOAD")&&!getenv("UB820_PREMAIN")&&!strcmp(getenv("HOME"),"/root"));
 {int zero=1;for(int k=0;k<was;k++)zero&=b[k]==0;CHECK(zero);} /* the whole entry, the loader's path included, gone from the block */
 strcpy(c,"UB820_PREMAIN=v1");
 snprintf(b,sizeof b,"LD_PRELOAD=::%s::",UB_PREMAIN_LOADER);env[0]=b;env[1]=0;environ=env;
 environment_restore();CHECK(!getenv("LD_PRELOAD"));
 /* F1: both primitives, clean and with faults; never a page left without X */
 write_case(0,0,1);
 write_case(0,"mprotect-partial:1",0);   /* kernel stopped after the first VMA */
 write_case(0,"mprotect-fail:2",0);      /* the restore after the copy failed */
 write_case(0,"mprotect-fail:1",0);      /* nothing changed */
 write_case(1,0,1);
 write_case(1,"memwrite-fail:1",0);
 /* a staged site must lie in executable memory; overlapping sites refused */
 {static unsigned char data[8];unsigned char x[4]={1,2,3,4};reset_writes();CHECK(!read_maps());
  CHECK(stage((uint32_t)(uintptr_t)data,x,4)<0);CHECK(!stage((uint32_t)(uintptr_t)ub_victim,x,4));CHECK(stage((uint32_t)(uintptr_t)ub_victim+2,x,4)<0);reset_writes();}
 /* receipts: written by the loader, read by the helper */
 {char why[64],stat[4096];unsigned long long born;struct ub_plan_builder pb;static unsigned char pbuf[64*1024] __attribute__((aligned(8)));
  CHECK(ub_native_wait_read("/proc/self/stat",stat,sizeof stat)>0&&(born=ub_native_wait_birth(stat)));
  mkdir(UB_PREMAIN_DIR,0700);mkdir(UB_PREMAIN_DIR "/r",0700);
  memset(&plan,0,sizeof plan);receipt(1,10,"no-plan",0);
  CHECK(ub_premain_adopt(getpid(),born,"x",why,sizeof why)==0&&!strcmp(why,"no-plan"));
  CHECK(ub_premain_adopt(getpid(),born+1,"x",why,sizeof why)<0);
  /* a plan with two units: one installed, one refused by its guard */
  const struct ub_patch_variant *v=&ub_patches_region_bd_source.variants[0];unsigned char ch[3]={1,1,1};
  struct ub_plan_identity me={1,2,3};
  CHECK(!ub_plan_begin(&pb,ub_patches_region_bd_source.variants[0].sha256,me,0,0,7));
  CHECK(ub_plan_add_patch(&pb,"region_bd_source",v,ch)==0);CHECK(ub_plan_add_patch(&pb,"second",v,ch)==1);
  size_t n=ub_plan_finish(&pb,pbuf,sizeof pbuf);CHECK(n&&!ub_plan_validate(&plan,pbuf,n));
  strcpy(units[0].name,"region_bd_source");units[0].status=0;strcpy(units[1].name,"second");units[1].status="guard";
  if(lease>=0){close(lease);lease=-1;}
  receipt(1,10,0,0);CHECK(lease>=64);
  CHECK(ub_premain_adopt(getpid(),born,"region_bd_source",why,sizeof why)==1);
  CHECK(ub_premain_adopt(getpid(),born,"second",why,sizeof why)==0&&!strcmp(why,"guard"));
  CHECK(ub_premain_adopt(getpid(),born,"absent",why,sizeof why)==0&&!strcmp(why,"not in the plan"));
  /* 16 units with 63-byte names: every unit in the line */
  {char names[16][64];CHECK(!ub_plan_begin(&pb,ub_patches_region_bd_source.variants[0].sha256,me,0,0,8));
   for(int k=0;k<16;k++){snprintf(names[k],64,"unit%02d_%055d",k,k);CHECK(ub_plan_add_patch(&pb,names[k],v,ch)==k);}
   n=ub_plan_finish(&pb,pbuf,sizeof pbuf);CHECK(n&&!ub_plan_validate(&plan,pbuf,n));
   for(int k=0;k<16;k++){strcpy(units[k].name,names[k]);units[k].status=k==15?0:"site-not-stock";}
   if(lease>=0){close(lease);lease=-1;}
   receipt(1,10,0,0);
   CHECK(ub_premain_adopt(getpid(),born,names[15],why,sizeof why)==1);
   CHECK(ub_premain_adopt(getpid(),born,names[0],why,sizeof why)==0&&!strcmp(why,"site-not-stock"));}
  /* the lease proves this image: closed (as after exec) = no receipt */
  close(lease);lease=-1;CHECK(ub_premain_adopt(getpid(),born,"region_bd_source",why,sizeof why)<0);
  memset(&plan,0,sizeof plan);}
 printf("premain_test %s\n",failures?"FAILED":"passed: in-place environment, write primitive and undo (partial mprotect, restore failure, /proc/self/mem), receipts with lease");
 return failures?1:0;
}
