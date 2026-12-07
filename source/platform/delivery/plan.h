/* The launch plan: what the pre-main loader (platform/delivery/loader/premain.c)
 * applies in one Class A child before its main(). The helper builds one plan
 * per program (platform/delivery/plan_build.c) from the payload and patch manifests and
 * the configuration; the loader never knows a module.
 *
 * File: /tmp/.ub820_premain/<exe basename>.plan, written atomically by the
 * helper. Little endian, offsets only (no pointers), every table 8-byte
 * aligned at its file offset. ub_plan_validate() checks every offset, length,
 * alignment, count and flag before any structure is read through a cast; a
 * misaligned buffer is refused. Used by the loader (ARM, before main), the
 * helper and the host tests, so it has no dependency beyond <string.h>.
 *
 * Addresses: a site is (module index, link-time VA). The address in the
 * process is the module's load bias + VA: 0 for the ET_EXEC executable and for
 * a prelinked library loaded at its prelink base (UB_PLAN_MODULE_BIAS_ZERO
 * requires that). Module 0 is the executable. Identity of a module is
 * (st_dev, st_ino, st_size) of its file: the programs and libraries live on
 * the read-only romfs (/usr) and cramfs (/usr2), so within one boot the tuple
 * names the content; the helper hashed each file once (exe_sha256). */
#ifndef UB_PLAN_H
#define UB_PLAN_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define UB_PLAN_MAGIC 0x4c504255u /* "UBPL" */
#define UB_PLAN_VERSION 2u
/* Semantic version of plan + loader. A plan is applied only by a loader of
 * the same ABI; the loader file of a helper build stays mapped in the
 * children that build started. */
#define UB_PLAN_LOADER_ABI 0x20261129u   /* + unit guard digests */
#define UB_PLAN_MAX_FILE (4u*1024u*1024u)
#define UB_PLAN_MAX_UNITS 16u
#define UB_PLAN_MAX_MODULES 16u
#define UB_PLAN_MAX_SITES 64u          /* hooks or patches per unit */
#define UB_PLAN_MAX_BINDINGS 64u
#define UB_PLAN_MAX_GUARDS 4u
#define UB_PLAN_MAX_SITE_BYTES 32u
#define UB_PLAN_MAX_TRAMPOLINE 64u
#define UB_PLAN_MIN_TRAMPOLINE 12u      /* displaced prefix (>=4) + ldr pc (4) + literal (4) */
#define UB_PLAN_MAX_NAME 63u
#define UB_PLAN_MAX_PATH 255u

enum { UB_UNIT_PAYLOAD=1, UB_UNIT_PATCH=2 };
/* Unit flags. GUARD_DIGESTS: digest_offset holds guard_count SHA-256 values
 * (32 bytes each) of the guard files' whole contents: on removable media
 * (UDF/ISO discs) (dev, ino, size) is no content identity. */
enum { UB_UNIT_GUARD_DIGESTS=1u, UB_UNIT_FLAGS=1u };
#define UB_PLAN_MAX_GUARD_FILE (1024u*1024u)
/* Header flags. */
enum {
 UB_PLAN_WRITE_MEM=1u,       /* write code through /proc/self/mem (never changes protections); else mprotect */
 /* 2u was LEGACY_RECEIPT (the EVW2 stop receipt), gone with it */
 UB_PLAN_FLAGS=1u
};
/* EV wait shield of the loader (platform/delivery/loader/wait.h scopes). */
enum { UB_PLAN_SHIELD_NONE=0, UB_PLAN_SHIELD_DB=1, UB_PLAN_SHIELD_SETTINGS=2, UB_PLAN_SHIELD_UFS=3 };
/* Module flags and roles. */
enum { UB_PLAN_MODULE_BIAS_ZERO=1u, UB_PLAN_MODULE_FLAGS=1u };
enum { UB_PLAN_ROLE_NONE=0, UB_PLAN_ROLE_LIBEV=1, UB_PLAN_ROLE_LIBUFS=2, UB_PLAN_ROLE_MAX=2 };

struct ub_plan_identity { uint64_t dev, ino, size; };
struct ub_plan_header {
 uint32_t magic, version, header_size, file_size;
 uint32_t generation, loader_abi;
 uint32_t module_offset, module_count;   /* module 0 = the executable */
 uint32_t unit_offset, unit_count;
 uint32_t flags, shield;
 unsigned char exe_sha256[32];           /* informational; identity is module 0 */
};
struct ub_plan_module {
 struct ub_plan_identity id;
 uint32_t name_offset, name_length;      /* file basename, diagnostics only (matching is by identity) */
 uint32_t flags, role;
};
struct ub_plan_unit {
 uint32_t kind, name_offset, name_length, flags;
 uint32_t elf_offset, elf_size;          /* payload: the PIC DSO image (8-byte aligned) */
 uint32_t site_offset, site_count;       /* hooks (payload) or patches (patch) */
 uint32_t binding_offset, binding_count; /* bindings and params (payload) */
 uint32_t gateway_hint, guard_count;
 uint32_t guard_offset, digest_offset;   /* digest_offset 0 without UB_UNIT_GUARD_DIGESTS */
};
struct ub_plan_hook {
 uint32_t module, target, length, trampoline_length;
 uint32_t replacement_offset, replacement_length; /* symbol names in the payload */
 uint32_t original_offset, original_length;
 uint32_t expected_offset, trampoline_offset;      /* byte strings: length / trampoline_length */
};
struct ub_plan_patch {
 uint32_t module, address, length, flags;
 uint32_t expected_offset, alternate_offset;       /* alternate 0 = none */
 uint32_t replacement_offset, reserved;
};
struct ub_plan_binding { uint32_t name_offset, name_length, value, flags; };
/* Precondition of a unit: the file at path has this identity (for example the
 * disc files a region decision was made from). Mismatch: the unit is skipped. */
