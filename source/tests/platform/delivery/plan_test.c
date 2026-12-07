/* Launch plans (platform/delivery/plan.h, platform/delivery/plan_build.c) from the real embedded
 * payloads and patch sets (generated/payloads.c), and the parser under
 * mutation. Built on the host with ASan + UBSan (alignment, no recovery) and
 * on ARMv7 Thumb under qemu-arm (the ARM parser test): every accepted plan is
 * walked through every table the loader reads through a structure cast. */
#define _GNU_SOURCE
#include "platform/delivery/plan_build.h"
#include "generated/payloads.h"
#include <stdio.h>
#include <stdlib.h>

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL plan_test:%d: %s\n",__LINE__,#c);failures++;}}while(0)
static unsigned char buf[1024*1024] __attribute__((aligned(8))),work[1024*1024] __attribute__((aligned(8)));

static unsigned walk(const struct ub_plan_view *v){
 unsigned sum=0;
 for(uint32_t i=0;i<v->h->module_count;i++){const struct ub_plan_module *m=ub_plan_module_at(v,i);sum+=m->name_length+(unsigned)m->id.size+v->raw[m->name_offset+m->name_length-1];}
 for(uint32_t i=0;i<v->h->unit_count;i++){
  const struct ub_plan_unit *u=ub_plan_unit_at(v,i);sum+=v->raw[u->name_offset+u->name_length-1];
  for(uint32_t k=0;k<u->guard_count;k++){const struct ub_plan_guard *g=ub_plan_guards(v,u)+k;sum+=(unsigned)g->id.ino+v->raw[g->path_offset+g->path_length-1];}
  if(u->kind==UB_UNIT_PAYLOAD){
   const struct ub_plan_hook *h=ub_plan_hooks(v,u);const struct ub_plan_binding *b=ub_plan_bindings(v,u);
   for(uint32_t k=0;k<u->site_count;k++)sum+=h[k].target+v->raw[h[k].expected_offset+h[k].length-1]+v->raw[h[k].trampoline_offset+h[k].trampoline_length-1]+
    v->raw[h[k].replacement_offset+h[k].replacement_length-1]+v->raw[h[k].original_offset+h[k].original_length-1];
   for(uint32_t k=0;k<u->binding_count;k++)sum+=b[k].value+v->raw[b[k].name_offset+b[k].name_length-1];
   sum+=v->raw[u->elf_offset+u->elf_size-1];
  }else{
   const struct ub_plan_patch *p=ub_plan_patches(v,u);
   for(uint32_t k=0;k<u->site_count;k++){sum+=v->raw[p[k].expected_offset+p[k].length-1]+v->raw[p[k].replacement_offset+p[k].length-1];if(p[k].alternate_offset)sum+=v->raw[p[k].alternate_offset+p[k].length-1];}
  }
 }
 return sum;
}
static unsigned long long rng=88172645463325252ull;
static unsigned rnd(void){rng^=rng<<13;rng^=rng>>7;rng^=rng<<17;return (unsigned)rng;}
static unsigned long accepted,refused;
static void fuzz(const unsigned char *orig,size_t n,unsigned iterations){
 struct ub_plan_view v;
 for(unsigned it=0;it<iterations;it++){
  size_t len=n;memcpy(work,orig,n);
  unsigned kind=rnd()%5,count=1+rnd()%4;
  for(unsigned c=0;c<count;c++){
   size_t at=(size_t)(rnd()%(unsigned)(n<1024?n:1024));if(rnd()&1)at=(size_t)(rnd()%(unsigned)n);
   if(kind==0)work[at]^=(unsigned char)(1u<<(rnd()%8));
   else if(kind==1&&at+4<=len){uint32_t x=rnd();memcpy(work+at,&x,4);}
   else if(kind==2&&at+4<=len){uint32_t x;memcpy(&x,work+at,4);x+=(rnd()%33)-16;memcpy(work+at,&x,4);}
   else if(kind==3&&at+4<=len){uint32_t x=0xffffffffu-(rnd()%64);memcpy(work+at,&x,4);}
   else len=at&~(size_t)7;
  }
  if(!len)len=8;
  if(!ub_plan_validate(&v,work,len)){accepted++;(void)walk(&v);}else refused++;
 }
}
static struct ub_plan_identity id(uint64_t dev,uint64_t ino,uint64_t size){struct ub_plan_identity i={dev,ino,size};return i;}
static size_t check_plan(const char *what,struct ub_plan_builder *b,unsigned iterations){
 struct ub_plan_view v;size_t n=ub_plan_finish(b,buf,sizeof buf),again;
 CHECK(n>0);if(!n){printf("plan_test: %s not built\n",what);return 0;}
 CHECK(!ub_plan_validate(&v,buf,n));(void)walk(&v);
 /* deterministic: the same inputs give the same bytes */
 memcpy(work,buf,n);again=ub_plan_finish(b,buf,sizeof buf);CHECK(again==n&&!memcmp(work,buf,n));
 /* misaligned buffer refused, every truncation refused */
 memcpy(work+4,buf,n);CHECK(ub_plan_validate(&v,work+4,n)==-1);
 for(size_t t=0;t<n;t+=(t<4096?1:61)){memcpy(work,buf,t);if(!ub_plan_validate(&v,work,t)){printf("plan_test: %s truncated to %zu accepted\n",what,t);failures++;break;}}
 memcpy(work,buf,n);fuzz(buf,n,iterations);
 return n;
}
int main(int argc,char **argv){
 unsigned iterations=argc>1?(unsigned)strtoul(argv[1],0,10):20000;
 struct ub_plan_builder b;const struct ub_payload_variant *v;unsigned char choice[3];size_t total=0;
 for(unsigned fw=0;fw<2;fw++){
  /* apl_bdv: precision source + BD region at the source, with a guard */
  const struct ub_payload *p=&ub_payload_external_subtitles_precision_source;v=&p->variants[fw];
  CHECK(!ub_plan_begin(&b,v->sha256,id(7,1001,9074844),UB_PLAN_WRITE_MEM,UB_PLAN_SHIELD_DB,1));
  CHECK(ub_plan_add_module(&b,"libev.so",id(7,77,20000),UB_PLAN_MODULE_BIAS_ZERO,UB_PLAN_ROLE_LIBEV)==1);
  CHECK(ub_plan_add_payload(&b,p,v,0,0)==0);
  const struct ub_patch_variant *pv=ub_patch_variant(&ub_patches_region_bd_source,v->sha256);CHECK(pv&&pv->site_count==3);
  for(unsigned i=0;pv&&i<pv->site_count;i++){int c=ub_patch_choice(&pv->sites[i],"2");CHECK(c>=0);choice[i]=(unsigned char)c;}
  int u=pv?ub_plan_add_patch(&b,"region_bd_source",pv,choice):-1;CHECK(u==1);
  CHECK(!ub_plan_add_guard(&b,u,"/mnt/odd/BDMV/index.bdmv",id(9,5,1234)));
  total+=check_plan("apl_bdv",&b,iterations);
  /* apl_meda_bdplay: engine; apl_setting: settings; apl_meda_dvdv: shield only */
  p=&ub_payload_external_subtitles_engine;v=&p->variants[fw];
  CHECK(!ub_plan_begin(&b,v->sha256,id(7,1002,200000),0,UB_PLAN_SHIELD_UFS,2));
  CHECK(ub_plan_add_module(&b,"libev.so",id(7,77,20000),UB_PLAN_MODULE_BIAS_ZERO,UB_PLAN_ROLE_LIBEV)==1);
  CHECK(ub_plan_add_module(&b,"libufs.so",id(7,78,600000),UB_PLAN_MODULE_BIAS_ZERO,UB_PLAN_ROLE_LIBUFS)==2);
  CHECK(ub_plan_add_payload(&b,p,v,0,0)==0);
  total+=check_plan("apl_meda_bdplay",&b,iterations);
  p=&ub_payload_ui_settings;v=&p->variants[fw];
  CHECK(ub_plan_begin(&b,v->sha256,id(7,1003,1500000),2,UB_PLAN_SHIELD_SETTINGS,3)<0);   /* 2 was the EVW2 legacy flag */
  CHECK(!ub_plan_begin(&b,v->sha256,id(7,1003,1500000),0,UB_PLAN_SHIELD_SETTINGS,3));
  CHECK(ub_plan_add_payload(&b,p,v,0,0)==0);
  total+=check_plan("apl_setting",&b,iterations);
  /* apl_meda_dvdv: region_dvd in libnavi_api.so (M3); the patch names
   * that module, and a library's sites are refused in the program's */
  {static const char *const dvdv[2]={"8ab24aac32c99775c2452d87cd5864b25f66e092cdebef3411100735df75835e","9942a855ebec8d85a12353f27d25b8bc8d7b29ac24bb86442c2544282e0b072e"};
   const struct ub_patch_variant *dv=ub_patch_variant(&ub_patches_region_dvd,dvdv[fw]);unsigned char dc[2];int m;
   CHECK(dv&&dv->site_count==2&&dv->module&&!strcmp(dv->module,"/usr/dtvrec/lib/libnavi_api.so")&&dv->module_sha256&&strlen(dv->module_sha256)==64);
   CHECK(!ub_plan_begin(&b,dvdv[fw],id(7,1004,500000),0,UB_PLAN_SHIELD_UFS,4));
   CHECK(ub_plan_add_module(&b,"libufs.so",id(7,78,600000),UB_PLAN_MODULE_BIAS_ZERO,UB_PLAN_ROLE_LIBUFS)==1);
   CHECK((m=ub_plan_add_module(&b,"libnavi_api.so",id(7,79,365000),0,UB_PLAN_ROLE_NONE))==2);
   if(dv){int g=ub_patch_choice(&dv->sites[0],"free"),c=ub_patch_choice(&dv->sites[1],"3");CHECK(g>=0&&c>=0);dc[0]=(unsigned char)g;dc[1]=(unsigned char)c;
    CHECK(ub_plan_add_patch_in(&b,"region_dvd",dv,dc,m)==0);
    {unsigned char tmp[64*1024] __attribute__((aligned(8)));struct ub_plan_builder copy=b;size_t n=ub_plan_finish(&copy,tmp,sizeof tmp);struct ub_plan_view w;
     CHECK(n&&!ub_plan_validate(&w,tmp,n)&&ub_plan_patches(&w,ub_plan_unit_at(&w,0))[0].module==2&&ub_plan_patches(&w,ub_plan_unit_at(&w,0))[1].module==2);}
    total+=check_plan("apl_meda_dvdv",&b,iterations/4);
    CHECK(!ub_plan_begin(&b,dvdv[fw],id(7,1004,500000),0,UB_PLAN_SHIELD_UFS,4));CHECK(ub_plan_add_patch(&b,"region_dvd",dv,dc)<0); /* not in the program */
    CHECK(!ub_plan_begin(&b,dvdv[fw],id(7,1004,500000),0,UB_PLAN_SHIELD_UFS,4));CHECK(ub_plan_add_patch_in(&b,"region_dvd",dv,dc,1)<0); /* no such module */
   }
   pv=ub_patch_variant(&ub_patches_region_bd_source,ub_payload_external_subtitles_precision_source.variants[fw].sha256);
   CHECK(!ub_plan_begin(&b,dvdv[fw],id(7,1004,500000),0,0,4));CHECK(ub_plan_add_module(&b,"libnavi_api.so",id(7,79,365000),0,0)==1);
   CHECK(ub_plan_add_patch_in(&b,"bd",pv,choice,1)<0);} /* a program's sites never in a library */
  /* a payload whose hooks lie in a library (injector.h variant module): every
   * hook names that module in the plan; a variant and a module that do not
   * belong together are refused both ways (L1-L4) */
  {const struct ub_payload *ep=&ub_payload_external_subtitles_engine;struct ub_payload_variant lv=ep->variants[fw];int m;
   static unsigned char tmp[1024*1024] __attribute__((aligned(8)));size_t n;struct ub_plan_view w;
   lv.module="/usr/dtvrec/lib/libnavi_api.so";lv.module_sha256="a7692f0fa0e7e3dfb3cd90c69a7e9120204ab2c9b55ae3eea9b22e6425b6fbc3";
   CHECK(!ub_plan_begin(&b,lv.sha256,id(7,1005,500000),0,UB_PLAN_SHIELD_UFS,5));
   CHECK(ub_plan_add_module(&b,"libufs.so",id(7,78,600000),UB_PLAN_MODULE_BIAS_ZERO,UB_PLAN_ROLE_LIBUFS)==1);
   CHECK((m=ub_plan_add_module(&b,"libnavi_api.so",id(7,79,365000),0,UB_PLAN_ROLE_NONE))==2);
   CHECK(ub_plan_add_payload_in(&b,ep,&lv,0,0,m)==0);                                    /* L1 */
   n=ub_plan_finish(&b,tmp,sizeof tmp);CHECK(n&&!ub_plan_validate(&w,tmp,n));
   if(n){const struct ub_plan_unit *pu=ub_plan_unit_at(&w,0);CHECK(pu->kind==UB_UNIT_PAYLOAD&&pu->site_count==lv.hook_count);
    for(uint32_t k=0;k<pu->site_count;k++)CHECK(ub_plan_hooks(&w,pu)[k].module==2);}
   CHECK(!ub_plan_begin(&b,lv.sha256,id(7,1005,500000),0,UB_PLAN_SHIELD_UFS,5));CHECK(ub_plan_add_payload(&b,ep,&lv,0,0)<0);   /* L2 not the program */
   CHECK(!ub_plan_begin(&b,lv.sha256,id(7,1005,500000),0,UB_PLAN_SHIELD_UFS,5));CHECK(ub_plan_add_module(&b,"libufs.so",id(7,78,600000),0,0)==1);
   CHECK(ub_plan_add_payload_in(&b,ep,&lv,0,0,1)<0);                                    /* L3 another library */
   CHECK(!ub_plan_begin(&b,lv.sha256,id(7,1005,500000),0,UB_PLAN_SHIELD_UFS,5));CHECK(ub_plan_add_module(&b,"libnavi_api.so",id(7,79,365000),0,0)==1);
   CHECK(ub_plan_add_payload_in(&b,ep,&ep->variants[fw],0,0,1)<0);}                     /* L4 the program's hooks in a library */
 }
 /* guard digests: all or none per unit; the validator's rules */
 {static unsigned char gbuf[64*1024] __attribute__((aligned(8)));struct ub_plan_view gv;size_t gn;
  const struct ub_patch_variant *pv2=ub_patch_variant(&ub_patches_region_bd_source,ub_payload_external_subtitles_precision_source.variants[0].sha256);
  unsigned char c3[3];for(unsigned i=0;i<3;i++){int c=ub_patch_choice(&pv2->sites[i],"2");c3[i]=(unsigned char)c;}
  static const char sha[]="00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff",sha2[]="ffeeddccbbaa99887766554433221100ffeeddccbbaa99887766554433221100";
  CHECK(!ub_plan_begin(&b,pv2->sha256,id(1,1,1),0,0,1));int u2=ub_plan_add_patch(&b,"r",pv2,c3);
  CHECK(!ub_plan_add_guard_digest(&b,u2,"/mnt/odd/BDMV/index.bdmv",id(9,5,1234),sha));CHECK(!ub_plan_add_guard_digest(&b,u2,"/mnt/odd/BDMV/MovieObject.bdmv",id(9,6,99),sha2));
  gn=ub_plan_finish(&b,gbuf,sizeof gbuf);CHECK(gn&&!ub_plan_validate(&gv,gbuf,gn));
  if(gn){const struct ub_plan_unit *gu=ub_plan_unit_at(&gv,0);CHECK((gu->flags&UB_UNIT_GUARD_DIGESTS)&&gu->guard_count==2&&ub_plan_guard_digest(&gv,gu,0)[0]==0x00&&ub_plan_guard_digest(&gv,gu,1)[0]==0xff&&ub_plan_guard_digest(&gv,gu,1)[1]==0xee);
   struct ub_plan_unit *wu=(struct ub_plan_unit *)(void *)(gbuf+gv.h->unit_offset);
   uint32_t keep=wu->digest_offset;wu->digest_offset=(uint32_t)gn-32;CHECK(ub_plan_validate(&gv,gbuf,gn)==-8);  /* table outside the file */
   wu->digest_offset=0;CHECK(ub_plan_validate(&gv,gbuf,gn)==-8);wu->digest_offset=8;CHECK(ub_plan_validate(&gv,gbuf,gn)==-8); /* inside the header */
   wu->digest_offset=keep;wu->flags=0;CHECK(ub_plan_validate(&gv,gbuf,gn)==-8);wu->flags=2|UB_UNIT_GUARD_DIGESTS;CHECK(ub_plan_validate(&gv,gbuf,gn)==-8);}
  CHECK(!ub_plan_begin(&b,pv2->sha256,id(1,1,1),0,0,1));u2=ub_plan_add_patch(&b,"r",pv2,c3);
  CHECK(!ub_plan_add_guard_digest(&b,u2,"/a/b",id(9,5,1234),sha));CHECK(!ub_plan_add_guard(&b,u2,"/a/c",id(9,6,99)));CHECK(!ub_plan_finish(&b,gbuf,sizeof gbuf)); /* mixed */
  CHECK(!ub_plan_begin(&b,pv2->sha256,id(1,1,1),0,0,1));u2=ub_plan_add_patch(&b,"r",pv2,c3);CHECK(ub_plan_add_guard_digest(&b,u2,"/a/b",id(9,5,1234),"xyz")<0);}
 /* builder refusals */
 CHECK(ub_plan_begin(&b,"short",id(1,1,1),0,0,1)<0);
 CHECK(ub_plan_begin(&b,ub_payload_ui_settings.sha256,id(1,1,1),8,0,1)<0);
 CHECK(!ub_plan_begin(&b,ub_payload_ui_settings.sha256,id(1,1,1),0,0,1));
 CHECK(ub_plan_add_module(&b,"bad/name",id(1,2,3),0,0)<0&&!ub_plan_finish(&b,buf,sizeof buf));
 CHECK(!ub_plan_begin(&b,ub_payload_ui_settings.sha256,id(1,1,1),0,0,1));
 CHECK(ub_plan_add_payload(&b,&ub_payload_ui_settings,&ub_payload_ui_settings.variants[0],0,0)==0);
 CHECK(ub_plan_add_payload(&b,&ub_payload_ui_settings,&ub_payload_ui_settings.variants[0],0,0)<0); /* duplicate unit */
 CHECK(!ub_plan_begin(&b,ub_payload_ui_settings.sha256,id(1,1,1),0,0,1));
 CHECK(ub_plan_add_payload(&b,&ub_payload_ui_settings,&ub_payload_ui_settings.variants[0],0,0)==0);
 CHECK(ub_plan_add_guard(&b,0,"/mnt/../etc/passwd",id(1,1,1))<0);
 CHECK(!ub_plan_begin(&b,ub_payload_ui_settings.sha256,id(1,1,1),0,0,1));
 CHECK(ub_plan_add_payload(&b,&ub_payload_ui_settings,&ub_payload_ui_settings.variants[0],0,0)==0);
 CHECK(!ub_plan_finish(&b,buf,4096)); /* too small: never a partial plan */
 /* hand-made violations of single rules */
 {struct ub_plan_view v2;size_t n;struct ub_plan_header *h=(struct ub_plan_header *)(void *)work;
  CHECK(!ub_plan_begin(&b,ub_payload_ui_settings.sha256,id(1,1,1),0,0,1));CHECK(ub_plan_add_payload(&b,&ub_payload_ui_settings,&ub_payload_ui_settings.variants[0],0,0)==0);
  n=ub_plan_finish(&b,buf,sizeof buf);CHECK(n);
  memcpy(work,buf,n);h->flags=4;CHECK(ub_plan_validate(&v2,work,n)==-4);
  memcpy(work,buf,n);h->shield=9;CHECK(ub_plan_validate(&v2,work,n)==-4);
  memcpy(work,buf,n);h->unit_offset+=4;CHECK(ub_plan_validate(&v2,work,n)==-6);
  memcpy(work,buf,n);h->module_count=0;CHECK(ub_plan_validate(&v2,work,n)==-5);
  memcpy(work,buf,n);((struct ub_plan_unit *)(void *)(work+h->unit_offset))->flags=1;CHECK(ub_plan_validate(&v2,work,n)==-8);
  memcpy(work,buf,n);{struct ub_plan_unit *u=(struct ub_plan_unit *)(void *)(work+h->unit_offset);struct ub_plan_hook *k=(struct ub_plan_hook *)(void *)(work+u->site_offset);
   k->trampoline_length=8;CHECK(ub_plan_validate(&v2,work,n)==-14);k->trampoline_length=12;k->target=0xfffffffcu;CHECK(ub_plan_validate(&v2,work,n)==-14);}
  memcpy(work,buf,n);((struct ub_plan_unit *)(void *)(work+h->unit_offset))->site_count=0;CHECK(ub_plan_validate(&v2,work,n)==-11);
 }
 printf("plan_test: %lu mutated plans, %lu accepted and walked, %lu refused; %zu plan bytes from real payloads (1.82 and 1.85)\n",accepted+refused,accepted,refused,total);
 printf("plan_test %s\n",failures?"FAILED":"passed");
 return failures?1:0;
}
