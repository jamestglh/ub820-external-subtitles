/* bdplay's side of the disc memory, with Helper, host only: the real controller loop
 * (ub_ctl_main on its thread: its one poll(), the engage.sock client's real code) and the real io thread against engage
 * faked in a process of its own on the real bus server (tests/hosts/bdplay/engage_fake.h), the test engine in TEXT's
 * place (its file key and its encoding preset). Cases:
 *   R5a  the facts: staged latest-value merged while one stage is held at engage (one in flight per domain), the
 *        durable seq strictly growing in one space (STAGE and COMMIT)
 *   R5b  the user's sync COMMIT in two hops: deferred at engage, SAVED with the media_gen; DONE APPLIED_ONLY / NOT_SAVED
 *        at admission with their reason; REFUSED: not saved; P3: no receipt within 25 s: UNKNOWN, the store's later
 *        receipt not shown, and while that COMMIT is still open the next save is staged (never a COMMIT behind it)
 *   R5c  LOST: engage restarted (a new process) with a COMMIT open: dispsrv's ticket UNKNOWN, every fact of the disc
 *        staged again on the new incarnation, the current values
 *   H1   an Open decided without the hint: no disc for its playback, a sync save NO_MEMORY, nothing staged per disc
 *   E1   TEXT's start waits for the controller's STORE_GET(ENCODINGS, key): CURRENT and NOT_CURRENT with the key's
 *        value hand it to the start; none: Auto
 *   CP_ENC transitions: G1 (the answer), G2 (no answer in 1000 ms; the link down), G3 (a RELOAD overtakes one
 *        waiting: STALE, its lookup an orphan dropped, the newer one's own answer used), G4 (the playback's end:
 *        ABORTED), G5 (its deadline passed: TIMEOUT, the file shown stays), G6 (a natural Open's job no longer claimed:
 *        dropped, nothing started)
 *   T1-T4 the ending's evidence (5.4; the hook's one budget UB_LIFE_QUIESCE_WAIT_MS): T1 a fact held at engage (BUSY)
 *        when the playback ends: the hook waits, and returns as soon as engage admits it (ub_life_admitted wakes it),
 *        in the nested Close (C2) when stock calls it, E3 then not waiting; else in E3. T2 an open user COMMIT (admitted,
 *        no receipt) does not hold the ending; engage down or BUSY: the hook returns at the budget, "not admitted", and
 *        the fact stays queued and goes when engage answers (T4's last clause). T3 SessionEnd(1) with an admitted COMMIT:
 *        its receipt settles dispsrv's ticket later. T4 a fact refused: the hook returns at once, "refused".
 *   The fixes: S-B1 a sync save waiting behind a held stage when another disc's playback begins: sent for its
 *        own disc, and the first disc's unstaged On/Off staged for that disc; S-B3b a fact refused before the ending:
 *        "refused"; S-B3c SessionEnd(1) admitted, engage restarted, SessionEnd(0) of the same playback waits for the
 *        facts staged again; S-M2a a SAVED receipt readable only after the 25 s: UNKNOWN; S-M2b a save never sent by its
 *        25 s: its D staged; S-M3 a lookup answer after its 1000 ms: Auto; S-M4 the encoding memory never replaces a
 *        choice waiting for engage
 *   INT-M1 E1 lands between the controller's last life sample and a request (the test holds
 *        the controller; SessionEnd runs on its own thread; ENDING awaited by a predicate): a sync COMMIT, GREEN's COMMIT
 *        and a SET_ENCODING are refused STALE before any effect (no COMMIT, GREEN or ENC fact at engage; the preview
 *        reverted by the settle); a COMMIT admitted before E1 keeps its two-hop receipt
 * Time is real; every wait is a predicate with a bound. */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#include <pthread.h>
static char play_path[160],lock_path[160];
#define UB_PLAY_DAT play_path
#define UB_PLAY_LOCK lock_path
#include "tests/hosts/bdplay/bdplay_units.h"
#include "tests/hosts/bdplay/picker_world.h"
#include "fake_engine.h"
#include "tests/platform/bus/bus_test.h"
#include "tests/hosts/bdplay/engage_fake.h"
void ub_test_link(int on);

int UFS_OpenDir(const char *path,uint32_t *h){(void)path;(void)h;return -1;}
int UFS_ReadDir(uint32_t h,void *p,void **res){(void)h;(void)p;(void)res;return -1;}
int UFS_CloseDir(uint32_t h){(void)h;return 0;}
static uint64_t ms_now(void){uint64_t n=0;(void)ub_payload_now_ms(&n);return n;}
static uint32_t clock_v=1;static unsigned char loaded_v;
static const char DISC[]="0123456789abcdef0123456789abcdef";
static void engage_born(void){bus_write_engage_lock(getpid());}
/* the ending's exit line (lifecycle.c E3), as the log primitive appends it */
extern void (*ub_log_test_stall)(const char *bytes,size_t len);
static char exit_line[200];static volatile int e3_waits,c2_waits;
static void exit_seen(const char *b,size_t n){
 if(n<sizeof exit_line&&memmem(b,n,"SessionEnd exit",15)){memcpy(exit_line,b,n);exit_line[n]=0;}
 if(memmem(b,n,"SessionEnd original returned",28))__atomic_store_n(&e3_waits,1,__ATOMIC_RELEASE);   /* E3's waits follow */
 if(memmem(b,n,"Close nested",12))__atomic_store_n(&c2_waits,1,__ATOMIC_RELEASE);                   /* C2's waits follow */
}
static int at_e3(void){return __atomic_load_n(&e3_waits,__ATOMIC_ACQUIRE);}
static int at_c2(void){return __atomic_load_n(&c2_waits,__ATOMIC_ACQUIRE);}

