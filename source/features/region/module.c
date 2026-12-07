/* Region: BD region chosen per disc, and region diagnostics.
 *
 * A disc's region check is the disc's own program reading PSR20 (1 A, 2 B,
 * 4 C); the player has no check to remove, so this module chooses the value.
 * BD (apl_bdv, started for each disc): 0x4a5b8 asks the drive for its
 *   region (SDL_GetRegionInfo) as apl_bdv starts and turns the answer into
 *   1, 2 or 4 with one movs each; 0x4aea0 keeps it at 0x00aeaec0,
 *   GetMM_PlayerConfig (0x49148) hands it to the engine, and
 *   BDROM_PCE_LB_SetPlayerConfigPSR (0xa3e14) copies it into PSR20
 *   (0x00b35b6c), which the disc's HDMV or BD-J program reads. A verified
 *   launcher hook in apl_medm adds a private preloader only to future BD
 *   launches. Its normal ELF constructor changes those three immediates
 *   before native main and region initialization. The watcher's PSR20
 *   correction is a best-effort fallback if the launcher cannot arm.
 *   bd_region: stock leave the player alone (default)
 *              auto  only with bd_auto=1 (off by default, experimental):
 *                    keep the player's region unless the disc's HDMV
 *                    program only accepts other regions; then use one it
 *                    accepts. Discs that check their region in Java (BD-J)
 *                    keep the player's region. With bd_auto=0, auto is
 *                    treated as stock and the menu does not offer it.
 *              A, B, C, ABC  use that region for every BD (ABC = 7, all
 *                    three bits; accepted by discs that test a bit mask).
 * DVD (apl_meda_dvdv + libnavi_api.so, prelinked at 0x2a340000). The player
 *   region mask SPRM20 (u16 at 0x2a3b48c8) is set in dvd_nv_start from
 *   0x2a3748f4, which asks the drive (SDL_GetRegionInfo). On the first
 *   sector read, 0x2a38a6d4 asks the drive whether the disc's region
 *   matches (SDL_GetMediaInfo) and returns DVD_ERR_REGION (0xa0080018) if
 *   not, else caches "passed" in 0x2a3aa414. dvd_region (best effort, RAM
 *   only, in that process's own copy of the library code):
 *     stock  leave the player alone (default)
 *     free   the gate never refuses: "bmi" at 0x2a38a704 becomes "b"
 *     1..8   the gate, and 0x2a3748f4 returns that region (movs r0,#mask;
 *            bx lr), SPRM20 set as well for the running disc
 *     auto   the gate; a disc whose VIDEO_TS.IFO excludes the player's own
 *            region gets the first region it allows
 *   apl_meda_dvdv's launch plan carries them (unit region_dvd, the closed
 *   choices of dvd_patches.json): the pre-main loader puts them in place
 *   before main, never by ptrace. A change in the menu reaches the code from
 *   the next disc on, and the running disc's SPRM20 at once (data, no stop).
 *   The drive keeps its own region: whether it still refuses an encrypted
 *   (CSS) foreign disc is not known.
 * Disc files: index.bdmv (First Play HDMV or BD-J), the HDMV commands in
 *   MovieObject.bdmv that read PSR20, and the prohibited-region mask in
 *   VIDEO_TS.IFO (byte 0x23).
 * Menus: bd_region and dvd_region are SYSTEM options (BD_REGION,
 *   DVD_REGION) of class RAM: SYS_SET_OPTION applies and saves the
 *   choice; this module's set does the follow-up in its pass (the watcher
 *   restarted and the next-disc launch policy published for Blu-ray, the plans
 *   refreshed for DVD), retried there with a note until it is in place. The
 *   SYSTEM topic's facts carry what the current Blu-ray sees and the player's
 *   own region. A Blu-ray choice applies from the next disc on; a DVD choice
 *   also reaches a running DVD's SPRM20 at once. */
#define _GNU_SOURCE
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "platform/supervisor/engage_bus.h"
#include "generated/payloads.h"
#include "platform/delivery/native_wait.h"
#include "platform/delivery/bd_launch.h"
#include "bd_policy.h"
#include "platform/delivery/plan_build.h"
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <signal.h>
#include <sys/inotify.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define ID "region"
#define BDV_SHA256 "0eed5038db1c678b14cf666752c1c02db6c884ec1229329b9867f4342544714d"
#define DVDV_SHA256 "8ab24aac32c99775c2452d87cd5864b25f66e092cdebef3411100735df75835e"
#define NAVI_SHA256 "a7692f0fa0e7e3dfb3cd90c69a7e9120204ab2c9b55ae3eea9b22e6425b6fbc3"
#define BDV_REGION_ADDR 0x00aeaec0u
#define BDV_185_SHIFT 0xf0u    /* apl_bdv 1.85: the region data slots moved +0xF0 */
#define NAVI_LINK_BASE 0x2a340000u
#define NAVI_SPRM20 0x2a3b48c8u
#define NAVI_REGION_PASSED 0x2a3aa414u
#define NAVI_GATE 0x2a38a704u        /* bmi -> read path, after SDL_GetMediaInfo */
#define NAVI_REGION_SOURCE 0x2a3748f4u /* 0x2a3748f4: drive region as a mask */
#define DVDV_PATH "/usr/dtvrec/bin/apl_meda_dvdv"
#define NAVI_PATH "/usr/dtvrec/lib/libnavi_api.so"
#define DISC_FILE_LIMIT (1024*1024)
#define HDMV_LOG_LIMIT 24
#ifndef UB_REGION_MOUNTS
#define UB_REGION_MOUNTS "/proc/mounts" /* tests use a fixture */
#endif

enum { BD_AUTO, BD_STOCK, BD_A, BD_B, BD_C, BD_ABC };
static int bd_region=BD_STOCK;
static int bd_auto=0;   /* allows bd_region=auto */
static const char *const bd_region_names[]={UB_SYS_VALUES_BD_REGION(UB_SYS_VALUE_NAME) 0};
static const uint32_t bd_region_value[]={0,0,1,2,4,7};
/* 1..8 are the regions themselves, so dvd_region=3 means region 3 */
enum { DVD_STOCK, DVD_R1, DVD_R8=8, DVD_AUTO, DVD_FREE };
static int dvd_region=DVD_STOCK;
static const char *const dvd_region_names[]={UB_SYS_VALUES_DVD_REGION(UB_SYS_VALUE_NAME) 0};

static const char *bd_letters(uint32_t v){
 switch(v){case 0:return "none";case 1:return "A";case 2:return "B";case 4:return "C";case 7:return "A|B|C";default:return "unusual";}
}
static void mask_letters(unsigned mask,char *out,size_t size){
 snprintf(out,size,"%s%s%s",mask&1?"A":"",mask&2?"B":"",mask&4?"C":"");
}

/* The decision for the BD in the drive: 0 none, 'K' keep the player's
 * region, 'F' fixed value, 'M' mask of regions the disc tests (keep the
 * player's region if it is in the mask, else the first one). */
static char decision_mode;
static unsigned decision_value;
/* For the menu: is a BD in the drive, and the player's own region (from
 * apl_bdv, 0 until known). */
static int bd_present;
static uint32_t bd_player;
#define region_for ub_bd_region_for

#define BDV_PATH "/usr/dtvrec/bin/apl_bdv"
#define BDV_PSR20_ADDR 0x00b35b6cu
/* The addresses actually used (set in start(): 1.82 as above, 1.85 +0xF0). */
static uint32_t bdv_region_addr=BDV_REGION_ADDR,bdv_psr20_addr=BDV_PSR20_ADDR;
/* The three movs in 0x4a5b8 that turn the drive's answer A, B, C into
 * the value apl_bdv keeps: moveq r3,#1 / movs r3,#2 / movs r3,#4 (bytes
 * imm, 0x23). Same bytes and addresses in 1.82 and 1.85. */
static const uint32_t bdv_source[3]={0x0004a738u,0x0004a7bcu,0x0004a7c2u};
static const unsigned char bdv_source_stock[3]={1,2,4};
#define GUARD_SECONDS 40
#define GUARD_POLL_MS 20
static struct { unsigned long long dev,ino; long long size,mtime; int ok; } bdv_file;
/* What the disc in the running apl_bdv sees (its PSR20), 0 if none. */
static uint32_t bd_psr;
/* Ready means both the exact asset and current launch policy are published.
 * Armed additionally means the media-manager hook has finished installing. */
