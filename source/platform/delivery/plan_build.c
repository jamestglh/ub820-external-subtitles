/* Launch plan serializer (plan_build.h). The output always passes
 * ub_plan_validate(); host tests check that, and mutate it. */
#include "plan_build.h"
#include <string.h>

static int name_ok(const char *s){
 size_t n=s?strlen(s):0;
 if(!n||n>UB_PLAN_MAX_NAME)return 0;
 for(size_t i=0;i<n;i++)if((unsigned char)s[i]<0x21||(unsigned char)s[i]>0x7e||s[i]=='/')return 0;
 return 1;
}
static int hexval(int c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;}
int ub_plan_begin(struct ub_plan_builder *b,const char *sha,struct ub_plan_identity exe,uint32_t flags,uint32_t shield,uint32_t generation){
 memset(b,0,sizeof *b);
 if(!sha||strlen(sha)!=64||(flags&~UB_PLAN_FLAGS)||shield>UB_PLAN_SHIELD_UFS||!exe.size){b->error=1;return -1;}
 for(int i=0;i<32;i++){int h=hexval(sha[2*i]),l=hexval(sha[2*i+1]);if(h<0||l<0){b->error=1;return -1;}b->exe_sha256[i]=(unsigned char)(h<<4|l);}
 b->flags=flags;b->shield=shield;b->generation=generation;
 memcpy(b->module[0].name,"exe",4);b->module[0].id=exe;b->module[0].flags=UB_PLAN_MODULE_BIAS_ZERO;b->modules=1;
 return 0;
}
int ub_plan_add_module(struct ub_plan_builder *b,const char *name,struct ub_plan_identity id,uint32_t flags,uint32_t role){
 if(b->error||b->modules>=UB_PLAN_MAX_MODULES||!name_ok(name)||(flags&~UB_PLAN_MODULE_FLAGS)||role>UB_PLAN_ROLE_MAX||!id.size){b->error=1;return -1;}
 unsigned i=b->modules++;
 strcpy(b->module[i].name,name);b->module[i].id=id;b->module[i].flags=flags;b->module[i].role=role;
 return (int)i;
}
static int unit_new(struct ub_plan_builder *b,uint32_t kind,const char *name){
 if(b->error||b->units>=UB_PLAN_MAX_UNITS||!name_ok(name)){b->error=1;return -1;}
 for(unsigned i=0;i<b->units;i++)if(!strcmp(b->unit[i].name,name)){b->error=1;return -1;}
 unsigned i=b->units++;memset(&b->unit[i],0,sizeof b->unit[i]);
 b->unit[i].kind=kind;strcpy(b->unit[i].name,name);return (int)i;
}
/* The variant's library (its file name) and nothing else at module; the
 * program's hooks and sites only in module 0. */
