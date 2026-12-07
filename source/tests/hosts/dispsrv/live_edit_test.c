/* apl_dispsrv's live-edit owner (features/subtitles/ui/live_edit.c) through the menu payload's
 * real code over the link without a bus (sub_link_fake.h: the link's own state and decode paths, every op the owner
 * sends caught, every ticket's outcome given as the bus reports it). With Helper's modules, host only.
 *
 *   R*  the reducer, one row per (op, bus state, result) of the evidence table: what ends the record, what keeps it,
 *       what bdplay is known to hold (conf: an OK previews first when not), what is logged, what an OK is answered
 *   N*  one test per transition the explorer's counterexamples name: a link that drops and resumes, a STATUS that does
 *       not decode, the LINE's receipts, COMMIT without STATUS, the admitted value, the CANCEL exception and its cap,
 *       a link refused, a scoped end, BEGIN held, teardown during each op, a local send refusal, STATUS never ending
 *       the record, a new engine; and the link's STATUS counter and its one log line per engine
 * Interleavings are steps of the fake link (no sleeps). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
static uint32_t seconds=100;
static int test_clock(clockid_t id,struct timespec *out){assert(id==CLOCK_MONOTONIC);out->tv_sec=seconds;out->tv_nsec=0;return 0;}
#define clock_gettime test_clock
#include "tests/hosts/dispsrv/menu_payload.h"
const char *gettext_ppro2(unsigned int id){return id==0xb03u?"On":id==0xb02u?"Off":"";}
#undef clock_gettime
#include "tests/hosts/dispsrv/slot_test.h"
#include "tests/hosts/dispsrv/sub_link_fake.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#define VOID(name,args) void name args {}
#define TYPE(name) GType name(void){return 1;}
#define NEW(name) Widget name(void){return 0;}
NEW(CTK_window_new) NEW(CTK_fixed_new)
NEW(CTK_progressbar_new) TYPE(gtk_progress_get_type)
VOID(gtk_progress_configure,(Widget w,float value,float min,float max))
Widget CTK_label_new(const char *text){return 0;}
Widget CTK_stock_button_new(int style,const char *text){return 0;}
TYPE(CTK_window_get_type) TYPE(CTK_fixed_get_type) TYPE(CTK_button_get_type) TYPE(CTK_imagebutton_get_type)
TYPE(gtk_container_get_type) TYPE(gtk_fixed_get_type) TYPE(gtk_label_get_type)
Widget gtk_type_check_object_cast(Widget w,GType type){return w;}
VOID(gtk_widget_set_name,(Widget w,const char *name))
VOID(gtk_widget_show,(Widget w)) VOID(gtk_widget_hide,(Widget w))
VOID(gtk_widget_set_usize,(Widget w,int width,int height)) VOID(gtk_widget_set_uposition,(Widget w,int x,int y))
VOID(gtk_widget_set_state,(Widget w,int state)) VOID(gtk_widget_set_sensitive,(Widget w,int enabled)) VOID(gtk_widget_destroy,(Widget w))
VOID(gtk_container_add,(Widget w,Widget child)) VOID(gtk_fixed_put,(Widget w,Widget child,int x,int y))
VOID(gtk_label_set_text,(Widget w,const char *text)) VOID(gtk_label_set_justify,(Widget w,int alignment))
VOID(CTK_window_set_layer,(Widget w,int layer)) VOID(CTK_fixed_set_shape,(Widget w,int shape)) VOID(CTK_fixed_set_alpha,(Widget w,int alpha))
VOID(CTK_button_set_text,(Widget w,const char *text)) VOID(CTK_button_set_shape,(Widget w,int shape))
VOID(CTK_imagebutton_set_bgpixmap,(Widget w,int state,const char *path))
Widget CTK_text_button_new(const char *text){return 0;}
Widget CTK_pixmap_new(int kind,const char *path){return 0;} TYPE(CTK_pixmap_get_type) VOID(CTK_pixmap_set,(Widget w,const char *path))
Widget CTK_vscrollbar_new(void *adjustment){return 0;} void *gtk_adjustment_new(float v,float lo,float hi,float step,float page,float size){return 0;}
void gtk_adjustment_set_value(void *adjustment,float v){(void)adjustment;(void)v;}
TYPE(gtk_range_get_type) VOID(gtk_range_set_adjustment,(Widget w,void *adjustment)) VOID(gtk_fixed_move,(Widget w,Widget child,int x,int y))
TYPE(gtk_misc_get_type) VOID(gtk_misc_set_alignment,(Widget w,float x,float y))
unsigned int g_timeout_add(unsigned int interval,int (*fn)(void *),void *arg){return 1;}
unsigned int gtk_signal_connect(Widget w,const char *name,void (*fn)(Widget,void *),void *arg){return 1;}
#pragma GCC diagnostic pop

/* the RAM log's lines this process wrote (platform/log/line.c's seam between its open and its write) */
extern void (*ub_log_test_stall)(const char *bytes,size_t len);
static char logbuf[16384];static unsigned logs;static size_t logn;
static void log_take(const char *b,size_t n){logs++;if(logn+n<sizeof logbuf){memcpy(logbuf+logn,b,n);logn+=n;logbuf[logn]=0;}}
static int logged(const char *what){return strstr(logbuf,what)!=0;}
/* a line of the stated exception or a defect (not the begin and end lines every edit writes) */
static int defect_logged(void){return logged(" refused ")||logged("receipt outcome");}
static void log_clear(void){logs=0;logn=0;logbuf[0]=0;}

