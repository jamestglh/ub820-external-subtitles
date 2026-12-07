/* The controller's admission (commit A), with Helper, host only: every request of bdplay.sock
 * through its one rule (ctl_rule_for, ctl_admit), through the real process() with the test engine in TEXT's place.
 * E1 between the controller's last life sample and a request is placed white-box and at once: the life record is
 * marked ENDING exactly as ub_hook_session_end's E1 does (state, ended_gen, the published words, under life_lock) while
 * the controller takes no pass, so its epoch still matches; no thread, no time bound. Cases:
 *   admit_table   every op of sv_ops has exactly one rule
 *   admit_window  every playback-scoped op after E1: its row's ended answer and no effect (the engine, D, the level,
 *                 play_dat b5, the intent, the candidate, the edit, the line, the encoding, the facts); the same request
 *                 while live is admitted (EDIT_CANCEL, a revert, is admitted in both)
 *   admit_order   the refusal order: L15 (a newer Open OPENING, not adopted) BUSY; another playback's epoch after E1
 *                 PLAYBACK "Playback changed"; after E1 a lagging sync COMMIT, GREEN's COMMIT with no engage and
 *                 SET_ENCODING with a full table answer the ended code, live they answer LAG, IO_ERROR, BUSY; a
 *                 malformed edit BAD_PATH
 *   admit_pure    an admission that answers GO read the life record exactly once (pre and post read none)
 *   admit_clock   the admission's clock fails: an untimed op is admitted, a timed one is BUSY with no effect; a record whose
 *                 clock fails later is late (P3 ends the sync COMMIT UNKNOWN)
 * Commit B (scopes, checked effect functions), on the manual deadline clock (ub_test_ctl_clock; the lifecycle's own for
 * the natural Open):
 *   due_boundary  per waiting record (SELECT, its RESTORE, A1, CP_ENC, LINE, ENC, the sync COMMIT's and GREEN's results):
 *                 read at due - 1 applied, at the due not; the due reached during the engine's snapshot; a LINE answer
 *                 after E1 (G1b); a due across the 32-bit wrap
 *   failure_paths a probe refusal and an engine failure at the due: TIMEOUT; after E1: K5's ABORTED, never REFUSED; the
 *                 return's probe past its own due is never posted
 *   sleep_no_spin the loop sleeps at most until a waiting record's due, never on an open engage ticket after P3; GREEN
 *                 and SET_ENCODING admitted before the first listing settle on their due turn (G10)
 *   first_submission_due  a sync COMMIT or GREEN not submitted by its due is never submitted (the sync value staged for
 *                 its disc, P3 UNKNOWN); engage's in-time result after E1 is kept (SAVED)
 *   natural_scopes the natural Open: its job's scope until ub_life_decide_open (the hint wait its child, the disc bound
 *                 at the decision), abandoned in CP_HINT, PROBING, CP_ENC: dropped that turn; C3's fallback checked on the
 *                 job; the candidate's own claim + 10 s after the decision; a claim across the 32-bit wrap
 *   fact_disc     facts at acceptance, into the record of their scope's disc only (prev after another disc; two discs
 *                 old dropped; no disc: the folder only); ON/OFF's fact only after its b5 write, SELECT's whatever b5 */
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

int UFS_OpenDir(const char *p,uint32_t *h){(void)p;(void)h;return -1;}
int UFS_ReadDir(uint32_t h,void *rec,void **res){(void)h;(void)rec;*res=0;return 0;}
int UFS_CloseDir(uint32_t h){(void)h;return 0;}

static uint32_t clock_v=1027;static unsigned char loaded_v;
static unsigned cases;
/* the controller's deadline clock, manual (ub_test_ctl_clock): it moves only when a case moves it; mclock_bad: its read
 * fails. The lifecycle's own clock follows it in the natural Open's cases (ub_life_test_clock). */
static uint64_t mclock;static int mclock_bad;
static int mclock_fail_next;   /* the next n reads fail (one read in a sequence of them) */
static int mclock_pass;   /* with mclock_fail_next: this many reads pass first */
static int mclock_read(uint64_t *ms){
 if(mclock_bad)return -1;
 if(mclock_fail_next>0){if(mclock_pass>0)mclock_pass--;else{mclock_fail_next--;return -1;}}
 *ms=mclock;return 0;
}
static uint32_t mclock_life(void){return (uint32_t)mclock;}
static void clock_to(uint32_t t){mclock+=(uint32_t)(t-(uint32_t)mclock);}   /* forward to t (its low 32 bits) */
static void playdat_reset(void){
 unsigned char rec[8]={(unsigned char)-8,0,0,0,0,1,0,0};int fd=open(play_path,O_WRONLY|O_CREAT|O_TRUNC,0600);
 assert(fd>=0&&write(fd,rec,8)==8);close(fd);
}
static int playdat_b5(void){unsigned char rec[8];int fd=open(play_path,O_RDONLY);assert(fd>=0&&read(fd,rec,8)==8);close(fd);return rec[5];}
/* a playback with the test engine running sub.srt, a disc memory, an engage that admits the facts */
static void setup(void){
 struct ub_api a;memset(&a,0,sizeof a);a.clock=&clock_v;a.loaded=&loaded_v;
 ub_test_bind(&a);ub_test_reset();fe_use();loaded_v=0;
 mclock=0;(void)ub_payload_now_ms(&mclock);mclock_bad=0;ub_test_ctl_clock=mclock_read;   /* frozen from here */
 ub_test_prod(1);hint_fixture(UB_HINT_D_MEMORY,0,0,0);
 playdat_reset();
 ub_test_ctl_lock();bd.brightness.seed_ok=1;ub_test_ctl_unlock();
 assert(!ub_hook_open("/mnt/usb/sub/sub.srt"));ub_test_tick();assert(fe.want);
 assert(!ub_hook_set_display(0));ub_test_tick();
 ub_test_adm_clock_fail=0;
}
/* E1 as ub_hook_session_end makes it (lifecycle.c: ENDING, ended_gen, the published words, under life_lock), the
 * controller taking no pass; and its undoing (test only: the same playback live again, nothing of it settled) */
static void e1(void){life_lock();life.state=UB_LIFE_ENDING;life.ended_gen=life.gen;life_publish_locked();life_unlock();}
static void e1_undo(void){life_lock();life.state=UB_LIFE_ACTIVE;life_publish_locked();life_unlock();}

static struct ub_sub_state st;static uint32_t seqn=100,edit_id,edit_ids;
static struct ub_sub_req req(uint32_t op){struct ub_sub_req r;memset(&r,0,sizeof r);r.seq=++seqn;r.epoch=bd.state.epoch;r.op=op;r.session=7;return r;}
static int run(struct ub_sub_req *r){return ub_test_process(r,&st);}
static int edit(uint32_t op,uint32_t param,int32_t value){
 struct ub_sub_req r=req(op);int rc;
 r.live.edit=op==UB_SUB_EDIT_BEGIN?++edit_ids:edit_id;r.live.param=param;r.live.value=value;
 rc=run(&r);
 if(op==UB_SUB_EDIT_BEGIN&&rc==UB_OK)edit_id=r.live.edit;
 return rc;
}
static uint32_t enc_seq;
static struct ub_sub_req enc_req(void){
 struct ub_sub_req r=req(UB_SUB_SET_ENCODING);
 ub_test_ctl_lock();snapshot();bd.enc_rec.session=bd.state.text_session;bd.enc_rec.seq=++enc_seq;memcpy(bd.enc_rec.key,fe.key,32);ub_test_ctl_unlock();
 r.enc.text_session=bd.enc_rec.session;r.enc.record_seq=bd.enc_rec.seq;r.enc.enc=UB_ST_ENC_CP1250;memcpy(r.enc.key,fe.key,32);
 return r;
}

/* ---- what an admitted request could change: nothing of it may change after E1 ---- */
struct fp {
 int probes,stops,want,level_calls,enc_calls,cand_phase,bphase,b5;int32_t sync_ms,d;
 unsigned text_level,em_pend;uint32_t line_seq,enc_txn,intent,sm_pend,commit_want,green_want,viewer;
};
static struct fp fp_take(void){
 struct fp f;memset(&f,0,sizeof f);
 ub_test_ctl_lock();
 f.probes=fe.probes;f.stops=fe.stops;f.want=fe.want;f.level_calls=fe.level_calls;f.enc_calls=fe.enc_calls;
 f.cand_phase=bd.cand.phase;f.bphase=(int)bd.brightness.phase;f.sync_ms=fe.sync_ms;f.d=sync_now();f.text_level=bds.text_level;
 for(unsigned i=0;i<UB_ENC_QUEUE;i++)f.em_pend+=bd.em.k[i].pend!=0;
 f.line_seq=bd.line_q.seq;f.enc_txn=bd.enc_q.txn.id;f.intent=atomic_read(&bd.preferred_enabled);
 f.sm_pend=bd.sm.pend;f.commit_want=bd.sm.commit.want;f.green_want=bd.green.want;f.viewer=__atomic_load_n(&ub_test_display_facts,__ATOMIC_RELAXED);
 ub_test_ctl_unlock();
 f.b5=playdat_b5();
 return f;
}
static int fp_same(const struct fp *a,const struct fp *b){return !memcmp(a,b,sizeof *a);}

/* ---- admit_table ---- */
static void admit_table(void){
 for(unsigned i=0;i<sizeof sv_ops/sizeof *sv_ops;i++){
  unsigned n=0;
  for(unsigned j=0;j<sizeof ctl_rules/sizeof *ctl_rules;j++)n+=ctl_rules[j].op==sv_ops[i].op;
  if(n!=1){fprintf(stderr,"op 0x%04x has %u admission rules\n",(unsigned)sv_ops[i].op,n);assert(0);}
 }
 assert(ctl_rule_for(0xfffe)==0);
 /* a row that checks liveness answers an ended code that is a refusal, with its line */
 for(unsigned j=0;j<sizeof ctl_rules/sizeof *ctl_rules;j++)if(ctl_rules[j].needs&ADM_LIVE)assert(ctl_rules[j].ended_rc!=UB_OK&&ctl_rules[j].ended_msg);
 cases++;
}

