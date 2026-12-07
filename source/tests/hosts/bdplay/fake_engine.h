/* A test engine behind backend.c's struct sub_engine (one engine
 * model): with fe_use() every file goes to it
 * (ub_test_engine), and its probe, start, clock and outcome are the test's. It
 * binds nothing to the presenter (no source operations); whether it would be
 * shown is the controller's display intent for it (fe_shown). Included after
 * backend.c. */
#ifndef UB_TEST_FAKE_ENGINE_H
#define UB_TEST_FAKE_ENGINE_H
#include <string.h>
#include <stdio.h>
static struct {
 int probe_rc,start_rc;               /* what the next probe / start answers */
 int want;                            /* a session runs */
 unsigned level,level_calls;
 uint32_t session,sync_gen;int32_t sync_ms;int sync_calls;
 int failed,fail_code,line_ready;     /* this session's outcome (ub_engine_now) */
 int ready_at_start;uint32_t cues;    /* a start reads its file at once (ready), with cues */
 uint32_t lost;                       /* what of the file will not show (UB_LOST_*), reported once ready */
 int content_set;uint32_t content,usable;   /* the file's content; else TEXT's: usable = cues,
                                             * EMPTY without one, COMPLETE with */
 int ready;
 int probes,starts,stops;
 char path[1024],stopped_why[64];
 int32_t attrs[5];int attrs_calls;
 uint64_t ticks;int clock_calls,coarse_calls,precise;uint32_t clock_session;
 uint32_t line_seq;int line_dir;int64_t line_anchor;int line_answer_ready;struct ub_line_ans line_ans;
 void (*on_start)(const char *path);  /* the test's check at every start */
 void (*on_probe)(const char *path);  /* ... at every probe (the controller's gate is free then) */
 void (*on_now)(void);                /* ... once, at the next snapshot (then cleared) */
 const char *refuse;                  /* a path containing this cannot be read (probe -2) */
 unsigned char key[32];               /* the current file's key (the encoding choice) */
 uint32_t enc_ticket,enc_chosen,enc_flags,enc_cancelled,enc_play_gen;int enc_calls,enc_outcome,enc_done_at_cancel;   /* the choice: its ticket, its outcome (0 pending) */
 void (*on_outcome)(void);             /* ... once, at the next read of the choice's outcome (then cleared) */
 void (*on_stop)(void);                /* ... once, at the next stop (then cleared) */
 int file_keys;int key_calls;          /* file_key gives key when set */
 int presets;const unsigned char *preset_key_ptr;unsigned char preset_key[32];int preset_have;uint32_t preset_enc;   /* the last enc_preset */
 uint32_t start_enc;int start_have;     /* what the session the last start began took (its preset) */
} fe;
static int fe_probe(const char *p){fe.probes++;if(fe.on_probe)fe.on_probe(p);if(fe.refuse&&strstr(p,fe.refuse))return -2;return fe.probe_rc;}
static int fe_start(const char *p,unsigned level,int32_t sync_ms,const int32_t a[5]){
 fe.starts++;fe.start_have=fe.preset_have;fe.start_enc=fe.preset_enc;fe.preset_have=0;fe.preset_enc=0;
 if(fe.on_start)fe.on_start(p);
 if(fe.start_rc)return fe.start_rc;
 fe.session++;fe.want=1;fe.level=level;fe.sync_ms=sync_ms;fe.failed=fe.fail_code=0;
 fe.ready=fe.ready_at_start;
 snprintf(fe.path,sizeof fe.path,"%s",p);
 if(a)memcpy(fe.attrs,a,sizeof fe.attrs);
 return 0;
}
static void fe_stop(const char *why){if(fe.on_stop){void (*f)(void)=fe.on_stop;fe.on_stop=0;f();}fe.stops++;fe.want=0;snprintf(fe.stopped_why,sizeof fe.stopped_why,"%s",why);}
/* the controller's display intent for the running engine (backend.c own_display_on; the engines' display
 * flag before the one presenter) */