/* an engine up (playback gen) with a subtitle (ACTIVE, LINES) and brightness, the owner without a record */
static void up(uint32_t gen){
 memset(&m,0,sizeof m);fl_reset();fl_up(gen);
 fl_status()->flags=UB_SUB_F_ACTIVE|UB_SUB_F_ENABLED|UB_SUB_F_BRIGHT_KNOWN|UB_SUB_F_BRIGHT_AVAIL|UB_SUB_F_SYNC_LINES;
 fl_status()->sync_ms=100;fl_status()->brightness_percent=60;
 log_clear();
}
static struct ub_edit_q Q(uint32_t id){struct ub_edit_q q;(void)ub_edit_query(id,&q);return q;}
static uint16_t out_op(void){return le.r.out_op;}
static uint32_t out_ticket(void){return le.r.out_ticket;}
/* a BEGIN of param admitted at value: the edit owned, nothing out */
static uint32_t admit(uint32_t param,int32_t value){
 uint32_t id=ub_edit_begin(param);struct sub_ticket t;
 assert(id&&fl_last.op==UB_SUB_EDIT_BEGIN&&out_op()==UB_SUB_EDIT_BEGIN);
 {struct ub_sub_edit e=fl_edit();assert(e.edit==id&&e.param==param&&e.play_gen==fl_status()->play_gen);}
 fl_done_val(fl_last.ticket,value);assert(sub_link_ticket(fl_last.ticket,&t)&&t.value==value);
 live_edit_pump();assert(Q(id).state==UB_EDIT_S_OWNED&&!out_op()&&Q(id).value==value);
 return id;
}
static unsigned cases;

