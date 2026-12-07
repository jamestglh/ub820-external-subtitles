/* The pre-main loader: one ordinary ELF constructor, LD_PRELOADed by our
 * launcher hooks (apl_medm, apl_mgr) into every Class A child it starts, that
 * applies the child's launch plan (platform/delivery/plan.h) before main(). It knows no
 * module: it installs payload units (our PIC DSOs: hooks, bindings, params)
 * and patch units (closed lists of code bytes), checks guards, enables the EV
 * wait shield (wait.h) and leaves a receipt. No ptrace, no other thread.
 *
 * Order: environment restored in place (never allocates, never exits) ->
 * exactly one thread -> plan + executable identity -> modules matched by
 * identity among what ld.so has mapped -> PREPARE every unit (nothing a
 * native instruction can see: images, relocation through the process's own
 * global scope, trampolines, gateways, W^X) -> COMMIT unit by unit, each write
 * verified; a failing unit is restored completely (bytes and page
 * protections, then checked against /proc/self/maps) and the others stay ->
 * shield -> receipts. Any refusal before COMMIT leaves the process exactly
 * stock. Only a restoration that cannot be verified ends the process before
 * native main (_exit 125): native code never runs half patched.
 *
 * Built by build.py as the native_events asset against the player's glibc
 * 2.20 (-z defs); no sscanf/strto* (C23 redirects), stat by syscall. Test
 * switches (UB_PREMAIN_TEST builds only): PREMAIN_TEST_EXIT=1 verify every
 * installed byte and _exit(0) before main; UB820_PREMAIN_FAULT=<kind>:<n>
 * fault injection; PREMAIN_QEMU=1 qemu-user shows its own host threads. */
#define _GNU_SOURCE
#include "platform/delivery/plan.h"
#include "platform/delivery/image.h"
#include "platform/delivery/premain.h"
#include "platform/os/linux44.h"
#include "platform/log/log.h"   /* UB_LOG_FILE only: no Helper log code runs before main */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef UB_PREMAIN_DIR
#define UB_PREMAIN_DIR "/tmp/.ub820_premain"
#endif
#ifndef UB_PREMAIN_LOADER
#define UB_PREMAIN_LOADER UB_PREMAIN_DIR "/libub_premain.so"
#endif
#ifndef UB_PREMAIN_LOG
#define UB_PREMAIN_LOG UB_LOG_FILE
#endif
#define UB_PREMAIN_ENV "UB820_PREMAIN"
#define UB_PREMAIN_VALUE "v1"
#define PREMAIN_WRITES 256
#define PREMAIN_VMAS 4096

extern char **environ;
static struct ub_plan_view plan;
static struct { int found; uint32_t bias; const ElfW(Phdr) *phdr; unsigned phnum; } modules[UB_PLAN_MAX_MODULES];
static int premain_provider(const char *path,int role);
#define UB_NATIVE_PROVIDER_CHECK(path,role,first,second) premain_provider(path,role)
#include "wait.h"
#include "platform/os/sha256.h"   /* SHA-256 of guard contents */

/* ---- small, allocation-free helpers -------------------------------------- */
static char line[2048];static size_t line_used;
static void say(const char *fmt,...) __attribute__((format(printf,1,2)));
static void say(const char *fmt,...){
 va_list ap;va_start(ap,fmt);int n=vsnprintf(line+line_used,sizeof line-line_used,fmt,ap);va_end(ap);
 if(n>0)line_used+=(size_t)n<sizeof line-line_used?(size_t)n:sizeof line-line_used-1;
}
/* the player's Linux 4.4 calls themselves (platform/os/linux44.h): glibc 2.20 has no stat or
 * fstat symbol, and the build's t64 headers would name __clock_gettime64 and
 * __fcntl_time64, which it lacks too */
static uint64_t now_us(void){struct ub_ktime32 k={0,0};ub_k_clock_gettime(1,&k);return (uint64_t)(uint32_t)k.sec*1000000u+(uint32_t)k.nsec/1000u;}
struct premain_stat { struct ub_plan_identity id; uint32_t mode; };
static int stat_fill(int rc,const struct ub_kstat64 *k,struct premain_stat *s){
 if(rc)return -1;
 s->id.dev=k->dev;s->id.ino=k->ino;s->id.size=(uint64_t)k->size;s->mode=k->mode;
 return 0;
}
static int stat_path(const char *p,struct premain_stat *s){struct ub_kstat64 k;return stat_fill(ub_k_stat(p,&k),&k,s);}
static int stat_fd(int fd,struct premain_stat *s){struct ub_kstat64 k;return stat_fill(ub_k_fstat(fd,&k),&k,s);}
static int dup_high(int fd){return ub_k_dupfd_cloexec(fd,64);}
static int same_id(const struct ub_plan_identity *a,const struct ub_plan_identity *b){return a->dev==b->dev&&a->ino==b->ino&&a->size==b->size;}

#ifdef UB_PREMAIN_TEST
static const char *fault_kind;static long fault_at,fault_count;
static void fault_init(void){const char *f=getenv("UB820_PREMAIN_FAULT"),*c;if(!f||!(c=strchr(f,':')))return;fault_kind=f;fault_at=0;for(c++;*c>='0'&&*c<='9';c++)fault_at=fault_at*10+(*c-'0');}
/* "<kind>:<n>" fails the n-th call once; "<kind>-from:<n>" every call from
 * the n-th on (a restoration that cannot succeed: the _exit(125) path). */