/* ---- admit_window: one case per playback-scoped row (and per edit parameter) ---- */
static void prep_none(void){}
static void prep_select(void){bd.state.count=1;bd.state.items[0].kind=UB_KIND_FILE;copy(bd.state.items[0].path,"/mnt/usb/sub/b.srt",UB_PATH_BYTES);}
static void prep_sync(void){assert(edit(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK);assert(edit(UB_SUB_EDIT_PREVIEW,UB_LIVE_SYNC,1500)==UB_OK);}
static void prep_green(void){assert(edit(UB_SUB_EDIT_BEGIN,UB_LIVE_BRIGHTNESS,0)==UB_OK);assert(edit(UB_SUB_EDIT_PREVIEW,UB_LIVE_BRIGHTNESS,50)==UB_OK);}
static void prep_line(void){fe.line_ready=1;prep_sync();}
static void prep_enc(void){memset(fe.key,0x11,32);}
struct wcase { const char *name;uint32_t op,param;int32_t value;void (*prep)(void);int ended; };
static const struct wcase window[]={
 {"SELECT",UB_SUB_SELECT,0,0,prep_select,UB_NO_ENGINE},
 {"RELOAD",UB_SUB_RELOAD,0,0,prep_none,UB_NO_ENGINE},
 {"ON",UB_SUB_ON,0,0,prep_none,UB_NO_ENGINE},
 {"OFF",UB_SUB_OFF,0,0,prep_none,UB_NO_ENGINE},
 {"SET_TEXT_LEVEL",UB_SUB_SET_TEXT_LEVEL,0,100,prep_none,UB_NO_ENGINE},
 {"BEGIN sync",UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0,prep_none,UB_NO_ENGINE},
 {"BEGIN GREEN",UB_SUB_EDIT_BEGIN,UB_LIVE_BRIGHTNESS,0,prep_none,UB_NO_ENGINE},
 {"PREVIEW sync",UB_SUB_EDIT_PREVIEW,UB_LIVE_SYNC,2000,prep_sync,UB_SUB_E_PLAYBACK},
 {"PREVIEW GREEN",UB_SUB_EDIT_PREVIEW,UB_LIVE_BRIGHTNESS,60,prep_green,UB_SUB_E_PLAYBACK},
 {"LINE",UB_SUB_EDIT_LINE,UB_LIVE_SYNC,1,prep_line,UB_SUB_E_PLAYBACK},
 {"COMMIT sync",UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,1500,prep_sync,UB_SUB_E_PLAYBACK},
 {"COMMIT GREEN",UB_SUB_EDIT_COMMIT,UB_LIVE_BRIGHTNESS,50,prep_green,UB_SUB_E_PLAYBACK},
 {"SET_ENCODING",UB_SUB_SET_ENCODING,0,0,prep_enc,UB_STALE},
};
static int window_req(const struct wcase *c){
 struct ub_sub_req r;
 if(c->op==UB_SUB_SET_ENCODING)r=enc_req();
 else if(c->op>=UB_SUB_EDIT_BEGIN&&c->op<=UB_SUB_EDIT_COMMIT)return edit(c->op,c->param,c->value);
 else{r=req(c->op);if(c->op==UB_SUB_SELECT)copy(r.path,"/mnt/usb/sub/b.srt",sizeof r.path);if(c->op==UB_SUB_SET_TEXT_LEVEL)r.text_level.value=(uint32_t)c->value;}
 return run(&r);
}
static void admit_window(void){
 for(unsigned i=0;i<sizeof window/sizeof *window;i++){
  const struct wcase *c=&window[i];struct fp a,b;int rc,ok;
  setup();c->prep();
  a=fp_take();e1();rc=window_req(c);b=fp_take();e1_undo();
  if(rc!=c->ended||!fp_same(&a,&b)){fprintf(stderr,"admit_window %s after E1: rc %d (want %d), effects %s\n",c->name,rc,c->ended,fp_same(&a,&b)?"none":"CHANGED");assert(0);}
  ok=window_req(c);   /* live: admitted */
  if(ok!=UB_OK){fprintf(stderr,"admit_window %s live: rc %d\n",c->name,ok);assert(0);}
  assert(ub_test_adm_life_reads==1);   /* admit_pure: one life view, pre and post read none */
  cases++;
 }
 /* EDIT_CANCEL is a revert: admitted after E1 too (the settle would revert it anyway) */
 setup();prep_sync();
 e1();assert(edit(UB_SUB_EDIT_CANCEL,UB_LIVE_SYNC,0)==UB_OK&&sync_now()==0);e1_undo();cases++;
}

/* ---- admit_order ---- */
static void admit_order(void){
 struct ub_sub_req r;
 /* L15: a newer Open OPENING that the controller has not adopted, the request naming the playback it serves: BUSY,
  * as before (a liveness-first gate would answer a final NO_ENGINE) */
 setup();prep_select();
 life_lock();life.gen++;life.state=UB_LIFE_OPENING;life_publish_locked();life_unlock();
 r=req(UB_SUB_SELECT);copy(r.path,"/mnt/usb/sub/b.srt",sizeof r.path);assert(run(&r)==UB_BUSY);
 life_lock();life.gen--;life.state=UB_LIFE_ACTIVE;life_publish_locked();life_unlock();cases++;
 /* another playback's epoch after E1: "not yours" first */
 setup();prep_select();e1();
 r=req(UB_SUB_SELECT);r.epoch=bd.state.epoch-1;copy(r.path,"/mnt/usb/sub/b.srt",sizeof r.path);
 assert(run(&r)==UB_SUB_E_PLAYBACK&&!strcmp(st.message,"Playback changed; refresh the menu"));e1_undo();cases++;
 /* a lagging sync COMMIT: PLAYBACK after E1, LAG while live */
 setup();prep_sync();
 e1();assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,1000)==UB_SUB_E_PLAYBACK);e1_undo();
 assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,1000)==UB_SUB_E_LAG);cases++;
 /* GREEN's COMMIT with no engage: PLAYBACK after E1, IO_ERROR while live */
 setup();prep_green();ub_test_prod(0);
 e1();assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_BRIGHTNESS,50)==UB_SUB_E_PLAYBACK);e1_undo();
 assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_BRIGHTNESS,50)==UB_IO_ERROR);cases++;
 /* SET_ENCODING with every encoding slot waiting for engage: STALE "Playback ended" after E1, BUSY while live */
 setup();prep_enc();
 ub_test_ctl_lock();for(unsigned i=0;i<UB_ENC_QUEUE;i++){memset(bd.em.k[i].key,(int)(0x40+i),32);bd.em.k[i].used=i+1;bd.em.k[i].pend=1;}ub_test_ctl_unlock();
 e1();r=enc_req();assert(run(&r)==UB_STALE&&!strcmp(st.message,"Playback ended"));e1_undo();
 r=enc_req();assert(run(&r)==UB_BUSY);cases++;
 /* a malformed edit request: BAD_PATH before anything else */
 setup();e1();assert(edit(UB_SUB_EDIT_BEGIN,9,0)==UB_BAD_PATH);e1_undo();cases++;
}

/* ---- admit_clock ---- */
static void admit_clock(void){
 struct ub_sub_req r;struct fp a,b;
 setup();prep_line();
 ub_test_adm_clock_fail=1;
 /* untimed: admitted */
 r=req(UB_SUB_ON);assert(run(&r)==UB_OK);
 r=req(UB_SUB_OFF);assert(run(&r)==UB_OK);
 /* timed: BUSY, nothing done */
 a=fp_take();
 assert(edit(UB_SUB_EDIT_LINE,UB_LIVE_SYNC,1)==UB_BUSY);
 assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,1500)==UB_BUSY);
 r=req(UB_SUB_RELOAD);assert(run(&r)==UB_BUSY);
 b=fp_take();assert(fp_same(&a,&b));
 assert(edit(UB_SUB_EDIT_CANCEL,UB_LIVE_SYNC,0)==UB_OK);   /* a revert: untimed */
 assert(edit(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK);
 ub_test_adm_clock_fail=0;
 cases++;
 /* a record whose clock fails after its admission is late (fail closed): P3 still ends the sync COMMIT, UNKNOWN */
 {uint32_t cid;
  setup();prep_sync();assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,1500)==UB_OK);ub_test_flush();cid=bd.commit_txn.id;
  mclock_bad=1;ub_test_tick();mclock_bad=0;
  {uint32_t o=0;int32_t det=0;for(unsigned i=0;i<UB_SUB_RECEIPTS;i++)if(bd.state.receipts[i].id==cid&&bd.state.receipts[i].outcome){o=bd.state.receipts[i].outcome;det=bd.state.receipts[i].detail;}
   assert(o==UB_BUS_O_APPLIED&&det==(int32_t)UB_SYNC_SAVE_UNKNOWN);}
  cases++;}
}

/* ==== commit B: scopes, checked effect functions, facts by disc, the loop's dues ==== */
static const char discA[]="0123456789abcdef0123456789abcdef",discB[]="fedcba9876543210fedcba9876543210",discC[]="00000000111111112222222233333333";
/* the last receipt of request id (the diagnostic ring): 1 when there is one */
static int rcpt(uint32_t id,uint32_t *outcome,int32_t *detail,int32_t *value){
 int got=0;
 for(unsigned k=0;k<UB_SUB_RECEIPTS;k++){
  const struct ub_sub_receipt *x=&bd.state.receipts[(bd.state.receipt_next+k)&(UB_SUB_RECEIPTS-1u)];
  if(x->id==id&&x->outcome){got=1;if(outcome)*outcome=x->outcome;if(detail)*detail=x->detail;if(value)*value=x->value;}
 }
 return got;
}
static uint32_t sel(const char *path){struct ub_sub_req r=req(UB_SUB_SELECT);copy(r.path,path,sizeof r.path);assert(run(&r)==UB_OK);return r.seq;}
static void prep_two(void){prep_select();bd.state.count=2;bd.state.items[1].kind=UB_KIND_FILE;copy(bd.state.items[1].path,"/mnt/usb/sub/c.srt",UB_PATH_BYTES);}
static void io_drain(void){int w;while(ub_io_step(&w)){}}   /* the io thread's posted work, now (IO_STEPPED) */
static uint32_t snap_to;static void snap_late(void){clock_to(snap_to);}
static int prod_sent(uint16_t op,uint32_t bit,int32_t ms){   /* a send since prod_mark: op, and for SUBMEM a delta with bit (and D ms) */
 for(unsigned k=prod_seen;k<test_prod.n;k++){
  unsigned i=k%UB_TEST_PROD_LOG;struct ub_submem_delta d;
  if(test_prod.m[i].op!=op)continue;
  if(op==UB_STYLE_GREEN_COMMIT)return 1;
  if(!ub_submem_delta_get(test_prod.m[i].b+UB_STORE_COMMIT_HDR,(uint16_t)(test_prod.m[i].len-UB_STORE_COMMIT_HDR),&d)&&(d.set&bit)&&(!(bit&UB_SUBMEM_SYNC)||d.sync_ms==ms))return 1;
 }
 return 0;
}
static uint32_t prod_ticket(uint16_t op){uint32_t t=0;for(unsigned k=prod_seen;k<test_prod.n;k++)if(test_prod.m[k%UB_TEST_PROD_LOG].op==op)t=test_prod.m[k%UB_TEST_PROD_LOG].ticket;return t;}

