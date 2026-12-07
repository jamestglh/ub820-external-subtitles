/* engage faked for bdplay's step-6f tests, with Helper, host only: a process of its own (forked by the test; a restart
 * is a new process, so bdplay's client meets a new engage incarnation, bus.h: resumed 0) running the real bus server
 * (platform/bus/server.c), serving what bdplay's controller asks of engage: SYS_BDPLAY_HINT, the facts and the user's
 * sync save of the SUBMEM and ENCODINGS producer (STORE_STAGE_SUBMEM, STORE_COMMIT_SUBMEM, STORE_STAGE_ENC)
 * and STORE_GET(ENCODINGS), and GREEN's STYLE_GREEN_COMMIT (4.4, deferred until the test settles it). Every request is decoded with the production codecs and logged in
 * memory shared with the test; the store's decisions are the test's (ef->*_mode, ef_settle): the store itself and the
 * real SUBMEM owner have their own tests (store_core_test K1-K21, submem_cover_test, submem_owner_test K20). A deferred
 * COMMIT is settled on the fake's own thread when the test asks. ef_on_birth runs first in each new engage process:
 * the test makes it the engage the bus authenticates (its engage lock names its pid). Include after bdplay_units.h. */
#ifndef UB_TEST_ENGAGE_FAKE_H
#define UB_TEST_ENGAGE_FAKE_H
#include <pthread.h>
#include <poll.h>
#include <signal.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include "platform/store/store_wire.h"
#include "platform/bus/sys.h"   /* ub_bus_mono_ms: the bus's own clock */
#include "features/subtitles/model/style_wire.h"
enum { EF_OK=0, EF_BUSY, EF_REFUSE, EF_DONE_NOT_SAVED, EF_DONE_APPLIED_ONLY };
#define EF_LOG 64u
struct ef_shared {
 pthread_mutex_t m;
 struct ub_bdplay_hint hint;int hint_mode;
 int stage_mode,commit_mode,get_mode;   /* EF_OK, EF_BUSY (busy 20 ms), EF_REFUSE (R_DELTA); COMMIT: EF_OK defers, EF_DONE_* answers at admission */
 int get_have,get_current;uint32_t get_enc;unsigned gets,get_answers;unsigned char get_key[32];
 unsigned stages,enc_stages,commits,seq_bad,incarnations;uint32_t last_seq[4];
 struct ub_submem_delta stage_log[EF_LOG];uint16_t stage_urgency[EF_LOG];
 struct ub_enc_delta enc_log[EF_LOG];
 struct ub_submem_delta commit_last;
 int commit_pending,settle_req;int32_t settle_result,settle_detail,settle_value;
 unsigned greens;struct ub_style_green green_last;int green_pending,green_settle_req;int32_t green_result,green_detail,green_value;
 /* the STYLE topic: a snapshot published when the test asks (style_req), its look a blob of this engage
  * (none when style_n is 0); style_gone: the blob is dropped before the snapshot goes (a superseded snapshot's file) */
 int style_req,style_gone,style_unknown;uint32_t style_n,style_published;int16_t style_fp,style_pos;char style_look[4096];
};
static struct ef_shared *ef;
static pid_t ef_pid;
static void (*ef_on_birth)(void);
static struct ub_bus_server ef_srv;
static struct ub_bus_ref ef_ref,ef_green_ref;   /* the deferred COMMIT's and GREEN's refs, in the engage process */
static struct ub_style_topic ef_style;            /* the STYLE snapshot this engage publishes (engage process) */
static int ef_style_gone_last;                    /* its look's blob was dropped already */
static uint16_t ef_render(void *user,uint16_t topic,uint32_t *rev,uint8_t *body,uint16_t cap){
 (void)user;(void)rev;
 if(topic!=UB_STYLE_TOPIC||cap<UB_STYLE_TOPIC_BYTES)return 0;
 ub_style_topic_put(body,&ef_style);return UB_STYLE_TOPIC_BYTES;
}
static const struct ub_bus_topic ef_topics[UB_ENGAGE_TOPIC_COUNT]={
 {UB_BUS_TOPIC_RECEIPT,0,0,0},{UB_SYS_TOPIC,0,0,0},{UB_STORE_TOPIC_STATE,0,0,0},
 {UB_STYLE_TOPIC,0,UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY),ef_render},
};
/* the test's STYLE snapshot: the next generation of this incarnation, its look put as a blob (the previous one
 * dropped once replaced), then published */
