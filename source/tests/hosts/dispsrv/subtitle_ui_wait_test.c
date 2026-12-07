/* The picker's, the Synchronization window's and the encoding views' transactions on the subtitle link (
 * features/subtitles/ui/sub_link.c, the link without a bus, sub_link_fake.h), with rendering APIs stubbed:
 *   W1 RED toggles from the intent as it will be (queued, sent, a SELECT not admitted yet, the published intent);
 *      one On / Off out at a time, the latest wins; a refusal for I/O goes again (at most 4), given up: said
 *   W2 a SELECT: "Preparing" from its own ticket (DEFERRED), its receipt's notice and the overlay's
 *      close, a refusal's why, overtaken: nothing; never "Preparing" for another request's PENDING state
 *   W3 the engine gone (the link down) closes the External Subtitles overlay; another engine: the page re-lists
 *   W4 the Synchronization link over the live-edit owner (live_edit.c): BEGIN given up (another edit) asks again, a
 *      LINE's applied D is the edit's, a Cancel waits for a Save (refused: the Cancel follows; applied: nothing to
 *      cancel), STATUS never ends the edit, the controller's STALE and another engine do
 *   W5 the encoding link: a SET only for the offer now; its outcome (APPLIED, REFUSED, STALE); offers of another
 *      playback or file are not given
 *   W6 listings: the latest asked wins; a listing superseded on the controller ends the wait (re-listed)
 *   W8 the page walk across a new engine (its request kept, its answer not taken); the relist waits for its folder */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
static uint32_t seconds=100;
static int failed_clock;
static int test_clock(clockid_t id,struct timespec *out){assert(id==CLOCK_MONOTONIC);if(failed_clock)return -1;out->tv_sec=seconds;out->tv_nsec=0;return 0;}
#define clock_gettime test_clock
#include "tests/hosts/dispsrv/menu_payload.h"
/* libmulang's lookup, which the menu payload imports (Subtitle Settings' External value) */
const char *gettext_ppro2(unsigned int id){return id==0xb03u?"On":id==0xb02u?"Off":"";}
#undef clock_gettime
#include "tests/hosts/dispsrv/slot_test.h"
#include "tests/hosts/dispsrv/sub_link_fake.h"
/* windows admitted in the slot without their widgets (the CTK stubs here make none) */

/* These APIs are linked but not called: tests leave m.active=0, so render()
 * returns before entering CTK. Keep native signatures compiler-checked. */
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
/* the picker's native blocks: tabs, pixmaps, scroll bar, label alignment */
Widget CTK_text_button_new(const char *text){return 0;}
Widget CTK_pixmap_new(int kind,const char *path){return 0;} TYPE(CTK_pixmap_get_type) VOID(CTK_pixmap_set,(Widget w,const char *path))
Widget CTK_vscrollbar_new(void *adjustment){return 0;} void *gtk_adjustment_new(float v,float lo,float hi,float step,float page,float size){return 0;}
void gtk_adjustment_set_value(void *adjustment,float v){(void)adjustment;(void)v;}
TYPE(gtk_range_get_type) VOID(gtk_range_set_adjustment,(Widget w,void *adjustment)) VOID(gtk_fixed_move,(Widget w,Widget child,int x,int y))
TYPE(gtk_misc_get_type) VOID(gtk_misc_set_alignment,(Widget w,float x,float y))
unsigned int g_timeout_add(unsigned int interval,int (*fn)(void *),void *arg){return 1;}
unsigned int gtk_signal_connect(Widget w,const char *name,void (*fn)(Widget,void *),void *arg){return 1;}
#pragma GCC diagnostic pop