/* ---- the controller, the io thread ---- */
static pthread_t ctl_t,io_t;
static void play_reset(void){
 unsigned char rec[8]={(unsigned char)-8,0,0,0,0,1,0,0};int fd=open(play_path,O_WRONLY|O_CREAT|O_TRUNC,0600);
 CHECK(fd>=0&&write(fd,rec,8)==8);close(fd);
}
static struct ub_bdplay_hint hint_disc(void){
 struct ub_bdplay_hint h;memset(&h,0,sizeof h);
 h.known=UB_HINT_K_DISC|UB_HINT_K_SUBMEM;h.disc_flags=UB_HINT_D_MEMORY|UB_HINT_D_START_DIR;memcpy(h.disc_id,DISC,33);strcpy(h.start_dir,"/mnt/usb/sub");
 h.start_on=-1;h.start_position=-8;h.precision_on=1;
 return h;
}
static int link_ready(void){int r;ub_test_ctl_lock();r=bd.link_state==UB_BUS_LINK_READY;ub_test_ctl_unlock();return r;}
static int wait_until(int (*pred)(void),unsigned ms){uint64_t end=ms_now()+ms;while(ms_now()<end){if(pred())return 1;usleep(2000);}return pred();}
static int committed(void){int r;ub_test_ctl_lock();r=bd.cur_committed&&!bd.cand.phase;ub_test_ctl_unlock();return r;}
static void start(void){
 struct ub_api a={0};struct ub_bdplay_hint h=hint_disc();a.clock=&clock_v;a.loaded=&loaded_v;
 ub_test_bind(&a);ub_test_reset();fe_use();fe.ready_at_start=1;fe.cues=3;loaded_v=0;memset(fe.key,0x5a,32);
 play_reset();
 ub_test_ctl_lock();bd.first_done=1;bd.brightness.seed_ok=1;ub_test_ctl_unlock();   /* the start-up listing is not under test */
 ef_init();ef_lock();ef->hint=h;ef->hint_mode=EF_OK;ef->stage_mode=ef->commit_mode=ef->get_mode=EF_OK;
 ef->get_have=0;ef->get_current=1;ef->stages=ef->enc_stages=ef->commits=ef->seq_bad=ef->gets=0;ef->commit_pending=0;
 memset(ef->last_seq,0,sizeof ef->last_seq);ef_unlock();   /* a new engage process: its own sessions */
 ef_on_birth=engage_born;ef_spawn();
 ub_test_link(1);
 ub_test_io_mode(IO_THREADED);CHECK(!pthread_create(&io_t,0,ub_io_main,0));ub_test_io_thread(io_t);
 CHECK(!pthread_create(&ctl_t,0,ub_ctl_main,0));
 CHECK(wait_until(link_ready,5000));
}
static void stop(void){
 ub_test_ctl_thread_stop(ctl_t);ub_test_ctl_threaded(0);ub_test_io_thread_stop();ub_test_io_mode(IO_AUTO);ef_end();
}
static void open_natural(const char *path){CHECK(ub_hook_open(path)==0);CHECK(wait_until(committed,5000));}
static struct ub_sub_state st;static uint32_t seqn=100,edit_ids,edit_id;
static int request(uint32_t op){
 struct ub_sub_req r;memset(&r,0,sizeof r);r.seq=++seqn;ub_test_ctl_lock();r.epoch=bd.state.epoch;ub_test_ctl_unlock();r.op=op;
 return ub_test_process(&r,&st);
}
static int live(uint32_t op,int32_t value){
 struct ub_sub_req r;int rc;memset(&r,0,sizeof r);r.seq=++seqn;ub_test_ctl_lock();r.epoch=bd.state.epoch;ub_test_ctl_unlock();r.op=op;
 r.live.edit=op==UB_SUB_EDIT_BEGIN?++edit_ids:edit_id;r.live.value=value;r.live.param=UB_LIVE_SYNC;
 rc=ub_test_process(&r,&st);
 if(op==UB_SUB_EDIT_BEGIN&&rc==UB_OK)edit_id=r.live.edit;
 return rc;
}
static const struct ub_sub_receipt *receipt(uint32_t id){ub_test_refresh(&st);return ub_receipt_find(&st,id);}
/* a sync save of D through the window: BEGIN, PREVIEW, COMMIT (the edit's COMMIT deferred on bdplay.sock) */
static void save_d(int32_t ms){CHECK(live(UB_SUB_EDIT_BEGIN,0)==UB_OK&&live(UB_SUB_EDIT_PREVIEW,ms)==UB_OK&&live(UB_SUB_EDIT_COMMIT,ms)==UB_OK);}
static int edit_ended(void){int r;ub_test_ctl_lock();r=bd.brightness.phase==UB_SUB_PHASE_NONE;ub_test_ctl_unlock();return r;}
static int engage_holds_commit(void){return ef_pending();}
static int saved_is(uint32_t saved,uint32_t reason,uint32_t gen,int32_t ms){
 int r;ub_test_ctl_lock();
 r=bd.state.sync_saved.saved==saved&&bd.state.sync_saved.reason==reason&&bd.state.sync_saved.media_gen==gen&&bd.state.sync_saved.value_ms==ms;
 ub_test_ctl_unlock();return r;
}
/* the viewer's On/Off as a control sets it: the disc's fact at its acceptance, under the playback's scope */
static void viewer(int on){ub_test_ctl_lock();atomic_write(&bd.preferred_enabled,(uint32_t)on);atomic_write(&bd.display_known,1);{struct ctl_scope s;ctl_scope_here(&s);fact_display(&s,on);}ub_test_ctl_unlock();ub_ctl_wake();}
static unsigned stages(void){return ef_count(&ef->stages);}
static unsigned want_stages;
static int stages_reached(void){return stages()>=want_stages;}
static int quiet(void){int r;ub_test_ctl_lock();r=!bd.sm.pend&&!bd.sm.stage_ticket;ub_test_ctl_unlock();return r;}