/* ---- due_boundary: per waiting record, its result read at due - 1 is applied, at its due it is not ---- */
static void due_boundary(void){
 uint32_t id,id2,o,due;int32_t det,val;
 /* the candidate (SELECT): READY at due - 1 committed (APPLIED); at its due T1: the return to the previous file (TIMEOUT),
  * its due + UB_RESTORE_EXTRA_MS once */
 for(int late=0;late<2;late++){
  setup();prep_select();fe.ready_at_start=0;
  id=sel("/mnt/usb/sub/b.srt");ub_test_tick();assert(bd.cand.phase==CP_LOADING);due=bd.cand.scope.due;
  clock_to(due-1u+(uint32_t)late);fe.ready=1;ub_test_tick();
  if(!late)assert(rcpt(id,&o,0,0)&&o==UB_BUS_O_APPLIED&&!bd.cand.phase&&bd.cur_committed);
  else assert(!rcpt(id,0,0,0)&&bd.cand.origin==CAND_RESTORE&&bd.cand.why==UB_SUBTITLE_WHY_TIMEOUT&&bd.cand.scope.due==due+UB_RESTORE_EXTRA_MS);
  cases++;
 }
 /* the return (RESTORE) on its own due: READY at that due - 1 committed (REFUSED, the previous file back); at it C4
  * (REFUSED, nothing back) */
 for(int late=0;late<2;late++){
  setup();prep_select();fe.ready_at_start=0;
  id=sel("/mnt/usb/sub/b.srt");ub_test_tick();due=bd.cand.scope.due;
  clock_to(due);fe.ready=1;ub_test_tick();ub_test_tick();   /* T1, then the previous file read again */
  assert(bd.cand.phase==CP_LOADING&&bd.cand.origin==CAND_RESTORE);
  clock_to(due+UB_RESTORE_EXTRA_MS-1u+(uint32_t)late);fe.ready=1;ub_test_tick();
  assert(rcpt(id,&o,&det,&val)&&o==UB_BUS_O_REFUSED&&det==(int32_t)UB_SUBTITLE_WHY_TIMEOUT&&val==(late?0:1));cases++;
 }
 /* G8: the clock reaches the due while the engine's snapshot is taken (under the engine's lock): the outcome read in
  * that snapshot is late, not committed */
 setup();prep_select();fe.ready_at_start=0;
 id=sel("/mnt/usb/sub/b.srt");ub_test_tick();due=bd.cand.scope.due;
 clock_to(due-1u);fe.ready=1;snap_to=due;fe.on_now=snap_late;ub_test_tick();
 assert(!fe.on_now&&!rcpt(id,0,0,0)&&bd.cand.origin==CAND_RESTORE&&bd.cand.why==UB_SUBTITLE_WHY_TIMEOUT);cases++;
 /* A1: a newer SELECT commits the older candidate already read only live and in time (its own scope), else A2 */
 for(int late=0;late<2;late++){
  setup();prep_two();fe.ready_at_start=0;
  id=sel("/mnt/usb/sub/b.srt");ub_test_tick();due=bd.cand.scope.due;
  fe.ready=1;clock_to(due-1u+(uint32_t)late);
  id2=sel("/mnt/usb/sub/c.srt");
  assert(rcpt(id,&o,0,0)&&o==(late?UB_BUS_O_PREEMPTED:UB_BUS_O_APPLIED)&&bd.cand.txn.id==id2);cases++;
 }
 /* CP_ENC, the candidate's child: the stored value read at the lookup's due - 1 is used, at its due Auto (the parent's
  * fallback); the record set as cand_enc_begin and eget_send leave it (one lookup out) */
 for(int late=0;late<2;late++){
  uint8_t body[UB_STORE_ANSWER_HDR+4];struct ub_store_answer_hdr a;int starts;
  memset(&a,0,sizeof a);a.value_len=UB_ENC_GET_VALUE_BYTES;ub_store_answer_hdr_put(body,&a);ub_bus_put32(body+UB_STORE_ANSWER_HDR,7);
  setup();prep_select();memset(fe.key,0x22,32);
  (void)sel("/mnt/usb/sub/b.srt");starts=fe.starts;
  ub_test_ctl_lock();
  bd.cand.ticket=0;   /* its probe's result is dropped (another's): this case is the lookup */
  bd.cand.phase=CP_ENC;bd.cand.keyed=1;memcpy(bd.cand.key,fe.key,32);bd.cand.enc_id=7;bd.cand.enc_asked=1;bd.eget.ticket=55;bd.eget.for_id=7;
  ctl_child(&bd.cand.scope,UB_ENC_LOOKUP_MS,&bd.cand.enc);assert(bd.cand.enc.due==(uint32_t)mclock+UB_ENC_LOOKUP_MS);
  clock_to(bd.cand.enc.due-1u+(uint32_t)late);
  assert(eget_answer(55,UB_STORE_V_CURRENT,body,sizeof body));
  ub_test_ctl_unlock();
  assert(fe.starts==starts+1&&fe.start_have==!late&&fe.start_enc==(late?0u:7u));cases++;
 }
 /* the line question: an answer read at due - 1 becomes D (APPLIED), at its due STALE "No line found", D unchanged */
 for(int late=0;late<2;late++){
  uint32_t lid;
  setup();prep_line();assert(edit(UB_SUB_EDIT_LINE,UB_LIVE_SYNC,1)==UB_OK);
  ub_test_ctl_lock();due=bd.line_q.scope.due;lid=bd.line_q.txn.id;
  memset(&fe.line_ans,0,sizeof fe.line_ans);fe.line_ans.ok=1;fe.line_ans.d_ms=2500;fe.line_ans.session=fe.session;fe.line_ans.sync_gen=fe.sync_gen;fe.line_answer_ready=1;
  ub_test_ctl_unlock();
  clock_to(due-1u+(uint32_t)late);ub_test_tick();
  assert(rcpt(lid,&o,0,0)&&o==(late?UB_BUS_O_STALE:UB_BUS_O_APPLIED)&&sync_now()==(late?1500:2500));cases++;
 }
 /* G1b: an answer read after E1 (before K5) is not applied; K5 ends the question ABORTED */
 {uint32_t lid;
  setup();prep_line();assert(edit(UB_SUB_EDIT_LINE,UB_LIVE_SYNC,1)==UB_OK);
  ub_test_ctl_lock();lid=bd.line_q.txn.id;
  memset(&fe.line_ans,0,sizeof fe.line_ans);fe.line_ans.ok=1;fe.line_ans.d_ms=2500;fe.line_ans.session=fe.session;fe.line_ans.sync_gen=fe.sync_gen;fe.line_answer_ready=1;
  e1();sync_line_poll();assert(sync_now()==1500&&bd.line_q.seq&&!rcpt(lid,0,0,0));
  ub_test_ctl_unlock();
  ub_test_tick();assert(rcpt(lid,&o,0,0)&&o==UB_BUS_O_ABORTED&&sync_now()==0);cases++;}   /* K5: the preview reverted to BEGIN's D, never the answer's */
 /* the encoding choice (the controller's cancellation bound): pending at due - 1, cancelled at its due (STALE) */
 for(int late=0;late<2;late++){
  struct ub_sub_req r;uint32_t eid;
  setup();prep_enc();r=enc_req();assert(run(&r)==UB_OK);
  ub_test_ctl_lock();due=bd.enc_q.scope.due;eid=bd.enc_q.txn.id;ub_test_ctl_unlock();
  clock_to(due-1u+(uint32_t)late);ub_test_tick();
  assert(late?rcpt(eid,&o,0,0)&&o==UB_BUS_O_STALE&&fe.enc_cancelled:!rcpt(eid,0,0,0)&&!fe.enc_cancelled);cases++;
 }
 /* a sync COMMIT's result from engage read at due - 1: SAVED; at its due not adopted, P3: UNKNOWN */
 for(int late=0;late<2;late++){
  uint32_t cid,t;
  setup();prep_sync();prod_mark();assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,1500)==UB_OK);ub_test_flush();
  t=prod_ticket(UB_STORE_OP_COMMIT_SUBMEM);assert(t);
  ub_test_ctl_lock();due=bd.sm.commit.scope.due;cid=bd.commit_txn.id;ub_test_ctl_unlock();
  clock_to(due-1u+(uint32_t)late);prod_commit_receipt(t,UB_STORE_SAVED,0,9);ub_test_tick();
  assert(rcpt(cid,&o,&det,0)&&o==UB_BUS_O_APPLIED&&det==(int32_t)(late?UB_SYNC_SAVE_UNKNOWN:UB_SYNC_SAVE_SAVED));cases++;
 }
 /* GREEN's result read at due - 1: SAVED; at its due not adopted: UNKNOWN */
 for(int late=0;late<2;late++){
  uint32_t gid,t;
  setup();prep_green();prod_mark();assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_BRIGHTNESS,50)==UB_OK);ub_test_flush();
  t=prod_ticket(UB_STYLE_GREEN_COMMIT);assert(t);
  ub_test_ctl_lock();due=bd.green.scope.due;gid=bd.commit_txn.id;ub_test_ctl_unlock();
  clock_to(due-1u+(uint32_t)late);ub_test_prod_answer(t,UB_BUS_M_TERMINAL,UB_BUS_O_APPLIED,UB_STORE_SAVED,0,0,0,0);
  ub_test_ctl_lock();brightness_tick();ub_test_ctl_unlock();
  assert(rcpt(gid,&o,&det,0)&&o==UB_BUS_O_APPLIED&&det==(late?UB_SUB_BRIGHT_UNKNOWN:UB_SUB_BRIGHT_SAVED));cases++;
 }
 /* u32 wrap: a SELECT admitted 2 s before the low 32 bits wrap, READY 5 s later (after the wrap, before its due) */
 setup();prep_select();fe.ready_at_start=0;mclock=(((mclock>>32)+1u)<<32)-2000u;
 id=sel("/mnt/usb/sub/b.srt");ub_test_tick();assert(bd.cand.phase==CP_LOADING);
 clock_to((uint32_t)mclock+5000u);fe.ready=1;ub_test_tick();
 assert(rcpt(id,&o,0,0)&&o==UB_BUS_O_APPLIED);cases++;
}

/* ---- failure_paths: a failure is a result too (G11): at its due TIMEOUT, after E1 K5's ABORTED, never REFUSED ---- */
static void failure_paths(void){
 uint32_t id,o,due;int32_t det,val;int probes;
 /* a probe refusal read in time: its own reason (C1: the committed file plays on); at its due: TIMEOUT */
 for(int late=0;late<2;late++){
  setup();prep_select();fe.refuse="b.srt";ub_test_io_mode(IO_STEPPED);   /* the probe held on the io thread */
  id=sel("/mnt/usb/sub/b.srt");due=bd.cand.scope.due;clock_to(due-1u+(uint32_t)late);io_drain();ub_test_tick();ub_test_io_mode(IO_AUTO);
  assert(rcpt(id,&o,&det,0)&&o==UB_BUS_O_REFUSED&&det==(int32_t)(late?UB_SUBTITLE_WHY_TIMEOUT:UB_SUBTITLE_WHY_UNREADABLE));cases++;
 }
 /* ... read after E1 (before K5): nothing; K5 settles the request ABORTED */
 setup();prep_select();fe.refuse="b.srt";ub_test_io_mode(IO_STEPPED);id=sel("/mnt/usb/sub/b.srt");
 ub_test_ctl_lock();io_drain();ub_test_io_mode(IO_AUTO);e1();probe_results();assert(!rcpt(id,0,0,0));ub_test_ctl_unlock();
 ub_test_tick();assert(rcpt(id,&o,0,0)&&o==UB_BUS_O_ABORTED);cases++;
 /* the engine's failure (n.failed) read in time: its reason (C2, the previous file back); at its due: TIMEOUT */
 for(int late=0;late<2;late++){
  setup();prep_select();fe.ready_at_start=0;id=sel("/mnt/usb/sub/b.srt");ub_test_tick();due=bd.cand.scope.due;
  fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;clock_to(due-1u+(uint32_t)late);ub_test_tick();
  assert(bd.cand.origin==CAND_RESTORE&&bd.cand.why==(late?UB_SUBTITLE_WHY_TIMEOUT:UB_SUBTITLE_WHY_NOT_SUBTITLES));cases++;
 }
 /* ... read after E1: nothing; K5's ABORTED */
 setup();prep_select();fe.ready_at_start=0;id=sel("/mnt/usb/sub/b.srt");ub_test_tick();
 fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;
 ub_test_ctl_lock();e1();cand_tick();assert(bd.cand.phase==CP_LOADING&&bd.cand.origin==CAND_USER&&!rcpt(id,0,0,0));ub_test_ctl_unlock();
 ub_test_tick();assert(rcpt(id,&o,0,0)&&o==UB_BUS_O_ABORTED);cases++;
 /* the return's probe on its own scope (+ UB_RESTORE_EXTRA_MS): T1 at the due posts it; T1 only at that later due posts
  * none (C4: REFUSED, TIMEOUT, nothing back) */
 for(int late=0;late<2;late++){
  setup();prep_select();fe.ready_at_start=0;id=sel("/mnt/usb/sub/b.srt");ub_test_tick();due=bd.cand.scope.due;probes=fe.probes;
  clock_to(due+(late?UB_RESTORE_EXTRA_MS:0u));ub_test_tick();
  if(late)assert(rcpt(id,&o,&det,&val)&&o==UB_BUS_O_REFUSED&&det==(int32_t)UB_SUBTITLE_WHY_TIMEOUT&&val==0&&fe.probes==probes&&!bd.cand.phase);
  else assert(!rcpt(id,0,0,0)&&bd.cand.origin==CAND_RESTORE&&fe.probes==probes+1);
  cases++;
 }
}

