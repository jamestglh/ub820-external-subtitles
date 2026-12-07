/* engage's side of the start-up hint, with Helper, through the real subtitles module (included
 * whole, OS and device transport mocked: module_fixture.h) and its SYS_BDPLAY_HINT handler called as engage's
 * loop calls it:
 *   H2a-f  Initial On: one record per bdplay incarnation (pid, birth), by the scan or a hint request; the post
 *          (gate + 0xb233) once; DONE on loaded, on an Open's claim newer than the post, or an Open already run;
 *          a retry only on evtSend's failure; no evidence within 10 s ends it with one line and no second post;
 *          engage and bdplay restarts; a CTL request is never evidence;
 *   H3     the module switched off or not started: R_UNAVAILABLE;
 *   H5     the disc identity: a request before the scan makes the record; a mounted disc not identified yet is
 *          BUSY(100) and kicks the pass; the handler reads no disc; the id through the codec;
 *   PB1    the preference baseline at the first poll that reads loaded = 1 (an edit before it is the baseline:
 *          the named residual; one after it is learnt).
 * The incarnations here are distinct (pid, birth) pairs and engage's restart is its records from nothing (the
 * module's state is per engage process), so the "two processes" of H2c are the two records' lives. */
#include "tests/features/subtitles/module_fixture.h"
#include "platform/bus/bus.h"

/* the bus's request object as engage's loop hands it to the module (the server is not linked) */
struct ub_bus_call { struct ub_bus_op op; struct ub_bus_peer peer; const uint8_t *body; uint16_t len; int kind; int32_t result; uint32_t retry; uint8_t answer[UB_BDPLAY_HINT_BYTES]; uint16_t answer_len; };
enum { A_NONE, A_ANSWER, A_BUSY };
const struct ub_bus_op *ub_bus_call_op(const struct ub_bus_call *c){return &c->op;}
const struct ub_bus_peer *ub_bus_call_peer(const struct ub_bus_call *c){return &c->peer;}
const uint8_t *ub_bus_call_body(const struct ub_bus_call *c,uint16_t *len){*len=c->len;return c->body;}
int ub_bus_answer(struct ub_bus_call *c,int32_t result,uint32_t aux,const void *body,uint16_t len){
 (void)aux;assert(c->kind==A_NONE&&len<=sizeof c->answer);c->kind=A_ANSWER;c->result=result;if(len)memcpy(c->answer,body,len);c->answer_len=len;return 0;
}
int ub_bus_busy(struct ub_bus_call *c,uint32_t retry){assert(c->kind==A_NONE);c->kind=A_BUSY;c->retry=retry;return 0;}
/* the module's other op (STYLE_SAVE) is not exercised here */
int ub_bus_done(struct ub_bus_call *c,int32_t result,const void *body,uint16_t len){(void)c;(void)result;(void)body;(void)len;abort();}
int ub_bus_refuse(struct ub_bus_call *c,int32_t result){(void)c;(void)result;abort();}
/* GREEN (STYLE_GREEN_COMMIT) is green_two_hop_test's: never asked here */
struct ub_bus_ref ub_bus_call_pending(const struct ub_bus_call *c){(void)c;abort();}
int ub_bus_defer(struct ub_bus_call *c,uint32_t ms,struct ub_bus_ref *ref){(void)c;(void)ms;(void)ref;abort();}

