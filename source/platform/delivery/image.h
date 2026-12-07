/* The payload image builder shared by both transports: the remote ptrace
 * installer (platform/delivery/injector.c, boot daemons) and the local pre-main loader
 * (platform/delivery/loader/premain.c, children). Pure functions over bytes:
 * ELF view, symbols, relocation through a caller's resolver, Thumb branch
 * encodings and the placement of gateway pages within B.W reach. No I/O, no
 * allocation, no libc beyond memcpy/memcmp/memchr, so the host tests can
 * prove that both transports build the same image. Static functions: each
 * user includes this header once. */
#ifndef UB_IMAGE_H
#define UB_IMAGE_H
#include <elf.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct elf {unsigned char *raw;size_t n;Elf32_Ehdr *eh;Elf32_Shdr *sh;};
static __attribute__((unused)) int range(size_t n,size_t a,size_t z){return a<=n&&z<=n-a;}
static __attribute__((unused)) int view(struct elf *e,const void *raw,size_t n){
 unsigned i;e->raw=(unsigned char *)raw;e->n=n;e->eh=(Elf32_Ehdr *)raw;
 /* ELF structures require word alignment. Embedded byte arrays need it too:
  * ARM LDRD faults even where ordinary unaligned word loads are tolerated. */
 if((uintptr_t)raw%_Alignof(Elf32_Ehdr))return -1;
 if(n<sizeof(Elf32_Ehdr)||memcmp(raw,ELFMAG,4)||e->eh->e_ident[EI_CLASS]!=ELFCLASS32||e->eh->e_ident[EI_DATA]!=ELFDATA2LSB||e->eh->e_machine!=EM_ARM||e->eh->e_shentsize!=sizeof(Elf32_Shdr)||!range(n,e->eh->e_shoff,(size_t)e->eh->e_shnum*sizeof(Elf32_Shdr)))return -1;
 if(e->eh->e_shoff%_Alignof(Elf32_Shdr))return -1;
 if(e->eh->e_phnum&&(e->eh->e_phentsize!=sizeof(Elf32_Phdr)||
    e->eh->e_phoff%_Alignof(Elf32_Phdr)||!range(n,e->eh->e_phoff,(size_t)e->eh->e_phnum*sizeof(Elf32_Phdr))))return -1;
 e->sh=(Elf32_Shdr *)(e->raw+e->eh->e_shoff);
 for(i=0;i<e->eh->e_shnum;i++)if(e->sh[i].sh_type!=SHT_NOBITS&&!range(n,e->sh[i].sh_offset,e->sh[i].sh_size))return -1;
 for(i=0;i<e->eh->e_shnum;i++){
  Elf32_Shdr *s=&e->sh[i];size_t entry=0;
  switch(s->sh_type){
  case SHT_SYMTAB:case SHT_DYNSYM:
   entry=sizeof(Elf32_Sym);
   if(s->sh_link>=e->eh->e_shnum||e->sh[s->sh_link].sh_type!=SHT_STRTAB)return -1;
   break;
  case SHT_REL:entry=sizeof(Elf32_Rel);break;
  case SHT_RELA:entry=sizeof(Elf32_Rela);break;
  case SHT_DYNAMIC:entry=sizeof(Elf32_Dyn);break;
  case SHT_HASH:entry=sizeof(Elf32_Word);break;
  }
  if(entry&&(s->sh_offset%4||s->sh_size%entry||s->sh_entsize!=entry))return -1;
 }
 if(e->eh->e_shstrndx!=SHN_UNDEF){
  if(e->eh->e_shstrndx>=e->eh->e_shnum)return -1;
  Elf32_Shdr *strings=&e->sh[e->eh->e_shstrndx];
  if(strings->sh_type!=SHT_STRTAB)return -1;
  for(i=0;i<e->eh->e_shnum;i++)if(e->sh[i].sh_name>=strings->sh_size||
   !memchr(e->raw+strings->sh_offset+e->sh[i].sh_name,0,strings->sh_size-e->sh[i].sh_name))return -1;
 }
 return 0;
}
static __attribute__((unused)) const char *symname(struct elf *e,Elf32_Shdr *syms,Elf32_Sym *s){Elf32_Shdr *str;if(syms->sh_link>=e->eh->e_shnum)return 0;str=&e->sh[syms->sh_link];if(s->st_name>=str->sh_size)return 0;const char *p=(char *)e->raw+str->sh_offset+s->st_name;return memchr(p,0,str->sh_size-s->st_name)?p:0;}
static __attribute__((unused)) Elf32_Sym *findsym(struct elf *e,const char *name){unsigned i,j;for(i=0;i<e->eh->e_shnum;i++){Elf32_Shdr *s=&e->sh[i];if(s->sh_type!=SHT_DYNSYM||s->sh_entsize!=sizeof(Elf32_Sym))continue;Elf32_Sym *a=(Elf32_Sym *)(e->raw+s->sh_offset);for(j=0;j<s->sh_size/sizeof *a;j++){const char *n=symname(e,s,a+j);if(n&&!strcmp(n,name)&&a[j].st_shndx!=SHN_UNDEF)return a+j;}}return 0;}
/* As findsym, for a name given as bytes (plan names are not terminated). */
static __attribute__((unused)) Elf32_Sym *findsym_n(struct elf *e,const unsigned char *name,size_t length){unsigned i,j;for(i=0;i<e->eh->e_shnum;i++){Elf32_Shdr *s=&e->sh[i];if(s->sh_type!=SHT_DYNSYM||s->sh_entsize!=sizeof(Elf32_Sym))continue;Elf32_Sym *a=(Elf32_Sym *)(e->raw+s->sh_offset);for(j=0;j<s->sh_size/sizeof *a;j++){const char *n=symname(e,s,a+j);if(n&&a[j].st_shndx!=SHN_UNDEF&&strlen(n)==length&&!memcmp(n,name,length))return a+j;}}return 0;}