/* ---- sleep_no_spin (A7): the loop sleeps on the dues of waiting records only, by phase, never by ticket ---- */
static int slept=-1;static void on_timeout(int t){slept=t;}
static int sleep_once(int caller){uint32_t seen;ub_test_ctl_lock();seen=ub_precision_wake_generation(&bds.wake);slept=-1;ctl_sleep(&seen,caller);ub_test_ctl_unlock();return slept;}
static void sleep_no_spin(void){
 uint32_t due,eid,gid,o;int32_t det;struct ub_sub_req r;
 setup();prep_sync();assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,1500)==UB_OK);ub_test_flush();   /* sent, admitted, its ticket open */
 ub_test_ctl_lock();due=bd.sm.commit.scope.due;ub_test_ctl_unlock();ub_test_ctl_timeout=on_timeout;
 clock_to(due-30u);assert(sleep_once(200)==30);   /* waiting: at most until its due */
 clock_to(due);ub_test_tick();assert(bd.brightness.phase==UB_SUB_PHASE_NONE&&bd.sm.commit.ticket);   /* P3: UNKNOWN; engage holds it */
 assert(sleep_once(40)==40&&sleep_once(40)==40);   /* the open ticket is no due: no spin */
 ub_test_ctl_timeout=0;cases++;
 /* a SET_ENCODING and a GREEN COMMIT admitted before the first listing: settled on their due's turn (G10) */
 setup();ub_test_ctl_lock();bd.first_done=0;bd.hint.held=0;bd.started_ms=0;ub_test_ctl_unlock();
 prep_enc();r=enc_req();assert(run(&r)==UB_OK);
 prep_green();assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_BRIGHTNESS,50)==UB_OK);
 ub_test_ctl_lock();eid=bd.enc_q.txn.id;gid=bd.commit_txn.id;due=bd.green.scope.due;ub_test_ctl_unlock();
 clock_to(due);ub_test_ctl_turn();
 assert(!bd.first_done&&rcpt(eid,&o,0,0)&&o==UB_BUS_O_STALE&&rcpt(gid,&o,&det,0)&&o==UB_BUS_O_APPLIED&&det==UB_SUB_BRIGHT_UNKNOWN);cases++;
}

/* ---- first_submission_due (G7): a save not submitted by its due is never submitted ---- */
static void first_submission_due(void){
 uint32_t due,cid,o,t;int32_t det;
 /* the sync COMMIT behind a stage in flight; the slot opens at due - 1: sent; at its due: its D a stage (LATER) for its
  * disc, P3 UNKNOWN */
 for(int late=0;late<2;late++){
  setup();prep_sync();prod_mark();
  ub_test_ctl_lock();bd.sm.stage_ticket=999;ub_test_ctl_unlock();
  assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,1500)==UB_OK);ub_test_flush();assert(!prod_sent(UB_STORE_OP_COMMIT_SUBMEM,UB_SUBMEM_SYNC,1500));
  ub_test_ctl_lock();due=bd.sm.commit.scope.due;cid=bd.commit_txn.id;bd.sm.stage_ticket=0;ub_test_ctl_unlock();
  clock_to(due-1u+(uint32_t)late);ub_test_flush();ub_test_flush();ub_test_flush();
  assert(prod_sent(UB_STORE_OP_COMMIT_SUBMEM,UB_SUBMEM_SYNC,1500)==!late);
  if(late){
   assert(prod_sent(UB_STORE_OP_STAGE_SUBMEM,UB_SUBMEM_SYNC,1500));
   ub_test_tick();assert(rcpt(cid,&o,&det,0)&&o==UB_BUS_O_APPLIED&&det==(int32_t)UB_SYNC_SAVE_UNKNOWN);
  }
  cases++;
 }
 /* GREEN not sent before its due is dropped (its receipt UNKNOWN at P3) */
 for(int late=0;late<2;late++){
  uint32_t gid;
  setup();prep_green();prod_mark();assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_BRIGHTNESS,50)==UB_OK);
  assert(!prod_sent(UB_STYLE_GREEN_COMMIT,0,0));
  ub_test_ctl_lock();due=bd.green.scope.due;gid=bd.commit_txn.id;ub_test_ctl_unlock();
  clock_to(due-1u+(uint32_t)late);ub_test_flush();
  assert(prod_sent(UB_STYLE_GREEN_COMMIT,0,0)==!late);
  if(late){ub_test_ctl_lock();brightness_tick();ub_test_ctl_unlock();assert(rcpt(gid,&o,&det,0)&&o==UB_BUS_O_APPLIED&&det==UB_SUB_BRIGHT_UNKNOWN);}
  cases++;
 }
 /* engage's authority: a result read in time after E1 is still SAVED (the save is the playback's) */
 setup();prep_sync();prod_mark();assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,1500)==UB_OK);ub_test_flush();
 t=prod_ticket(UB_STORE_OP_COMMIT_SUBMEM);cid=bd.commit_txn.id;assert(t);
 e1();prod_commit_receipt(t,UB_STORE_SAVED,0,9);ub_test_tick();
 assert(bd.gen_done&&rcpt(cid,&o,&det,0)&&o==UB_BUS_O_APPLIED&&det==(int32_t)UB_SYNC_SAVE_SAVED);cases++;
}

/* ---- natural_scopes: the natural Open's job governs until ub_life_decide_open, then its candidate ----
 * The Open is posted as ub_hook_open's O1 posts it (no hook thread waits here) and claimed by the controller's own
 * ctl_life; its hint held (a query in flight) until the case answers it. The lifecycle's clock is the manual one. */
static void nat_setup(void){setup();ub_life_test_clock=mclock_life;}
static uint32_t nat_post(uint32_t wait){
 uint32_t g;unsigned i;const char *path=UB_DEFAULT_SRT;
 life_lock();life.gen++;g=life.gen;life.state=UB_LIFE_OPENING;life.open.gen=g;life.open.phase=UB_OPEN_POSTED;life.open.rc=3;
 life.open.deadline_ms=(uint32_t)mclock+wait;for(i=0;path[i]&&i+1<UB_LIFE_PATH_BYTES;i++)life.open.path[i]=path[i];life.open.path[i]=0;
 life_publish_locked();life_unlock();
 ub_test_ctl_lock();bd.hint.ticket=77;bd.hint.flight_gen=0;ctl_life();ub_test_ctl_unlock();   /* claimed: CP_HINT */
 assert(bd.cand.phase==CP_HINT&&bd.cand.scope.job==g&&!bd.cand.scope.disc[0]);
 return g;
}
/* the hint answered: with a disc memory and a remembered file (autoload), or "no hint" (0) */
static void nat_hint(uint32_t g,const char *autoload){
 ub_test_ctl_lock();
 if(autoload){
  memset(&test_hint,0,sizeof test_hint);test_hint.life_gen=g;test_hint.disc_flags=UB_HINT_D_MEMORY|UB_HINT_D_AUTOLOAD;test_hint.known=UB_HINT_K_DISC;
  memcpy(test_hint.disc_id,discB,33);test_hint.start_on=-1;test_hint.start_position=-8;test_hint.precision_on=1;
  snprintf(test_hint.autoload,sizeof test_hint.autoload,"%s",autoload);test_hint_on=1;
 }else test_hint_on=0;
 bd.hint.ticket=0;hint_send();
 ub_test_ctl_unlock();
}
static void nat_abandon(void){life_lock();life.open.phase=UB_OPEN_ABANDONED;if(life.state==UB_LIFE_OPENING)life.state=UB_LIFE_ACTIVE;life_publish_locked();life_unlock();}
static uint32_t nat_due_v;static void nat_start_late(const char *p){(void)p;clock_to(nat_due_v);}
static void natural_scopes(void){
 uint32_t g;int starts,probes;
 /* the remembered file with the hint's disc: READY learned for that disc (the disc bound at the decision, kept) */
 nat_setup();ub_test_ctl_lock();bd.sm.all.set&=~UB_SUBMEM_SEL;bd.sm.pend&=~UB_SUBMEM_SEL;ub_test_ctl_unlock();
 g=nat_post(3000);nat_hint(g,"/mnt/usb/sub/b.srt");ub_test_tick();
 assert(life.open.phase==UB_OPEN_DECIDED&&!bd.cand.phase&&!bd.cand.scope.job&&!strcmp(bd.cand.scope.disc,discB));
 assert((bd.sm.all.set&UB_SUBMEM_SEL)&&bd.sm.all.kind==UB_SUB_KIND_REMEMBERED&&!strcmp(bd.sm.all.file,"/mnt/usb/sub/b.srt")&&!strcmp(bd.sm.all.disc_id,discB));
 cases++;
 /* the no-hint twin: no disc, so no per-disc fact (a CHOSEN file's folder, LAST_DIR, is learned) */
 nat_setup();
 ub_test_ctl_lock();bd.sm.all.set&=~(UB_SUBMEM_SEL|UB_SUBMEM_LAST_DIR);bd.sm.pend=0;bd.explicit_selection=1;copy(bd.chosen_path,"/mnt/usb/sub/b.srt",sizeof bd.chosen_path);ub_test_ctl_unlock();
 g=nat_post(3000);nat_hint(g,0);ub_test_tick();
 assert(life.open.phase==UB_OPEN_DECIDED&&!bd.cand.scope.disc[0]&&(bd.sm.all.set&UB_SUBMEM_LAST_DIR)&&!strcmp(bd.sm.all.last_dir,"/mnt/usb/sub"));
 assert(!(bd.sm.all.set&UB_SUBMEM_SEL)&&!(bd.sm.prev.d.set&UB_SUBMEM_SEL));cases++;
 /* the hint at its wait's due - 1 is used; at its due the Open is decided without it */
 for(int late=0;late<2;late++){
  nat_setup();g=nat_post(3000);clock_to(bd.cand.hint.due-1u+(uint32_t)late);
  ub_test_io_mode(IO_STEPPED);nat_hint(g,"/mnt/usb/sub/b.srt");ub_test_tick();
  assert(bd.cand.phase==CP_PROBING&&bd.cand.scope.job==g&&!strcmp(bd.cand.path,late?UB_DEFAULT_SRT:"/mnt/usb/sub/b.srt"));
  assert(bd.cand.kind==(late?UB_SUB_KIND_DEFAULT:UB_SUB_KIND_REMEMBERED));
  ub_test_io_mode(IO_AUTO);cases++;
 }
 /* the hook abandons (its deadline: ACTIVE, the same generation) while CP_HINT, PROBING, CP_ENC: dropped that turn,
  * ub_life_decide_open never called, nothing started */
 nat_setup();starts=fe.starts;g=nat_post(3000);nat_abandon();ub_test_tick();
 assert(!bd.cand.phase&&life.open.phase==UB_OPEN_ABANDONED&&fe.starts==starts);cases++;
 nat_setup();starts=fe.starts;g=nat_post(3000);ub_test_io_mode(IO_STEPPED);nat_hint(g,0);ub_test_tick();
 assert(bd.cand.phase==CP_PROBING&&bd.cand.scope.job==g);
 nat_abandon();ub_test_tick();assert(!bd.cand.phase);
 {int w;while(ub_io_step(&w));}ub_test_tick();   /* its probe's result comes later: another's */
 assert(life.open.phase==UB_OPEN_ABANDONED&&fe.starts==starts);ub_test_io_mode(IO_AUTO);cases++;
 nat_setup();starts=fe.starts;g=nat_post(3000);ub_test_io_mode(IO_STEPPED);nat_hint(g,0);ub_test_tick();
 ub_test_ctl_lock();bd.cand.ticket=0;bd.cand.phase=CP_ENC;bd.cand.keyed=1;bd.cand.enc_id=7;bd.cand.enc_asked=1;bd.eget.ticket=55;bd.eget.for_id=7;
 ctl_child(&bd.cand.scope,UB_ENC_LOOKUP_MS,&bd.cand.enc);ub_test_ctl_unlock();
 nat_abandon();ub_test_tick();assert(!bd.cand.phase&&life.open.phase==UB_OPEN_ABANDONED&&fe.starts==starts);
 ub_test_io_mode(IO_AUTO);cases++;
 /* C3 under the job: the remembered file's start fails; the job reaches its due during that start (fe.on_start): no
  * decision (the hook's own end); in time: "no engine" decided with the notice, sub.srt never probed (the owner's rule) */
 for(int late=0;late<2;late++){
  nat_setup();g=nat_post(3000);fe.start_rc=-1;nat_due_v=bd.cand.scope.due;if(late)fe.on_start=nat_start_late;
  nat_hint(g,"/mnt/usb/sub/b.srt");probes=fe.probes;ub_test_tick();
  if(late)assert(fe.probes==probes+1&&!bd.cand.phase&&life.open.phase==UB_OPEN_CLAIMED);
  else assert(fe.probes==probes+1&&!bd.cand.phase&&life.open.phase!=UB_OPEN_CLAIMED&&bd.hint_failed&&
              !strcmp(bd.state.message,UB_REMEMBERED_MISSING));
  fe.on_start=0;cases++;
 }
 /* decided: the candidate's own scope (claim + UB_LOAD_DEADLINE_MS): READY after the hook's deadline is committed */
 nat_setup();fe.ready_at_start=0;g=nat_post(3000);nat_hint(g,0);ub_test_tick();
 assert(bd.cand.phase==CP_LOADING&&!bd.cand.scope.job&&bd.cand.scope.due==bd.cand.claim+UB_LOAD_DEADLINE_MS);
 clock_to(bd.cand.claim+3001u);fe.ready=1;ub_test_tick();assert(!bd.cand.phase&&bd.cur_committed);cases++;
 /* u32 wrap: claimed 500 ms before the low 32 bits wrap, decided 1 s later (after the wrap, before the job's due) */
 nat_setup();mclock=(((mclock>>32)+1u)<<32)-500u;g=nat_post(3000);clock_to((uint32_t)mclock+1000u);nat_hint(g,0);ub_test_tick();
 assert(life.open.phase==UB_OPEN_DECIDED&&life.gen==g);cases++;
}