static uint8_t req[UB_BDPLAY_HINT_REQ_BYTES];
/* one SYS_BDPLAY_HINT request from (role, pid, birth): its answer kind, and the decoded hint when answered OK */
static int ask(uint32_t role,uint32_t pid,uint64_t birth,uint32_t gen,int open,struct ub_bus_call *c,struct ub_bdplay_hint *h){
 struct ub_bdplay_hint_req q={(uint16_t)(open?UB_BDPLAY_HINT_F_OPEN:0),gen};
 memset(c,0,sizeof *c);c->op.op=UB_SYS_BDPLAY_HINT;c->op.kind=UB_BUS_K_QUERY;c->peer.role=role;c->peer.pid=pid;c->peer.birth=birth;
 ub_bdplay_hint_req_put(req,&q);c->body=req;c->len=sizeof req;
 hint_request(c);
 if(c->kind==A_ANSWER&&c->result==UB_BUS_OK&&h)assert(!ub_bdplay_hint_get(c->answer,c->answer_len,h)&&h->life_gen==gen);
 return c->kind;
}
static int claim(uint32_t pid,uint64_t birth,uint32_t gen){struct ub_bus_call c;return ask(UB_BUS_ROLE_BDPLAY,pid,birth,gen,1,&c,0);}
static int refresh(uint32_t pid,uint64_t birth,uint32_t gen){struct ub_bus_call c;return ask(UB_BUS_ROLE_BDPLAY,pid,birth,gen,0,&c,0);}
static struct ion *rec(int pid,unsigned long long born){return ion_find(pid,born);}
static struct ub_target inc(int pid,unsigned long long born){struct ub_target v={0};v.pid=pid;v.born=born;return v;}
/* engage restarted: the module's Initial On records and the evtSend slot from nothing */
static void engage_restart(void){memset(ion,0,sizeof ion);ion_clock=0;evt_child=0;evt_owner=0;evt_ticks=0;evt_polled=0;}
static int log_has(const char *s){return strstr(test_log,s)!=0;}