/* ---- R: the evidence table ---- */
enum { OWN = 0, ENDS = 1, OUT = 2, OWED = 3 };   /* the record afterwards: owned; over; the op still out; CANCEL again */
struct row {
 const char *name; uint32_t param; uint16_t op;
 uint8_t state, outcome; int32_t result, detail, value;
 int after, end, conf, log, refused;   /* conf: -1 not checked */
};
#define S_ UB_LIVE_SYNC
#define G_ UB_LIVE_BRIGHTNESS
#define B UB_SUB_EDIT_BEGIN
#define P UB_SUB_EDIT_PREVIEW
#define L UB_SUB_EDIT_LINE
#define C UB_SUB_EDIT_COMMIT
#define X UB_SUB_EDIT_CANCEL
#define M(s) UB_BUS_M_##s
#define O(s) UB_BUS_O_##s
#define E(s) UB_EDIT_END_##s
static const struct row rows[]={
 /* BEGIN (give-up 5000 ms) */
 {"edit_owner_begin_done_sync",S_,B,M(DONE),0,0,0,250,OWN,0,1,0,0},
 {"edit_owner_begin_done_green",G_,B,M(DONE),0,0,0,37,OWN,0,0,0,0},
 {"edit_owner_begin_refused_playback",S_,B,M(REFUSED),0,UB_SUB_E_PLAYBACK,0,0,ENDS,E(LOST),-1,0,0},
 {"edit_owner_begin_refused_no_engine",G_,B,M(REFUSED),0,UB_NO_ENGINE,0,0,ENDS,E(LOST),-1,0,0},
 {"edit_owner_begin_refused_bad_path",S_,B,M(REFUSED),0,UB_BAD_PATH,0,0,ENDS,E(LOST),-1,1,0},
 {"edit_owner_begin_refused_negative",S_,B,M(REFUSED),0,-5,0,0,ENDS,E(LOST),-1,1,0},
 {"edit_owner_begin_abandoned",S_,B,M(ABANDONED),0,0,0,0,ENDS,E(RETRY),-1,0,0},
 {"edit_owner_begin_lost",S_,B,M(LOST),0,0,0,0,OWED,E(LOST),0,0,0},
 /* PREVIEW (give-up 2000 ms) */
 {"edit_owner_preview_done",S_,P,M(DONE),0,0,0,0,OWN,0,1,0,0},
 {"edit_owner_preview_refused_stale",S_,P,M(REFUSED),0,UB_STALE,0,0,ENDS,E(LOST),-1,0,0},
 {"edit_owner_preview_refused_playback",G_,P,M(REFUSED),0,UB_SUB_E_PLAYBACK,0,0,ENDS,E(LOST),-1,0,0},
 {"edit_owner_preview_refused_no_engine",G_,P,M(REFUSED),0,UB_NO_ENGINE,0,0,OWN,0,0,0,0},
 {"edit_owner_preview_refused_bad_path",S_,P,M(REFUSED),0,UB_BAD_PATH,0,0,OWN,0,0,1,0},
 {"edit_owner_preview_refused_negative",S_,P,M(REFUSED),0,-7,0,0,OWN,0,0,1,0},
 {"edit_owner_preview_abandoned",S_,P,M(ABANDONED),0,0,0,0,OWN,0,0,0,0},
 {"edit_owner_preview_coalesced",G_,P,M(COALESCED),0,0,0,0,OWN,0,0,0,0},
 {"edit_owner_preview_lost",S_,P,M(LOST),0,0,0,0,OWN,0,0,0,0},
 /* LINE (sync; give-up 2000 ms, defer 2500 ms) */
 {"edit_owner_line_refused_stale",S_,L,M(REFUSED),0,UB_STALE,0,0,ENDS,E(LOST),-1,0,0},
 {"edit_owner_line_refused_playback",S_,L,M(REFUSED),0,UB_SUB_E_PLAYBACK,0,0,ENDS,E(LOST),-1,0,0},
 {"edit_owner_line_refused_no_engine",S_,L,M(REFUSED),0,UB_NO_ENGINE,0,0,OWN,0,0,0,0},
 {"edit_owner_line_refused_bad_path",S_,L,M(REFUSED),0,UB_BAD_PATH,0,0,OWN,0,0,1,0},
 {"edit_owner_line_refused_negative",S_,L,M(REFUSED),0,-9,0,0,OWN,0,0,1,0},
 {"edit_owner_line_abandoned",S_,L,M(ABANDONED),0,0,0,0,OWN,0,0,0,0},
 {"edit_owner_line_deferred",S_,L,M(DEFERRED),0,0,0,0,OUT,0,-1,0,0},
 {"edit_owner_line_unknown",S_,L,M(UNKNOWN),0,0,0,0,OUT,0,-1,0,0},
 {"edit_owner_line_applied",S_,L,M(TERMINAL),O(APPLIED),UB_OK,0,2000,OWN,0,1,0,0},
 {"edit_owner_line_no_line_there",S_,L,M(TERMINAL),O(REFUSED),UB_OK,0,0,OWN,0,0,0,0},
 {"edit_owner_line_timeout_keeps",S_,L,M(TERMINAL),O(STALE),UB_STALE,0,0,OWN,0,0,0,0},
 {"edit_owner_line_aborted_keeps",S_,L,M(TERMINAL),O(ABORTED),UB_STALE,0,0,OWN,0,0,0,0},
 {"edit_owner_line_lost",S_,L,M(LOST),0,0,0,0,OWN,0,0,0,0},
 /* COMMIT (give-up 5000 ms, defer 30 s) */
 {"edit_owner_commit_deferred",S_,C,M(DEFERRED),0,0,0,0,OUT,0,-1,0,0},
 {"edit_owner_commit_applied_saved",S_,C,M(TERMINAL),O(APPLIED),UB_OK,UB_SYNC_SAVE_SAVED,0,ENDS,E(SAVED),-1,0,0},
 {"edit_owner_commit_applied_later",S_,C,M(TERMINAL),O(APPLIED),UB_OK,UB_SYNC_SAVE_LATER,0,ENDS,E(SAVED),-1,0,0},
 {"edit_owner_commit_applied_unknown",S_,C,M(TERMINAL),O(APPLIED),UB_OK,UB_SYNC_SAVE_UNKNOWN,0,ENDS,E(UNCONFIRMED),-1,0,0},
 {"edit_owner_commit_applied_not_saved",S_,C,M(TERMINAL),O(APPLIED),UB_OK,UB_SYNC_SAVE_NOT_SAVED,0,ENDS,E(NOT_SAVED),-1,0,0},
 {"edit_owner_commit_green_saved",G_,C,M(TERMINAL),O(APPLIED),UB_OK,UB_SUB_BRIGHT_SAVED,0,ENDS,E(SAVED),-1,0,0},
 {"edit_owner_commit_green_error",G_,C,M(TERMINAL),O(APPLIED),UB_OK,UB_SUB_BRIGHT_ERROR,0,ENDS,E(NOT_SAVED),-1,0,0},
 {"edit_owner_commit_green_unknown",G_,C,M(TERMINAL),O(APPLIED),UB_OK,UB_SUB_BRIGHT_UNKNOWN,0,ENDS,E(UNCONFIRMED),-1,0,0},
 {"edit_owner_commit_other_receipt_logs",S_,C,M(TERMINAL),O(REFUSED),UB_IO_ERROR,0,0,OWN,0,0,1,1},
 {"edit_owner_commit_playback_ends",S_,C,M(REFUSED),0,UB_SUB_E_PLAYBACK,0,0,ENDS,E(LOST),-1,0,0},
 {"edit_owner_commit_green_playback_ends",G_,C,M(REFUSED),0,UB_SUB_E_PLAYBACK,0,0,ENDS,E(LOST),-1,0,0},
 {"edit_owner_commit_stale_ends",S_,C,M(REFUSED),0,UB_STALE,0,0,ENDS,E(LOST),-1,0,0},
 {"edit_owner_commit_lag_keeps",S_,C,M(REFUSED),0,UB_SUB_E_LAG,0,0,OWN,0,0,0,1},
 {"edit_owner_commit_no_engine_keeps",G_,C,M(REFUSED),0,UB_NO_ENGINE,0,0,OWN,0,0,0,1},
 {"edit_owner_commit_io_error_keeps",G_,C,M(REFUSED),0,UB_IO_ERROR,0,0,OWN,0,0,0,1},
 {"edit_owner_commit_bad_path_logs",S_,C,M(REFUSED),0,UB_BAD_PATH,0,0,OWN,0,0,1,1},
 {"edit_owner_commit_abandoned_keeps",S_,C,M(ABANDONED),0,0,0,0,OWN,0,0,0,1},
 {"edit_owner_commit_lost_keeps",S_,C,M(LOST),0,0,0,0,OWN,0,0,0,1},
 /* CANCEL (give-up 2000 ms, sent only once the window ended the edit): DONE puts the value back (CANCELLED); an edit
  * that is not ours any more or a restore without an engine ends without that evidence (CLOSED) */
 {"edit_owner_cancel_done",S_,X,M(DONE),0,0,0,0,ENDS,E(CANCELLED),-1,0,0},
 {"edit_owner_cancel_stale",G_,X,M(REFUSED),0,UB_STALE,0,0,ENDS,E(CLOSED),-1,0,0},
 {"edit_owner_cancel_playback",S_,X,M(REFUSED),0,UB_SUB_E_PLAYBACK,0,0,ENDS,E(CLOSED),-1,0,0},
 {"edit_owner_cancel_no_engine",G_,X,M(REFUSED),0,UB_NO_ENGINE,0,0,ENDS,E(CLOSED),-1,0,0},
 {"edit_owner_cancel_bad_path_logs",S_,X,M(REFUSED),0,UB_BAD_PATH,0,0,ENDS,E(LOST),-1,1,0},
 {"edit_owner_cancel_negative_logs",G_,X,M(REFUSED),0,-3,0,0,ENDS,E(LOST),-1,1,0},
 {"edit_owner_cancel_refused_once_owed",G_,X,M(REFUSED),0,UB_IO_ERROR,0,0,OWED,0,-1,0,0},
 {"edit_owner_cancel_abandoned",S_,X,M(ABANDONED),0,0,0,0,OWED,0,-1,0,0},
 {"edit_owner_cancel_lost",S_,X,M(LOST),0,0,0,0,OWED,0,-1,0,0},
};
static void row_check(const struct row *w){
 uint32_t id,t;struct ub_edit_q q;unsigned before;
 up(5);
 if(w->op==UB_SUB_EDIT_BEGIN){id=ub_edit_begin(w->param);assert(id&&out_op()==UB_SUB_EDIT_BEGIN);}
 else{
  id=admit(w->param,w->param==UB_LIVE_SYNC?100:60);
  if(w->op==UB_SUB_EDIT_PREVIEW)assert(!ub_edit_set(id,w->param==UB_LIVE_SYNC?150:61));
  if(w->op==UB_SUB_EDIT_LINE)assert(!ub_edit_line(id,1));
  if(w->op==UB_SUB_EDIT_COMMIT){
   if(w->param==UB_LIVE_BRIGHTNESS){   /* GREEN's admitted level is not known to be one a percent names: previewed first */
    assert(!ub_edit_commit(id)&&out_op()==UB_SUB_EDIT_PREVIEW);fl_done(out_ticket());live_edit_pump();
   }else assert(!ub_edit_commit(id));
  }
  if(w->op==UB_SUB_EDIT_CANCEL)ub_edit_end(w->param,id);
 }
 assert(out_op()==w->op&&fl_last.op==w->op);
 if(w->op==UB_SUB_EDIT_LINE&&w->state==UB_BUS_M_TERMINAL)fl_deferred(out_ticket());   /* a LINE's receipt follows its DEFERRED */
 if(w->op==UB_SUB_EDIT_COMMIT&&w->state==UB_BUS_M_TERMINAL)fl_deferred(out_ticket());
 t=out_ticket();before=fl_sends;log_clear();
 if(w->op==UB_SUB_EDIT_BEGIN&&w->state==UB_BUS_M_DONE)fl_done_val(t,w->value);
 else fl_outcome(t,w->state,w->outcome,w->result,w->detail,w->value);
 live_edit_pump();q=Q(id);
 switch(w->after){
 case OWN:
  if(!(q.state==UB_EDIT_S_OWNED&&!out_op())){printf("%s: not owned (state %d end %d out 0x%x)\n",w->name,q.state,q.end,out_op());assert(0);}
  if(w->state==UB_BUS_M_DONE&&w->op==UB_SUB_EDIT_BEGIN)assert(q.value==w->value);
  if(w->op==UB_SUB_EDIT_LINE&&w->outcome==UB_BUS_O_APPLIED)assert(q.value==w->value);
  assert(fl_sends==before);   /* nothing goes by itself */
  break;
 case ENDS:
  if(!(q.state==UB_EDIT_S_ENDED&&q.end==w->end&&!le.r.id)){printf("%s: state %d end %d (want ended %d)\n",w->name,q.state,q.end,w->end);assert(0);}
  if(w->end==UB_EDIT_END_SAVED||w->end==UB_EDIT_END_NOT_SAVED||w->end==UB_EDIT_END_UNCONFIRMED)assert(q.detail==w->detail);
  assert(fl_sends==before&&!sub_link_ticket(t,&(struct sub_ticket){0}));   /* nothing sent; its ticket released */
  break;
 case OUT:
  assert(q.state==UB_EDIT_S_OWNED&&out_op()==w->op&&out_ticket()==t&&q.pending&&fl_sends==before);
  if(w->op==UB_SUB_EDIT_COMMIT)assert(q.saving);
  break;
 default:   /* OWED: the CANCEL goes (again) by itself */
  assert(le.r.id==id&&le.r.closing&&out_op()==UB_SUB_EDIT_CANCEL&&out_ticket()!=t&&fl_sends==before+1u);
  if(w->op==UB_SUB_EDIT_BEGIN)assert(q.state==UB_EDIT_S_ENDED&&q.end==UB_EDIT_END_LOST);   /* the window is told lost */
  else assert(q.state==UB_EDIT_S_CLOSING);
 }
 if(w->conf>=0&&le.r.id&&le.r.conf!=w->conf){printf("%s: conf %d, want %d\n",w->name,le.r.conf,w->conf);assert(0);}
 if(defect_logged()!=!!w->log){printf("%s: defect log %d, want %d:\n%s\n",w->name,defect_logged(),w->log,logbuf);assert(0);}
 if(w->after==OWN)assert(q.refused==w->refused);
 cases++;
}