static int fe_shown(void){return fe.want&&own_display_on();}
static unsigned fe_level(void){return fe.level;}
static void fe_set_level(unsigned l){fe.level=l;fe.level_calls++;}
static void fe_clock(uint64_t t,uint64_t s,int precise,uint32_t session){(void)s;fe.ticks=t;fe.precise=precise;fe.clock_calls++;fe.clock_session=session;}
static void fe_clock_coarse(uint64_t t,uint64_t s,uint32_t session){(void)s;fe.ticks=t;fe.coarse_calls++;fe.clock_session=session;}
static void fe_set_sync_ms(int64_t ms){if(fe.sync_ms!=(int32_t)ms){fe.sync_ms=(int32_t)ms;fe.sync_gen++;}fe.sync_calls++;}
static void fe_set_attrs(const int32_t *rec){fe.attrs_calls++;for(int i=1;i<5;i++)if(ub_attr_carries(rec,i))fe.attrs[i]=rec[i];}
static void fe_now(struct ub_engine_now *n){
 if(fe.on_now){void (*f)(void)=fe.on_now;fe.on_now=0;f();}
 memset(n,0,sizeof *n);
 n->session=fe.session;n->sync_gen=fe.sync_gen;n->sync_ms=fe.sync_ms;n->active=fe.want;n->owned=1;
 n->line_ready=fe.want&&fe.line_ready;n->failed=fe.want&&fe.failed;
 n->ready=fe.want&&fe.ready;n->cues=n->ready?fe.cues:0;n->fail_code=n->failed?fe.fail_code:UB_ENGINE_FAIL_NONE;
 n->usable=!n->ready?0:fe.content_set?fe.usable:fe.cues;
 n->content=!n->ready?UB_CONTENT_UNKNOWN:fe.content_set?fe.content:fe.cues?UB_CONTENT_COMPLETE:UB_CONTENT_EMPTY;
 n->lost=n->ready?fe.lost:0;
}
static void fe_line_ask(uint32_t seq,int dir,int32_t k,int64_t anchor){(void)k;fe.line_seq=seq;fe.line_dir=dir;fe.line_anchor=anchor;}
static int fe_line_answer(uint32_t seq,struct ub_line_ans *out){
 if(!fe.line_answer_ready||seq!=fe.line_seq)return 0;
 *out=fe.line_ans;out->seq=seq;return 1;
}
static int fe_choose(const unsigned char key[32],uint32_t enc,uint32_t flags,uint32_t session,uint32_t play_gen,uint32_t *ticket){
 (void)session;fe.enc_play_gen=play_gen;
 fe.enc_calls++;
 if(!fe.want||memcmp(key,fe.key,32))return -1;
 fe.enc_chosen=enc;fe.enc_flags=flags;*ticket=++fe.enc_ticket;
 fe.enc_outcome=flags&UB_ENC_SET_ASKED&&!enc?1:0;   /* "Not now": Auto kept, nothing read again */
 return 0;
}
static int fe_choice_outcome(uint32_t ticket){
 if(fe.on_outcome){void (*f)(void)=fe.on_outcome;fe.on_outcome=0;f();}
 return ticket==fe.enc_ticket&&fe.want?fe.enc_outcome:-2;
}
/* as TEXT's: a cancel ends a choice still pending (GONE), never one already installed or refused */
/* enc_done_at_cancel: the re-read finishes (APPLIED) just before the cancel reaches it */
static void fe_choice_cancel(uint32_t ticket){if(ticket==fe.enc_ticket){fe.enc_cancelled=ticket;if(fe.enc_done_at_cancel&&!fe.enc_outcome)fe.enc_outcome=1;if(!fe.enc_outcome)fe.enc_outcome=-2;}}
static int fe_file_key(const char *p,unsigned char key[32]){(void)p;fe.key_calls++;if(!fe.file_keys)return -1;memcpy(key,fe.key,32);return 0;}
static void fe_enc_preset(const unsigned char *key,int have,uint32_t enc){
 fe.presets++;fe.preset_key_ptr=key;if(key)memcpy(fe.preset_key,key,32);fe.preset_have=key&&have;fe.preset_enc=key&&have?enc:0;
}
static const struct sub_engine fake_engine={UB_RECOVER_TEXT,"fake",fe_probe,fe_start,fe_stop,
 fe_level,fe_set_level,fe_clock,fe_clock_coarse,fe_set_sync_ms,fe_set_attrs,fe_now,fe_line_ask,fe_line_answer,0,
 fe_choose,fe_choice_outcome,fe_choice_cancel,0,0,0,0,0,fe_file_key,fe_enc_preset};
static void fe_use(void){memset(&fe,0,sizeof fe);fe.ready_at_start=1;fe.cues=1;fe.level=255;ub_test_engine=&fake_engine;}
#endif