static void r5a(void){
 struct ub_submem_delta last;
 CASE("R5a");
 start();open_natural("/mnt/usb/sub/a.srt");
 ef_mode(&ef->stage_mode,EF_BUSY);   /* engage holds the next stage at the head (BUSY, retried) */
 viewer(0);want_stages=0;usleep(100000);
 viewer(1);usleep(20000);viewer(0);usleep(20000);viewer(1);usleep(20000);viewer(0);usleep(100000);
 CHECK(stages()==0);
 ef_mode(&ef->stage_mode,EF_OK);
 want_stages=2;CHECK(wait_until(stages_reached,3000));CHECK(wait_until(quiet,3000));usleep(200000);
 ef_lock();last=ef->stage_log[(ef->stages-1)%EF_LOG];
 CHECK(ef->stages==2&&(last.set&UB_SUBMEM_DISPLAY)&&last.display==0&&!strcmp(last.disc_id,DISC)&&!ef->seq_bad&&ef->stage_urgency[0]==UB_STORE_LATER);
 ef_unlock();
 (void)ub_hook_session_end(0);stop();
}
static void r5b(void){
 uint64_t now;
 CASE("R5b");
 start();open_natural("/mnt/usb/sub/a.srt");
 /* deferred at engage, then SAVED on media_gen 5 */
 save_d(1500);CHECK(wait_until(engage_holds_commit,3000));
 ef_lock();CHECK(ef->commit_last.set==UB_SUBMEM_SYNC&&ef->commit_last.sync_ms==1500&&!strcmp(ef->commit_last.file,"/mnt/usb/sub/a.srt")&&!strcmp(ef->commit_last.disc_id,DISC));ef_unlock();
 usleep(300000);CHECK(!edit_ended());   /* no store receipt: the edit's COMMIT waits */
 ef_settle(UB_STORE_SAVED,UB_STORE_W_NONE,5);CHECK(wait_until(edit_ended,3000));
 CHECK(saved_is(UB_SYNC_SAVE_SAVED,UB_STORE_W_NONE,5,1500));
 /* answered at admission: gate closed (APPLIED_ONLY), no verified stick (NOT_SAVED) */
 ef_mode(&ef->commit_mode,EF_DONE_APPLIED_ONLY);save_d(1600);CHECK(wait_until(edit_ended,3000));
 CHECK(saved_is(UB_SYNC_SAVE_NOT_SAVED,UB_STORE_W_GATE,0,1600));
 ef_mode(&ef->commit_mode,EF_DONE_NOT_SAVED);save_d(1700);CHECK(wait_until(edit_ended,3000));
 CHECK(saved_is(UB_SYNC_SAVE_NOT_SAVED,UB_STORE_W_NO_MEDIA,0,1700));
 ef_mode(&ef->commit_mode,EF_REFUSE);save_d(1800);CHECK(wait_until(edit_ended,3000));
 CHECK(saved_is(UB_SYNC_SAVE_NOT_SAVED,0,0,1800));
 /* P3: no receipt within 25 s: UNKNOWN, before the bus's 30 s */
 ef_mode(&ef->commit_mode,EF_OK);save_d(1900);CHECK(wait_until(engage_holds_commit,3000));
 CHECK(!ub_payload_now_ms(&now));ub_test_ctl_lock();bd.sm.commit.scope.due-=UB_SYNC_COMMIT_WAIT_MS+1u;ub_test_ctl_unlock();ub_ctl_wake();
 CHECK(wait_until(edit_ended,3000));CHECK(saved_is(UB_SYNC_SAVE_UNKNOWN,0,0,1900));
 /* the next save while that COMMIT is still open at engage: staged, UNKNOWN; no second COMMIT */
 {unsigned c0=ef_count(&ef->commits);want_stages=stages()+1;
  save_d(2000);CHECK(wait_until(edit_ended,3000));CHECK(saved_is(UB_SYNC_SAVE_UNKNOWN,0,0,2000));
  CHECK(wait_until(stages_reached,3000)&&ef_count(&ef->commits)==c0);
  ef_lock();CHECK((ef->stage_log[(ef->stages-1)%EF_LOG].set&UB_SUBMEM_SYNC)&&ef->stage_log[(ef->stages-1)%EF_LOG].sync_ms==2000);ef_unlock();}
 /* the first's late receipt: not shown; the slot at engage free again (the next save is a COMMIT) */
 ef_settle(UB_STORE_SAVED,UB_STORE_W_NONE,6);usleep(300000);CHECK(saved_is(UB_SYNC_SAVE_UNKNOWN,0,0,2000));
 {int open_;ub_test_ctl_lock();open_=bd.sm.commit.ticket!=0;ub_test_ctl_unlock();CHECK(!open_);}
 save_d(2100);CHECK(wait_until(engage_holds_commit,3000));ef_settle(UB_STORE_NOT_SAVED,UB_STORE_W_SUPERSEDED,0);
 CHECK(wait_until(edit_ended,3000));CHECK(saved_is(UB_SYNC_SAVE_NOT_SAVED,UB_STORE_W_SUPERSEDED,0,2100));
 ef_lock();CHECK(!ef->seq_bad);ef_unlock();
 (void)ub_hook_session_end(0);stop();
}
static unsigned restaged_from;
static int restaged(void){
 int r=0;ef_lock();
 for(unsigned k=restaged_from;k<ef->stages;k++){const struct ub_submem_delta *d=&ef->stage_log[k%EF_LOG];
  if((d->set&(UB_SUBMEM_SYNC|UB_SUBMEM_DISPLAY))==(UB_SUBMEM_SYNC|UB_SUBMEM_DISPLAY)&&d->sync_ms==2400&&d->display==0&&!strcmp(d->file,"/mnt/usb/sub/a.srt"))r=1;}
 ef_unlock();return r;
}
static void r5c(void){
 CASE("R5c");
 start();open_natural("/mnt/usb/sub/a.srt");
 viewer(0);want_stages=1;CHECK(wait_until(stages_reached,3000));
 save_d(2400);CHECK(wait_until(engage_holds_commit,3000));
 ef_lock();restaged_from=ef->stages;ef_unlock();
 ef_restart();   /* a new engage process: the COMMIT LOST */
 CHECK(wait_until(edit_ended,5000));CHECK(saved_is(UB_SYNC_SAVE_UNKNOWN,0,0,2400));
 CHECK(wait_until(restaged,5000));   /* the disc's facts again, the current values: D 2400 and Off */
 (void)ub_hook_session_end(0);stop();
}
static void h1_no_disc(void){
 CASE("H1 no disc");
 start();ef_mode(&ef->hint_mode,EF_BUSY);   /* the hint never comes: decided without it after 1500 ms */
 open_natural("/mnt/usb/sub/a.srt");
 {int d;ub_test_ctl_lock();d=bd.sm.disc[0];ub_test_ctl_unlock();CHECK(!d);}
 save_d(1500);CHECK(wait_until(edit_ended,3000));
 {int r;ub_test_ctl_lock();r=bd.state.sync_saved.saved==UB_SYNC_SAVE_NO_MEMORY;ub_test_ctl_unlock();CHECK(r);}
 viewer(0);usleep(300000);CHECK(ef_count(&ef->commits)==0&&stages()==0);
 (void)ub_hook_session_end(0);stop();
}
/* ---- E1 and CP_ENC ---- */
static int started(void){int r;ub_test_ctl_lock();r=fe.starts;ub_test_ctl_unlock();return r;}
static int want_starts;
static int starts_reached(void){return started()>=want_starts;}
static void enc_answer(int have,uint32_t enc,int current){ef_lock();ef->get_have=have;ef->get_enc=enc;ef->get_current=current;ef->get_mode=EF_OK;ef_unlock();}
static int start_enc(void){int r;ub_test_ctl_lock();r=fe.start_have?(int)fe.start_enc:-1;ub_test_ctl_unlock();return r;}
static int phase_is(int phase){int r;ub_test_ctl_lock();r=bd.cand.phase==phase;ub_test_ctl_unlock();return r;}
static int in_enc(void){return phase_is(CP_ENC);}
static int no_cand(void){return phase_is(CP_NONE);}
static void e1(void){
 uint64_t t0;uint32_t id1,id2;const struct ub_sub_receipt *r;
 CASE("E1 G1");
 start();fe.file_keys=1;enc_answer(1,6,1);
 open_natural("/mnt/usb/sub/a.srt");
 CHECK(start_enc()==6);ef_lock();CHECK(ef->gets>=1&&!memcmp(ef->get_key,fe.key,32));ef_unlock();
 /* NOT_CURRENT with the key's value (this run's choice): used */
 enc_answer(1,4,0);want_starts=started()+1;CHECK(request(UB_SUB_RELOAD)==UB_OK);CHECK(wait_until(starts_reached,3000));CHECK(start_enc()==4);
 /* none stored: Auto */
 enc_answer(0,0,1);want_starts=started()+1;CHECK(request(UB_SUB_RELOAD)==UB_OK);CHECK(wait_until(starts_reached,3000));CHECK(start_enc()==-1);
 CHECK(wait_until(committed,3000));
 CASE("G2 timeout");
 ef_mode(&ef->get_mode,EF_BUSY);want_starts=started()+1;t0=ms_now();
 CHECK(request(UB_SUB_RELOAD)==UB_OK);CHECK(wait_until(starts_reached,4000));
 CHECK(ms_now()-t0>=UB_ENC_LOOKUP_MS&&ms_now()-t0<UB_ENC_LOOKUP_MS+1500&&start_enc()==-1);CHECK(wait_until(committed,3000));
 CASE("G3 overtaken");
 ef_mode(&ef->get_mode,EF_BUSY);
 CHECK(request(UB_SUB_RELOAD)==UB_OK);id1=seqn;CHECK(wait_until(in_enc,2000));
 {int s0=started();unsigned a0=ef_count(&ef->get_answers);
  CHECK(request(UB_SUB_RELOAD)==UB_OK);id2=seqn;
  CHECK((r=receipt(id1))&&r->outcome==UB_BUS_O_STALE);   /* waiting for its lookup, no engine of its own: STALE */
  enc_answer(1,7,1);CHECK(wait_until(no_cand,3000));
  CHECK(started()==s0+1&&start_enc()==7);                  /* the newer one's own lookup answered it ... */
  CHECK(ef_count(&ef->get_answers)==a0+2u);                /* ... after the orphan's answer was dropped */
  CHECK((r=receipt(id2))&&r->outcome==UB_BUS_O_APPLIED);}
 CASE("G5 deadline");
 ef_mode(&ef->get_mode,EF_BUSY);
 {int s0=started();
  CHECK(request(UB_SUB_RELOAD)==UB_OK);id1=seqn;CHECK(wait_until(in_enc,2000));
  ub_test_ctl_lock();bd.cand.scope.due-=UB_LOAD_DEADLINE_MS+1u;ub_test_ctl_unlock();ub_ctl_wake();
  CHECK(wait_until(no_cand,UB_ENC_LOOKUP_MS/2));   /* at the next tick, not at the lookup's own bound */
  CHECK((r=receipt(id1))&&r->outcome==UB_BUS_O_REFUSED&&r->detail==UB_SUBTITLE_WHY_TIMEOUT&&started()==s0);
  {int x;ub_test_ctl_lock();x=bd.cur_committed&&eng_now()!=0;ub_test_ctl_unlock();CHECK(x);}}   /* C1: the file shown stays */
 CASE("G4 end");
 {int s0=started();
  CHECK(request(UB_SUB_RELOAD)==UB_OK);id1=seqn;CHECK(wait_until(in_enc,2000));
  (void)ub_hook_session_end(0);CHECK(wait_until(no_cand,3000));
  CHECK((r=receipt(id1))&&r->outcome==UB_BUS_O_ABORTED&&started()==s0);}
 stop();
 CASE("G2 link down");
 start();fe.file_keys=1;enc_answer(1,6,1);open_natural("/mnt/usb/sub/a.srt");CHECK(start_enc()==6);
 ef_end();   /* engage gone */
 CHECK(wait_until(committed,3000));
 {uint64_t end=ms_now()+3000;while(ms_now()<end&&link_ready())usleep(2000);}
 CHECK(!link_ready());
 want_starts=started()+1;t0=ms_now();CHECK(request(UB_SUB_RELOAD)==UB_OK);CHECK(wait_until(starts_reached,2000));
 CHECK(ms_now()-t0<UB_ENC_LOOKUP_MS&&start_enc()==-1);   /* at once: no link, nothing to wait for */
 (void)ub_hook_session_end(0);stop();
}
static int hook_rc=-9;
static void *open_thread(void *u){(void)u;__atomic_store_n(&hook_rc,ub_hook_open("/mnt/usb/sub/a.srt"),__ATOMIC_RELEASE);return 0;}
static void g6(void){
 pthread_t t;
 CASE("G6 job gone");
 start();fe.file_keys=1;ef_mode(&ef->get_mode,EF_BUSY);
 CHECK(!pthread_create(&t,0,open_thread,0));CHECK(wait_until(in_enc,5000));
 ub_test_ctl_lock();bd.cand.scope.due=(uint32_t)ms_now()-1u;ub_test_ctl_unlock();ub_ctl_wake();   /* its job's deadline as passed */
 CHECK(wait_until(no_cand,UB_ENC_LOOKUP_MS/2)&&started()==0);   /* at the next tick, not at the lookup's own bound */
 (void)ub_hook_session_end(0);pthread_join(t,0);CHECK(started()==0);
 stop();
}
/* ---- T1-T4: the ending's evidence ---- */
static int close_nested;static uint64_t close_back;
static int stock_session_end(int notify){   /* stock's SessionEnd (8 B1): Close nested while loaded */
 (void)notify;
 if(close_nested){(void)ub_hook_close();close_back=ms_now();}
 return 0;
}
static uint64_t end_ms;static volatile int end_done;
static void *end_thread(void *u){uint64_t t0=ms_now();(void)ub_hook_session_end((int)(intptr_t)u);end_ms=ms_now()-t0;__atomic_store_n(&end_done,1,__ATOMIC_RELEASE);return 0;}
static int end_returned(void){return __atomic_load_n(&end_done,__ATOMIC_ACQUIRE);}
static pthread_t end_t;
static void end_begin(int notify){exit_line[0]=0;end_done=0;close_back=0;e3_waits=c2_waits=0;CHECK(!pthread_create(&end_t,0,end_thread,(void*)(intptr_t)notify));}
static void end_join(void){pthread_join(end_t,0);}
static int fact_pending(void){int r;ub_test_ctl_lock();r=bd.sm.stage_ticket||bd.sm.pend;ub_test_ctl_unlock();return r;}
static int fact_sent(void){int r;ub_test_ctl_lock();r=bd.sm.stage_ticket!=0;ub_test_ctl_unlock();return r;}
static int refused_seen(void){int r;ub_test_ctl_lock();r=bd.end_failed!=0;ub_test_ctl_unlock();return r;}
static int display_pending(void){int r;ub_test_ctl_lock();r=(bd.sm.pend&UB_SUBMEM_DISPLAY)!=0;ub_test_ctl_unlock();return r;}
static void t_cases(void){
 uint64_t t0;unsigned s0;
 ub_log_test_stall=exit_seen;ub_original_session_end=stock_session_end;
 /* T1 in E3: no nested Close */
 CASE("T1 E3");
 start();open_natural("/mnt/usb/sub/a.srt");close_nested=0;
 ef_mode(&ef->stage_mode,EF_BUSY);s0=stages();viewer(0);CHECK(wait_until(fact_sent,2000));
 viewer(1);CHECK(wait_until(display_pending,2000));   /* a second fact, held behind the first (one in flight per domain) */
 t0=ms_now();end_begin(1);CHECK(wait_until(at_e3,2000));usleep(150000);CHECK(!end_returned());   /* in E3's wait for engage */
 ef_mode(&ef->stage_mode,EF_OK);CHECK(wait_until(end_returned,UB_LIFE_QUIESCE_WAIT_MS));end_join();
 CHECK(end_ms>=100&&end_ms<UB_LIFE_QUIESCE_WAIT_MS&&stages()==s0+2&&strstr(exit_line,"facts admitted)"));
 ef_lock();CHECK(ef->stage_urgency[(ef->stages-1)%EF_LOG]==UB_STORE_NOW&&ef->stage_log[(ef->stages-1)%EF_LOG].display==1);ef_unlock();   /* the
                                                                    * fact held at the ending went NOW (5.4: LATER becomes NOW) */
 (void)t0;stop();
 /* T1 in C2: the nested Close waits, E3 then does not */
 CASE("T1 C2");
 start();open_natural("/mnt/usb/sub/a.srt");loaded_v=1;close_nested=1;
 ef_mode(&ef->stage_mode,EF_BUSY);s0=stages();viewer(0);CHECK(wait_until(fact_sent,2000));
 t0=ms_now();end_begin(1);CHECK(wait_until(at_c2,2000));usleep(150000);CHECK(!end_returned()&&!close_back);
 ef_mode(&ef->stage_mode,EF_OK);CHECK(wait_until(end_returned,UB_LIFE_QUIESCE_WAIT_MS));end_join();
 CHECK(close_back&&close_back-t0>=150&&ms_now()-close_back<UB_LIFE_QUIESCE_WAIT_MS/2&&end_ms<UB_LIFE_QUIESCE_WAIT_MS&&stages()==s0+1&&strstr(exit_line,"facts admitted)"));
 close_nested=0;loaded_v=0;stop();
 /* T2 an open user COMMIT does not hold the ending; T3 its receipt after SessionEnd(1) */
 CASE("T2 COMMIT open / T3");
 start();open_natural("/mnt/usb/sub/a.srt");
 save_d(1500);CHECK(wait_until(engage_holds_commit,3000));
 viewer(0);end_begin(1);CHECK(wait_until(end_returned,UB_LIFE_QUIESCE_WAIT_MS));end_join();
 CHECK(end_ms<UB_LIFE_QUIESCE_WAIT_MS/2&&strstr(exit_line,"facts admitted)")&&!edit_ended());
 ef_settle(UB_STORE_SAVED,UB_STORE_W_NONE,5);CHECK(wait_until(edit_ended,3000));CHECK(saved_is(UB_SYNC_SAVE_SAVED,UB_STORE_W_NONE,5,1500));
 stop();
 /* T2 BUSY: the budget; T4's last clause: the fact stays queued and goes when engage answers */
 CASE("T2 busy");
 start();open_natural("/mnt/usb/sub/a.srt");
 ef_mode(&ef->stage_mode,EF_BUSY);s0=stages();viewer(0);CHECK(wait_until(fact_sent,2000));
 end_begin(1);CHECK(wait_until(end_returned,UB_LIFE_QUIESCE_WAIT_MS+1000));end_join();
 CHECK(end_ms>=UB_LIFE_QUIESCE_WAIT_MS&&strstr(exit_line,"facts not admitted (engage down or busy))")&&fact_pending());
 ef_mode(&ef->stage_mode,EF_OK);want_stages=s0+1;CHECK(wait_until(stages_reached,3000));CHECK(wait_until(quiet,3000));
 stop();
 /* T2 engage down: the budget, the fact kept; delivered to the next engage */
 CASE("T2 down");
 start();open_natural("/mnt/usb/sub/a.srt");
 s0=stages();ef_end();{uint64_t end=ms_now()+3000;while(ms_now()<end&&link_ready())usleep(2000);}CHECK(!link_ready());
 viewer(0);end_begin(1);CHECK(wait_until(end_returned,UB_LIFE_QUIESCE_WAIT_MS+1000));end_join();
 CHECK(end_ms>=UB_LIFE_QUIESCE_WAIT_MS&&strstr(exit_line,"facts not admitted (engage down or busy))")&&fact_pending());
 ef_spawn();CHECK(wait_until(link_ready,5000));want_stages=s0+1;CHECK(wait_until(stages_reached,5000));
 stop();
 /* T4 a fact refused: at once */
 CASE("T4 refused");
 start();open_natural("/mnt/usb/sub/a.srt");
 ef_mode(&ef->stage_mode,EF_BUSY);viewer(0);CHECK(wait_until(fact_sent,2000));
 end_begin(1);usleep(100000);CHECK(!end_returned());
 ef_mode(&ef->stage_mode,EF_REFUSE);CHECK(wait_until(end_returned,UB_LIFE_QUIESCE_WAIT_MS));end_join();   /* refused after the ending */
 CHECK(end_ms<100+UB_LIFE_QUIESCE_WAIT_MS/2&&strstr(exit_line,"facts refused)"));
 stop();
 /* S-B3b: a fact refused before the ending: the ending says so */
 CASE("S-B3b refused before");
 start();open_natural("/mnt/usb/sub/a.srt");
 ef_mode(&ef->stage_mode,EF_REFUSE);viewer(0);CHECK(wait_until(refused_seen,2000));CHECK(wait_until(quiet,2000));
 end_begin(1);CHECK(wait_until(end_returned,UB_LIFE_QUIESCE_WAIT_MS));end_join();
 CHECK(end_ms<UB_LIFE_QUIESCE_WAIT_MS/2&&strstr(exit_line,"facts refused)"));
 stop();
 /* S-B3c: two endings of one playback: the second waits for what a new engage still lacks */
 CASE("S-B3c two endings");
 start();open_natural("/mnt/usb/sub/a.srt");
 viewer(0);want_stages=1;CHECK(wait_until(stages_reached,2000));CHECK(wait_until(quiet,2000));
 end_begin(1);CHECK(wait_until(end_returned,UB_LIFE_QUIESCE_WAIT_MS));end_join();CHECK(strstr(exit_line,"facts admitted)"));
 ef_mode(&ef->stage_mode,EF_BUSY);ef_restart();   /* a new engage: everything staged again, held at its head */
 CHECK(wait_until(link_ready,5000));CHECK(wait_until(fact_sent,3000));
 end_begin(0);CHECK(wait_until(end_returned,UB_LIFE_QUIESCE_WAIT_MS+1000));end_join();
 CHECK(end_ms>=UB_LIFE_QUIESCE_WAIT_MS&&strstr(exit_line,"facts not admitted (engage down or busy))"));
 ef_mode(&ef->stage_mode,EF_OK);CHECK(wait_until(quiet,3000));
 stop();
 ub_log_test_stall=0;ub_original_session_end=0;
}
/* ---- the fixes ---- */
static const char DISC_B[]="fedcba9876543210fedcba9876543210";
static int commit_disc_is(const char *disc){int r;ef_lock();r=ef->commits&&!strcmp(ef->commit_last.disc_id,disc)&&ef->commit_last.sync_ms==1500&&
 !strcmp(ef->commit_last.file,"/mnt/usb/sub/a.srt");ef_unlock();return r;}