static int bd_launch_ready,bd_launch_armed;
static int bd_launch_pid;
static struct ub_part *bd_launch_part;
static int bd_launch_publish(void);

static int bdv_identical(int pid){
 char p[40];struct ub_stat st;
 snprintf(p,sizeof p,"/proc/%d/exe",pid);
 return bdv_file.ok&&!ub_stat(p,&st)&&st.dev==bdv_file.dev&&st.ino==bdv_file.ino&&st.size==bdv_file.size&&st.mtime==bdv_file.mtime;
}
static long since_ms(const struct timespec *from){
 struct timespec now;ub_now(&now);
 return (long)(now.tv_sec-from->tv_sec)*1000+(now.tv_nsec-from->tv_nsec)/1000000;
}
/* The disc files the current decision was made from: auto's guards in the
 * launch plan (a child that starts with another disc skips the unit). */
static int disc_path(char *out,size_t size,const char *root,const char *tail);
static int loaded_as(const char *path,const struct ub_stat *now,char sha[65]);
static struct { char index[512],movie[512]; struct ub_plan_identity index_id,movie_id; char index_sha[65],movie_sha[65]; int ok; } decision_files;
static void decide_clear(void){decision_mode=0;bd_psr=0;decision_files.ok=0;}
static void decide_files(const char *root){
 struct ub_stat a,b;
 decision_files.ok=0;
 if(disc_path(decision_files.index,sizeof decision_files.index,root,"/BDMV/index.bdmv")||
    disc_path(decision_files.movie,sizeof decision_files.movie,root,"/BDMV/MovieObject.bdmv")||
    ub_stat(decision_files.index,&a)||ub_stat(decision_files.movie,&b)||a.size<=0||b.size<=0||
    !loaded_as(decision_files.index,&a,decision_files.index_sha)||!loaded_as(decision_files.movie,&b,decision_files.movie_sha)||
    !decision_files.index_sha[0]||!decision_files.movie_sha[0])return;  /* replaced since it was read */
 decision_files.index_id=(struct ub_plan_identity){a.dev,a.ino,(uint64_t)a.size};
 decision_files.movie_id=(struct ub_plan_identity){b.dev,b.ino,(uint64_t)b.size};
 decision_files.ok=1;
}
/* apl_bdv's launch plan: the three movs of 0x4a5b8 for the current
 * choice (bd_source_patches.json); auto only for the disc it decided on. */
static int bd_plan(struct ub_part *p,struct ub_plan_builder *b,const char *sha){
 const struct ub_patch_variant *v;unsigned char choice[3];char mode;unsigned value,i;int changed=0,u;
 (void)p;
 if(!bdv_file.ok||bd_region==BD_STOCK)return 1;
 if(bd_region!=BD_AUTO){mode='F';value=bd_region_value[bd_region];}
 else{if(!decision_files.ok||(decision_mode!='M'&&decision_mode!='F'))return 1;mode=decision_mode;value=decision_value;}
 v=ub_patch_variant(&ub_patches_region_bd_source,sha);
 if(!v||v->site_count!=3)return 1;
 for(i=0;i<3;i++){
  char name[4];unsigned stock=v->sites[i].expected[0],want=ub_bd_region_for(mode,value,stock);int c;
  snprintf(name,sizeof name,"%u",want);c=ub_patch_choice(&v->sites[i],name);
  if(c<0)return 1;
  choice[i]=(unsigned char)c;changed|=want!=stock;
 }
 if(!changed)return 1;
 u=ub_plan_add_patch(b,"region_bd_source",v,choice);
 if(u>=0&&bd_region==BD_AUTO){ub_plan_add_guard_digest(b,u,decision_files.index,decision_files.index_id,decision_files.index_sha);ub_plan_add_guard_digest(b,u,decision_files.movie,decision_files.movie_id,decision_files.movie_sha);}
 return 1;
}

static void dvd_describe(char *out,size_t size);
static struct { unsigned long long dev,ino; long long size,mtime; int ok; } dvdv_file,navi_file;
static char navi_sha[65];   /* libnavi_api.so as start() verified it */
/* Children forked without exec (the BD watcher) close the helper's
 * descriptors above stderr: the single-instance lock among them would make
 * core.c refuse a new helper while such a child still runs. */
static void close_inherited(void){
 if(ub_close_inherited())_exit(126);
}
static void decide_set(char mode,unsigned value,const char *why){
 char letters[8];
 decision_mode=mode;decision_value=value;
 if(mode=='F')ub_log(ID,UB_INFO,"BD region for this disc: %s (%s)",bd_letters(value),why);
 else if(mode=='M'){mask_letters(value,letters,sizeof letters);ub_log(ID,UB_INFO,"BD region for this disc: player's region if it is one of %s, else the first of them (%s)",letters,why);}
 else ub_log(ID,UB_INFO,"BD region for this disc: player's region (%s)",why);
}

/* 1 when the three movs of 0x4a5b8 in pid are the stock ones, so the
 * region apl_bdv keeps is the drive's own. */
static int bd_source_stock_in(int pid){
 unsigned char b[2];unsigned i;
 for(i=0;i<3;i++)if(ub_mem_read(pid,bdv_source[i],b,2)||b[1]!=0x23||b[0]!=bdv_source_stock[i])return 0;
 return 1;
}
/* apl_bdv (verified by the core): the player's region (only where the
 * watcher left the source alone), what the disc sees, and PSR20 kept at the
 * decision for the life of the process, in case the engine restores its
 * registers (0x9ab1c). state: [0] 1 once the region was logged, [1] 1
 * once a main-loop correction was logged */
static void bd_step(struct ub_part *p,struct ub_target *t){
 uint32_t player,psr=0,want;int stock;(void)p;
 if(ub_mem_read(t->pid,bdv_region_addr,&player,4))return;
 stock=bd_source_stock_in(t->pid);
 if(stock&&(player==1||player==2||player==4))bd_player=player;
 if(!ub_mem_read(t->pid,bdv_psr20_addr,&psr,4))bd_psr=psr;
 if(!t->state[0]&&player){t->state[0]=1;ub_log(ID,UB_INFO,stock?"BD player region from the drive in apl_bdv PID%d: 0x%x (%s)":"BD region in apl_bdv PID%d: 0x%x (%s), set at the source",t->pid,player,bd_letters(player));}
 if(!decision_mode||decision_mode=='K'||!psr)return;
 want=region_for(decision_mode,decision_value,player);
 if(psr==want||ub_mem_write(t->pid,bdv_psr20_addr,&want,4))return;
 bd_psr=want;
 if(!t->state[1]){t->state[1]=1;ub_log(ID,UB_ALWAYS,"PSR20 in apl_bdv PID%d was %s; set to %s by the main loop",t->pid,bd_letters(psr),bd_letters(want));}
}

static void dvd_regions(unsigned mask,char *out,size_t size){
 size_t n=0;out[0]=0;
 for(unsigned r=1;r<=8;r++)if(mask&(1u<<(r-1)))n+=(size_t)snprintf(out+n,size>n?size-n:0,"%s%u",n?" ":"",r);
 if(!n)snprintf(out,size,"none");
}
/* ---- DVD region (libnavi_api.so in apl_meda_dvdv) ---- */
/* The disc's allowed regions from VIDEO_TS.IFO (0 = no DVD or not known),
 * and the player's own region mask (SPRM20 as the drive gave it). */
