/* Host tool for premain_loader_test.py: a launch plan from the real embedded
 * payloads and patch sets (platform/delivery/plan_build.c, the helper's own builder) for a
 * real firmware executable, plus deliberate defects for the negative cases.
 *   plan_tool <out> <exe> <program> <variant 0|1> <flags> [option...]
 * options: libev=<path> libufs=<path> unit=precision|engine|settings
 *   region=<choice> guard=<path> guardbad=<path> guardcontent=<path> notstock import abi misalign
 *   span=<hex VA> (a 4-byte patch across that address, for the F1 test)
 *   badsym (the first hook's replacement symbol points outside the image)
 *   navi=<path> dvd=<gate>,<source> dvdauto=<gate>,<source> (region_dvd units)
 *   navihook=<hex VA> (after navi=: a payload unit whose one 4-byte hook lies in libnavi_api.so at
 *     that address, its expected bytes read from the library, its trampoline made as build.py
 *     makes it for a prefix without PC use: a library hook of a pre-main payload)
 *   uop=<choice> (uop_bd in apl_bdv, or uop_dvd in libnavi_api.so after navi=: that choice at every site)
 *   palnavi (after navi=: the real PAL DVD translation payload dvd_pal_navi, its hooks in libnavi_api.so)
 *   (the ESL style and libtiwin outline units went with ESL: one engine) */
#define _GNU_SOURCE
#include "platform/delivery/plan_build.h"
#include "generated/payloads.h"
#include "platform/delivery/image.h"
#include <elf.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

