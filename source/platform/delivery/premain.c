/* Pre-main plans and receipts (premain.h). */
#define _GNU_SOURCE
#include "premain.h"
#include "platform/supervisor/ub.h"
#include "plan_build.h"
#include "native_wait.h"
#include "platform/os/sys.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef UB_PREMAIN_BIN_DIR
#define UB_PREMAIN_BIN_DIR "/usr/dtvrec/bin" /* host tests point it elsewhere */
#endif
const struct ub_premain_program ub_premain_programs[4]={
 {"apl_bdv",UB_PREMAIN_BIN_DIR "/apl_bdv",UB_PREMAIN_BDV,UB_PLAN_SHIELD_DB},
 {"apl_meda_bdplay",UB_PREMAIN_BIN_DIR "/apl_meda_bdplay",UB_PREMAIN_BDPLAY,UB_PLAN_SHIELD_UFS},
 {"apl_meda_dvdv",UB_PREMAIN_BIN_DIR "/apl_meda_dvdv",UB_PREMAIN_DVDV,UB_PLAN_SHIELD_UFS},
 {"apl_setting",UB_PREMAIN_BIN_DIR "/apl_setting",UB_PREMAIN_SETTING,UB_PLAN_SHIELD_SETTINGS},
};
/* The verified EV providers: the pins the loader's wait shield (loader/wait.h) hashes in every child. */
#ifndef UB_PREMAIN_LIBEV
#define UB_PREMAIN_LIBEV "/usr/dtvrec/lib/libev.so"
#endif
#ifndef UB_PREMAIN_LIBUFS
#define UB_PREMAIN_LIBUFS "/usr/dtvrec/lib/libufs.so"
#endif
static const char *const libev_pins[]={"e5391f9728f1b6e3e30f61e6b1672eef9f43ee692694b8b6b513feaf23969c8d","d48123aecb85995a14cb762b7e1ba6e43a6ae49f973ebd5b6307648f3584844d",0};
static const char *const libufs_pins[]={"52bc9da9a053ee61ce72d36fba2c3c85d542f2b3b387a8763f547b4d53a25ae1","c79b3d230b5107de7c6cdba9737e1192b2ddc258e0b3162cb638af68b9582b5c",0};

/* SHA-256 once per file and boot: (dev, ino, size) on the read-only romfs and
 * cramfs names the content (platform/delivery/plan.h). */
static struct { struct ub_plan_identity id; char sha[65]; } known[16];
static unsigned known_count;
static int identify(const char *path,struct ub_plan_identity *id,char sha[65]){
 struct ub_stat st;unsigned i;
 if(ub_stat(path,&st)||!S_ISREG(st.mode)||st.size<=0)return -1;
 id->dev=st.dev;id->ino=st.ino;id->size=(uint64_t)st.size;
 for(i=0;i<known_count;i++)if(known[i].id.dev==id->dev&&known[i].id.ino==id->ino&&known[i].id.size==id->size){if(sha)memcpy(sha,known[i].sha,65);return 0;}
 i=known_count<16?known_count++:15;
 if(ub_hash_file(path,known[i].sha)){if(i==known_count-1)known_count--;return -1;}
 known[i].id=*id;if(sha)memcpy(sha,known[i].sha,65);return 0;
}
static int pinned(const char *path,const char *const *pins,struct ub_plan_identity *id){
 char sha[65];
 if(identify(path,id,sha))return 0;
 for(;*pins;pins++)if(!strcmp(*pins,sha))return 1;
 return 0;
}

int ub_premain_module(struct ub_plan_builder *b,const char *path,const char *sha256){
 struct ub_plan_identity id;char sha[65];const char *base;
 if(!path||!sha256||identify(path,&id,sha)||strcmp(sha,sha256))return -1;
 base=strrchr(path,'/');base=base?base+1:path;
 for(unsigned i=1;i<b->modules;i++)if(!strcmp(b->module[i].name,base)&&b->module[i].id.ino==id.ino&&b->module[i].id.dev==id.dev)return (int)i;
 return ub_plan_add_module(b,base,id,0,UB_PLAN_ROLE_NONE);
}
int ub_premain_library(struct ub_plan_builder *b,const struct ub_patch_variant *v){
 return v?ub_premain_module(b,v->module,v->module_sha256):-1;
}

