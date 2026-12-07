/* The real controller with the test engine (fake_engine.h): GREEN's live edit as the SUBTITLE EDIT_* ops reach it (step
 * 6e2: owned by its bus session) and its save on engage: one STYLE_GREEN_COMMIT
 * with the percent and TEXT's scope, its receipt engage's (two hops; the controller's producer seam ub_test_prod records
 * it and the test answers as engage would); the level this process starts with from the start-up hint (4.2 bit3). */
#define _GNU_SOURCE
int brightness_test_usleep(unsigned);
#define usleep brightness_test_usleep
#define UB_HOST_TEST 1
static char play_path[160],lock_path[160];
#define UB_PLAY_DAT play_path
#define UB_PLAY_LOCK lock_path
#include "tests/hosts/bdplay/bdplay_units.h"
#include "tests/hosts/bdplay/picker_world.h"
#include "tests/hosts/bdplay/hint_fixture.h"
#undef usleep
#include "fake_engine.h"
#include "tests/hosts/bdplay/prod_fake.h"
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
static uint32_t clock_value=1027;static unsigned char loaded_value=1;static unsigned seq;
int UFS_OpenDir(const char *path,uint32_t *h){(void)path;(void)h;return -1;}
int UFS_ReadDir(uint32_t h,void *p,void **res){(void)h;(void)p;(void)res;return -1;}
int UFS_CloseDir(uint32_t h){(void)h;return 0;}
static struct ub_sub_req request(unsigned op){
 struct ub_sub_req r;memset(&r,0,sizeof r);r.seq=++seq;r.epoch=bd.state.epoch;r.op=op;return r;
}
static int send_level(unsigned value,struct ub_sub_state *status){
 struct ub_sub_req r=request(UB_SUB_SET_TEXT_LEVEL);r.text_level.value=value;return ub_test_process(&r,status);
}
int brightness_test_usleep(unsigned value){
 struct timespec delay={value/1000000u,(long)(value%1000000u)*1000};return nanosleep(&delay,0);
}
/* engage's start-up hint for this process: its brightness (bit3, percent; -1 none) and the disc memory's file */
static void hint(int percent,const char *autoload){
 struct ub_bdplay_hint h;memset(&h,0,sizeof h);
 h.disc_flags=autoload?UB_HINT_D_AUTOLOAD:0;h.start_on=-1;h.start_position=-8;h.precision_on=1;
 if(autoload)snprintf(h.autoload,sizeof h.autoload,"%s",autoload);
 if(percent>=0){h.known|=UB_HINT_K_BRIGHTNESS;h.brightness_percent=(uint32_t)percent;}
 ub_test_hint(&h);
}
static void reset_fixture(int percent){
 struct ub_api a={0};seq=0;
 a.clock=&clock_value;a.loaded=&loaded_value;
 ub_test_bind(&a);ub_test_reset();fe_use();ub_test_prod(1);prod_seen=0;hint(percent,0);
}
/* an EDIT_* request of the brightness edit from a bus session; BEGIN names a new edit id (the client's) */
static unsigned edit_ids;
static struct ub_sub_req br_request(unsigned op,unsigned edit,unsigned value,unsigned session){
 struct ub_sub_req r=request(op);r.live.edit=op==UB_SUB_EDIT_BEGIN&&!edit?++edit_ids:edit;r.live.value=(int32_t)value;
 r.live.param=UB_LIVE_BRIGHTNESS;r.session=session;r.pid=(uint32_t)getpid();return r;
}
static int br_send(unsigned op,unsigned edit,unsigned value,struct ub_sub_state *out){
 struct ub_sub_req r=br_request(op,edit,value,3);return ub_test_process(&r,out);
}
static void open_fixture(void){assert(!ub_hook_open("/mnt/usb/sub/example.srt"));ub_test_refresh(&bd.state);}
static void stop_after_startup(int started,int timeout_ms){(void)timeout_ms;if(started)pthread_exit(0);}
static void tick(void){ub_test_ctl_lock();brightness_tick();snapshot();ub_test_ctl_unlock();}
/* the newest STYLE_GREEN_COMMIT the controller sent since the last look: its body and ticket (marked) */
static int green_sent(struct ub_style_green *g,uint32_t *ticket){
 int got=0;
 ub_test_flush();
 ub_test_ctl_lock();
 for(unsigned k=prod_seen;k<test_prod.n;k++){
  unsigned i=k%UB_TEST_PROD_LOG;
  if(test_prod.m[i].op==UB_STYLE_GREEN_COMMIT&&!ub_style_green_get(test_prod.m[i].b,test_prod.m[i].len,g)){*ticket=test_prod.m[i].ticket;got=1;}
 }
 prod_seen=test_prod.n;
 ub_test_ctl_unlock();
 return got;
}
static void green_receipt(uint32_t ticket,int32_t saved,int32_t reason,int32_t gen){
 ub_test_prod_answer(ticket,UB_BUS_M_TERMINAL,UB_BUS_O_APPLIED,saved,reason,gen,0,0);
}
int main(void){
 picker_world();
 char directory[]="/tmp/ub820-brightness-XXXXXX";assert(mkdtemp(directory));
 snprintf(play_path,sizeof play_path,"%s/play",directory);snprintf(lock_path,sizeof lock_path,"%s/lock",directory);
 struct ub_sub_state out;struct ub_style_green g;uint32_t tk,tk2;unsigned cases=0,edit,epoch,before;
 for(unsigned p=0;p<=100;p++){assert(ub_brightness_level(p)==(p*255u+50u)/100u);assert(ub_brightness_percent(ub_brightness_level(p))==p);}cases++;
 for(unsigned l=0;l<=255;l++)assert(ub_brightness_percent(l)==(l*100u+127u)/255u);
 cases++;
 reset_fixture(100);open_fixture();assert(!fe.level_calls&&fe.level==255&&bd.state.brightness_known&&bd.state.brightness_available&&bd.state.text_level==255);cases++;
 assert(!br_send(UB_SUB_EDIT_BEGIN,0,0,&out));edit=out.brightness_edit;assert(edit&&out.brightness_phase==UB_SUB_PHASE_PREVIEW);cases++;
 assert(!br_send(UB_SUB_EDIT_PREVIEW,edit,50,&out));assert(fe.level==128&&bds.text_level==128&&out.brightness_percent==50);cases++;
 before=fe.level_calls;assert(send_level(80,&out)==UB_BUSY&&fe.level_calls==before);cases++;
 assert(!br_send(UB_SUB_EDIT_CANCEL,edit,0,&out));assert(!out.brightness_edit&&fe.level==255&&bds.text_level==255);cases++;
 /* the exact level from before the edit comes back, not one rounded from a percent */
 fe.level=80;bds.text_level=80;
 assert(!br_send(UB_SUB_EDIT_BEGIN,0,0,&out));edit=out.brightness_edit;
 assert(!br_send(UB_SUB_EDIT_PREVIEW,edit,31,&out)&&fe.level==79);
 assert(!br_send(UB_SUB_EDIT_CANCEL,edit,0,&out)&&fe.level==80&&bds.text_level==80);cases++;
 assert(!br_send(UB_SUB_EDIT_BEGIN,0,0,&out));edit=out.brightness_edit;
 assert(br_send(UB_SUB_EDIT_COMMIT,edit,31,&out)==UB_SUB_E_LAG);assert(bd.brightness.phase==UB_SUB_PHASE_PREVIEW);cases++;   /* C.16: LAG, kept */
 /* C.16: brightness not available while the playback is live: NO_ENGINE, the PREVIEW kept (never STALE, which ends it) */
 assert(!br_send(UB_SUB_EDIT_PREVIEW,edit,31,&out));ub_test_ctl_lock();bd.brightness.fault=1;ub_test_ctl_unlock();
 assert(br_send(UB_SUB_EDIT_COMMIT,edit,31,&out)==UB_NO_ENGINE&&bd.brightness.phase==UB_SUB_PHASE_PREVIEW&&!green_sent(&g,&tk));
 ub_test_ctl_lock();bd.brightness.fault=0;ub_test_ctl_unlock();cases++;
 /* no engage to send the save to: refused, the PREVIEW still editable, nothing authorized */
 assert(!br_send(UB_SUB_EDIT_PREVIEW,edit,40,&out));ub_test_ctl_lock();test_prod.on=0;ub_test_ctl_unlock();
 assert(br_send(UB_SUB_EDIT_COMMIT,edit,40,&out)==UB_IO_ERROR&&bd.brightness.phase==UB_SUB_PHASE_PREVIEW&&!green_sent(&g,&tk));cases++;
 ub_test_ctl_lock();test_prod.on=1;ub_test_ctl_unlock();
 /* the COMMIT: one STYLE_GREEN_COMMIT (the percent, PGS-or-test engine: no scope, the edit's id, the playback), its
  * receipt deferred until engage's */
 assert(!br_send(UB_SUB_EDIT_COMMIT,edit,40,&out));
 assert(out.brightness_phase==UB_SUB_PHASE_COMMIT&&out.brightness_commit_level==102);
 assert(green_sent(&g,&tk)&&g.percent==40&&!g.is_text&&!g.scope&&g.edit_id==edit&&g.play_gen==bd.state.epoch);cases++;
 {unsigned commit=seq;
  assert(!ub_receipt_find(&out,commit));   /* deferred: its receipt waits for engage's */
  assert(br_send(UB_SUB_EDIT_BEGIN,0,0,&out)==UB_BUSY);assert(br_send(UB_SUB_EDIT_CANCEL,edit,0,&out)==UB_BUSY);cases++;
  ub_test_prod_answer(tk+100u,UB_BUS_M_TERMINAL,UB_BUS_O_APPLIED,UB_STORE_SAVED,0,1,0,0);tick();assert(bd.brightness.phase==UB_SUB_PHASE_COMMIT);cases++;   /* another ticket's */
  green_receipt(tk,UB_STORE_SAVED,UB_STORE_W_NONE,3);tick();assert(bd.brightness.phase==UB_SUB_PHASE_NONE&&bds.text_level==102);
  {const struct ub_sub_receipt *rc=ub_receipt_find(&bd.state,commit);assert(rc&&rc->outcome==UB_BUS_O_APPLIED&&rc->detail==UB_SUB_BRIGHT_SAVED&&rc->value==40);}}
 cases++;
 /* engage's NOT_SAVED (continuity, superseded, no stick: never "saved"); its DONE at admission (gate closed) */
 {static const int32_t why[3]={UB_STORE_W_CONTINUITY,UB_STORE_W_SUPERSEDED,UB_STORE_W_NO_MEDIA};
  for(unsigned i=0;i<3u;i++){
   unsigned commit;assert(!br_send(UB_SUB_EDIT_BEGIN,0,0,&out));edit=out.brightness_edit;
   assert(!br_send(UB_SUB_EDIT_PREVIEW,edit,45,&out)&&!br_send(UB_SUB_EDIT_COMMIT,edit,45,&out));commit=seq;assert(green_sent(&g,&tk));
   if(i<2)green_receipt(tk,UB_STORE_NOT_SAVED,why[i],0);
   else{uint8_t r4[4]={UB_STORE_W_GATE,0,0,0};ub_test_prod_answer(tk,UB_BUS_M_DONE,0,UB_STORE_APPLIED_ONLY,0,0,r4,4);}
   tick();{const struct ub_sub_receipt *rc=ub_receipt_find(&bd.state,commit);assert(!bd.brightness.phase&&rc&&rc->detail==UB_SUB_BRIGHT_ERROR);}
  }}
 cases++;
 /* no answer from engage within UB_BRIGHT_SAVE_WAIT_MS (before the bus's deadline): the edit ends, the receipt says UNKNOWN
  * (never Saved); engage's late receipt changes nothing; LOST: UNKNOWN */
 assert(!br_send(UB_SUB_EDIT_BEGIN,0,0,&out));edit=out.brightness_edit;
 assert(!br_send(UB_SUB_EDIT_PREVIEW,edit,40,&out)&&!br_send(UB_SUB_EDIT_COMMIT,edit,40,&out));assert(green_sent(&g,&tk));
 {unsigned commit=seq;tick();assert(bd.brightness.phase==UB_SUB_PHASE_COMMIT);
  ub_test_ctl_lock();bd.green.scope.due-=UB_BRIGHT_SAVE_WAIT_MS+1u;ub_test_ctl_unlock();tick();
  {const struct ub_sub_receipt *rc=ub_receipt_find(&bd.state,commit);assert(!bd.brightness.phase&&rc&&rc->outcome==UB_BUS_O_APPLIED&&rc->detail==UB_SUB_BRIGHT_UNKNOWN);}
  /* the next edit's COMMIT; the first's late receipt is not the second's */
  assert(!br_send(UB_SUB_EDIT_BEGIN,0,0,&out));edit=out.brightness_edit;
  assert(!br_send(UB_SUB_EDIT_PREVIEW,edit,42,&out)&&!br_send(UB_SUB_EDIT_COMMIT,edit,42,&out));commit=seq;assert(green_sent(&g,&tk2)&&tk2!=tk);
  green_receipt(tk,UB_STORE_SAVED,0,4);tick();assert(bd.brightness.phase==UB_SUB_PHASE_COMMIT);
  ub_test_prod_answer(tk2,UB_BUS_M_LOST,0,0,0,0,0,0);tick();
  {const struct ub_sub_receipt *rc=ub_receipt_find(&bd.state,commit);assert(!bd.brightness.phase&&rc&&rc->detail==UB_SUB_BRIGHT_UNKNOWN);}}
 cases++;
 /* COMMIT was accepted before Close: preserve its own epoch/receipt while
  * the playback's lifetime advances, and never reinterpret it as a new preview. */
 assert(!br_send(UB_SUB_EDIT_BEGIN,0,0,&out));edit=out.brightness_edit;epoch=out.epoch;
 assert(!br_send(UB_SUB_EDIT_PREVIEW,edit,60,&out));assert(!br_send(UB_SUB_EDIT_COMMIT,edit,60,&out));assert(green_sent(&g,&tk));
 assert(!ub_hook_close());assert(!ub_hook_open("/mnt/usb/sub/next.srt"));ub_test_refresh(&out);
 assert(out.epoch!=epoch&&out.brightness_commit_epoch==epoch&&out.brightness_edit_epoch==epoch&&bds.text_level==153&&fe.level==153);cases++;
 green_receipt(tk,UB_STORE_NOT_SAVED,UB_STORE_W_IO,0);tick();assert(!bd.brightness.phase&&bds.text_level==153);cases++;
 /* Ordinary preview is abandoned on a Close/Open. */
 assert(!br_send(UB_SUB_EDIT_BEGIN,0,0,&out));edit=out.brightness_edit;epoch=out.epoch;
 struct ub_sub_req stale=br_request(UB_SUB_EDIT_COMMIT,edit,20,3);
 assert(!br_send(UB_SUB_EDIT_PREVIEW,edit,20,&out));assert(!ub_hook_close());assert(!ub_hook_open("/mnt/usb/sub/third.srt"));
 assert(!bd.brightness.phase&&bds.text_level==153&&fe.level==153);assert(ub_test_process(&stale,&out)==UB_SUB_E_PLAYBACK);cases++;   /* R9: another playback's */
 /* The edit's owner is its bus session: another session's end leaves it; its own
  * connection lost (DETACHED) restores it once; a later GONE of the same session changes nothing more. */
 struct ub_sub_req r=br_request(UB_SUB_EDIT_BEGIN,0,0,7);
 assert(!ub_test_process(&r,&out));edit=out.brightness_edit;r=br_request(UB_SUB_EDIT_PREVIEW,edit,10,7);assert(!ub_test_process(&r,&out)&&fe.level==26);
 r=br_request(UB_SUB_EDIT_PREVIEW,edit,20,8);assert(ub_test_process(&r,&out)==UB_STALE&&fe.level==26);   /* not its edit */
 ub_test_session_end(8,0);assert(bd.brightness.phase==UB_SUB_PHASE_PREVIEW&&fe.level==26);
 ub_test_session_end(7,0);assert(!bd.brightness.phase&&bds.text_level==153&&fe.level==153);
 before=fe.level_calls;ub_test_session_end(7,1);assert(fe.level_calls==before);cases++;
 /* the hint's level: the engine starts with it */
 reset_fixture(50);open_fixture();assert(bds.text_level==128&&fe.level==128&&bd.state.brightness_available);cases++;
 /* Draw runs no controller code: 3 without an engine; the level is the controller's to restore */
 reset_fixture(50);assert(ub_hook_draw(clock_value)==3);ub_test_refresh(&out);assert(bds.text_level==128&&!out.brightness_available);cases++;
 /* the controller's start restores it (its thread until its first sleep after the first listing) */
 reset_fixture(50);ub_test_playback();ub_test_ctl_slept=stop_after_startup;pthread_t thread;
 assert(!pthread_create(&thread,0,ub_ctl_main,0));assert(!pthread_join(thread,0));ub_test_ctl_slept=0;ub_test_ctl_threaded(0);
 assert(!bd.brightness.seed_pending&&bds.text_level==128);open_fixture();assert(fe.level==128&&bd.state.brightness_available);cases++;
 /* hooks live before engage answered: an Open decided without the hint keeps the default; the next hint brings the
  * level, the next Open takes it */
 reset_fixture(50);ub_test_reset();ub_test_prod(1);   /* no engage: an Open asks and is decided without a hint */
 assert(!bd.brightness.seed_ok&&!bd.hint.held&&bds.text_level==255);open_fixture();assert(fe.level==255&&!bd.hint.held);
 hint(50,"/mnt/usb/sub/remembered.srt");assert(!ub_hook_close());open_fixture();
 assert(bd.brightness.seed_ok&&bd.hint.held&&!strcmp(bd.hint_autoload,"/mnt/usb/sub/remembered.srt")&&fe.level==128);cases++;
 /* a hint without the level (bit3 clear): unknown, the default kept, GREEN not offered */
 reset_fixture(-1);open_fixture();assert(bds.text_level==255&&!bd.brightness.seed_ok&&!bd.state.brightness_available);cases++;
 /* only the first hint's level: a later one (a refresh) never moves the level this process has */
 reset_fixture(50);open_fixture();hint(80,0);ub_test_refresh(&out);assert(bds.text_level==128);cases++;
 /* an edit id 0 and another playback's request are refused before any effect */
 reset_fixture(100);open_fixture();r=br_request(UB_SUB_EDIT_BEGIN,0,0,3);r.live.edit=0;
 assert(ub_test_process(&r,&out)==UB_BAD_PATH&&!bd.brightness.phase);cases++;
 r=br_request(UB_SUB_EDIT_BEGIN,0,0,3);r.epoch++;assert(ub_test_process(&r,&out)==UB_SUB_E_PLAYBACK&&!bd.brightness.phase);cases++;
 unlink(play_path);unlink(lock_path);assert(!rmdir(directory));
 printf("subtitle_brightness_test passed: %u cases; preview/cancel, the COMMIT as one STYLE_GREEN_COMMIT and its receipt (saved, not saved, applied only, unknown, a late or another ticket's, LOST), no engage: refused, the edit's session, the hint's level (bit3) and epoch safety\n",cases);return 0;
}
