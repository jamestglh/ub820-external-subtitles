/* Helper's subtitle model in the apl_meda_bdplay controller (one
 * engine), through the real backend.c with the test
 * engine (fake_engine.h) in TEXT's place:
 *   - D and the player's Synchronization row (no window: D := 1000 * s', the
 *     kept record's sync field 0), the window excluding the row, play_dat b3;
 *   - the live edit of D (BEGIN/PREVIEW/CANCEL/COMMIT, the helper's answer);
 *   - D following the source: another file, the disc memory's file, a refused
 *     selection;
 *   - interleavings at exact points (the row edit and a change of source, BEGIN's
 *     baseline), receipts (one per request, bound to sender and destination,
 *     kept per class);
 *   - the firmware's hooks with and without an engine, the Open's choice of
 *     file (remembered, missing, hidden), and the owner's one silent retry;
 *   - the Folders view hiding '.' files. */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
static char play_path[160],lock_path[160];
#define UB_PLAY_DAT play_path
#define UB_PLAY_LOCK lock_path
#include "tests/hosts/bdplay/bdplay_units.h"
#include "tests/hosts/bdplay/picker_world.h"
#include "tests/hosts/bdplay/hint_fixture.h"
#include "fake_engine.h"
#include "tests/hosts/bdplay/prod_fake.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the Folders view ------------------------------------------------------ */
static const char *dir_names[]={".ub820_fallback.srt","a.srt",".hidden","System Volume Information","Films",0};
static const unsigned char dir_types[]={8,8,4,4,4};
static unsigned dir_next;
int UFS_OpenDir(const char *p,uint32_t *h){(void)p;*h=1;dir_next=0;return 0;}
int UFS_ReadDir(uint32_t h,void *rec,void **res){
 unsigned char *r=rec;(void)h;
 if(!dir_names[dir_next]){*res=0;return 0;}
 r[10]=dir_types[dir_next];snprintf((char *)r+11,0x100,"%s",dir_names[dir_next]);dir_next++;*res=rec;return 0;
}
int UFS_CloseDir(uint32_t h){(void)h;return 0;}

/* ---- the fixture ---------------------------------------------------------- */
static uint64_t my_born;
static uint32_t clock_v=1027;static unsigned char loaded_v;
static void playdat_reset_on(int on){
 unsigned char rec[8]={(unsigned char)-8,0,0,0,0,1,0,0};int fd=open(play_path,O_WRONLY|O_CREAT|O_TRUNC,0600);
 rec[5]=(unsigned char)on;
 assert(fd>=0&&write(fd,rec,8)==8);close(fd);
}
static void playdat_reset(void){playdat_reset_on(1);}
/* the display fact the controller staged for engage since the last look: its on, -1 none */
static int display_record(void){return prod_display();}
static int playdat_b3(void){unsigned char rec[8];int fd=open(play_path,O_RDONLY);assert(fd>=0&&read(fd,rec,8)==8);close(fd);return (signed char)rec[3];}
static int playdat_b5(void){unsigned char rec[8];int fd=open(play_path,O_RDONLY);assert(fd>=0&&read(fd,rec,8)==8);close(fd);return rec[5];}
/* engage's start-up hint for this process (the controller's test seam answers every ask with it) */
static void hint(uint32_t flags,const char *autoload,int32_t ms){hint_fixture(flags,0,autoload,ms);}
static void setup(void){
 struct ub_api a;memset(&a,0,sizeof a);a.clock=&clock_v;a.loaded=&loaded_v;
 ub_test_bind(&a);ub_test_reset();fe_use();fe.refuse="bad";loaded_v=0;
 ub_test_prod(1);prod_seen=0;hint(UB_HINT_D_MEMORY,0,0);   /* an engage that admits the facts; a disc with a memory */
 playdat_reset();
 ub_test_ctl_lock();bd.brightness.seed_ok=1;ub_test_ctl_unlock();
}
static void session_close(void){(void)ub_hook_session_end(0);}
/* a playback ACTIVE without an Open's job, with a disc memory (its Open's hint would give the disc id: H1) */
static void playback(void){
 ub_test_playback();ub_test_tick();
 ub_test_ctl_lock();sm_disc(bd.gen,"0123456789abcdef0123456789abcdef");ub_test_ctl_unlock();
}
/* the firmware's Open, and the controller's next tick (the test engine reads a file at its start) */
static int hook_open(const char *p){int rc=ub_hook_open(p);ub_test_tick();return rc;}
/* the popup's External row as the firmware runs it (0x18544: b5 toggled, then the
 * display wrapper on this thread) */
static int popup_on;
static int popup_original(int how){(void)how;return ub_hook_set_display(popup_on?0u:1u);}
static void popup(int on){popup_on=on;ub_original_srt_toggle=popup_original;assert(!ub_hook_srt_toggle(1));}
static struct ub_sub_state st;static uint32_t seqn=100;
/* a request as the menu sends it; the answer by seq (a SELECT / RELOAD: accepted) */
static int request_raw(uint32_t op,const char *path){
 struct ub_sub_req r;memset(&r,0,sizeof r);r.seq=++seqn;r.epoch=bd.state.epoch;r.op=op;
 if(path)copy(r.path,path,sizeof r.path);
 return ub_test_process(&r,&st);
}
/* ... and an accepted SELECT / RELOAD settled by the controller's next tick (the test engine
 * reads a file at its start unless a case says otherwise) */
static int request(uint32_t op,const char *path){
 int rc=request_raw(op,path);
 if(rc==UB_OK&&(op==UB_SUB_SELECT||op==UB_SUB_RELOAD)){
  const struct ub_sub_receipt *r;
  ub_test_tick();ub_test_refresh(&st);
  r=ub_receipt_find(&st,seqn);
  if(r&&r->outcome==UB_BUS_O_REFUSED)rc=r->result;   /* refused by its probe: its receipt (deferred since 6d) */
 }
 return rc;
}
static const struct ub_sub_receipt *receipt(uint32_t id){ub_test_refresh(&st);return ub_receipt_find(&st,id);}
static uint32_t edit_id,edit_ids;
/* an EDIT_* request (the edit's client names its id at BEGIN) */
static int live(uint32_t op,uint32_t param,int32_t value){
 struct ub_sub_req r;memset(&r,0,sizeof r);r.seq=++seqn;r.epoch=bd.state.epoch;r.op=op;
 r.live.edit=op==UB_SUB_EDIT_BEGIN?++edit_ids:edit_id;r.live.value=value;r.live.param=param;
 int rc=ub_test_process(&r,&st);
 if(op==UB_SUB_EDIT_BEGIN&&rc==UB_OK)edit_id=r.live.edit;
 return rc;
}
static void list_files(const char *a,const char *b,const char *c){
 const char *p[3]={a,b,c};bd.state.count=0;
 for(unsigned i=0;i<3;i++)if(p[i]){bd.state.items[bd.state.count].kind=UB_KIND_FILE;copy(bd.state.items[bd.state.count].path,p[i],UB_PATH_BYTES);bd.state.count++;}
}
/* the newest sync fact or COMMIT sent since the last look: its D and file (and whether it was the COMMIT) */
static int sync_sent(int32_t ms,const char *path,int commit,uint32_t *ticket){
 struct ub_submem_delta d;int c=0;
 if(!prod_submem(UB_SUBMEM_SYNC,&d,&c,ticket))return 0;
 prod_mark();
 return d.sync_ms==ms&&!strcmp(d.file,path)&&c==commit;
}
static void set_d(int32_t ms){ub_test_ctl_lock();(void)sync_set(ms);ub_test_ctl_unlock();}