/* ---- N: transitions and counterexamples ---- */
/* cur-resume-keep: the link to the same bdplay drops and resumes (no DETACHED there): the record stays, its wants wait
 * for the link, then go; the incarnation never moved */
static void edit_owner_resume_keeps(void){
 uint32_t id;
 up(5);id=admit(UB_LIVE_SYNC,100);fl_down();live_edit_pump();assert(Q(id).state==UB_EDIT_S_OWNED);
 {unsigned n=fl_sends;assert(!ub_edit_set(id,400)&&fl_sends==n&&Q(id).pending);}   /* nothing goes while down */
 assert(!sub_link_up()&&!sub_link_server()&&sub_link_incarnation()==1u);
 fl_resumed();live_edit_pump();assert(out_op()==UB_SUB_EDIT_PREVIEW&&fl_edit().value==400);fl_done(out_ticket());
 ub_edit_end(UB_LIVE_SYNC,id);assert(out_op()==UB_SUB_EDIT_CANCEL);fl_done(out_ticket());live_edit_pump();
 assert(Q(id).end==UB_EDIT_END_CANCELLED);
 /* GREEN the same */
 id=admit(UB_LIVE_BRIGHTNESS,60);fl_down();live_edit_pump();ub_edit_end(UB_LIVE_BRIGHTNESS,id);assert(!out_op()&&le.r.closing);
 fl_resumed();live_edit_pump();assert(out_op()==UB_SUB_EDIT_CANCEL);fl_done(out_ticket());live_edit_pump();assert(!le.r.id);
 printf("  edit_owner_resume_keeps passed\n");cases++;
}
/* a STATUS that does not decode on a READY link (have_status 0): nothing ends, the ops of the open edit go on (both
 * params); the Synchronization core still answers from the edit; a new BEGIN waits for a decoded STATUS */