static int module_is(const struct ub_plan_builder *b,int module,const char *path){
 const char *base;
 if(module<0||(unsigned)module>=b->modules||(module==0)!=(path==0))return 0;
 if(!path)return 1;
 base=strrchr(path,'/');return !strcmp(b->module[module].name,base?base+1:path);
}
int ub_plan_add_payload(struct ub_plan_builder *b,const struct ub_payload *p,const struct ub_payload_variant *v,const struct ub_binding *params,unsigned param_count){
 return ub_plan_add_payload_in(b,p,v,params,param_count,0);
}
int ub_plan_add_payload_in(struct ub_plan_builder *b,const struct ub_payload *p,const struct ub_payload_variant *v,const struct ub_binding *params,unsigned param_count,int module){
 if(!v||!module_is(b,module,v->module)){b->error=1;return -1;}
 if(!p||!p->elf||!p->elf_size||!v->hook_count||v->hook_count>UB_PLAN_MAX_SITES||v->binding_count+param_count>UB_PLAN_MAX_BINDINGS){b->error=1;return -1;}
 for(unsigned i=0;i<v->hook_count;i++){
  const struct ub_hook_spec *h=v->hooks+i;
  if(!name_ok(h->replacement)||!name_ok(h->original_pointer)||h->length<4||h->length>UB_PLAN_MAX_SITE_BYTES||
     h->trampoline_length<UB_PLAN_MIN_TRAMPOLINE||h->trampoline_length>UB_PLAN_MAX_TRAMPOLINE){b->error=1;return -1;}
 }
 for(unsigned i=0;i<v->binding_count;i++)if(!name_ok(v->bindings[i].symbol)){b->error=1;return -1;}
 for(unsigned i=0;i<param_count;i++)if(!name_ok(params[i].symbol)){b->error=1;return -1;}
 int u=unit_new(b,UB_UNIT_PAYLOAD,p->name);if(u<0)return -1;
 b->unit[u].payload=p;b->unit[u].variant=v;b->unit[u].params=params;b->unit[u].param_count=param_count;b->unit[u].module=(unsigned)module;
 return u;
}
int ub_plan_add_patch_in(struct ub_plan_builder *b,const char *name,const struct ub_patch_variant *v,const unsigned char *choice,int module){
 if(!v||!v->site_count||v->site_count>UB_PLAN_MAX_SITES||!choice||!module_is(b,module,v->module)){b->error=1;return -1;}
 for(unsigned i=0;i<v->site_count;i++)if(choice[i]>=v->sites[i].choice_count||v->sites[i].length>UB_PLAN_MAX_SITE_BYTES){b->error=1;return -1;}
 int u=unit_new(b,UB_UNIT_PATCH,name);if(u<0)return -1;
 b->unit[u].patches=v;memcpy(b->unit[u].choice,choice,v->site_count);b->unit[u].module=(unsigned)module;
 return u;
}
int ub_plan_add_patch(struct ub_plan_builder *b,const char *name,const struct ub_patch_variant *v,const unsigned char *choice){
 return ub_plan_add_patch_in(b,name,v,choice,0);
}
int ub_plan_add_guard_digest(struct ub_plan_builder *b,int unit,const char *path,struct ub_plan_identity id,const char *sha){
 unsigned char raw[32];
 if(!sha||strlen(sha)!=64){b->error=1;return -1;}
 for(int i=0;i<32;i++){int h=hexval(sha[2*i]),l=hexval(sha[2*i+1]);if(h<0||l<0){b->error=1;return -1;}raw[i]=(unsigned char)(h<<4|l);}
 if(ub_plan_add_guard(b,unit,path,id))return -1;
 memcpy(b->unit[unit].guard[b->unit[unit].guards-1].digest,raw,32);b->unit[unit].guard[b->unit[unit].guards-1].has_digest=1;
 return 0;
}
int ub_plan_add_guard(struct ub_plan_builder *b,int unit,const char *path,struct ub_plan_identity id){
 size_t n=path?strlen(path):0;
 if(b->error||unit<0||(unsigned)unit>=b->units||n<2||n>UB_PLAN_MAX_PATH||path[0]!='/'||strstr(path,"/..")||b->unit[unit].guards>=UB_PLAN_MAX_GUARDS){b->error=1;return -1;}
 for(size_t i=0;i<n;i++)if((unsigned char)path[i]<0x20||(unsigned char)path[i]>0x7e){b->error=1;return -1;}
 unsigned g=b->unit[unit].guards++;strcpy(b->unit[unit].guard[g].path,path);b->unit[unit].guard[g].id=id;b->unit[unit].guard[g].has_digest=0;
 return 0;
}