static int fault(const char *kind){
 size_t n=strlen(kind);
 if(!fault_kind||strncmp(fault_kind,kind,n))return 0;
 if(fault_kind[n]==':')return ++fault_count==fault_at;
 if(!strncmp(fault_kind+n,"-from:",6))return ++fault_count>=fault_at;
 return 0;
}
#else
static int fault(const char *kind){(void)kind;return 0;}
#endif

/* ---- 1. the environment, restored in place ------------------------------- */
/* Our token leaves LD_PRELOAD (rewritten inside its own string, which only
 * gets shorter) and the marker goes. unsetenv shifts pointers only. Never an
 * allocation, never an exit: a failure here leaves the token, nothing worse. */
static int preload_token(const char *t,size_t n,const char *self){
 static const char ours[]=UB_PREMAIN_LOADER;
 return (n==sizeof ours-1&&!memcmp(t,ours,n))||(self&&strlen(self)==n&&!memcmp(t,self,n));
}
static void environment_restore(void){
 Dl_info info;const char *self=dladdr((void *)environment_restore,&info)?info.dli_fname:0;int empty=0;
 char *preload=0,*marker=0;size_t preload_len=0;
 for(char **e=environ;e&&*e;e++){
  if(!strncmp(*e,UB_PREMAIN_ENV "=",sizeof(UB_PREMAIN_ENV)))marker=*e;
  if(strncmp(*e,"LD_PRELOAD=",11))continue;
  preload=*e;
  char *s=*e+11,*w=s;size_t i=0,n=strlen(s);preload_len=11+n;
  while(i<n){
   while(i<n&&(s[i]==':'||s[i]==' '||s[i]=='\t'))i++;
   size_t start=i;while(i<n&&s[i]!=':'&&s[i]!=' '&&s[i]!='\t')i++;
   if(i==start||preload_token(s+start,i-start,self))continue;
   if(w!=s)*w++=' ';
   memmove(w,s+start,i-start);w+=i-start;
  }
  /* the tail the compaction freed is blanked too (/proc/<pid>/environ) */
  memset(w,0,(size_t)(s+n-w)+1);empty=w==s;
 }
 if(empty)unsetenv("LD_PRELOAD");
 unsetenv(UB_PREMAIN_ENV);
 /* unsetenv only drops the pointer: the string stays in the environment
  * block the kernel copied (what /proc/<pid>/environ shows).
  * Nothing points at it any more, so blank it in place. */
 if(marker)memset(marker,0,strlen(marker));
 if(empty&&preload)memset(preload,0,preload_len);
}

/* ---- 2. the process map, read once before any change --------------------- */
static struct ub_vma vmas[PREMAIN_VMAS];static unsigned vma_count;
static uint32_t hex(const char **p){uint32_t v=0;int c;while((c=**p)&&((c>='0'&&c<='9')||((c|32)>='a'&&(c|32)<='f'))){v=v*16+(uint32_t)(c<='9'?c-'0':(c|32)-'a'+10);(*p)++;}return v;}
/* The text buffer is a temporary mapping: no 256 KiB of dirty .bss stays in
 * every child for its lifetime. */
#define MAPS_TEXT (256*1024)
static int parse_maps(const char *text);
static int read_maps(void){
 char *text=mmap(0,MAPS_TEXT,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);size_t used=0;ssize_t n=0;int fd,rc;
 vma_count=0;if(text==MAP_FAILED)return -1;
 if((fd=open("/proc/self/maps",O_RDONLY|O_CLOEXEC))<0){munmap(text,MAPS_TEXT);return -1;}
 while(used<MAPS_TEXT-1){n=read(fd,text+used,MAPS_TEXT-1-used);if(n<0&&errno==EINTR)continue;if(n<=0)break;used+=(size_t)n;}
 close(fd);
 if(used>=MAPS_TEXT-1||n<0){munmap(text,MAPS_TEXT);return -1;}  /* never a truncated map */
 text[used]=0;rc=parse_maps(text);munmap(text,MAPS_TEXT);
 /* the text buffer itself is gone again: not an occupied page */
 if(!rc)(void)vma_subtract(vmas,&vma_count,PREMAIN_VMAS,(uint32_t)(uintptr_t)text,(uint32_t)(uintptr_t)text+MAPS_TEXT);
 return rc;
}
static int parse_maps(const char *text){
 for(const char *p=text;*p;){
  struct ub_vma v;
  if(vma_count==PREMAIN_VMAS)return -1;
  v.lo=hex(&p);if(*p++!='-')return -1;v.hi=hex(&p);if(*p++!=' ')return -1;
  if(!p[0]||!p[1]||!p[2])return -1;
  v.prot=(p[0]=='r'?PROT_READ:0)|(p[1]=='w'?PROT_WRITE:0)|(p[2]=='x'?PROT_EXEC:0);vmas[vma_count++]=v;
  while(*p&&*p!='\n')p++;
  if(*p)p++;
 }
 return 0;
}
static const struct ub_vma *vma_at(uint32_t a){for(unsigned i=0;i<vma_count;i++)if(a>=vmas[i].lo&&a<vmas[i].hi)return &vmas[i];return 0;}
/* Every byte of [a, a+n) executable in the snapshot. */
static int executable(uint32_t a,uint32_t n){
 for(uint32_t at=a;(uint64_t)at<(uint64_t)a+n;){const struct ub_vma *v=vma_at(at);if(!v||!(v->prot&PROT_EXEC))return 0;if(v->hi>=a+n)return 1;at=v->hi;}
 return 1;
}