static struct { int published; uint32_t flags,launch; char digest[65]; } state[4];
static uint32_t generation;
static unsigned char buffer[1024*1024] __attribute__((aligned(8)));
static struct ub_plan_builder builder;

static int write_file(const char *path,const void *data,size_t size){
 char temp[256];size_t used=0;ssize_t n;int fd,rc=-1;
 if(snprintf(temp,sizeof temp,"%s.%d.tmp",path,(int)getpid())>=(int)sizeof temp)return -1;
 fd=open(temp,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK,0600);if(fd<0)return -1;
 while(used<size){n=write(fd,(const char *)data+used,size-used);if(n<0&&errno==EINTR)continue;if(n<=0)break;used+=(size_t)n;}
 if(used==size)rc=0;
 if(close(fd))rc=-1;
 if(!rc&&rename(temp,path))rc=-1;
 if(rc)unlink(temp);
 return rc;
}
/* The generation survives a helper restart in the same boot (RAM file). */
static void generation_load(void){
 char text[32];int n;unsigned long long g;const char *c=text;
 if(generation)return;
 n=ub_native_wait_read(UB_PREMAIN_DIR "/generation",text,sizeof text);
 if(n>0&&!ub_native_wait_number(&c,10,&g)&&g<0xfffffff0u)generation=(uint32_t)g;
}
static void generation_save(void){char text[32];int n=snprintf(text,sizeof text,"%u\n",generation);if(n>0)write_file(UB_PREMAIN_DIR "/generation",text,(size_t)n);}

#define FOR_PARTS(m,p) for(struct ub_module *const *mm=ub_modules;(m=*mm);mm++) for(unsigned pi=0;pi<m->part_count&&(p=&m->parts[pi]);pi++)
/* One program's plan into buffer, its launch requests in launch_out; 0 when
 * nothing can be built. */