static void edit_owner_status_undecodable(void){
 for(uint32_t param=0;param<2u;param++){
  uint32_t id;unsigned bad;struct ub_sync_state st;
  up(5);id=admit(param,param==UB_LIVE_SYNC?100:60);
  if(param==UB_LIVE_SYNC){le.sync_id=id;}
  bad=sub_link_status_bad();fl_status_undecodable();
  assert(sub_link_status_bad()==bad+1u&&!sub_link_up()&&!sub_link_status()&&sub_link_ready()&&sub_link_incarnation()==1u);
  live_edit_pump();assert(Q(id).state==UB_EDIT_S_OWNED);
  if(param==UB_LIVE_SYNC){assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&(st.caps&UB_SYNC_CAP_EDIT)&&st.ms==100&&!st.lost);le.sync_id=0;}
  assert(!ub_edit_set(id,param==UB_LIVE_SYNC?300:70)&&out_op()==UB_SUB_EDIT_PREVIEW);fl_done(out_ticket());live_edit_pump();
  ub_edit_end(param,id);assert(out_op()==UB_SUB_EDIT_CANCEL);   /* the CANCEL never waits for STATUS */
  assert(!ub_edit_begin(param^1u));   /* held: the record exists (and no STATUS for a new one) */
  fl_done(out_ticket());live_edit_pump();assert(!le.r.id&&Q(id).end==UB_EDIT_END_CANCELLED);
  assert(!ub_edit_begin(param));      /* no decoded STATUS: nothing to name the playback with */
  fl_status_arrives();assert(sub_link_up());
 }
 printf("  edit_owner_status_undecodable passed\n");cases++;
}
/* the link's side: an undecodable STATUS is counted and logged once per engine incarnation, a good one restores */
static void link_status_bad_logged_once(void){
 up(5);log_clear();
 fl_status_undecodable();fl_status_undecodable();assert(logs==1u&&logged("does not decode"));
 fl_status_arrives();assert(sub_link_up());
 fl_new_engine(5);fl_status_undecodable();assert(logs==2u&&!sub_link_up());
 printf("  link_status_bad_logged_once passed\n");cases++;
}
/* an OK while STATUS does not decode: the COMMIT goes with the owner's value (the admitted D), never STATUS's */
static void edit_owner_commit_without_status(void){
 uint32_t id;
 up(5);id=admit(UB_LIVE_SYNC,250);fl_status()->sync_ms=999;fl_status_undecodable();
 assert(!ub_edit_commit(id)&&out_op()==UB_SUB_EDIT_COMMIT&&fl_edit().value==250);
 fl_deferred(out_ticket());fl_receipt(out_ticket(),UB_BUS_O_APPLIED,UB_OK,UB_SYNC_SAVE_SAVED,250);live_edit_pump();
 assert(Q(id).end==UB_EDIT_END_SAVED&&Q(id).value==250);
 printf("  edit_owner_commit_without_status passed\n");cases++;
}
/* a new source between the STATUS the window read and the admission: the edit's value is the admitted one (BEGIN's
 * answer), so the first OK saves what bdplay holds, never STATUS's older D */
