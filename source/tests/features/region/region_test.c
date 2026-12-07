/* Host test of the region module's disc parsers on synthetic discs. */
#ifndef UB_BD_RAM_DIR
#define UB_BD_RAM_DIR UB_TEST_DIR "/region-ram"
#endif
#define UB_REGION_MOUNTS UB_TEST_DIR "/mounts"
#define UB_REGION_WATCHER_KILL_MS 300ull   /* SIGKILL deadline, short for the test */
#include <unistd.h>
#include <sys/stat.h>
/* The watcher's parent check sees the reaper when fake_reaper is set. */
static int fake_reaper;
static pid_t test_getppid(void){return fake_reaper?1:getppid();}
#define getppid test_getppid
/* The watcher scans /proc for every new process and keeps WATCH_YOUNG (32) of
 * them under watch. On a machine where other test runs start processes (a
 * runner without a PID namespace, other suites at the same time), those filled
 * the slots and the fake apl_bdv was sometimes never watched. As in log_test:
 * the real /proc scanner, listing only this test executable's processes. */
struct ub_dir;
static const char *isolated_proc_next(struct ub_dir *d);
#define ub_dir_next isolated_proc_next
/* A signal during a read: the module's next eintr_left reads fail with EINTR, each one noting whether its
 * descriptor is close-on-exec (eintr_cloexec); every other read is the real one. */
#include <fcntl.h>
#include <errno.h>
static int eintr_left,eintr_cloexec=-1;
static ssize_t eintr_read(int fd,void *b,size_t n){
 if(eintr_left>0){eintr_left--;eintr_cloexec=(fcntl(fd,F_GETFD)&FD_CLOEXEC)!=0;errno=EINTR;return -1;}
 return read(fd,b,n);
}
#define read(fd,b,n) eintr_read(fd,b,n)
#include "features/region/module.c"
#undef read
#undef ub_dir_next
#undef getppid
extern const char *ub_dir_next(struct ub_dir *d);
static const char *isolated_proc_next(struct ub_dir *d){
 struct stat root,here,self,other;const char *entry;char path[80];
 if(stat("/proc",&root)||fstat(d->fd,&here)||root.st_dev!=here.st_dev||root.st_ino!=here.st_ino)return ub_dir_next(d);
 if(stat("/proc/self/exe",&self))return 0;
 while((entry=ub_dir_next(d))){
  int pid=atoi(entry);if(pid<=0)continue;
  snprintf(path,sizeof path,"/proc/%d/exe",pid);
  if(!stat(path,&other)&&self.st_dev==other.st_dev&&self.st_ino==other.st_ino)return entry;
 }
 return 0;
}
/* A choice as SYS_SET_OPTION brings it (platform/supervisor/system.c): the word as its value, the
 * module's check, then applied and staged, then the module's set and its pass.
 * The legacy "set <word> <seq>" texts of these cases name the choice. 0 admitted, else the refusal
 * (-1 busy). */
static const char *menu_text;
static int sys_set(const struct ub_option *o,const char *word){
 uint32_t retry=0;int v=-1,rc;
 for(int i=0;o->names[i];i++)if(!strcmp(o->names[i],word))v=o->min+i;
 if(v<0)return UB_SYS_R_VALUE;
 if((rc=check(o,v,&retry)))return rc;
 ub_config_stage(o,v,UB_STORE_NOW,ub_sys_option_chg(o->bus)+1u);
 set(o,v,ub_sys_option_chg(o->bus)+1u);
 pass(&ub_module_region);
 /* the follow-up goes on in later passes while the previous watcher ends (bounded, 5 s) */
 for(int i=0;i<500&&bd_followup&&watcher_pid>0;i++){usleep(10000);pass(&ub_module_region);}
 return 0;
}
static int menu_rc;
/* The watcher ended as the module's later passes end it (bounded, 5 s): the cases' own wait. */
static void watcher_stop_wait(void){for(int i=0;i<500&&!watcher_stop();i++)usleep(10000);}
static void menu_set(const char *text){menu_text=text;}
static void menu_choice(const struct ub_option *o){char word[16];unsigned seq;if(menu_text&&sscanf(menu_text,"set %15s %u",word,&seq)==2)menu_rc=sys_set(o,word);menu_text=0;}
static void menu_request(void){menu_choice(&options[0]);}
static void dvd_request(const char *text){menu_text=text;menu_choice(&options[2]);}
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>

static int failures;
/* Host tests never install ARM payloads. Use a tiny explicit asset fixture
 * when exercising atomic configuration publication instead of an ARM DSO. */
const struct ub_payload ub_payload_native_events_launch={0};
const struct ub_payload ub_payload_native_events_mgr_launch={0};
const unsigned char ub_asset_native_events_premain[]={'x'};
const size_t ub_asset_native_events_premain_size=1;
const char ub_asset_native_events_premain_sha256[]="2d711642b726b04401627ca9fbac32f5c8530fb1903cc4db02258717921a4881";
const struct ub_patch_set ub_patches_region_bd_source={0};
/* dvd_patches.json as build.py generates it (bytes of its 1.82 variant; the
 * manifest's sites are verified against both firmware at build time). */
static const unsigned char dvd_gate_expected[]={0x02,0xd4},dvd_gate_free[]={0x02,0xe0};
static const unsigned char *const dvd_gate_choices[]={dvd_gate_free,dvd_gate_expected};
static const char *const dvd_gate_names[]={"free","stock"};
static const unsigned char dvd_src_expected[]={0x1f,0x48,0x00,0x22};
static const unsigned char dvd_src[8][4]={{1,0x20,0x70,0x47},{2,0x20,0x70,0x47},{4,0x20,0x70,0x47},{8,0x20,0x70,0x47},{0x10,0x20,0x70,0x47},{0x20,0x20,0x70,0x47},{0x40,0x20,0x70,0x47},{0x80,0x20,0x70,0x47}};
static const unsigned char *const dvd_src_choices[]={dvd_src[0],dvd_src[1],dvd_src[2],dvd_src[3],dvd_src[4],dvd_src[5],dvd_src[6],dvd_src[7],dvd_src_expected};
static const char *const dvd_src_names[]={"1","2","3","4","5","6","7","8","stock"};
static const struct ub_patch_site dvd_sites[]={{"gate",0x2a38a704,2,dvd_gate_expected,dvd_gate_names,dvd_gate_choices,2},{"source",0x2a3748f4,4,dvd_src_expected,dvd_src_names,dvd_src_choices,9}};
static char dvd_test_navi_sha[65]="a7692f0fa0e7e3dfb3cd90c69a7e9120204ab2c9b55ae3eea9b22e6425b6fbc3";
static const struct ub_patch_variant dvd_variants[]={{"1.82",DVDV_SHA256,dvd_sites,2,"/usr/dtvrec/lib/libnavi_api.so",dvd_test_navi_sha}};
const struct ub_patch_set ub_patches_region_dvd={"region_dvd","apl_meda_dvdv",dvd_variants,1};
#define CHECK(c) do{if(!(c)){printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#c);failures++;}}while(0)
struct ub_module *const ub_modules[]={&ub_module_region,0};
/* config.c saves menu choices; on the host the stick is not involved */
const char *ub_stick_error(int code){(void)code;return "test";}