/* Output cursor: every table 8-aligned, bytes anywhere. */
struct out { unsigned char *p; size_t cap,used; int bad; };
static uint32_t put(struct out *o,const void *data,size_t n,size_t align){
 while(o->used%align){if(o->used>=o->cap){o->bad=1;return 0;}o->p[o->used++]=0;}
 if(n>o->cap-o->used||o->used>UB_PLAN_MAX_FILE){o->bad=1;return 0;}
 uint32_t at=(uint32_t)o->used;if(data)memcpy(o->p+at,data,n);else memset(o->p+at,0,n);o->used+=n;return at;
}
static uint32_t put_name(struct out *o,const char *s,uint32_t *length){*length=(uint32_t)strlen(s);return put(o,s,*length,1);}
size_t ub_plan_finish(struct ub_plan_builder *b,unsigned char *out,size_t capacity){
 struct out o={out,capacity,0,0};struct ub_plan_header h;
 struct ub_plan_module mods[UB_PLAN_MAX_MODULES];struct ub_plan_unit units[UB_PLAN_MAX_UNITS];
 if(b->error||!out)return 0;
 memset(&h,0,sizeof h);memset(mods,0,sizeof mods);memset(units,0,sizeof units);
 put(&o,0,sizeof h,8);
 h.module_offset=put(&o,0,b->modules*sizeof *mods,8);h.module_count=b->modules;
 h.unit_offset=b->units?put(&o,0,b->units*sizeof *units,8):0;h.unit_count=b->units;
 for(unsigned i=0;i<b->modules;i++){
  mods[i].id=b->module[i].id;mods[i].flags=b->module[i].flags;mods[i].role=b->module[i].role;
  mods[i].name_offset=put_name(&o,b->module[i].name,&mods[i].name_length);
 }
 for(unsigned i=0;i<b->units;i++){
  struct ub_plan_unit *u=&units[i];
  u->kind=b->unit[i].kind;u->name_offset=put_name(&o,b->unit[i].name,&u->name_length);
  if(b->unit[i].guards){
   struct ub_plan_guard g[UB_PLAN_MAX_GUARDS];memset(g,0,sizeof g);
   for(unsigned k=0;k<b->unit[i].guards;k++){g[k].id=b->unit[i].guard[k].id;g[k].path_offset=put_name(&o,b->unit[i].guard[k].path,&g[k].path_length);}
   u->guard_offset=put(&o,g,b->unit[i].guards*sizeof *g,8);u->guard_count=b->unit[i].guards;
   {unsigned with=0;for(unsigned k=0;k<b->unit[i].guards;k++)with+=b->unit[i].guard[k].has_digest!=0;
    if(with&&with!=b->unit[i].guards)return 0;             /* all or none */
    if(with){unsigned char d[32*UB_PLAN_MAX_GUARDS];for(unsigned k=0;k<with;k++)memcpy(d+32*k,b->unit[i].guard[k].digest,32);
     u->digest_offset=put(&o,d,32*with,8);u->flags|=UB_UNIT_GUARD_DIGESTS;}}
  }
  if(u->kind==UB_UNIT_PAYLOAD){
   const struct ub_payload_variant *v=b->unit[i].variant;
   struct ub_plan_hook hooks[UB_PLAN_MAX_SITES];struct ub_plan_binding bind[UB_PLAN_MAX_BINDINGS];
   memset(hooks,0,sizeof hooks);memset(bind,0,sizeof bind);
   for(unsigned k=0;k<v->hook_count;k++){
    const struct ub_hook_spec *s=v->hooks+k;struct ub_plan_hook *t=&hooks[k];
    t->module=b->unit[i].module;t->target=s->target;t->length=s->length;t->trampoline_length=s->trampoline_length;
    t->replacement_offset=put_name(&o,s->replacement,&t->replacement_length);
    t->original_offset=put_name(&o,s->original_pointer,&t->original_length);
    t->expected_offset=put(&o,s->expected,s->length,1);t->trampoline_offset=put(&o,s->trampoline,s->trampoline_length,1);
   }
   unsigned nb=0;
   for(unsigned k=0;k<v->binding_count;k++,nb++){bind[nb].name_offset=put_name(&o,v->bindings[k].symbol,&bind[nb].name_length);bind[nb].value=v->bindings[k].value;}
   for(unsigned k=0;k<b->unit[i].param_count;k++,nb++){bind[nb].name_offset=put_name(&o,b->unit[i].params[k].symbol,&bind[nb].name_length);bind[nb].value=b->unit[i].params[k].value;}
   u->site_offset=put(&o,hooks,v->hook_count*sizeof *hooks,8);u->site_count=v->hook_count;
   if(nb){u->binding_offset=put(&o,bind,nb*sizeof *bind,8);u->binding_count=nb;}
   u->gateway_hint=v->gateway_hint;
   u->elf_offset=put(&o,b->unit[i].payload->elf,b->unit[i].payload->elf_size,8);u->elf_size=(uint32_t)b->unit[i].payload->elf_size;
  }else{
   const struct ub_patch_variant *v=b->unit[i].patches;struct ub_plan_patch p[UB_PLAN_MAX_SITES];
   memset(p,0,sizeof p);
   for(unsigned k=0;k<v->site_count;k++){
    const struct ub_patch_site *s=v->sites+k;
    p[k].module=b->unit[i].module;p[k].address=s->address;p[k].length=s->length;
    p[k].expected_offset=put(&o,s->expected,s->length,1);
    p[k].replacement_offset=put(&o,s->choices[b->unit[i].choice[k]],s->length,1);
    /* the other choices are accepted as current bytes (a same-boot restart) */
    p[k].alternate_offset=0;
   }
   u->site_offset=put(&o,p,v->site_count*sizeof *p,8);u->site_count=v->site_count;
  }
 }
 put(&o,0,0,8);
 if(o.bad)return 0;
 h.magic=UB_PLAN_MAGIC;h.version=UB_PLAN_VERSION;h.header_size=sizeof h;h.file_size=(uint32_t)o.used;
 h.generation=b->generation;h.loader_abi=UB_PLAN_LOADER_ABI;h.flags=b->flags;h.shield=b->shield;memcpy(h.exe_sha256,b->exe_sha256,32);
 memcpy(out,&h,sizeof h);memcpy(out+h.module_offset,mods,b->modules*sizeof *mods);
 if(b->units)memcpy(out+h.unit_offset,units,b->units*sizeof *units);
 { struct ub_plan_view v; if(ub_plan_validate(&v,out,o.used))return 0; }
 return o.used;
}