static unsigned dvd_allowed;
static uint16_t dvd_player;
static const unsigned char gate_stock[2]={0x02,0xd4},gate_free[2]={0x02,0xe0};
static const unsigned char source_stock[4]={0x1f,0x48,0x00,0x22};
/* The region mask the disc should see, 0 = the player's own. */
static unsigned dvd_mask(void){
 if(dvd_region>=DVD_R1&&dvd_region<=DVD_R8)return 1u<<(dvd_region-DVD_R1);
 if(dvd_region==DVD_AUTO&&dvd_allowed&&dvd_player&&!(dvd_allowed&dvd_player)){
  unsigned r;for(r=0;r<8;r++)if(dvd_allowed&(1u<<r))return 1u<<r;
 }
 return 0;
}
static int source_ours(const unsigned char *b){return b[0]&&!(b[0]&(b[0]-1))&&b[1]==0x20&&b[2]==0x70&&b[3]==0x47;}
/* The VIDEO_TS.IFO an auto decision was made from: the guard of its unit. */
static int disc_path(char *out,size_t size,const char *root,const char *tail);
static struct { char path[512]; struct ub_plan_identity id; char sha[65]; int ok; } dvd_decision;
static void dvd_decision_files(const char *root){
 struct ub_stat a;
 dvd_decision.ok=0;
 if(!root||disc_path(dvd_decision.path,sizeof dvd_decision.path,root,"/VIDEO_TS/VIDEO_TS.IFO")||ub_stat(dvd_decision.path,&a)||a.size<=0||
    !loaded_as(dvd_decision.path,&a,dvd_decision.sha)||!dvd_decision.sha[0])return;   /* not the IFO the mask was read from */
 dvd_decision.id=(struct ub_plan_identity){a.dev,a.ino,(uint64_t)a.size};dvd_decision.ok=1;
}
/* apl_meda_dvdv's launch plan (dvd_patches.json, libnavi_api.so by its
 * identity): the gate free for every choice but stock, the source for a
 * fixed region; in auto the source only for the disc it was decided on (its
 * own unit, guarded by that disc's VIDEO_TS.IFO, so the gate stays when a
 * child starts with another disc). */
static unsigned dvd_roots(void);
static unsigned region_of(unsigned mask){for(unsigned r=1;r<=8;r++)if(mask==1u<<(r-1))return r;return 0;}
static int dvd_plan(struct ub_part *p,struct ub_plan_builder *b,const char *sha){
 const struct ub_patch_variant *v;unsigned char choice[2];unsigned mask;char name[4];int m,u,free_gate,stock_gate,stock_source,c;
 (void)p;
 if(dvd_region==DVD_STOCK||!navi_file.ok)return 1;
 v=ub_patch_variant(&ub_patches_region_dvd,sha);
 if(!v||v->site_count!=2||!v->module||!v->module_sha256||strcmp(navi_sha,v->module_sha256))return 1;
 free_gate=ub_patch_choice(&v->sites[0],"free");stock_gate=ub_patch_choice(&v->sites[0],"stock");stock_source=ub_patch_choice(&v->sites[1],"stock");
 if(free_gate<0||stock_gate<0||stock_source<0)return 1;
 mask=dvd_mask();
 snprintf(name,sizeof name,"%u",region_of(mask));c=mask?ub_patch_choice(&v->sites[1],name):-1;
 if(mask&&c<0)return 1;
 m=ub_plan_add_module(b,"libnavi_api.so",(struct ub_plan_identity){navi_file.dev,navi_file.ino,(uint64_t)navi_file.size},0,UB_PLAN_ROLE_NONE);
 if(m<0)return 1;
 choice[0]=(unsigned char)free_gate;choice[1]=(unsigned char)(mask&&dvd_region!=DVD_AUTO?c:stock_source);
 ub_plan_add_patch_in(b,"region_dvd",v,choice,m);
 /* only with one DVD mounted: with two, which one a child plays is unknown */
 if(mask&&dvd_region==DVD_AUTO&&dvd_decision.ok&&dvd_roots()==1){
  choice[0]=(unsigned char)stock_gate;choice[1]=(unsigned char)c;
  if((u=ub_plan_add_patch_in(b,"region_dvd_auto",v,choice,m))>=0)ub_plan_add_guard_digest(b,u,dvd_decision.path,dvd_decision.id,dvd_decision.sha);
 }
 return 1;
}
static void dvd_describe(char *out,size_t size){
 char regions[32];unsigned mask=dvd_mask();
 if(dvd_region==DVD_STOCK){snprintf(out,size,"player default");return;}
 if(mask){dvd_regions(mask,regions,sizeof regions);snprintf(out,size,"no region error, region %s",regions);}
 else snprintf(out,size,"no region error, the player's own region");
}

/* apl_meda_dvdv: reads only, and SPRM20 (data, never a stop). state: [0] 1
 * value logged, [1] last SPRM20, [2] libnavi 1 ok / -1 rejected, [3] last
 * drive-check flag + 1, [4] 1 once its code was logged, [5] the choice last
 * applied to SPRM20 (dvd_region + 1, mask << 8), [6] 1 once we wrote SPRM20
 * in this process (it no longer shows the drive's region) */
static void dvd_step(struct ub_part *p,struct ub_target *t){
 static char checked_path[600];static int checked;
 char path[600],regions[32],text[64];uint32_t base;uint16_t v;unsigned char passed,source[4],gate[2];int code;(void)p;
 if(t->state[2]<0)return;
 base=ub_map_base(t->pid,"/libnavi_api.so",path,sizeof path);if(!base)return;
 if(!t->state[2]){
  char h[65];
  if(!checked||strcmp(path,checked_path)){
   checked=ub_hash_file(path,h)?-1:ub_firmware_match(h,NAVI_SHA256)?1:-1;
   snprintf(checked_path,sizeof checked_path,"%s",path);
  }
  t->state[2]=checked;
  if(checked<0){ub_log(ID,UB_ALWAYS,"%s differs from 1.82 and 1.85; DVD region not read",path);return;}
 }
 code=!ub_mem_read(t->pid,base+(NAVI_REGION_SOURCE-NAVI_LINK_BASE),source,4)&&!ub_mem_read(t->pid,base+(NAVI_GATE-NAVI_LINK_BASE),gate,2);
 if(code&&!t->state[4]){
  t->state[4]=1;
  ub_log(ID,UB_ALWAYS,"DVD region code in apl_meda_dvdv PID%d: gate %s, region source %s",t->pid,
         !memcmp(gate,gate_free,2)?"free (before main)":!memcmp(gate,gate_stock,2)?"stock":"unknown",
         source_ours(source)?"fixed (before main)":!memcmp(source,source_stock,4)?"the drive's (stock)":"unknown");
 }
 /* the player's own region: SPRM20 while the region source is the stock code
  * and before any write of ours in this process */
 if(code&&!t->state[6]&&!memcmp(source,source_stock,4)&&!ub_mem_read(t->pid,base+(NAVI_SPRM20-NAVI_LINK_BASE),&v,2)&&v)dvd_player=v;
 /* a fixed region chosen during the disc: SPRM20 at once, the code from the
  * next disc. auto waits for the next disc: its decision belongs to a disc
  * this process may not be playing. Applied = SPRM20 equal or
  * written; SPRM20 still 0 (not initialized yet) is tried again. */
 {unsigned mask=dvd_region==DVD_AUTO?0:dvd_mask();int key=(dvd_region+1)|(int)(mask<<8);uint16_t want,sprm;
  if(code&&t->state[5]!=key&&dvd_region!=DVD_AUTO){
   want=(uint16_t)(mask?mask:source_ours(source)||t->state[6]?dvd_player:0);
   if(!want)t->state[5]=key;
   else if(!ub_mem_read(t->pid,base+(NAVI_SPRM20-NAVI_LINK_BASE),&sprm,2)&&sprm){
    if(sprm==want)t->state[5]=key;
    else if(!ub_mem_write(t->pid,base+(NAVI_SPRM20-NAVI_LINK_BASE),&want,2)){
     t->state[5]=key;t->state[6]=1;
     dvd_describe(text,sizeof text);ub_log(ID,UB_ALWAYS,"DVD region in apl_meda_dvdv PID%d: SPRM20 set for %s; the code follows from the next disc",t->pid,text);
    }
   }
  }}
 if(!ub_mem_read(t->pid,base+(NAVI_SPRM20-NAVI_LINK_BASE),&v,2)&&!(t->state[0]&&(uint16_t)t->state[1]==v)){
  t->state[0]=1;t->state[1]=v;dvd_regions(v,regions,sizeof regions);
  ub_log(ID,UB_INFO,"DVD player region mask SPRM20 in apl_meda_dvdv PID%d: 0x%02x (region %s)",t->pid,v,regions);
 }
 /* 1 once the drive has reported the disc's region as matching. It stays 0
  * for a foreign disc the drive refuses (DVD_ERR_REGION). */
 if(!ub_mem_read(t->pid,base+(NAVI_REGION_PASSED-NAVI_LINK_BASE),&passed,1)&&t->state[3]!=passed+1){
  t->state[3]=passed+1;
  ub_log(ID,UB_INFO,"DVD drive region check in PID%d: %s",t->pid,passed?"passed":"not passed (yet)");
 }
}