static void put(const char *path,const unsigned char *data,size_t n){FILE *f=fopen(path,"wb");fwrite(data,1,n,f);fclose(f);}
static void be32w(unsigned char *b,uint32_t v){b[0]=(unsigned char)(v>>24);b[1]=(unsigned char)(v>>16);b[2]=(unsigned char)(v>>8);b[3]=(unsigned char)v;}
static char *log_text(void){
 static char buf[16384];FILE *f=fopen(UB_LOG_FILE,"r");size_t n=f?fread(buf,1,sizeof buf-1,f):0;
 if(f)fclose(f);
 buf[n]=0;return buf;
}

static void read_text(const char *path,char *buf,size_t cap){
 FILE *f=fopen(path,"r");size_t n=f?fread(buf,1,cap-1,f):0;if(f)fclose(f);buf[n]=0;
 if(strstr(path,".cfg"))return;
 char *state=strstr(buf,"\nSTATE ");unsigned sec,ns,retry;int end=0;
 CHECK(state&&sscanf(state,"\nSTATE %u %u %u%n",&sec,&ns,&retry,&end)==3&&
       (sec||ns)&&ns<1000000000u&&retry<=1u&&!strcmp(state+end,"\n"));
 if(state)state[1]=0;
}
static void test_bd_launch_ownership(void){
 struct ub_part part={0};struct ub_bd_launch_config c;int fd,saved=bd_region;unsigned saved_ok=bdv_file.ok;
 bd_region=BD_A;bdv_file.ok=1;bd_launch_armed=0;bd_launch_part=&part;
 part.target.verified=1;part.target.pid=getpid();part.target.installed=0;
 CHECK(!bd_launch_publish());CHECK(bd_launch_ready);
 fd=open(UB_BD_LAUNCH_CONFIG,O_RDONLY);CHECK(fd>=0);if(fd>=0){CHECK(read(fd,&c,sizeof c)==sizeof c);close(fd);CHECK(c.policy==1&&c.magic==UB_BD_LAUNCH_MAGIC);}
 /* A pending hook already excludes the legacy source writer. */
 watcher_start();CHECK(!watcher_pid);
 CHECK(!part.target.retry&&!watcher_pid);
 part.target.installed=1;launch_step(&part,&part.target);CHECK(bd_launch_armed&&!watcher_pid);
 /* Make atomic policy publication fail. It must not leave an old choice,
  * and must not introduce a second source writer beside the existing hook. */
 unlink(UB_BD_LAUNCH_CONFIG);CHECK(!mkdir(UB_BD_LAUNCH_CONFIG,0700));
 CHECK(bd_launch_publish()<0&&!bd_launch_ready);watcher_start();CHECK(!watcher_pid);
 CHECK(!rmdir(UB_BD_LAUNCH_CONFIG));
 menu_set("set A 301\n");menu_request();CHECK(bd_region==BD_A&&bd_launch_ready); /* same-choice retry */
 launch_step(&part,&part.target);CHECK(bd_launch_armed&&!watcher_pid);
 bd_launch_part=0;bd_launch_armed=bd_launch_ready=0;bdv_file.ok=(int)saved_ok;bd_region=saved;
}
/* Same-boot helper restart: apl_medm still holds the previous run's launcher
 * (its hook sites are already changed). That hook may still start apl_bdv
 * with the pre-main loader, so the source watcher must stay off. */
static void test_resident_launcher(void){
 struct ub_part part={0};int saved=bd_region;unsigned saved_ok=bdv_file.ok;
 bd_region=BD_A;bdv_file.ok=1;bd_launch_armed=0;bd_launch_part=&part;
 part.target.verified=1;part.target.pid=getpid();part.target.failed=1;part.target.changed_code=1;
 watcher_start();CHECK(!watcher_pid);
 CHECK(strstr(log_text(),"already has changed launcher code; BD source watcher not started"));
 /* A genuine verification/installation failure keeps the best-effort watcher. */
 part.target.changed_code=0;watcher_start();CHECK(watcher_pid>0);watcher_stop_wait();CHECK(!watcher_pid);
 bd_launch_part=0;bdv_file.ok=(int)saved_ok;bd_region=saved;
}
/* A new apl_meda_dvdv maps libnavi_api.so before its pre-main constructor
 * publishes the EV wait receipt. The guard's first stops are refused; it must
 * keep polling within its window instead of leaving the region to the 1 s loop. */
/* The UB820 Helper menu: status for the menu, a choice applied and saved to
 * the CONFIG domain, invalid choices refused (SYS_SET_OPTION through the module's check and set). */
static void test_menu(void){
 int saved_region=bd_region;
 bd_auto=1;bd_region=BD_AUTO;bd_present=0;bd_player=0;decision_mode=0;
 
 /* a BD with the player's region known: auto keeps B */
 bd_present=1;bd_player=2;decision_mode='K';
 
 menu_set("set A 5\n");menu_request();
 CHECK(bd_region==BD_A&&!menu_rc);
  /* this disc keeps its decision */
 CHECK(strstr(log_text(),"Blu-ray region chosen in the menu: A; it applies from the next disc on"));
 menu_set("set Z 6\n");menu_request();
 CHECK(bd_region==BD_A);
 /* without bd_auto, auto is refused and not saved */
 bd_auto=0;menu_set("set auto 8\n");menu_request();CHECK(bd_region==BD_A);
 bd_auto=1;
 menu_set("set stock 7\n");menu_request();CHECK(bd_region==BD_STOCK);
 /* the next disc follows the new choice */
 bd_region=BD_A;decide_bd(0,1);CHECK(decision_mode=='F'&&decision_value==1);
 decision_mode=0;bd_present=0;bd_region=saved_region;
}

/* DVD region: the gate and region source in a copy of libnavi's layout (a
 * buffer below 4 GB in this process, written through /proc/self/mem like
 * apl_meda_dvdv's), and the DVD menu files. */
/* The plan's DVD units: a builder with apl_meda_dvdv's identity, the units
 * dvd_plan adds, and their sites as the loader reads them. */