/* ---- D and the player's row, the window ------------------------------------ */
static void row_and_window(unsigned *cases){
 setup();
 assert(!hook_open("/mnt/usb/sub/sub.srt")&&fe.want&&!strcmp(fe.path,"/mnt/usb/sub/sub.srt"));
 {int32_t r[5]={0,1,8,1,5};assert(!ub_hook_set_attr(r));}   /* the whole record after Open: b3 5 */
 assert(fe.attrs[1]==1&&fe.attrs[2]==8&&fe.attrs[3]==1&&fe.attrs[4]==0&&sync_now()==0&&bd.settings.rec[4]==0);(*cases)++;
 {int32_t r[5]={4,0,0,0,3};assert(!ub_hook_set_attr(r));}
 assert(fe.attrs[4]==0&&sync_now()==3000&&fe.sync_ms==3000);(*cases)++;
 /* the row's commit (as OK in the window), for the source */
 ub_test_tick();ub_test_flush();
 assert(sync_sent(3000,"/mnt/usb/sub/sub.srt",0,0));   /* a stage (LATER), no receipt */
 assert(bd.state.sync_save==UB_SYNC_SAVE_LATER&&bd.sync_memory.active&&bd.sync_memory.ms==3000&&!strcmp(bd.sync_memory.path,"/mnt/usb/sub/sub.srt"));
 assert(playdat_b3()==3);(*cases)++;                       /* b3: the nearest seconds of D */
 /* the window's edit is open: the row does not edit D */
 assert(live(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK);
 ub_test_tick();assert(bd.sync_window);
 {int32_t r[5]={4,0,0,0,7};assert(!ub_hook_set_attr(r));}
 assert(sync_now()==3000&&!(bd.sm.pend&UB_SUBMEM_SYNC));
 ub_test_tick();assert(playdat_b3()==0);                   /* with the window b3 is 0 */
 {struct ub_sub_state s;ub_test_refresh(&s);assert(s.sync_caps&UB_STATUS_SYNC_WINDOW&&s.sync_ms==3000);}
 /* the edit ends: the row edits D again (on the player a marker file once outlived the window) */
 assert(live(UB_SUB_EDIT_CANCEL,UB_LIVE_SYNC,0)==UB_OK&&!bd.sync_window);
 {int32_t r[5]={4,0,0,0,4};assert(!ub_hook_set_attr(r));}
 assert(sync_now()==4000);ub_test_tick();
 {struct ub_sub_state s;ub_test_refresh(&s);assert(!(s.sync_caps&UB_STATUS_SYNC_WINDOW));}(*cases)++;
 session_close();
}
/* ---- the live edit of D ---------------------------------------------------- */
static void live_edit(unsigned *cases){
 setup();
 assert(!hook_open("/mnt/usb/sub/sub.srt"));assert(!ub_hook_set_display(0));
 assert(live(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK&&st.edit_param==UB_LIVE_SYNC&&st.brightness_phase==UB_SUB_PHASE_PREVIEW);
 assert(live(UB_SUB_EDIT_BEGIN,UB_LIVE_BRIGHTNESS,0)==UB_BUSY);                   /* one edit at a time */
 assert(live(UB_SUB_EDIT_PREVIEW,UB_LIVE_BRIGHTNESS,50)==UB_STALE);                /* not this edit's parameter */
 assert(live(UB_SUB_EDIT_PREVIEW,UB_LIVE_SYNC,-1500)==UB_OK&&sync_now()==-1500&&st.sync_ms==-1500&&fe.sync_ms==-1500);
 assert(live(UB_SUB_EDIT_PREVIEW,UB_LIVE_SYNC,300010)==UB_BAD_PATH&&sync_now()==-1500);
 assert(live(UB_SUB_EDIT_CANCEL,UB_LIVE_SYNC,0)==UB_OK&&sync_now()==0&&st.brightness_phase==UB_SUB_PHASE_NONE);
 ub_test_flush();assert(!prod_submem(UB_SUBMEM_SYNC,0,0,0));(*cases)++;                        /* a preview is never saved */
 assert(live(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK);
 assert(live(UB_SUB_EDIT_PREVIEW,UB_LIVE_SYNC,2504)==UB_OK&&sync_now()==2500);   /* 10 ms steps */
 assert(live(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,1000)==UB_SUB_E_LAG&&st.brightness_phase==UB_SUB_PHASE_PREVIEW);   /* not the preview in effect: LAG, the edit stays */
 assert(live(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,2500)==UB_OK&&st.brightness_phase==UB_SUB_PHASE_COMMIT&&st.sync_save==UB_SYNC_SAVE_SAVING);
 {uint32_t tk=0;ub_test_flush();ub_test_flush();assert(sync_sent(2500,"/mnt/usb/sub/sub.srt",1,&tk));   /* the COMMIT */
  ub_test_tick();assert(bd.state.brightness_phase==UB_SUB_PHASE_COMMIT);                  /* no receipt yet */
  prod_commit_receipt(tk,UB_STORE_SAVED,0,7);ub_test_tick();}
 assert(bd.brightness.phase==UB_SUB_PHASE_NONE&&bd.state.sync_save==UB_SYNC_SAVE_SAVED&&!strcmp(bd.state.message,"Synchronization saved"));
 assert(bd.state.sync_saved.saved==UB_SYNC_SAVE_SAVED&&bd.state.sync_saved.media_gen==7&&bd.state.sync_saved.value_ms==2500);
 assert(bd.sync_memory.ms==2500&&!strcmp(bd.sync_memory.path,"/mnt/usb/sub/sub.srt"));(*cases)++;
 /* a file change ends a preview (its D was for the old file) */
 list_files("/mnt/usb/sub/sub.srt","/mnt/usb/sub/B.srt",0);
 assert(live(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK&&live(UB_SUB_EDIT_PREVIEW,UB_LIVE_SYNC,700)==UB_OK);
 assert(request(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK&&bd.brightness.phase==UB_SUB_PHASE_NONE);
 assert(live(UB_SUB_EDIT_PREVIEW,UB_LIVE_SYNC,900)==UB_STALE);(*cases)++;
 /* a preview does not cross a session (the next Open would make its requests stale) */
 assert(live(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK&&live(UB_SUB_EDIT_PREVIEW,UB_LIVE_SYNC,-4440)==UB_OK&&sync_now()==-4440);
 assert(!ub_hook_close()&&!hook_open("/mnt/usb/sub/B.srt")&&bd.brightness.phase==UB_SUB_PHASE_NONE&&sync_now()==0);(*cases)++;
 /* P3: a COMMIT engage has not answered ends after UB_SYNC_COMMIT_WAIT_MS (25 s, before the bus's 30 s): D
  * stays, the save UNKNOWN ("may not have completed"), the slot free; the store's later receipt is not shown; while
  * that COMMIT is still open at engage, the next save is staged (never a second COMMIT behind it), also UNKNOWN */
 {uint64_t now;uint32_t tk=0;
  prod_mark();
  assert(live(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK&&live(UB_SUB_EDIT_PREVIEW,UB_LIVE_SYNC,620)==UB_OK);
  assert(live(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,620)==UB_OK);ub_test_tick();assert(bd.brightness.phase==UB_SUB_PHASE_COMMIT);
  ub_test_flush();ub_test_flush();assert(sync_sent(620,"/mnt/usb/sub/B.srt",1,&tk)&&bd.sm.commit.ticket==tk);
  assert(!ub_payload_now_ms(&now));ub_test_ctl_lock();bd.sm.commit.scope.due-=UB_SYNC_COMMIT_WAIT_MS+1u;
  (void)sync_set(-300);ub_test_ctl_unlock();   /* D moved meanwhile (another playback's file, the row): the receipt names the committed D */
  ub_test_tick();assert(bd.brightness.phase==UB_SUB_PHASE_NONE&&bd.state.sync_save==UB_SYNC_SAVE_UNKNOWN&&bd.state.sync_saved.value_ms==620&&
                        bd.state.sync_saved.saved==UB_SYNC_SAVE_UNKNOWN&&strstr(bd.state.message,"may not have completed"));
  ub_test_ctl_lock();(void)sync_set(620);ub_test_ctl_unlock();
  assert(live(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK&&live(UB_SUB_EDIT_PREVIEW,UB_LIVE_SYNC,640)==UB_OK&&live(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,640)==UB_OK);
  ub_test_flush();ub_test_flush();assert(sync_sent(640,"/mnt/usb/sub/B.srt",0,0));   /* staged: the first COMMIT is still open */
  ub_test_tick();assert(bd.brightness.phase==UB_SUB_PHASE_NONE&&bd.state.sync_save==UB_SYNC_SAVE_UNKNOWN&&bd.state.sync_saved.value_ms==640);
  prod_commit_receipt(tk,UB_STORE_SAVED,0,9);ub_test_tick();   /* the first's late receipt: not shown, the slot at engage free */
  assert(bd.state.sync_saved.saved==UB_SYNC_SAVE_UNKNOWN&&bd.state.sync_saved.value_ms==640&&!bd.sm.commit.ticket);
  assert(live(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK&&live(UB_SUB_EDIT_CANCEL,UB_LIVE_SYNC,0)==UB_OK);}(*cases)++;
 /* BEGIN needs a subtitle */
 session_close();
 setup();assert(live(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_NO_ENGINE);(*cases)++;
}
/* ---- D follows the source -------------------------------------------------- */
static void follow_source(unsigned *cases){
 setup();
 hint(UB_HINT_D_AUTOLOAD|UB_HINT_D_MEMORY,"/mnt/usb/sub/utf8.srt",-2750);
 assert(!hook_open(UB_DEFAULT_SRT)&&!strcmp(fe.path,"/mnt/usb/sub/utf8.srt")&&sync_now()==-2750&&fe.sync_ms==-2750);(*cases)++;   /* the memory's file, its D */
 assert(!ub_hook_set_display(0));
 list_files("/mnt/usb/sub/utf8.srt","/mnt/usb/sub/B.srt","/mnt/usb/sub/bad_utf8.srt");
 set_d(400);assert(request(UB_SUB_RELOAD,0)==UB_OK&&sync_now()==400&&fe.sync_ms==400);(*cases)++;          /* the same file: D kept */
 assert(request(UB_SUB_SELECT,"/mnt/usb/sub/bad_utf8.srt")==UB_PARSE_ERROR&&!strcmp(bd.current_path,"/mnt/usb/sub/utf8.srt")&&sync_now()==400&&fe.want);(*cases)++;   /* refused: D and the subtitle kept */
 assert(request(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK&&!strcmp(bd.current_path,"/mnt/usb/sub/B.srt")&&sync_now()==0);(*cases)++;   /* another file: 0 */
 /* the disc's entry is B now (the helper's rule): back to utf8.srt is 0 too */
 assert(!strcmp(bd.sync_memory.path,"/mnt/usb/sub/B.srt")&&!bd.sync_memory.ms);
 assert(request(UB_SUB_SELECT,"/mnt/usb/sub/utf8.srt")==UB_OK&&sync_now()==0);(*cases)++;
 /* a memory that holds the file chosen (a commit for it): its D */
 ub_test_ctl_lock();copy(bd.sync_memory.path,"/mnt/usb/sub/B.srt",sizeof bd.sync_memory.path);bd.sync_memory.ms=1230;ub_test_ctl_unlock();
 assert(request(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK&&sync_now()==1230&&fe.sync_ms==1230);(*cases)++;
 /* no disc memory: every other file starts at 0 */
 session_close();
 setup();hint(0,0,0);assert(!hook_open("/mnt/usb/sub/sub.srt"));list_files("/mnt/usb/sub/sub.srt","/mnt/usb/sub/B.srt",0);
 set_d(900);assert(request(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK&&sync_now()==0&&!bd.sync_memory.active);(*cases)++;
 session_close();
}
/* ---- the Folders view ------------------------------------------------------ */
static void folders_view(unsigned *cases){
 setup();
 assert(request(UB_SUB_Q_LIST,"/mnt/usb/sub")==UB_OK);
 assert(st.count==3&&!strcmp(st.items[0].name,"..")&&!strcmp(st.items[1].name,"Films")&&!strcmp(st.items[2].name,"a.srt"));(*cases)++;
}
/* ---- the firmware's hooks and the Open's choice of file ------------------- */
static void hooks_and_open(unsigned *cases){
 /* no engine: Set_Attr and Set_DisplayMode answer 3 as stock does without a file; the
  * record is kept for the engine that comes, the original is never called */
 setup();playback();
 {int32_t r[5]={3,0,0,2,0};assert(ub_hook_set_attr(r)==3&&bd.settings.rec[3]==2&&(bd.settings.mask&8u));}
 assert(ub_hook_set_display(0)==3&&ub_hook_draw(5)==3);(*cases)++;
 /* a natural Open whose file cannot be read: 3, nothing loaded, the session open for the menu */
 fe.probe_rc=-2;assert(hook_open("/mnt/usb/sub/sub.srt")==3&&!eng_now()&&!loaded_v&&ub_life_live());
 /* ... whose engine cannot start: 3, the engine stopped */
 fe.probe_rc=0;fe.start_rc=-1;assert(hook_open("/mnt/usb/sub/sub.srt")==3&&!eng_now()&&!loaded_v);
 fe.start_rc=0;(*cases)++;
 /* a natural Open starts with the display off: the firmware's Set_DisplayMode follows */
 assert(!hook_open("/mnt/usb/sub/sub.srt")&&eng_now()==&fake_engine&&loaded_v==1&&!fe_shown());
 assert(!ub_hook_set_display(0)&&fe_shown()&&ub_hook_draw(5)==0&&(ub_test_clock_pump(),fe.coarse_calls==1)&&fe.ticks==225000u);(*cases)++;
 /* ... and its later switches (a STOP's Off, a PLAY's On) move the engine and the status,
  * never the intent, which the Open read from play_dat b5 (as on the player,
  * B1) */
 assert(!ub_hook_set_display(1)&&!fe_shown()&&display_intent());
 {struct ub_sub_state s1;ub_test_refresh(&s1);assert(s1.active&&!s1.enabled&&s1.display_intent==1);}
 assert(!ub_hook_set_display(0)&&fe_shown()&&display_intent());
 {struct ub_sub_state s1;ub_test_refresh(&s1);assert(s1.active&&s1.enabled);}(*cases)++;
 /* Close: the engine stops, the original is never called; the loaded byte is stock's to clear after Close
  * returns 0 (F1), Helper never writes it in an ending */
 assert(!ub_hook_close()&&!eng_now()&&!fe.want&&loaded_v==1);(*cases)++;
 session_close();
 /* the remembered file that cannot be read: its notice, no subtitles, never sub.srt (the owner's rule) */
 setup();hint(UB_HINT_D_AUTOLOAD|UB_HINT_D_MEMORY,"/mnt/usb/sub/bad_gone.srt",500);
 {int s0=fe.starts;assert(hook_open(UB_DEFAULT_SRT)==3&&!eng_now()&&fe.starts==s0&&!bd.hint_autoload[0]&&bd.hint_failed);}
 assert(!strcmp(bd.state.message,UB_REMEMBERED_MISSING));(*cases)++;
 session_close();
 /* an older Helper's hidden conversion file is never a remembered source */
 setup();hint(UB_HINT_D_AUTOLOAD|UB_HINT_D_MEMORY,"/mnt/usb/sub/.ub820_fallback.srt",500);
 assert(!hook_open(UB_DEFAULT_SRT)&&!strcmp(fe.path,UB_DEFAULT_SRT)&&!bd.hint_autoload[0]);
 list_files("/mnt/usb/sub/.ub820_fallback.srt",0,0);
 assert(request(UB_SUB_SELECT,"/mnt/usb/sub/.ub820_fallback.srt")==UB_BAD_PATH&&!strcmp(bd.current_path,UB_DEFAULT_SRT));(*cases)++;
 session_close();
}
/* ---- the owner's one silent retry, TEXT's place ---------- */
static void one_retry(unsigned *cases){
 uint32_t s1;
 setup();assert(!hook_open("/mnt/usb/sub/sub.srt"));assert(!ub_hook_set_display(0));set_d(-700);
 s1=fe.session;
 copy(bd.state.message,"kept",sizeof bd.state.message);fe.failed=1;
 ub_test_tick();
 assert(fe.session==s1+1&&fe.want&&fe_shown()&&fe.sync_ms==-700&&!bd.state.recover_engine&&!strcmp(bd.state.message,"kept"));(*cases)++;   /* retried once */
 fe.failed=1;ub_test_tick();                                                                  /* the retry fails too */
 assert(fe.session==s1+1&&bd.state.recover_engine==UB_RECOVER_TEXT&&bd.state.recover_session==s1+1&&strstr(bd.state.message,"choose the file again"));
 ub_test_tick();assert(fe.session==s1+1&&bd.state.recover_engine==UB_RECOVER_TEXT);              /* no second retry */
 assert(request(UB_SUB_Q_LIST,"/mnt/usb/sub")==UB_OK);ub_test_tick();assert(bd.state.recover_engine==UB_RECOVER_TEXT);   /* kept over a LIST */
 list_files("/mnt/usb/sub/sub.srt",0,0);
 assert(request(UB_SUB_SELECT,"/mnt/usb/sub/sub.srt")==UB_OK);ub_test_tick();
 assert(bd.state.recover_engine==UB_RECOVER_NONE&&!bd.state.recover_session&&fe.session==s1+2);(*cases)++;   /* chosen again */
 session_close();
 /* not while playback ends: the failure seen in the same pass as the end (E1-E3 between two of the controller's
  * passes, L14): no retry, the engine settled */
 setup();assert(!hook_open("/mnt/usb/sub/sub.srt"));s1=fe.session;
 ub_test_ctl_lock();(void)ub_hook_session_end(0);fe.failed=1;cand_tick();engine_failure_tick();
 assert(fe.session==s1&&!bd.state.recover_engine);ub_test_ctl_unlock();
 assert(fe.session==s1&&!fe.want&&!eng_now()&&!bd.state.recover_engine);(*cases)++;
}
/* ---- interleavings at exact points and receipts ---------------------------- */
static int seam_where,seam_hits,seam_lock_held;
static pthread_t seam_thread;static int seam_thread_on;
static void *row_thread(void *p){int32_t r[5]={4,0,0,0,5};(void)p;(void)ub_hook_set_attr(r);return 0;}
static int begin_rc=-1;
static void *begin_thread(void *p){(void)p;begin_rc=live(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0);return 0;}
static void seam_join(void){if(seam_thread_on==1)pthread_join(seam_thread,0);seam_thread_on=0;}
static void seam(int where){
 if(where!=seam_where)return;
 seam_hits++;
 if(where==3){
  /* inside the install: a row edit the player sends now (another thread) is a post; it cannot land before the
   * new source and D (the controller applies it after this step) */
  seam_thread_on=!pthread_create(&seam_thread,0,row_thread,0);
  if(seam_thread_on){pthread_join(seam_thread,0);seam_thread_on=2;}   /* ran and joined */
  seam_lock_held=sync_now()!=5000;   /* posted, not applied */
 }
 if(where==9){seam_thread_on=!pthread_create(&seam_thread,0,begin_thread,0);}   /* BEGIN arrives while the row is past its check */
 if(where==11)seam_lock_held=sync_now()==bd.brightness.sync_base;   /* the baseline is D of this one step */
}
static void interleavings(unsigned *cases){
 /* the row edit and the change of source never
  * interleave: the row edit is a post, applied by the controller after the
  * install's step, so it belongs to the new source */
 setup();assert(!hook_open("/mnt/usb/sub/sub.srt"));list_files("/mnt/usb/sub/sub.srt","/mnt/usb/sub/B.srt",0);
 seam_where=3;seam_hits=0;seam_lock_held=0;seam_thread_on=0;ub_test_switch_seam=seam;
 assert(request(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK);
 ub_test_switch_seam=0;assert(seam_thread_on);seam_join();
 assert(seam_hits==1&&seam_lock_held&&sync_now()==5000);    /* deferred inside the switch; then the row edit is B's */
 /* C.17: B was still being read when the row edit was accepted: D applies at once, and the edit is parked with B's
  * candidate and recorded for the disc once B opens (a LATER stage, never a COMMIT) */
 ub_test_tick();ub_test_flush();ub_test_flush();
 assert(sync_sent(5000,"/mnt/usb/sub/B.srt",0,0)&&sync_now()==5000);
 (*cases)++;
 /* a row edit for A staged before a change of source (same
  * worker iteration) is A's */
 {int32_t r[5]={4,0,0,0,2};assert(!ub_hook_set_attr(r)&&sync_now()==2000);}
 assert(request(UB_SUB_SELECT,"/mnt/usb/sub/sub.srt")==UB_OK&&sync_now()==0);
 ub_test_flush();ub_test_flush();
 assert(sync_sent(2000,"/mnt/usb/sub/B.srt",0,0));(*cases)++;
  /* a save for A made before B was chosen leaves the memory's B (the mirror follows the
   * save at once, while its source is current, and B's choice after it) */
 {int32_t r[5]={4,0,0,0,2};assert(!ub_hook_set_attr(r));}ub_test_tick();ub_test_flush();   /* a save for sub.srt */
 ub_test_ctl_lock();bd.sync_memory.active=1;ub_test_ctl_unlock();
 assert(request(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK&&!strcmp(bd.sync_memory.path,"/mnt/usb/sub/B.srt"));
 ub_test_tick();ub_test_flush();
 assert(!strcmp(bd.sync_memory.path,"/mnt/usb/sub/B.srt")&&!bd.sync_memory.ms);(*cases)++;
 /* a RELOAD of the same file keeps D */
 set_d(1230);assert(request(UB_SUB_RELOAD,0)==UB_OK&&sync_now()==1230&&fe.sync_ms==1230);(*cases)++;
 /* a refused selection keeps the current file's D and its live edit */
 list_files("/mnt/usb/sub/B.srt","/mnt/usb/sub/bad_utf8.srt",0);
 assert(live(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK&&live(UB_SUB_EDIT_PREVIEW,UB_LIVE_SYNC,830)==UB_OK);
 assert(request(UB_SUB_SELECT,"/mnt/usb/sub/bad_utf8.srt")==UB_PARSE_ERROR&&sync_now()==830&&bd.brightness.phase==UB_SUB_PHASE_PREVIEW);
 assert(live(UB_SUB_EDIT_CANCEL,UB_LIVE_SYNC,0)==UB_OK&&sync_now()==1230);(*cases)++;
 session_close();
 /* BEGIN's baseline and the row's exclusion are one step of the
  * controller: a row edit past its check (another thread's BEGIN arriving then) is wholly before
  * BEGIN, so Cancel restores the row's D (the value the row also staged for saving) */
 setup();assert(!hook_open("/mnt/usb/sub/sub.srt"));
 seam_where=11;seam_lock_held=0;ub_test_switch_seam=seam;
 assert(live(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK&&seam_lock_held);ub_test_switch_seam=0;   /* captured in one step */
 assert(live(UB_SUB_EDIT_CANCEL,UB_LIVE_SYNC,0)==UB_OK);
 seam_where=9;seam_thread_on=0;begin_rc=-1;ub_test_switch_seam=seam;
 {int32_t r[5]={4,0,0,0,6};assert(!ub_hook_set_attr(r));}ub_test_switch_seam=0;seam_join();
 assert(begin_rc==UB_OK&&sync_now()==6000&&bd.brightness.sync_base==6000);
 assert(live(UB_SUB_EDIT_CANCEL,UB_LIVE_SYNC,0)==UB_OK&&sync_now()==6000);(*cases)++;
 /* R9: a request that names another playback is refused before any effect; one that names this one is
  * taken, and every answer is in the controller's ring once */
 list_files("/mnt/usb/sub/sub.srt",0,0);
 {struct ub_sub_req r;int32_t d0=sync_now();
  memset(&r,0,sizeof r);r.seq=++seqn;r.epoch=bd.state.epoch+1;r.op=UB_SUB_RELOAD;
  assert(ub_test_process(&r,&st)==UB_SUB_E_PLAYBACK&&sync_now()==d0&&!bd.cand.phase);
  {const struct ub_sub_receipt *rc=ub_receipt_find(&st,r.seq);assert(rc&&rc->outcome==UB_BUS_O_REFUSED&&rc->result==UB_SUB_E_PLAYBACK);}
  assert(request(UB_SUB_SELECT,"/mnt/usb/sub/sub.srt")==UB_OK);
  {const struct ub_sub_receipt *rc=ub_receipt_find(&st,seqn);assert(rc&&rc->outcome==UB_BUS_O_APPLIED&&rc->op==UB_SUB_SELECT);}}
 {unsigned i,j;for(i=0;i<UB_SUB_RECEIPTS;i++)for(j=i+1;j<UB_SUB_RECEIPTS;j++)assert(!st.receipts[i].id||st.receipts[i].id!=st.receipts[j].id);}
 (*cases)++;
 session_close();
}
/* ---- the readiness receipt and the previous file ---- */
static void commit_file(const char *path,int32_t d,int display){
 list_files(path,"/mnt/usb/sub/B.srt","/mnt/usb/sub/C.srt");
 fe.ready_at_start=1;assert(request(UB_SUB_SELECT,path)==UB_OK&&!strcmp(bd.committed_path,path));
 set_d(d);assert(!ub_hook_set_display(display?0:1));
 list_files(path,"/mnt/usb/sub/B.srt","/mnt/usb/sub/C.srt");
}
static void start_refuses_b(const char *path){fe.start_rc=strstr(path,"/B.srt")?-1:0;}
/* the playback changes while a probe runs without the gate: 1 Close, 2 Close and a new Open */
static int probe_action,probe_open_rc=-1,probe_open_on;
static pthread_t probe_open_thread;
static void *probe_open(void *p){(void)p;probe_open_rc=ub_hook_open("/mnt/usb/sub/sub.srt");return 0;}
static struct sub_engine fake_pgs;
static void probe_hook(const char *path){
 int a=probe_action;(void)path;
 if(!a)return;
 probe_action=0;fe.on_probe=0;
 assert(!ub_hook_close());
 /* a new Open meanwhile: on the stock Open thread, deciding after this probe (the controller is busy in it) */
 if(a==2){fe.ready_at_start=0;probe_open_on=!pthread_create(&probe_open_thread,0,probe_open,0);}
}
static void readiness(unsigned *cases){
 uint64_t now;uint32_t sel,sel2;const struct ub_sub_receipt *rc;
 /* E2 -> E4: APPLIED only once the engine has read the file, then the disc memory learns it */
 setup();playback();list_files("/mnt/usb/sub/A.srt",0,0);fe.ready_at_start=0;
 assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/A.srt")==UB_OK);sel=seqn;
 assert(bd.state.subtitle_state==UB_SUBTITLE_PENDING&&!receipt(sel)&&strstr(bd.state.message,"Preparing")&&!bd.explicit_selection&&!(bd.sm.all.set&UB_SUBMEM_SEL));
 ub_test_tick();assert(!receipt(sel));                                             /* still reading */
 fe.ready=1;fe.cues=12;ub_test_tick();rc=receipt(sel);
 assert(rc&&rc->outcome==UB_BUS_O_APPLIED&&rc->detail==UB_SUBTITLE_NORMAL&&bd.state.subtitle_state==UB_SUBTITLE_NORMAL);
 assert(bd.explicit_selection&&bd.sm.all.kind==UB_SUB_KIND_CHOSEN&&!strcmp(bd.sm.all.file,"/mnt/usb/sub/A.srt")&&!strcmp(bd.sm.all.last_dir,"/mnt/usb/sub")&&
        (bd.sm.pend&UB_SUBMEM_SEL)&&!strcmp(bd.state.message,"Subtitle selected"));(*cases)++;
 /* E4 with no cue: read, but empty */
 list_files("/mnt/usb/sub/A.srt","/mnt/usb/sub/B.srt",0);fe.ready_at_start=1;fe.cues=0;
 assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK);sel=seqn;ub_test_tick();rc=receipt(sel);
 assert(rc&&rc->outcome==UB_BUS_O_APPLIED&&rc->detail==UB_SUBTITLE_EMPTY&&bd.state.subtitle_state==UB_SUBTITLE_EMPTY&&strstr(bd.state.message,"No subtitles"));
 fe.cues=1;(*cases)++;
 session_close();
 /* E5.1: a transient failure: read once more (silently), then APPLIED */
 setup();playback();commit_file("/mnt/usb/sub/A.srt",0,1);fe.ready_at_start=0;
 {int s0;assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK);sel=seqn;s0=fe.starts;
  fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_FILE;ub_test_tick();
  assert(fe.starts==s0+1&&!strcmp(fe.path,"/mnt/usb/sub/B.srt")&&!receipt(sel)&&bd.state.subtitle_state==UB_SUBTITLE_PENDING);
  fe.ready=1;ub_test_tick();rc=receipt(sel);assert(rc&&rc->outcome==UB_BUS_O_APPLIED);}(*cases)++;
 /* ... a second failure of the same file: no third read */
 {int s0;assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/C.srt")==UB_OK);sel=seqn;s0=fe.starts;
  fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_FILE;ub_test_tick();assert(fe.starts==s0+1);
  fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_FILE;fe.ready_at_start=1;ub_test_tick();
  assert(!receipt(sel)&&!strcmp(fe.path,"/mnt/usb/sub/B.srt"));                     /* B coming back: said once it is read */
  ub_test_tick();rc=receipt(sel);
  assert(rc&&rc->outcome==UB_BUS_O_REFUSED&&rc->detail==UB_SUBTITLE_WHY_UNREADABLE&&rc->value==1);}   /* B back */
 assert(bd.state.subtitle_state==UB_SUBTITLE_NORMAL&&!strcmp(bd.committed_path,"/mnt/usb/sub/B.srt"));(*cases)++;
 session_close();
 /* E5.2: a file that is not subtitles: one line, the previous file back with its D and the display as it is now */
 setup();playback();commit_file("/mnt/usb/sub/A.srt",1500,1);fe.ready_at_start=0;
 assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK&&sync_now()==0);sel=seqn;
 fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;fe.ready_at_start=1;{int s0=fe.starts;ub_test_tick();
 assert(!receipt(sel)&&fe.starts==s0+1);}                                                /* no retry for PARSE; A coming back */
 assert(!strcmp(fe.path,"/mnt/usb/sub/A.srt")&&!strcmp(bd.current_path,"/mnt/usb/sub/A.srt")&&fe.sync_ms==1500&&sync_now()==1500&&fe_shown());
 ub_test_tick();rc=receipt(sel);
 assert(rc&&rc->outcome==UB_BUS_O_REFUSED&&rc->detail==UB_SUBTITLE_WHY_NOT_SUBTITLES&&rc->value==1);
 assert(strstr(bd.state.message,"Not a subtitle file")&&strstr(bd.state.message,"previous subtitle back"));
 assert(bd.state.subtitle_state==UB_SUBTITLE_NORMAL&&!strcmp(bd.committed_path,"/mnt/usb/sub/A.srt"));(*cases)++;
 /* E3 over a late completion (BLOCKER 1): Off while a file is read,
  * from the menu (play_dat byte 5 saved Off) and from the player's own toggle; its READY
  * turns nothing on and saves nothing */
 fe.ready_at_start=0;assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK&&fe_shown()&&playdat_b5()==1);sel=seqn;
 assert(request_raw(UB_SUB_OFF,0)==UB_OK&&!fe_shown()&&playdat_b5()==0);
 fe.ready=1;ub_test_tick();rc=receipt(sel);assert(rc&&rc->outcome==UB_BUS_O_APPLIED&&!fe_shown()&&playdat_b5()==0);
 /* ... and a failed replacement brings the previous file back Off (the intent), not On */
 fe.ready_at_start=0;assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/C.srt")==UB_OK&&fe_shown());sel=seqn;
 popup(0);assert(!fe_shown());                                                           /* the viewer's popup */
 fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;fe.ready_at_start=1;ub_test_tick();
 assert(!strcmp(fe.path,"/mnt/usb/sub/B.srt")&&!fe_shown());ub_test_tick();
 rc=receipt(sel);assert(rc&&rc->outcome==UB_BUS_O_REFUSED&&rc->value==1&&!fe_shown());
 popup(1);assert(fe_shown());(*cases)++;
 /* a synchronization save needs a file that was read (BLOCKER 2): no
  * live edit while one is read; the player's row edits D at once, and its save waits for the file: parked with the
  * candidate, recorded once the file was read */
 fe.ready_at_start=0;assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/A.srt")==UB_OK);sel=seqn;
 assert(live(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_BUSY);
 prod_mark();{int32_t r[5]={4,0,0,0,2};assert(!ub_hook_set_attr(r)&&sync_now()==2000);}
 ub_test_tick();ub_test_flush();ub_test_flush();assert(!prod_submem(UB_SUBMEM_SYNC,0,0,0)&&bd.state.sync_save==UB_SYNC_SAVE_LATER);
 fe.ready=1;ub_test_tick();rc=receipt(sel);assert(rc&&rc->outcome==UB_BUS_O_APPLIED);
 ub_test_flush();ub_test_flush();assert(sync_sent(2000,"/mnt/usb/sub/A.srt",0,0));   /* read now: the parked edit saved */
 {int32_t r[5]={4,0,0,0,3};assert(!ub_hook_set_attr(r));}ub_test_tick();ub_test_flush();ub_test_flush();   /* read now: saved */
 assert(sync_sent(3000,"/mnt/usb/sub/A.srt",0,0));
 list_files("/mnt/usb/sub/A.srt","/mnt/usb/sub/B.srt","/mnt/usb/sub/C.srt");(*cases)++;
 /* E2 over E2: a newer SELECT while one is read: the older PREEMPTED (its intent effect happened);
  * the previous is still the
  * last file read (A), with the D it had when B was started over it (A's D edited after A
  * was read), not the overtaken one */
 set_d(-2300);fe.ready_at_start=0;
 assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK);sel=seqn;
 assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/C.srt")==UB_OK);sel2=seqn;
 rc=receipt(sel);assert(rc&&rc->outcome==UB_BUS_O_PREEMPTED&&!receipt(sel2));
 fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_SIZE;fe.ready_at_start=1;ub_test_tick();
 assert(!strcmp(fe.path,"/mnt/usb/sub/A.srt")&&fe.sync_ms==-2300&&sync_now()==-2300);ub_test_tick();rc=receipt(sel2);
 assert(rc&&rc->outcome==UB_BUS_O_REFUSED&&rc->detail==UB_SUBTITLE_WHY_TOO_LARGE&&rc->value==1);(*cases)++;
 /* a newer SELECT overtakes the file being read at its admission (one candidate): the
  * one being read PREEMPTED and its engine stopped; refused by its probe, the previous file comes back and the
  * receipt says why, with back = 1 once that file was read */
 fe.ready_at_start=0;assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/C.srt")==UB_OK);sel=seqn;ub_test_tick();
 list_files("/mnt/usb/sub/bad.srt",0,0);assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/bad.srt")==UB_OK);
 rc=receipt(sel);assert(rc&&rc->outcome==UB_BUS_O_PREEMPTED&&!receipt(seqn)&&bd.cand.origin==CAND_RESTORE&&!strcmp(fe.path,"/mnt/usb/sub/A.srt"));
 fe.ready=1;ub_test_tick();rc=receipt(seqn);
 assert(rc&&rc->outcome==UB_BUS_O_REFUSED&&rc->detail==UB_SUBTITLE_WHY_UNREADABLE&&rc->value==1&&!strcmp(bd.committed_path,"/mnt/usb/sub/A.srt"));(*cases)++;
 /* the deadline: not read in time (no retry), the previous file back */
 list_files("/mnt/usb/sub/A.srt",0,0);fe.ready_at_start=0;
 assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/A.srt")==UB_OK);sel=seqn;
 assert(!ub_payload_now_ms(&now));ub_test_ctl_lock();bd.cand.scope.due=(uint32_t)now-1u;ub_test_ctl_unlock();fe.ready_at_start=1;
 {int s0=fe.starts;ub_test_tick();assert(fe.starts==s0+1&&!strcmp(fe.path,"/mnt/usb/sub/A.srt"));   /* the committed file */
  ub_test_tick();rc=receipt(sel);assert(rc&&rc->outcome==UB_BUS_O_REFUSED&&rc->detail==UB_SUBTITLE_WHY_TIMEOUT&&rc->value==1);}
 (*cases)++;
 /* E5.3: the previous file does not come back either: the recovery state, no loop */
 fe.ready_at_start=0;assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/A.srt")==UB_OK);sel=seqn;
 fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;ub_test_tick();                       /* C is being read again */
 {int s0=fe.starts;fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;ub_test_tick();
  assert(fe.starts==s0&&!eng_now()&&bd.state.recover_engine==UB_RECOVER_TEXT&&bd.state.subtitle_state==UB_SUBTITLE_UNAVAILABLE&&!loaded_v);
  rc=receipt(sel);assert(rc&&rc->outcome==UB_BUS_O_REFUSED&&rc->value==0&&!strstr(bd.state.message,"previous subtitle back"));   /* nothing came back */
  ub_test_tick();assert(fe.starts==s0);}(*cases)++;
 session_close();
 /* E2 -> E5 START: the new engine does not start after the old one stopped: refused at
  * once, the last file read back with its D */
 setup();playback();commit_file("/mnt/usb/sub/A.srt",700,1);
 fe.on_start=start_refuses_b;fe.ready_at_start=1;
 assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK);sel=seqn;                 /* accepted: A coming back */
 assert(!receipt(sel)&&!strcmp(fe.path,"/mnt/usb/sub/A.srt")&&fe.sync_ms==700&&fe.want);
 ub_test_tick();rc=receipt(sel);
 assert(rc&&rc->outcome==UB_BUS_O_REFUSED&&rc->detail==UB_SUBTITLE_WHY_START&&rc->value==1&&strstr(bd.state.message,"previous subtitle back"));
 assert(!strcmp(bd.committed_path,"/mnt/usb/sub/A.srt")&&bd.state.subtitle_state==UB_SUBTITLE_NORMAL);
 fe.on_start=0;fe.start_rc=0;(*cases)++;
 session_close();
 /* E1: Close while a file is read: its receipt ABORTED (R7), nothing comes back */
 setup();playback();commit_file("/mnt/usb/sub/A.srt",0,1);fe.ready_at_start=0;
 assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK);sel=seqn;
 assert(!ub_hook_close());rc=receipt(sel);assert(rc&&rc->outcome==UB_BUS_O_ABORTED);
 {int s0=fe.starts;ub_test_tick();assert(fe.starts==s0&&!eng_now()&&!bd.committed_path[0]);}
 ub_test_refresh(&st);assert(!st.active&&st.subtitle_state==UB_SUBTITLE_NORMAL);(*cases)++;   /* the panel sees no file (minor 7) */
 session_close();
 /* a probe without the gate comes back to another playback (MAJOR 3):
  * Close while the retry's probe runs: the request ended ABORTED once (R7), nothing torn down or
  * written after; a new Open while it runs: the new playback's file stays */
 setup();playback();commit_file("/mnt/usb/sub/A.srt",0,1);fe.ready_at_start=0;
 assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK);sel=seqn;
 probe_action=1;fe.on_probe=probe_hook;fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_FILE;
 {uint32_t next=bd.state.receipt_next;ub_test_tick();rc=receipt(sel);
  assert(probe_action==0&&rc&&rc->outcome==UB_BUS_O_ABORTED&&bd.state.receipt_next==next+1&&!eng_now()&&!bd.state.recover_engine&&loaded_v==1);}   /* stock clears it (F1) */
 fe.on_probe=0;session_close();
 setup();playback();commit_file("/mnt/usb/sub/A.srt",0,1);fe.ready_at_start=0;
 assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/B.srt")==UB_OK);sel=seqn;
 probe_action=2;fe.on_probe=probe_hook;fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_FILE;
 ub_test_tick();assert(probe_open_on&&!pthread_join(probe_open_thread,0)&&probe_open_rc==0);probe_open_on=0;rc=receipt(sel);
 assert(probe_action==0&&rc&&rc->outcome==UB_BUS_O_ABORTED&&eng_now()==&fake_engine&&bd.cand.phase&&bd.cand.origin==CAND_NATURAL&&!strcmp(bd.cand.path,"/mnt/usb/sub/A.srt"));   /* the last file chosen and read, not B */
 assert(!bd.state.recover_engine&&loaded_v==1);
 fe.on_probe=0;(*cases)++;
 session_close();
 /* #7, the controller's terminal classification: READY with nothing usable and the
  * content unknown (PGS still indexing) is not terminal: the receipt waits; a usable set commits NORMAL; nothing
  * usable in a file whose content is known commits EMPTY with the content as its value (EMPTY, TRUNCATED); unknown
  * to the deadline is the timeout */
 setup();playback();fake_pgs=fake_engine;fake_pgs.id=UB_RECOVER_PGS;ub_test_engine=&fake_pgs;
 list_files("/mnt/usb/sub/movie.srt",0,0);fe.ready_at_start=1;fe.cues=0;fe.content_set=1;fe.content=UB_CONTENT_UNKNOWN;fe.usable=0;
 assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/movie.srt")==UB_OK);sel=seqn;ub_test_tick();ub_test_tick();
 assert(!receipt(sel)&&bd.cand.phase&&bd.state.subtitle_state==UB_SUBTITLE_PENDING);
 fe.cues=5;ub_test_tick();
 assert(!receipt(sel)&&bd.cand.phase);                  /* entries indexed, none usable yet: still waiting */
 fe.usable=1;ub_test_tick();rc=receipt(sel);
 assert(rc&&rc->outcome==UB_BUS_O_APPLIED&&rc->detail==UB_SUBTITLE_NORMAL&&rc->value==0&&bd.state.subtitle_state==UB_SUBTITLE_NORMAL);
 fe.content=UB_CONTENT_TRUNCATED;ub_test_tick();     /* a later cut: the status line, never the receipt */
 assert(bd.committed_content.content==UB_CONTENT_TRUNCATED&&receipt(sel)->detail==UB_SUBTITLE_NORMAL);
 session_close();
 setup();playback();ub_test_engine=&fake_pgs;
 list_files("/mnt/usb/sub/movie.srt",0,0);fe.ready_at_start=1;fe.cues=0;fe.content_set=1;fe.content=UB_CONTENT_EMPTY;fe.usable=0;
 assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/movie.srt")==UB_OK);sel=seqn;ub_test_tick();rc=receipt(sel);
 assert(rc&&rc->outcome==UB_BUS_O_APPLIED&&rc->detail==UB_SUBTITLE_EMPTY&&rc->value==UB_CONTENT_EMPTY&&bd.state.subtitle_state==UB_SUBTITLE_EMPTY);
 session_close();
 setup();playback();ub_test_engine=&fake_pgs;
 list_files("/mnt/usb/sub/movie.srt",0,0);fe.ready_at_start=1;fe.cues=1;fe.content_set=1;fe.content=UB_CONTENT_TRUNCATED;fe.usable=0;
 assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/movie.srt")==UB_OK);sel=seqn;ub_test_tick();rc=receipt(sel);
 assert(rc&&rc->outcome==UB_BUS_O_APPLIED&&rc->detail==UB_SUBTITLE_EMPTY&&rc->value==UB_CONTENT_TRUNCATED&&strstr(bd.state.message,"damaged"));
 session_close();
 setup();playback();ub_test_engine=&fake_pgs;
 list_files("/mnt/usb/sub/movie.srt",0,0);fe.ready_at_start=1;fe.cues=0;fe.content_set=1;fe.content=UB_CONTENT_UNKNOWN;fe.usable=0;
 assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/movie.srt")==UB_OK);sel=seqn;ub_test_tick();
 assert(!receipt(sel)&&bd.cand.phase);
 bd.cand.scope.due-=UB_LOAD_DEADLINE_MS+1u;ub_test_tick();rc=receipt(sel);   /* nothing usable, content unknown, past the deadline */
 assert(rc&&rc->outcome==UB_BUS_O_REFUSED&&rc->detail==UB_SUBTITLE_WHY_TIMEOUT);
 ub_test_engine=&fake_engine;fe.cues=1;fe.content_set=0;(*cases)++;
 session_close();
 /* E7: the firmware's Open: Preparing until read; no previous file: off with one line */
 setup();fe.ready_at_start=0;
 assert(!hook_open("/mnt/usb/sub/sub.srt")&&bd.state.subtitle_state==UB_SUBTITLE_PENDING&&loaded_v==1);
 fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;ub_test_tick();
 assert(!eng_now()&&bd.state.subtitle_state==UB_SUBTITLE_UNAVAILABLE&&!loaded_v&&!strcmp(bd.state.message,"Not a subtitle file"));(*cases)++;
 session_close();
}
/* ---- the external subtitles' On/Off per disc ---- */
static void display_per_disc(unsigned *cases){
 /* a restart with the disc left Off: the helper wrote b5 0; the Open takes it as the intent,
  * the firmware calls no Set_DisplayMode: engine, intent and status Off before the first cue;
  * nothing is kept (no viewer choice: the disc's entry stays as it is) */
 setup();playdat_reset_on(0);
 assert(!hook_open("/mnt/usb/sub/a.srt")&&fe.want&&!fe_shown()&&!display_intent());
 {struct ub_sub_state s1;ub_test_refresh(&s1);assert(s1.active&&!s1.enabled&&s1.display_intent==0);}
 ub_test_flush();assert(display_record()==-1);(*cases)++;
 /* an explicit choice after Off: On, and the disc keeps On */
 list_files("/mnt/usb/sub/a.srt","/mnt/usb/sub/b.srt",0);
 assert(request(UB_SUB_SELECT,"/mnt/usb/sub/b.srt")==UB_OK&&fe_shown()&&display_intent()&&playdat_b5()==1);
 ub_test_flush();assert(display_record()==1);(*cases)++;
 /* RED (the menu's Off, queued behind the SELECT while it was out) while a file is
  * read: Off wins over its READY, and the disc keeps Off */
 fe.ready_at_start=0;assert(request_raw(UB_SUB_SELECT,"/mnt/usb/sub/a.srt")==UB_OK);
 assert(request_raw(UB_SUB_OFF,0)==UB_OK&&!fe_shown()&&playdat_b5()==0);
 fe.ready=1;ub_test_tick();assert(!fe_shown()&&bd.state.subtitle_state==UB_SUBTITLE_NORMAL);
 ub_test_flush();assert(display_record()==0);
 /* the popup's External row (the viewer's, through 0x18544) On again: kept On */
 popup(1);assert(fe_shown());ub_test_flush();assert(display_record()==1);(*cases)++;
 /* B1 (as on the player): the firmware's own switches at STOP (Off) and PLAY (On) change
  * the engine's display, never the intent, and nothing is kept */
 assert(!ub_hook_set_display(1)&&!fe_shown()&&display_intent());
 {struct ub_sub_state s1;ub_test_refresh(&s1);assert(!s1.enabled&&s1.display_intent==1);}
 ub_test_flush();assert(display_record()==-1);
 assert(!ub_hook_set_display(0)&&fe_shown());ub_test_flush();assert(display_record()==-1);
 /* the viewer's Off by the popup; then the firmware's PLAY On never shows over it */
 popup(0);assert(!fe_shown()&&!display_intent());ub_test_flush();assert(display_record()==0);
 assert(!ub_hook_set_display(0)&&!fe_shown()&&!display_intent());ub_test_flush();assert(display_record()==-1);(*cases)++;
 session_close();
 /* a disc with no entry: b5 1 at the start, the firmware's Set_DisplayMode turns it on; no
  * viewer choice, nothing kept */
 setup();playdat_reset_on(1);
 assert(!hook_open("/mnt/usb/sub/a.srt")&&display_intent()&&!fe_shown());
 assert(!ub_hook_set_display(0)&&fe_shown());
 {struct ub_sub_state s1;ub_test_refresh(&s1);assert(s1.enabled&&s1.display_intent==1);}
 ub_test_flush();assert(display_record()==-1);(*cases)++;
 session_close();
}
/* ---- play_dat's subtitle pair (b0 position, b2 size) ---- */
/* play_dat as the player left it: position 0, size Large, b5 on */
static void playdat_player(int on){
 unsigned char rec[8]={0,0,2,0,0,0,0,0};int fd=open(play_path,O_WRONLY|O_CREAT|O_TRUNC,0600);
 rec[5]=(unsigned char)on;assert(fd>=0&&write(fd,rec,8)==8);close(fd);
}
/* stock's step of its Position row while the disc's own subtitles show: b0 only */
static void playdat_b0(int v){unsigned char b=(unsigned char)(signed char)v;int fd=open(play_path,O_WRONLY);assert(fd>=0&&pwrite(fd,&b,1,0)==1);close(fd);}
static int pair_is(int pos,int size){unsigned char rec[8];int fd=open(play_path,O_RDONLY);assert(fd>=0&&read(fd,rec,8)==8);close(fd);return (signed char)rec[0]==pos&&rec[2]==size;}
/* the start-up hint with the module's pair -5, Small (the tests' others use -8, Normal) */
static void hint_pair(void){
 struct ub_bdplay_hint h;memset(&h,0,sizeof h);
 h.disc_flags=UB_HINT_D_MEMORY;h.known=UB_HINT_K_DISC;h.start_on=-1;h.start_position=-5;h.start_size=1;h.precision_on=1;
 memcpy(h.disc_id,"0123456789abcdef0123456789abcdef",33);ub_test_hint(&h);
}
/* the whole record stock's post-Open read sends (play_dat's pair as the start write left it) */
static void post_open(void){int32_t r[5]={0,0,5,1,0};assert(!ub_hook_set_attr(r));ub_test_tick();}
static void subtitle_pair(unsigned *cases){
 /* P1: a file opens On: the file's pair; the viewer's Off puts the player's back, On the file's again */
 setup();hint_pair();playdat_player(1);
 assert(!hook_open("/mnt/usb/sub/a.srt")&&fe.want&&pair_is(-5,1));post_open();assert(pair_is(-5,1));
 popup(0);ub_test_tick();assert(!fe_shown()&&pair_is(0,2));
 popup(1);ub_test_tick();assert(fe_shown()&&pair_is(-5,1));(*cases)++;
 /* P2: a step of the disc's own while Off is the player's from then on; the file's pair is TEXT's height of now */
 popup(0);ub_test_tick();playdat_b0(-3);ub_test_tick();assert(pair_is(-3,2));
 {int32_t r[5]={UB_ATTR_POSITION,0,7,0,0};ub_test_ctl_lock();(void)attr_apply(0,r);ub_test_ctl_unlock();}   /* a Configurator height */
 popup(1);ub_test_tick();assert(pair_is(-7,1));
 popup(0);ub_test_tick();assert(pair_is(-3,2));(*cases)++;
 /* P3: the playback ends with the file shown: the player's pair is back for the next disc */
 popup(1);ub_test_tick();assert(pair_is(-7,1));
 session_close();ub_test_tick();assert(pair_is(-3,2));(*cases)++;
 /* P4: a disc left Off: the start write gives TEXT the file's pair, the player's comes back after stock's
  * post-Open read; the first On writes the file's */
 setup();hint_pair();playdat_player(0);
 assert(!hook_open("/mnt/usb/sub/a.srt")&&!display_intent()&&pair_is(-5,1));
 ub_test_tick();assert(pair_is(-5,1));
 post_open();assert(pair_is(0,2));
 popup(1);ub_test_tick();assert(pair_is(-5,1));(*cases)++;
 session_close();ub_test_tick();assert(pair_is(0,2));
 /* P5: stock holds the lock at the end: the next Open, with no file, puts the player's pair back itself */
 setup();hint_pair();playdat_player(1);
 assert(!hook_open("/mnt/usb/sub/a.srt")&&pair_is(-5,1));post_open();
 {int lf=open(lock_path,O_RDWR|O_CREAT,0600);assert(lf>=0&&!flock(lf,LOCK_EX));
  session_close();ub_test_tick();assert(pair_is(-5,1));   /* busy: not yet */
  flock(lf,LOCK_UN);close(lf);}
 assert(hook_open("/mnt/usb/sub/bad.srt")==3&&!fe.want&&pair_is(0,2));(*cases)++;
 session_close();
}
/* ---- the encoding chosen per file ----------------------------------- */
/* a SET_ENCODING answering the running engine's offer now (TEXT publishes its record for the file; the fake
 * engine's record here: its session, the file's key fe.key, a new seq); key: the file the answer names */
static uint32_t enc_rec_seq;
static int enc_request(const unsigned char key[32],uint32_t enc,uint32_t flags,uint32_t *id){
 struct ub_sub_req r;memset(&r,0,sizeof r);r.seq=++seqn;r.epoch=bd.state.epoch;r.op=UB_SUB_SET_ENCODING;
 ub_test_ctl_lock();snapshot();bd.enc_rec.session=bd.state.text_session;bd.enc_rec.seq=++enc_rec_seq;memcpy(bd.enc_rec.key,fe.key,32);ub_test_ctl_unlock();
 r.enc.text_session=bd.enc_rec.session;r.enc.record_seq=bd.enc_rec.seq;r.enc.enc=enc;r.enc.flags=flags;memcpy(r.enc.key,key,32);
 *id=r.seq;return ub_test_process(&r,&st);
}
/* the newest encoding fact staged since the last look (then marked): 1 and its delta */
static int enc_sent(struct ub_enc_delta *d){int r=prod_enc(d);prod_mark();return r;}
static int in_enc_class(const struct ub_sub_receipt *r){return r->op==UB_SUB_SET_ENCODING;}
static void encoding_per_file(unsigned *cases){
 unsigned char k1[32],k2[32];uint32_t id,id2;const struct ub_sub_receipt *r;struct ub_enc_delta c;
 memset(k1,0x11,32);memset(k2,0x22,32);
 setup();
 /* no file: STALE */
 assert(enc_request(k1,UB_ST_ENC_CP1250,0,&id)==UB_STALE&&(r=receipt(id))&&r->outcome==UB_BUS_O_STALE&&in_enc_class(r));
 assert(!hook_open("/mnt/usb/sub/a.srt")&&fe.want);memcpy(fe.key,k1,32);
 /* another file's key: STALE at once, nothing read again */
 assert(enc_request(k2,UB_ST_ENC_CP1250,0,&id)==UB_STALE&&(r=receipt(id))&&r->outcome==UB_BUS_O_STALE&&!fe.enc_chosen);(*cases)++;
 /* this file's: TEXT reads it again; the receipt waits for that, APPLIED with the encoding,
  * in the encoding class; then the file's fact for engage (STORE_STAGE_ENC) */
 prod_mark();
 assert(enc_request(k1,UB_ST_ENC_CP1250,0,&id)==UB_OK&&!receipt(id)&&fe.enc_chosen==UB_ST_ENC_CP1250&&!fe.enc_flags);
 ub_test_tick();assert(!receipt(id));
 fe.enc_outcome=1;ub_test_tick();assert((r=receipt(id))&&r->outcome==UB_BUS_O_APPLIED&&r->value==(int32_t)UB_ST_ENC_CP1250&&in_enc_class(r));
 ub_test_flush();assert(enc_sent(&c)&&c.enc==UB_ST_ENC_CP1250&&!c.flags&&!memcmp(c.key,k1,32));(*cases)++;
 /* REFUSED: the reading failed, the file as it was; no fact */
 assert(enc_request(k1,UB_ST_ENC_CP1251,0,&id)==UB_OK);fe.enc_outcome=-1;ub_test_tick();
 assert((r=receipt(id))&&r->outcome==UB_BUS_O_REFUSED&&r->result==UB_PARSE_ERROR);
 ub_test_flush();ub_test_flush();assert(!enc_sent(&c));(*cases)++;
 /* a newer choice overtakes the one still being read: STALE */
 assert(enc_request(k1,UB_ST_ENC_CP1252,0,&id)==UB_OK&&enc_request(k1,UB_ST_ENC_CP1250,0,&id2)==UB_OK);
 assert((r=receipt(id))&&r->outcome==UB_BUS_O_STALE&&!receipt(id2)&&fe.enc_cancelled==fe.enc_ticket-1);   /* the older one cancelled before the newer was asked (M8) */
 fe.enc_outcome=1;ub_test_tick();assert((r=receipt(id2))&&r->outcome==UB_BUS_O_APPLIED);(*cases)++;
 /* the question's "Not now": answered at once (DONE: nothing read again, kept as auto; 9.1); a file's newer choice not
  * staged yet replaces its older one (latest value) */
 assert(enc_request(k1,0,UB_ENC_SET_ASKED,&id)==UB_OK&&!bd.enc_q.txn.id);assert((r=receipt(id))&&r->outcome==UB_BUS_O_APPLIED);
 ub_test_flush();ub_test_flush();assert(enc_sent(&c)&&c.enc==0&&c.flags==UB_ENC_SET_ASKED&&!memcmp(c.key,k1,32));(*cases)++;
 /* every file this process chose is kept (re-staged after a LOST): one fact per file, the newest choice each */
 {unsigned char kk[32];unsigned n=0,last34=0,k;
  prod_mark();
  for(unsigned i=0;i<6;i++){
   memset(kk,0x30+(int)(i<5?i:4),32);memcpy(fe.key,kk,32);
   assert(enc_request(kk,i==5?UB_ST_ENC_CP1252:UB_ST_ENC_CP1250,0,&id)==UB_OK);fe.enc_outcome=1;ub_test_tick();
  }
  for(unsigned i=0;i<8;i++)ub_test_flush();
  for(k=prod_seen;k<test_prod.n;k++){struct ub_enc_delta d;unsigned i=k%UB_TEST_PROD_LOG;
   if(test_prod.m[i].op!=UB_STORE_OP_STAGE_ENC)continue;
   assert(!ub_enc_delta_get(test_prod.m[i].b+UB_STORE_COMMIT_HDR,(uint16_t)(test_prod.m[i].len-UB_STORE_COMMIT_HDR),&d));
   n++;if(d.key[0]==0x34)last34=d.enc;}
  for(k=0;k<UB_ENC_QUEUE;k++)assert(!bd.em.k[k].pend);
  assert(n>=5&&last34==UB_ST_ENC_CP1252);   /* every file's fact sent, 0x34's newest last */
  prod_mark();ub_test_ctl_lock();prod_restage();ub_test_ctl_unlock();
  for(unsigned i=0;i<20;i++)ub_test_flush();
  for(n=0,k=prod_seen;k<test_prod.n;k++)n+=test_prod.m[k%UB_TEST_PROD_LOG].op==UB_STORE_OP_STAGE_ENC;
  assert(n==6);   /* a LOST: every file this process chose again, once: k1 and the five */
  memcpy(fe.key,k1,32);(*cases)++;}
 /* no outcome by the deadline: STALE, and TEXT is told (its re-read installs nothing) */
 fe.enc_cancelled=0;   /* (the overtaken choices above were cancelled: superseded) */
 assert(enc_request(k1,UB_ST_ENC_CP1257,0,&id)==UB_OK&&!fe.enc_cancelled);
 ub_test_ctl_lock();bd.enc_q.scope.due-=UB_ENC_WAIT_MS+1;ub_test_ctl_unlock();ub_test_tick();
 assert((r=receipt(id))&&r->outcome==UB_BUS_O_STALE&&fe.enc_cancelled==fe.enc_ticket);(*cases)++;
 /* the re-read finished just before the deadline's cancel reached TEXT: its outcome stands (APPLIED, the fact
  * staged), never STALE for a file now read that way */
 {prod_mark();
  assert(enc_request(k1,UB_ST_ENC_CP1250,0,&id)==UB_OK);fe.enc_done_at_cancel=1;
  ub_test_ctl_lock();bd.enc_q.scope.due-=UB_ENC_WAIT_MS+1;ub_test_ctl_unlock();ub_test_tick();fe.enc_done_at_cancel=0;
  assert((r=receipt(id))&&r->outcome==UB_BUS_O_APPLIED);
  ub_test_flush();ub_test_flush();assert(enc_sent(&c)&&c.enc==UB_ST_ENC_CP1250);}
 (*cases)++;
 /* the playback ends before the file was read: ABORTED (R7) */
 assert(enc_request(k1,UB_ST_ENC_CP1253,0,&id)==UB_OK);session_close();ub_test_tick();
 assert((r=receipt(id))&&r->outcome==UB_BUS_O_ABORTED);(*cases)++;
 /* invalid: an encoding no build knows, unknown flags, bytes past the flags */
 assert(!hook_open("/mnt/usb/sub/a.srt"));
 assert(enc_request(k1,UB_ST_ENC_COUNT,0,&id)==UB_BAD_PATH&&(r=receipt(id))&&r->outcome==UB_BUS_O_REFUSED);
 assert(enc_request(k1,1,2,&id)==UB_BAD_PATH);
 (*cases)++;
 session_close();
}
/* LT25 with the split units: one ub_test_reset returns every unit to its initial
 * state: the lifecycle's, the hooks', the clock's (and its published snapshot), the listings', the controller's */
static void reset_every_unit(unsigned *cases){
 struct ub_clock_snap c={0};
 life.state=UB_LIFE_ENDING;life.gen=9;life.depth=1;life.open.phase=UB_OPEN_CLAIMED;
 hk.viewer_toggle=1;hk.slot[0].seq=4;
 ck.precision_valid=1;ck.clk_draw_seen=3;cks.precision_generation=7;
 ub_test_clock_pump();
 io.flat_level[0]=2;io.flat_dirs[0][0]='x';
 bd.status_dirty=1;bd.cand.phase=CP_LOADING;bds.text_level=1;
 {struct ub_output_snap o={0};o.rate_valid=1;o.rate_code=3;ub_obs_publish(&o);}ub_vsg.n=3;
 ub_test_reset();
 {struct ub_output_snap o;assert(ub_obs_read(&o)==-1&&!ub_vsg.n);}   /* the observer's sample and the grid's history gone */
 assert(!life.state&&!life.gen&&!life.depth&&!life.open.phase&&!ub_life_play_gen());
 assert(!hk.viewer_toggle&&!hk.slot[0].seq);
 assert(!ck.precision_valid&&!ck.clk_draw_seen&&cks.precision_generation==1&&ub_clock_read_gen(&c,9)==-1&&!ub_mc_pub.seq);
 assert(!io.flat_level[0]&&!io.flat_dirs[0][0]);
 assert(!bd.cand.phase&&bds.text_level==UB_TEXT_LEVEL_DEFAULT);
 ++*cases;
}
/* a viewer's On/Off accepted just before SessionEnd, no controller turn since: its fact was recorded at its
 * acceptance (for the playback's disc) and goes out before the ending's facts are reported admitted */
static void viewer_before_end(unsigned *cases){
 setup();playback();prod_mark();
 ub_test_ctl_lock();atomic_write(&bd.preferred_enabled,0);atomic_write(&bd.display_known,1);{struct ctl_scope s;ctl_scope_here(&s);fact_display(&s,0);}ub_test_ctl_unlock();
 session_close();   /* E1's wake runs the pass inline: K5 and the ending */
 assert(display_record()==0);(*cases)++;
}
/* C.16: the controller decodes the STATUS it renders with dispsrv's reader; a body that reader refuses is counted (and
 * logged once), so a writer/reader drift fails here and in every e2e instead of silently on a player */
static void status_selfcheck(unsigned *cases){
 uint8_t b[UB_SUB_STATUS_BYTES];uint32_t rev=0,bad;uint8_t keep;
 ub_test_ctl_lock();
 bad=bd.status_bad;keep=bd.state.sync_saved.saved;
 assert(sv_render(0,UB_SUB_T_STATUS,&rev,b,sizeof b)==UB_SUB_STATUS_BYTES&&bd.status_bad==bad);
 bd.state.sync_saved.saved=(uint8_t)UB_SYNC_SAVE_END;   /* past the last save code: the reader refuses it */
 assert(sv_render(0,UB_SUB_T_STATUS,&rev,b,sizeof b)==UB_SUB_STATUS_BYTES&&bd.status_bad==bad+1u);
 bd.state.sync_saved.saved=keep;
 assert(sv_render(0,UB_SUB_T_STATUS,&rev,b,sizeof b)==UB_SUB_STATUS_BYTES&&bd.status_bad==bad+1u);
 ub_test_ctl_unlock();
 (*cases)++;
}
int main(void){
 picker_world();
 unsigned cases=0;char dir[]="/tmp/ub820-model-XXXXXX";assert(mkdtemp(dir));
 snprintf(play_path,sizeof play_path,"%s/play",dir);snprintf(lock_path,sizeof lock_path,"%s/lock",dir);
 assert(!ub_br_birth((unsigned)getpid(),&my_born));
 row_and_window(&cases);
 viewer_before_end(&cases);
 live_edit(&cases);
 status_selfcheck(&cases);
 follow_source(&cases);
 folders_view(&cases);
 hooks_and_open(&cases);
 one_retry(&cases);
 interleavings(&cases);
 readiness(&cases);
 display_per_disc(&cases);
 subtitle_pair(&cases);
 encoding_per_file(&cases);
 reset_every_unit(&cases);
 {const char *names[]={"play","lock","hint","selection","commit","saved","display"};char p[200];
  for(unsigned i=0;i<7;i++){snprintf(p,sizeof p,"%s/%s",dir,names[i]);unlink(p);}}
 assert(!rmdir(dir));
 printf("subtitle_model_test passed: %u cases; D and the player's row with and without the window, the live edit of D, D following the source, the Folders view, the hooks with and without an engine, the Open's file, the one silent retry, interleavings and receipts, the readiness receipt (APPLIED when read, empty, one silent retry, the previous file back with its D, Off over a late READY, a newer SELECT, a refused check, the deadline, no loop, Close, the firmware Open, the display intent and play_dat byte 5, saves only for a read file, a probe meeting another playback, PGS never empty), the disc keeps only the viewer choices (SELECT, RED, the popup; never the firmware STOP / PLAY switches), play_dat's pair (the file's while shown, the player's at Off, at the end and at a disc left Off), the encoding per file (another file's key STALE, APPLIED once read, REFUSED with the file as it was, overtaken, Not now without a re-read, commits one at a time to the helper, the file gone, invalid requests), a viewer's On/Off just before the ending\n",cases);
 return 0;
}
