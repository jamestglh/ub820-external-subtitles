/* GREEN's live edit and the picker's page through the menu payload's real code (picker.c, sub_link.c) over the link
 * without a bus (sub_link_fake.h) and the live-edit owner (live_edit.c): the EDIT_* ops the owner sends
 * for GREEN, their outcomes, the window. */
#define _GNU_SOURCE
#ifndef UB_HOST_TEST
#error "Brightness UI fixtures require UB_HOST_TEST"
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
static uint32_t seconds=100;
static int ui_clock(clockid_t id,struct timespec *t){assert(id==CLOCK_MONOTONIC);t->tv_sec=seconds;t->tv_nsec=0;return 0;}
#define clock_gettime ui_clock
#include "tests/hosts/dispsrv/menu_payload.h"
/* libmulang's lookup, which the menu payload imports (Subtitle Settings' External value) */
const char *gettext_ppro2(unsigned int id){return id==0xb03u?"On":id==0xb02u?"Off":"";}
#undef clock_gettime
#include "tests/hosts/dispsrv/slot_test.h"
#include "tests/hosts/dispsrv/sys_feed.h"
#include "tests/hosts/dispsrv/sub_link_fake.h"

struct widget {int x,y,w,h,min,max,indicator,destroyed;char name[96],text[256];};
static struct widget widgets[256];static unsigned used;
static Widget widget_new(void){assert(used<256);return &widgets[used++];}
static struct widget *widget(Widget w){assert(w>=((Widget)widgets)&&w<((Widget)(widgets+256)));return w;}
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#define TYPE(n) GType n(void){return 1;}
#define VOID(n,args) void n args {}
static int fail_window_new;   /* the CTK cannot make a window (allocation failure) */
Widget CTK_window_new(void){if(fail_window_new)return 0;return widget_new();}Widget CTK_fixed_new(void){return widget_new();}
static int progressbar_fails;Widget CTK_progressbar_new(void){return progressbar_fails?0:widget_new();}
Widget CTK_label_new(const char *t){return widget_new();}Widget CTK_stock_button_new(int s,const char *t){return widget_new();}
TYPE(CTK_window_get_type) TYPE(CTK_fixed_get_type) TYPE(gtk_progress_get_type) TYPE(CTK_button_get_type) TYPE(CTK_imagebutton_get_type)
TYPE(gtk_container_get_type) TYPE(gtk_fixed_get_type) TYPE(gtk_label_get_type)
Widget gtk_type_check_object_cast(Widget w,GType t){return w;}
void gtk_widget_set_name(Widget w,const char *s){snprintf(widget(w)->name,sizeof widget(w)->name,"%s",s);}
VOID(gtk_widget_show,(Widget w)) VOID(gtk_widget_hide,(Widget w)) VOID(gtk_widget_set_state,(Widget w,int s)) VOID(gtk_widget_set_sensitive,(Widget w,int s))
void gtk_widget_destroy(Widget w){widget(w)->destroyed++;}   /* counted: a widget is destroyed exactly once */
void gtk_widget_set_usize(Widget w,int a,int b){widget(w)->w=a;widget(w)->h=b;}
void gtk_widget_set_uposition(Widget w,int a,int b){widget(w)->x=a;widget(w)->y=b;}
VOID(gtk_container_add,(Widget w,Widget c)) VOID(gtk_fixed_put,(Widget w,Widget c,int x,int y))
void gtk_label_set_text(Widget w,const char *s){ui_copy(widget(w)->text,s,sizeof widget(w)->text);}
void CTK_button_set_text(Widget w,const char *s){gtk_label_set_text(w,s);}
VOID(gtk_label_set_justify,(Widget w,int j)) VOID(CTK_window_set_layer,(Widget w,int l))
VOID(CTK_fixed_set_shape,(Widget w,int s)) VOID(CTK_fixed_set_alpha,(Widget w,int a)) VOID(CTK_button_set_shape,(Widget w,int s))
VOID(CTK_imagebutton_set_bgpixmap,(Widget w,int s,const char *p))
/* the picker's native blocks */
Widget CTK_text_button_new(const char *t){return widget_new();}
Widget CTK_pixmap_new(int k,const char *p){return widget_new();} TYPE(CTK_pixmap_get_type) VOID(CTK_pixmap_set,(Widget w,const char *p))
static int adjustment;void *gtk_adjustment_new(float v,float lo,float hi,float st,float pg,float sz){return &adjustment;}
void gtk_adjustment_set_value(void *a,float v){(void)a;(void)v;}
Widget CTK_vscrollbar_new(void *a){assert(a==&adjustment);return widget_new();}
TYPE(gtk_range_get_type) VOID(gtk_range_set_adjustment,(Widget w,void *a))
void gtk_fixed_move(Widget f,Widget w,int x,int y){widget(w)->x=x;widget(w)->y=y;}
TYPE(gtk_misc_get_type) VOID(gtk_misc_set_alignment,(Widget w,float x,float y))
/* the bar's value, range 0..100 (whole percent values are exact in float) */
void gtk_progress_configure(Widget w,float v,float lo,float hi){assert(v>=0.0f&&v<=100.0f&&(float)(int)v==v);widget(w)->indicator=(int)v;widget(w)->min=(int)lo;widget(w)->max=(int)hi;}
unsigned g_timeout_add(unsigned i,int(*f)(void *),void *p){return 1;}
unsigned gtk_signal_connect(Widget w,const char *n,void(*f)(Widget,void *),void *p){return 1;}
#pragma GCC diagnostic pop