static int dvd_units(struct ub_plan_view *v,unsigned char *buf,size_t cap){
 struct ub_plan_builder b;struct ub_plan_identity id={1,2,3};size_t n;
 if(ub_plan_begin(&b,DVDV_SHA256,id,0,UB_PLAN_SHIELD_UFS,1)||dvd_plan(0,&b,DVDV_SHA256)!=1)return -1;
 n=ub_plan_finish(&b,buf,cap);
 return n&&!ub_plan_validate(v,buf,n)?(int)v->h->unit_count:-1;
}
static int dvd_site(const struct ub_plan_view *v,unsigned unit,unsigned site,const unsigned char *bytes){
 const struct ub_plan_unit *u=ub_plan_unit_at(v,unit);const struct ub_plan_patch *p=ub_plan_patches(v,u)+site;
 return p->module==1&&!memcmp(v->raw+p->replacement_offset,bytes,p->length);
}
static void test_dvd(void){
 static unsigned char buf[64*1024] __attribute__((aligned(8)));struct ub_plan_view v;char ifo[300];
 int saved=dvd_region;__typeof__(navi_file) saved_navi=navi_file;char saved_sha[65];
 memcpy(saved_sha,navi_sha,sizeof saved_sha);
 navi_file.dev=7;navi_file.ino=8;navi_file.size=0x5a000;navi_file.ok=1;memcpy(navi_sha,dvd_test_navi_sha,65);
 dvd_player=2;dvd_allowed=0;dvd_decision.ok=0;
 /* stock: no unit, nothing changes in the child */
 dvd_region=DVD_STOCK;CHECK(dvd_units(&v,buf,sizeof buf)==0);
 /* free: the gate only, in libnavi_api.so by its identity */
 dvd_region=DVD_FREE;CHECK(dvd_units(&v,buf,sizeof buf)==1);
 CHECK(v.h->module_count==2&&ub_plan_module_at(&v,1)->id.ino==8&&!ub_plan_module_at(&v,1)->flags);
 CHECK(dvd_site(&v,0,0,dvd_gate_free)&&dvd_site(&v,0,1,dvd_src_expected));
 /* region 1: the source returns mask 1 (movs r0,#1; bx lr); region 3: mask 4 */
 dvd_region=DVD_R1;CHECK(dvd_units(&v,buf,sizeof buf)==1&&dvd_site(&v,0,0,dvd_gate_free)&&dvd_site(&v,0,1,dvd_src[0]));
 dvd_region=3;CHECK(dvd_units(&v,buf,sizeof buf)==1&&dvd_site(&v,0,1,dvd_src[2]));
 /* auto: a disc for regions 1 and 4 on a region 2 player gets region 1, in
  * its own unit guarded by that disc's VIDEO_TS.IFO; the gate unit has none */
 snprintf(ifo,sizeof ifo,"%s/dvdauto",UB_TEST_DIR);mkdir(ifo,0755);snprintf(ifo,sizeof ifo,"%s/dvdauto/VIDEO_TS",UB_TEST_DIR);mkdir(ifo,0755);
 snprintf(ifo,sizeof ifo,"%s/dvdauto/VIDEO_TS/VIDEO_TS.IFO",UB_TEST_DIR);put(ifo,(const unsigned char *)"DVDVIDEO-VMG",12);
 {struct disc_state saved_roots[DISC_ROOTS];unsigned saved_count=disc_count;memcpy(saved_roots,disc_roots,sizeof saved_roots);
 memset(disc_roots,0,sizeof disc_roots);strcpy(disc_roots[0].path,UB_TEST_DIR "/dvdauto");disc_roots[0].seen=1;disc_count=1; /* one DVD mounted */
 dvd_ifo(UB_TEST_DIR "/dvdauto");          /* the IFO read (a stub: not a VMG), its identity recorded */
 dvd_region=DVD_AUTO;dvd_allowed=0x09;CHECK(dvd_mask()==1);
 dvd_decision_files(UB_TEST_DIR "/dvdauto");CHECK(dvd_decision.ok&&!strcmp(dvd_decision.path,ifo));
 CHECK(dvd_units(&v,buf,sizeof buf)==2);
 if(v.h&&v.h->unit_count==2){
  CHECK(!ub_plan_unit_at(&v,0)->guard_count&&dvd_site(&v,0,0,dvd_gate_free)&&dvd_site(&v,0,1,dvd_src_expected));
  CHECK(ub_plan_unit_at(&v,1)->guard_count==1&&dvd_site(&v,1,0,dvd_gate_expected)&&dvd_site(&v,1,1,dvd_src[0]));
  {char want[65],got[65];ub_hash_bytes("DVDVIDEO-VMG",12,want);const unsigned char *d=ub_plan_guard_digest(&v,ub_plan_unit_at(&v,1),0);
   for(int i=0;i<32;i++)snprintf(got+2*i,3,"%02x",d[i]);
   CHECK((ub_plan_unit_at(&v,1)->flags&UB_UNIT_GUARD_DIGESTS)&&!strcmp(got,want));} /* the content read */
  {const struct ub_plan_guard *g=ub_plan_guards(&v,ub_plan_unit_at(&v,1));CHECK(g->path_length==strlen(ifo)&&!memcmp(v.raw+g->path_offset,ifo,g->path_length));}}
 /* two DVDs mounted: which one a child plays is unknown, the gate alone */
 strcpy(disc_roots[1].path,"/mnt/other");disc_roots[1].seen=3;disc_count=2;CHECK(dvd_units(&v,buf,sizeof buf)==1);disc_count=1;
 /* the IFO replaced after it was read: its identity no longer names that read, no decision file */
 put(ifo,(const unsigned char *)"DVDVIDEO-VMG-replaced",21);dvd_decision_files(UB_TEST_DIR "/dvdauto");CHECK(!dvd_decision.ok);
 CHECK(dvd_units(&v,buf,sizeof buf)==1);
 dvd_ifo(UB_TEST_DIR "/dvdauto");dvd_allowed=0x09;dvd_decision_files(UB_TEST_DIR "/dvdauto");CHECK(dvd_decision.ok);
 /* reread with the same metadata but other bytes: the digest is that of the latest read */
 {struct stat before;struct timespec times[2];char want[65];CHECK(!stat(ifo,&before));
  put(ifo,(const unsigned char *)"DVDVIDEO-VMG-replaceD",21);times[0]=before.st_atim;times[1]=before.st_mtim;CHECK(!utimensat(AT_FDCWD,ifo,times,0));
  dvd_ifo(UB_TEST_DIR "/dvdauto");dvd_allowed=0x09;dvd_decision_files(UB_TEST_DIR "/dvdauto");
  ub_hash_bytes("DVDVIDEO-VMG-replaceD",21,want);CHECK(dvd_decision.ok&&!strcmp(dvd_decision.sha,want));}
 memcpy(disc_roots,saved_roots,sizeof saved_roots);disc_count=saved_count;}
 /* a disc that allows the player's region: the gate alone */
 dvd_allowed=0x02;CHECK(dvd_mask()==0&&dvd_units(&v,buf,sizeof buf)==1);
 /* no decision file: no source unit either */
 dvd_allowed=0x09;dvd_decision.ok=0;CHECK(dvd_units(&v,buf,sizeof buf)==1);
 /* another libnavi_api.so than the variant pins: no unit at all */
 dvd_region=DVD_FREE;navi_sha[0]^=1;CHECK(dvd_units(&v,buf,sizeof buf)==0);navi_sha[0]^=1;
 navi_file.ok=0;CHECK(dvd_units(&v,buf,sizeof buf)==0);navi_file.ok=1;
 unlink(ifo);
 /* a running apl_meda_dvdv (this test's child with a file named
  * libnavi_api.so): its code is only read; a choice during the disc sets
  * SPRM20 as data (no stop), the code waits for the next disc */
 {const size_t size=0x80000;char navi[256];struct ub_part part;struct ub_target t;pid_t child;int pipefd[2];char c;
  snprintf(navi,sizeof navi,"%s",UB_TEST_DIR "/libnavi_api.so");
  {unsigned char *image=calloc(1,size);CHECK(image!=0);if(!image)return;
   memcpy(image+(NAVI_GATE-NAVI_LINK_BASE),dvd_gate_expected,2);memcpy(image+(NAVI_REGION_SOURCE-NAVI_LINK_BASE),dvd_src_expected,4);
   image[NAVI_SPRM20-NAVI_LINK_BASE]=2;put(navi,image,size);free(image);}
  CHECK(!pipe(pipefd));
  child=fork();CHECK(child>=0);if(child<0)return;
  if(!child){
   int fd=open(navi,O_RDONLY);if(fd<0)_exit(110);
   if(mmap(0,size,PROT_READ|PROT_EXEC,MAP_PRIVATE|MAP_32BIT,fd,0)==MAP_FAILED)_exit(111);
   close(fd);prctl(PR_SET_PTRACER,PR_SET_PTRACER_ANY);close(pipefd[0]);if(write(pipefd[1],"r",1)!=1)_exit(112);
   for(;;)pause();
  }
  close(pipefd[1]);CHECK(read(pipefd[0],&c,1)==1);close(pipefd[0]);
  memset(&part,0,sizeof part);memset(&t,0,sizeof t);t.pid=child;
  {/* the fixture library is not the real one: the hash check is the step's own */
   char path[600];uint32_t base=ub_map_base(child,"/libnavi_api.so",path,sizeof path);CHECK(base!=0);
   t.state[2]=1;dvd_region=DVD_STOCK;dvd_player=0;
   dvd_step(&part,&t);CHECK(dvd_player==2&&t.state[4]==1);   /* read: the player's own region */
   CHECK(strstr(log_text(),"gate stock, region source the drive's (stock)"));
   dvd_region=3;dvd_step(&part,&t);
   {uint16_t sprm;unsigned char gate[2],src[4];
    CHECK(!ub_mem_read(child,base+(NAVI_SPRM20-NAVI_LINK_BASE),&sprm,2)&&sprm==4);
    CHECK(!ub_mem_read(child,base+(NAVI_GATE-NAVI_LINK_BASE),gate,2)&&!memcmp(gate,dvd_gate_expected,2));
    CHECK(!ub_mem_read(child,base+(NAVI_REGION_SOURCE-NAVI_LINK_BASE),src,4)&&!memcmp(src,dvd_src_expected,4));}
   CHECK(strstr(log_text(),"SPRM20 set for no region error, region 3; the code follows from the next disc"));
   /* the next ticks: our own value is not learned as the drive's region */
   dvd_step(&part,&t);dvd_step(&part,&t);CHECK(dvd_player==2);
   /* back to stock during the disc: the drive's region again */
   dvd_region=DVD_STOCK;dvd_step(&part,&t);
   {uint16_t sprm;CHECK(!ub_mem_read(child,base+(NAVI_SPRM20-NAVI_LINK_BASE),&sprm,2)&&sprm==2);}
   /* auto during the disc: nothing live (its decision may be another disc's) */
   dvd_region=DVD_AUTO;dvd_allowed=0x01;dvd_step(&part,&t);
   {uint16_t sprm;CHECK(!ub_mem_read(child,base+(NAVI_SPRM20-NAVI_LINK_BASE),&sprm,2)&&sprm==2);}
   dvd_allowed=0;
   /* SPRM20 still 0 (not initialized): the choice is applied once it is */
   {uint16_t zero=0,two=2,sprm;struct ub_target t2;memset(&t2,0,sizeof t2);t2.pid=child;t2.state[2]=1;
    CHECK(!ub_mem_write(child,base+(NAVI_SPRM20-NAVI_LINK_BASE),&zero,2));
    dvd_region=5;dvd_step(&part,&t2);CHECK(!ub_mem_read(child,base+(NAVI_SPRM20-NAVI_LINK_BASE),&sprm,2)&&sprm==0);
    CHECK(!ub_mem_write(child,base+(NAVI_SPRM20-NAVI_LINK_BASE),&two,2));
    dvd_step(&part,&t2);CHECK(!ub_mem_read(child,base+(NAVI_SPRM20-NAVI_LINK_BASE),&sprm,2)&&sprm==0x10);}
   CHECK(!strstr(log_text(),"STOP PID"));}
  kill(child,SIGKILL);waitpid(child,0,0);unlink(navi);
 }
 /* the menu: choice saved, status answered, unknown refused */
 
 dvd_region=DVD_STOCK;
 dvd_request("set 3 4\n");CHECK(dvd_region==3&&!menu_rc);
 dvd_request("set world 5\n");CHECK(dvd_region==3&&menu_rc==UB_SYS_R_VALUE);
 navi_file=saved_navi;memcpy(navi_sha,saved_sha,sizeof saved_sha);dvd_region=saved;dvd_allowed=0;dvd_player=0;dvd_decision.ok=0;
}