/* Disc files ---------------------------------------------------------------- */
#define be32 ub_bd_be32
#define be16 ub_bd_be16
static int disc_path(char *out,size_t size,const char *root,const char *tail){
 int n=snprintf(out,size,"%s%s",root,tail);return n<0||(size_t)n>=size?-1:0;
}
/* The identity of each disc file as it was read (fstat of the descriptor
 * read from): a decision's guard must name exactly that file. */
static struct { char path[512]; struct ub_stat st; char sha[65]; } loaded[4];static unsigned loaded_next;
/* 1 when path was read with this identity; sha (optional) gets the SHA-256
 * of the bytes that were read (the guard digest). */
static int loaded_as(const char *path,const struct ub_stat *now,char sha[65]){
 for(unsigned i=0;i<4;i++)if(!strcmp(loaded[i].path,path)){
  int same=loaded[i].st.dev==now->dev&&loaded[i].st.ino==now->ino&&loaded[i].st.size==now->size&&loaded[i].st.mtime==now->mtime;
  if(same&&sha)memcpy(sha,loaded[i].sha,65);
  return same;
 }
 return 0;
}
static unsigned char *load(const char *path,size_t *size){
 struct ub_stat st;unsigned char *b;int fd=open(path,O_RDONLY|O_CLOEXEC),k=-1;size_t got=0;ssize_t n;
 if(fd<0)return 0;
 if(ub_fstat(fd,&st)||st.size<=0||st.size>DISC_FILE_LIMIT){close(fd);return 0;}
 if(strlen(path)<sizeof loaded[0].path){
  /* one slot per path (a reread replaces it); its digest only after a complete read */
  for(unsigned s=0;s<4&&k<0;s++)if(!strcmp(loaded[s].path,path))k=(int)s;
  if(k<0)k=(int)(loaded_next++%4);
  strcpy(loaded[k].path,path);loaded[k].st=st;loaded[k].sha[0]=0;loaded[k].st.ino^=~0ull;   /* invalid until read */
 }
 b=malloc((size_t)st.size);if(!b){close(fd);return 0;}
 /* a signal during the read is not the end of the file */
 while(got<(size_t)st.size){n=read(fd,b+got,(size_t)st.size-got);if(n<0&&errno==EINTR)continue;if(n<=0)break;got+=(size_t)n;}
 close(fd);if(got!=(size_t)st.size){free(b);return 0;}
 if(k>=0){ub_hash_bytes(b,got,loaded[k].sha);loaded[k].st=st;}   /* the content this decision is made from */
 *size=got;return b;
}
static void object_text(const unsigned char *o,char *out,size_t size){
 unsigned type=o[0]>>6;
 if(type==1)snprintf(out,size,"HDMV object %u",be16(o+6));
 else if(type==2)snprintf(out,size,"BD-J %.5s",(const char *)o+6);
 else snprintf(out,size,"type %u",type);
}
/* Returns 1 when First Play is a BD-J title. */
static int bd_index(const char *root){
 char path[512],first[32],top[32];size_t size;unsigned char *b;uint32_t at;unsigned titles,hdmv=0,bdj=0,i;
 if(disc_path(path,sizeof path,root,"/BDMV/index.bdmv"))return 0;
 if(!(b=load(path,&size))){ub_log(ID,UB_INFO,"cannot read %s",path);return 0;}
 if(size<12||memcmp(b,"INDX",4)){ub_log(ID,UB_INFO,"%s: not an index.bdmv",path);free(b);return 0;}
 at=be32(b+8);
 if(at>size||size-at<4+12+12+2){ub_log(ID,UB_INFO,"%s: index out of range",path);free(b);return 0;}
 object_text(b+at+4,first,sizeof first);object_text(b+at+16,top,sizeof top);
 titles=be16(b+at+28);
 for(i=0;i<titles&&at+30+12*(i+1)<=size;i++){unsigned type=b[at+30+12*i]>>6;if(type==1)hdmv++;else if(type==2)bdj++;}
 ub_log(ID,UB_INFO,"BD %.4s: First Play %s, Top Menu %s, %u titles (%u HDMV, %u BD-J)",b+4,first,top,titles,hdmv,bdj);
 i=(b[at+4]>>6)==2;
 free(b);
 return (int)i;
}
static void operand(int immediate,uint32_t v,char *out,size_t size){
 if(immediate)snprintf(out,size,"0x%x",v);
 else if(v&0x80000000u)snprintf(out,size,"PSR%u",v&0x7f);
 else snprintf(out,size,"r%u",v&0xfff);
}
static void command_text(const unsigned char *c,char *out,size_t size){
 static const char *const cmp[]={"?","BC","EQ","NE","GE","GT","LE","LT"};
 static const char *const set[]={"?","MOVE","SWAP","ADD","SUB","MUL","DIV","MOD","RND","AND","OR","XOR","BITSET","BITCLR","SHL","SHR"};
 unsigned grp=(c[0]>>3)&3,sub=c[0]&7,imm1=c[1]>>7,imm2=(c[1]>>6)&1,branch=c[1]&15,compare=c[2]&15,setop=c[3]&31;
 char a[24],b[24];
 operand(imm1,be32(c+4),a,sizeof a);operand(imm2,be32(c+8),b,sizeof b);
 if(grp==1)snprintf(out,size,"%s %s, %s",compare<8?cmp[compare]:"CMP?",a,b);
 else if(grp==2&&sub==0)snprintf(out,size,"%s %s, %s",setop<16?set[setop]:"SET?",a,b);
 else if(grp==2)snprintf(out,size,"SETSYSTEM.%u %s, %s",setop,a,b);
 else snprintf(out,size,"%s.%u %s, %s",sub==0?"GOTO":sub==1?"JUMP":sub==2?"PLAY":"BRANCH",branch,a,b);
}
static int reads_psr20(const unsigned char *c){
 unsigned imm1=c[1]>>7,imm2=(c[1]>>6)&1;uint32_t d=be32(c+4),s=be32(c+8);
 return (!imm1&&d==0x80000014u)||(!imm2&&s==0x80000014u);
}
/* Region bits an HDMV program tests PSR20 against: a register loaded from
 * PSR20 (MOVE rX, PSR20, or copied on with MOVE rY, rX), or PSR20 itself,
 * compared (BC/EQ/NE) or ANDed with an immediate of 1..7. A heuristic: the
 * values a disc compares its player region with are the regions it plays in. */
#define hdmv_mask_of_object ub_bd_hdmv_mask
/* Logs the PSR20 commands and returns the region mask (0 = no HDMV check). */
static unsigned bd_movie_objects(const char *root){
 char path[512],text[80];size_t size,at;unsigned char *b;unsigned objects,o,logged=0,found=0,mask=0;
 if(disc_path(path,sizeof path,root,"/BDMV/MovieObject.bdmv"))return 0;
 if(!(b=load(path,&size))){ub_log(ID,UB_INFO,"cannot read %s",path);return 0;}
 if(size<50||memcmp(b,"MOBJ",4)){ub_log(ID,UB_INFO,"%s: not a MovieObject.bdmv",path);free(b);return 0;}
 objects=be16(b+48);at=50;
 for(o=0;o<objects;o++){
  if(at+4>size){mask=0;break;}
  unsigned cmds=be16(b+at+2),i;at+=4;
  if(size-at<12*(size_t)cmds){mask=0;break;}
  for(i=0;i<cmds;i++){
   const unsigned char *c=b+at+12*i;
   if(!reads_psr20(c))continue;
   found++;
   /* The reading command and the two after it show the mask a disc tests. */
   for(unsigned k=i;k<cmds&&k<i+3&&logged<HDMV_LOG_LIMIT;k++,logged++){
    command_text(b+at+12*k,text,sizeof text);
    ub_log(ID,UB_INFO,"HDMV object %u cmd %u: %s",o,k,text);
   }
  }
  mask|=hdmv_mask_of_object(b+at,cmds);
  at+=12*(size_t)cmds;
 }
 if(mask){char letters[8];mask_letters(mask,letters,sizeof letters);ub_log(ID,UB_INFO,"HDMV: %u movie objects, %u commands read PSR20; tested regions: %s",objects,found,letters);}
 else ub_log(ID,UB_INFO,"HDMV: %u movie objects, %u commands read PSR20%s",objects,found,found?" (no region value found)":" (region not checked in HDMV)");
 free(b);
 return mask;
}
/* The decision for a BD: 0 stock (leave the player alone), 'F' fixed
 * value, 'M' mask the disc's HDMV program tests, 'K' keep the player's. */