/* what the page sent last: its op, its ticket, an edit's body */
struct sent { uint16_t op; uint32_t ticket; struct ub_sub_edit e; };
static int deferred_read;          /* an outcome given without the page reading it at once */
static uint32_t commit_ticket;     /* the last COMMIT the page sent */
static struct sent queued(void){struct sent r;memset(&r,0,sizeof r);r.op=fl_last.op;r.ticket=fl_last.ticket;if(fl_last.len==UB_SUB_EDIT_BYTES)r.e=fl_edit();return r;}
/* GREEN's edit as the live-edit owner has it */
static struct ub_edit_q bq(void){struct ub_edit_q q;(void)ub_edit_query(brightness.id,&q);return q;}
/* an engine up (playback 10) showing a subtitle at pct percent (raw level), its brightness edit allowed */
static void reset(unsigned pct,unsigned raw){
 memset(&m,0,sizeof m);memset(&brightness,0,sizeof brightness);memset(widgets,0,sizeof widgets);used=0;seconds=100;deferred_read=0;commit_ticket=0;
 fl_reset();fl_up(10);
 fl_status()->flags=UB_SUB_F_ACTIVE|UB_SUB_F_ENABLED|UB_SUB_F_BRIGHT_KNOWN|UB_SUB_F_BRIGHT_AVAIL;
 fl_status()->brightness_percent=pct;fl_status()->text_level=raw;strcpy(sl.dir,"/mnt/usb");
 m.kind=PAGE_SUBS;read_status();m.needs_list=0;
 assert(m.epoch==10&&m.server&&subs_view.brightness_percent==pct);
 assert(!create_child());
}
/* the controller's answer to the page's op r: OK (DONE: BEGIN's carries the admitted percent; a COMMIT DEFERRED until
 * its save) with the level it shows, or a refusal; STATUS names the edit as the page's while it is open */