static unsigned log_count(const char *what){
 static char buf[300000];unsigned n=0;FILE *f=fopen(UB_LOG_FILE,"r");size_t got=f?fread(buf,1,sizeof buf-1,f):0;
 if(f)fclose(f);
 buf[got]=0;for(const char *q=buf;(q=strstr(q,what));q++)n++;return n;
}
static int launch_policy(void){struct ub_bd_launch_config c;int fd=open(UB_BD_LAUNCH_CONFIG,O_RDONLY),ok;if(fd<0)return -100;ok=read(fd,&c,sizeof c)==sizeof c;close(fd);return ok?c.policy:-101;}
/* The parent can end between fork and the child's first check; then both
 * getppid() reads see the reaper. The owner is taken before fork instead. */
/* ending the watcher never waits in engage's loop: SIGTERM, return at once; a watcher that
 * does not end gets SIGKILL after its deadline; a later pass reaps it and makes the start asked for
 * meanwhile, and the menu's follow-up goes on in that pass. */
static void test_watcher_stop_nonblocking(void){
 int saved=bd_region;unsigned long long t0;pid_t stubborn;int i;
 bd_region=BD_A;bd_launch_part=0;bdv_file.ok=1;
 {int ready[2];char c;CHECK(!pipe(ready));
  stubborn=fork();
  if(!stubborn){signal(SIGTERM,SIG_IGN);close(ready[0]);if(write(ready[1],"r",1)){}for(;;)pause();}
  close(ready[1]);CHECK(read(ready[0],&c,1)==1);close(ready[0]);}   /* SIGTERM ignored before the first stop */
 watcher_pid=stubborn;watcher_ending=0;
 t0=ub_now_ms();CHECK(!watcher_stop()&&watcher_ending&&watcher_pid==stubborn);CHECK(ub_now_ms()-t0<500);
 t0=ub_now_ms();watcher_start();CHECK(watcher_pid==stubborn&&watcher_wanted&&ub_now_ms()-t0<500);   /* asked for: waits for the old one */
 t0=ub_now_ms();pass(&ub_module_region);CHECK(watcher_pid==stubborn&&ub_now_ms()-t0<500);
 for(i=0;i<300&&watcher_pid==stubborn;i++){usleep(10000);t0=ub_now_ms();pass(&ub_module_region);CHECK(ub_now_ms()-t0<500);}
 CHECK(kill(stubborn,0)&&errno==ESRCH);                    /* SIGKILL after the deadline, reaped by a pass */
 CHECK(watcher_pid>0&&watcher_pid!=stubborn&&!watcher_wanted&&!watcher_ending);   /* the start asked for meanwhile */
 watcher_stop_wait();bd_region=saved;
}
static void test_watcher_owner(void){
 int saved=bd_region,status=0;pid_t r=0;unsigned i;
 bd_region=BD_A;bd_launch_part=0;bdv_file.ok=1;fake_reaper=1;
 watcher_start();fake_reaper=0;CHECK(watcher_pid>0);
 for(i=0;i<1000&&watcher_pid>0&&!(r=waitpid(watcher_pid,&status,WNOHANG));i++)usleep(10000);   /* bound 10 s */
 CHECK(r==watcher_pid&&WIFEXITED(status)&&!WEXITSTATUS(status)); /* reparented before its check: never watches */
 if(r!=watcher_pid)watcher_stop_wait();
 watcher_pid=0;bd_region=saved;
}
/* Children forked without exec (the BD watcher) must not keep the
 * helper's descriptors such as its single-instance lock: core.c refuses a
 * new helper while that lock is held. */