static int staged_for(const char *disc,uint32_t bit,int display){
 int found=0,bad=0;ef_lock();
 for(unsigned k=0;k<ef->stages&&k<EF_LOG;k++){const struct ub_submem_delta *d=&ef->stage_log[(ef->stages-1-k)%EF_LOG];
  if(!strcmp(d->disc_id,disc)&&(d->set&bit)&&(bit!=UB_SUBMEM_DISPLAY||d->display==display))found=1;
  if((d->set&UB_SUBMEM_SYNC)&&strcmp(d->disc_id,DISC)&&!strcmp(d->file,"/mnt/usb/sub/a.srt"))bad=1;}   /* A's D under another disc */
 ef_unlock();return found&&!bad;
}
static int b1_done(void){return commit_disc_is(DISC)&&staged_for(DISC,UB_SUBMEM_DISPLAY,1);}
static void sol_fixes(void){
 uint64_t now;
 /* S-B1 */
 CASE("S-B1 another disc");
 ub_original_session_end=0;
 start();open_natural("/mnt/usb/sub/a.srt");
 ef_mode(&ef->stage_mode,EF_BUSY);viewer(0);CHECK(wait_until(fact_sent,2000));
 save_d(1500);usleep(100000);CHECK(ef_count(&ef->commits)==0);   /* behind the held stage */
 viewer(1);CHECK(wait_until(display_pending,2000));
 (void)ub_hook_session_end(1);                                   /* its budget: the facts still held */
 ef_lock();memcpy(ef->hint.disc_id,DISC_B,33);ef_unlock();       /* the next playback is another disc */
 open_natural("/mnt/usb/sub/b.srt");
 {int d;ub_test_ctl_lock();d=equal(bd.sm.disc,DISC_B)&&bd.sm.prev.pend==UB_SUBMEM_DISPLAY;ub_test_ctl_unlock();CHECK(d);}
 ef_mode(&ef->stage_mode,EF_OK);CHECK(wait_until(b1_done,5000));
 ef_settle(UB_STORE_SAVED,UB_STORE_W_NONE,5);CHECK(wait_until(quiet,3000));
 CHECK(!staged_for(DISC_B,UB_SUBMEM_SYNC,0));
 (void)ub_hook_session_end(0);stop();
 /* S-M2a: a SAVED receipt read only after the 25 s: not shown */
 CASE("S-M2a late receipt");
 start();open_natural("/mnt/usb/sub/a.srt");
 save_d(1500);CHECK(wait_until(engage_holds_commit,3000));
 ub_test_ctl_lock();CHECK(!ub_payload_now_ms(&now));bd.sm.commit.scope.due-=UB_SYNC_COMMIT_WAIT_MS+1u;
 ef_settle(UB_STORE_SAVED,UB_STORE_W_NONE,5);usleep(200000);ub_test_ctl_unlock();   /* the receipt waits in the socket */
 ub_ctl_wake();CHECK(wait_until(edit_ended,3000));CHECK(saved_is(UB_SYNC_SAVE_UNKNOWN,0,0,1500));
 (void)ub_hook_session_end(0);stop();
 /* S-M2b: a save never sent by its 25 s (behind a held stage): its D staged for its disc */
 CASE("S-M2b never sent");
 start();open_natural("/mnt/usb/sub/a.srt");
 ef_mode(&ef->stage_mode,EF_BUSY);viewer(0);CHECK(wait_until(fact_sent,2000));
 save_d(1600);usleep(100000);
 ub_test_ctl_lock();CHECK(!ub_payload_now_ms(&now));bd.sm.commit.scope.due-=UB_SYNC_COMMIT_WAIT_MS+1u;ub_test_ctl_unlock();ub_ctl_wake();
 CHECK(wait_until(edit_ended,3000));CHECK(saved_is(UB_SYNC_SAVE_UNKNOWN,0,0,1600));
 ef_mode(&ef->stage_mode,EF_OK);CHECK(wait_until(quiet,3000));
 {int r=0;ef_lock();for(unsigned k=0;k<ef->stages&&k<EF_LOG;k++){const struct ub_submem_delta *d=&ef->stage_log[(ef->stages-1-k)%EF_LOG];
   if((d->set&UB_SUBMEM_SYNC)&&d->sync_ms==1600&&!strcmp(d->disc_id,DISC))r=1;}
  CHECK(r&&ef->commits==0);ef_unlock();}
 (void)ub_hook_session_end(0);stop();
 /* S-M2b': the same while the next playback has no disc (no hint): A's D is staged for A */
 CASE("S-M2b' a hintless next playback");
 start();open_natural("/mnt/usb/sub/a.srt");
 ef_mode(&ef->stage_mode,EF_BUSY);viewer(0);CHECK(wait_until(fact_sent,2000));
 save_d(1700);usleep(100000);CHECK(ef_count(&ef->commits)==0);
 (void)ub_hook_session_end(1);
 ef_mode(&ef->hint_mode,EF_BUSY);open_natural("/mnt/usb/sub/b.srt");   /* decided without a hint: no disc for it */
 {int d;ub_test_ctl_lock();d=bd.sm.disc[0]==0&&equal(bd.sm.all.disc_id,DISC)&&bd.sm.commit.want;ub_test_ctl_unlock();CHECK(d);}
 ub_test_ctl_lock();CHECK(!ub_payload_now_ms(&now));bd.sm.commit.scope.due-=UB_SYNC_COMMIT_WAIT_MS+1u;ub_test_ctl_unlock();ub_ctl_wake();
 CHECK(wait_until(edit_ended,3000));
 ef_mode(&ef->stage_mode,EF_OK);ef_mode(&ef->hint_mode,EF_OK);CHECK(wait_until(quiet,3000));
 {int r=0;ef_lock();for(unsigned k=0;k<ef->stages&&k<EF_LOG;k++){const struct ub_submem_delta *d=&ef->stage_log[(ef->stages-1-k)%EF_LOG];
   if((d->set&UB_SUBMEM_SYNC)&&d->sync_ms==1700&&!strcmp(d->disc_id,DISC))r=1;}
  ef_unlock();CASE("S-M2b' A's D staged under A");CHECK(r);}
 (void)ub_hook_session_end(0);stop();
 /* S-M3: a lookup answer of its own candidate is taken by its ticket (in time or after its 1000 ms) and applied only
  * through the candidate's checked step: with no playback nothing is applied either way, K5 settles
  * it (the value used in time and Auto late, with a playback: admission_test due_boundary) */
 CASE("S-M3 late answer");
 start();
 {uint8_t body[UB_STORE_ANSWER_HDR+4];struct ub_store_answer_hdr a;
  memset(&a,0,sizeof a);a.value_len=UB_ENC_GET_VALUE_BYTES;ub_store_answer_hdr_put(body,&a);ub_bus_put32(body+UB_STORE_ANSWER_HDR,7);
  ub_test_ctl_lock();
  zero(&bd.cand,sizeof bd.cand);bd.cand.phase=CP_ENC;bd.cand.enc_id=7;bd.cand.enc_asked=1;bd.eget.ticket=55;bd.eget.for_id=7;
  bd.cand.enc.due=(uint32_t)ms_now()+1000u;CHECK(eget_answer(55,UB_STORE_V_CURRENT,body,sizeof body)&&!bd.cand.enc_have&&!bd.cand.enc_value);   /* in time: no playback */
  bd.cand.phase=CP_ENC;bd.cand.enc_have=0;bd.cand.enc_value=0;bd.eget.ticket=56;bd.eget.for_id=7;
  bd.cand.enc.due=(uint32_t)ms_now()-1u;CHECK(eget_answer(56,UB_STORE_V_CURRENT,body,sizeof body)&&!bd.cand.enc_have);                      /* late */
  zero(&bd.cand,sizeof bd.cand);bd.eget.ticket=0;
  ub_test_ctl_unlock();}
 stop();
 /* S-M4: the encoding memory's slots: a choice waiting for engage (or in flight) is never replaced */
 CASE("S-M4 encoding slots");
 start();
 {unsigned char k[32];
  ub_test_ctl_lock();zero(&bd.em,sizeof bd.em);bd.em.stage_slot=-1;
  for(unsigned i=0;i<UB_ENC_QUEUE;i++){memset(k,(int)(i+1),32);em_choice(k,1,0);}
  bd.em.k[0].pend=0;bd.em.stage_ticket=99;bd.em.stage_slot=0;   /* key 1 in flight, the other fifteen waiting */
  memset(k,0x77,32);CHECK(!em_room(k));                        /* a new key: no room (the request answers BUSY) */
  memset(k,3,32);CHECK(em_room(k));                            /* the same key: its own slot */
  bd.em.k[9].pend=0;memset(k,0x77,32);CHECK(em_room(k));em_choice(k,2,0);   /* key 10 staged: its slot reused */
  {int ok=1;for(unsigned i=0;i<UB_ENC_QUEUE;i++){unsigned char w[32];memset(w,i==9?0x77:(int)(i+1),32);ok&=!memcmp(bd.em.k[i].key,w,32);}CHECK(ok);}
  zero(&bd.em,sizeof bd.em);bd.em.stage_slot=-1;
  ub_test_ctl_unlock();}
 stop();
}
/* ---- INT-M1: E1 between the controller's last life sample and a request (5.4 item 5) ----
 * The window: the test holds the controller (its thread waits at test_ctl_mu between two turns; its last life sample
 * saw the playback ACTIVE), SessionEnd(1) runs on a thread of its own and is held inside stock's SessionEnd (E2,
 * after E1 published ENDING under life_lock; E1's post only marks the controller's eventfd) until the test lets it go:
 * the test waits for E2's entry on a condition, so ENDING is published and stays so whatever the scheduling; requests
 * are then processed on the holder, as the turn's second bus drain would; window_close lets E2 return, then the
 * controller (it looks at the life record only after ub_test_ctl_unlock). */