/* PT_LOAD layout of a payload: span (page rounded) or 0 when unusable. Every
 * segment lies in the first 16 MiB, and no read-only segment shares a page
 * with a writable one (W^X would otherwise strip PROT_WRITE from data). */
static __attribute__((unused)) uint32_t image_span(struct elf *e){
 Elf32_Phdr *ph;uint32_t span=0,i,j;
 if(e->eh->e_type!=ET_DYN||e->eh->e_phentsize!=sizeof(Elf32_Phdr)||!range(e->n,e->eh->e_phoff,(size_t)e->eh->e_phnum*sizeof(Elf32_Phdr)))return 0;
 ph=(Elf32_Phdr *)(e->raw+e->eh->e_phoff);
 for(i=0;i<e->eh->e_phnum;i++)if(ph[i].p_type==PT_LOAD){
  if(ph[i].p_vaddr>16*1024*1024||ph[i].p_memsz>16*1024*1024-ph[i].p_vaddr||ph[i].p_filesz>ph[i].p_memsz||!range(e->n,ph[i].p_offset,ph[i].p_filesz))return 0;
  if(ph[i].p_vaddr+ph[i].p_memsz>span)span=ph[i].p_vaddr+ph[i].p_memsz;
  for(j=0;j<i;j++)if(ph[j].p_type==PT_LOAD&&!(ph[i].p_flags&PF_W)!=!(ph[j].p_flags&PF_W)){
   uint32_t a0=ph[i].p_vaddr&~4095u,a1=(ph[i].p_vaddr+ph[i].p_memsz+4095u)&~4095u,b0=ph[j].p_vaddr&~4095u,b1=(ph[j].p_vaddr+ph[j].p_memsz+4095u)&~4095u;
   if(a0<b1&&b0<a1)return 0;
  }
 }
 span=(span+4095u)&~4095u;
 return span&&span<=16*1024*1024?span:0;
}
static __attribute__((unused)) void image_copy(struct elf *e,unsigned char *image){
 Elf32_Phdr *ph=(Elf32_Phdr *)(e->raw+e->eh->e_phoff);
 for(unsigned i=0;i<e->eh->e_phnum;i++)if(ph[i].p_type==PT_LOAD)memcpy(image+ph[i].p_vaddr,e->raw+ph[i].p_offset,ph[i].p_filesz);
}

/* Import resolver: the address of an undefined symbol, 0 when absent. */
typedef uint32_t (*image_resolver)(void *ctx,const char *name);
/* Relocations never invoke code and reject unsupported kinds and undefined
 * strong imports (-2: missing import, its name in *missing; -1: malformed). */