/* 1 when pid holds a descriptor for path (by target: freed numbers get reused). */
static int holds(pid_t pid,const char *path){
 char dir[48],link[320],target[512],canonical[1024];struct dirent *e;DIR *d;int found=0;ssize_t n;
 if(!realpath(path,canonical))return -1;
 snprintf(dir,sizeof dir,"/proc/%d/fd",(int)pid);if(!(d=opendir(dir)))return -1;
 while((e=readdir(d))){
  if(e->d_name[0]=='.')continue;
  snprintf(link,sizeof link,"%s/%s",dir,e->d_name);
  if((n=readlink(link,target,sizeof target-1))>0){target[n]=0;if(!strcmp(target,canonical))found=1;}
 }
 closedir(d);return found;
}
static void test_child_descriptors(void){
 static const char lockpath[]=UB_TEST_DIR "/instance.lock";
 char path[96],target[256];int lock=open(lockpath,O_RDWR|O_CREAT,0600);
 int saved_dvd=dvd_region,saved_bd=bd_region,saved_dvdv=dvdv_file.ok,saved_navi=navi_file.ok;
 CHECK(lock>2);CHECK(holds(getpid(),lockpath)==1);
 bd_region=BD_A;bd_launch_part=0;watcher_start();CHECK(watcher_pid>0);usleep(100000);
 CHECK(holds(watcher_pid,lockpath)==0);
 snprintf(path,sizeof path,"/proc/%d/fd/2",(int)watcher_pid);CHECK(readlink(path,target,sizeof target)>0); /* the log stays */
 watcher_stop_wait();
 close(lock);unlink(lockpath);
 dvd_region=saved_dvd;bd_region=saved_bd;dvdv_file.ok=saved_dvdv;navi_file.ok=saved_navi;
}
/* Extra UDF/ISO 9660 mounts: the previous disc state follows the full path
 * when the mount list is reordered, and a vanished root gets its eject. */
static void write_mounts(const char *a,const char *b){
 FILE *f=fopen(UB_REGION_MOUNTS,"w");if(!f)return;
 if(a)fprintf(f,"/dev/sr0 %s udf ro 0 0\n",a);
 if(b)fprintf(f,"/dev/loop0 %s iso9660 ro 0 0\n",b);
 fclose(f);
}
static void rescan_discs(void){for(unsigned i=0;i<10;i++)disc_step(0,0);} /* one mount refresh per 10 ticks */
static void test_disc_roots(const char *bd,const char *dvd){
 unsigned found;int saved=bd_region,saved_ok=bdv_file.ok;
 bdv_file.ok=0;bd_region=BD_A;bd_present=0;decide_clear();
 write_mounts(bd,dvd);rescan_discs();
 CHECK(bd_present&&decision_mode=='F');found=log_count("Blu-ray found at");
 write_mounts(dvd,bd);rescan_discs();
 CHECK(log_count("Blu-ray found at")==found);CHECK(bd_present&&decision_mode=='F'); /* no re-analysis after reordering */
 write_mounts(dvd,0);rescan_discs();
 CHECK(!bd_present&&!decision_mode); /* the BD's root vanished from the mount list */
 write_mounts(0,0);rescan_discs();
 bdv_file.ok=saved_ok;bd_region=saved;
}
/* LG3: each disc root entering or leaving the mount table is one line whatever
 * the level, /mnt/odd (listed without a mount) included; an unchanged table says nothing. */
static unsigned whole_log_count(const char *needle){
 static char buf[1<<20];FILE *f=fopen(UB_LOG_FILE,"r");size_t n=f?fread(buf,1,sizeof buf-1,f):0;unsigned k=0;
 if(f)fclose(f);
 buf[n]=0;for(const char *p=buf;(p=strstr(p,needle));p++)k++;
 return k;
}
static void test_disc_root_lines(void){
 int level=ub_log_level;unsigned odd_in,x_in,odd_out,x_out;
 memset(disc_roots,0,sizeof disc_roots);disc_count=0;ub_log_level=UB_ALWAYS;
 odd_in=whole_log_count("region: disc root /mnt/odd appeared\n");x_in=whole_log_count("region: disc root /mnt/x appeared\n");
 odd_out=whole_log_count("region: disc root /mnt/odd left the mount table\n");x_out=whole_log_count("region: disc root /mnt/x left the mount table\n");
 write_mounts("/mnt/odd","/mnt/x");disc_rescan();
 CHECK(whole_log_count("region: disc root /mnt/odd appeared\n")==odd_in+1&&whole_log_count("region: disc root /mnt/x appeared\n")==x_in+1);
 disc_rescan();
 CHECK(whole_log_count("region: disc root /mnt/odd appeared\n")==odd_in+1&&whole_log_count("region: disc root /mnt/x appeared\n")==x_in+1);
 write_mounts(0,0);disc_rescan();
 CHECK(whole_log_count("region: disc root /mnt/odd left the mount table\n")==odd_out+1&&whole_log_count("region: disc root /mnt/x left the mount table\n")==x_out+1);
 CHECK(disc_count==1&&!strcmp(disc_roots[0].path,"/mnt/odd"));   /* the built-in drive stays listed */
 disc_rescan();
 CHECK(whole_log_count("region: disc root /mnt/odd left the mount table\n")==odd_out+1);
 unlink(UB_REGION_MOUNTS);
 memset(disc_roots,0,sizeof disc_roots);disc_count=0;ub_log_level=level;
}
/* Two DVD roots: when the one analysed last leaves, the other's own regions
 * apply again. An unreadable mount table keeps the last list. */