static void response(struct sent r,int result,unsigned pct,unsigned raw){
 struct ub_sub_status *s=fl_status();
 s->text_level=raw;s->brightness_percent=pct;
 if(result==UB_OK){
  if(r.op==UB_SUB_EDIT_CANCEL){s->edit_id=0;s->edit_phase=UB_SUB_PHASE_NONE;s->edit_owner=0;}
  else{s->edit_id=r.e.edit;s->edit_param=UB_LIVE_BRIGHTNESS;s->edit_owner=(uint32_t)getpid();s->edit_phase=r.op==UB_SUB_EDIT_COMMIT?UB_SUB_PHASE_COMMIT:UB_SUB_PHASE_PREVIEW;}
  if(r.op==UB_SUB_EDIT_COMMIT){commit_ticket=r.ticket;fl_deferred(r.ticket);}else if(r.op==UB_SUB_EDIT_BEGIN)fl_done_val(r.ticket,(int32_t)pct);else fl_done(r.ticket);
 }else fl_refused(r.ticket,result);
 if(!deferred_read)read_status();
}
static struct sent begin(unsigned pct,unsigned raw){
 struct sent r;brightness_begin(0);r=queued();
 assert(r.op==UB_SUB_EDIT_BEGIN&&r.e.edit&&r.e.param==UB_LIVE_BRIGHTNESS&&r.e.play_gen==10);response(r,UB_OK,pct,raw);return r;
}
/* the COMMIT's receipt: APPLIED (the level is in effect), detail the supervisor's save result */
static void save_ack(int result){
 struct ub_sub_status *s=fl_status();s->edit_id=0;s->edit_phase=UB_SUB_PHASE_NONE;s->edit_owner=0;
 fl_receipt(commit_ticket,UB_BUS_O_APPLIED,UB_OK,result,(int32_t)brightness.percent);read_status();render();
}
int main(void){
 unsigned cases=0;struct sent r,p;unsigned sends;
 /* The picker has no brightness or reset row: brightness is GREEN (and the Configurator). */
 reset(100,255);assert(total_rows()==1&&row_type[0]==R_RESCAN);
 m.extsub=1;{unsigned ids[HELPER_ROWS];assert(helper_rows(ids)>=3&&ids[0]==H_ROOM&&ids[1]==H_REGION&&!strcmp(helper_text(H_ROOM),"Subtitle Configurator"));}cases++;
 reset(80,204);assert(page_key(KEY_GREEN)==PK_DONE);r=queued();assert(brightness.id&&bq().state==UB_EDIT_S_BEGIN&&r.op==UB_SUB_EDIT_BEGIN&&r.e.edit==brightness.id);
 /* The brightness window sits at the top of the screen and the page is hidden while it is open. */
 assert(widget(m.list)->w==HUD_W&&widget(m.list)->h==HUD_H&&widget(m.list)->x==HUD_X&&widget(m.list)->y==HUD_Y&&m.hidden&&widget(m.drop[2])->min==0&&widget(m.drop[2])->max==100&&widget(m.drop[2])->indicator==80);cases++;
 /* keys before BEGIN's answer: the wanted value moves, nothing else is sent (one op of the edit out) */
 sends=fl_sends;brightness_key(KEY_LEFT);brightness_key(KEY_UP);brightness_key(KEY_UP);assert(brightness.percent==99&&fl_sends==sends);brightness_key(KEY_RIGHT);assert(brightness.percent==100&&fl_sends==sends);cases++;
 /* admitted at 80: the viewer's 100 is kept and previewed (the owner keeps a value set while BEGIN was out) */
 response(r,UB_OK,80,204);p=queued();assert(p.op==UB_SUB_EDIT_PREVIEW&&p.e.value==100&&p.e.edit==r.e.edit&&fl_last.key==ub_sub_edit_key(r.e.edit,UB_LIVE_BRIGHTNESS));cases++;
 brightness_key(KEY_LEFT);brightness_key(KEY_DOWN);assert(brightness.percent==89&&queued().ticket==p.ticket);response(p,UB_OK,100,255);r=queued();assert(r.op==UB_SUB_EDIT_PREVIEW&&r.e.value==89&&r.ticket!=p.ticket);cases++;
 response(r,UB_OK,89,ub_brightness_level(89));assert(!bq().pending&&subs_view.brightness_percent==89);
 brightness_key(KEY_OK);r=queued();assert(r.op==UB_SUB_EDIT_COMMIT&&r.e.value==89);response(r,UB_OK,89,ub_brightness_level(89));assert(bq().saving&&brightness.id);cases++;
 /* the COMMIT's receipt says the save: saved, the edit ends */
 save_ack(UB_SUB_BRIGHT_SAVED);assert(!brightness.id&&m.drop_kind==DROP_NONE&&strstr(m.notice,"saved"));cases++;
 sends=fl_sends;brightness_key(KEY_RIGHT);brightness_key(KEY_OK);assert(!brightness.id&&fl_sends==sends);cases++;
 /* A COMMIT admitted survives the playback's change: its receipt (the store's answer) still says the save */
 reset(80,204);begin(80,204);brightness_key(KEY_OK);r=queued();assert(r.op==UB_SUB_EDIT_PREVIEW&&r.e.value==80);response(r,UB_OK,80,204);
 r=queued();assert(r.op==UB_SUB_EDIT_COMMIT&&bq().saving);deferred_read=1;response(r,UB_OK,80,204);deferred_read=0;
 assert(brightness.id);
 fl_status()->play_gen=11;fl_status()->edit_id=0;fl_status()->edit_phase=UB_SUB_PHASE_NONE;read_status();
 assert(brightness.id&&bq().saving&&m.epoch==11&&m.needs_list);save_ack(UB_SUB_BRIGHT_SAVED);assert(!brightness.id&&strstr(m.notice,"saved"));cases++;
 /* a COMMIT refused before any save (the save request could not be published) while the edit is still ours: the
  * edit stays open, OK saves again, previewing the value first (bdplay is no longer known to hold it) */
 reset(80,204);begin(80,204);brightness_key(KEY_OK);r=queued();response(r,UB_OK,80,204);r=queued();assert(r.op==UB_SUB_EDIT_COMMIT);response(r,UB_IO_ERROR,80,204);
 assert(brightness.id&&bq().state==UB_EDIT_S_OWNED&&bq().refused&&!bq().commit&&!bq().pending&&strstr(m.notice,"not saved"));
 brightness_key(KEY_OK);r=queued();assert(r.op==UB_SUB_EDIT_PREVIEW&&r.e.value==80);response(r,UB_OK,80,204);
 r=queued();assert(r.op==UB_SUB_EDIT_COMMIT);response(r,UB_OK,80,204);save_ack(UB_SUB_BRIGHT_SAVED);assert(!brightness.id);cases++;
 /* the COMMIT's answer LOST on the same engine: unknown (PREVIEW, COMMIT or nothing at bdplay): kept, not saved, OK
  * again decides; another engine: over, never "saved" */
 reset(80,204);begin(80,204);brightness_key(KEY_OK);r=queued();response(r,UB_OK,80,204);r=queued();response(r,UB_OK,80,204);fl_outcome(commit_ticket,UB_BUS_M_LOST,0,0,0,0);brightness_pump();
 assert(brightness.id&&bq().state==UB_EDIT_S_OWNED&&bq().refused&&strstr(m.notice,"not saved"));
 fl_new_engine(10);read_status();assert(!brightness.id&&strstr(m.notice,"not confirmed")&&!strstr(m.notice,"saved;"));cases++;
 /* Read-only opening does not normalize a legacy nonrepresentable raw 80. */
 reset(31,80);begin(31,80);brightness_key(KEY_BACK);r=queued();assert(r.op==UB_SUB_EDIT_CANCEL&&r.e.value==0);response(r,UB_OK,31,80);assert(!brightness.id&&subs_view.text_level==80&&strstr(m.notice,"restored"));cases++;
 /* Explicit OK does normalize the chosen 31% before its persisted commit (GREEN's admitted base level is not known
  * to be one a percent names: the OK previews first). */
 reset(31,80);begin(31,80);brightness_key(KEY_OK);r=queued();assert(r.op==UB_SUB_EDIT_PREVIEW&&r.e.value==31);response(r,UB_OK,31,79);r=queued();assert(r.op==UB_SUB_EDIT_COMMIT&&r.e.value==31);response(r,UB_OK,31,79);save_ack(UB_SUB_BRIGHT_SAVED);cases++;
 reset(0,0);begin(0,0);sends=fl_sends;brightness_key(KEY_LEFT);brightness_key(KEY_DOWN);assert(!brightness.percent&&fl_sends==sends);brightness_key(KEY_UP);r=queued();assert(r.e.value==10);for(unsigned i=0;i<20;i++)brightness_key(KEY_UP);assert(brightness.percent==100&&queued().ticket==r.ticket);brightness_key(KEY_RIGHT);assert(brightness.percent==100);cases++;
 brightness_key(KEY_BACK);response(r,UB_OK,10,ub_brightness_level(10));r=queued();assert(r.op==UB_SUB_EDIT_CANCEL);response(r,UB_OK,0,0);assert(!brightness.id);cases++;
 /* A brightness window that cannot be built (no progress bar) ends the edit at the owner, which cancels it once
  * BEGIN is answered; the page shows again. */
 reset(50,128);progressbar_fails=1;brightness_begin(0);r=queued();progressbar_fails=0;
 assert(r.op==UB_SUB_EDIT_BEGIN&&brightness.id&&bq().state==UB_EDIT_S_CLOSING&&m.drop_kind==DROP_NONE&&!m.list&&!m.hidden&&m.active);
 deferred_read=1;response(r,UB_OK,50,128);m.ticks=POLL_TICKS-1;assert(timer_tick(0)==1);r=queued();assert(r.op==UB_SUB_EDIT_CANCEL);
 response(r,UB_OK,50,128);m.ticks=POLL_TICKS-1;assert(timer_tick(0)==1);assert(!brightness.id);deferred_read=0;cases++;
 /* A destroyed page ends its BEGIN at the owner, which cancels it through the menu's timer. */
 reset(50,128);brightness_begin(0);r=queued();{unsigned allocated=used;close_child(0);assert(!m.active&&brightness.id&&bq().state==UB_EDIT_S_CLOSING);
 deferred_read=1;response(r,UB_OK,50,128);m.ticks=POLL_TICKS-1;assert(timer_tick(0)==1);r=queued();assert(r.op==UB_SUB_EDIT_CANCEL&&!m.active&&used==allocated);
 response(r,UB_OK,50,128);m.ticks=POLL_TICKS-1;assert(timer_tick(0)==1);assert(!brightness.id&&!m.active);deferred_read=0;}cases++;
 /* Another playback shown by a decoded STATUS: the edit is ended at the owner; its CANCEL names the old playback and
  * is answered PLAYBACK (nothing of it reaches the new playback); the window closes */
 reset(50,128);begin(50,128);brightness_key(KEY_RIGHT);r=queued();fl_status()->play_gen=11;read_status();assert(brightness.id&&bq().state==UB_EDIT_S_CLOSING&&m.needs_list);
 response(r,UB_OK,51,130);r=queued();assert(r.op==UB_SUB_EDIT_CANCEL&&r.e.play_gen==10);response(r,UB_SUB_E_PLAYBACK,51,130);
 assert(!brightness.id&&m.drop_kind==DROP_NONE);cases++;
 /* A preview refused while the edit is still ours does not swallow a Cancel asked meanwhile. */
 reset(50,128);begin(50,128);brightness_key(KEY_RIGHT);r=queued();brightness_key(KEY_BACK);response(r,UB_PARSE_ERROR,50,128);r=queued();assert(r.op==UB_SUB_EDIT_CANCEL);response(r,UB_OK,50,128);assert(!brightness.id);cases++;
 reset(20,51);brightness_begin(1);r=queued();response(r,UB_OK,20,51);r=queued();assert(r.op==UB_SUB_EDIT_PREVIEW&&r.e.value==100);response(r,UB_OK,100,255);r=queued();assert(r.op==UB_SUB_EDIT_COMMIT);response(r,UB_OK,100,255);save_ack(UB_SUB_BRIGHT_ERROR);assert(!brightness.id&&strstr(m.notice,"not saved")&&subs_view.brightness_percent==100);cases++;
 /* A Cancel refused (an unexpected result): the owner sends it again by itself (its cap: live_edit_test) */
 reset(50,128);begin(50,128);brightness_key(KEY_BACK);r=queued();response(r,UB_PARSE_ERROR,50,128);p=queued();assert(brightness.id&&p.op==UB_SUB_EDIT_CANCEL&&p.ticket!=r.ticket);
 response(p,UB_OK,50,128);assert(!brightness.id);cases++;
 /* YELLOW in the brightness window previews Original (100%); Return still restores. */
 reset(60,153);begin(60,153);assert(page_key(KEY_YELLOW)==PK_DONE&&brightness.percent==100);r=queued();assert(r.op==UB_SUB_EDIT_PREVIEW&&r.e.value==100);
 brightness_key(KEY_BACK);response(r,UB_OK,100,255);r=queued();assert(r.op==UB_SUB_EDIT_CANCEL);response(r,UB_OK,60,153);assert(!brightness.id&&!m.hidden&&m.drop_kind==DROP_NONE);cases++;
 /* RETURN while the COMMIT is out (it closes the window at once), then the COMMIT refused before admission (no engage
  * link, the PREVIEW held): the CANCEL follows, nothing is left at bdplay */
 reset(70,179);begin(70,179);brightness_key(KEY_OK);r=queued();response(r,UB_OK,70,179);r=queued();assert(r.op==UB_SUB_EDIT_COMMIT&&bq().saving);
 brightness_key(KEY_BACK);assert(m.drop_kind==DROP_NONE&&brightness.id&&bq().state==UB_EDIT_S_CLOSING&&queued().ticket==r.ticket);
 response(r,UB_IO_ERROR,70,179);p=queued();assert(p.op==UB_SUB_EDIT_CANCEL);response(p,UB_OK,70,179);assert(!brightness.id&&strstr(m.notice,"restored"));cases++;
 /* the link drops and comes back to the same engine with GREEN open: the edit stays the window's (no STATUS meanwhile
  * ends it); another engine: over */
 reset(40,102);begin(40,102);fl_down();read_status();assert(brightness.id&&bq().state==UB_EDIT_S_OWNED&&m.drop_kind==DROP_BRIGHTNESS);
 brightness_key(KEY_RIGHT);assert(bq().pending&&queued().op==UB_SUB_EDIT_BEGIN);   /* wanted; nothing goes while down */
 fl_resumed();read_status();r=queued();assert(r.op==UB_SUB_EDIT_PREVIEW&&r.e.value==41);response(r,UB_OK,41,105);
 brightness_key(KEY_BACK);r=queued();assert(r.op==UB_SUB_EDIT_CANCEL);response(r,UB_OK,40,102);assert(!brightness.id);
 reset(40,102);begin(40,102);fl_new_engine(10);read_status();assert(!brightness.id&&m.drop_kind==DROP_NONE);cases++;
 /* the menu's 100 ms timer pumps the owner on every tick (not only the 300 ms page poll): a CANCEL owed while the link
  * was down goes at the first tick after it is back */
 reset(40,102);begin(40,102);fl_down();brightness_key(KEY_BACK);r=queued();assert(r.op==UB_SUB_EDIT_BEGIN&&bq().state==UB_EDIT_S_CLOSING);
 fl_resumed();m.ticks=0;assert(timer_tick(0)==1&&m.ticks==1);r=queued();assert(r.op==UB_SUB_EDIT_CANCEL);
 response(r,UB_OK,40,102);assert(!brightness.id);cases++;
 /* the owner's end reaches GREEN whatever STATUS is: a save's receipt while STATUS does not decode,
  * and a link refused for good, close the window and say so (green_receipt_without_status, green_refused_link) */
 reset(80,204);begin(80,204);brightness_key(KEY_OK);r=queued();response(r,UB_OK,80,204);r=queued();assert(r.op==UB_SUB_EDIT_COMMIT);
 deferred_read=1;response(r,UB_OK,80,204);deferred_read=0;fl_status_undecodable();read_status();assert(brightness.id&&!sub_link_up());
 fl_receipt(commit_ticket,UB_BUS_O_APPLIED,UB_OK,UB_SUB_BRIGHT_SAVED,80);read_status();
 assert(!brightness.id&&m.drop_kind==DROP_NONE&&!m.hidden&&strstr(m.notice,"Text brightness saved"));
 reset(80,204);begin(80,204);fl_link_refused();read_status();assert(!brightness.id&&m.drop_kind==DROP_NONE&&!m.hidden);cases++;
 /* a refused Save is said in the window itself (the page is hidden under it); OK previews then saves */
 reset(80,204);begin(80,204);brightness_key(KEY_OK);r=queued();response(r,UB_OK,80,204);r=queued();response(r,UB_IO_ERROR,80,204);render();
 assert(brightness.id&&strstr(widget(m.drop[1])->text,"Not saved"));
 brightness_key(KEY_OK);r=queued();assert(r.op==UB_SUB_EDIT_PREVIEW&&r.e.value==80&&!strstr(widget(m.drop[1])->text,"Not saved"));cases++;
 /* Original pressed while BEGIN is out, the window already showing 100%: an explicit choice, kept over
  * the admitted level (green_original_while_begin_pending) */
 reset(100,255);brightness_begin(0);r=queued();assert(r.op==UB_SUB_EDIT_BEGIN&&brightness.percent==100);
 brightness_key(KEY_YELLOW);brightness_key(KEY_OK);response(r,UB_OK,80,204);r=queued();assert(r.op==UB_SUB_EDIT_PREVIEW&&r.e.value==100);
 response(r,UB_OK,100,255);r=queued();assert(r.op==UB_SUB_EDIT_COMMIT&&r.e.value==100);cases++;
 /* "restored" only for a CANCEL answered DONE: a CANCEL refused NO_ENGINE ends the edit without the
  * level put back (green_cancel_no_engine_notice); a BEGIN LOST stays lost when its CANCEL settles before GREEN polls
  * (green_lost_begin_then_cancel_between_polls) */
 reset(50,128);begin(50,128);brightness_key(KEY_BACK);r=queued();assert(r.op==UB_SUB_EDIT_CANCEL);response(r,UB_NO_ENGINE,50,128);
 assert(!brightness.id&&!strstr(m.notice,"restored"));
 reset(50,128);brightness_begin(0);r=queued();fl_outcome(r.ticket,UB_BUS_M_LOST,0,0,0,0);live_edit_pump();p=queued();assert(p.op==UB_SUB_EDIT_CANCEL);
 fl_refused(p.ticket,UB_STALE);read_status();assert(!brightness.id&&!strstr(m.notice,"restored")&&strstr(m.notice,"not confirmed"));
 reset(50,128);brightness_begin(0);r=queued();fl_outcome(r.ticket,UB_BUS_M_LOST,0,0,0,0);live_edit_pump();p=queued();assert(p.op==UB_SUB_EDIT_CANCEL);
 fl_done(p.ticket);read_status();assert(!brightness.id&&strstr(m.notice,"not confirmed"));   /* the CANCEL DONE: still a lost BEGIN */
 cases++;
 /* Folders view: folders above the files by default; BLUE puts them below and
  * keeps the focus on the same entry; ".." is never a row. */
 reset(80,204);
 {static const char *const names[5]={"..","Season 1","Extras","a.srt","b.srt"};
  subs_view.count=5;strcpy(subs_view.dir,"/mnt/usb/TV");
  for(unsigned i=0;i<5;i++){subs_view.items[i].kind=i<3?UB_KIND_DIR:UB_KIND_FILE;snprintf(subs_view.items[i].name,UB_NAME_BYTES,"%s",names[i]);snprintf(subs_view.items[i].path,UB_PATH_BYTES,"/mnt/usb/TV/%s",names[i]);}}
 m.view=VIEW_FOLDERS;m.files_first=0;assert(total_rows()==4&&row_item[0]==1&&row_item[1]==2&&row_item[2]==3);
 /* folders are drawn with their own native style; inside a subfolder the
  * folder line carries the native left arrow (Left goes up) */
 render();assert(!strcmp(widget(m.dirrows[0])->text,"Season 1 /")&&strstr(widget(m.dirrows[0])->name,FOLDER_ROW_STYLE)&&!strcmp(widget(m.rows[2])->text,"a.srt"));
 assert(m.uparrow&&strstr(widget(m.crumb)->text,"USB > TV"));
 m.selected=2;assert(page_key(KEY_BLUE)==PK_DONE&&m.files_first&&row_item[0]==3&&row_item[2]==1&&m.selected==0);
 /* BLUE does nothing in the All view (no folders there). */
 m.view=VIEW_ALL;assert(page_key(KEY_BLUE)==PK_DONE&&m.files_first);m.view=VIEW_FOLDERS;cases++;
 /* Left in a subfolder lists the parent and focuses the folder that was left. */
 assert(page_key(KEY_LEFT)==PK_DONE&&!strcmp(m.came_from,"/mnt/usb/TV")&&!fl_listing.flat&&!strcmp(fl_listing.path,"/mnt/usb")&&m.pending&&m.pending_op==UB_SUB_Q_LIST);cases++;
 /* The view and order come from engage's SYSTEM topic (PICKER_VIEW, PICKER_FOLDERS); a change on
  * the page is in effect at once and sent as SYS_SET_OPTION, a newer one replacing one still queued. */
 {int32_t v[UB_SYS_O_LAST+1];for(unsigned i=0;i<=UB_SYS_O_LAST;i++)v[i]=-1;
  v[UB_SYS_O_PICKER_VIEW]=1;v[UB_SYS_O_PICKER_FOLDERS]=1;v[UB_SYS_O_NETFLIX_KEY]=UB_SYS_NETFLIX_STOCK;
  reset(80,204);sys_feed_init(UB_SYS_F_EXTSUB,0,v);sys_feed_send();picker_load();assert(m.view==VIEW_ALL&&m.files_first);
  sys_feed_opt(UB_SYS_O_PICKER_VIEW)->value=0;sys_feed_opt(UB_SYS_O_PICKER_FOLDERS)->value=0;sys_feed_send();picker_load();assert(m.view==VIEW_FOLDERS&&!m.files_first);cases++;
  assert(page_key(KEY_YELLOW)==PK_DONE&&m.view==VIEW_ALL&&m.picker_said==UB_SYS_O_PICKER_VIEW);assert(fl_listing.flat&&!strcmp(fl_listing.path,"/mnt/usb"));
  {uint32_t first=hl.model.opt[UB_SYS_O_PICKER_VIEW].ticket;assert(first);
   /* the header's Folders tab replaces the change still queued (engage is not reached here) */
   m.header=1;m.hsel=HDR_TAB_FOLDERS;m.pending=0;assert(page_key(KEY_OK)==PK_DONE&&m.view==VIEW_FOLDERS&&hl.model.opt[UB_SYS_O_PICKER_VIEW].ticket!=first);
   /* engage admits it and settles it not saved: said once */
   m.notice[0]=0;picker_poll();assert(m.picker_said&&!m.notice[0]);                       /* applying: nothing said yet */
   sys_feed_settle(UB_SYS_O_PICKER_VIEW,0,5,UB_STORE_NOT_SAVED,UB_STORE_W_IO);
   picker_poll();assert(!m.picker_said&&strstr(m.notice,"View choice: ")&&strstr(m.notice,"ot saved"));
   m.notice[0]=0;picker_poll();assert(!m.notice[0]);cases++;}
  /* saved: nothing to say */
  m.header=0;m.pending=0;assert(page_key(KEY_YELLOW)==PK_DONE&&m.view==VIEW_ALL&&m.picker_said);
  sys_feed_settle(UB_SYS_O_PICKER_VIEW,1,6,UB_STORE_SAVED,0);m.notice[0]=0;picker_poll();assert(!m.picker_said&&!m.notice[0]);cases++;
  /* The key bar shows the colour-key badges while the remote payload runs (the topic's REMOTE_KEYS), text without. */
  reset(80,204);m.view=VIEW_FOLDERS;sys_feed_init(UB_SYS_F_EXTSUB,0,v);sys_feed_send();render();assert(!strcmp(widget(m.footer)->text,"OK: Load   RETURN: Back   OPTION: Close"));
  sys_feed_init(UB_SYS_F_EXTSUB|UB_SYS_F_REMOTE_KEYS,0,v);sys_feed_send();render();
  assert(!strcmp(widget(m.keytext[0])->text,"Subtitles")&&!strcmp(widget(m.keytext[2])->text,"View")&&!strcmp(widget(m.keytext[3])->text,"Folders first")&&!widget(m.footer)->text[0]);
  sys_feed_init(UB_SYS_F_EXTSUB,0,v);sys_feed_send();cases++;}
 close_child(0);
 printf("subtitle_brightness_ui_test passed (%u scenarios)\n",cases);return 0;
}
