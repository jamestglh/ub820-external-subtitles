/* The external_subtitles module (features/subtitles/module.c) included whole, with only its OS and device transport
 * mocked: shared by subtitle_startup_test.c (the memory, sync, encodings and style parts) and initial_on_test.c
 * (Initial On, the start-up hint, the disc identity, the preference baseline). A test defines its own main. */
#ifndef UB_TEST_MODULE_FIXTURE_H
#define UB_TEST_MODULE_FIXTURE_H
#define _GNU_SOURCE
#define UB_HOST_TEST 1
/* The module's few files (the mount table fixture) go through the real file system here. */
#define UB_SUB_TEST_PREFIX "/tmp/ub820-startup-test."
#define UB_SUB_MOUNTS UB_SUB_TEST_PREFIX "mounts"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <assert.h>
#include "platform/supervisor/ub.h"
#include "features/subtitles/model/subtitle_ops.h"   /* UB_ENC_* (the encodings memory) */
static int loaded_value,style_result,style_calls,on_writes,gate_writes,gate_fail,load_events,maps_done;
static int child_running,child_status,killed;
/* the module's clock for Initial On's evidence window (UB_ION_NOW) */
static unsigned long long fake_now_ms=1000000;
#define UB_ION_NOW() fake_now_ms
/* the play_dat bytes a read returns (the native menu's choices; engage only reads it) */
static unsigned char dat_bytes[8];
static int dat_open_error;
static unsigned char last_dat[8];
static int is_record(const char *path){return !strncmp(path,UB_SUB_TEST_PREFIX,strlen(UB_SUB_TEST_PREFIX));}
static int test_open(const char *path,int flags,...){
 if(is_record(path)){va_list a;va_start(a,flags);int mode=(flags&O_CREAT)?va_arg(a,int):0;va_end(a);return open(path,flags,mode);}
 if(!strncmp(path,"/proc/",6)&&strlen(path)>4&&!strcmp(path+strlen(path)-4,"/mem"))return 101;   /* any incarnation's memory */
 if(!strcmp(path,"/proc/42/maps")){maps_done=0;return 102;}
 if(!strcmp(path,"/tmp/apl_play3dlib_play_dat.dat")){if(dat_open_error&&!(flags&(O_WRONLY|O_RDWR))){errno=dat_open_error;return -1;}return 105;}
 return -1;
}
static ssize_t test_read(int fd,void *buf,size_t size){
 if(fd<100)return read(fd,buf,size); /* a real record file */
 if(fd==102){const char *maps="293a0000-293d8000 r-xp 00000000 00:01 1 /known/libtiwin.so.0.0.0\n";if(maps_done)return 0;maps_done=1;assert(size>strlen(maps));memcpy(buf,maps,strlen(maps));return strlen(maps);}
 if(fd==105){assert(size==8);memcpy(buf,dat_bytes,8);return size;}
 return -1;
}
/* a test's interleaving at the loaded byte's read (the controller wrote play_dat and set loaded meanwhile) */
static void (*on_loaded_read)(void);
static ssize_t test_pread(int fd,void *buf,size_t size,off_t offset){assert(fd==101 && offset==0x434e8 && size==1);if(on_loaded_read)on_loaded_read();*(unsigned char *)buf=loaded_value;return 1;}
static ssize_t test_write(int fd,const void *buf,size_t size){
 if(fd<100)return write(fd,buf,size);
 if(fd==105){on_writes++;if(size==8)memcpy(last_dat,buf,8);return size;}
 abort();
}
static ssize_t test_pwrite(int fd,const void *buf,size_t size,off_t offset){(void)buf;assert(fd==101 && size==4 && offset==0x43504);if(gate_fail)return -1;gate_writes++;return size;}
static int test_close(int fd){return fd<100?close(fd):0;}
static int test_rename(const char *from,const char *to){
 assert(is_record(from)&&is_record(to));return rename(from,to);
}
static int test_unlink(const char *path){if(is_record(path))return unlink(path);return 0;}
static int fork_failed;
static pid_t test_fork(void){load_events++;return fork_failed?-1:123;}
/* ...and never wait for evtSend: only nonblocking reaping. */
static pid_t test_waitpid(pid_t pid,int *status,int flags){
 assert(pid==123&&flags==WNOHANG);if(child_running)return 0;*status=child_status;return pid;
}
static int test_kill(pid_t pid,int sig){if(pid==123){assert(sig==SIGKILL);killed++;return 0;}return kill(pid,sig);}
/* engage's loop and its store domains (SUBMEM, ENCODINGS), the SYSTEM owner and CONFIG's stage */
#include "tests/platform/supervisor/engage_fakes.h"
#define open test_open
#define read test_read
#define pread test_pread
#define write test_write
#define pwrite test_pwrite
#define close test_close
#define rename test_rename
#define unlink test_unlink
#define fork test_fork
#define waitpid test_waitpid
#define kill test_kill
#include "features/subtitles/module.c"
#undef open
#undef read
#undef pread
#undef write
#undef pwrite
#undef close
#undef rename
#undef unlink
#undef fork
#undef waitpid
#undef kill
int ub_hash_file(const char *path,char result[65]){assert(!strcmp(path,"/known/libtiwin.so.0.0.0"));strcpy(result,"6d2216fcd15814defdfc2357ddb5b517bf85398d26d1f530d61bed22087994bf");return 0;}
int ub_patch_code(int pid,const struct ub_code_patch *patches,unsigned count){(void)patches;assert(pid==42 && count==6);style_calls++;return style_result;}
const char *ub_patch_stage(void){return "test";}
/* the log as text (the newest lines last; cleared by the test that reads it) */
static char test_log[8192];
void ub_log(const char *module,int level,const char *format,...){
 va_list ap;size_t n=strlen(test_log);(void)module;(void)level;
 if(n>sizeof test_log-512){memset(test_log,0,sizeof test_log);n=0;}
 va_start(ap,format);vsnprintf(test_log+n,sizeof test_log-n-1,format,ap);va_end(ap);
 n=strlen(test_log);test_log[n]='\n';test_log[n+1]=0;
}
/* The stick's files as the store hands them over: a view of a domain (its file, this run's changes
 * laid on top by the owner), its freeze and compose for a flush, and the settlement of that flush. */