static void test_two_dvds(void){
 struct disc_state gone;
 memset(disc_roots,0,sizeof disc_roots);memset(&gone,0,sizeof gone);
 strcpy(disc_roots[0].path,"/mnt/odd");disc_roots[0].seen=101;disc_roots[0].dvd_mask=1;disc_count=1;
 gone.seen=203;gone.dvd_mask=2;dvd_allowed=2;
 disc_gone(&gone);CHECK(dvd_allowed==1&&disc_roots[0].seen==101&&!gone.seen);
 disc_roots[0].dvd_mask=0;gone.seen=203;gone.dvd_mask=2;dvd_allowed=2;
 disc_gone(&gone);CHECK(dvd_allowed==0);
 dvd_allowed=8;dvd_ifo(UB_TEST_DIR "/absent");CHECK(dvd_allowed==0);
 disc_roots[0].dvd_mask=dvd_allowed=1;
 strcpy(disc_roots[1].path,"/mnt/extra");disc_roots[1].seen=303;disc_roots[1].dvd_mask=4;disc_count=2;
 unlink(UB_REGION_MOUNTS);disc_rescan();
 CHECK(disc_count==2&&disc_roots[1].seen==303&&!strcmp(disc_roots[1].path,"/mnt/extra")&&dvd_allowed==1);
 CHECK(!mkdir(UB_REGION_MOUNTS,0700));disc_rescan(); /* open succeeds, read fails */
 CHECK(disc_count==2&&disc_roots[1].seen==303&&dvd_allowed==1);CHECK(!rmdir(UB_REGION_MOUNTS));
 {FILE *f=fopen(UB_REGION_MOUNTS,"w");CHECK(f);if(f){
  for(unsigned i=0;i<1000;i++)fputs("none /mnt/a tmpfs ro 0 0\n",f);
  for(unsigned i=0;i<DISC_ROOTS+1;i++)fprintf(f,"/dev/d%u /mnt/new%u udf ro 0 0\n",i,i);
  fputs("/dev/sr1 /mnt/extra udf ro 0 0\n",f);fclose(f);
  disc_rescan();CHECK(disc_count==DISC_ROOTS&&disc_roots[1].seen==303&&dvd_allowed==1);
 }}
 unlink(UB_REGION_MOUNTS);
 memset(disc_roots,0,sizeof disc_roots);disc_count=0;dvd_allowed=0;
}
/* Applied, published in RAM and saved to USB are separate results. */
static void test_setting_results(void){
 int saved=bd_region,saved_dvd=dvd_region,saved_ok=bdv_file.ok;unsigned failed;
 bd_region=BD_A;bdv_file.ok=1;bd_launch_part=0;bd_launch_armed=0;bd_auto=1;
 CHECK(!bd_launch_publish());CHECK(launch_policy()==1);
 /* config.c applied B in RAM, then the USB copy failed with a negative tool code */
 menu_set("set B 21\n");menu_request();watcher_stop_wait();
 CHECK(bd_region==BD_B);
 CHECK(launch_policy()==2);
 menu_set("set C 22\n");menu_request();watcher_stop_wait();
 CHECK(bd_region==BD_C&&launch_policy()==4);
 /* A choice applied outside the menu while the old policy is ready: the next
  * tick republishes it instead of keeping the previous selection in force. */
 bd_region=BD_ABC;disc_step(0,0);watcher_stop_wait();CHECK(launch_policy()==7&&bd_launch_ready);
 /* A failing publication is retried, but logged once per failure streak. */
 failed=log_count("BD pre-main policy unavailable");
 unlink(UB_BD_LAUNCH_CONFIG);CHECK(!mkdir(UB_BD_LAUNCH_CONFIG,0700));
 CHECK(bd_launch_publish()<0);CHECK(bd_launch_publish()<0);
 CHECK(log_count("BD pre-main policy unavailable")==failed+1);
 CHECK(!rmdir(UB_BD_LAUNCH_CONFIG));CHECK(!bd_launch_publish()&&launch_policy()==7);
 /* DVD: applied in RAM, USB failed: not "unknown choice" */
 dvd_request("set 5 23\n");
 CHECK(dvd_region==5);
 dvd_request("set world 24\n");CHECK(dvd_region==5&&menu_rc==UB_SYS_R_VALUE);
 bd_region=saved;dvd_region=saved_dvd;bdv_file.ok=saved_ok;bd_launch_ready=0;
}
static void test_disabled_native_events(void){
 extern struct ub_module ub_module_native_events;
 int saved=ub_module_native_events.enabled,saved_region=bd_region,saved_ok=bdv_file.ok;
 struct ub_part *saved_part=bd_launch_part;
 ub_module_native_events.enabled=1;bd_region=BD_A;bdv_file.ok=1;bd_launch_part=ub_native_bd_part();
 CHECK(!bd_launch_publish());CHECK(!access(UB_BD_LAUNCH_CONFIG,F_OK));
 ub_module_native_events.enabled=0;ub_module_native_events.disabled_step(&ub_module_native_events);
 CHECK(access(UB_BD_LAUNCH_CONFIG,F_OK)<0);
 menu_set("set B 401\n");menu_request();
 CHECK(bd_region==BD_B&&!menu_publish_pending);
 CHECK(bd_launch_publish()==1&&!bd_launch_ready);
 disc_step(0,0);CHECK(!bd_launch_part&&access(UB_BD_LAUNCH_CONFIG,F_OK)<0);
 watcher_stop_wait();ub_module_native_events.enabled=saved;bd_region=saved_region;bdv_file.ok=saved_ok;
 bd_launch_part=saved_part;bd_launch_ready=bd_launch_armed=bd_launch_failed=0;
}

/* A disc file whose read a signal interrupts (EINTR, twice) is still read whole: a short read there left the disc
 * seen but never analysed, with no decision until the next insertion. Its descriptor is close-on-exec. */