struct ub_plan_guard { struct ub_plan_identity id; uint32_t path_offset, path_length; };

_Static_assert(sizeof(struct ub_plan_header)==80,"plan header");
_Static_assert(sizeof(struct ub_plan_module)==40,"plan module");
_Static_assert(sizeof(struct ub_plan_unit)==56,"plan unit");
_Static_assert(sizeof(struct ub_plan_hook)==40,"plan hook");
_Static_assert(sizeof(struct ub_plan_patch)==32,"plan patch");
_Static_assert(sizeof(struct ub_plan_binding)==16,"plan binding");
_Static_assert(sizeof(struct ub_plan_guard)==32,"plan guard");

struct ub_plan_view { const unsigned char *raw; size_t size; const struct ub_plan_header *h; };

static inline int ub_plan_range(size_t size,uint32_t offset,uint64_t length){
 return (uint64_t)offset<=size&&length<=(uint64_t)size-offset;
}
static inline int ub_plan_table(size_t size,uint32_t offset,uint32_t count,uint32_t max,size_t entry){
 if(!count)return offset==0;
 return count<=max&&!(offset&7u)&&offset>=sizeof(struct ub_plan_header)&&ub_plan_range(size,offset,(uint64_t)count*entry);
}
/* A name: inside the file, 1..63 bytes, printable ASCII, no '/'. */
static inline int ub_plan_name(const struct ub_plan_view *v,uint32_t offset,uint32_t length){
 if(!length||length>UB_PLAN_MAX_NAME||!ub_plan_range(v->size,offset,length))return 0;
 for(uint32_t i=0;i<length;i++){unsigned char c=v->raw[offset+i];if(c<0x21||c>0x7e||c=='/')return 0;}
 return 1;
}
/* An absolute path without "..", 2..255 printable bytes. */
static inline int ub_plan_path(const struct ub_plan_view *v,uint32_t offset,uint32_t length){
 if(length<2||length>UB_PLAN_MAX_PATH||!ub_plan_range(v->size,offset,length)||v->raw[offset]!='/')return 0;
 for(uint32_t i=0;i<length;i++){unsigned char c=v->raw[offset+i];if(c<0x20||c>0x7e)return 0;
  if(c=='.'&&i&&v->raw[offset+i-1]=='/'&&i+1<length&&v->raw[offset+i+1]=='.')return 0;}
 return 1;
}
/* Typed access only after ub_plan_validate() succeeded. */
static inline const struct ub_plan_module *ub_plan_module_at(const struct ub_plan_view *v,uint32_t i){
 return (const struct ub_plan_module *)(const void *)(v->raw+v->h->module_offset)+i;
}
static inline const struct ub_plan_unit *ub_plan_unit_at(const struct ub_plan_view *v,uint32_t i){
 return (const struct ub_plan_unit *)(const void *)(v->raw+v->h->unit_offset)+i;
}
static inline const struct ub_plan_hook *ub_plan_hooks(const struct ub_plan_view *v,const struct ub_plan_unit *u){
 return (const struct ub_plan_hook *)(const void *)(v->raw+u->site_offset);
}
static inline const struct ub_plan_patch *ub_plan_patches(const struct ub_plan_view *v,const struct ub_plan_unit *u){
 return (const struct ub_plan_patch *)(const void *)(v->raw+u->site_offset);
}
static inline const struct ub_plan_binding *ub_plan_bindings(const struct ub_plan_view *v,const struct ub_plan_unit *u){
 return (const struct ub_plan_binding *)(const void *)(v->raw+u->binding_offset);
}
static inline const struct ub_plan_guard *ub_plan_guards(const struct ub_plan_view *v,const struct ub_plan_unit *u){
 return (const struct ub_plan_guard *)(const void *)(v->raw+u->guard_offset);
}
static inline const unsigned char *ub_plan_guard_digest(const struct ub_plan_view *v,const struct ub_plan_unit *u,uint32_t k){
 return v->raw+u->digest_offset+32u*k;
}
static inline int ub_plan_site_span(uint32_t address,uint32_t length){return length&&(uint64_t)address+length<=0xffffffffu;}

/* 0 valid. Negative: the rule that failed (written to the receipt). raw must
 * be 8-byte aligned (an mmap'ed file is). Nothing is read through a structure
 * pointer before its range and alignment were checked. */