static void dom_view(uint8_t domain,const char *text){
 struct ub_store_event ev;memset(&ev,0,sizeof ev);
 ev.kind=UB_STORE_EV_DOMAIN_VIEWED;ev.domain=domain;ev.source=text?UB_STORE_SRC_TARGET:UB_STORE_SRC_ABSENT;ev.verified=1;
 ev.u.view.media_gen=1;ev.u.view.bytes=(const uint8_t *)text;ev.u.view.n=text?(uint32_t)strlen(text):0;
 fx_domain_event(domain,&ev);
}
static void dom_settle(uint8_t domain,uint32_t mark,int saved,int reason){
 struct ub_store_event ev;memset(&ev,0,sizeof ev);
 ev.kind=UB_STORE_EV_DOMAIN_SETTLED;ev.domain=domain;ev.u.settled.mark=mark;ev.u.settled.saved=saved;ev.u.settled.reason=reason;ev.u.settled.media_gen=saved==UB_STORE_SAVED?1:0;
 fx_domain_event(domain,&ev);
}
/* a flush: freeze, then compose over base (0: no file on the stick); the composed text in out; compose's answer */
static char composed[96*1024];
static uint32_t dom_flush(uint8_t domain,const char *base,int *rc){
 uint32_t mark=fx.dom[domain]->freeze(0),used=0;
 *rc=fx.dom[domain]->compose(0,mark,(const uint8_t *)(base?base:""),base?(uint32_t)strlen(base):0u,base?UB_STORE_SRC_TARGET:UB_STORE_SRC_ABSENT,
                             (uint8_t *)composed,sizeof composed-1,&used);
 composed[*rc>=0?used:0]=0;
 return mark;
}
static void keep(char *dst,size_t cap){size_t n=strlen(composed);assert(n<cap);memcpy(dst,composed,n+1);}
/* bdplay's facts as the store admits them (the header checked, then admit_check, the bus admits, then
 * admit_apply in the same handler): 0 and the units it staged with their revisions in cover (*n), else the owner's
 * refusal (enum ub_store_refuse; nothing applied). */
