/* platform/delivery/image.h with every real embedded payload: the remote transport's two
 * phases (relocate at base 0, then rebase) and the local transport's single
 * relocation at the final base give the same bytes; a missing strong import
 * is reported by name; gateway clusters cover the real Class B hook sets
 * (apl_mgr: 0x140b8/0x2e4f0 and libeep/libfpc 656 MiB away; apl_dispsrv:
 * menu and libmulang) with pages placed in free gaps of the player's own maps. */
#define _GNU_SOURCE
#include "platform/delivery/image.h"
#include "generated/payloads.h"
#include <stdio.h>
#include <stdlib.h>

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL image_test:%d: %s\n",__LINE__,#c);failures++;}}while(0)
static uint32_t fake_resolve(void *ctx,const char *name){uint32_t h=2166136261u;(void)ctx;for(;*name;name++)h=(h^(unsigned char)*name)*16777619u;return h|1u;}
static const char *drop;
static uint32_t dropping_resolve(void *ctx,const char *name){return drop&&!strcmp(name,drop)?0:fake_resolve(ctx,name);}
static unsigned char a[16<<20] __attribute__((aligned(8))),b[16<<20] __attribute__((aligned(8)));

static void equivalence(const struct ub_payload *p){
 struct elf e;uint32_t span,base=0x40120000u;
 CHECK(!view(&e,p->elf,p->elf_size));span=image_span(&e);CHECK(span);if(!span)return;
 memset(a,0,span);memset(b,0,span);image_copy(&e,a);image_copy(&e,b);
 CHECK(!image_relocate(&e,a,span,base,fake_resolve,0,0));
 CHECK(!image_relocate(&e,b,span,0,fake_resolve,0,0));image_rebase(&e,b,base);
 CHECK(!memcmp(a,b,span));
 for(unsigned i=0;i<p->variants[0].hook_count;i++){
  CHECK(symbol_address(&e,base,p->variants[0].hooks[i].replacement)&&symbol_address(&e,base,p->variants[0].hooks[i].original_pointer));
 }
}
/* Real Class B hook sets (generated/payloads.c, 1.82): every short hook must
 * reach a gateway page of its cluster; one page per process cannot. */