static char bd_decide(unsigned hdmv_mask,int first_play_bdj,unsigned *value,const char **why){
 *value=0;
 if(bd_region==BD_STOCK){*why="bd_region=stock";return 0;}
 if(bd_region!=BD_AUTO){*value=bd_region_value[bd_region];*why="bd_region setting";return 'F';}
 if(hdmv_mask){*value=hdmv_mask;*why="auto: the disc's HDMV program tests these regions";return 'M';}
 *why=first_play_bdj?"auto: the disc starts in BD-J, whose region check Helper does not read":"auto: no region check found";
 return 'K';
}
/* The decision for a newly inserted BD (menu and main loop). */
static void decide_bd(unsigned hdmv_mask,int first_play_bdj){
 unsigned value;const char *why;char mode=bd_decide(hdmv_mask,first_play_bdj,&value,&why);
 if(mode)decide_set(mode,value,why);
}

/* ---- BD region at the source ----
 * The watcher, a child running while bd_region is not stock, catches each
 * new apl_bdv: inotify reports the program file being opened by its exec,
 * and /proc is also checked every 20 ms in case that report does not come.
 * It stops the process (ptrace, all threads), checks that its region slot
 * is still 0 (an early-start heuristic), sets the
 * three movs of 0x4a5b8 so that the drive's answer becomes the chosen
 * region, and lets it go on. Auto disc analysis is prepared before stopping.
 * A zero slot cannot rule out a value already computed in a register. Afterwards it checks PSR20; only if it was too
 * late to change the source does it set PSR20 instead.
 * Every catch is logged with how it went. */
#define WATCH_POLL_MS 20
#define WATCH_BURST_MS 500     /* checks every 1 ms after an exec report */
#define WATCH_YOUNG_MS 3000    /* a process is looked at this long */
#define WATCH_DISC_WAIT_MS 1000
/* Tests may add a disc root to look at first. */
static const char *bd_test_root;
/* The mounted BD: /mnt/odd or a UDF/ISO 9660 mount with BDMV/index.bdmv. */
static int bd_root(char *out,size_t size){
 static char text[16384];char path[512],*buf,*save,dev[200],dir[200],type[40];struct ub_stat st;
 if(bd_test_root&&!disc_path(path,sizeof path,bd_test_root,"/BDMV/index.bdmv")&&!ub_stat(path,&st)){snprintf(out,size,"%s",bd_test_root);return 1;}
 if(!disc_path(path,sizeof path,"/mnt/odd","/BDMV/index.bdmv")&&!ub_stat(path,&st)){snprintf(out,size,"/mnt/odd");return 1;}
 if(ub_read_file(UB_REGION_MOUNTS,text,sizeof text)<0)return 0;
 for(buf=strtok_r(text,"\n",&save);buf;buf=strtok_r(0,"\n",&save)){
  if(sscanf(buf,"%199s %199s %39s",dev,dir,type)!=3||(strcmp(type,"udf")&&strcmp(type,"iso9660")))continue;
  if(!disc_path(path,sizeof path,dir,"/BDMV/index.bdmv")&&!ub_stat(path,&st)){snprintf(out,size,"%s",dir);return 1;}
 }
 return 0;
}
static volatile sig_atomic_t watcher_cancel;
static void watcher_cancelled(int sig){(void)sig;watcher_cancel=1;}
struct bd_catch {
 char mode; unsigned value; const char *why;
 uint32_t slot; int early,patched,no_disc,waited_ms; unsigned char bytes[3];
};
/* One new apl_bdv: change the source, then check (or, if too late, set)
 * PSR20 for the life of the process or GUARD_SECONDS. */
static void watcher_handle(int pid,unsigned long long started_ms,const char *how){
 struct bd_catch c;int told=0;unsigned long long until;uint32_t slot,psr,want;
 memset(&c,0,sizeof c);
 if(bd_region==BD_AUTO){
  char root[200];
  while(!bd_root(root,sizeof root)){
   if(watcher_cancel)return;
   if(c.waited_ms>=WATCH_DISC_WAIT_MS){ub_log(ID,UB_ALWAYS,"BD region: no Blu-ray files within %d ms of apl_bdv PID%d starting; auto decides on the main loop",WATCH_DISC_WAIT_MS,pid);return;}
   ub_sleep_ms(10);c.waited_ms+=10;
  }
  {int bdj=bd_index(root);unsigned mask=bd_movie_objects(root);c.mode=bd_decide(mask,bdj,&c.value,&c.why);}
 }else c.mode=bd_decide(0,0,&c.value,&c.why);
 if(watcher_cancel)return;
 /* apl_bdv is never stopped (pre-main delivery): its source is set before
  * main by the launch plan, or not at all; this fallback only keeps PSR20. */
 (void)started_ms;(void)how;
 if(!c.mode||c.mode=='K'){ub_log(ID,UB_INFO,"BD region for apl_bdv PID%d: the player's own (%s)",pid,c.why);return;}
 ub_log(ID,UB_ALWAYS,"BD region: apl_bdv PID%d started without the pre-main source change; PSR20 is set when the engine fills it (%s)",pid,c.why);
 if(!c.mode)return;
 for(until=ub_now_ms()+GUARD_SECONDS*1000ull;!watcher_cancel&&ub_now_ms()<until;ub_sleep_ms(GUARD_POLL_MS)){
  if(kill(pid,0)||ub_mem_read(pid,bdv_region_addr,&slot,4)||ub_mem_read(pid,bdv_psr20_addr,&psr,4))break; /* this disc's apl_bdv ended */
  if(!psr)continue;
  want=region_for(c.mode,c.value,slot);
  if(psr!=want){
   if(ub_mem_write(pid,bdv_psr20_addr,&want,4)){ub_log(ID,UB_ALWAYS,"cannot set PSR20 in apl_bdv PID%d",pid);break;}
   ub_log(ID,UB_ALWAYS,"PSR20 in apl_bdv PID%d was %s; set to %s",pid,bd_letters(psr),bd_letters(want));
  }else if(!told){
   told=1;ub_log(ID,UB_ALWAYS,"BD disc in apl_bdv PID%d sees region %s (PSR20)",pid,bd_letters(psr));
   if(c.early&&c.patched>=0)break;   /* set at the source: the engine keeps it */
  }
 }
}
/* New processes, each looked at for WATCH_YOUNG_MS: the pid of a new
 * apl_bdv (the verified file), or 0. A process is new when it was not in
 * the previous scan; those already there at the first scan are left to the
 * main loop, so a disc that is playing keeps the decision it started with. */