static void ef_style_publish(void){
 struct ub_bus_blob_ref old=ef_style.look,ref;
 memset(&ref,0,sizeof ref);
 if(ef->style_n&&ub_bus_blob_put(ef->style_look,ef->style_n,&ref))return;
 if(ef->style_gone&&ef->style_n)ub_bus_blob_drop(&ref);   /* gone before bdplay reads it */
 ef_style.epoch=0xe0000000u|ef->incarnations;ef_style.generation++;ef_style.font_percent=ef->style_fp;ef_style.position=ef->style_pos;ef_style.look=ref;
 ef_style.known=ef->style_unknown?0:1;   /* bit0: the look was read (style_unknown: a new engage before its view) */
 if(!ub_bus_blob_none(&old)&&!ef_style_gone_last)ub_bus_blob_drop(&old);
 ef_style_gone_last=ef->style_gone&&ef->style_n;
 ef->style_published=ef_style.generation;
 ub_bus_publish(&ef_srv,UB_STYLE_TOPIC);
}
static void ef_lock(void){if(pthread_mutex_lock(&ef->m)==EOWNERDEAD)pthread_mutex_consistent(&ef->m);}
static void ef_unlock(void){pthread_mutex_unlock(&ef->m);}
#define EF_BD UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY)
static const struct ub_bus_op ef_ops[]={
 {UB_SYS_BDPLAY_HINT,UB_BUS_K_QUERY,0,UB_BDPLAY_HINT_REQ_BYTES,UB_BDPLAY_HINT_REQ_BYTES,EF_BD|UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL),0},
 {UB_STORE_OP_COMMIT_SUBMEM,UB_BUS_K_MUTATE,UB_STORE_FAMILY_S1,UB_STORE_COMMIT_HDR,UB_BUS_MUTATE_BODY_MAX,EF_BD,UB_STORE_COMMIT_DEFER_MAX_MS},
 {UB_STORE_OP_STAGE_SUBMEM,UB_BUS_K_MUTATE,0,UB_STORE_COMMIT_HDR,UB_BUS_MUTATE_BODY_MAX,EF_BD,0},
 {UB_STORE_OP_STAGE_ENC,UB_BUS_K_MUTATE,0,UB_STORE_COMMIT_HDR,UB_BUS_MUTATE_BODY_MAX,EF_BD,0},
 {UB_STORE_OP_GET,UB_BUS_K_QUERY,0,UB_STORE_GET_HDR,UB_BUS_QUERY_BODY_MAX,EF_BD,0},
 {UB_STYLE_GREEN_COMMIT,UB_BUS_K_MUTATE,UB_STYLE_FAMILY_G,UB_STYLE_GREEN_BYTES,UB_STYLE_GREEN_BYTES,EF_BD,UB_STYLE_GREEN_DEFER_MS},
};
static int ef_open(void){
 struct ub_bus_server_cfg cfg;memset(&cfg,0,sizeof cfg);
 cfg.service=UB_BUS_SVC_ENGAGE;cfg.role=UB_BUS_ROLE_ENGAGE;cfg.sessions_max=4;cfg.ops=ef_ops;cfg.op_count=sizeof ef_ops/sizeof *ef_ops;
 cfg.topics=ef_topics;cfg.topic_count=UB_ENGAGE_TOPIC_COUNT;
 return ub_bus_server_open(&ef_srv,&cfg);
}
/* the durable seq strictly above the last one of its domain in this incarnation */
static void ef_seq(uint32_t domain,uint32_t seq){if(domain<4){if(seq<=ef->last_seq[domain])ef->seq_bad++;ef->last_seq[domain]=seq;}}
static void ef_request(struct ub_bus_call *c){
 uint16_t len=0,op=ub_bus_call_op(c)->op;const uint8_t *b=ub_bus_call_body(c,&len);struct ub_store_commit_hdr h;
 ef_lock();
 if(op==UB_SYS_BDPLAY_HINT){
  struct ub_bdplay_hint_req q;struct ub_bdplay_hint hh=ef->hint;uint8_t out[UB_BDPLAY_HINT_BYTES];int mode=ef->hint_mode;
  ef_unlock();
  if(ub_bdplay_hint_req_get(b,len,&q)){(void)ub_bus_answer(c,UB_BUS_E_LENGTH,0,0,0);return;}
  if(mode==EF_BUSY){(void)ub_bus_busy(c,20);return;}
  hh.life_gen=q.life_gen;ub_bdplay_hint_put(out,&hh);(void)ub_bus_answer(c,UB_BUS_OK,0,out,sizeof out);return;
 }
 if(op==UB_STYLE_GREEN_COMMIT){
  struct ub_style_green g;
  if(ub_style_green_get(b,len,&g)){ef_unlock();(void)ub_bus_refuse(c,UB_SYS_R_VALUE);return;}
  if(!ub_bus_defer(c,UB_STYLE_GREEN_DEFER_MS,&ef_green_ref)){ef->greens++;ef->green_last=g;ef->green_pending=1;}
  ef_unlock();return;
 }
 if(op==UB_STORE_OP_GET){
  struct ub_store_get_hdr q;uint8_t out[UB_STORE_ANSWER_HDR+4];struct ub_store_answer_hdr a;int mode=ef->get_mode,have=ef->get_have,cur=ef->get_current;uint32_t enc=ef->get_enc;
  ef->gets++;if(len==UB_STORE_GET_HDR+32u)memcpy(ef->get_key,b+UB_STORE_GET_HDR,32);
  ef_unlock();
  if(ub_store_get_hdr_get(b,len,&q)||q.domain!=UB_STORE_D_ENCODINGS||q.key_len!=32){(void)ub_bus_answer(c,UB_BUS_E_LENGTH,0,0,0);return;}
  if(mode==EF_BUSY){(void)ub_bus_busy(c,20);return;}
  ef_lock();ef->get_answers++;ef_unlock();
  memset(&a,0,sizeof a);a.value_len=(uint16_t)(have?4:0);ub_store_answer_hdr_put(out,&a);if(have)ub_bus_put32(out+UB_STORE_ANSWER_HDR,enc);
  (void)ub_bus_answer(c,cur?UB_STORE_V_CURRENT:UB_STORE_V_NOT_CURRENT,0,out,(uint16_t)(UB_STORE_ANSWER_HDR+(have?4:0)));return;
 }
 if(ub_store_commit_hdr_get(b,len,op==UB_STORE_OP_STAGE_ENC?UB_STORE_D_ENCODINGS:UB_STORE_D_SUBMEM,&h)){ef_unlock();(void)ub_bus_refuse(c,UB_STORE_R_HEADER);return;}
 if(op==UB_STORE_OP_STAGE_ENC){
  struct ub_enc_delta d;int mode=ef->stage_mode;
  if(ub_enc_delta_get(b+UB_STORE_COMMIT_HDR,h.delta_len,&d)){ef_unlock();(void)ub_bus_refuse(c,UB_STORE_R_DELTA);return;}
  if(mode==EF_BUSY){ef_unlock();(void)ub_bus_busy(c,20);return;}
  if(mode==EF_REFUSE){ef_unlock();(void)ub_bus_refuse(c,UB_STORE_R_DELTA);return;}
  if(!ub_bus_done(c,UB_BUS_OK,0,0)){ef_seq(UB_STORE_D_ENCODINGS,h.id.seq);ef->enc_log[ef->enc_stages++%EF_LOG]=d;}
  ef_unlock();return;
 }
 {struct ub_submem_delta d;int mode=op==UB_STORE_OP_COMMIT_SUBMEM?ef->commit_mode:ef->stage_mode;
  if(ub_submem_delta_get(b+UB_STORE_COMMIT_HDR,h.delta_len,&d)){ef_unlock();(void)ub_bus_refuse(c,UB_STORE_R_DELTA);return;}
  if(mode==EF_BUSY){ef_unlock();(void)ub_bus_busy(c,20);return;}
  if(mode==EF_REFUSE){ef_unlock();(void)ub_bus_refuse(c,UB_STORE_R_DELTA);return;}
  if(op==UB_STORE_OP_STAGE_SUBMEM){
   if(!ub_bus_done(c,UB_BUS_OK,0,0)){ef_seq(UB_STORE_D_SUBMEM,h.id.seq);ef->stage_urgency[ef->stages%EF_LOG]=h.urgency;ef->stage_log[ef->stages++%EF_LOG]=d;}
  }else if(mode==EF_DONE_NOT_SAVED||mode==EF_DONE_APPLIED_ONLY){
   uint8_t r[UB_STORE_DONE_BODY];ub_bus_put32(r,mode==EF_DONE_APPLIED_ONLY?UB_STORE_W_GATE:UB_STORE_W_NO_MEDIA);
   if(!ub_bus_done(c,mode==EF_DONE_APPLIED_ONLY?UB_STORE_APPLIED_ONLY:UB_STORE_NOT_SAVED,r,sizeof r)){ef_seq(UB_STORE_D_SUBMEM,h.id.seq);ef->commits++;ef->commit_last=d;}
  }else if(!ub_bus_defer(c,UB_STORE_COMMIT_DEFER_MAX_MS,&ef_ref)){
   ef_seq(UB_STORE_D_SUBMEM,h.id.seq);ef->commits++;ef->commit_last=d;ef->commit_pending=1;
  }
 }
 ef_unlock();
}
/* the engage process: its own loop until killed */
static void ef_main(void){
 if(ef_on_birth)ef_on_birth();
 if(ef_open())_exit(2);
 for(;;){
  struct ub_bus_watch w[UB_BUS_WATCH_MAX];struct pollfd p[UB_BUS_WATCH_MAX];struct ub_bus_server_event ev;unsigned n,i;uint64_t dl,now;int timeout=10;
  ef_lock();
  if(ef->settle_req&&ef->commit_pending){(void)ub_bus_settle(&ef_srv,&ef_ref,UB_BUS_O_APPLIED,ef->settle_result,ef->settle_detail,ef->settle_value);ef->commit_pending=0;}
  ef->settle_req=0;
  if(ef->green_settle_req&&ef->green_pending){(void)ub_bus_settle(&ef_srv,&ef_green_ref,UB_BUS_O_APPLIED,ef->green_result,ef->green_detail,ef->green_value);ef->green_pending=0;}
  ef->green_settle_req=0;
  if(ef->style_req){ef->style_req=0;ef_style_publish();}
  ef_unlock();
  n=ub_bus_server_watch(&ef_srv,w,UB_BUS_WATCH_MAX);
  for(i=0;i<n;i++)p[i]=(struct pollfd){w[i].fd,w[i].events,0};
  dl=ub_bus_server_deadline(&ef_srv);now=ub_bus_mono_ms();
  if(dl!=UINT64_MAX&&dl<=now+10u)timeout=dl>now?(int)(dl-now):0;
  (void)poll(p,n,timeout);
  for(i=0;i<n;i++)if(p[i].revents)ub_bus_server_dispatch(&ef_srv,p[i].fd,p[i].revents);
  if(ub_bus_server_deadline(&ef_srv)<=ub_bus_mono_ms())ub_bus_server_tick(&ef_srv);
  while(ub_bus_server_next(&ef_srv,&ev))if(ev.kind==UB_BUS_SEV_REQUEST)ef_request(ev.call);
 }
}
static void ef_spawn(void){
 pid_t pid=fork();
 if(!pid){prctl(PR_SET_PDEATHSIG,SIGKILL);ef_main();_exit(0);}
 ef_pid=pid;
}
static void ef_init(void){
 pthread_mutexattr_t a;
 if(ef)return;
 ef=mmap(0,sizeof *ef,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
 if(ef==MAP_FAILED){perror("engage fake");_exit(2);}
 memset(ef,0,sizeof *ef);
 pthread_mutexattr_init(&a);pthread_mutexattr_setpshared(&a,PTHREAD_PROCESS_SHARED);pthread_mutexattr_setrobust(&a,PTHREAD_MUTEX_ROBUST);
 pthread_mutex_init(&ef->m,&a);
}
static void ef_start(const struct ub_bdplay_hint *h){ef_init();ef_lock();if(h)ef->hint=*h;ef_unlock();ef_spawn();}
static void ef_end(void){if(ef_pid>0){kill(ef_pid,SIGKILL);(void)waitpid(ef_pid,0,0);ef_pid=0;}}
/* a new engage incarnation: this one killed (its sessions gone, a deferred COMMIT with it), a new process */
static void ef_restart(void){
 ef_end();
 ef_lock();memset(ef->last_seq,0,sizeof ef->last_seq);ef->commit_pending=0;ef->settle_req=0;ef->incarnations++;ef_unlock();
 ef_spawn();
}
static void ef_mode(int *slot,int mode){ef_lock();*slot=mode;ef_unlock();}
/* the store's receipt of the deferred COMMIT: settled by the engage process at its next turn */
static void ef_settle(int32_t saved,int32_t reason,int32_t media_gen){
 ef_lock();ef->settle_req=1;ef->settle_result=saved;ef->settle_detail=reason;ef->settle_value=media_gen;ef_unlock();
}
/* engage's receipt of the deferred GREEN */
static void ef_green_settle(int32_t saved,int32_t reason,int32_t media_gen){
 ef_lock();ef->green_settle_req=1;ef->green_result=saved;ef->green_detail=reason;ef->green_value=media_gen;ef_unlock();
}
static int ef_green_pending(void){int r;ef_lock();r=ef->green_pending;ef_unlock();return r;}
static unsigned ef_count(const unsigned *v){unsigned n;ef_lock();n=*v;ef_unlock();return n;}
static int ef_pending(void){int r;ef_lock();r=ef->commit_pending;ef_unlock();return r;}
/* a STYLE snapshot with this look (0: none), Classic's pair; gone: its blob removed before bdplay can read it. The
 * generation it gets, once the engage process published it */
static uint32_t ef_style_set(const char *look,int fp,int pos,int gone){
 uint32_t before,g;
 ef_lock();before=ef->style_published;ef->style_n=look?(uint32_t)strlen(look):0;if(look)memcpy(ef->style_look,look,ef->style_n);
 ef->style_fp=(int16_t)fp;ef->style_pos=(int16_t)pos;ef->style_gone=gone;ef->style_req=1;ef_unlock();
 for(int i=0;i<400;i++){ef_lock();g=ef->style_published;ef_unlock();if(g!=before)return g;usleep(5000);}
 return 0;
}
#endif