static void edit_owner_begin_adopts_admitted(void){
 uint32_t id;
 up(5);fl_status()->sync_ms=100;id=ub_edit_begin(UB_LIVE_SYNC);fl_done_val(out_ticket(),777);live_edit_pump();
 assert(Q(id).value==777&&le.r.conf);
 assert(!ub_edit_commit(id)&&out_op()==UB_SUB_EDIT_COMMIT&&fl_edit().value==777);
 /* a value set while BEGIN is out is kept over the admitted one, and previewed before any save */
 up(5);id=ub_edit_begin(UB_LIVE_SYNC);assert(!ub_edit_set(id,-450)&&!ub_edit_commit(id)&&out_op()==UB_SUB_EDIT_BEGIN);
 fl_done_val(out_ticket(),777);live_edit_pump();assert(Q(id).value==-450&&out_op()==UB_SUB_EDIT_PREVIEW&&fl_edit().value==-450);
 fl_done(out_ticket());live_edit_pump();assert(out_op()==UB_SUB_EDIT_COMMIT&&fl_edit().value==-450);
 printf("  edit_owner_begin_adopts_admitted passed\n");cases++;
}
/* COMMIT refused for a value lag: the edit stays, the OK is answered (not saved), OK again previews first */
static void edit_owner_commit_lag_again(void){
 uint32_t id;
 up(5);id=admit(UB_LIVE_SYNC,100);assert(!ub_edit_commit(id));fl_refused(out_ticket(),UB_SUB_E_LAG);live_edit_pump();
 assert(Q(id).state==UB_EDIT_S_OWNED&&Q(id).refused&&Q(id).result==UB_SUB_E_LAG&&!Q(id).commit);
 assert(!ub_edit_commit(id)&&out_op()==UB_SUB_EDIT_PREVIEW&&fl_edit().value==100&&!Q(id).refused);
 fl_done(out_ticket());live_edit_pump();assert(out_op()==UB_SUB_EDIT_COMMIT&&fl_edit().value==100);
 /* the PREVIEW before the COMMIT not admitted: the OK is answered, nothing more goes by itself */
 up(5);id=admit(UB_LIVE_BRIGHTNESS,60);assert(!ub_edit_commit(id)&&out_op()==UB_SUB_EDIT_PREVIEW);fl_refused(out_ticket(),UB_NO_ENGINE);
 {unsigned n=fl_sends;live_edit_pump();assert(fl_sends==n&&Q(id).refused&&Q(id).result==UB_NO_ENGINE&&!Q(id).commit);}
 printf("  edit_owner_commit_lag_again passed\n");cases++;
}
/* GREEN's base level may be one no percent names: its first OK previews before the COMMIT */
static void edit_owner_green_normalises(void){
 uint32_t id;
 up(5);id=admit(UB_LIVE_BRIGHTNESS,31);assert(!le.r.conf);
 assert(!ub_edit_commit(id)&&out_op()==UB_SUB_EDIT_PREVIEW&&fl_edit().value==31);fl_done(out_ticket());live_edit_pump();
 assert(out_op()==UB_SUB_EDIT_COMMIT&&fl_edit().value==31);
 printf("  edit_owner_green_normalises passed\n");cases++;
}
/* the stated exception: a CANCEL refused twice with an unexpected result ends the record and logs it (bdplay's own cap
 * ends its edit at the second failure) */
static void edit_owner_cancel_refusals_capped(void){
 uint32_t id,t;
 up(5);id=admit(UB_LIVE_BRIGHTNESS,60);ub_edit_end(UB_LIVE_BRIGHTNESS,id);t=out_ticket();
 log_clear();fl_refused(t,UB_IO_ERROR);live_edit_pump();assert(le.r.id==id&&out_op()==UB_SUB_EDIT_CANCEL&&out_ticket()!=t&&!defect_logged());
 log_clear();fl_refused(out_ticket(),UB_IO_ERROR);live_edit_pump();
 assert(!le.r.id&&Q(id).end==UB_EDIT_END_LOST&&logged("CANCEL refused 2 times")&&!out_op());
 {unsigned n=fl_sends;live_edit_pump();assert(fl_sends==n);}   /* nothing more goes */
 printf("  edit_owner_cancel_refusals_capped passed\n");cases++;
}
/* a link refused for good with a CANCEL owed: the record ends (logged); nothing is owed to a link that never comes
 * back, and nothing is sent */
static void edit_owner_link_refused_clears(void){
 uint32_t id;unsigned n;
 up(5);id=admit(UB_LIVE_SYNC,100);fl_down();ub_edit_end(UB_LIVE_SYNC,id);assert(le.r.closing&&!out_op());
 n=fl_sends;log_clear();fl_link_refused();live_edit_pump();
 assert(!le.r.id&&Q(id).end==UB_EDIT_END_LOST&&logged("refused for good")&&fl_sends==n);
 /* with an op out: the same */
 up(5);id=admit(UB_LIVE_BRIGHTNESS,60);assert(!ub_edit_set(id,70)&&out_op());fl_link_refused();live_edit_pump();assert(!le.r.id&&Q(id).end==UB_EDIT_END_LOST);
 printf("  edit_owner_link_refused_clears passed\n");cases++;
}
/* ub_edit_end is scoped by param and id: GREEN's close path without an id (its BEGIN was held) or another id never
 * touches the Synchronization window's edit */