/* ---- 3. modules: what ld.so has already mapped, by identity -------------- */
static int module_cb(struct dl_phdr_info *info,size_t size,void *arg){
 struct premain_stat st;int *first=arg;(void)size;
 /* the first object is the program itself (module 0, identity checked by fstat) */
 if(*first){*first=0;if(!info->dlpi_addr){modules[0].phdr=info->dlpi_phdr;modules[0].phnum=info->dlpi_phnum;}return 0;}
 if(!info->dlpi_name||!*info->dlpi_name||stat_path(info->dlpi_name,&st))return 0;
 for(uint32_t i=1;i<plan.h->module_count;i++){
  const struct ub_plan_module *m=ub_plan_module_at(&plan,i);
  if(!modules[i].found&&same_id(&st.id,&m->id)){modules[i].found=1;modules[i].bias=(uint32_t)info->dlpi_addr;modules[i].phdr=info->dlpi_phdr;modules[i].phnum=info->dlpi_phnum;}
 }
 return 0;
}
/* The runtime address of a site: ELF32 arithmetic (a prelinked library loaded
 * below its link base has a "negative" bias), and [at, at+n) inside
 * one executable PT_LOAD of that very object, not merely any
 * executable mapping. */
static int module_site(uint32_t i,uint32_t va,uint32_t n,uint32_t *out){
 uint32_t at=modules[i].bias+va;
 if(!modules[i].phdr||!n||(uint64_t)at+n>0x100000000ull)return -1;
 for(unsigned k=0;k<modules[i].phnum;k++){
  const ElfW(Phdr) *ph=modules[i].phdr+k;uint32_t lo=modules[i].bias+(uint32_t)ph->p_vaddr;
  if(ph->p_type!=PT_LOAD||!(ph->p_flags&PF_X)||(uint64_t)lo+ph->p_filesz>0x100000000ull)continue;
  if(at>=lo&&(uint64_t)at+n<=(uint64_t)lo+ph->p_filesz){*out=at;return 0;}
 }
 return -1;
}
static int module_ok(uint32_t i){
 const struct ub_plan_module *m=ub_plan_module_at(&plan,i);
 return modules[i].found&&(!(m->flags&UB_PLAN_MODULE_BIAS_ZERO)||!modules[i].bias);
}
/* wait.h: the provider of a shield symbol is the plan's module of that role. */
static int premain_provider(const char *path,int role){
 struct premain_stat st;
 if(!path||stat_path(path,&st))return -4;
 for(uint32_t i=1;i<plan.h->module_count;i++){
  const struct ub_plan_module *m=ub_plan_module_at(&plan,i);
  if((int)m->role==role&&same_id(&st.id,&m->id))return 0;
 }
 return -5;
}

/* ---- 4. writes: the one primitive, and its complete undo ----------------- */
/* /proc/self/mem offsets reach 0xffffffff: a 32-bit off_t would make them negative. */
_Static_assert(sizeof(off_t)>=8,"build with _FILE_OFFSET_BITS=64");
struct write { uint32_t at,n; unsigned char want[32],saved[32]; int touched; };
static struct write writes[PREMAIN_WRITES];static unsigned write_count;static int memfd=-1;
static int use_mem;
static int stage(uint32_t at,const unsigned char *want,uint32_t n){
 if(write_count>=PREMAIN_WRITES||!n||n>32||!executable(at,n))return -1;
 for(unsigned i=0;i<write_count;i++)if(at<writes[i].at+writes[i].n&&writes[i].at<at+n)return -1;
 struct write *w=&writes[write_count++];w->at=at;w->n=n;memcpy(w->want,want,n);memcpy(w->saved,(const void *)(uintptr_t)at,n);w->touched=0;
 return 0;
}
static int premain_mprotect(uintptr_t page,size_t length,int prot){
 if(fault("mprotect-fail")){errno=ENOMEM;return -1;}
 /* the kernel applies mprotect VMA by VMA and can stop after the first */
 if(length>4096&&fault("mprotect-partial")){mprotect((void *)page,4096,prot);errno=ENOMEM;return -1;}
 return mprotect((void *)page,length,prot);
}
/* Restore each page of [at, at+n) to its snapshot protection. */
static int protections_restore(uint32_t at,uint32_t n){
 int rc=0;
 for(uintptr_t page=at&~4095u;page<(uintptr_t)at+n;page+=4096){const struct ub_vma *v=vma_at((uint32_t)page);if(!v||premain_mprotect(page,4096,v->prot))rc=-1;}
 return rc;
}
static int put_bytes(struct write *w,const unsigned char *bytes){
 if(use_mem){
  size_t done=0;
  if(fault("memwrite-fail"))return -1;
  w->touched=1;
  while(done<w->n){ssize_t k=pwrite(memfd,bytes+done,w->n-done,(off_t)w->at+(off_t)done);if(k<0&&errno==EINTR)continue;if(k<=0)return -1;done+=(size_t)k;}
 }else{
  uintptr_t page=w->at&~4095u,end=((uintptr_t)w->at+w->n+4095u)&~(uintptr_t)4095u;
  w->touched=1;                         /* before: a failed mprotect may have changed a page */
  if(premain_mprotect(page,end-page,PROT_READ|PROT_WRITE))return -1;
  memcpy((void *)(uintptr_t)w->at,bytes,w->n);
  if(protections_restore(w->at,w->n))return -1;
 }
 __builtin___clear_cache((char *)(uintptr_t)w->at,(char *)(uintptr_t)w->at+w->n);
 return memcmp((const void *)(uintptr_t)w->at,bytes,w->n)?-1:0;
}
/* Undo writes [from, to): bytes back where they differ, the snapshot
 * protection on every touched page whatever the bytes say, then proof from a
 * fresh /proc/self/maps. 0 restored, -1 not verifiable. */