static inline int ub_plan_validate(struct ub_plan_view *v,const void *raw,size_t size){
 const struct ub_plan_header *h;
 memset(v,0,sizeof *v);
 if(!raw||((uintptr_t)raw&7u))return -1;
 if(size<sizeof *h||size>UB_PLAN_MAX_FILE||(size&7u))return -2;
 h=(const struct ub_plan_header *)raw;v->raw=(const unsigned char *)raw;v->size=size;v->h=h;
 if(h->magic!=UB_PLAN_MAGIC||h->version!=UB_PLAN_VERSION||h->header_size!=sizeof *h||h->file_size!=size)return -3;
 if((h->flags&~UB_PLAN_FLAGS)||h->shield>UB_PLAN_SHIELD_UFS)return -4;
 if(!h->module_count||!ub_plan_table(size,h->module_offset,h->module_count,UB_PLAN_MAX_MODULES,sizeof(struct ub_plan_module)))return -5;
 if(!ub_plan_table(size,h->unit_offset,h->unit_count,UB_PLAN_MAX_UNITS,sizeof(struct ub_plan_unit)))return -6;
 for(uint32_t i=0;i<h->module_count;i++){
  const struct ub_plan_module *m=ub_plan_module_at(v,i);
  if((m->flags&~UB_PLAN_MODULE_FLAGS)||m->role>UB_PLAN_ROLE_MAX||!ub_plan_name(v,m->name_offset,m->name_length))return -7;
  if(!m->id.size)return -7;
 }
 for(uint32_t i=0;i<h->unit_count;i++){
  const struct ub_plan_unit *u=ub_plan_unit_at(v,i);
  if((u->flags&~UB_UNIT_FLAGS)||!ub_plan_name(v,u->name_offset,u->name_length))return -8;
  if(u->flags&UB_UNIT_GUARD_DIGESTS){if(!u->guard_count||u->digest_offset<sizeof *h||!ub_plan_range(size,u->digest_offset,(uint64_t)u->guard_count*32u))return -8;}
  else if(u->digest_offset)return -8;
  if(!ub_plan_table(size,u->guard_offset,u->guard_count,UB_PLAN_MAX_GUARDS,sizeof(struct ub_plan_guard)))return -9;
  for(uint32_t k=0;k<u->guard_count;k++){const struct ub_plan_guard *g=ub_plan_guards(v,u)+k;if(!ub_plan_path(v,g->path_offset,g->path_length))return -9;}
  if(u->kind==UB_UNIT_PAYLOAD){
   if(!u->elf_size||(u->elf_offset&7u)||u->elf_offset<sizeof *h||!ub_plan_range(size,u->elf_offset,u->elf_size))return -10;
   if(!u->site_count||!ub_plan_table(size,u->site_offset,u->site_count,UB_PLAN_MAX_SITES,sizeof(struct ub_plan_hook)))return -11;
   if(!ub_plan_table(size,u->binding_offset,u->binding_count,UB_PLAN_MAX_BINDINGS,sizeof(struct ub_plan_binding)))return -12;
   if(u->gateway_hint&4095u)return -13;
   for(uint32_t k=0;k<u->site_count;k++){
    const struct ub_plan_hook *s=ub_plan_hooks(v,u)+k;
    if(s->module>=h->module_count||s->length<4||s->length>UB_PLAN_MAX_SITE_BYTES||(s->length&1u)||(s->target&3u)||
       !ub_plan_site_span(s->target,s->length)||
       s->trampoline_length<UB_PLAN_MIN_TRAMPOLINE||s->trampoline_length>UB_PLAN_MAX_TRAMPOLINE||(s->trampoline_length&1u)||
       !ub_plan_range(size,s->expected_offset,s->length)||!ub_plan_range(size,s->trampoline_offset,s->trampoline_length)||
       !ub_plan_name(v,s->replacement_offset,s->replacement_length)||!ub_plan_name(v,s->original_offset,s->original_length))return -14;
   }
   for(uint32_t k=0;k<u->binding_count;k++){
    const struct ub_plan_binding *b=ub_plan_bindings(v,u)+k;
    if(b->flags||!ub_plan_name(v,b->name_offset,b->name_length))return -15;
   }
  }else if(u->kind==UB_UNIT_PATCH){
   if(u->elf_size||u->elf_offset||u->binding_count||u->binding_offset||u->gateway_hint)return -16;
   if(!u->site_count||!ub_plan_table(size,u->site_offset,u->site_count,UB_PLAN_MAX_SITES,sizeof(struct ub_plan_patch)))return -17;
   for(uint32_t k=0;k<u->site_count;k++){
    const struct ub_plan_patch *p=ub_plan_patches(v,u)+k;
    if(p->module>=h->module_count||!p->length||p->length>UB_PLAN_MAX_SITE_BYTES||p->flags||p->reserved||
       !ub_plan_site_span(p->address,p->length)||
       !ub_plan_range(size,p->expected_offset,p->length)||!ub_plan_range(size,p->replacement_offset,p->length)||
       (p->alternate_offset&&!ub_plan_range(size,p->alternate_offset,p->length)))return -18;
   }
  }else return -19;
 }
 return 0;
}
#endif