/* ---- fact_disc: a fact is recorded when accepted, for its scope's disc, into that disc's record only ---- */
static int playlock_fd=-1;
static void playlock(int on){if(on){playlock_fd=open(lock_path,O_RDWR|O_CREAT,0600);assert(playlock_fd>=0&&!flock(playlock_fd,LOCK_EX));}else{close(playlock_fd);playlock_fd=-1;}}
static void fact_disc(void){
 struct ub_sub_req r;struct ctl_scope sc;uint32_t facts;
 /* gen 1 (disc A): a row edit and the viewer's Off accepted by hook_drain; a newer playback's post, taken by a later
  * drain, runs K5 and the adoption inside it (ctl_life); then gen 2's disc B: gen 1's facts are in disc A's record
  * (prev, pending), never B's */
 setup();prod_mark();
 ub_test_ctl_lock();
 assert(!strcmp(bd.sm.all.disc_id,discA));
 {int32_t row[5]={4,0,0,0,2},off[5]={1,0,0,0,0};hook_post(SLOT_ATTR+UB_ATTR_SYNC,UB_POST_ATTR,row);hook_post(SLOT_VIEWER,UB_POST_VIEWER,off);}
 hook_drain();assert(sync_now()==2000&&!display_intent());
 life_lock();life.gen++;life.state=UB_LIFE_ACTIVE;life_publish_locked();life_unlock();
 {int32_t pos[5]={2,0,5,0,0};hook_post(SLOT_ATTR+UB_ATTR_POSITION,UB_POST_ATTR,pos);}
 hook_drain();assert(bd.gen==life.gen&&!bd.gen_done);
 sm_disc(bd.gen,discB);   /* gen 2's decision binds disc B */
 assert(!strcmp(bd.sm.prev.d.disc_id,discA)&&(bd.sm.prev.pend&(UB_SUBMEM_SYNC|UB_SUBMEM_DISPLAY))==(UB_SUBMEM_SYNC|UB_SUBMEM_DISPLAY));
 assert(bd.sm.prev.d.sync_ms==2000&&bd.sm.prev.d.display==0&&!strcmp(bd.sm.all.disc_id,discB)&&!(bd.sm.all.set&(UB_SUBMEM_SYNC|UB_SUBMEM_DISPLAY)));
 /* a fact of disc A's scope accepted now goes to A's record (prev), not the current B's */
 ctl_scope_here(&sc);copy(sc.disc,discA,sizeof sc.disc);bd.sm.prev.pend&=~UB_SUBMEM_DISPLAY;
 fact_display(&sc,1);assert((bd.sm.prev.pend&UB_SUBMEM_DISPLAY)&&bd.sm.prev.d.display==1&&!(bd.sm.all.set&UB_SUBMEM_DISPLAY));
 /* a disc two discs old: dropped (said); a scope without a disc: the folder only (no per-disc fact) */
 copy(sc.disc,discC,sizeof sc.disc);fact_display(&sc,0);assert(bd.sm.prev.d.display==1&&!(bd.sm.all.set&UB_SUBMEM_DISPLAY));
 sc.disc[0]=0;fact_select(&sc,UB_SUB_KIND_CHOSEN,"/mnt/usb/x/y.srt");
 assert(!strcmp(bd.sm.all.last_dir,"/mnt/usb/x")&&(bd.sm.pend&UB_SUBMEM_LAST_DIR)&&!(bd.sm.all.set&UB_SUBMEM_SEL));
 ub_test_ctl_unlock();cases++;
 /* the menu's ON/OFF: a fact only once its play_dat b5 write succeeded (busy: none); SELECT's whatever b5 */
 setup();prep_select();
 ub_test_ctl_lock();bd.sm.pend&=~UB_SUBMEM_DISPLAY;ub_test_ctl_unlock();facts=ub_test_display_facts;
 playlock(1);
 r=req(UB_SUB_OFF);assert(run(&r)==UB_BUSY&&ub_test_display_facts==facts&&!(bd.sm.pend&UB_SUBMEM_DISPLAY));
 (void)sel("/mnt/usb/sub/b.srt");assert(ub_test_display_facts==facts+1&&(bd.sm.all.set&UB_SUBMEM_DISPLAY)&&bd.sm.all.display==1&&!bd.cand.saved_on);
 playlock(0);
 r=req(UB_SUB_OFF);assert(run(&r)==UB_OK&&ub_test_display_facts==facts+2&&bd.sm.all.display==0);cases++;
}

/* ---- F0: the freshness assertion fires on a blocking call or a second life read after a decision; the
 * slow seam runs inside a blocking call ---- */
static int seam_where[8];static unsigned seam_n;
static void seam_count(int w){if(seam_n<8)seam_where[seam_n]=w;seam_n++;}
static void *other_reader(void *a){(void)a;(void)ub_life_current(1);return 0;}
static void fresh_assert(void){
 struct ctl_scope s;unsigned f;
 setup();
 ub_test_ctl_lock();ub_test_fresh_soft=1;f=ub_test_fresh_fails;
 assert(ctl_bind(1000,&s)==CTL_GO);
 assert(ctl_check(&s,CTL_N_LIVE|CTL_N_TIME)==CTL_GO);CTL_FRESH();assert(ub_test_fresh_fails==f);
 assert(ctl_check(&s,CTL_N_LIVE|CTL_N_TIME)==CTL_GO);CTL_SLOW(0);CTL_FRESH();assert(ub_test_fresh_fails==f+1);
 assert(ctl_check(&s,CTL_N_LIVE|CTL_N_TIME)==CTL_GO);(void)ub_life_current(bd.gen);CTL_FRESH();assert(ub_test_fresh_fails==f+2);
 /* another thread's read of the record between the decision and the effect is not the controller's: no failure */
 {pthread_t th;assert(ctl_check(&s,CTL_N_LIVE|CTL_N_TIME)==CTL_GO);assert(!pthread_create(&th,0,other_reader,0));pthread_join(th,0);
  CTL_FRESH();assert(ub_test_fresh_fails==f+2);}
 ub_test_fresh_soft=0;
 seam_n=0;ub_test_slow_seam=seam_count;own_stop("test");ub_test_slow_seam=0;
 assert(seam_n==1&&seam_where[0]==1);
 ub_test_ctl_unlock();
 cases++;
}