static void test_disc_read_eintr(void){
 static const unsigned char data[]="MOBJ0200 a disc file read through two interruptions";
 char path[256];size_t n=0;unsigned char *b;
 snprintf(path,sizeof path,"%s/eintr.bdmv",UB_TEST_DIR);put(path,data,sizeof data);
 eintr_left=2;eintr_cloexec=-1;
 b=load(path,&n);
 CHECK(eintr_left==0&&eintr_cloexec==1);
 CHECK(b&&n==sizeof data&&!memcmp(b,data,n));
 free(b);eintr_left=0;unlink(path);
}
int main(void){
 char root[]=UB_TEST_DIR "/bd",dvd[]=UB_TEST_DIR "/dvd",path[512];struct disc_state ds;memset(&ds,0,sizeof ds);
 unsigned char idx[94]={0},mobj[50+4+48]={0},ifo[0x30]={0};
 /* index.bdmv: First Play HDMV object 0, Top Menu BD-J 00001, 2 titles. */
 memcpy(idx,"INDX0200",8);be32w(idx+8,40);
 idx[44]=0x40;idx[56]=0x80;memcpy(idx+62,"00001",5);
 idx[69]=2;idx[70]=0x40;idx[82]=0x80;
 /* MovieObject.bdmv: MOVE r1, PSR20; AND r1, 0x2; BC r1, 0x2; GOTO. */
 static const unsigned char cmds[48]={
  0x50,0x00,0x00,0x01, 0,0,0,1, 0x80,0,0,0x14,
  0x50,0x40,0x00,0x09, 0,0,0,1, 0,0,0,2,
  0x48,0x40,0x01,0x00, 0,0,0,1, 0,0,0,2,
  0,0,0,0, 0,0,0,0, 0,0,0,0};
 memcpy(mobj,"MOBJ0200",8);mobj[49]=1;mobj[53]=4;memcpy(mobj+54,cmds,48);
 /* VIDEO_TS.IFO: every region but 2 prohibited. */
 memcpy(ifo,"DVDVIDEO-VMG",12);ifo[0x23]=0xfd;

 mkdir(root,0755);snprintf(path,sizeof path,"%s/BDMV",root);mkdir(path,0755);
 snprintf(path,sizeof path,"%s/BDMV/JAR",root);mkdir(path,0755);
 snprintf(path,sizeof path,"%s/BDMV/JAR/00001.jar",root);put(path,(const unsigned char *)"x",1);
 snprintf(path,sizeof path,"%s/BDMV/index.bdmv",root);put(path,idx,sizeof idx);
 snprintf(path,sizeof path,"%s/BDMV/MovieObject.bdmv",root);put(path,mobj,sizeof mobj);
 mkdir(dvd,0755);snprintf(path,sizeof path,"%s/VIDEO_TS",dvd);mkdir(path,0755);
 snprintf(path,sizeof path,"%s/VIDEO_TS/VIDEO_TS.IFO",dvd);put(path,ifo,sizeof ifo);

 ub_log_open();ub_log_level=UB_DEBUG;
 bd_region=BD_AUTO;bd_auto=1;   /* the disc analysis below decides as auto */
 decision_publications=0;
 disc_root(root,&ds);
 CHECK(ds.seen!=0);
 CHECK(decision_publications==1); /* the plan follows in this tick */
 disc_root(root,&ds); /* same disc: analysed once */
 CHECK(decision_publications==1);
 ds.seen=0;disc_root(dvd,&ds);
 {
  char *t=log_text();
  printf("%s",t);
  CHECK(strstr(t,"First Play HDMV object 0, Top Menu BD-J 00001, 2 titles (1 HDMV, 1 BD-J)"));
  CHECK(strstr(t,"HDMV object 0 cmd 0: MOVE r1, PSR20"));
  CHECK(strstr(t,"HDMV object 0 cmd 1: AND r1, 0x2"));
  CHECK(strstr(t,"HDMV object 0 cmd 2: BC r1, 0x2"));
  CHECK(strstr(t,"HDMV: 1 movie objects, 1 commands read PSR20"));
  CHECK(strstr(t,"BD-J: 1 entries in BDMV/JAR"));
  CHECK(strstr(t,"DVD: prohibited-region mask 0xfd, playable in region 2"));
  {char *a=strstr(t,"Blu-ray found");CHECK(a&&!strstr(a+1,"Blu-ray found"));}
  CHECK(strstr(t,"tested regions: B"));
 }
 /* auto: the HDMV program tests B, so the decision is the mask B; it is
  * forgotten when the BD leaves. */
 CHECK(decision_mode=='M'&&decision_value==2);
 snprintf(path,sizeof path,"%s/BDMV/index.bdmv",root);unlink(path);
 decision_publications=0;ds.seen=0x8000000000000001ull;disc_root(root,&ds);
 CHECK(ds.seen==0);CHECK(!decision_mode);CHECK(decision_publications==1);
 snprintf(path,sizeof path,"%s/BDMV/index.bdmv",root);put(path,idx,sizeof idx);
 /* A replacement disc seen without an eject in between, in stock mode: the
  * previous disc's decision does not stay (bd_step would rewrite PSR20). */
 bd_region=BD_A;ds.seen=0;disc_root(root,&ds);CHECK(decision_mode=='F');
 bd_region=BD_STOCK;ds.seen=0x8000000000000002ull;disc_root(root,&ds);CHECK(!decision_mode&&ds.seen&&ds.seen!=0x8000000000000002ull);
 /* the same root now holds a DVD: the BD's removal runs first */
 bd_region=BD_A;ds.seen=0;disc_root(root,&ds);CHECK(decision_mode=='F'&&bd_present);
 {char saved[200];snprintf(saved,sizeof saved,"%s",ds.path);disc_root(dvd,&ds);CHECK(!decision_mode&&!bd_present&&ds.seen&&!(ds.seen&DISC_BD));}
 bd_region=BD_AUTO;
 /* Fixed regions and the BD-J case. */
 bd_region=BD_A;decide_bd(2,0);CHECK(decision_mode=='F'&&decision_value==1);decide_clear();
 bd_region=BD_ABC;decide_bd(0,1);CHECK(decision_mode=='F'&&decision_value==7);decide_clear();
 bd_region=BD_AUTO;decide_bd(0,1);CHECK(decision_mode=='K');decide_clear();
 /* Region choice from a decision and the player's region. */
 CHECK(region_for('M',1,2)==1);CHECK(region_for('M',6,2)==2);CHECK(region_for('M',3,4)==1);
 CHECK(region_for('F',4,2)==4);CHECK(region_for('F',3,2)==2);CHECK(region_for('K',0,2)==2);
 /* The source movs come from apl_bdv's launch plan (bd_plan, the patch set
  * of bd_source_patches.json); this host fixture has no patch set, so the
  * plan gets no unit, and the part never asks for a stop. */
 {struct ub_plan_builder b;struct ub_plan_identity id={1,2,3};
  CHECK(!ub_plan_begin(&b,BDV_SHA256,id,0,UB_PLAN_SHIELD_DB,1));bd_region=BD_A;
  CHECK(bd_plan(0,&b,BDV_SHA256)==1&&b.units==0);}
 /* The watcher against a fake apl_bdv (this test's executable named
  * apl_bdv): 0x4a5b8's three movs at their addresses, the region slot
  * at 0x00aeaec0 and PSR20 at 0x00b35b6c. It "asks the drive" (the slot
  * gets the immediate of the answer's movs) 300 ms after it starts, or at
  * once in the late rounds, and the engine copies the slot into PSR20 100
  * ms later; the exit status is the PSR20 the disc saw.
  * apl_bdv is never stopped (pre-main delivery): the watcher keeps PSR20.
  * Rounds: A, A|B|C, auto (the disc tests B, the drive says A), A late,
  * auto with no disc (left alone), A with apl_bdv already running when the
  * watcher starts (left alone). */
 {
  static const struct { int region,late,drive,disc,before; uint32_t want; const char *log; } rounds[]={
   {BD_A,0,1,1,0,1,"started without the pre-main source change; PSR20 is set when the engine fills it"},
   {BD_ABC,0,1,1,0,7,"was B; set to A|B|C"},
   {BD_AUTO,0,0,1,0,2,"was A; set to B"},
   {BD_A,1,1,1,0,1,"was B; set to A"},
   {BD_AUTO,0,0,0,0,1,"no Blu-ray files within 1000 ms"},
   {BD_A,0,1,1,1,2,"BD region watcher"},
  };
  struct stat st;unsigned r;CHECK(!stat("/proc/self/exe",&st));
  bdv_file.dev=st.st_dev;bdv_file.ino=st.st_ino;bdv_file.size=st.st_size;bdv_file.mtime=st.st_mtime;bdv_file.ok=1;
  bd_test_root=root;
  mkdir(UB_BD_RAM_DIR,0700);mkdir(UB_NATIVE_WAIT_DIR,0700);put(UB_BD_PRELOAD,(const unsigned char *)"x",1);
  for(r=0;r<sizeof rounds/sizeof *rounds;r++){
   int status=0;pid_t fake;
   if(!rounds[r].disc)bd_test_root=dvd;
   bd_region=rounds[r].region;
   if(!rounds[r].before){watcher_start();CHECK(watcher_pid>0);usleep(100000);}   /* its first scan: what runs already is left alone */
   fake=fork();
   if(!fake){
    volatile uint32_t *slot,*psr;volatile unsigned char *code;
    static const uint32_t answer[3]={0x4a738,0x4a7bc,0x4a7c2};
    prctl(PR_SET_PTRACER,PR_SET_PTRACER_ANY);
    if(mmap((void *)0x4a000,0x1000,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0)==MAP_FAILED)_exit(100);
    if(mmap((void *)0xaea000,0x1000,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0)==MAP_FAILED)_exit(101);
    if(mmap((void *)0xb35000,0x1000,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0)==MAP_FAILED)_exit(102);
    code=(volatile unsigned char *)0x4a000;slot=(volatile uint32_t *)0xaeaec0;psr=(volatile uint32_t *)0xb35b6c;
    code[0x738]=1;code[0x739]=0x23;code[0x7bc]=2;code[0x7bd]=0x23;code[0x7c2]=4;code[0x7c3]=0x23;
    *slot=0;*psr=0;
    if(rounds[r].late)*slot=code[answer[rounds[r].drive]-0x4a000];
    prctl(PR_SET_NAME,"apl_bdv");
    usleep(300000);
    *slot=code[answer[rounds[r].drive]-0x4a000];   /* the drive's answer */
    usleep(100000);*psr=*slot;                      /* the engine fills PSR20 */
    usleep(400000);_exit((int)*psr);
   }
   if(rounds[r].before){usleep(100000);watcher_start();CHECK(watcher_pid>0);}
   waitpid(fake,&status,0);
   CHECK(WIFEXITED(status)&&WEXITSTATUS(status)==(int)rounds[r].want);
   if(!WIFEXITED(status)||WEXITSTATUS(status)!=(int)rounds[r].want)printf("round %u: status %d\n",r,WIFEXITED(status)?WEXITSTATUS(status):-1);
   usleep(50000);
   /* Readiness I/O no longer freezes the fake player. It can exit before
    * the independent one-second no-disc deadline; await only that log. */
   if(!rounds[r].disc)for(unsigned spin=0;spin<1000&&!strstr(log_text(),rounds[r].log);spin++)usleep(10000);   /* bound 10 s */
   CHECK(strstr(log_text(),rounds[r].log));
   watcher_stop_wait();bd_test_root=root;
  }
  {char *t=log_text();
   CHECK(!strstr(t,"BD region set at the source in apl_bdv PID"));CHECK(!strstr(t,"STOP PID"));
   CHECK(strstr(t,"was B; set to A"));CHECK(strstr(t,"sees region A|B|C (PSR20)"));}
  bd_test_root=0;bd_region=BD_AUTO;
 }
 /* HDMV heuristic: copies of the register, NE and direct PSR20 compares. */
 {static const unsigned char c2[]={
   0x50,0x00,0x00,0x01, 0,0,0,3, 0x80,0,0,0x14,   /* MOVE r3, PSR20 */
   0x50,0x00,0x00,0x01, 0,0,0,4, 0,0,0,3,         /* MOVE r4, r3 */
   0x48,0x40,0x03,0x00, 0,0,0,4, 0,0,0,1,         /* NE r4, 0x1 */
   0x48,0x40,0x02,0x00, 0x80,0,0,0x14, 0,0,0,4,   /* EQ PSR20, 0x4 */
   0x48,0x40,0x02,0x00, 0,0,0,9, 0,0,0,2};        /* EQ r9, 0x2: untracked */
  CHECK(hdmv_mask_of_object(c2,5)==5);}
 decide_clear();
 test_menu();
 test_dvd();
 test_bd_launch_ownership();
 test_resident_launcher();
 watcher_stop_wait();
 {struct stat st;CHECK(!stat("/proc/self/exe",&st));bdv_file.dev=st.st_dev;bdv_file.ino=st.st_ino;bdv_file.size=st.st_size;bdv_file.mtime=st.st_mtime;}
 test_watcher_stop_nonblocking();
 test_watcher_owner();
 test_child_descriptors();
 test_disc_roots(root,dvd);
 test_two_dvds();
 test_disc_root_lines();
 test_setting_results();
 test_disabled_native_events();
 test_disc_read_eintr();
 watcher_stop_wait();
 printf("%s (%d failures)\n",failures?"region_test FAILED":"region_test passed",failures);
 return failures!=0;
}