#define WATCH_MAX_PIDS 2048
#define WATCH_YOUNG 32
static int watch_prev[WATCH_MAX_PIDS],watch_prevn=-1;
static struct { int pid,done; unsigned long long first; } watch_young[WATCH_YOUNG];
static int pid_order(const void *a,const void *b){int x=*(const int *)a,y=*(const int *)b;return (x>y)-(x<y);}
static int pid_in(const int *list,int n,int pid){return n>0&&bsearch(&pid,list,(size_t)n,sizeof *list,pid_order)!=0;}
static int watch_scan(unsigned long long now,unsigned long long *first){
 static struct ub_dir d;static int cur[WATCH_MAX_PIDS];const char *e;int n=0,k,found=0;unsigned i;
 if(ub_dir_open(&d,"/proc"))return 0;
 while((e=ub_dir_next(&d))&&n<WATCH_MAX_PIDS){int pid=atoi(e);if(pid>0)cur[n++]=pid;}
 ub_dir_close(&d);
 qsort(cur,(size_t)n,sizeof *cur,pid_order);
 if(watch_prevn>=0)for(k=0;k<n;k++){
  if(pid_in(watch_prev,watch_prevn,cur[k]))continue;
  for(i=0;i<WATCH_YOUNG&&watch_young[i].pid;i++){}
  if(i==WATCH_YOUNG)break;
  watch_young[i].pid=cur[k];watch_young[i].first=now;watch_young[i].done=0;
 }
 memcpy(watch_prev,cur,(size_t)n*sizeof *cur);watch_prevn=n;
 for(i=0;i<WATCH_YOUNG;i++){
  char path[48],comm[32];int pid=watch_young[i].pid,fd;ssize_t len;
  if(!pid)continue;
  if(!pid_in(cur,n,pid)||now-watch_young[i].first>WATCH_YOUNG_MS){watch_young[i].pid=0;continue;}
  if(found||watch_young[i].done)continue;
  snprintf(path,sizeof path,"/proc/%d/comm",pid);fd=open(path,O_RDONLY);if(fd<0)continue;
  len=read(fd,comm,sizeof comm-1);close(fd);if(len<=0)continue;
  comm[len]=0;comm[strcspn(comm,"\n")]=0;
  if(!strcmp(comm,"apl_bdv")&&bdv_identical(pid)){watch_young[i].done=1;found=pid;*first=watch_young[i].first;}
 }
 return found;
}
static void watcher_run(void){
 int in=inotify_init1(IN_NONBLOCK|IN_CLOEXEC),wd=in>=0?inotify_add_watch(in,BDV_PATH,IN_OPEN):-1;
 unsigned long long burst=0,signalled=0,first;char buf[512];
 ub_log(ID,UB_INFO,"BD region watcher: %s",wd>=0?"apl_bdv starts are reported (inotify); /proc is also checked every 20 ms":"/proc is checked every 20 ms");
 while(!watcher_cancel){
  unsigned long long now=ub_now_ms();int pid,wait=now<burst?1:WATCH_POLL_MS;
  if(wd>=0){
   struct pollfd pf={in,POLLIN,0};
   if(poll(&pf,1,wait)>0&&(pf.revents&POLLIN)){while(read(in,buf,sizeof buf)>0){}signalled=ub_now_ms();burst=signalled+WATCH_BURST_MS;}
  }else ub_sleep_ms((unsigned)wait);
  now=ub_now_ms();
  if((pid=watch_scan(now,&first))){
   int reported=signalled&&now-signalled<=WATCH_BURST_MS;
   watcher_handle(pid,reported?signalled:first,reported?"reported at its exec":"found by the /proc check");
   burst=0;signalled=0;
  }
 }
}
static pid_t watcher_pid;
static unsigned watcher_restarts;
#ifndef UB_REGION_WATCHER_KILL_MS
#define UB_REGION_WATCHER_KILL_MS 1000ull   /* SIGTERM, then SIGKILL after this */
#endif
/* The watcher is ended without waiting. 1: none runs (reaped now, or not our child);
 * 0: it is ending (SIGTERM sent, SIGKILL after UB_REGION_WATCHER_KILL_MS), reaped by a later call
 * from the module pass or the 1 s step. */
static int watcher_ending;
static unsigned long long watcher_kill_at;
static int watcher_stop(void){
 int status;pid_t r;
 if(watcher_pid>0){
  do{r=waitpid(watcher_pid,&status,WNOHANG);}while(r<0&&errno==EINTR);
  if(!r){
   if(!watcher_ending){kill(watcher_pid,SIGTERM);watcher_ending=1;watcher_kill_at=ub_now_ms()+UB_REGION_WATCHER_KILL_MS;}
   else if(watcher_kill_at&&ub_now_ms()>=watcher_kill_at){kill(watcher_pid,SIGKILL);watcher_kill_at=0;}
   return 0;
  }
  if(r<0&&errno!=ECHILD)return 0;
 }
 watcher_pid=0;watcher_ending=0;return 1;
}
/* A start asked for while the previous watcher is still ending: made by the pass or the step that
 * finds it gone (watcher_start again, its conditions judged then). */
static int watcher_wanted;
static void watcher_start(void){
 static int resident_logged;
 pid_t pid,owner;sigset_t term,old;
 watcher_wanted=1;
 if(!watcher_stop())return;
 watcher_wanted=0;
 /* Never race a pending/installed native launcher. Even unavailable assets
  * use only the PSR20 fallback once a hook might exist. Source polling is
  * retained solely when exact verification or installation failed, or the
  * long-lived launcher process ended and its part tripped. */
 if(bd_launch_part&&!bd_launch_part->tripped&&bd_launch_part->target.verified!=-1&&!bd_launch_part->target.failed)return;
 /* Already changed media-manager code (normally the launcher of an earlier
  * helper run this boot) may still launch apl_bdv with the pre-main loader,
  * which reads the policy published here. A hook might exist: PSR20 only. */
 if(bd_launch_part&&!bd_launch_part->tripped&&bd_launch_part->target.changed_code){
  if(!resident_logged){resident_logged=1;ub_log(ID,UB_ALWAYS,"apl_medm PID%d already has changed launcher code; BD source watcher not started (PSR20 fallback only)",bd_launch_part->target.pid);}
  return;
 }
 resident_logged=0;
 if(bd_region==BD_STOCK||!bdv_file.ok)return;
 sigemptyset(&term);sigaddset(&term,SIGTERM);
 if(sigprocmask(SIG_BLOCK,&term,&old))return;
 /* The owner is taken before fork: a parent that ends before the child's
  * first read would otherwise be replaced by the reaper in both reads. */
 owner=getpid();
 pid=fork();
 if(!pid){
  struct sigaction action;
  memset(&action,0,sizeof action);action.sa_handler=watcher_cancelled;sigemptyset(&action.sa_mask);
  watcher_cancel=0;sigaction(SIGTERM,&action,0);prctl(PR_SET_PDEATHSIG,SIGTERM);
  sigdelset(&old,SIGTERM);sigprocmask(SIG_SETMASK,&old,0);
  if(getppid()!=owner)_exit(0); /* checked after the death signal is armed */
  close_inherited();watcher_run();_exit(0);
 }
 sigprocmask(SIG_SETMASK,&old,0);
 watcher_pid=pid>0?pid:0;
 if(pid<0)ub_log(ID,UB_ALWAYS,"cannot start the BD region watcher; the BD region is set from the main loop only");
}

/* Publish native-loader assets only in RAM. Atomic policy replacement makes
 * each future fork use one complete choice; a failed update removes stale
 * policy rather than silently launching with the previous selection. */
/* The policy the launcher should use now, and the one ready describes. A
 * choice applied by any route but not yet published clears ready (disc_step). */
static int32_t bd_launch_policy(void){return bd_region==BD_AUTO?-1:(int32_t)bd_region_value[bd_region];}
static int32_t bd_launch_published;
static int bd_launch_failed; /* logged once per failure streak; retries stay periodic */
/* A Blu-ray choice whose next-disc policy is not published yet (a failed publish is retried by
 * disc_step); its note says so until it is in place. */
static int menu_publish_pending;
static void publish_done(void){if(menu_publish_pending){menu_publish_pending=0;ub_sys_option_note(UB_SYS_O_BD_REGION,"applies from the next disc on");}}
static int bd_launch_publish(void){
 bd_launch_ready=0;
 if(!bdv_file.ok)return -1;
 if(!ub_native_bd_part()){
  if(!bd_launch_failed++)ub_log(ID,UB_ALWAYS,"no launcher in apl_medm; the BD region uses the best-effort PSR20 fallback");
  publish_done();
  return 1; /* Deliberately unavailable, not a transient publication error. */
 }
 if(ub_native_bd_publish(bd_launch_policy())){
  if(!bd_launch_failed++)ub_log(ID,UB_ALWAYS,"BD pre-main policy unavailable; shared native-loader service will retry");
  return -1;
 }
 bd_launch_published=bd_launch_policy();bd_launch_ready=1;bd_launch_failed=0;
 publish_done();
 return 0;
}
static void launch_step(struct ub_part *p,struct ub_target *t){
 bd_launch_part=p;
 if(!bd_launch_ready)return;
 if(!watcher_stop())return;
 if(bd_launch_armed)return;
 bd_launch_armed=1;bd_launch_pid=t->pid;
 ub_log(ID,UB_ALWAYS,"BD pre-main launcher armed in apl_medm PID%d; applies to subsequent BD starts, current playback unchanged",t->pid);
}
/* The region value the BD in the drive sees, 0 if none or not known yet. */
static uint32_t disc_sees(void){
 if(!bd_present)return 0;
 if(bd_psr==1||bd_psr==2||bd_psr==4||bd_psr==7)return bd_psr;
 if(!bd_player)return 0;
 return decision_mode?region_for(decision_mode,decision_value,bd_player):bd_player;
}
/* The menus' facts: what the Blu-ray in the drive sees and the player's own region (PSR20 values). */
static void region_facts(void){ub_sys_facts_region((uint8_t)disc_sees(),(uint8_t)bd_player);}
/* SYS_SET_OPTION: Blu-ray auto only with bd_auto=1; busy while the previous
 * choice's watcher is still being stopped. */