/* an engine up (playback 1) with a file shown, the page's state taken from it */
static void up(void){
 memset(&m,0,sizeof m);fl_reset();fl_up(1);
 fl_status()->flags=UB_SUB_F_ACTIVE|UB_SUB_F_ENABLED;fl_status()->display_intent=1;
 snprintf(fl_status()->current,sizeof fl_status()->current,"/mnt/usb/sub/a.srt");strcpy(sl.dir,"/mnt/usb/sub");
 m.kind=PAGE_SUBS;read_status();m.needs_list=0;
 assert(m.epoch==1&&m.server&&!m.pending);
}
static void w1_red(void){
 uint32_t t1,t2;
 up();
 toggle_subs();assert(fl_last.op==UB_SUB_OFF&&fl_gen()==1&&m.display_sent==fl_last.ticket);t1=fl_last.ticket;
 /* a second RED while the Off is out: predicted On, queued, not sent (one out at a time) */
 toggle_subs();assert(m.display_queued==UB_SUB_ON&&fl_last.ticket==t1);
 toggle_subs();assert(m.display_queued==UB_SUB_OFF&&fl_last.ticket==t1);   /* the latest wins */
 fl_done(t1);read_status();display_flush();assert(fl_last.op==UB_SUB_OFF&&fl_last.ticket!=t1&&!m.display_queued);t2=fl_last.ticket;
 /* refused for I/O (play_dat held past the bus's retries): sent again, at most four tries in all */
 fl_refused(t2,UB_IO_ERROR);read_status();display_flush();assert(fl_last.op==UB_SUB_OFF&&fl_last.ticket!=t2);
 for(int i=0;i<3;i++){fl_refused(fl_last.ticket,UB_IO_ERROR);read_status();display_flush();}
 assert(!m.display_queued&&!m.display_sent&&strstr(m.notice,"not confirmed"));
 /* another playback: a choice queued for the old one is dropped, never sent */
 up();toggle_subs();t1=fl_last.ticket;toggle_subs();assert(m.display_queued==UB_SUB_ON);
 fl_status()->play_gen=2;read_status();fl_done(t1);read_status();{unsigned n=fl_sends;display_flush();assert(fl_sends==n&&!m.display_queued);}
 /* a SELECT not admitted yet: its file comes On, so RED asks Off */
 up();fl_status()->display_intent=0;fl_status()->flags=UB_SUB_F_ACTIVE;read_status();
 {struct ub_item it={UB_KIND_FILE,"b.srt","/mnt/usb/sub/b.srt"};sl.list_state=1;fl_catalogue(UB_OK,1,&it,"/mnt/usb/sub",0);read_status();m.needs_list=0;}
 assert(send_request(UB_SUB_SELECT,"/mnt/usb/sub/b.srt")>0&&!strcmp(fl_select_path(),"/mnt/usb/sub/b.srt"));
 toggle_subs();assert(fl_last.op==UB_SUB_OFF);
 /* an Off out, then a SELECT behind it (its file comes On): RED predicts from the newest intent, the SELECT's, and
  * asks Off again; a STATUS the link has but the page has not copied yet counts */
 {uint32_t off=fl_last.ticket;
  assert(send_request(UB_SUB_SELECT,"/mnt/usb/sub/b.srt")>0);
  toggle_subs();assert(m.display_queued==UB_SUB_OFF&&m.display_sent==off);
  fl_done(off);fl_done(m.sel_id);read_status();display_flush();assert(fl_last.op==UB_SUB_OFF);fl_done(fl_last.ticket);read_status();}
 fl_status()->display_intent=1;fl_status()->flags|=UB_SUB_F_ENABLED;   /* published, not yet read by the page */
 toggle_subs();assert(fl_last.op==UB_SUB_OFF);fl_done(fl_last.ticket);read_status();
 printf("  W1 passed\n");
}
static void w2_select(void){
 struct ub_item it={UB_KIND_FILE,"b.srt","/mnt/usb/sub/b.srt"};int t;
 up();sl.list_state=1;fl_catalogue(UB_OK,1,&it,"/mnt/usb/sub",0);read_status();m.needs_list=0;
 m.active=1;m.overlay=1;m.ov_gen=0;   /* (an overlay page; its close is the slot's, not under test here) */
 /* another request's PENDING engine state is not "Preparing": only this SELECT's own admission is */
 fl_status()->subtitle_state=UB_SUBTITLE_PENDING;read_status();assert(!strstr(m.notice,"Preparing"));
 m.selected=0;choose_sub();t=(int)fl_last.ticket;assert(fl_last.op==UB_SUB_SELECT&&m.sel_id==(unsigned)t&&m.close_seq==(unsigned)t);
 read_status();assert(!strstr(m.notice,"Preparing"));   /* not admitted yet */
 fl_deferred((uint32_t)t);read_status();assert(strstr(m.notice,"Preparing")&&m.sel_preparing);
 /* refused (back = 1): the why and the previous subtitle back; nothing closes */
 fl_receipt((uint32_t)t,UB_BUS_O_REFUSED,UB_PARSE_ERROR,UB_SUBTITLE_WHY_NOT_SUBTITLES,1);read_status();
 assert(!m.sel_id&&strstr(m.notice,"Not a subtitle file; previous subtitle back"));
 /* overtaken (PREEMPTED): nothing said */
 assert(send_request(UB_SUB_SELECT,"/mnt/usb/sub/b.srt")>0);t=(int)fl_last.ticket;m.notice[0]=0;fl_deferred((uint32_t)t);read_status();
 m.notice[0]=0;fl_receipt((uint32_t)t,UB_BUS_O_PREEMPTED,UB_STALE,0,0);read_status();assert(!m.sel_id&&!m.notice[0]);
 /* refused at once (another playback named) */
 assert(send_request(UB_SUB_SELECT,"/mnt/usb/sub/b.srt")>0);fl_refused(fl_last.ticket,UB_SUB_E_PLAYBACK);read_status();assert(!m.sel_id&&strstr(m.notice,"Playback changed"));
 /* APPLIED: loaded, the overlay asked to close (ov_end with a generation 0 does nothing here) */
 snprintf(fl_status()->current,sizeof fl_status()->current,"/mnt/usb/sub/b.srt");
 m.selected=0;choose_sub();t=(int)fl_last.ticket;fl_deferred((uint32_t)t);read_status();
 fl_receipt((uint32_t)t,UB_BUS_O_APPLIED,UB_OK,UB_SUBTITLE_NORMAL,0);read_status();assert(!m.sel_id&&strstr(m.notice,"Loaded b.srt"));
 m.active=0;m.overlay=0;
 printf("  W2 passed\n");
}
static void w3_gone(void){
 up();m.active=1;m.overlay=1;m.ov_gen=0;
 fl_down();read_status();assert(!m.server&&m.needs_list&&strstr(m.notice,"has ended"));
 assert(!subs_engine_live()&&subs_engine_gone());
 /* another engine (a new bdplay): the page lists again */
 up();m.needs_list=0;fl_new_engine(1);read_status();assert(m.needs_list&&strstr(m.notice,"Helper restarted"));
 m.active=0;m.overlay=0;
 printf("  W3 passed\n");
}
static void w4_sync(void){
 struct ub_sync_state st;uint32_t begin,commit;
 up();
 assert(!ub_sync_link(UB_SYNC_BEGIN,0,&st)&&st.pending);begin=fl_last.ticket;
 {struct ub_sub_edit e=fl_edit();assert(fl_last.op==UB_SUB_EDIT_BEGIN&&e.param==UB_LIVE_SYNC&&e.edit&&e.play_gen==1);}
 /* given up (another edit ran past the give-up): it may be asked again */
 fl_outcome(begin,UB_BUS_M_ABANDONED,0,0,0,0);assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&st.retry&&!st.lost&&!st.pending);
 assert(!ub_sync_link(UB_SYNC_BEGIN,0,&st));begin=fl_last.ticket;
 fl_done_val(begin,0);assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&(st.caps&UB_SYNC_CAP_EDIT)&&!st.pending&&st.ms==0);
 /* a LINE applied: its receipt names D (1500), which the edit's owner takes as the edit's value: the window shows it at
  * once and a fine step starts from it, whatever STATUS shows yet */
 {uint32_t line;struct ub_sub_status *s=fl_status();s->flags|=UB_SUB_F_SYNC_LINES;s->sync_ms=0;
  assert(!ub_sync_link(UB_SYNC_LINE,1,&st)&&fl_last.op==UB_SUB_EDIT_LINE);line=fl_last.ticket;fl_deferred(line);
  assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&st.pending);
  fl_receipt(line,UB_BUS_O_APPLIED,UB_OK,0,1500);
  assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&st.ms==1500&&!st.pending);
  assert(!ub_sync_link(UB_SYNC_PREVIEW,1550,&st)&&fl_last.op==UB_SUB_EDIT_PREVIEW&&fl_edit().value==1550);fl_done(fl_last.ticket);}
 /* a Save asked, then RETURN: the Cancel waits for the Save's outcome; refused (D lags): the Cancel follows */
 assert(!ub_sync_link(UB_SYNC_COMMIT,0,&st)&&fl_last.op==UB_SUB_EDIT_COMMIT&&fl_edit().value==1550);commit=fl_last.ticket;
 assert(!ub_sync_link(UB_SYNC_CANCEL,0,&st)&&fl_last.ticket==commit);   /* not in its place */
 fl_refused(commit,UB_SUB_E_LAG);live_edit_pump();assert(fl_last.op==UB_SUB_EDIT_CANCEL&&fl_last.ticket!=commit);
 fl_done(fl_last.ticket);live_edit_pump();
 assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&!st.pending&&!(st.caps&UB_SYNC_CAP_EDIT));
 /* a Save never admitted (given up) after RETURN, then its Cancel given up too: the Cancel goes again until it has its
  * answer (the one live-edit slot is never left held) */
 assert(!ub_sync_link(UB_SYNC_BEGIN,0,&st));begin=fl_last.ticket;
 fl_done_val(begin,1550);assert(!ub_sync_link(UB_SYNC_COMMIT,0,&st));commit=fl_last.ticket;assert(fl_last.op==UB_SUB_EDIT_COMMIT);
 assert(!ub_sync_link(UB_SYNC_CANCEL,0,&st));
 fl_outcome(commit,UB_BUS_M_ABANDONED,0,0,0,0);live_edit_pump();assert(fl_last.op==UB_SUB_EDIT_CANCEL);
 {uint32_t c1=fl_last.ticket;fl_outcome(c1,UB_BUS_M_ABANDONED,0,0,0,0);live_edit_pump();assert(fl_last.op==UB_SUB_EDIT_CANCEL&&fl_last.ticket!=c1);}
 fl_done(fl_last.ticket);live_edit_pump();
 assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&!st.pending&&!(st.caps&UB_SYNC_CAP_EDIT));
 /* a Save that ends APPLIED, saved: the edit ends, nothing lost */
 assert(!ub_sync_link(UB_SYNC_BEGIN,0,&st));begin=fl_last.ticket;
 fl_done_val(begin,1550);assert(!ub_sync_link(UB_SYNC_COMMIT,0,&st));commit=fl_last.ticket;fl_deferred(commit);
 assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&st.pending);
 fl_receipt(commit,UB_BUS_O_APPLIED,UB_OK,UB_SYNC_SAVE_SAVED,1550);
 assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&!st.pending&&!st.not_saved&&!st.unconfirmed&&!st.lost&&st.ms==1550);
 assert(!ub_sync_link(UB_SYNC_CANCEL,0,&st));{unsigned n=fl_sends;live_edit_pump();assert(fl_sends==n);}   /* over: nothing to cancel */
 /* a STATUS that no longer shows the edit ends nothing; the controller's own answer does (another file: STALE) */
 assert(!ub_sync_link(UB_SYNC_BEGIN,0,&st));begin=fl_last.ticket;fl_done_val(begin,1550);
 fl_status()->edit_phase=UB_SUB_PHASE_NONE;assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&!st.lost&&(st.caps&UB_SYNC_CAP_EDIT));
 assert(!ub_sync_link(UB_SYNC_PREVIEW,1600,&st));fl_refused(fl_last.ticket,UB_STALE);assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&st.lost);
 assert(!ub_sync_link(UB_SYNC_CANCEL,0,&st));
 /* another engine: lost */
 up();assert(!ub_sync_link(UB_SYNC_BEGIN,0,&st));begin=fl_last.ticket;
 fl_done_val(begin,0);fl_new_engine(1);assert(!ub_sync_link(UB_SYNC_QUERY,0,&st)&&st.lost);
 printf("  W4 passed\n");
}
static void w5_enc(void){
 struct ub_enc_state st;struct ub_enc_choice off;
 up();fl_status()->text_session=5;
 memset(&off,0,sizeof off);off.session=5;off.seq=9;memset(off.key,0x42,32);snprintf(off.path,sizeof off.path,"/mnt/usb/sub/a.srt");off.count=2;off.asked=2;off.flags=UB_ENC_ASK;
 sl.offer=off;sl.offer_gen=1;sl.have_offer=1;
 assert(!ub_enc_link(UB_ENC_QUERY,0,0,0,&st)&&st.have&&st.rec.seq==9&&!st.pending&&st.server==sub_link_server());
 /* a SET for another record (an older seq) is not taken */
 {struct ub_enc_choice old=off;old.seq=8;assert(ub_enc_link(UB_ENC_SET,6,0,&old,&st)==UB_ENC_UNAVAILABLE);}
 assert(!ub_enc_link(UB_ENC_SET,6,0,&off,&st)&&st.pending&&fl_last.op==UB_SUB_SET_ENCODING);
 {struct ub_sub_enc e;assert(!ub_sub_enc_get(fl_last.body,fl_last.len,&e)&&e.play_gen==1&&e.text_session==5&&e.record_seq==9&&e.enc==6&&!e.flags&&e.key[0]==0x42);}
 fl_deferred(fl_last.ticket);assert(!ub_enc_link(UB_ENC_QUERY,0,0,0,&st)&&st.pending&&st.seq==0);
 fl_receipt(fl_last.ticket,UB_BUS_O_REFUSED,UB_PARSE_ERROR,0,6);assert(!ub_enc_link(UB_ENC_QUERY,0,0,0,&st)&&!st.pending&&st.seq==1&&st.outcome==UB_ENC_OUT_REFUSED);
 /* "Not now" answered at once (DONE): APPLIED */
 assert(!ub_enc_link(UB_ENC_SET,0,UB_ENC_SET_ASKED,&off,&st));fl_done(fl_last.ticket);assert(!ub_enc_link(UB_ENC_QUERY,0,0,0,&st)&&st.seq==2&&st.outcome==UB_ENC_OUT_APPLIED);
 /* refused at once (the offer moved on): STALE */
 assert(!ub_enc_link(UB_ENC_SET,4,0,&off,&st));fl_refused(fl_last.ticket,UB_STALE);assert(!ub_enc_link(UB_ENC_QUERY,0,0,0,&st)&&st.seq==3&&st.outcome==UB_ENC_OUT_STALE);
 /* an offer of another playback or another file is not this one's */
 sl.offer_gen=2;assert(!ub_enc_link(UB_ENC_QUERY,0,0,0,&st)&&!st.have);sl.offer_gen=1;
 snprintf(fl_status()->current,sizeof fl_status()->current,"/mnt/usb/sub/b.srt");assert(!ub_enc_link(UB_ENC_QUERY,0,0,0,&st)&&!st.have);
 printf("  W5 passed\n");
}
static void w6_list(void){
 struct ub_item it={UB_KIND_FILE,"c.srt","/mnt/usb/c.srt"};
 up();m.active=1;
 assert(!send_request(UB_SUB_Q_LIST,"/mnt/usb")&&m.pending&&fl_lists==1&&!strcmp(fl_listing.path,"/mnt/usb"));
 fl_catalogue(UB_OK,1,&it,"/mnt/usb",0);read_status();assert(!m.pending&&subs_view.count==1&&!strcmp(subs_view.items[0].path,"/mnt/usb/c.srt"));
 /* superseded on the controller: the wait ends and the list is asked again later (needs_list) */
 assert(!send_request(UB_SUB_Q_LIST,"/mnt/usb")&&m.pending);fl_listing_lost();read_status();assert(!m.pending&&m.needs_list);
 /* a replacement engine that reuses the playback generation: listed automatically again (the incarnation counts,
  * not only the generation) */
 {struct ub_item it2={UB_KIND_FILE,"d.srt","/mnt/usb/d.srt"};unsigned n=fl_lists;
  sl.list_state=1;fl_catalogue(UB_OK,1,&it2,"/mnt/usb",0);read_status();m.kind=PAGE_SUBS;
  m.auto_epoch=m.epoch;m.auto_server=m.server;m.needs_list=1;auto_list();assert(fl_lists==n);   /* this incarnation was listed */
  fl_new_engine(m.epoch);read_status();m.needs_list=1;m.pending=0;auto_list();assert(fl_lists==n+1u);}
 /* a folder path past LIST's 240 bytes is refused, never cut to a shorter one (another folder) */
 {char p[UB_PATH_BYTES];unsigned n=fl_lists;memset(p,'a',241);p[0]='/';p[241]=0;
  assert(send_request(UB_SUB_Q_LIST,p)==-1&&fl_lists==n&&strstr(m.notice,"too long"));
  fl_test_unseam();assert(sub_link_list(0,p)==-1);fl_test_reseam();}
 m.active=0;
 printf("  W6 passed\n");
}
/* W7 the "All" view's answer (R15/R16): bdplay words why it fell back to folders or left folders
 * out; the picker repeats its words, never its own "More than 64 subtitle files" */