static __attribute__((unused)) int image_relocate(struct elf *e,unsigned char *image,uint32_t span,uint32_t base,image_resolver resolve,void *ctx,const char **missing){
 unsigned i,j;for(i=0;i<e->eh->e_shnum;i++){Elf32_Shdr *rs=&e->sh[i];if(rs->sh_type==SHT_RELA)return -1;if(rs->sh_type!=SHT_REL||!(rs->sh_flags&SHF_ALLOC))continue;if(rs->sh_entsize!=sizeof(Elf32_Rel)||rs->sh_link>=e->eh->e_shnum)return -1;Elf32_Shdr *sy=&e->sh[rs->sh_link];if(sy->sh_type!=SHT_DYNSYM||sy->sh_entsize!=sizeof(Elf32_Sym))return -1;Elf32_Rel *r=(Elf32_Rel *)(e->raw+rs->sh_offset);Elf32_Sym *symbols=(Elf32_Sym *)(e->raw+sy->sh_offset);for(j=0;j<rs->sh_size/sizeof *r;j++){unsigned type=ELF32_R_TYPE(r[j].r_info),ix=ELF32_R_SYM(r[j].r_info);uint32_t value=0,*where;if(!range(span,r[j].r_offset,4)||r[j].r_offset%4||ix>=sy->sh_size/sizeof *symbols)return -1;where=(uint32_t *)(image+r[j].r_offset);if(type==R_ARM_NONE)continue;if(type==R_ARM_RELATIVE){*where+=base;continue;}if(symbols[ix].st_shndx==SHN_UNDEF){const char *name=symname(e,sy,symbols+ix);if(!name)return -1;value=resolve(ctx,name);if(!value&&ELF32_ST_BIND(symbols[ix].st_info)!=STB_WEAK){if(missing)*missing=name;return -2;}}else value=base+symbols[ix].st_value;switch(type){case R_ARM_ABS32:*where+=value;break;case R_ARM_GLOB_DAT:case R_ARM_JUMP_SLOT:*where=value;break;default:return -1;}}}return 0;
}
/* The base contributions alone, for an image relocated with base 0 first
 * (the remote transport resolves before it knows the remote base). */
static __attribute__((unused)) void image_rebase(struct elf *e,unsigned char *image,uint32_t base){
 unsigned i,j;for(i=0;i<e->eh->e_shnum;i++){Elf32_Shdr *s=&e->sh[i];if(s->sh_type!=SHT_REL||!(s->sh_flags&SHF_ALLOC))continue;Elf32_Rel *r=(Elf32_Rel *)(e->raw+s->sh_offset);Elf32_Shdr *sy=&e->sh[s->sh_link];Elf32_Sym *a=(Elf32_Sym *)(e->raw+sy->sh_offset);for(j=0;j<s->sh_size/sizeof *r;j++){unsigned type=ELF32_R_TYPE(r[j].r_info),ix=ELF32_R_SYM(r[j].r_info);if(type==R_ARM_RELATIVE||((type==R_ARM_ABS32||type==R_ARM_GLOB_DAT||type==R_ARM_JUMP_SLOT)&&a[ix].st_shndx!=SHN_UNDEF))*(uint32_t *)(image+r[j].r_offset)+=base;}}
}
static __attribute__((unused)) uint32_t symbol_address(struct elf *e,uint32_t base,const char *name){Elf32_Sym *s=findsym(e,name);return s?base+s->st_value:0;}

static __attribute__((unused)) int branch_thumb(uint32_t from,uint32_t to,unsigned char out[4]){
 int64_t distance=(int64_t)(to&~1u)-((int64_t)from+4);int32_t d;uint32_t s,i1,i2;uint16_t h1,h2;
 if(!(to&1u)||(distance&1)||distance< -16777216||distance>16777214)return -1;
 d=(int32_t)distance;
 s=((uint32_t)d>>24)&1;i1=((uint32_t)d>>23)&1;i2=((uint32_t)d>>22)&1;
 h1=(uint16_t)(0xf000u|(s<<10)|(((uint32_t)d>>12)&1023));
 h2=(uint16_t)(0x9000u|((~(i1^s)&1)<<13)|((~(i2^s)&1)<<11)|(((uint32_t)d>>1)&2047));
 memcpy(out,&h1,2);memcpy(out+2,&h2,2);return 0;
}
/* A distant replacement needs a complete, predecoded eight-byte prefix.
 * Installation still verifies original bytes and rejects busy PCs. */