struct hook { uint32_t target,length; };
static void clusters(const char *what,struct hook *h,unsigned n,const struct ub_vma *maps,unsigned nm,unsigned expect){
 uint32_t t[16],l[16];struct ub_cluster c[8];unsigned count,i,j;
 for(i=0;i<n;i++)for(j=i+1;j<n;j++)if(h[j].target<h[i].target){struct hook x=h[i];h[i]=h[j];h[j]=x;}
 for(i=0;i<n;i++){t[i]=h[i].target;l[i]=h[i].length;}
 /* one page for the whole process (the first design) */
 {struct ub_cluster all={t[0],t[n-1],0,n,0};int ok=0;for(i=0;i<nm&&!ok;i++)ok=gateway_reaches((maps[i].hi+4095u)&~4095u,&all);CHECK(expect==1?ok:!ok);}
 count=gateway_clusters(t,l,n,c,8);CHECK(count==expect);
 for(i=0;i<count&&i<8;i++){uint32_t cand[8];unsigned k=gateway_candidates(&c[i],0,maps,nm,cand,8);
  CHECK(k>0);for(j=0;j<k;j++)CHECK(gateway_reaches(cand[j],&c[i]));
  printf("image_test: %s cluster %u: %08x..%08x (%u hooks), first free page %08x\n",what,i,c[i].lo,c[i].hi,c[i].count,k?cand[0]:0);}
}
static unsigned read_maps(const char *path,struct ub_vma *out,unsigned cap){
 FILE *f=fopen(path,"r");char line[512];unsigned n=0;
 if(!f)return 0;
 while(n<cap&&fgets(line,sizeof line,f)){unsigned long lo,hi;if(sscanf(line,"%lx-%lx",&lo,&hi)==2){out[n].lo=(uint32_t)lo;out[n].hi=(uint32_t)hi;out[n].prot=0;n++;}}
 fclose(f);return n;
}
/* vma_subtract: whole, head, tail, split and none */
static void subtract_cases(void){
 struct ub_vma v[8]={{0x1000,0x5000,3},{0x8000,0x9000,5}};unsigned n=2;
 CHECK(!vma_subtract(v,&n,8,0x2000,0x3000)&&n==3&&v[0].hi==0x2000&&v[1].lo==0x3000&&v[1].hi==0x5000&&v[2].lo==0x8000);
 CHECK(!vma_subtract(v,&n,8,0x0,0x2000)&&n==2&&v[0].lo==0x3000);
 CHECK(!vma_subtract(v,&n,8,0x4000,0x8800)&&n==2&&v[0].hi==0x4000&&v[1].lo==0x8800);
 CHECK(!vma_subtract(v,&n,8,0x8800,0x9000)&&n==1);
 CHECK(!vma_subtract(v,&n,8,0xa000,0xb000)&&n==1);
 n=1;CHECK(vma_subtract(v,&n,1,0x3400,0x3800)<0&&n==1);
}
int main(int argc,char **argv){
 const struct ub_payload *all[]={&ub_payload_native_events_launch,&ub_payload_native_events_mgr_launch,&ub_payload_ui_menu,&ub_payload_ui_settings,
  &ub_payload_external_subtitles_precision_source,&ub_payload_external_subtitles_engine,&ub_payload_external_subtitles_native_text,&ub_payload_power_policy,&ub_payload_remote_keys};
 subtract_cases();
 for(unsigned i=0;i<sizeof all/sizeof *all;i++)equivalence(all[i]);
 {struct elf e;uint32_t span;const char *missing=0;
  CHECK(!view(&e,ub_payload_external_subtitles_precision_source.elf,ub_payload_external_subtitles_precision_source.elf_size));span=image_span(&e);
  memset(a,0,span);image_copy(&e,a);drop="pthread_create";
  CHECK(image_relocate(&e,a,span,0x1000,dropping_resolve,0,&missing)==-2&&missing&&!strcmp(missing,"pthread_create"));drop=0;}
 /* the real device maps (argv: apl_mgr and apl_dispsrv maps), or a synthetic layout */
 static struct ub_vma mgr[1024],ds[1024];unsigned nmgr=argc>2?read_maps(argv[1],mgr,1024):0,nds=argc>2?read_maps(argv[2],ds,1024):0;
 if(!nmgr){struct ub_vma m[]={{0x10000,0x6b000,5},{0x7a000,0x7e000,3},{0x28000000,0x28018000,5},{0x282a0000,0x282b8000,5},{0x29090000,0x290a0000,5}};memcpy(mgr,m,sizeof m);nmgr=5;}
 if(!nds){struct ub_vma m[]={{0x10000,0x22e000,5},{0x23d000,0x250000,3},{0x29450000,0x29460000,5}};memcpy(ds,m,sizeof m);nds=3;}
 {struct hook h[]={{0x140b8,4},{0x2e4f0,4},{0x1d9b8,8},{0x282a2a9c,4},{0x29093a14,4}};clusters("apl_mgr",h,5,mgr,nmgr,2);}
 {struct hook h[]={{0x187d48,4},{0x188e4c,4},{0x194c90,4},{0x17c58,4},{0x29450894,4}};clusters("apl_dispsrv",h,5,ds,nds,2);}
 {struct hook h[]={{0x62b48,4},{0x626ac,4},{0x66e9c,4}};struct ub_vma m[]={{0x10000,0x890000,5},{0x890000,0x8a5000,7},{0xb54000,0xb67000,7}};clusters("apl_bdv",h,3,m,3,1);}
 /* hooks of relocated libraries; every short hook lies in a cluster */
 {uint32_t va[3]={0x40100000u,0x40200000u,0x40180000u},len[3]={4,4,4},order[3],t[3];struct ub_cluster c[4];unsigned k;
  /* an unsorted caller can no longer shrink a cluster below a member */
  k=gateway_clusters(va,len,3,c,4);
  for(unsigned i=0;i<3;i++){int in=0;for(unsigned j=0;j<k&&j<4;j++)in|=va[i]>=c[j].lo&&va[i]<=c[j].hi;CHECK(in);}
  sites_by_address(va,order,3);for(unsigned i=0;i<3;i++)t[i]=va[order[i]];
  CHECK(t[0]==0x40100000u&&t[1]==0x40180000u&&t[2]==0x40200000u);CHECK(gateway_clusters(t,len,3,c,4)==1&&c[0].lo==0x40100000u&&c[0].hi==0x40200000u);}
 {uint32_t va[3]={0x40201000u,0x40102000u,0x40203000u},len[3]={4,4,4},order[3],t[3];struct ub_cluster c[4];
  sites_by_address(va,order,3);for(unsigned i=0;i<3;i++)t[i]=va[order[i]];CHECK(gateway_clusters(t,len,3,c,4)==1);}
 /* one reachable gap, the hint at its start, several units: distinct
  * free candidates, and a claimed page is never offered again */
 {struct ub_vma m[8]={{0x10000,0x8a5000,5},{0x28000000,0x29000000,5}};unsigned nm=2;uint32_t cand[12],first;
  struct ub_cluster c={0x626ac,0x66e9c,0,3,0};unsigned k=gateway_candidates(&c,0x8a5000,m,nm,cand,12);
  CHECK(k>=3);for(unsigned i=0;i<k;i++)for(unsigned j=i+1;j<k;j++)CHECK(cand[i]!=cand[j]);
  first=cand[0];CHECK(!gateway_claim(m,&nm,8,first));
  k=gateway_candidates(&c,0x8a5000,m,nm,cand,12);CHECK(k>=2);for(unsigned i=0;i<k;i++)CHECK(cand[i]!=first&&gateway_reaches(cand[i],&c));
  for(unsigned r=0;r<3;r++){k=gateway_candidates(&c,0x8a5000,m,nm,cand,12);CHECK(k>0&&!gateway_claim(m,&nm,8,cand[0]));}
  CHECK(nm==6);for(unsigned i=1;i<nm;i++)CHECK(m[i-1].hi<=m[i].lo);}
 printf("image_test %s\n",failures?"FAILED":"passed");
 return failures?1:0;
}