/* ---- F1: after E1 only K5 settles a controller- or engine-authority record ---- */
static unsigned rcount(uint32_t id){
 unsigned n=0;
 for(unsigned k=0;k<UB_SUB_RECEIPTS;k++)if(bd.state.receipts[k].id==id&&bd.state.receipts[k].outcome)n++;
 return n;
}
static void e1_hook_start(const char *p){(void)p;e1();}
static void e1_hook_now(void){e1();}
static void ends_after_e1(void){
 uint32_t id,id2,o;
 /* E1, then the question past its due with no answer, or an answer whose identity moved: the
  * poll gives no receipt; K5 ends it ABORTED, once */
 for(int arm=0;arm<2;arm++){
  uint32_t lid;
  setup();prep_line();assert(edit(UB_SUB_EDIT_LINE,UB_LIVE_SYNC,1)==UB_OK);
  ub_test_ctl_lock();lid=bd.line_q.txn.id;
  if(arm){memset(&fe.line_ans,0,sizeof fe.line_ans);fe.line_ans.ok=1;fe.line_ans.d_ms=2500;fe.line_ans.session=fe.session+1;fe.line_ans.sync_gen=fe.sync_gen;fe.line_answer_ready=1;}
  else clock_to(bd.line_q.scope.due);
  e1();sync_line_poll();assert(!rcpt(lid,0,0,0)&&bd.line_q.seq);
  ub_test_ctl_unlock();
  ub_test_tick();assert(rcpt(lid,&o,0,0)&&o==UB_BUS_O_ABORTED&&rcount(lid)==1);cases++;
 }
 /* E1, then TEXT completes GONE (its one liveness read), or the 9 s cancel: the tick gives no
  * receipt; K5's enc_supersede ends it ABORTED, once */
 for(int arm=0;arm<2;arm++){
  struct ub_sub_req r;uint32_t eid;
  setup();prep_enc();r=enc_req();assert(run(&r)==UB_OK);
  ub_test_ctl_lock();eid=bd.enc_q.txn.id;
  if(arm)clock_to(bd.enc_q.scope.due);else fe.enc_outcome=-2;
  e1();encoding_tick();assert(!rcpt(eid,0,0,0)&&bd.enc_q.txn.id==eid);
  ub_test_ctl_unlock();
  ub_test_tick();assert(rcpt(eid,&o,0,0)&&o==UB_BUS_O_ABORTED&&rcount(eid)==1);cases++;
 }
 /* E1 after the newer SELECT's admission, before A1 (the engine's snapshot in cand_overtake):
  * A1 is decided on the admission's sample, the older candidate committed APPLIED; K5 then aborts the newer one */
 setup();prep_two();fe.ready_at_start=0;
 id=sel("/mnt/usb/sub/b.srt");ub_test_tick();assert(bd.cand.phase==CP_LOADING);
 fe.ready=1;fe.on_now=e1_hook_now;
 id2=sel("/mnt/usb/sub/c.srt");fe.on_now=0;
 assert(rcpt(id,&o,0,0)&&o==UB_BUS_O_APPLIED&&rcount(id)==1);   /* the test pump ran K5 for the newer one */
 ub_test_tick();assert(rcpt(id2,&o,0,0)&&o==UB_BUS_O_ABORTED);cases++;
 /* E1 inside the engine's start: ub_life_set_loaded refuses; the candidate is K5's (no
  * receipt from cand_start), ABORTED once at the next life sample */
 setup();prep_select();fe.ready_at_start=0;ub_test_io_mode(IO_STEPPED);   /* the probe held on the io thread */
 id=sel("/mnt/usb/sub/b.srt");
 ub_test_ctl_lock();io_drain();ub_test_io_mode(IO_AUTO);fe.on_start=e1_hook_start;probe_results();fe.on_start=0;
 assert(!rcpt(id,0,0,0)&&bd.cand.phase&&!eng_now());
 ub_test_ctl_unlock();
 ub_test_tick();assert(rcpt(id,&o,0,0)&&o==UB_BUS_O_ABORTED&&rcount(id)==1&&!bd.cand.phase);cases++;
}

/* ---- F2: every effect at once after its own decision, no blocking call between ---- */
static uint32_t late_to;static void start_late_hook(const char *p){(void)p;clock_to(late_to);}
static int seam_e1_at;static void seam_e1(int w){if(w==seam_e1_at){seam_e1_at=0;e1();}}
static void seam_late(int w){if(w==3)clock_to(late_to);}
static void commit_points(void){
 uint32_t id,o;int32_t det;
 /* the candidate's due passes inside the engine's start: not published (no LOADING under the
  * request's origin); T1, the previous file comes back (RESTORE, TIMEOUT) */
 setup();prep_select();fe.ready_at_start=0;ub_test_io_mode(IO_STEPPED);
 id=sel("/mnt/usb/sub/b.srt");
 ub_test_ctl_lock();io_drain();ub_test_io_mode(IO_AUTO);late_to=bd.cand.scope.due;fe.on_start=start_late_hook;probe_results();fe.on_start=0;
 assert(bd.cand.origin==CAND_RESTORE&&bd.cand.why==UB_SUBTITLE_WHY_TIMEOUT&&!rcpt(id,0,0,0));
 ub_test_ctl_unlock();cases++;
 /* M1 (select_post_after_b5): E1 inside SELECT's b5 write: no probe posted for the ended playback; K5 aborts it, once */
 setup();prep_select();ub_test_io_mode(IO_STEPPED);seam_e1_at=3;ub_test_slow_seam=seam_e1;
 id=sel("/mnt/usb/sub/b.srt");ub_test_slow_seam=0;
 assert(bd.cand.phase==CP_PROBING&&!bd.cand.ticket&&!seam_e1_at);
 ub_test_io_mode(IO_AUTO);ub_test_tick();assert(rcpt(id,&o,0,0)&&o==UB_BUS_O_ABORTED&&rcount(id)==1);cases++;
 /* E1 inside open_inputs' play_dat read: no first probe; the job dropped */
 {uint32_t g;
  nat_setup();ub_test_io_mode(IO_STEPPED);g=nat_post(3000);nat_hint(g,"/mnt/usb/sub/b.srt");
  ub_test_ctl_lock();seam_e1_at=3;ub_test_slow_seam=seam_e1;hint_open_step();ub_test_slow_seam=0;
  assert(!seam_e1_at&&bd.cand.phase==CP_NONE&&!bd.cand.ticket);
  ub_test_ctl_unlock();ub_test_io_mode(IO_AUTO);cases++;}
 /* M3 (end_receipt_first): an engine failure with no previous file (C4): the receipt REFUSED right after its decision,
  * the failed engine's blocking stop after it (CTL_FRESH at the receipt) */
 /* a stored value read in time, the child's due passing inside the start's play_dat
  * read: the start's one decision takes Auto, not the value */
 {uint8_t body[UB_STORE_ANSWER_HDR+4];struct ub_store_answer_hdr a;int starts;
  memset(&a,0,sizeof a);a.value_len=UB_ENC_GET_VALUE_BYTES;ub_store_answer_hdr_put(body,&a);ub_bus_put32(body+UB_STORE_ANSWER_HDR,7);
  setup();prep_select();memset(fe.key,0x22,32);
  (void)sel("/mnt/usb/sub/b.srt");starts=fe.starts;
  ub_test_ctl_lock();
  bd.cand.ticket=0;bd.cand.phase=CP_ENC;bd.cand.keyed=1;memcpy(bd.cand.key,fe.key,32);bd.cand.enc_id=7;bd.cand.enc_asked=1;bd.eget.ticket=55;bd.eget.for_id=7;
  ctl_child(&bd.cand.scope,UB_ENC_LOOKUP_MS,&bd.cand.enc);clock_to(bd.cand.enc.due-1u);
  bd.settings.mask=0;late_to=bd.cand.enc.due;ub_test_slow_seam=seam_late;   /* play_dat read in the start's preparation */
  assert(eget_answer(55,UB_STORE_V_CURRENT,body,sizeof body));ub_test_slow_seam=0;
  ub_test_ctl_unlock();
  assert(fe.starts==starts+1&&!fe.start_have);cases++;}
 setup();prep_select();fe.ready_at_start=0;
 id=sel("/mnt/usb/sub/b.srt");ub_test_tick();assert(bd.cand.phase==CP_LOADING);
 ub_test_ctl_lock();bd.cand.prev.valid=0;fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;ub_test_ctl_unlock();
 ub_test_tick();assert(rcpt(id,&o,&det,0)&&o==UB_BUS_O_REFUSED&&det==(int32_t)UB_SUBTITLE_WHY_NOT_SUBTITLES&&!eng_now());cases++;
}

/* ---- F3: a failed clock read fails closed; the admission reads the life record
 * once, refusals included ---- */
static void clock_and_purity(void){
 int starts;unsigned r0;struct ub_sub_req r;
 /* CP_ENC's child bound on a failed clock read, the clock past 2^31: born late, the stored
  * value read in the parent's time is not used (Auto) */
 {uint8_t body[UB_STORE_ANSWER_HDR+4];struct ub_store_answer_hdr a;
  memset(&a,0,sizeof a);a.value_len=UB_ENC_GET_VALUE_BYTES;ub_store_answer_hdr_put(body,&a);ub_bus_put32(body+UB_STORE_ANSWER_HDR,7);
  setup();clock_to(0x90000000u);prep_select();memset(fe.key,0x22,32);
  (void)sel("/mnt/usb/sub/b.srt");starts=fe.starts;
  ub_test_ctl_lock();
  bd.cand.ticket=0;bd.cand.phase=CP_ENC;bd.cand.keyed=1;memcpy(bd.cand.key,fe.key,32);bd.cand.enc_id=7;bd.cand.enc_asked=1;bd.eget.ticket=55;bd.eget.for_id=7;
  mclock_bad=1;ctl_child(&bd.cand.scope,UB_ENC_LOOKUP_MS,&bd.cand.enc);mclock_bad=0;clock_to(0x90000900u);
  assert(eget_answer(55,UB_STORE_V_CURRENT,body,sizeof body));
  ub_test_ctl_unlock();
  assert(fe.starts==starts+1&&!fe.start_have);cases++;}
 /* the natural Open claimed with the claim's and the hint child's clock reads failing,
  * the clock past 2^31: the hint wait born late (decided without the hint at once), the decided candidate's due the
  * job's own */
 {uint32_t g,dl;unsigned i;const char *path=UB_DEFAULT_SRT;
  nat_setup();clock_to(0x90000000u);ub_test_io_mode(IO_AUTO);fe.ready_at_start=0;
  life_lock();life.gen++;g=life.gen;life.state=UB_LIFE_OPENING;life.open.gen=g;life.open.phase=UB_OPEN_POSTED;life.open.rc=3;
  dl=life.open.deadline_ms=(uint32_t)mclock+3000u;for(i=0;path[i]&&i+1<UB_LIFE_PATH_BYTES;i++)life.open.path[i]=path[i];life.open.path[i]=0;
  life_publish_locked();life_unlock();
  ub_test_ctl_lock();bd.hint.ticket=77;bd.hint.flight_gen=0;mclock_fail_next=2;ctl_life();mclock_fail_next=0;ub_test_ctl_unlock();
  clock_to(0x90000900u);ub_test_tick();ub_test_tick();
  assert(life.open.gen==g&&life.open.phase==UB_OPEN_DECIDED&&bd.cand.phase==CP_LOADING&&!bd.cand.scope.job&&bd.cand.scope.due==dl);cases++;}
 /* a refusal in pre reads the life record not at all, one in post once (the view) */
 setup();prep_green();
 ub_test_ctl_lock();
 r=req(UB_SUB_EDIT_PREVIEW);r.live.edit=0;r.live.param=UB_LIVE_BRIGHTNESS;r0=ub_life_test_reads_here;
 assert(process(&r,0)==UB_BAD_PATH&&ub_life_test_reads_here==r0);
 r=req(UB_SUB_SET_TEXT_LEVEL);r.text_level.value=10;r0=ub_life_test_reads_here;
 assert(process(&r,0)==UB_BUSY&&ub_life_test_reads_here==r0+1);
 /* G2 (green_commit_pure): GREEN's COMMIT reads the life record once (the view) and saves the level its admission proved
  * in force */
 r=req(UB_SUB_EDIT_COMMIT);r.live.edit=edit_id;r.live.param=UB_LIVE_BRIGHTNESS;r.live.value=50;r0=ub_life_test_reads_here;
 assert(process(&r,0)==UB_OK&&ub_life_test_reads_here==r0+1&&bd.brightness.commit_level==ub_brightness_level(50)&&bds.text_level==ub_brightness_level(50));
 ub_test_ctl_unlock();cases++;
}