static int admit(uint8_t domain,const uint8_t *delta,uint16_t len,struct ub_store_cover cover[UB_STORE_COVER_MAX],unsigned *n){
 const struct ub_store_domain *d=fx.dom[domain];int rc;
 assert(d&&d->admit_check&&d->admit_apply&&d->covered);
 if((rc=d->admit_check(d->user,delta,len,0)))return rc;
 memset(cover,0,UB_STORE_COVER_MAX*sizeof *cover);
 *n=d->admit_apply(d->user,cover);
 assert(*n>=1&&*n<=UB_STORE_COVER_MAX);
 return 0;
}
/* a SUBMEM delta: the disc (0 none), the set and its fields */
static int admit_submem(const char *disc,uint32_t set,unsigned kind,int display,int32_t ms,const char *file,const char *dir,
                        struct ub_store_cover cover[UB_STORE_COVER_MAX],unsigned *n){
 struct ub_submem_delta d;uint8_t o[UB_SUBMEM_DELTA_BYTES];
 memset(&d,0,sizeof d);
 if(disc)snprintf(d.disc_id,sizeof d.disc_id,"%s",disc);
 d.set=set;d.kind=(uint8_t)kind;d.display=(int8_t)display;d.sync_ms=ms;
 if(file)snprintf(d.file,sizeof d.file,"%s",file);
 if(dir)snprintf(d.last_dir,sizeof d.last_dir,"%s",dir);
 ub_submem_delta_put(o,&d);
 return admit(UB_STORE_D_SUBMEM,o,sizeof o,cover,n);
}
static int fact_sel(const char *disc,unsigned kind,const char *file,const char *dir){
 struct ub_store_cover c[UB_STORE_COVER_MAX];unsigned n;
 return admit_submem(disc,UB_SUBMEM_SEL|(dir?UB_SUBMEM_LAST_DIR:0),kind,0,0,file,dir,c,&n);
}
static int fact_display(const char *disc,int on){struct ub_store_cover c[UB_STORE_COVER_MAX];unsigned n;return admit_submem(disc,UB_SUBMEM_DISPLAY,0,on,0,0,0,c,&n);}
static int fact_sync(const char *disc,const char *file,int32_t ms){struct ub_store_cover c[UB_STORE_COVER_MAX];unsigned n;return admit_submem(disc,UB_SUBMEM_SYNC,0,0,ms,file,0,c,&n);}
static int fact_enc(const unsigned char key[32],uint32_t enc,uint32_t flags,struct ub_store_cover cover[UB_STORE_COVER_MAX]){
 struct ub_enc_delta d;uint8_t o[UB_ENC_DELTA_BYTES];unsigned n;
 memcpy(d.key,key,32);d.enc=enc;d.flags=flags;ub_enc_delta_put(o,&d);
 return admit(UB_STORE_D_ENCODINGS,o,sizeof o,cover,&n);
}
/* STORE_GET(ENCODINGS, key) as the store asks the owner: the encoding, -2 none, -1 refused */
static int lookup_enc(const unsigned char key[32],int current){
 uint8_t out[8];const struct ub_store_domain *d=fx.dom[UB_STORE_D_ENCODINGS];int n=d->lookup(d->user,key,32,current,out,sizeof out);
 if(n<0)return -1;
 if(!n)return -2;
 assert(n==4);return (int)ub_bus_get32(out);
}
static unsigned changes(uint8_t domain){return fx.changed_dom[domain];}
static int text_of(const char *path,char *out,size_t cap){FILE *f=fopen(path,"rb");size_t n;if(!f)return -1;n=fread(out,1,cap-1,f);fclose(f);out[n]=0;return 0;}
/* Most cases have no disc, so the disc memory stays inactive. A disc is "inserted" through the mount table
 * fixture (UB_SUB_MOUNTS) and the stubs: disc_insert(0) ejects (the 1 s step sees the table without it). */
static const char *disc_stub;static int disc_lookups,disc_ids;
int ub_disc_root(char *out,size_t size){disc_lookups++;if(!disc_stub)return 0;snprintf(out,size,"/mnt/odd");return 1;}
int ub_disc_id(const char *root,char id[33]){assert(disc_stub&&!strcmp(root,"/mnt/odd"));disc_ids++;memcpy(id,disc_stub,33);return 0;}
static void mounts_write(const char *text){FILE *f=fopen(UB_SUB_MOUNTS,"w");assert(f);fputs(text,f);assert(!fclose(f));}
static void disc_insert(const char *id){
 mounts_write("");disc_stub=0;disc_cache_step();   /* the tray open: no disc in the table */
 if(!id)return;
 disc_stub=id;mounts_write("/dev/sr0 /mnt/odd udf ro,relatime 0 0\n");
}
/* Retain the actual parts descriptor for its lifecycle-policy assertion.
 * Its unrelated row/translation callbacks must not run in this fixture. */
const struct ub_payload ub_payload_external_subtitles_precision_source={0};
const struct ub_payload ub_payload_external_subtitles_engine={0};
const struct ub_payload ub_payload_external_subtitles_native_text={0};
/* the TEXT engine library (generated/libraries.c) */
const unsigned char ub_library_subtext[1]={0};
const size_t ub_library_subtext_size=1;
const char ub_library_subtext_sha256[]="";
const char ub_library_subtext_file[]="libubsubtext-test.so";
/* The plan side (engine_plan) is covered by premain_helper_test/plan_test. */
int ub_mem_read(int pid,uint32_t address,void *buffer,size_t length){(void)pid;(void)address;(void)buffer;(void)length;abort();}
int ub_mem_write(int pid,uint32_t address,const void *buffer,size_t length){(void)pid;(void)address;(void)buffer;(void)length;abort();}
void ub_changed(struct ub_part *part){(void)part;abort();}
uint32_t ub_map_base(int pid,const char *suffix,char *path,size_t size){(void)pid;(void)suffix;(void)path;(void)size;abort();}
int ub_settled(const char *process){(void)process;abort();}
const struct ub_payload_variant *ub_payload_variant(const struct ub_payload *payload,const char *sha){(void)payload;(void)sha;abort();}
int ub_install_payload(int pid,const struct ub_payload *payload){(void)pid;(void)payload;abort();}
const char *ub_install_stage(void){abort();}
static struct ub_target target(void){struct ub_target value={0};value.pid=42;return value;}
#endif