static struct ub_plan_identity ident(const char *path){
 struct stat st;struct ub_plan_identity id={0,0,0};
 if(!stat(path,&st)){id.dev=(uint64_t)st.st_dev;id.ino=(uint64_t)st.st_ino;id.size=(uint64_t)st.st_size;}
 return id;
}
static unsigned char file_bytes[16*1024*1024] __attribute__((aligned(8)));
static int read_va(const char *path,uint32_t va,unsigned char *out,size_t n){
 FILE *f=fopen(path,"rb");size_t size;Elf32_Ehdr *e=(Elf32_Ehdr *)(void *)file_bytes;
 if(!f)return -1;size=fread(file_bytes,1,sizeof file_bytes,f);fclose(f);
 for(unsigned i=0;i<e->e_phnum;i++){Elf32_Phdr *p=(Elf32_Phdr *)(void *)(file_bytes+e->e_phoff)+i;
  if(p->p_type==PT_LOAD&&va>=p->p_vaddr&&va+n<=p->p_vaddr+p->p_filesz&&p->p_offset+(va-p->p_vaddr)+n<=size){memcpy(out,file_bytes+p->p_offset+(va-p->p_vaddr),n);return 0;}}
 return -1;
}
static unsigned char elf_copy[1024*1024] __attribute__((aligned(8)));
int main(int argc,char **argv){
 static unsigned char out[2*1024*1024] __attribute__((aligned(8)));
 struct ub_plan_builder b;const char *exe,*program;unsigned variant;uint32_t flags,shield;int last=-1,navi=-1,badsym=0,mutate_abi=0,mutate_align=0,notstock=0,import=0;
 static struct ub_payload pcopy;static struct ub_payload_variant vcopy;static struct ub_hook_spec hcopy[64];static unsigned char bad[4]={0,0xbf,0,0xbf};
 if(argc<6){fprintf(stderr,"usage\n");return 2;}
 exe=argv[2];program=argv[3];variant=(unsigned)atoi(argv[4]);flags=(uint32_t)strtoul(argv[5],0,0);
 shield=!strcmp(program,"apl_bdv")?UB_PLAN_SHIELD_DB:!strcmp(program,"apl_setting")?UB_PLAN_SHIELD_SETTINGS:UB_PLAN_SHIELD_UFS;
 for(int i=6;i<argc;i++){if(!strcmp(argv[i],"notstock"))notstock=1;if(!strcmp(argv[i],"import"))import=1;if(!strcmp(argv[i],"badsym"))badsym=1;}
 const struct ub_payload *ref=!strcmp(program,"apl_bdv")?&ub_payload_external_subtitles_precision_source:!strcmp(program,"apl_meda_bdplay")?&ub_payload_external_subtitles_engine:&ub_payload_ui_settings;
 const char *sha=ref->variants[variant<ref->variant_count?variant:0].sha256;
 if(!strcmp(program,"apl_meda_dvdv"))sha=variant?"9942a855ebec8d85a12353f27d25b8bc8d7b29ac24bb86442c2544282e0b072e":"8ab24aac32c99775c2452d87cd5864b25f66e092cdebef3411100735df75835e";
 if(ub_plan_begin(&b,sha,ident(exe),flags,shield,1)){fprintf(stderr,"begin\n");return 1;}
 for(int i=6;i<argc;i++){
  const char *a=argv[i];
  if(!strncmp(a,"libev=",6))ub_plan_add_module(&b,"libev.so",ident(a+6),0,UB_PLAN_ROLE_LIBEV);
  else if(!strncmp(a,"libufs=",7))ub_plan_add_module(&b,"libufs.so",ident(a+7),0,UB_PLAN_ROLE_LIBUFS);
  else if(!strncmp(a,"unit=",5)){
   const struct ub_payload *p=!strcmp(a+5,"precision")?&ub_payload_external_subtitles_precision_source:!strcmp(a+5,"engine")?&ub_payload_external_subtitles_engine:&ub_payload_ui_settings;
   const struct ub_payload_variant *v=&p->variants[variant<p->variant_count?variant:0];
   if(notstock||import||badsym){
    pcopy=*p;vcopy=*v;memcpy(hcopy,v->hooks,v->hook_count*sizeof *hcopy);vcopy.hooks=hcopy;
    if(notstock)hcopy[1].expected=bad;
    if(import){memcpy(elf_copy,p->elf,p->elf_size);unsigned char *k=memmem(elf_copy,p->elf_size,"pthread_create",15);if(k)memcpy(k,"pthread_creatX",14);pcopy.elf=elf_copy;}
    if(badsym){struct elf e;Elf32_Sym *sym;memcpy(elf_copy,p->elf,p->elf_size);
     if(view(&e,elf_copy,p->elf_size)||!(sym=findsym_n(&e,(const unsigned char *)v->hooks[0].replacement,strlen(v->hooks[0].replacement)))){fprintf(stderr,"badsym\n");return 1;}
     sym->st_value=0x00fffff1u;pcopy.elf=elf_copy;}
    p=&pcopy;v=&vcopy;
   }
   last=ub_plan_add_payload(&b,p,v,0,0);
  }else if(!strncmp(a,"region=",7)){
   const struct ub_patch_variant *v=ub_patch_variant(&ub_patches_region_bd_source,sha);unsigned char ch[3];
   for(unsigned k=0;v&&k<3;k++)ch[k]=(unsigned char)ub_patch_choice(&v->sites[k],a+7);
   last=v?ub_plan_add_patch(&b,"region_bd_source",v,ch):-1;
  }else if(!strncmp(a,"uop=",4)){   /* the disc-controls unit of this program, one choice at every site */
   int dvd=strcmp(program,"apl_bdv")!=0;
   const struct ub_patch_variant *v=ub_patch_variant(dvd?&ub_patches_uop_dvd:&ub_patches_uop_bd,sha);unsigned char ch[UB_PLAN_MAX_SITES];
   for(unsigned k=0;v&&k<v->site_count;k++){int c=ub_patch_choice(&v->sites[k],a+4);if(c<0){fprintf(stderr,"uop: unknown choice\n");return 1;}ch[k]=(unsigned char)c;}
   last=!v?-1:dvd?ub_plan_add_patch_in(&b,"uop_dvd",v,ch,navi):ub_plan_add_patch(&b,"uop_bd",v,ch);
  }else if(!strncmp(a,"navi=",5))navi=ub_plan_add_module(&b,"libnavi_api.so",ident(a+5),0,UB_PLAN_ROLE_NONE);
  else if(!strncmp(a,"dvd=",4)||!strncmp(a,"dvdauto=",8)){  /* <gate choice>,<source choice>: region_dvd(_auto) in libnavi_api.so */
   int automatic=a[3]=='a';const char *c=a+(automatic?8:4);
   const struct ub_patch_variant *v=ub_patch_variant(&ub_patches_region_dvd,sha);char gate[16]={0};const char *comma=strchr(c,',');unsigned char ch[2];int g,src;
   if(!v||!comma||(size_t)(comma-c)>=sizeof gate){fprintf(stderr,"dvd: no variant or bad choice\n");return 1;}
   memcpy(gate,c,(size_t)(comma-c));g=ub_patch_choice(&v->sites[0],gate);src=ub_patch_choice(&v->sites[1],comma+1);
   if(g<0||src<0){fprintf(stderr,"dvd: unknown choice\n");return 1;}
   ch[0]=(unsigned char)g;ch[1]=(unsigned char)src;last=ub_plan_add_patch_in(&b,automatic?"region_dvd_auto":"region_dvd",v,ch,navi);
  }else if(!strcmp(a,"palnavi")){   /* the PAL DVD unit as engage's plan builder adds it (premain.c): its variant, in the library */
   const struct ub_payload_variant *v=ub_payload_variant(&ub_payload_dvd_pal_navi,sha);
   if(navi<0||!v){fprintf(stderr,"palnavi: needs navi=<path> first and a variant for this program\n");return 1;}
   last=ub_plan_add_payload_in(&b,&ub_payload_dvd_pal_navi,v,0,0,navi);
  }else if(!strncmp(a,"navihook=",9)){
   static struct ub_payload lp;static struct ub_payload_variant lv;static struct ub_hook_spec lh;static unsigned char lexp[4],ltramp[12];
   static const unsigned char ldr_pc[4]={0xdf,0xf8,0x00,0xf0};   /* ldr.w pc,[pc,#0] */
   const struct ub_payload *base=&ub_payload_native_events_launch;uint32_t va=(uint32_t)strtoul(a+9,0,16),back=va+4u+1u;
   if(strncmp(argv[i-1],"navi=",5)||navi<0||read_va(argv[i-1]+5,va,lexp,4)){fprintf(stderr,"navihook: needs navi=<path> first and a mapped VA\n");return 1;}
   memcpy(ltramp,lexp,4);memcpy(ltramp+4,ldr_pc,4);memcpy(ltramp+8,&back,4);
   lh=base->variants[0].hooks[0];lh.target=va;lh.length=4;lh.expected=lexp;lh.trampoline=ltramp;lh.trampoline_length=12;
   lv=base->variants[0];lv.sha256=sha;lv.hooks=&lh;lv.hook_count=1;lv.bindings=0;lv.binding_count=0;lv.gateway_hint=0;
   lv.module="/usr/dtvrec/lib/libnavi_api.so";lv.module_sha256="-";lp=*base;lp.variants=&lv;lp.variant_count=1;
   last=ub_plan_add_payload_in(&b,&lp,&lv,0,0,navi);
  }else if(!strncmp(a,"guard=",6)){char h[65];if(ub_hash_file(a+6,h)){fprintf(stderr,"guard: hash\n");return 1;}ub_plan_add_guard_digest(&b,last,a+6,ident(a+6),h);}
  else if(!strncmp(a,"guardbad=",9)){struct ub_plan_identity id=ident(a+9);id.size++;ub_plan_add_guard(&b,last,a+9,id);}
  else if(!strncmp(a,"guardcontent=",13)){  /* the right identity, other content (a reused inode on another disc) */
   char h[65];if(ub_hash_file(a+13,h)){fprintf(stderr,"guard: hash\n");return 1;}h[0]=h[0]=='0'?'1':'0';ub_plan_add_guard_digest(&b,last,a+13,ident(a+13),h);}
  else if(!strncmp(a,"span=",5)){
   static unsigned char expected[4],repl[4];static const char *names[]={"x"};static const unsigned char *choices[]={repl};
   static struct ub_patch_site site;static struct ub_patch_variant pv;
   uint32_t va=(uint32_t)strtoul(a+5,0,16)-2;
   if(read_va(exe,va,expected,4)){fprintf(stderr,"span: %08x not in a segment\n",va);return 1;}
   for(int k=0;k<4;k++)repl[k]=(unsigned char)(expected[k]^0xff);
   site=(struct ub_patch_site){"span",va,4,expected,names,choices,1};pv=(struct ub_patch_variant){"test",sha,&site,1,0,0};
   unsigned char ch[1]={0};last=ub_plan_add_patch(&b,"span_patch",&pv,ch);
  }else if(!strcmp(a,"abi"))mutate_abi=1;
  else if(!strcmp(a,"misalign"))mutate_align=1;
 }
 size_t n=ub_plan_finish(&b,out,sizeof out);
 if(!n){fprintf(stderr,"plan not built\n");return 1;}
 if(mutate_abi)((struct ub_plan_header *)(void *)out)->loader_abi^=1;
 if(mutate_align)((struct ub_plan_header *)(void *)out)->unit_offset+=4;
 FILE *f=fopen(argv[1],"wb");if(!f||fwrite(out,1,n,f)!=n)return 1;fclose(f);
 printf("%s: %zu bytes, %u units\n",argv[1],n,b.units);
 return 0;
}