static int undo(unsigned from,unsigned to){
 int rc=0;
 for(unsigned k=to;k-->from;){
  struct write *w=&writes[k];
  if(!w->touched)continue;
  /* a readable page is needed to compare; restore protections first */
  if(!use_mem&&protections_restore(w->at,w->n))rc=-1;
  if(memcmp((const void *)(uintptr_t)w->at,w->saved,w->n)&&put_bytes(w,w->saved))rc=-1;
  if(!use_mem&&protections_restore(w->at,w->n))rc=-1;
 }
 if(!use_mem){
  /* remember the snapshot protection of each touched page, then re-read */
  static struct { uint32_t page; int prot; } want[2*PREMAIN_WRITES];unsigned nw=0;
  for(unsigned k=from;k<to;k++)if(writes[k].touched)
   for(uintptr_t page=writes[k].at&~4095u;page<(uintptr_t)writes[k].at+writes[k].n&&nw<sizeof want/sizeof *want;page+=4096){const struct ub_vma *v=vma_at((uint32_t)page);want[nw].page=(uint32_t)page;want[nw].prot=v?v->prot:-1;nw++;}
  static struct ub_vma snapshot[PREMAIN_VMAS];unsigned ns=vma_count;memcpy(snapshot,vmas,ns*sizeof *vmas);
  if(read_maps())rc=-1;
  else for(unsigned i=0;i<nw;i++){const struct ub_vma *v=vma_at(want[i].page);if(!v||v->prot!=want[i].prot)rc=-1;}
  memcpy(vmas,snapshot,ns*sizeof *vmas);vma_count=ns;   /* keep the pre-change snapshot */
 }
 for(unsigned k=from;k<to;k++)if(writes[k].touched&&memcmp((const void *)(uintptr_t)writes[k].at,writes[k].saved,writes[k].n))rc=-1;
 return rc;
}

/* ---- 5. units ------------------------------------------------------------- */
struct unit_state {
 char name[UB_PLAN_MAX_NAME+1];const char *status;unsigned from,to;
 uint32_t image,span,imports,sites,pages;uint32_t gateway[8];unsigned gateways;
};
static struct unit_state units[UB_PLAN_MAX_UNITS];
static uint32_t resolve_local(void *ctx,const char *name){(void)ctx;return (uint32_t)(uintptr_t)dlsym(RTLD_DEFAULT,name);}
static void unit_release(struct unit_state *st){
 for(unsigned i=0;i<st->gateways;i++){munmap((void *)(uintptr_t)st->gateway[i],4096);gateway_unclaim(vmas,&vma_count,st->gateway[i]);}
 if(st->image)munmap((void *)(uintptr_t)st->image,st->span+4096);
 st->image=st->span=st->gateways=0;
}
/* The guard file's SHA-256 through one descriptor whose identity is the
 * guard's: the content the helper decided from (removable media reuse
 * (dev, ino, size)). 0 equal. */