static void h2a(unsigned *cases){
 struct ub_target t=inc(42,100);struct ub_part part={0};int ev=load_events;
 engage_restart();loaded_value=0;child_running=1;
 engine_step(&part,&t);
 assert(load_events==ev+1&&gate_writes>0&&rec(42,100)->state==ION_POSTED&&!rec(42,100)->gen_at_post);
 assert(claim(42,100,1)==A_ANSWER&&rec(42,100)->state==ION_DONE&&rec(42,100)->gen_seen==1);   /* the Open the event caused */
 child_running=0;child_status=0;for(int i=0;i<5;i++){engine_step(&part,&t);}assert(load_events==ev+1);(*cases)++;
 /* an older Open's late claim cannot end it (white box: a post made after an Open of generation 3) */
 engage_restart();t=inc(42,101);child_running=1;engine_step(&part,&t);assert(rec(42,101)->state==ION_POSTED);
 rec(42,101)->gen_at_post=3;
 claim(42,101,3);assert(rec(42,101)->state==ION_POSTED);
 claim(42,101,2);assert(rec(42,101)->state==ION_POSTED);
 claim(42,101,4);assert(rec(42,101)->state==ION_DONE);
 /* a refresh is never Open evidence */
 engage_restart();t=inc(42,102);engine_step(&part,&t);assert(rec(42,102)->state==ION_POSTED);
 refresh(42,102,0);assert(rec(42,102)->state==ION_POSTED);
 child_running=0;(*cases)++;
}
static void h2b(unsigned *cases){
 struct ub_target t=inc(42,200);struct ub_part part={0};int ev;
 /* evtSend not started (fork failed): positive evidence nothing was posted: tried again */
 engage_restart();loaded_value=0;fork_failed=1;ev=load_events;
 engine_step(&part,&t);assert(load_events==ev+1&&rec(42,200)->state==ION_NONE);
 fork_failed=0;child_running=1;engine_step(&part,&t);assert(load_events==ev+2&&rec(42,200)->state==ION_POSTED);
 /* evtSend exited nonzero: the event did not run: one more post */
 child_running=0;child_status=1<<8;engine_step(&part,&t);   /* reaped as failed: NONE, and posted again in the same step */
 assert(load_events==ev+3&&rec(42,200)->state==ION_POSTED&&rec(42,200)->posts==3);(*cases)++;
 /* event sent with no evidence (exit 0, then nothing): no second post while it may still take effect; after
  * 10 s DONE with one ALWAYS line, and never a second post */
 child_running=0;child_status=0;test_log[0]=0;
 for(int i=0;i<9;i++){fake_now_ms+=1000;engine_step(&part,&t);}
 assert(load_events==ev+3&&rec(42,200)->state==ION_POSTED);
 fake_now_ms+=1000;engine_step(&part,&t);
 assert(rec(42,200)->state==ION_DONE&&log_has("automatic subtitle start not observed"));
 for(int i=0;i<30;i++){fake_now_ms+=1000;engine_step(&part,&t);}
 assert(load_events==ev+3);(*cases)++;
 /* an unknown outcome (evtSend killed at its deadline) is no evidence either: no retry before the 10 s */
 engage_restart();t=inc(42,201);child_running=1;ev=load_events;
 engine_step(&part,&t);for(int i=0;i<EVT_DEADLINE;i++){engine_step(&part,&t);}
 child_running=0;child_status=SIGKILL;engine_step(&part,&t);engine_step(&part,&t);
 assert(load_events==ev+1&&rec(42,201)->state==ION_POSTED);
 fake_now_ms+=UB_ION_EVIDENCE_MS;engine_step(&part,&t);assert(rec(42,201)->state==ION_DONE&&load_events==ev+1);(*cases)++;
 /* 10 s without evidence while evtSend still runs (not reaped, not killed yet): DONE all the same */
 engage_restart();t=inc(42,203);child_running=1;ev=load_events;
 engine_step(&part,&t);assert(rec(42,203)->state==ION_POSTED);
 fake_now_ms+=UB_ION_EVIDENCE_MS;engine_step(&part,&t);
 assert(rec(42,203)->state==ION_DONE&&load_events==ev+1);child_running=0;(*cases)++;
 /* the gate unavailable: no event, deferred, given up after 15 tries */
 engage_restart();t=inc(42,202);gate_fail=1;ev=load_events;
 for(int i=0;i<20;i++){engine_step(&part,&t);}
 assert(load_events==ev&&rec(42,202)->state==ION_DONE);gate_fail=0;child_status=0;(*cases)++;
}
static void h2c(unsigned *cases){
 struct ub_target t;struct ub_part part={0};int ev;
 /* engage restarted before bdplay's first claim: the new engage's scan posts once; the claim ends it */
 engage_restart();loaded_value=0;child_running=1;t=inc(42,300);ev=load_events;
 engine_step(&part,&t);assert(load_events==ev+1);claim(42,300,1);assert(rec(42,300)->state==ION_DONE);
 child_running=0;child_status=0;for(int i=0;i<3;i++){engine_step(&part,&t);}assert(load_events==ev+1);(*cases)++;
 /* engage restarted after bdplay's first Open: bdplay's refresh on READY(resumed 0) carries its generation; the
  * scan then posts nothing */
 engage_restart();t=inc(42,301);ev=load_events;
 refresh(42,301,1);assert(rec(42,301)->state==ION_DONE);
 for(int i=0;i<3;i++){engine_step(&part,&t);}assert(load_events==ev);(*cases)++;
 /* the named residual: the new engage's first step before bdplay's refresh posts once, never twice */
 engage_restart();t=inc(42,302);ev=load_events;child_running=1;
 engine_step(&part,&t);refresh(42,302,1);assert(rec(42,302)->state==ION_POSTED);   /* a refresh is not an Open's claim */
 child_running=0;for(int i=0;i<3;i++){engine_step(&part,&t);}fake_now_ms+=UB_ION_EVIDENCE_MS;engine_step(&part,&t);
 assert(load_events==ev+1&&rec(42,302)->state==ION_DONE);(*cases)++;
 /* bdplay restarted between the post and its claim: the next incarnation has its own record and post, once */
 engage_restart();t=inc(42,303);ev=load_events;child_running=1;
 engine_step(&part,&t);assert(load_events==ev+1);
 child_running=0;child_status=0;t=inc(43,304);engine_step(&part,&t);assert(load_events==ev+2&&rec(43,304)->state==ION_POSTED&&rec(42,303));
 claim(43,304,1);assert(rec(43,304)->state==ION_DONE);
 for(int i=0;i<3;i++){engine_step(&part,&t);}assert(load_events==ev+2);(*cases)++;
}
static void h2d(unsigned *cases){
 struct ub_target t=inc(42,400);struct ub_part part={0};int ev;
 /* rc 3 (the file missing): the claim already ended the trigger; loaded stays 0 and no step posts again */
 engage_restart();loaded_value=0;child_running=1;ev=load_events;
 engine_step(&part,&t);claim(42,400,1);child_running=0;child_status=0;
 for(int i=0;i<20;i++){fake_now_ms+=1000;engine_step(&part,&t);}
 assert(load_events==ev+1&&rec(42,400)->state==ION_DONE);(*cases)++;
 /* SessionEnd(1) then a stock Open (generation 2) in the same process: no Initial On */
 claim(42,400,2);for(int i=0;i<5;i++){engine_step(&part,&t);}assert(load_events==ev+1);
 /* an Open invalidated by E1 still claimed: its claim is evidence, one trigger */
 engage_restart();t=inc(42,401);ev=load_events;child_running=1;engine_step(&part,&t);claim(42,401,1);child_running=0;
 for(int i=0;i<5;i++){engine_step(&part,&t);}assert(load_events==ev+1);(*cases)++;
 /* already loaded (F4 refuses, an engine runs): nothing posted */
 engage_restart();t=inc(42,402);ev=load_events;loaded_value=1;
 for(int i=0;i<3;i++){engine_step(&part,&t);}assert(load_events==ev&&rec(42,402)->state==ION_DONE);loaded_value=0;(*cases)++;
}
static void h2e(unsigned *cases){
 struct ub_target t=inc(42,500);struct ub_part part={0};struct ub_bus_call c;
 engage_restart();loaded_value=0;child_running=1;engine_step(&part,&t);
 /* a CTL request is diagnostic: answered, never evidence (an Open's flag and any generation) */
 assert(ask(UB_BUS_ROLE_CTL,42,500,7,1,&c,0)==A_ANSWER&&c.result==UB_BUS_OK&&rec(42,500)->state==ION_POSTED&&!rec(42,500)->gen_seen);
 /* nor does a CTL request make a record of a process that has none */
 assert(ask(UB_BUS_ROLE_CTL,77,7,1,1,&c,0)==A_ANSWER&&!rec(77,7));
 child_running=0;(*cases)++;
}
static void h2f(unsigned *cases){
 struct ub_target t=inc(42,600);struct ub_part part={0};int ev;
 /* gen_seen >= 1 before the first engine_step (the hint request came before the scan): DONE, no post */
 engage_restart();loaded_value=0;ev=load_events;
 claim(42,600,1);assert(rec(42,600)&&rec(42,600)->state==ION_DONE);
 for(int i=0;i<3;i++){engine_step(&part,&t);}assert(load_events==ev);
 /* a refresh of an earlier Open, the same */
 engage_restart();t=inc(42,601);refresh(42,601,2);for(int i=0;i<3;i++){engine_step(&part,&t);}
 assert(load_events==ev&&rec(42,601)->state==ION_DONE&&rec(42,601)->gen_seen==2);(*cases)++;
}
/* H3: the module off or not started: R_UNAVAILABLE (the controller's "no hint"); a malformed request: R_VALUE */
static void h3(unsigned *cases){
 struct ub_bus_call c;
 ub_module_external_subtitles.enabled=0;
 assert(ask(UB_BUS_ROLE_BDPLAY,42,700,1,1,&c,0)==A_ANSWER&&c.result==UB_SYS_R_UNAVAILABLE&&!c.answer_len&&!rec(42,700));
 ub_module_external_subtitles.enabled=1;module_started=0;
 assert(ask(UB_BUS_ROLE_BDPLAY,42,700,1,1,&c,0)==A_ANSWER&&c.result==UB_SYS_R_UNAVAILABLE);
 module_started=1;
 {struct ub_bdplay_hint_req q={UB_BDPLAY_HINT_F_OPEN,1};ub_bdplay_hint_req_put(req,&q);req[1]|=0x40;
  memset(&c,0,sizeof c);c.op.op=UB_SYS_BDPLAY_HINT;c.peer.role=UB_BUS_ROLE_BDPLAY;c.body=req;c.len=sizeof req;hint_request(&c);
  assert(c.kind==A_ANSWER&&c.result==UB_SYS_R_VALUE);}
 (*cases)++;
}
/* H5: the disc's identity, never computed in the handler */
static void h5(unsigned *cases){
 static const char A[]="0123456789abcdef0123456789abcdef";
 struct ub_bus_call c;struct ub_bdplay_hint h;int ids;unsigned kicks;struct ub_target t;struct ub_part part={0};
 engage_restart();disc_memory=1;disc_insert(0);memset(&memory,0,sizeof memory);memory.known=1;mem_view_gen=1;
 assert(sub_memory_put(&memory,A,"/mnt/usb/a.srt",-1500)==1);
 /* no disc mounted: answered at once, not identified */
 assert(ask(UB_BUS_ROLE_BDPLAY,42,800,1,1,&c,&h)==A_ANSWER&&!(h.known&UB_HINT_K_DISC)&&!h.disc_id[0]&&!(h.disc_flags&UB_HINT_D_MEMORY));
 /* the request before the scan made the record (evidence kept for the scan) */
 assert(rec(42,800)&&rec(42,800)->state==ION_DONE);(*cases)++;
 /* a disc appears: the handler answers BUSY(100) and kicks the pass, reading nothing on the disc */
 disc_insert(A);ids=disc_ids;kicks=fx.kicks;
 assert(ask(UB_BUS_ROLE_BDPLAY,42,801,1,1,&c,0)==A_BUSY&&c.retry==UB_HINT_BUSY_MS&&fx.kicks==kicks+1&&disc_ids==ids);
 assert(ask(UB_BUS_ROLE_BDPLAY,42,801,1,1,&c,0)==A_BUSY&&disc_ids==ids);   /* asked again before the pass: BUSY again */
 bus_pass(&ub_module_external_subtitles);assert(disc_ids==ids+1);           /* the pass computes it once */
 assert(ask(UB_BUS_ROLE_BDPLAY,42,801,1,1,&c,&h)==A_ANSWER&&disc_ids==ids+1);
 assert((h.known&UB_HINT_K_DISC)&&!strcmp(h.disc_id,A)&&sub_disc_id_ok(h.disc_id)&&(h.disc_flags&UB_HINT_D_MEMORY)&&(h.disc_flags&UB_HINT_D_AUTOLOAD));
 assert(!strcmp(h.autoload,"/mnt/usb/a.srt")&&h.sync_ms==-1500&&h.start_sync==ub_sync_legacy(-1500));
 /* the 1 s step and the next pass do not read the same disc again */
 disc_step(&part,0);bus_pass(&ub_module_external_subtitles);assert(disc_ids==ids+1);
 /* the scan's instance takes the same identity without reading the disc */
 t=inc(42,801);engine_instance(&t);assert(!strcmp(disc_cur,A)&&disc_ids==ids+1);(*cases)++;
 /* another disc at the same mount point after a tray cycle: recomputed */
 disc_insert("fedcba9876543210fedcba9876543210");assert(ask(UB_BUS_ROLE_BDPLAY,42,802,1,1,&c,0)==A_BUSY);
 disc_step(&part,0);assert(ask(UB_BUS_ROLE_BDPLAY,42,802,1,1,&c,&h)==A_ANSWER&&!strcmp(h.disc_id,"fedcba9876543210fedcba9876543210"));
 /* an identity that is not 32 lowercase digits is no identity */
 disc_insert("0123456789ABCDEF0123456789abcdef");disc_step(&part,0);
 assert(ask(UB_BUS_ROLE_BDPLAY,42,803,1,1,&c,&h)==A_ANSWER&&!(h.known&UB_HINT_K_DISC)&&!h.disc_id[0]);
 /* memory=off: no identity needed, never BUSY */
 disc_memory=0;disc_insert(A);ids=disc_ids;
 assert(ask(UB_BUS_ROLE_BDPLAY,42,804,1,1,&c,&h)==A_ANSWER&&!(h.known&UB_HINT_K_DISC)&&disc_ids==ids);
 disc_memory=1;disc_insert(0);(*cases)++;
}
/* the controller's start write (position -2) and the load, landing at engage's read of the loaded byte */
static void start_write_and_load(void){dat_bytes[0]=(unsigned char)-2;loaded_value=1;on_loaded_read=0;}
/* PB1: the preference baseline at the first poll that reads loaded = 1 for the incarnation */
static void pb1(unsigned *cases){
 struct ub_target t=inc(42,900);struct ub_part part={0};unsigned stages;
 engage_restart();disc_insert(0);loaded_value=0;
 memset(dat_bytes,0,8);dat_bytes[0]=(unsigned char)-8;dat_bytes[5]=1;
 claim(42,900,1);   /* no post here: the Open ran */
 engine_step(&part,&t);assert(!prefs.armed);                         /* loaded 0: no baseline yet */
 dat_bytes[0]=(unsigned char)-3;                                     /* a native menu edit before loaded = 1 ... */
 engine_step(&part,&t);assert(!prefs.armed);
 loaded_value=1;stages=fx.stages;
 engine_step(&part,&t);assert(prefs.armed&&(signed char)prefs.base[0]==-3);   /* ... is the baseline (named residual) */
 for(int i=0;i<4;i++){engine_step(&part,&t);}assert(fx.stages==stages);
 dat_bytes[0]=(unsigned char)-5;                                     /* an edit after it is learnt */
 for(int i=0;i<4;i++){engine_step(&part,&t);}
 assert(fx.stages==stages+1&&fx.stage[stages].value==-5&&!on_writes);
 loaded_value=0;(*cases)++;
 /* the start write and the load between engage's reads: the baseline is the written bytes, never a choice */
 engage_restart();t=inc(42,901);loaded_value=0;memset(dat_bytes,0,8);dat_bytes[0]=(unsigned char)-8;dat_bytes[5]=1;
 claim(42,901,1);engine_step(&part,&t);assert(!prefs.armed);stages=fx.stages;
 on_loaded_read=start_write_and_load;
 for(int i=0;i<6;i++){engine_step(&part,&t);}
 assert(prefs.armed&&(signed char)prefs.base[0]==-2&&fx.stages==stages);
 loaded_value=0;(*cases)++;
}
int main(void){
 unsigned cases=0;
 fx_reset();fx.write_enabled=1;fx.status.media_gen=1;memory_start();enc_start();module_started=1;
 unlink(UB_SUB_MOUNTS);
 h2a(&cases);h2b(&cases);h2c(&cases);h2d(&cases);h2e(&cases);h2f(&cases);h3(&cases);h5(&cases);pb1(&cases);
 unlink(UB_SUB_MOUNTS);
 printf("initial_on_test passed: %u cases; H2a-f (one post per incarnation, DONE on loaded, an Open's newer claim or an Open already run, "
        "retry only on evtSend's failure, 10 s without evidence ends it once, engage and bdplay restarts, CTL never evidence), "
        "H3 (off: R_UNAVAILABLE), H5 (BUSY while the mounted disc is unidentified, the pass reads the disc once, the handler never), "
        "PB1 (the baseline at the first loaded poll)\n",cases);
 return 0;
}