static __attribute__((unused)) int hook_transfer(uint32_t from,uint32_t gateway,uint32_t replacement,uint32_t length,unsigned char out[32]){
 if((from&3u)||length<4||length>32||(length&1u)||!replacement)return -1;
 for(unsigned i=0;i<length;i+=2){out[i]=0;out[i+1]=0xbf;}
 if(!branch_thumb(from,gateway,out))return 0;
 if(length<8)return -1;
 {static const unsigned char load_pc[4]={0xdf,0xf8,0,0xf0};memcpy(out,load_pc,4);}
 memcpy(out+4,&replacement,4);return 0;
}

/* Gateway pages. Every hook shorter than 8 bytes needs its gateway slot
 * within B.W reach (+-16 MiB). One page cannot serve hooks that lie far apart
 * (apl_mgr: 0x140b8 and libeep 0x282a2a9c), so hooks are grouped into reach
 * clusters and each cluster gets its own page, placed in a free gap of the
 * process map close to the cluster. Hooks of 8 bytes or more load PC directly
 * when no gateway reaches them. Pure: the caller supplies the map. */
#define UB_GATEWAY_REACH 0x00f00000u   /* 15 MiB: margin below the B.W limit */
struct ub_vma { uint32_t lo,hi; int prot; };
struct ub_cluster { uint32_t lo,hi; unsigned first,count; uint32_t page; };
/* Hooks must be sorted by RUNTIME address (bias + link-time VA). Returns the
 * cluster count (<= max). An unsorted entry never shrinks a cluster: it
 * starts a new one. */
static __attribute__((unused)) unsigned gateway_clusters(const uint32_t *targets,const uint32_t *lengths,unsigned n,struct ub_cluster *out,unsigned max){
 unsigned count=0;
 for(unsigned i=0;i<n;i++){
  if(lengths[i]>=8)continue; /* may load PC; it joins a cluster only if one reaches it */
  if(count&&targets[i]>=out[count-1].hi&&targets[i]-out[count-1].lo<UB_GATEWAY_REACH){out[count-1].hi=targets[i];out[count-1].count=i-out[count-1].first+1;continue;}
  if(count==max)return max+1;
  out[count].lo=out[count].hi=targets[i];out[count].first=i;out[count].count=1;out[count].page=0;count++;
 }
 return count;
}
/* Sort site indexes by runtime address (insertion sort, n <= 64). */
static __attribute__((unused)) void sites_by_address(const uint32_t *va,uint32_t *order,unsigned n){
 for(unsigned i=0;i<n;i++)order[i]=i;
 for(unsigned i=1;i<n;i++)for(unsigned j=i;j>0&&va[order[j]]<va[order[j-1]];j--){uint32_t x=order[j];order[j]=order[j-1];order[j-1]=x;}
}
/* 1 when page reaches every short hook of the cluster. */
static __attribute__((unused)) int gateway_reaches(uint32_t page,const struct ub_cluster *c){
 unsigned char b[4];
 return !branch_thumb(c->lo,(page+4096u-16u)|1u,b)&&!branch_thumb(c->hi,page|1u,b)&&
        !branch_thumb(c->lo,page|1u,b)&&!branch_thumb(c->hi,(page+4096u-16u)|1u,b);
}
/* Candidate page addresses for a cluster, distinct and free in the map: the
 * manifest hint first, then in every free gap the pages closest to the
 * cluster (up to 4 per gap, so several units or clusters can share one gap),
 * nearest gaps in map order. 64-bit bounds. */