/* ---- F4: parts owned by their request ---- */
extern void (*ub_log_test_stall)(const char *bytes,size_t len);
static unsigned log_row_drop,log_superseded;
static void log_watch(const char *b,size_t n){
 if(memmem(b,n,"row edit",8))__atomic_add_fetch(&log_row_drop,1u,__ATOMIC_RELAXED);
 if(memmem(b,n,"superseded",10))__atomic_add_fetch(&log_superseded,1u,__ATOMIC_RELAXED);
}
#define HELD_STAGE 0x7fff0001u   /* a stage in flight engage does not answer (never one of the fake's tickets) */
/* a sync COMMIT of D 1500 for disc A, held behind that stage (nothing is sent behind it) until its P3; its request id */
static uint32_t held_commit(int older_sel){
 setup();
 ub_test_ctl_lock();
 if(older_sel){copy(bd.sm.all.file,bd.sync_source,sizeof bd.sm.all.file);bd.sm.all.set|=UB_SUBMEM_SEL;bd.sm.all.kind=UB_SUB_KIND_CHOSEN;bd.sm.pend|=UB_SUBMEM_SEL;}
 bd.sm.stage_ticket=HELD_STAGE;bd.sm.stage_src=SM_NONE;
 ub_test_ctl_unlock();
 prep_sync();assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,1500)==UB_OK);
 ub_test_ctl_lock();assert(bd.sm.commit.want&&!bd.sm.commit.ticket&&!strcmp(bd.sm.commit.scope.disc,discA));ub_test_ctl_unlock();
 return seqn;
}
static void to_disc_b(void){ub_test_ctl_lock();sm_disc(bd.gen,discB);ub_test_ctl_unlock();}   /* another disc's record current */
static void p3_now(void){ub_test_ctl_lock();clock_to(bd.sm.commit.scope.due);sync_tick();ub_test_ctl_unlock();}
static void engage_back(void){ub_test_ctl_lock();bd.sm.stage_ticket=0;ub_test_ctl_unlock();for(int i=0;i<4;i++)ub_test_flush();}
static void owned_parts(void){
 uint32_t cid,o;int32_t det;
 /* the save held, A's earlier facts already at engage, X's (disc C) unstaged in prev; B
  * opens (A keeps no slot), then the save's P3: its unit is staged LATER for A from the request's own record, after X's */
 cid=held_commit(0);
 ub_test_ctl_lock();
 bd.sm.pend&=~UB_SUBMEM_DISC_BITS;
 copy(bd.sm.prev.d.disc_id,discC,sizeof bd.sm.prev.d.disc_id);bd.sm.prev.d.set=UB_SUBMEM_DISPLAY;bd.sm.prev.d.display=1;bd.sm.prev.pend=UB_SUBMEM_DISPLAY;
 ub_test_ctl_unlock();
 to_disc_b();p3_now();
 assert(rcpt(cid,&o,&det,0)&&o==UB_BUS_O_APPLIED&&det==(int32_t)UB_SYNC_SAVE_UNKNOWN);
 prod_mark();engage_back();
 {struct ub_submem_delta d;int commit=1;
  assert(prod_submem(UB_SUBMEM_SYNC,&d,&commit,0)&&!commit&&d.sync_ms==1500&&!strcmp(d.disc_id,discA)&&!strcmp(d.file,"/mnt/usb/sub/sub.srt"));
  assert(prod_submem(UB_SUBMEM_DISPLAY,&d,0,0)&&!strcmp(d.disc_id,discC));}
 cases++;
 /* D1 (row_edit_while_loading): the player's row edit while the chosen file loads: recorded at its READY for the disc
  * of the row's own scope; a file that fails: dropped with one log line, nothing recorded for it */
 for(int fail=0;fail<2;fail++){
  struct ctl_scope s;int32_t rec[5]={UB_ATTR_SYNC,0,0,0,2};
  setup();prep_select();fe.ready_at_start=0;
  (void)sel("/mnt/usb/sub/b.srt");ub_test_tick();assert(bd.cand.phase==CP_LOADING);
  ub_test_ctl_lock();ctl_scope_here(&s);(void)attr_apply(&s,rec);ub_test_ctl_unlock();
  __atomic_store_n(&log_row_drop,0u,__ATOMIC_RELAXED);ub_log_test_stall=log_watch;
  if(fail){fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;}else fe.ready=1;
  ub_test_tick();ub_log_test_stall=0;
  ub_test_ctl_lock();
  if(!fail)assert((bd.sm.all.set&UB_SUBMEM_SYNC)&&!strcmp(bd.sm.all.file,"/mnt/usb/sub/b.srt")&&bd.sm.all.sync_ms==2000&&
                  !strcmp(bd.sm.all.disc_id,discA)&&(bd.sm.pend&UB_SUBMEM_SYNC)&&!log_row_drop);
  else assert(!((bd.sm.all.set&UB_SUBMEM_SYNC)&&!strcmp(bd.sm.all.file,"/mnt/usb/sub/b.srt"))&&log_row_drop==1);
  ub_test_ctl_unlock();cases++;
 }
 /* the save late, a second one on A meanwhile: the occupied
  * path (its D a fact for A, "not confirmed" at once, never refused), the late unit kept; A then rolls to prev with the
  * newer D, staged first: the late unit is dropped (one line), never sent over it */
 held_commit(0);p3_now();
 ub_test_ctl_lock();assert(bd.sm.commit.late&&!bd.sm.commit.late_superseded);ub_test_ctl_unlock();
 assert(edit(UB_SUB_EDIT_BEGIN,UB_LIVE_SYNC,0)==UB_OK&&edit(UB_SUB_EDIT_PREVIEW,UB_LIVE_SYNC,2000)==UB_OK);
 assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_SYNC,2000)==UB_OK);cid=seqn;ub_test_tick();
 assert(rcpt(cid,&o,&det,0)&&o==UB_BUS_O_APPLIED&&det==(int32_t)UB_SYNC_SAVE_UNKNOWN);
 ub_test_ctl_lock();
 assert(bd.sm.commit.late&&bd.sm.commit.ms==1500&&bd.sm.commit.late_superseded&&(bd.sm.pend&UB_SUBMEM_SYNC)&&bd.sm.all.sync_ms==2000);
 ub_test_ctl_unlock();
 to_disc_b();
 __atomic_store_n(&log_superseded,0u,__ATOMIC_RELAXED);ub_log_test_stall=log_watch;
 prod_mark();engage_back();ub_log_test_stall=0;
 assert(prod_sent(UB_STORE_OP_STAGE_SUBMEM,UB_SUBMEM_SYNC,2000)&&!prod_sent(UB_STORE_OP_STAGE_SUBMEM,UB_SUBMEM_SYNC,1500)&&!bd.sm.commit.late&&log_superseded==1);
 cases++;
 /* an older SEL of the save's own file, recorded before it, pending; A to
  * prev (staged first), the save's P3: the late unit still goes */
 held_commit(1);to_disc_b();p3_now();prod_mark();engage_back();
 assert(prod_sent(UB_STORE_OP_STAGE_SUBMEM,UB_SUBMEM_SEL,0)&&prod_sent(UB_STORE_OP_STAGE_SUBMEM,UB_SUBMEM_SYNC,1500)&&!bd.sm.commit.late);cases++;
 /* the late unit's stage LOST: late again (the unit still the request's), staged again */
 held_commit(0);p3_now();prod_mark();
 ub_test_ctl_lock();
 bd.sm.stage_ticket=0;prod_sends();assert(bd.sm.stage_ticket&&bd.sm.stage_src==SM_LATE&&!bd.sm.commit.late);
 {struct ub_bus_outcome m;zero(&m,sizeof m);m.ticket=bd.sm.stage_ticket;m.state=UB_BUS_M_LOST;test_prod.delivered=test_prod.n;prod_outcome(&m);}
 assert(bd.sm.commit.late&&!bd.sm.stage_ticket);
 bd.sm.stage_ticket=HELD_STAGE;   /* held again: the check below sees the re-armed unit, not a pass's resend */
 ub_test_ctl_unlock();
 ub_test_ctl_lock();assert(bd.sm.commit.late);ub_test_ctl_unlock();
 engage_back();assert(!bd.sm.commit.late);cases++;
 /* G1 (green_across_e1): GREEN's save admitted before E1: K5 gives it no receipt; engage's result is its truth when it
  * comes before the COMMIT's due (SAVED), not at or after it (UNKNOWN) */
 for(int late=0;late<2;late++){
  uint32_t gid,t;
  setup();prep_green();prod_mark();assert(edit(UB_SUB_EDIT_COMMIT,UB_LIVE_BRIGHTNESS,50)==UB_OK);gid=seqn;ub_test_flush();
  t=prod_ticket(UB_STYLE_GREEN_COMMIT);assert(t);
  e1();ub_test_tick();assert(bd.gen_done&&!rcpt(gid,0,0,0));
  if(late)clock_to(bd.green.scope.due);else clock_to(bd.green.scope.due-1u);
  ub_test_prod_answer(t,UB_BUS_M_TERMINAL,UB_BUS_O_APPLIED,UB_STORE_SAVED,0,0,0,0);
  ub_test_ctl_lock();brightness_tick();ub_test_ctl_unlock();
  assert(rcpt(gid,&o,&det,0)&&o==UB_BUS_O_APPLIED&&det==(late?UB_SUB_BRIGHT_UNKNOWN:UB_SUB_BRIGHT_SAVED));cases++;
 }
}