static int bd_followup,dvd_followup;
static int check(const struct ub_option *o,int value,uint32_t *retry_ms){
 if(!strcmp(o->key,"bd_region")){
  if(value==BD_AUTO&&!bd_auto)return UB_SYS_R_UNAVAILABLE;
  if(bd_followup&&watcher_pid>0){*retry_ms=1000;return -1;}
 }
 return 0;
}
/* Applied and staged by the SYSTEM owner; the follow-up (watcher, launch policy, plans) is the
 * module pass's, never the handler's (it may wait for the watcher to stop). */
static struct ub_module *self(void);
static void set(const struct ub_option *o,int value,uint32_t chg){
 (void)value;(void)chg;
 if(!strcmp(o->key,"bd_region")){bd_followup=1;ub_sys_option_note(UB_SYS_O_BD_REGION,"applying");}
 else dvd_followup=1;
 ub_engage_kick(self());
}
static void followup(void){
 if(dvd_followup){dvd_followup=0;ub_native_plans_refresh();ub_sys_option_note(UB_SYS_O_DVD_REGION,"applies from the next disc on");
  ub_log(ID,UB_ALWAYS,"DVD region chosen in the menu: %s; the code applies from the next disc on",dvd_region_names[dvd_region]);}
 if(!bd_followup||!bdv_file.ok)return;
 if(!watcher_stop()){   /* ending: the next pass or step goes on (it says so only when that takes long) */
  if(!watcher_kill_at)ub_sys_option_note(UB_SYS_O_BD_REGION,"busy stopping the previous operation; retrying");
  return;
 }
 bd_followup=0;
 if(!bd_launch_ready||bd_launch_published!=bd_launch_policy()){
  int published=bd_launch_publish();
  watcher_start();
  if(published<0){menu_publish_pending=1;ub_sys_option_note(UB_SYS_O_BD_REGION,"applied; next-disc policy not published yet (retrying)");}
  else ub_sys_option_note(UB_SYS_O_BD_REGION,"applies from the next disc on");
 }else ub_sys_option_note(UB_SYS_O_BD_REGION,"applies from the next disc on");
 ub_log(ID,UB_ALWAYS,"Blu-ray region chosen in the menu: %s; it applies from the next disc on",bd_region_names[bd_region]);
}
static void pass(struct ub_module *m){(void)m;if(watcher_wanted)watcher_start();followup();region_facts();}
static unsigned count_dir(const char *path){
 static struct ub_dir d;const char *e;unsigned n=0;
 if(ub_dir_open(&d,path))return 0;
 while((e=ub_dir_next(&d)))if(e[0]!='.')n++;
 ub_dir_close(&d);return n;
}
static void dvd_ifo(const char *root){
 char path[512],regions[32];size_t size;unsigned char *b;unsigned mask;
 dvd_allowed=0; /* This disc is unknown until its own VMG has been read. */
 if(disc_path(path,sizeof path,root,"/VIDEO_TS/VIDEO_TS.IFO"))return;
 if(!(b=load(path,&size))){ub_log(ID,UB_INFO,"cannot read %s",path);return;}
 if(size<0x24||memcmp(b,"DVDVIDEO-VMG",12)){ub_log(ID,UB_INFO,"%s: not a VMG IFO",path);free(b);return;}
 mask=b[0x23];dvd_regions(~mask&0xffu,regions,sizeof regions);
 dvd_allowed=~mask&0xffu;
 ub_log(ID,UB_INFO,"DVD: prohibited-region mask 0x%02x, playable in region %s",mask,regions);
 free(b);
}
/* A disc is identified by its index file's size, time and inode; it is
 * analysed once per insertion. The top bit marks a BD. */
#define DISC_BD (1ull<<63)
#define DISC_ROOTS 4
/* /mnt/odd and the extra UDF/ISO 9660 mounts, each with the disc last seen
 * there and, for a DVD, the regions its analysis allowed; the state belongs
 * to the full path, not to a position in the list. mounted: the root is a UDF
 * or ISO 9660 mount in the table now (/mnt/odd stays listed without one). */
struct disc_state { char path[200]; unsigned long long seen; unsigned dvd_mask; int mounted; };
static struct disc_state disc_roots[DISC_ROOTS];
static unsigned disc_count;
/* The root other than self that still shows a disc of that kind, or 0. */
static const struct disc_state *disc_elsewhere(const struct disc_state *self,int bd){
 for(unsigned i=0;i<disc_count;i++)if(&disc_roots[i]!=self&&disc_roots[i].seen&&((disc_roots[i].seen&DISC_BD)!=0)==bd)return &disc_roots[i];
 return 0;
}
/* The disc that was seen here is gone (ejected, or its root vanished). A DVD
 * still mounted elsewhere gets its own analysed regions back. */
/* An auto decision is carried by a launch plan (apl_bdv, apl_meda_dvdv):
 * published in the tick that made it, not one tick later in native_events. */
static unsigned decision_publications;
static void decision_publish(int dvd){
 if(dvd?dvd_region!=DVD_AUTO:bd_region!=BD_AUTO)return;
 decision_publications++;ub_native_plans_refresh();
}
static unsigned dvd_roots(void){unsigned n=0;for(unsigned i=0;i<disc_count;i++)n+=disc_roots[i].seen&&!(disc_roots[i].seen&DISC_BD);return n;}
static void disc_gone(struct disc_state *d){
 const struct disc_state *other;unsigned long long was=d->seen;int publish=-1;
 /* this root no longer counts (dvd_roots) before the plans are rebuilt */
 if(was&DISC_BD){if(!disc_elsewhere(d,1)){decide_clear();bd_present=0;publish=0;}}
 else if(was){
  if(!(other=disc_elsewhere(d,0))){dvd_allowed=0;dvd_decision_files(0);publish=1;}
  else{if(dvd_allowed!=other->dvd_mask){dvd_allowed=other->dvd_mask;ub_log(ID,UB_INFO,"DVD at %s: its own regions apply again",other->path);}
   dvd_decision_files(other->path);publish=1;}
 }
 d->seen=0;d->dvd_mask=0;
 if(publish>=0)decision_publish(publish);
}
static void disc_root(const char *root,struct disc_state *d){
 unsigned long long *seen=&d->seen;
 char path[512];struct ub_stat st;unsigned long long id;
 if(disc_path(path,sizeof path,root,"/BDMV/index.bdmv"))return;
 if(!ub_stat(path,&st)){
  id=(((unsigned long long)st.size<<40)^((unsigned long long)st.mtime<<8)^st.ino)|DISC_BD;
  if(id==*seen)return;
  if(*seen&&!(*seen&DISC_BD))disc_gone(d);   /* a DVD here before: its removal first */
  *seen=id;bd_present=1;ub_log(ID,UB_INFO,"Blu-ray found at %s",root);
  /* a new disc starts from no decision: in stock mode decide_bd sets none, and
   * the previous disc's must not reach this one's PSR20 (bd_step) */
  {int bdj=bd_index(root);unsigned mask=bd_movie_objects(root);decide_clear();decide_bd(mask,bdj);decide_files(root);decision_publish(0);}
  if(disc_path(path,sizeof path,root,"/BDMV/JAR"))return;
  ub_log(ID,UB_INFO,"BD-J: %u entries in BDMV/JAR",count_dir(path));
  return;
 }
 if(disc_path(path,sizeof path,root,"/VIDEO_TS/VIDEO_TS.IFO"))return;
 if(!ub_stat(path,&st)){
  id=((((unsigned long long)st.size<<40)^((unsigned long long)st.mtime<<8)^st.ino)&~DISC_BD)|1;
  if(id==*seen)return;
  if(*seen&DISC_BD)disc_gone(d);              /* a BD here before: its removal first */
  *seen=id;ub_log(ID,UB_INFO,"DVD found at %s",root);dvd_ifo(root);d->dvd_mask=dvd_allowed;
  dvd_decision_files(dvd_allowed?root:0);decision_publish(1);
  return;
 }
 disc_gone(d);
}
/* Rebuilds the root list from the mount table: each previous state follows
 * its path, and a root that disappeared gets its eject handling now. Each
 * root entering or leaving the table is one line whatever the level (the
 * tray's effect in a field report). */