static size_t build(unsigned index,int write_mem,uint32_t gen,uint32_t *flags_out,uint32_t *launch_out){
 const struct ub_premain_program *prog=&ub_premain_programs[index];
 struct ub_plan_identity exe,lib;char sha[65];uint32_t flags=write_mem?UB_PLAN_WRITE_MEM:0;
 struct ub_module *m;struct ub_part *p;
 if(identify(prog->path,&exe,sha))return 0;
 /* A Class A child is never stopped (platform/delivery/injector.c): a part of one with a
  * ptrace payload could never install, and build.py refuses such a manifest. */
 if(ub_plan_begin(&builder,sha,exe,flags,prog->shield,gen))return 0;
 if(pinned(UB_PREMAIN_LIBEV,libev_pins,&lib))ub_plan_add_module(&builder,"libev.so",lib,0,UB_PLAN_ROLE_LIBEV);
 if(prog->shield==UB_PLAN_SHIELD_UFS&&pinned(UB_PREMAIN_LIBUFS,libufs_pins,&lib))ub_plan_add_module(&builder,"libufs.so",lib,0,UB_PLAN_ROLE_LIBUFS);
 FOR_PARTS(m,p){
  int include;
  if(!m->enabled||p->tripped||!p->process||strcmp(p->process,prog->name))continue;
  builder.launch_request=0;
  include=p->plan?p->plan(p,&builder,sha):1;
  if(include&&p->payload&&p->payload->premain){
   const struct ub_payload_variant *v=ub_payload_variant(p->payload,sha);
   /* hooks in a library: that very build of it, or the unit stays out */
   int module=v&&v->module?ub_premain_module(&builder,v->module,v->module_sha256):0;
   if(!v)ub_log("premain",UB_INFO,"%s: no %s variant for this firmware; not in the plan",prog->name,p->payload->name);
   else if(module<0)ub_log("premain",UB_INFO,"%s: %s differs from the build %s was made for; not in the plan",prog->name,v->module,p->payload->name);
   else if(ub_plan_add_payload_in(&builder,p->payload,v,0,0,module)>=0)builder.launch|=builder.launch_request;
  }
  builder.launch_request=0;
 }
 *flags_out=flags;*launch_out=builder.launch;
 return ub_plan_finish(&builder,buffer,sizeof buffer);
}
int ub_premain_publish(int write_mem){
 int bits=0;struct ub_stat st;
 if((mkdir(UB_PREMAIN_DIR,0700)&&errno!=EEXIST)||ub_stat(UB_PREMAIN_DIR,&st)||!S_ISDIR(st.mode))return -1;
 if((mkdir(UB_PREMAIN_RECEIPTS,0700)&&errno!=EEXIST)||ub_stat(UB_PREMAIN_RECEIPTS,&st)||!S_ISDIR(st.mode))return -1;
 generation_load();
 for(unsigned i=0;i<4;i++){
  char path[128],digest[65];uint32_t flags=0,launch=0;size_t n;
  snprintf(path,sizeof path,UB_PREMAIN_DIR "/%s.plan",ub_premain_programs[i].name);
  /* compared without the generation (built with 0): only real changes count */
  n=build(i,write_mem,0,&flags,&launch);
  if(!n){
   if(state[i].published){unlink(path);state[i].published=0;ub_log("premain",UB_ALWAYS,"%s: no launch plan (program or plan unavailable); it starts stock",ub_premain_programs[i].name);}
   continue;
  }
  ub_hash_bytes(buffer,n,digest);
  if(!state[i].published||strcmp(digest,state[i].digest)||access(path,F_OK)){
   generation++;n=build(i,write_mem,generation,&flags,&launch);
   if(!n||write_file(path,buffer,n)){state[i].published=0;unlink(path);ub_log("premain",UB_ALWAYS,"%s: launch plan not written",ub_premain_programs[i].name);continue;}
   generation_save();memcpy(state[i].digest,digest,65);
   ub_log("premain",UB_ALWAYS,"%s: launch plan generation %u, %zu bytes, %u unit(s), never stopped by ptrace",ub_premain_programs[i].name,generation,n,builder.units);
  }
  state[i].published=1;state[i].flags=flags;state[i].launch=launch;bits|=(int)ub_premain_programs[i].bit;
 }
 return bits;
}
uint32_t ub_premain_launch(void){
 uint32_t launch=0;
 for(unsigned i=0;i<4;i++)if(state[i].published)launch|=state[i].launch;
 return launch;
}
void ub_premain_clear(void){
 for(unsigned i=0;i<4;i++){char path[128];snprintf(path,sizeof path,UB_PREMAIN_DIR "/%s.plan",ub_premain_programs[i].name);unlink(path);state[i].published=0;}
}
int ub_premain_only(const char *name){
 for(unsigned i=0;i<4;i++){
  size_t n=strlen(ub_premain_programs[i].name);
  if(strncmp(name,ub_premain_programs[i].name,n)||(name[n]&&strcmp(name+n," (deleted)")))continue;
  if(state[i].published)return 1;
  {/* not published by this process (engage --probe, a restarted helper): the plan file */
   char path[128];struct ub_plan_header h;int fd;ssize_t got;
   snprintf(path,sizeof path,UB_PREMAIN_DIR "/%s.plan",ub_premain_programs[i].name);
   fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);if(fd<0)return 0;
   do{got=read(fd,&h,sizeof h);}while(got<0&&errno==EINTR);
   close(fd);
   return got==(ssize_t)sizeof h&&h.magic==UB_PLAN_MAGIC&&h.version==UB_PLAN_VERSION;}
 }
 return 0;
}

/* "UBR1 <pid> <birth> <lease fd> ..." with the CLOEXEC lease open in that
 * process and pointing at this very file: the receipt of this exec image. */
int ub_premain_adopt(int pid,unsigned long long born,const char *unit,char *why,size_t why_size){
 return ub_premain_adopt_code(pid,born,unit,why,why_size,0);
}
/* image:gateways:sites:span:gw,gw|- after the status (older receipts end
 * after sites: no ranges, the part is attributed as before). */