/* ---- F6: the cases below ---- */
static void late_then_e1_at_stop(const char *p){(void)p;clock_to(late_to);fe.on_stop=e1_hook_now;}
static uint32_t adv_ms;static void seam_adv(int w){if(w==1&&adv_ms){clock_to((uint32_t)mclock+adv_ms);adv_ms=0;}}
static void weighted_fixes(void){
 uint32_t id,o,cid;int32_t det;int starts;
 /* #1 (commit_superseded_in_time): the save waits behind a stage; a newer file for disc A opens (fact_select
  * marks it superseded); A rolls into prev with that selection; the stage clears before P3: the newer selection goes,
  * the older save is never sent over it, and P3 ends the edit "not confirmed" */
 cid=held_commit(0);
 ub_test_ctl_lock();bd.sm.pend&=~UB_SUBMEM_DISC_BITS;zero(&bd.sm.prev,sizeof bd.sm.prev);ub_test_ctl_unlock();
 prep_select();(void)sel("/mnt/usb/sub/b.srt");ub_test_tick();
 assert(!strcmp(bd.committed_path,"/mnt/usb/sub/b.srt")&&bd.sm.commit.want&&bd.sm.commit.late_superseded);
 to_disc_b();prod_mark();engage_back();
 {struct ub_submem_delta d;
  assert(prod_submem(UB_SUBMEM_SEL,&d,0,0)&&!strcmp(d.disc_id,discA)&&!strcmp(d.file,"/mnt/usb/sub/b.srt"));}
 assert(!prod_sent(UB_STORE_OP_COMMIT_SUBMEM,UB_SUBMEM_SYNC,1500)&&!bd.sm.commit.want);
 p3_now();assert(rcpt(cid,&o,&det,0)&&o==UB_BUS_O_APPLIED&&det==(int32_t)UB_SYNC_SAVE_UNKNOWN);cases++;
 /* #2 (enc_outcome_then_check): E1 lands while the tick reads TEXT's outcome (GONE), or inside the timeout's
  * read before the cancel: the tick gives no receipt; K5 ends it ABORTED, once */
 for(int arm=0;arm<2;arm++){
  struct ub_sub_req r;uint32_t eid;
  setup();prep_enc();r=enc_req();assert(run(&r)==UB_OK);
  ub_test_ctl_lock();eid=bd.enc_q.txn.id;
  if(arm){clock_to(bd.enc_q.scope.due);fe.enc_outcome=0;}else fe.enc_outcome=-2;
  fe.on_outcome=e1_hook_now;encoding_tick();fe.on_outcome=0;
  assert(!rcpt(eid,0,0,0)&&bd.enc_q.txn.id==eid);
  ub_test_ctl_unlock();
  ub_test_tick();assert(rcpt(eid,&o,0,0)&&o==UB_BUS_O_ABORTED&&rcount(eid)==1);cases++;
 }
 /* #2 (cancel_after_e1_keeps_line): a line question out, E1, then the edit's CANCEL (admitted after E1, a
  * revert): the preview is restored, the question is K5's (ABORTED, once), not STALE */
 {uint32_t lid;
  setup();prep_line();assert(edit(UB_SUB_EDIT_LINE,UB_LIVE_SYNC,1)==UB_OK);lid=bd.line_q.txn.id;
  e1();assert(edit(UB_SUB_EDIT_CANCEL,UB_LIVE_SYNC,0)==UB_OK);ub_test_tick();
  assert(rcpt(lid,&o,0,0)&&o==UB_BUS_O_ABORTED&&rcount(lid)==1);cases++;}
 /* #3 (start_e1_in_old_stop): E1 inside the old engine's stop at the switch: the new engine never starts */
 setup();prep_select();fe.ready_at_start=0;ub_test_io_mode(IO_STEPPED);
 id=sel("/mnt/usb/sub/b.srt");
 ub_test_ctl_lock();io_drain();ub_test_io_mode(IO_AUTO);starts=fe.starts;seam_e1_at=1;ub_test_slow_seam=seam_e1;
 probe_results();ub_test_slow_seam=0;
 assert(!seam_e1_at&&fe.starts==starts&&!rcpt(id,0,0,0));
 ub_test_ctl_unlock();
 ub_test_tick();assert(rcpt(id,&o,0,0)&&o==UB_BUS_O_ABORTED&&rcount(id)==1);cases++;
 /* #4 (select_intent_after_overtake): E1 inside the overtaken candidate's engine stop (A2): the newer SELECT
  * writes no b5 and no display fact; K5 aborts it */
 {unsigned facts;
  setup();prep_two();fe.ready_at_start=0;
  (void)sel("/mnt/usb/sub/b.srt");ub_test_tick();assert(bd.cand.phase==CP_LOADING&&!bd.cur_committed);
  ub_test_ctl_lock();assert(!ub_playdat_set_byte5(0));ub_test_ctl_unlock();assert(playdat_b5()==0);
  facts=__atomic_load_n(&ub_test_display_facts,__ATOMIC_RELAXED);
  seam_e1_at=1;ub_test_slow_seam=seam_e1;
  id=sel("/mnt/usb/sub/c.srt");ub_test_slow_seam=0;
  assert(!seam_e1_at&&playdat_b5()==0&&__atomic_load_n(&ub_test_display_facts,__ATOMIC_RELAXED)==facts);
  ub_test_tick();assert(rcpt(id,&o,0,0)&&o==UB_BUS_O_ABORTED&&rcount(id)==1);cases++;}
 /* added site (late_stop_e1): the start ends after the candidate's due, no previous file; E1 inside the late
  * engine's stop: no REFUSED from C4; K5 ends it ABORTED, once */
 setup();prep_select();fe.ready_at_start=0;ub_test_io_mode(IO_STEPPED);
 id=sel("/mnt/usb/sub/b.srt");
 ub_test_ctl_lock();io_drain();ub_test_io_mode(IO_AUTO);bd.cand.prev.valid=0;late_to=bd.cand.scope.due;
 fe.on_start=late_then_e1_at_stop;probe_results();fe.on_start=0;fe.on_stop=0;
 assert(!rcpt(id,0,0,0)&&!eng_now());
 ub_test_ctl_unlock();
 ub_test_tick();assert(rcpt(id,&o,0,0)&&o==UB_BUS_O_ABORTED&&rcount(id)==1);cases++;
 /* #5 (a6_late_bind_decided): the committed engine fails for good and A6's binding cannot read the clock: its
  * LATE is a decision (C4's receipt-less end is fresh) */
 {unsigned f;
  setup();
  ub_test_ctl_lock();ub_test_fresh_soft=1;f=ub_test_fresh_fails;
  fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_FILE;mclock_bad=1;engine_failure_tick();mclock_bad=0;
  assert(ub_test_fresh_fails==f&&bd.recovery.held);
  ub_test_fresh_soft=0;fe.failed=0;
  ub_test_ctl_unlock();cases++;}
 /* #6 (claim_before_cleanup): a new Open claimed in the pass that settles the old playback: the claim time is
  * sampled before that cleanup (its engine stop advances the clock 2 s here) */
 {uint32_t g,t0;unsigned i;const char *path=UB_DEFAULT_SRT;
  nat_setup();clock_to(0x50000000u);t0=(uint32_t)mclock;
  life_lock();life.gen++;g=life.gen;life.state=UB_LIFE_OPENING;life.open.gen=g;life.open.phase=UB_OPEN_POSTED;life.open.rc=3;
  life.open.deadline_ms=t0+3000u;for(i=0;path[i]&&i+1<UB_LIFE_PATH_BYTES;i++)life.open.path[i]=path[i];life.open.path[i]=0;
  life_publish_locked();life_unlock();
  ub_test_ctl_lock();bd.hint.ticket=77;bd.hint.flight_gen=0;adv_ms=2000;ub_test_slow_seam=seam_adv;ctl_life();ub_test_slow_seam=0;
  assert(!adv_ms&&bd.cand.scope.job==g&&bd.cand.claim_ok&&bd.cand.claim==t0);
  ub_test_ctl_unlock();cases++;}
}

/* ---- F7: more fixes of F6's own steps ---- */
static int post_pending;static uint32_t post_gen;
static void seam_post_open(int w){   /* inside the old playback's cleanup: 2 s pass, then a new Open is posted */
 unsigned i;const char *path=UB_DEFAULT_SRT;
 if(w!=1||!post_pending)return;
 post_pending=0;clock_to((uint32_t)mclock+2000u);
 life_lock();life.gen++;post_gen=life.gen;life.state=UB_LIFE_OPENING;life.open.gen=post_gen;life.open.phase=UB_OPEN_POSTED;life.open.rc=3;
 life.open.deadline_ms=(uint32_t)mclock+UB_OPEN_WAIT_MS;for(i=0;path[i]&&i+1<UB_LIFE_PATH_BYTES;i++)life.open.path[i]=path[i];life.open.path[i]=0;
 life_publish_locked();life_unlock();
}
static void a1b_and_regressions(void){
 uint32_t cid;
 /* A1b (remembered_reopen_keeps_save): the save held for disc A; A, B, then A again (its record without the save's
  * SYNC); the remembered file reopens (engage: recency only): the save is not superseded and goes to engage */
 {struct ctl_scope s;
  cid=held_commit(0);(void)cid;to_disc_b();
  ub_test_ctl_lock();sm_disc(bd.gen,discA);ctl_scope_here(&s);
  assert(!(bd.sm.all.set&UB_SUBMEM_SYNC)&&!strcmp(s.disc,discA));
  fact_select(&s,UB_SUB_KIND_REMEMBERED,"/mnt/usb/sub/b.srt");
  assert(!bd.sm.commit.late_superseded);
  ub_test_ctl_unlock();
  prod_mark();engage_back();
  assert(prod_sent(UB_STORE_OP_COMMIT_SUBMEM,UB_SUBMEM_SYNC,1500));cases++;}
 /* (claim_never_before_post): a new Open posted while this pass settles the old playback (its engine stop takes
  * 2 s): its claim time is never before its own post */
 {uint32_t t0;
  nat_setup();clock_to(0x60000000u);t0=(uint32_t)mclock;e1();
  post_pending=1;ub_test_slow_seam=seam_post_open;
  ub_test_ctl_lock();bd.hint.ticket=77;bd.hint.flight_gen=0;ctl_life();ub_test_slow_seam=0;
  assert(!post_pending&&bd.cand.scope.job==post_gen&&bd.cand.claim_ok&&bd.cand.claim==t0+2000u);
  ub_test_ctl_unlock();cases++;}
 /* (select_intent_clock_fail): one failed clock read after SELECT's admission: the intent, b5 and the display
  * fact still follow liveness (the load's own check takes the clock) */
 {unsigned facts;struct ub_sub_req r;
  setup();prep_select();
  ub_test_ctl_lock();assert(!ub_playdat_set_byte5(0));ub_test_ctl_unlock();
  facts=__atomic_load_n(&ub_test_display_facts,__ATOMIC_RELAXED);
  r=req(UB_SUB_SELECT);copy(r.path,"/mnt/usb/sub/b.srt",sizeof r.path);
  mclock_pass=1;mclock_fail_next=1;assert(run(&r)==UB_OK);mclock_pass=0;mclock_fail_next=0;
  assert(playdat_b5()==1&&__atomic_load_n(&ub_test_display_facts,__ATOMIC_RELAXED)==facts+1);cases++;}
}

int main(void){
 char dir[]="/tmp/ub820-admit-XXXXXX";
 picker_world();
 assert(mkdtemp(dir));
 snprintf(play_path,sizeof play_path,"%s/play",dir);snprintf(lock_path,sizeof lock_path,"%s/lock",dir);
 admit_table();
 admit_window();
 admit_order();
 admit_clock();
 due_boundary();
 failure_paths();
 sleep_no_spin();
 first_submission_due();
 natural_scopes();
 fact_disc();
 fresh_assert();
 ends_after_e1();
 commit_points();
 clock_and_purity();
 owned_parts();
 weighted_fixes();
 a1b_and_regressions();
 {char p[200];const char *names[]={"play","lock",0};for(unsigned i=0;names[i];i++){snprintf(p,sizeof p,"%s/%s",dir,names[i]);unlink(p);}}
 (void)rmdir(dir);
 printf("admission_test passed: %u cases; every op has one rule; after E1 every playback-scoped op answers its row's ended code with no effect and is admitted while live (one life view each); CANCEL admitted after E1; L15 BUSY; another epoch first; LAG, IO_ERROR, BUSY after liveness; untimed ops never fail on the clock, timed ones BUSY with no effect; commit B: due_boundary, failure_paths, sleep_no_spin, first_submission_due, natural_scopes, fact_disc\n",cases);
 return 0;
}