static void edit_owner_end_scoped(void){
 uint32_t id;unsigned n;
 up(5);id=admit(UB_LIVE_SYNC,100);n=fl_sends;
 ub_edit_end(UB_LIVE_BRIGHTNESS,0);ub_edit_end(UB_LIVE_BRIGHTNESS,id);ub_edit_end(UB_LIVE_SYNC,id+1u);ub_edit_end(UB_LIVE_SYNC,0);
 assert(fl_sends==n&&Q(id).state==UB_EDIT_S_OWNED&&!le.r.closing);
 printf("  edit_owner_end_scoped passed\n");cases++;
}
/* depth 1: no BEGIN while a record exists, owned or closing (S then G, G then S) */
static void edit_owner_begin_held(void){
 for(uint32_t first=0;first<2u;first++){
  uint32_t id;unsigned n;
  up(5);id=admit(first,first==UB_LIVE_SYNC?100:60);n=fl_sends;
  assert(!ub_edit_begin(first^1u)&&!ub_edit_begin(first)&&fl_sends==n);
  ub_edit_end(first,id);assert(!ub_edit_begin(first^1u)&&out_op()==UB_SUB_EDIT_CANCEL);
  fl_done(out_ticket());live_edit_pump();assert(ub_edit_begin(first^1u));
 }
 printf("  edit_owner_begin_held passed\n");cases++;
}
/* teardown during each op: the op's outcome is reduced as usual, then the CANCEL goes unless the edit ended */
static void edit_owner_teardown_during(void){
 uint32_t id;
 /* BEGIN out, then admitted: CANCEL */
 up(5);id=ub_edit_begin(UB_LIVE_BRIGHTNESS);ub_edit_end(UB_LIVE_BRIGHTNESS,id);assert(out_op()==UB_SUB_EDIT_BEGIN&&Q(id).state==UB_EDIT_S_CLOSING);
 fl_done_val(out_ticket(),60);live_edit_pump();assert(out_op()==UB_SUB_EDIT_CANCEL);fl_done(out_ticket());live_edit_pump();assert(!le.r.id);
 /* BEGIN out, then refused: nothing to cancel */
 up(5);id=ub_edit_begin(UB_LIVE_SYNC);ub_edit_end(UB_LIVE_SYNC,id);fl_refused(out_ticket(),UB_NO_ENGINE);live_edit_pump();assert(!le.r.id&&!out_op());
 /* PREVIEW out (its wants dropped): CANCEL after its answer */
 up(5);id=admit(UB_LIVE_SYNC,100);assert(!ub_edit_set(id,200));ub_edit_end(UB_LIVE_SYNC,id);assert(out_op()==UB_SUB_EDIT_PREVIEW);
 fl_done(out_ticket());live_edit_pump();assert(out_op()==UB_SUB_EDIT_CANCEL&&!fl_edit().value);fl_done(out_ticket());live_edit_pump();assert(!le.r.id);
 /* LINE out (DEFERRED, then its 2 s timeout): CANCEL after the receipt */
 up(5);id=admit(UB_LIVE_SYNC,100);assert(!ub_edit_line(id,-1));fl_deferred(out_ticket());ub_edit_end(UB_LIVE_SYNC,id);assert(out_op()==UB_SUB_EDIT_LINE);
 fl_receipt(out_ticket(),UB_BUS_O_STALE,UB_STALE,0,0);live_edit_pump();assert(out_op()==UB_SUB_EDIT_CANCEL);fl_done(out_ticket());live_edit_pump();assert(!le.r.id);
 /* COMMIT out, then applied: over, no CANCEL; refused (no engage link, PREVIEW kept): CANCEL */
 up(5);id=admit(UB_LIVE_SYNC,100);assert(!ub_edit_commit(id));fl_deferred(out_ticket());ub_edit_end(UB_LIVE_SYNC,id);
 {unsigned n=fl_sends;fl_receipt(out_ticket(),UB_BUS_O_APPLIED,UB_OK,UB_SYNC_SAVE_SAVED,100);live_edit_pump();assert(!le.r.id&&fl_sends==n&&Q(id).end==UB_EDIT_END_SAVED);}
 up(5);id=admit(UB_LIVE_BRIGHTNESS,60);assert(!ub_edit_commit(id));fl_done(out_ticket());live_edit_pump();assert(out_op()==UB_SUB_EDIT_COMMIT);
 ub_edit_end(UB_LIVE_BRIGHTNESS,id);fl_refused(out_ticket(),UB_IO_ERROR);live_edit_pump();assert(out_op()==UB_SUB_EDIT_CANCEL);
 fl_done(out_ticket());live_edit_pump();assert(!le.r.id&&Q(id).end==UB_EDIT_END_CANCELLED);
 printf("  edit_owner_teardown_during passed\n");cases++;
}
/* the CANCEL refused locally (the bus's queue full, no free ticket): owed, nothing popped; it goes at a later pump */
static void edit_owner_send_refused_keeps_owed(void){
 uint32_t id;
 up(5);id=admit(UB_LIVE_SYNC,100);fl_refuse_send=1;ub_edit_end(UB_LIVE_SYNC,id);live_edit_pump();
 assert(le.r.id==id&&le.r.closing&&!out_op());
 fl_refuse_send=0;live_edit_pump();assert(out_op()==UB_SUB_EDIT_CANCEL);fl_done(out_ticket());live_edit_pump();assert(!le.r.id);
 printf("  edit_owner_send_refused_keeps_owed passed\n");cases++;
}
/* STATUS never ends the record: one that does not show the edit (phase NONE, another id, a COMMIT's end shown first)
 * changes nothing; the CANCEL of a closed window goes whatever STATUS shows */