static int hexnum(const char **cursor,unsigned long long *value){
 const char *p=*cursor;unsigned long long n=0;int any=0,d;
 for(;;){char ch=*p;d=ch>='0'&&ch<='9'?ch-'0':ch>='a'&&ch<='f'?ch-'a'+10:-1;if(d<0||any>=16)break;n=n*16+(unsigned)d;any++;p++;}
 if(!any)return -1;
 *cursor=p;*value=n;return 0;
}
static void receipt_code(const char *c,struct ub_code_ranges *r){
 unsigned long long image,gws,sites,span,gw;struct ub_code_ranges t;
 memset(r,0,sizeof *r);memset(&t,0,sizeof t);
 /* parsed whole into t; anything malformed or a legacy suffix leaves r empty */
 if(*c++!=':'||hexnum(&c,&image)||*c++!=':'||ub_native_wait_number(&c,10,&gws)||*c++!=':'||
    ub_native_wait_number(&c,10,&sites)||*c++!=':'||hexnum(&c,&span)||*c++!=':')return;
 if(image>0xffffffffull||span>0x1000000ull||gws>8||(!image&&span))return;
 t.image=(uint32_t)image;t.span=(uint32_t)span;(void)sites;
 if(*c=='-'){if(gws)return;c++;}
 else for(;;){
  if(t.gateways>=gws||hexnum(&c,&gw)||!gw||gw>0xffffffffull)return;
  t.gateway[t.gateways++]=(uint32_t)gw;
  if(*c!=',')break;
  c++;
 }
 if(t.gateways!=gws||(*c&&*c!=' '&&*c!='\n'))return;
 *r=t;
}
int ub_premain_adopt_code(int pid,unsigned long long born,const char *unit,char *why,size_t why_size,struct ub_code_ranges *code){
 char path[128],text[UB_PREMAIN_RECEIPT_MAX],lease[64],link[160],info[512],want[96];const char *c;unsigned long long owner,birth,fd,flags;int n;ssize_t got;
 snprintf(path,sizeof path,UB_PREMAIN_RECEIPTS "/%d",pid);
 n=ub_native_wait_read(path,text,sizeof text);
 if(n<=0||strncmp(text,"UBR1 ",5))return -1;
 c=text+5;
 if(ub_native_wait_number(&c,10,&owner)||*c++!=' '||owner!=(unsigned)pid||ub_native_wait_number(&c,10,&birth)||*c++!=' '||birth!=born)return -1;
 if(*c=='-')return -1;
 if(ub_native_wait_number(&c,10,&fd)||*c!=' '||fd>INT_MAX)return -1;
 snprintf(lease,sizeof lease,"/proc/%d/fd/%d",pid,(int)fd);
 got=readlink(lease,link,sizeof link-1);if(got<0||got==(ssize_t)sizeof link-1)return -1;
 link[got]=0;if(strcmp(link,path))return -1;
 snprintf(lease,sizeof lease,"/proc/%d/fdinfo/%d",pid,(int)fd);
 if(ub_native_wait_read(lease,info,sizeof info)<0||!(c=strstr(info,"flags:")))return -1;
 for(c+=6;*c==' '||*c=='\t';c++){}
 if(ub_native_wait_number(&c,8,&flags)||!(flags&O_CLOEXEC))return -1;
 {const char *r=strstr(text," refused=");if(r){snprintf(why,why_size,"%.*s",(int)strcspn(r+9," \n"),r+9);return 0;}}
 snprintf(want,sizeof want," unit=%s:",unit);
 if(!(c=strstr(text,want))){snprintf(why,why_size,"not in the plan");return 0;}
 c+=strlen(want);
 n=(int)strcspn(c,":\n ");
 if(n==9&&!strncmp(c,"installed",9)){if(code)receipt_code(c+n,code);return 1;}
 snprintf(why,why_size,"%.*s",n,c);return 0;
}
unsigned ub_premain_sweep(void){
 struct ub_dir d;const char *name;unsigned removed=0;
 if(ub_dir_open(&d,UB_PREMAIN_RECEIPTS))return 0;
 while((name=ub_dir_next(&d))){
  char path[192],proc[48];const char *c=name;unsigned long long pid;
  if(ub_native_wait_number(&c,10,&pid)||!pid||pid>INT_MAX||(*c&&strcmp(c,".tmp")))continue;
  snprintf(proc,sizeof proc,"/proc/%llu",pid);
  if(!access(proc,F_OK))continue; /* PID reuse is harmless: the lease decides */
  snprintf(path,sizeof path,UB_PREMAIN_RECEIPTS "/%s",name);
  if(!unlink(path))removed++;
 }
 ub_dir_close(&d);
 return removed;
}