static pthread_mutex_t e2_mu=PTHREAD_MUTEX_INITIALIZER;static pthread_cond_t e2_cv=PTHREAD_COND_INITIALIZER;static int e2_in,e2_go;
static int e2_held(int notify){
 (void)notify;
 pthread_mutex_lock(&e2_mu);e2_in=1;pthread_cond_broadcast(&e2_cv);while(!e2_go)pthread_cond_wait(&e2_cv,&e2_mu);pthread_mutex_unlock(&e2_mu);
 return 0;
}
static int ending_seen(void){struct ub_life_view v;ub_life_view(&v);return v.state==UB_LIFE_ENDING;}
/* SessionEnd(1) started and held in E2: ENDING published (the caller may hold the controller) */
static void ending_held(void){
 e2_in=e2_go=0;ub_original_session_end=e2_held;end_begin(1);
 pthread_mutex_lock(&e2_mu);while(!e2_in)pthread_cond_wait(&e2_cv,&e2_mu);pthread_mutex_unlock(&e2_mu);
 CHECK(ending_seen());
}
static void window_open(void){ub_test_ctl_lock();ending_held();}
static void window_close(void){
 pthread_mutex_lock(&e2_mu);e2_go=1;pthread_cond_broadcast(&e2_cv);pthread_mutex_unlock(&e2_mu);
 ub_test_ctl_unlock();
}
/* a request on the holder (the controller held by this thread): its epoch the one the menu last saw */
static int held(struct ub_sub_req *r){int rc;r->seq=++seqn;r->epoch=bd.state.epoch;rc=process(r,0);snapshot();st=bd.state;return rc;}
static struct ub_sub_req edit_req(uint32_t op,uint32_t param,int32_t value){
 struct ub_sub_req r;memset(&r,0,sizeof r);r.op=op;r.live.edit=edit_id;r.live.value=value;r.live.param=param;return r;
}
/* an edit's request through the tests' controller (BEGIN names a new edit) */
static int edit_p(uint32_t op,uint32_t param,int32_t value){
 struct ub_sub_req r;int rc;memset(&r,0,sizeof r);r.seq=++seqn;ub_test_ctl_lock();r.epoch=bd.state.epoch;ub_test_ctl_unlock();r.op=op;
 r.live.edit=op==UB_SUB_EDIT_BEGIN?++edit_ids:edit_id;r.live.value=value;r.live.param=param;
 rc=ub_test_process(&r,&st);
 if(op==UB_SUB_EDIT_BEGIN&&rc==UB_OK)edit_id=r.live.edit;
 return rc;
}
/* a SET_ENCODING answering the running engine's offer now (its session, the file's key fe.key, a new record seq); the
 * caller holds the controller */