static void w7_flat_words(void){
 struct ub_item files[2]={{UB_KIND_FILE,"a.srt","/mnt/usb/a.srt"},{UB_KIND_FILE,"b.srt","/mnt/usb/x/y/b.srt"}};
 struct ub_item dirs[2]={{UB_KIND_DIR,"x","/mnt/usb/x"},{UB_KIND_FILE,"a.srt","/mnt/usb/a.srt"}};
 /* the flat list itself, some folders not searched: the All view stays, its line says why */
 up();m.active=1;m.kind=PAGE_SUBS;m.view=VIEW_ALL;m.notice[0]=0;
 assert(!send_request(UB_SUB_Q_LIST_FLAT,"/mnt/usb"));
 fl_catalogue_kind(UB_LIST_FLAT,UB_LIMIT,2,files,"/mnt/usb","Some folders not searched");read_status();
 assert(m.view==VIEW_ALL&&!strstr(m.notice,"More than 64"));
 /* the folder fallback (too many folders to walk): Folders, with bdplay's own reason */
 m.notice[0]=0;assert(!send_request(UB_SUB_Q_LIST_FLAT,"/mnt/usb"));
 fl_catalogue_kind(UB_LIST_FALLBACK,UB_OK,2,dirs,"/mnt/usb","Too many folders to search them all: showing folders");read_status();
 assert(m.view==VIEW_FOLDERS&&!strcmp(m.notice,"Too many folders to search them all: showing folders"));
 /* the fallback for more than 64 files: the same sentence, from bdplay */
 m.view=VIEW_ALL;m.notice[0]=0;assert(!send_request(UB_SUB_Q_LIST_FLAT,"/mnt/usb"));
 fl_catalogue_kind(UB_LIST_FALLBACK,UB_OK,2,dirs,"/mnt/usb","More than 64 subtitle files: showing folders");read_status();
 assert(m.view==VIEW_FOLDERS&&!strcmp(m.notice,"More than 64 subtitle files: showing folders"));
 /* 65 files at the stick's root: the fallback is the root's own listing, no folder row in it, and
  * partial; the view is still Folders, with bdplay's reason (the kind is bdplay's word, never the rows') */
 {static struct ub_item root[UB_MAX_ITEMS];
  for(unsigned i=0;i<UB_MAX_ITEMS;i++){root[i].kind=UB_KIND_FILE;snprintf(root[i].name,sizeof root[i].name,"r%03u.srt",i);snprintf(root[i].path,sizeof root[i].path,"/mnt/usb/r%03u.srt",i);}
  m.view=VIEW_ALL;m.notice[0]=0;assert(!send_request(UB_SUB_Q_LIST_FLAT,"/mnt/usb"));
  fl_catalogue_kind(UB_LIST_FALLBACK,UB_LIMIT,UB_MAX_ITEMS,root,"/mnt/usb","More than 64 subtitle files: showing folders; Folder limited to its first 64 entries; use subfolders");read_status();
  if(!(m.view==VIEW_FOLDERS&&strstr(m.notice,"More than 64 subtitle files"))){printf("  FAIL W7 root fallback: view %u notice \"%s\"\n",m.view,m.notice);fflush(stdout);assert(0);}}
 m.active=0;
 printf("  W7 passed\n");
}
/* W8 the catalogue's page walk across a new engine. The bus client keeps a query request across the incarnation and asks
 * it again of the new engine, one walk per op (bus.h ub_bus_query): the walk's request stays out, so no second walk
 * goes and a listing waits for its answer (the client would refuse either); that answer, at the old walk's cursor, is
 * not the new engine's list (its revision number may be the same: they count per engine), the walk starts again from
 * the first page. The relist after the change waits for the new engine's folder, then reads it (never the root). */