static int guard_content(const char *path,const struct ub_plan_identity *id,const unsigned char want[32]){
 struct premain_stat st;struct ub_sha256 h;unsigned char buf[4096];char hex[65],exp[65];uint64_t left;ssize_t n;
 int fd=open(path,O_RDONLY|O_CLOEXEC|O_NONBLOCK),rc=-1;
 if(fd<0)return -1;
 if(stat_fd(fd,&st)||(st.mode&0170000)!=0100000||!same_id(&st.id,id)||id->size>UB_PLAN_MAX_GUARD_FILE)goto out;
 ub_sha256_init(&h);left=id->size;
 while(left){n=read(fd,buf,left<sizeof buf?(size_t)left:sizeof buf);if(n<0&&errno==EINTR)continue;if(n<=0)goto out;ub_sha256_feed(&h,buf,(size_t)n);left-=(uint64_t)n;}
 ub_sha256_end(&h,hex);
 for(int i=0;i<32;i++)snprintf(exp+2*i,3,"%02x",want[i]);
 rc=memcmp(hex,exp,64)?-1:0;
 out:close(fd);return rc;
}
static const char *guards_hold(const struct ub_plan_unit *u){
 for(uint32_t k=0;k<u->guard_count;k++){
  const struct ub_plan_guard *g=ub_plan_guards(&plan,u)+k;char path[UB_PLAN_MAX_PATH+1];struct premain_stat st;
  memcpy(path,plan.raw+g->path_offset,g->path_length);path[g->path_length]=0;
  if(stat_path(path,&st)||!same_id(&st.id,&g->id))return "guard";
  if((u->flags&UB_UNIT_GUARD_DIGESTS)&&guard_content(path,&g->id,ub_plan_guard_digest(&plan,u,k)))return "guard-content";
 }
 return 0;
}
static const char *prepare_payload(const struct ub_plan_unit *u,struct unit_state *st,const char **missing){
 const struct ub_plan_hook *hooks=ub_plan_hooks(&plan,u);const struct ub_plan_binding *binds=ub_plan_bindings(&plan,u);
 struct elf e;uint32_t span,i,order[UB_PLAN_MAX_SITES],targets[UB_PLAN_MAX_SITES],lengths[UB_PLAN_MAX_SITES],slot[UB_PLAN_MAX_SITES];unsigned char *image;
 struct ub_cluster clusters[8];unsigned ncl;
 for(i=0;i<u->site_count;i++){
  const struct ub_plan_hook *h=hooks+i;
  if(!module_ok(h->module))return "module";
  /* a trampoline ends in a jump to the link-time target + length: a hook
   * is only valid where the module sits at its link address */
  if(modules[h->module].bias)return "module-bias";
  uint32_t at;
  if(module_site(h->module,h->target,h->length,&at)||!executable(at,h->length))return "site-unmapped";
  if(memcmp((const void *)(uintptr_t)at,plan.raw+h->expected_offset,h->length))return "site-not-stock";
 }
 if(view(&e,plan.raw+u->elf_offset,u->elf_size)||!(span=image_span(&e)))return "elf";
 image=mmap(0,span+4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
 if(image==MAP_FAILED)return "mmap";
 st->image=(uint32_t)(uintptr_t)image;st->span=span;
 image_copy(&e,image);
 {int rc=image_relocate(&e,image,span,st->image,resolve_local,0,missing);if(rc){unit_release(st);return rc==-2?"import":"relocation";}}
 for(i=0;i<e.eh->e_shnum;i++)if(e.sh[i].sh_type==SHT_REL&&(e.sh[i].sh_flags&SHF_ALLOC))st->imports+=e.sh[i].sh_size/sizeof(Elf32_Rel);
 /* bindings (fixed firmware addresses) and params (plan-time values) */
 for(i=0;i<u->binding_count;i++){
  Elf32_Sym *s=findsym_n(&e,plan.raw+binds[i].name_offset,binds[i].name_length);
  if(!s||!elf_segment(&e,s->st_value,4,PF_W)){unit_release(st);return "binding";}
  memcpy(image+s->st_value,&binds[i].value,4);
 }
 /* trampolines in the page after the image */
 for(i=0;i<u->site_count;i++){
  Elf32_Sym *s=findsym_n(&e,plan.raw+hooks[i].original_offset,hooks[i].original_length);uint32_t tramp=(st->image+span+64*i)|1u;
  if(!s||!elf_segment(&e,s->st_value,4,PF_W)||64*(i+1)>4096){unit_release(st);return "original";}
  memcpy(image+span+64*i,plan.raw+hooks[i].trampoline_offset,hooks[i].trampoline_length);memcpy(image+s->st_value,&tramp,4);
 }
 /* W^X: text RX, data RW (image_span refused shared pages), trampolines RX */
 {Elf32_Phdr *ph=(Elf32_Phdr *)(e.raw+e.eh->e_phoff);
  for(i=0;i<e.eh->e_phnum;i++)if(ph[i].p_type==PT_LOAD&&!(ph[i].p_flags&PF_W)){
   uintptr_t a=(uintptr_t)image+(ph[i].p_vaddr&~4095u),z=((uintptr_t)image+ph[i].p_vaddr+ph[i].p_memsz+4095u)&~(uintptr_t)4095u;
   if(mprotect((void *)a,z-a,PROT_READ|PROT_EXEC)){unit_release(st);return "wx";}
  }}
 __builtin___clear_cache((char *)image,(char *)image+span+4096);
 if(mprotect(image+span,4096,PROT_READ|PROT_EXEC)){unit_release(st);return "wx";}
 /* gateways: one page per reach cluster of short hooks */
 /* sorted by runtime address: hooks of a relocated library sort by bias + VA */
 {uint32_t va[UB_PLAN_MAX_SITES];for(i=0;i<u->site_count;i++)va[i]=modules[hooks[i].module].bias+hooks[i].target;
  sites_by_address(va,order,u->site_count);
  for(i=0;i<u->site_count;i++){targets[i]=va[order[i]];lengths[i]=hooks[order[i]].length;}}
 ncl=gateway_clusters(targets,lengths,u->site_count,clusters,8);
 if(ncl>8){unit_release(st);return "gateway";}
 for(unsigned c=0;c<ncl;c++){
  uint32_t cand[12];unsigned nc=gateway_candidates(&clusters[c],u->gateway_hint,vmas,vma_count,cand,12);
  for(unsigned k=0;k<nc&&!clusters[c].page;k++){
   void *g=mmap((void *)(uintptr_t)cand[k],4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
   if(g==MAP_FAILED)continue;
   if(gateway_reaches((uint32_t)(uintptr_t)g,&clusters[c])&&!gateway_claim(vmas,&vma_count,PREMAIN_VMAS,(uint32_t)(uintptr_t)g)){
    clusters[c].page=(uint32_t)(uintptr_t)g;st->gateway[st->gateways++]=clusters[c].page;}
   else munmap(g,4096);
  }
  if(!clusters[c].page){unit_release(st);return "gateway";}
 }
 /* each hook: its cluster's page (a long hook any page that reaches it), slot = order within the page */
 {unsigned used[8]={0};
  for(i=0;i<u->site_count;i++){
   uint32_t at=targets[i];unsigned char test[4];int c=-1;
   for(unsigned k=0;k<ncl&&c<0;k++)if(at>=clusters[k].lo&&at<=clusters[k].hi&&lengths[i]<8)c=(int)k;
   for(unsigned k=0;k<ncl&&c<0;k++)if(!branch_thumb(at,(clusters[k].page+16*used[k])|1u,test))c=(int)k;
   slot[order[i]]=c<0?0:(clusters[c].page+16*used[c]++)|1u;
   if(c>=0&&used[c]>255){unit_release(st);return "gateway";}
  }}
 for(i=0;i<u->site_count;i++){
  Elf32_Sym *s=findsym_n(&e,plan.raw+hooks[i].replacement_offset,hooks[i].replacement_length);unsigned char b[32],stub[8]={0xdf,0xf8,0x00,0xf0};
  uint32_t at=modules[hooks[i].module].bias+hooks[i].target,to;
  /* a Thumb function inside the image's executable segment */
  if(!s||!(s->st_value&1u)||!elf_segment(&e,s->st_value&~1u,2,PF_X)){unit_release(st);return "replacement";}
  to=st->image+s->st_value;
  if(slot[i]){memcpy(stub+4,&to,4);memcpy((void *)(uintptr_t)(slot[i]&~1u),stub,8);}
  /* no slot: an 8-byte prefix loads PC itself (hook_transfer gets a gateway out of B.W reach) */
  uint32_t gw=slot[i]?slot[i]:(at<0x80000000u?0xfe000001u:1u);
  if(!slot[i]&&hooks[i].length<8){unit_release(st);return "gateway";}
  if(hook_transfer(at,gw,to,hooks[i].length,b)||stage(at,b,hooks[i].length)){unit_release(st);return "stage";}
 }
 for(unsigned c=0;c<st->gateways;c++){
  __builtin___clear_cache((char *)(uintptr_t)st->gateway[c],(char *)(uintptr_t)st->gateway[c]+4096);
  if(mprotect((void *)(uintptr_t)st->gateway[c],4096,PROT_READ|PROT_EXEC)){unit_release(st);return "wx";}
 }
 st->sites=u->site_count;return 0;
}
static const char *prepare_patch(const struct ub_plan_unit *u,struct unit_state *st){
 const struct ub_plan_patch *p=ub_plan_patches(&plan,u);
 /* every site checked before any is staged: unknown bytes anywhere = none */
 for(uint32_t i=0;i<u->site_count;i++){
  if(!module_ok(p[i].module))return "module";
  uint32_t at;
  if(module_site(p[i].module,p[i].address,p[i].length,&at)||!executable(at,p[i].length))return "site-unmapped";
  const unsigned char *now=(const unsigned char *)(uintptr_t)at;
  if(memcmp(now,plan.raw+p[i].expected_offset,p[i].length)&&memcmp(now,plan.raw+p[i].replacement_offset,p[i].length)&&
     (!p[i].alternate_offset||memcmp(now,plan.raw+p[i].alternate_offset,p[i].length)))return "site-not-stock";
 }
 for(uint32_t i=0;i<u->site_count;i++){
  uint32_t at=modules[p[i].module].bias+p[i].address;
  if(memcmp((const void *)(uintptr_t)at,plan.raw+p[i].replacement_offset,p[i].length)&&stage(at,plan.raw+p[i].replacement_offset,p[i].length))return "stage";
 }
 st->sites=u->site_count;return 0;
}

/* ---- 6. receipt ----------------------------------------------------------- */
static int lease=-1;
static void receipt(unsigned threads,uint64_t us,const char *refused,int shield_rc){
 char path[160],temp[176],stat[4096];unsigned long long born=0;int fd,n;
 if(ub_native_wait_read("/proc/self/stat",stat,sizeof stat)>=0)born=ub_native_wait_birth(stat);
 snprintf(path,sizeof path,UB_PREMAIN_DIR "/r/%d",(int)getpid());snprintf(temp,sizeof temp,"%s.tmp",path);
 fd=open(temp,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK,0600);
 if(fd>=0){
  /* the lease sits high: our children close fds 3..49 (stock launchers) */
  int high=dup_high(fd);
  if(high>=0){close(fd);fd=high;}
 }
 /* 16 units of at most ~100 bytes each always fit: never a truncated line
  * (platform/delivery/premain.c reads up to UB_PREMAIN_RECEIPT_MAX). Appends are clamped. */
 static char text[UB_PREMAIN_RECEIPT_MAX];size_t used=0;
#define APPEND(...) do{int k_=snprintf(text+used,sizeof text-used,__VA_ARGS__);if(k_>0)used+=(size_t)k_<sizeof text-used?(size_t)k_:sizeof text-used-1;}while(0)
 APPEND("UBR1 %d %llu %d gen=%u threads=%u us=%llu write=%s shield=%d",(int)getpid(),born,fd,plan.h?plan.h->generation:0,threads,(unsigned long long)us,use_mem?"mem":"mprotect",shield_rc);
 if(refused)APPEND(" refused=%s",refused);
 else for(uint32_t i=0;i<plan.h->unit_count;i++){
  struct unit_state *st=&units[i];
  /* image:gateways:sites:span:gateway pages (the crash breaker attributes a crash by them) */
  APPEND(" unit=%s:%s:%08x:%u:%u:%x:",st->name,st->status?st->status:"installed",st->image,st->gateways,st->sites,st->span);
  if(!st->gateways)APPEND("-");
  for(unsigned g=0;g<st->gateways&&g<8;g++)APPEND("%s%08x",g?",":"",st->gateway[g]);
 }
#undef APPEND
 if(used<sizeof text-1)text[used++]='\n';
 (void)n;
 if(fd>=0){
  ssize_t w;do{w=write(fd,text,used);}while(w<0&&errno==EINTR);
  if(w==(ssize_t)used&&!rename(temp,path))lease=fd;else{close(fd);unlink(temp);}
 }
 /* one line for people */
 {int log=open(UB_PREMAIN_LOG,O_WRONLY|O_APPEND|O_CLOEXEC|O_NONBLOCK);
  if(log>=0){static char l[UB_PREMAIN_RECEIPT_MAX+64];int k=snprintf(l,sizeof l,"native_events: pre-main %.*s",(int)used,text);if(k>0){ssize_t w;do{w=write(log,l,(size_t)k<sizeof l?(size_t)k:sizeof l-1);}while(w<0&&errno==EINTR);}close(log);}}
 line_used=0;
}

#ifdef UB_PREMAIN_TEST
/* Every installed byte: branch -> slot -> replacement in the image, original
 * pointer -> trampoline returning to target+length, patches, W^X. */
static int decode_bw(uint32_t from,const unsigned char *b,uint32_t *to){
 uint16_t h1,h2;memcpy(&h1,b,2);memcpy(&h2,b+2,2);
 if((h1&0xf800u)!=0xf000u||(h2&0xd000u)!=0x9000u)return -1;
 uint32_t s=(h1>>10)&1,j1=(h2>>13)&1,j2=(h2>>11)&1,i1=!(j1^s),i2=!(j2^s);
 int32_t off=(int32_t)((s<<24)|(i1<<23)|(i2<<22)|((h1&1023u)<<12)|((h2&2047u)<<1));if(s)off|=(int32_t)0xfe000000;
 *to=from+4+(uint32_t)off;return 0;
}
static unsigned verify(void){
 unsigned bad=0;
 if(read_maps())return 1;
 for(uint32_t ui=0;ui<plan.h->unit_count;ui++){
  const struct ub_plan_unit *u=ub_plan_unit_at(&plan,ui);struct unit_state *st=&units[ui];
  if(st->status)continue;
  if(u->kind==UB_UNIT_PAYLOAD){
   const struct ub_plan_hook *h=ub_plan_hooks(&plan,u);
   for(uint32_t i=0;i<u->site_count;i++){
    uint32_t at=modules[h[i].module].bias+h[i].target,to,lit,tramp=st->image+st->span+64*i;const unsigned char *b=(const unsigned char *)(uintptr_t)at;
    if(!decode_bw(at,b,&to)){if(memcmp((const void *)(uintptr_t)to,"\xdf\xf8\x00\xf0",4)){say(" bad=%s#%u:slot",st->name,i);bad++;continue;}memcpy(&lit,(const void *)(uintptr_t)(to+4),4);}
    else if(!memcmp(b,"\xdf\xf8\x00\xf0",4))memcpy(&lit,b+4,4);
    else{say(" bad=%s#%u:branch",st->name,i);bad++;continue;}
    if(lit<st->image||lit>=st->image+st->span||!vma_at(lit&~1u)||!(vma_at(lit&~1u)->prot&PROT_EXEC)){say(" bad=%s#%u:replacement",st->name,i);bad++;continue;}
    if(memcmp((const void *)(uintptr_t)tramp,plan.raw+h[i].trampoline_offset,h[i].trampoline_length)){say(" bad=%s#%u:trampoline",st->name,i);bad++;continue;}
    {struct elf e;Elf32_Sym *o;uint32_t ptr;
     if(view(&e,plan.raw+u->elf_offset,u->elf_size)||!(o=findsym_n(&e,plan.raw+h[i].original_offset,h[i].original_length))){say(" bad=%s#%u:original",st->name,i);bad++;continue;}
     memcpy(&ptr,(const void *)(uintptr_t)(st->image+o->st_value),4);
     if(ptr!=(tramp|1u)){say(" bad=%s#%u:original",st->name,i);bad++;continue;}}
    memcpy(&lit,(const void *)(uintptr_t)(tramp+h[i].trampoline_length-4),4);
    if(lit!=((h[i].target+h[i].length)|1u)){say(" bad=%s#%u:return",st->name,i);bad++;}
   }
  }else{
   const struct ub_plan_patch *p=ub_plan_patches(&plan,u);
   for(uint32_t i=0;i<u->site_count;i++){
    if(!memcmp(plan.raw+p[i].replacement_offset,plan.raw+p[i].expected_offset,p[i].length))continue; /* kept: a precondition only */
    if(memcmp((const void *)(uintptr_t)(modules[p[i].module].bias+p[i].address),plan.raw+p[i].replacement_offset,p[i].length)){say(" bad=%s#%u:patch",st->name,i);bad++;}}
  }
 }
 for(unsigned i=0;i<vma_count;i++)if((vmas[i].prot&(PROT_WRITE|PROT_EXEC))==(PROT_WRITE|PROT_EXEC))
  for(uint32_t ui=0;ui<plan.h->unit_count;ui++){const struct unit_state *st=&units[ui];
   int ours=st->image&&vmas[i].lo>=st->image&&vmas[i].lo<st->image+st->span+4096;
   for(unsigned g=0;g<st->gateways;g++)ours|=vmas[i].lo==st->gateway[g];
   if(ours){say(" wx=%08x",vmas[i].lo);bad++;}}
 /* every executable page we wrote is still executable */
 for(unsigned k=0;k<write_count;k++){const struct ub_vma *v=vma_at(writes[k].at);if(!v||!(v->prot&PROT_EXEC)){say(" lost-exec=%08x",writes[k].at);bad++;}}
 return bad;
}
#endif

/* ---- the constructor ------------------------------------------------------ */
__attribute__((constructor)) static void ub_premain(void){
 const char *marker=getenv(UB_PREMAIN_ENV),*refused=0,*base;char exe[512],path[640];unsigned threads=0;int fd,shield_rc=0;
 void *map=MAP_FAILED;size_t size=0;uint64_t t0=now_us();struct premain_stat self,pst;
 if(!marker||strcmp(marker,UB_PREMAIN_VALUE))return;           /* not started by our launcher: stock */
 environment_restore();
#ifdef UB_PREMAIN_TEST
 fault_init();
#endif
 /* one thread: nothing else can execute what changes */
 if((fd=open("/proc/self/task",O_RDONLY|O_DIRECTORY|O_CLOEXEC))>=0){
  char d[4096] __attribute__((aligned(8)));long n;
  int bad=0;
  for(;;){
   n=syscall(SYS_getdents64,fd,d,sizeof d);
   if(n<0&&errno==EINTR)continue;
   if(n<0){bad=1;break;}
   if(!n)break;
   for(long off=0;off<n;){unsigned short reclen;
    if(n-off<20){bad=1;break;}                            /* a header, then its length */
    memcpy(&reclen,d+off+16,2);
    if(reclen<20||off+reclen>n){bad=1;break;}             /* as platform/os/sys.c */
    if(d[off+19]!='.')threads++;
    off+=reclen;}
   if(bad)break;
  }
  if(bad)threads=0;
  close(fd);
 }
#ifdef UB_PREMAIN_TEST
 if(getenv("PREMAIN_QEMU")&&threads)threads=1;
#endif
 if(threads!=1){refused="threads";goto out;}
 {ssize_t n=readlink("/proc/self/exe",exe,sizeof exe-1);if(n<=0||n>=(ssize_t)sizeof exe-1){refused="exe";goto out;}exe[n]=0;}
 base=strrchr(exe,'/');base=base?base+1:exe;
 if(snprintf(path,sizeof path,UB_PREMAIN_DIR "/%s.plan",base)>=(int)sizeof path){refused="path";goto out;}
 fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
 if(fd<0){refused="no-plan";goto out;}
 if(stat_fd(fd,&pst)||(pst.mode&0170000)!=0100000||!pst.id.size||pst.id.size>UB_PLAN_MAX_FILE){close(fd);refused="plan-file";goto out;}
 size=(size_t)pst.id.size;map=mmap(0,size,PROT_READ,MAP_PRIVATE,fd,0);close(fd);
 if(map==MAP_FAILED){refused="plan-map";goto out;}
 {int rc=ub_plan_validate(&plan,map,size);if(rc){say("rule=%d",rc);refused="plan-invalid";memset(&plan,0,sizeof plan);goto out;}}
 if(plan.h->loader_abi!=UB_PLAN_LOADER_ABI){refused="loader-abi";goto out;}
 {int efd=open("/proc/self/exe",O_RDONLY|O_CLOEXEC);int bad=efd<0||stat_fd(efd,&self);if(efd>=0)close(efd);
  if(bad||!same_id(&self.id,&ub_plan_module_at(&plan,0)->id)){refused="identity";goto out;}}
 if(read_maps()){refused="maps";goto out;}
 use_mem=(plan.h->flags&UB_PLAN_WRITE_MEM)!=0;
 if(use_mem&&(memfd=open("/proc/self/mem",O_RDWR|O_CLOEXEC))<0){refused="mem";goto out;}
 memset(modules,0,sizeof modules);modules[0].found=1;
 {int first=1;dl_iterate_phdr(module_cb,&first);}
 /* PREPARE: a refusal touches nothing visible */
 for(uint32_t i=0;i<plan.h->unit_count;i++){
  const struct ub_plan_unit *u=ub_plan_unit_at(&plan,i);struct unit_state *st=&units[i];const char *missing=0;
  memcpy(st->name,plan.raw+u->name_offset,u->name_length);st->name[u->name_length]=0;
  st->from=write_count;
  st->status=guards_hold(u);
  if(!st->status)st->status=u->kind==UB_UNIT_PAYLOAD?prepare_payload(u,st,&missing):prepare_patch(u,st);
  if(st->status){write_count=st->from;unit_release(st);if(missing)say(" missing=%s",missing);}
  st->to=write_count;
 }
 /* COMMIT unit by unit; a failing unit is undone completely */
 for(uint32_t i=0;i<plan.h->unit_count;i++){
  struct unit_state *st=&units[i];unsigned k;
  if(st->status)continue;
  for(k=st->from;k<st->to;k++)if(put_bytes(&writes[k],writes[k].want))break;
  if(k==st->to)continue;
  st->status="commit";
  if(undo(st->from,st->to)){
   int log=open(UB_PREMAIN_LOG,O_WRONLY|O_APPEND|O_CLOEXEC|O_NONBLOCK);
   if(log>=0){static const char m[]="native_events: pre-main restoration not verifiable; refusing native main\n";if(write(log,m,sizeof m-1)<0){}close(log);}
   _exit(125);
  }
  unit_release(st);
 }
 /* the shield after the code: a live stop is never authorized while this
  * constructor still changes its own code */
 if(plan.h->shield){
  shield_rc=native_wait_enable_kind((int)plan.h->shield);
 }
#ifdef UB_PREMAIN_TEST
 if(getenv("PREMAIN_TEST_EXIT")){unsigned bad=verify();say(" verify=%s(%u)",bad?"FAIL":"PASS",bad);}
#endif
 out:
 {char keep[sizeof line];size_t n=line_used;memcpy(keep,line,n);
  receipt(threads,now_us()-t0,refused,shield_rc);
#ifdef UB_PREMAIN_TEST
  {const char *pre=getenv("LD_PRELOAD");
   fprintf(stderr,"PREMAIN %.*s | pid=%d threads=%u refused=%s shield=%d LD_PRELOAD=[%s] marker=%s",(int)n,keep,(int)getpid(),threads,refused?refused:"-",shield_rc,pre?pre:"(unset)",getenv(UB_PREMAIN_ENV)?"present":"gone");
   if(plan.h&&!refused)for(uint32_t i=0;i<plan.h->unit_count;i++)fprintf(stderr," unit=%s:%s:image=%08x:gw=%u",units[i].name,units[i].status?units[i].status:"installed",units[i].image,units[i].gateways);
   fprintf(stderr,"\n");}
#else
  (void)keep;
#endif
 }
 if(memfd>=0){close(memfd);memfd=-1;}
 if(map!=MAP_FAILED)munmap(map,size);
 memset(&plan,0,sizeof plan);
#ifdef UB_PREMAIN_TEST
 if(getenv("PREMAIN_TEST_EXIT"))_exit(0);
#endif
}