static uint32_t enc_seq;
static struct ub_sub_req enc_req_locked(uint32_t enc,uint32_t flags){
 struct ub_sub_req r;memset(&r,0,sizeof r);r.op=UB_SUB_SET_ENCODING;
 snapshot();bd.enc_rec.session=bd.state.text_session;bd.enc_rec.seq=++enc_seq;memcpy(bd.enc_rec.key,fe.key,32);
 r.enc.text_session=bd.enc_rec.session;r.enc.record_seq=bd.enc_rec.seq;r.enc.enc=enc;r.enc.flags=flags;memcpy(r.enc.key,fe.key,32);
 return r;
}
static int sync_staged(int32_t ms){
 int r=0;ef_lock();
 for(unsigned k=0;k<ef->stages&&k<EF_LOG;k++){const struct ub_submem_delta *d=&ef->stage_log[(ef->stages-1-k)%EF_LOG];if((d->set&UB_SUBMEM_SYNC)&&d->sync_ms==ms)r=1;}
 ef_unlock();return r;
}
static unsigned want_enc;
static int enc_staged(void){return ef_count(&ef->enc_stages)>=want_enc;}
static void int_m1(void){
 int rc,rc2,phase,want;int32_t base,d;unsigned c0;uint32_t chosen;
 ub_original_session_end=0;
 /* the sync COMMIT after E1: STALE before any effect; the ending's settle reverts the preview; nothing to engage */
 CASE("INT-M1 E1 before the sync COMMIT");
 start();open_natural("/mnt/usb/sub/a.srt");
 ub_test_ctl_lock();base=sync_now();ub_test_ctl_unlock();
 CHECK(edit_p(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK&&edit_p(UB_SUB_EDIT_PREVIEW,UB_LIVE_SYNC,1500)==UB_OK);
 c0=ef_count(&ef->commits);
 window_open();
 {struct ub_sub_req r=edit_req(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,1500);rc=held(&r);}
 phase=(int)bd.brightness.phase;
 window_close();
 CHECK(rc==UB_SUB_E_PLAYBACK&&phase==UB_SUB_PHASE_PREVIEW&&!strcmp(st.message,"Playback ended"));   /* C.16: the client's end; the settle below reverts */
 CHECK(wait_until(end_returned,UB_LIFE_QUIESCE_WAIT_MS+1000));end_join();
 CHECK(wait_until(edit_ended,3000));   /* the settle ended the preview */
 ub_test_ctl_lock();d=sync_now();ub_test_ctl_unlock();CHECK(d==base);
 CHECK(wait_until(quiet,3000));CHECK(ef_count(&ef->commits)==c0&&!sync_staged(1500));
 stop();
 /* the opposite order: the COMMIT admitted first keeps its two-hop receipt across the ending (5.4 item 5) */
 CASE("INT-M1 the sync COMMIT before E1");
 start();open_natural("/mnt/usb/sub/a.srt");
 CHECK(edit_p(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK&&edit_p(UB_SUB_EDIT_PREVIEW,UB_LIVE_SYNC,1600)==UB_OK);
 ub_test_ctl_lock();
 {struct ub_sub_req r=edit_req(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,1600);rc=held(&r);}
 ending_held();
 window_close();
 CHECK(rc==UB_OK);
 CHECK(wait_until(end_returned,UB_LIFE_QUIESCE_WAIT_MS+1000));end_join();
 CHECK(wait_until(engage_holds_commit,3000));CHECK(!edit_ended());
 ef_settle(UB_STORE_SAVED,UB_STORE_W_NONE,5);CHECK(wait_until(edit_ended,3000));CHECK(saved_is(UB_SYNC_SAVE_SAVED,UB_STORE_W_NONE,5,1600));
 stop();
 /* GREEN's COMMIT after E1: its admission point (brightness_available, with ctl_live) refuses it; no GREEN to engage */
 CASE("INT-M1 E1 before GREEN's COMMIT");
 start();open_natural("/mnt/usb/sub/a.srt");
 CHECK(edit_p(UB_SUB_EDIT_BEGIN,UB_LIVE_BRIGHTNESS,0)==UB_OK&&edit_p(UB_SUB_EDIT_PREVIEW,UB_LIVE_BRIGHTNESS,40)==UB_OK);
 c0=ef_count(&ef->greens);
 window_open();
 {struct ub_sub_req r=edit_req(UB_SUB_EDIT_COMMIT,UB_LIVE_BRIGHTNESS,40);rc=held(&r);}
 want=bd.green.want;phase=(int)bd.brightness.phase;
 window_close();
 CHECK(rc==UB_SUB_E_PLAYBACK&&!want&&phase==UB_SUB_PHASE_PREVIEW);   /* C.16: !ctl_live() first; the settle below reverts */
 CHECK(wait_until(end_returned,UB_LIFE_QUIESCE_WAIT_MS+1000));end_join();
 CHECK(wait_until(edit_ended,3000)&&ef_count(&ef->greens)==c0);
 stop();
 /* SET_ENCODING after E1: STALE before any effect (nothing read again, no fact); the same request before it: applied */
 CASE("INT-M1 E1 before SET_ENCODING");
 start();open_natural("/mnt/usb/sub/a.srt");
 want_enc=ef_count(&ef->enc_stages)+1u;
 ub_test_ctl_lock();
 {struct ub_sub_req r=enc_req_locked(0,UB_ENC_SET_ASKED);rc=held(&r);}   /* the positive control: live, "Not now" */
 ub_test_ctl_unlock();
 CHECK(rc==UB_OK);CHECK(wait_until(enc_staged,3000));
 c0=ef_count(&ef->enc_stages);fe.enc_chosen=0;
 window_open();
 {struct ub_sub_req r=enc_req_locked(UB_ST_ENC_CP1250,0);rc=held(&r);}
 {struct ub_sub_req r=enc_req_locked(0,UB_ENC_SET_ASKED);rc2=held(&r);}
 chosen=fe.enc_chosen;
 window_close();
 CHECK(rc==UB_STALE&&rc2==UB_STALE&&!chosen&&!strcmp(st.message,"Playback ended"));
 CHECK(wait_until(end_returned,UB_LIFE_QUIESCE_WAIT_MS+1000));end_join();
 CHECK(ef_count(&ef->enc_stages)==c0);
 stop();
 ub_original_session_end=0;
}
int main(void){
 picker_world();
 char dir[]="/tmp/ub820-commit-XXXXXX";
 CHECK(mkdtemp(dir)!=0);
 snprintf(play_path,sizeof play_path,"%s/play",dir);snprintf(lock_path,sizeof lock_path,"%s/lock",dir);
 bus_test_setup();
 r5a();r5b();r5c();h1_no_disc();e1();g6();t_cases();sol_fixes();int_m1();
 CASE("X2");CHECK(!bus_defects);
 unlink(play_path);unlink(lock_path);rmdir(dir);
 return bus_test_end("controller_commit_test","R5 (merged stages, one in flight, the sync COMMIT in two hops: SAVED, APPLIED_ONLY, NOT_SAVED, "
                     "REFUSED, P3's 25 s UNKNOWN, a save while one is open staged, SUPERSEDED; LOST: the facts again), H1 without a disc, "
                     "E1 (the stored encoding to TEXT's start, NOT_CURRENT used, none Auto), CP_ENC G1-G6, T1-T4 (the ending waits for engage's "
                     "admission once, in C2 or E3; an open COMMIT does not hold it; BUSY and engage down: the budget, the fact kept and "
                     "delivered later; SessionEnd(1) keeps the COMMIT's receipt; refused at once), the fixes S-B1, S-B3b, S-B3c, S-M2a, S-M2b, S-M3, "
                     "S-M4, INT-M1 (nothing admitted for a playback after its E1; a COMMIT admitted before it keeps its receipt)");
}