static void disc_rescan(void){
 char line[4096],stream[2048],fresh[DISC_ROOTS][200];
 struct disc_state gone[DISC_ROOTS];unsigned present[DISC_ROOTS]={1},listed[DISC_ROOTS]={0},added=0,lost=0,kept=0;
 /* Keep tracking the built-in drive even before the first complete scan. */
 if(!disc_count){strcpy(disc_roots[0].path,"/mnt/odd");disc_count=1;}
 FILE *f=fopen(UB_REGION_MOUNTS,"r");if(!f)return;
 setvbuf(f,stream,_IOFBF,sizeof stream);
 while(fgets(line,sizeof line,f)){
  char *field=0,*path,*type;unsigned i;
  if(!strchr(line,'\n')&&!feof(f))break;
  if(!strtok_r(line," \t\n",&field))continue;
  path=strtok_r(0," \t\n",&field);type=strtok_r(0," \t\n",&field);
  if(!type||(strcmp(type,"udf")&&strcmp(type,"iso9660")))continue;
  for(i=0;i<disc_count;i++)if(!strcmp(path,disc_roots[i].path))break;
  if(i<disc_count){present[i]=1;listed[i]=1;continue;}
  if(added>=DISC_ROOTS||strlen(path)>=sizeof fresh[0])continue;
  for(i=0;i<added;i++)if(!strcmp(path,fresh[i]))break;
  if(i==added)strcpy(fresh[added++],path);
 }
 int complete=feof(f)&&!ferror(f);fclose(f);
 if(!complete)return;
 /* Existing mounts have priority at capacity, irrespective of table order.
  * Defer all ejects until the surviving roots (and their masks) are in place. */
 for(unsigned i=0;i<disc_count;i++){
  if(disc_roots[i].mounted!=(int)listed[i]){
   disc_roots[i].mounted=(int)listed[i];
   ub_log(ID,UB_ALWAYS,"disc root %s %s",disc_roots[i].path,listed[i]?"appeared":"left the mount table");
  }
  if(present[i])disc_roots[kept++]=disc_roots[i];
  else if(disc_roots[i].seen)gone[lost++]=disc_roots[i];
 }
 disc_count=kept;
 for(unsigned i=0;i<added&&disc_count<DISC_ROOTS;i++){
  struct disc_state *d=&disc_roots[disc_count++];memset(d,0,sizeof *d);strcpy(d->path,fresh[i]);d->mounted=1;
  ub_log(ID,UB_ALWAYS,"disc root %s appeared",d->path);
 }
 for(unsigned i=0;i<lost;i++)disc_gone(&gone[i]);
}
static void disc_step(struct ub_part *p,struct ub_target *t){
 static unsigned rescan,launch_retry;
 (void)p;(void)t;
 if(!ub_native_bd_part())bd_launch_part=0;
 if(bd_launch_part&&bd_launch_part->target.installed)launch_step(bd_launch_part,&bd_launch_part->target);
 if(bd_launch_armed&&bd_launch_part&&
    (bd_launch_part->tripped||bd_launch_part->target.pid!=bd_launch_pid||!bd_launch_part->target.installed)){
  bd_launch_armed=0;
  ub_log(ID,UB_ALWAYS,"BD pre-main launcher no longer active; best-effort watcher restored");watcher_start();
 }
 if(!watcher_pid&&bd_launch_part&&
    (bd_launch_part->tripped||bd_launch_part->target.failed||bd_launch_part->target.verified==-1))watcher_start();
 /* A choice applied without its publication (e.g. a failed or skipped menu
  * publish) must not leave the previous ready policy in force. */
 if(bd_launch_ready&&bd_launch_published!=bd_launch_policy()){bd_launch_ready=0;launch_retry=0;watcher_start();}
 if(!bd_launch_ready&&bdv_file.ok&&ub_native_bd_part()){
  if(!launch_retry){bd_launch_publish();launch_retry=9;}
  else launch_retry--;
 }
 if(watcher_wanted)watcher_start();                  /* one asked for while the previous was ending */
 if(watcher_pid>0&&!watcher_ending&&waitpid(watcher_pid,0,WNOHANG)==watcher_pid){
  watcher_pid=0;
  if(watcher_restarts++<5){ub_log(ID,UB_ALWAYS,"BD region watcher ended; started again");watcher_start();}
 }
 /* Try /mnt/odd and every UDF or ISO 9660 mount, refreshed every 10 s (the
  * log module records the mount table itself). */
 if(!rescan--){rescan=9;disc_rescan();}
 for(unsigned i=0;i<disc_count;i++)disc_root(disc_roots[i].path,&disc_roots[i]);
 followup();
 region_facts();
}

static const struct ub_option options[]={
 {"bd_region",BD_AUTO,BD_ABC,&bd_region,bd_region_names,UB_SYS_O_BD_REGION},
 {"bd_auto",0,1,&bd_auto,0,0},
 {"dvd_region",DVD_STOCK,DVD_FREE,&dvd_region,dvd_region_names,UB_SYS_O_DVD_REGION},
 {0,0,0,0,0,0}
};
static const struct ub_module_bus bus={0,0,0,0,0,0,0,0,0,pass};

static struct ub_part parts[]={
 {"bd","apl_bdv",BDV_SHA256,0,0,0,bd_step,{0},0,0,bd_plan},
 {"dvd","apl_meda_dvdv",DVDV_SHA256,0,0,0,dvd_step,{0},0,0,dvd_plan},
 {"disc",0,0,0,0,0,disc_step,{0},0,0,0},
};
/* The verified files: apl_bdv for the watcher, libnavi_api.so as the DVD
 * plan's module (its identity, and its hash against the patch variant). */
#define REMEMBER(f,st) do{(f).dev=(st).dev;(f).ino=(st).ino;(f).size=(st).size;(f).mtime=(st).mtime;(f).ok=1;}while(0)
static void start(struct ub_module *m){
 char h[65];struct ub_stat st;
 (void)m;
 bd_launch_part=ub_native_bd_part();
 if(bd_region==BD_AUTO&&!bd_auto){bd_region=BD_STOCK;ub_log(ID,UB_ALWAYS,"bd_region=auto needs bd_auto=1; the Blu-ray region is left to the player (stock)");}
 if(ub_hash_file(DVDV_PATH,h)||!ub_firmware_match(h,DVDV_SHA256)||ub_stat(DVDV_PATH,&st))ub_log(ID,UB_ALWAYS,DVDV_PATH " differs from 1.82 and 1.85 or is missing; DVD region off");
 else REMEMBER(dvdv_file,st);
 if(ub_hash_file(NAVI_PATH,h)||!ub_firmware_match(h,NAVI_SHA256)||ub_stat(NAVI_PATH,&st))ub_log(ID,UB_ALWAYS,NAVI_PATH " differs from 1.82 and 1.85 or is missing; DVD region off");
 else{REMEMBER(navi_file,st);memcpy(navi_sha,h,sizeof navi_sha);}
 ub_sys_avail(UB_SYS_O_DVD_REGION,dvdv_file.ok&&navi_file.ok);
 {int v=ub_hash_file(BDV_PATH,h)?0:ub_firmware_match(h,BDV_SHA256);
  if(!v||ub_stat(BDV_PATH,&st)){ub_log(ID,UB_ALWAYS,BDV_PATH " differs from 1.82 and 1.85 or is missing; BD region guard off");return;}
  if(v==185){bdv_region_addr=BDV_REGION_ADDR+BDV_185_SHIFT;bdv_psr20_addr=BDV_PSR20_ADDR+BDV_185_SHIFT;ub_log(ID,UB_ALWAYS,BDV_PATH " is the 1.85 build; BD region uses the +0xF0 data addresses (not confirmed on a player)");}
  REMEMBER(bdv_file,st);}
 ub_sys_avail(UB_SYS_O_BD_REGION,1);
 bd_launch_publish();watcher_start();
}
struct ub_module ub_module_region={
 ID,"Region: BD region chosen per disc (bd_region), DVD region (dvd_region, best effort), disc region diagnostics",
 1,options,start,parts,sizeof parts/sizeof *parts,0,0,&bus,check,set
};
static struct ub_module *self(void){return &ub_module_region;}