static void edit_owner_status_never_ends(void){
 uint32_t id;unsigned n;
 up(5);id=admit(UB_LIVE_BRIGHTNESS,60);
 fl_status()->edit_id=0;fl_status()->edit_phase=UB_SUB_PHASE_NONE;fl_status_arrives();n=fl_sends;live_edit_pump();
 assert(Q(id).state==UB_EDIT_S_OWNED&&fl_sends==n);
 ub_edit_end(UB_LIVE_BRIGHTNESS,id);assert(out_op()==UB_SUB_EDIT_CANCEL);
 printf("  edit_owner_status_never_ends passed\n");cases++;
}
/* another engine incarnation: the old one's edit is gone with it; the record ends, nothing is sent to the new one */
static void edit_owner_new_engine_ends(void){
 uint32_t id;unsigned n;
 up(5);id=admit(UB_LIVE_SYNC,100);assert(!ub_edit_set(id,150));fl_outcome(out_ticket(),UB_BUS_M_SENT,0,0,0,0);   /* sent (a QUEUED one the bus abandons) */
 n=fl_sends;fl_new_engine(5);live_edit_pump();
 assert(!le.r.id&&Q(id).end==UB_EDIT_END_LOST&&fl_sends==n);
 printf("  edit_owner_new_engine_ends passed\n");cases++;
}
/* the Synchronization core: begins, edits, saves and ends through the owner; a newer playback in a decoded STATUS
 * says lost; a window whose BEGIN was held has no id to cancel */
static void sync_core(void){
 struct ub_sync_state st;uint32_t id;
 up(5);assert(!ub_sync_link(UB_SYNC_BEGIN,0,&st)&&st.pending&&!(st.caps&UB_SYNC_CAP_EDIT));id=le.sync_id;assert(id);
 fl_done_val(out_ticket(),100);assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&(st.caps&UB_SYNC_CAP_EDIT)&&(st.caps&UB_SYNC_CAP_LINES)&&st.ms==100&&!st.pending);
 assert(!ub_sync_link(UB_SYNC_PREVIEW,150,&st)&&st.pending&&st.ms==150);
 assert(ub_sync_link(UB_SYNC_PREVIEW,300001,&st)==UB_SYNC_UNAVAILABLE);
 fl_done(out_ticket());fl_status()->play_gen=6;fl_status_arrives();
 assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&st.lost&&!(st.caps&UB_SYNC_CAP_EDIT));   /* a newer playback: lost */
 assert(!ub_sync_link(UB_SYNC_CANCEL,0,&st)&&!le.sync_id&&out_op()==UB_SUB_EDIT_CANCEL&&fl_edit().play_gen==5);
 assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&st.pending);                            /* an edit still closing */
 assert(ub_sync_link(UB_SYNC_BEGIN,0,&st)==UB_SYNC_UNAVAILABLE&&!le.sync_id);          /* held */
 {unsigned n=fl_sends;assert(!ub_sync_link(UB_SYNC_CANCEL,0,&st)&&fl_sends==n);}       /* no id: nothing */
 fl_refused(out_ticket(),UB_SUB_E_PLAYBACK);assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&!st.pending&&st.ms==100);
 printf("  sync_core passed\n");cases++;
}
/* nothing the owner calls may run the owner again on its stack: a send that re-enters (as a loop sync that ran the
 * menu's tick would) neither sends a second op nor loses a want set meanwhile */
static uint32_t reenter_id;static int reenter_n;
static int reenter_send(uint16_t op,const void *body,uint16_t len,uint32_t key,uint32_t *ticket){
 int rc=fl_send(op,body,len,key,ticket);
 if(!rc&&reenter_n++==0){live_edit_pump();assert(!ub_edit_set(reenter_id,777));}
 return rc;
}
static void edit_owner_reentry_skipped(void){
 uint32_t id,t;unsigned n;
 up(5);id=admit(UB_LIVE_SYNC,100);reenter_id=id;reenter_n=0;sl_test_send=reenter_send;n=fl_sends;
 assert(!ub_edit_set(id,200));sl_test_send=fl_send;
 assert(fl_sends==n+1u&&out_op()==UB_SUB_EDIT_PREVIEW&&(t=out_ticket())==fl_last.ticket&&fl_edit().value==200);   /* one op out */
 assert(le.r.want_preview&&le.r.value==777&&!le.r.conf);   /* the inner want kept */
 fl_done(t);live_edit_pump();assert(out_op()==UB_SUB_EDIT_PREVIEW&&fl_edit().value==777&&out_ticket()!=t);
 printf("  edit_owner_reentry_skipped passed\n");cases++;
}
int main(void){
 setvbuf(stdout,0,_IONBF,0);ub_log_test_stall=log_take;
 for(unsigned i=0;i<sizeof rows/sizeof rows[0];i++)row_check(&rows[i]);
 printf("  R: %u rows of the evidence table passed\n",(unsigned)(sizeof rows/sizeof rows[0]));
 edit_owner_resume_keeps();edit_owner_status_undecodable();link_status_bad_logged_once();edit_owner_commit_without_status();
 edit_owner_begin_adopts_admitted();edit_owner_commit_lag_again();edit_owner_green_normalises();edit_owner_cancel_refusals_capped();
 edit_owner_link_refused_clears();edit_owner_end_scoped();edit_owner_begin_held();edit_owner_teardown_during();
 edit_owner_send_refused_keeps_owed();edit_owner_status_never_ends();edit_owner_new_engine_ends();sync_core();
 edit_owner_reentry_skipped();
 printf("live_edit_test passed (%u cases)\n",cases);
 return 0;
}