static __attribute__((unused)) int gateway_free(uint32_t page,const struct ub_vma *v,unsigned nv){
 for(unsigned i=0;i<nv;i++)if((uint64_t)page<v[i].hi&&v[i].lo<(uint64_t)page+4096u)return 0;
 return page>=0x10000u;
}
static __attribute__((unused)) int gateway_add(uint32_t page,const struct ub_cluster *c,const struct ub_vma *v,unsigned nv,uint32_t *out,unsigned *n,unsigned max){
 if(*n>=max||(page&4095u)||!gateway_free(page,v,nv)||!gateway_reaches(page,c))return 0;
 for(unsigned k=0;k<*n;k++)if(out[k]==page)return 0;
 out[(*n)++]=page;return 1;
}
static __attribute__((unused)) unsigned gateway_candidates(const struct ub_cluster *c,uint32_t hint,const struct ub_vma *v,unsigned nv,uint32_t *out,unsigned max){
 unsigned n=0;
 if(hint)gateway_add(hint,c,v,nv,out,&n,max);
 for(unsigned i=0;i<nv&&n<max;i++){
  uint64_t g0=((uint64_t)v[i].hi+4095u)&~(uint64_t)4095u,g1=i+1<nv?v[i+1].lo:0xfffff000u;
  if(g0<0x10000u)g0=0x10000u;
  if(g0+4096u>g1)continue;
  for(unsigned k=0;k<4&&n<max;k++){
   uint64_t page=c->lo<g0?g0+4096u*k:g1-4096u*(k+1);   /* the end of the gap facing the cluster */
   if(page<g0||page+4096u>g1)break;
   gateway_add((uint32_t)page,c,v,nv,out,&n,max);
  }
 }
 return n;
}
/* A page now taken by a gateway enters the (sorted) map, so the next
 * cluster or unit is not offered it again. 0, or -1 when the map is full. */
/* [va, va+n) inside one PT_LOAD of the payload with flag (PF_X, PF_W), in
 * the file-backed or zero-filled part (a symbol the loader writes or calls). */
static __attribute__((unused)) int elf_segment(const struct elf *e,uint32_t va,uint32_t n,uint32_t flag){
 const Elf32_Phdr *ph=(const Elf32_Phdr *)(const void *)(e->raw+e->eh->e_phoff);
 for(unsigned i=0;i<e->eh->e_phnum;i++)
  if(ph[i].p_type==PT_LOAD&&(ph[i].p_flags&flag)&&va>=ph[i].p_vaddr&&(uint64_t)va+n<=(uint64_t)ph[i].p_vaddr+(flag==PF_X?ph[i].p_filesz:ph[i].p_memsz))return 1;
 return 0;
}
/* [lo, hi) is no longer mapped: it leaves the snapshot, splitting a VMA that
 * extends beyond it (a merged anonymous neighbour). -1 when a split does not
 * fit (the snapshot then keeps the interval: a page only looks occupied). */
static __attribute__((unused)) int vma_subtract(struct ub_vma *v,unsigned *nv,unsigned cap,uint32_t lo,uint32_t hi){
 for(unsigned i=0;i<*nv;i++){
  if(v[i].hi<=lo||v[i].lo>=hi)continue;
  if(v[i].lo<lo&&v[i].hi>hi){                       /* inside: split in two */
   if(*nv>=cap)return -1;
   memmove(v+i+2,v+i+1,(*nv-i-1)*sizeof *v);v[i+1]=v[i];v[i+1].lo=hi;v[i].hi=lo;(*nv)++;return 0;
  }
  if(v[i].lo<lo){v[i].hi=lo;continue;}
  if(v[i].hi>hi){v[i].lo=hi;continue;}
  memmove(v+i,v+i+1,(*nv-i-1)*sizeof *v);(*nv)--;i--;  /* wholly inside the interval */
 }
 return 0;
}
/* A gateway page that was unmapped again (its unit failed) is free again. */
static __attribute__((unused)) void gateway_unclaim(struct ub_vma *v,unsigned *nv,uint32_t page){
 for(unsigned i=0;i<*nv;i++)if(v[i].lo==page&&v[i].hi==page+4096u&&v[i].prot==5){memmove(v+i,v+i+1,(*nv-i-1)*sizeof *v);(*nv)--;return;}
}
static __attribute__((unused)) int gateway_claim(struct ub_vma *v,unsigned *nv,unsigned cap,uint32_t page){
 unsigned i=0;
 if(*nv>=cap)return -1;
 while(i<*nv&&v[i].lo<page)i++;
 memmove(v+i+1,v+i,(*nv-i)*sizeof *v);
 v[i].lo=page;v[i].hi=page+4096u;v[i].prot=5;(*nv)++;
 return 0;
}
#endif