static unsigned w8_pages;static uint32_t w8_cursor,w8_rev;
static int w8_page(uint32_t cursor,uint32_t rev,uint32_t *ticket){w8_pages++;w8_cursor=cursor;w8_rev=rev;*ticket=100u+w8_pages;return 0;}
static void w8_cat(uint32_t rev){
 struct ub_sub_cat c;uint8_t b[UB_SUB_CAT_BYTES];
 memset(&c,0,sizeof c);c.rev=rev;c.list_id=rev;c.count=2;c.kind=UB_LIST_FOLDER;snprintf(c.dir,sizeof c.dir,"/mnt/usb/sub");
 ub_sub_cat_put(b,&c);on_topic(UB_SUB_T_CATALOGUE,b,sizeof b);
}
/* a page's answer (the bus's query event): its revision, the next cursor (0: the last page), its items */
static void w8_answer(uint32_t ticket,uint32_t rev,uint32_t next,const struct ub_item *it,unsigned n){
 static uint8_t b[UB_SUB_PAGE_HDR+2u*(2u+UB_PATH_BYTES)];unsigned at=UB_SUB_PAGE_HDR;struct ub_bus_client_event ev;
 for(unsigned i=0;i<n;i++){unsigned u=ub_sub_item_put(b+at,(unsigned)sizeof b-at,&it[i]);assert(u);at+=u;}
 ub_bus_put32(b,rev);ub_bus_put32(b+4,next);ub_bus_put16(b+8,(uint16_t)n);ub_bus_put16(b+10,(uint16_t)(at-UB_SUB_PAGE_HDR));
 memset(&ev,0,sizeof ev);ev.kind=UB_BUS_CEV_QUERY;ev.u.query.ticket=ticket;ev.u.query.result=UB_BUS_OK;ev.u.query.body=b;ev.u.query.body_len=(uint16_t)at;
 on_event(0,&ev);
}
static void w8_walk_new_engine(void){
 struct ub_item two[2]={{UB_KIND_FILE,"a.srt","/mnt/usb/sub/a.srt"},{UB_KIND_FILE,"b.srt","/mnt/usb/sub/b.srt"}};
 struct ub_item z={UB_KIND_FILE,"z.srt","/mnt/usb/sub/z.srt"};
 /* this engine's catalogue rev 2, two pages: the first read, the second asked */
 up();m.active=1;sl_test_page=w8_page;w8_pages=0;
 w8_cat(2);assert(w8_pages==1&&!w8_cursor&&w8_rev==2);
 w8_answer(101,2,1,two,1);assert(w8_pages==2&&w8_cursor==1);
 {unsigned n=fl_lists;
  fl_new_engine(1);w8_cat(2);   /* replaced before it answered; the new engine's catalogue has the same revision number */
  assert(w8_pages==2);          /* no second walk while the request is out */
  assert(!sub_link_list(0,"/mnt/usb/sub")&&sub_link_listing()&&fl_lists==n);   /* a listing waits for it */
  w8_answer(102,2,0,&z,1);      /* asked again of the new engine: a page from the old walk's cursor */
  assert(!sl.count&&!sl.have_rev);   /* not this engine's list */
  assert(fl_lists==n+1u&&w8_pages==3&&!w8_cursor&&w8_rev==2);   /* the listing went; the walk again from the first page */
  w8_answer(103,2,0,two,2);assert(sl.count==2&&sl.have_rev==2&&!strcmp(sl.dir,"/mnt/usb/sub"));}
 /* the relist after an engine change: no file, and no folder of the new engine yet: it waits; its catalogue read, the
  * relist reads that folder */
 up();m.active=1;sl_test_page=w8_page;w8_pages=0;
 fl_status()->flags=0;fl_status()->current[0]=0;read_status();m.needs_list=0;
 {unsigned n=fl_lists;
  m.auto_epoch=m.epoch;m.auto_server=m.server;
  fl_new_engine(1);read_status();assert(m.needs_list&&!subs_view.dir[0]);
  auto_list();assert(fl_lists==n&&!m.pending);   /* never the stick's root for want of the folder */
  w8_cat(1);assert(w8_pages==1);w8_answer(101,1,0,two,2);read_status();
  auto_list();assert(fl_lists==n+1u&&m.pending&&!strcmp(fl_listing.path,"/mnt/usb/sub"));}
 m.active=0;
 printf("  W8 passed\n");
}
int main(void){
 w1_red();w2_select();w3_gone();w4_sync();w5_enc();w6_list();w7_flat_words();w8_walk_new_engine();
 puts("subtitle_ui_wait_test passed: W1 RED, W2 SELECT and its own Preparing, W3 the engine gone, W4 the Synchronization link, W5 the encoding link, W6 listings, W7 the All view's words, W8 the page walk across a new engine and the relist's folder");
 return 0;
}
