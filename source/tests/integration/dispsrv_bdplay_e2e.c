/* The subtitle link and the disc memory, end to end (10 E2E): apl_dispsrv's real subtitle link and picker
 * (the menu payload's own sources: features/subtitles/ui/sub_link.c, picker.c; the bdplay.sock client's real code)
 * against bdplay's real controller serving bdplay.sock in another process (dispsrv_bdplay_e2e_bdplay.c: the real loop,
 * the io thread, the test engine, its real engage.sock client; engage faked on a real bus server there, the store's
 * receipts given by this test), over real sockets. With Helper, host only. Cases:
 *   E1 the link up: STATUS of the playback the natural Open decided, the start-up listing, a LIST's catalogue
 *   E2 a fast SELECT and RED before it was admitted: RED is Off (its file comes On), both settle, the file B shown
 *      hidden; then On / Off / On, each answered and published
 *   E3 a live edit of D with CANCEL: the preview applied, then D back, the edit gone
 *   E3b a line question of the edit pending: a PREVIEW of another playback refused, the question still pending; then a
 *      valid PREVIEW: the LINE's receipt STALE before the PREVIEW's answer, DONE at once
 *   E4 a sync COMMIT, two hops (6f): bdplay's STORE_COMMIT_SUBMEM deferred at engage, dispsrv's receipt waits for the
 *      store's (still pending without it), then APPLIED / SAVED with the media_gen, STATUS sync_saved; the same with the
 *      store's NOT_SAVED (a USB error) and SUPERSEDED (replaced before its freeze): not saved, the reason in STATUS
 *   E4d no store answer: the controller's own UNKNOWN (P3, through a seam) read in STATUS; the next edit owned and its
 *      CANCEL leaving no edit at bdplay
 *   E5 an encoding chosen for the offer (ENC_OFFER: session, seq, key), its re-read, APPLIED, the file's fact
 *      (STORE_STAGE_ENC) admitted by engage carrying it; a SET naming an older record STALE before any effect
 *   E7 engage restarted: bdplay stages every fact of the disc again (the chosen file, its On/Off, the folder)
 *   E8 GREEN in two hops: the picker's brightness edit, OK: bdplay's STYLE_GREEN_COMMIT deferred at engage (the percent,
 *      no scope for the test engine), the menu waits; engage's SAVED: "Text brightness saved"
 *   E10 a STATUS dispsrv cannot decode with a sync edit open: the edit stays, its CANCEL goes, nothing left at bdplay
 *   E11 GREEN while the sync edit's CANCEL is owed: held and said, then GREEN edits and cancels
 *   E12 the connection to the same bdplay drops and resumes with the edit open: kept at both ends, then cancelled
 *   E6 bdplay restarted with a SELECT deferred and a catalogue page asked (held by a send seam): its ticket LOST, a
 *      new engine incarnation, its own STATUS; the held request stays the client's (a listing waits for it, its answer
 *      not taken), the relist waits for the new engine's folder, then reads it
 *   E9 the room's preview (6g): ROOM_ENGINE to the room, ROOM_PREVIEW's blob read before its answer and handed to
 *      TEXT, ROOM_SHOWN of this session's seq, an older ROOM_STOP ignored, the stop, a gone blob REFUSED, EOF = stop
 * The waits are real time, each bounded (the controller's own deadlines are seconds). */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include "tests/platform/bus/bus_test.h"
#include "tests/hosts/dispsrv/menu_payload.h"
const char *gettext_ppro2(unsigned int id){return id==0xb03u?"On":id==0xb02u?"Off":"";}
#include "tests/hosts/dispsrv/slot_test.h"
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

int e2e_bdplay_main(int cmd_fd,int ack_fd);
/* bdplay's half runs engage's fake too (its own server): this child is the engage the bus authenticates */
void e2e_engage_in_child(void);
void e2e_engage_in_child(void){bus_write_engage_lock(getpid());}
static pid_t child;static int cmd_w=-1,ack_r=-1;
static void spawn(void){
 int c[2],a[2];
 assert(!pipe(c)&&!pipe(a));
 child=fork();assert(child>=0);
 if(!child){close(c[1]);close(a[0]);_exit(e2e_bdplay_main(c[0],a[1]));}
 close(c[0]);close(a[1]);cmd_w=c[1];ack_r=a[0];
}
/* one command to bdplay's half and its answer; a half that died is said with its status */
static char ask(char c){
 char r=0;int st=0;
 if(write(cmd_w,&c,1)==1&&read(ack_r,&r,1)==1)return r;
 (void)waitpid(child,&st,0);
 printf("dispsrv_bdplay_e2e FAILED: bdplay's half ended before answering '%c' (status 0x%x)\n",c,(unsigned)st);fflush(stdout);
 _exit(1);
}
static void reap(int kill_it){int st;if(kill_it)kill(child,SIGKILL);else (void)ask('Q');assert(waitpid(child,&st,0)==child);close(cmd_w);close(ack_r);}
static uint64_t now_ms(void){return ub_bus_mono_ms();}
/* one turn of the menu process: the client's descriptors and deadline, its events, then the menu's timer work */
/* the link's own events only (tickets, topics): no core takes a ticket's outcome meanwhile */
static void pump_link(void){
 struct ub_bus_client *cl=sub_link_test_client();struct ub_bus_watch w[UB_UI_WATCH_MAX];struct pollfd p[UB_UI_WATCH_MAX];
 unsigned n=ub_bus_client_watch(cl,w,UB_UI_WATCH_MAX),i;uint64_t dl=ub_bus_client_deadline(cl),t=now_ms();int timeout=10;
 for(i=0;i<n;i++)p[i]=(struct pollfd){w[i].fd,w[i].events,0};
 if(dl!=UINT64_MAX&&dl<=t+10)timeout=dl>t?(int)(dl-t):0;
 (void)poll(p,n,timeout);
 for(i=0;i<n;i++)if(p[i].revents)ub_bus_client_dispatch(cl,p[i].fd,p[i].revents);
 if(ub_bus_client_deadline(cl)<=now_ms())ub_bus_client_tick(cl);
 sub_link_test_drain();
}
static void pump(void){pump_link();live_edit_pump();subtitle_links_pump();read_status();display_flush();}
static int until(int (*pred)(void),unsigned ms){uint64_t end=now_ms()+ms;while(now_ms()<end){pump();if(pred())return 1;}return pred();}
static void spin(unsigned ms){uint64_t end=now_ms()+ms;while(now_ms()<end)pump();}
static int link_is_up(void){return sub_link_up();}
static int playing_a(void){return subs_view.active&&!strcmp(subs_view.current,"/mnt/usb/sub/a.srt");}
static int listed(void){return !m.pending&&subs_view.count==3;}   /* the parent row, a.srt, b.srt */
static int settled(void){return !m.sel_id&&!m.display_sent&&!m.display_queued;}
static int on_b(void){return settled()&&!strcmp(subs_view.current,"/mnt/usb/sub/b.srt");}
static int intent_on(void){return settled()&&subs_view.display_intent==1;}
static int intent_off(void){return settled()&&subs_view.display_intent==0;}
static struct ub_sync_state ss;
static int32_t want_ms;
static int sync_editing(void){return !ub_sync_link(UB_SYNC_QUERY,0,&ss)&&(ss.caps&UB_SYNC_CAP_EDIT)&&!ss.pending;}
static int sync_idle(void){return !ub_sync_link(UB_SYNC_QUERY,0,&ss)&&!ss.pending&&!(ss.caps&UB_SYNC_CAP_EDIT);}
static int sync_at(void){return !ub_sync_link(UB_SYNC_QUERY,0,&ss)&&ss.ms==want_ms&&!ss.pending;}
/* the live-edit owner's op out (live_edit.c) in state s */
static int owner_out(uint16_t op,uint8_t s){struct sub_ticket t;return le.r.out_op==op&&sub_link_ticket(le.r.out_ticket,&t)&&t.state==s;}
static int sync_deferred(void){return owner_out(UB_SUB_EDIT_COMMIT,UB_BUS_M_DEFERRED);}
static int saved_shown(void){const struct ub_sub_status *s=sub_link_status();return s&&s->saved.saved==UB_SYNC_SAVE_SAVED&&s->saved.value_ms==want_ms&&s->saved.media_gen==5;}
static uint32_t want_reason;
static int not_saved_shown(void){const struct ub_sub_status *s=sub_link_status();return s&&s->saved.saved==UB_SYNC_SAVE_NOT_SAVED&&s->saved.value_ms==want_ms&&s->saved.reason==want_reason;}
static int commit_at_engage(void){return ask('D')=='y';}
static int unknown_shown(void){const struct ub_sub_status *s=sub_link_status();return s&&s->saved.saved==UB_SYNC_SAVE_UNKNOWN&&s->saved.value_ms==want_ms&&!s->edit_phase;}
static int controller_free(void){const struct ub_sub_status *s=sub_link_status();return ask('e')=='0'&&s&&!s->edit_phase;}
static int restaged(void){return ask('F')=='y';}
static int green_at_engage(void){return ask('g')=='y';}
static int bright_ready(void){return subs_view.brightness_available&&subs_view.brightness_known;}
static int bright_previewed(void){return brightness_edited()&&subs_view.edit_phase==UB_SUB_PHASE_PREVIEW&&subs_view.brightness_percent==90;}
static int bright_saved(void){return !brightness_edited()&&strstr(m.notice,"Text brightness saved")!=0;}
static int line_deferred(void){return owner_out(UB_SUB_EDIT_LINE,UB_BUS_M_DEFERRED);}
/* E10-E12 */
static unsigned bad0,conn0;
static int status_undecoded(void){return sub_link_status_bad()>bad0&&!sub_link_up()&&sub_link_ready();}
static int bdplay_free(void){return ask('e')=='0';}
static int owner_idle(void){return !le.r.id;}
static int bright_owned(void){return brightness_edited()&&subs_view.edit_phase==UB_SUB_PHASE_PREVIEW&&subs_view.edit_param==UB_LIVE_BRIGHTNESS;}
static int reconnected(void){return sub_link_ready()&&sl.connections>conn0;}
static int link_dropped(void){return !sub_link_ready();}
/* the client's next send fails as a dead connection's would (EPIPE): it stops writing, then reconnects */
static int fail_sends;
static ssize_t fail_send(int fd,const uint8_t *frame,size_t n){(void)fd;(void)frame;(void)n;if(fail_sends){fail_sends--;errno=EPIPE;return -1;}return -2;}
static struct ub_enc_state es0;
static int enc_offered(void){return !ub_enc_link(UB_ENC_QUERY,0,0,0,&es0)&&es0.have;}
static int enc_done(void){return !ub_enc_link(UB_ENC_QUERY,0,0,0,&es0)&&!es0.pending&&es0.seq;}
static int enc_deferred(void){struct sub_ticket t;return en.out&&sub_link_ticket(en.out,&t)&&t.state==UB_BUS_M_DEFERRED;}
static char enc_record;   /* engage's newest encoding fact ('0' none yet) */
static int enc_saved(void){enc_record=ask('R');return enc_record!='0';}
static int page_relisting(void){return !m.sel_id&&m.needs_list&&m.server==sub_link_server()&&!subs_view.active;}
static int sel_deferred(void){struct sub_ticket t;return m.sel_id&&sub_link_ticket(m.sel_id,&t)&&t.state==UB_BUS_M_DEFERRED;}
/* E9: the room */
static uint32_t room_seq;
static int room_engine_up(void){struct ub_sub_room_engine e;return sub_link_room_engine(&e)&&e.canvas==1&&e.subtitles==UB_SUB_RS_TEXT;}
static int room_at_bdplay(void){return ask('p')==(char)('0'+room_seq%10u);}
static int room_gone_at_bdplay(void){return ask('p')=='n';}
static int room_shown_cleared(void){struct ub_sub_room_shown s;return sub_link_room_shown(&s)&&!s.session&&!s.seq;}
static int room_shown_here(void){struct ub_sub_room_shown s;return sub_link_room_shown(&s)&&s.seq==room_seq&&s.render_us==1234&&s.session;}
static int until_ticket(uint32_t t,struct sub_ticket *tk){
 uint64_t end=now_ms()+5000;
 while(now_ms()<end&&(!sub_link_ticket(t,tk)||tk->state==UB_BUS_M_QUEUED||tk->state==UB_BUS_M_SENT))pump_link();
 return sub_link_ticket(t,tk);
}
static uint32_t old_server;
static int new_engine(void){return sub_link_up()&&sub_link_server()&&sub_link_server()!=old_server;}
/* E6: this process's catalogue page requests (UB_SUB_Q_LIST with cursor and revision, 8 bytes) are held: the socket
 * takes none (EAGAIN, the client keeps the frame staged), so the walk stays out across bdplay's restart */
static int hold_pages;static unsigned pages_held;
static ssize_t hold_send(int fd,const uint8_t *frame,size_t n){
 struct ub_bus_hdr h;(void)fd;
 if(!hold_pages||n<UB_BUS_HDR_BYTES)return -2;
 ub_bus_hdr_get(frame,&h);
 if(h.kind!=UB_BUS_K_QUERY||h.op!=UB_SUB_Q_LIST||h.body_len!=8u)return -2;
 pages_held++;errno=EAGAIN;return -1;
}
static int walked(void){return sl.have_cat&&sl.cat.rev==sl.have_rev&&!sl.walk_ticket&&!sl.list_ticket;}
static int page_held(void){return pages_held&&sl.walk_ticket;}
static int auto_listed(void){auto_list();return m.pending;}   /* the menu's tick: read_status, then auto_list (hooks.c) */

int main(void){
 unsigned cases=0;int32_t base;
 signal(SIGPIPE,SIG_IGN);   /* a dead bdplay half: ask() reports it (no silent SIGPIPE) */
 setvbuf(stdout,0,_IONBF,0);   /* every line out before a crash */
 bus_test_setup();
 spawn();
 assert(!sub_link_start(0));
 /* E1: the link up; the natural Open; the page's listing */
 CHECK(until(link_is_up,5000));
 CHECK(ask('O')=='y');
 CHECK(until(playing_a,5000));
 m.kind=PAGE_SUBS;m.active=1;m.window=0;m.needs_list=0;
 CHECK(send_request(UB_SUB_Q_LIST,"/mnt/usb/sub")==0&&m.pending);
 CHECK(until(listed,5000)&&!strcmp(subs_view.dir,"/mnt/usb/sub")&&!strcmp(subs_view.items[0].name,"..")&&subs_view.items[2].kind==UB_KIND_FILE&&!strcmp(subs_view.items[2].name,"b.srt"));cases++;
 /* E2: a fast SELECT, RED before its admission (predicted On: Off goes), both answered in the bus's order */
 CHECK(send_request(UB_SUB_SELECT,"/mnt/usb/sub/b.srt")>0);
 toggle_subs();CHECK(m.display_sent&&m.display_sent_op==UB_SUB_OFF);
 CHECK(until(on_b,8000)&&subs_view.display_intent==0&&!subs_view.enabled&&strstr(m.notice,"Loaded b.srt"));cases++;   /* B read, hidden: RED came after
  * SELECT; the notice names the file the SELECT carried, whichever of its receipt and the STATUS came first */
 toggle_subs();CHECK(until(intent_on,5000));
 toggle_subs();CHECK(until(intent_off,5000));
 toggle_subs();CHECK(until(intent_on,5000));cases++;
 /* E3: a live edit of D, previewed, then cancelled: D back, the edit gone */
 CHECK(!ub_sync_link(UB_SYNC_BEGIN,0,&ss));CHECK(until(sync_editing,5000));base=ss.ms;
 want_ms=base+1500;CHECK(!ub_sync_link(UB_SYNC_PREVIEW,want_ms,&ss));CHECK(until(sync_at,5000)&&subs_view.edit_id&&subs_view.edit_param==UB_LIVE_SYNC);
 CHECK(!ub_sync_link(UB_SYNC_CANCEL,0,&ss));want_ms=base;CHECK(until(sync_at,5000)&&until(sync_idle,5000)&&!subs_view.edit_phase);cases++;
 /* E3b: a line question of the edit pending (its engine gives no answer: it ends after 2 s), then a PREVIEW of the same
  * edit from the same session: the question ends STALE first, so the preview is answered at once
  * (the bus would otherwise hold it BUSY behind the pending LINE of its family until that ends) */
 CHECK(!ub_sync_link(UB_SYNC_BEGIN,0,&ss));CHECK(until(sync_editing,5000));base=ss.ms;
 CHECK(!ub_sync_link(UB_SYNC_LINE,1,&ss));CHECK(until(line_deferred,3000));
 {struct ub_sub_edit e;uint8_t b[UB_SUB_EDIT_BYTES];uint32_t t=0,line=le.r.out_ticket;struct sub_ticket tk,lt;uint64_t t0;
  /* a PREVIEW refused by its checks (another playback's generation) leaves the question pending */
  e.play_gen=m.epoch+1u;e.edit=le.r.id;e.param=UB_LIVE_SYNC;e.value=base+700;ub_sub_edit_put(b,&e);
  CHECK(!sub_link_send(UB_SUB_EDIT_PREVIEW,b,sizeof b,0,5000,&t));
  t0=now_ms();while(now_ms()-t0<3000&&(!sub_link_ticket(t,&tk)||tk.state==UB_BUS_M_QUEUED||tk.state==UB_BUS_M_SENT))pump_link();
  CHECK(sub_link_ticket(t,&tk)&&tk.state==UB_BUS_M_REFUSED&&tk.result==UB_SUB_E_PLAYBACK);sub_link_release(t);
  CHECK(sub_link_ticket(line,&lt)&&lt.state==UB_BUS_M_DEFERRED);
  /* the valid one: the question's receipt STALE comes first (bus 7.4: receipts before the answer), then DONE at once */
  e.play_gen=m.epoch;ub_sub_edit_put(b,&e);
  t0=now_ms();CHECK(!sub_link_send(UB_SUB_EDIT_PREVIEW,b,sizeof b,0,5000,&t));
  while(now_ms()-t0<3000&&(!sub_link_ticket(t,&tk)||tk.state==UB_BUS_M_QUEUED||tk.state==UB_BUS_M_SENT))pump_link();
  CHECK(sub_link_ticket(t,&tk)&&tk.state==UB_BUS_M_DONE&&now_ms()-t0<1000);sub_link_release(t);
  CHECK(sub_link_ticket(line,&lt)&&lt.state==UB_BUS_M_TERMINAL&&lt.outcome==UB_BUS_O_STALE);
  pump();CHECK(le.r.out_ticket!=line&&le.r.id);   /* the owner took the question's end (the edit stays) */}
 /* the PREVIEW sent beside the owner applied base+700; the owner's value is its own: OK previews it first */
 want_ms=base+800;CHECK(!ub_sync_link(UB_SYNC_PREVIEW,want_ms,&ss));CHECK(until(sync_at,5000));
 CHECK(!ub_sync_link(UB_SYNC_CANCEL,0,&ss));want_ms=base;CHECK(until(sync_at,5000)&&until(sync_idle,5000));cases++;
 /* E4: a sync COMMIT, two hops: applied at once, bdplay's COMMIT deferred at engage, dispsrv's receipt waits for the
  * store's receipt (none yet: still pending), then SAVED with its media_gen */
 CHECK(!ub_sync_link(UB_SYNC_BEGIN,0,&ss));CHECK(until(sync_editing,5000));
 want_ms=base+2000;CHECK(!ub_sync_link(UB_SYNC_PREVIEW,want_ms,&ss));CHECK(until(sync_at,5000));
 CHECK(!ub_sync_link(UB_SYNC_COMMIT,0,&ss));CHECK(until(sync_deferred,5000));
 CHECK(until(commit_at_engage,5000));
 spin(400);CHECK(sync_deferred()&&!ub_sync_link(UB_SYNC_QUERY,0,&ss)&&ss.pending);   /* no store receipt: no receipt */
 CHECK(ask('S')=='y');
 CHECK(until(sync_idle,5000)&&!ub_sync_link(UB_SYNC_QUERY,0,&ss)&&!ss.not_saved&&!ss.lost&&ss.ms==base+2000);
 want_ms=base+2000;CHECK(until(saved_shown,5000));cases++;
 /* E4b, E4c: the store's NOT_SAVED (a USB error), then SUPERSEDED (replaced before its freeze): applied, not saved,
  * the reason in STATUS (never "saved") */
 {static const char cmd[2]={'N','P'};static const uint32_t why[2]={UB_STORE_W_IO,UB_STORE_W_SUPERSEDED};
  for(unsigned i=0;i<2u;i++){
   CHECK(!ub_sync_link(UB_SYNC_BEGIN,0,&ss));CHECK(until(sync_editing,5000));
   want_ms=base+2100+100*(int32_t)i;CHECK(!ub_sync_link(UB_SYNC_PREVIEW,want_ms,&ss));CHECK(until(sync_at,5000));
   CHECK(!ub_sync_link(UB_SYNC_COMMIT,0,&ss));CHECK(until(sync_deferred,5000));CHECK(until(commit_at_engage,5000));
   CHECK(ask(cmd[i])=='y');
   {uint64_t end=now_ms()+5000;while(now_ms()<end&&!(!ub_sync_link(UB_SYNC_QUERY,0,&ss)&&!ss.pending))pump();}
   CHECK(!ub_sync_link(UB_SYNC_QUERY,0,&ss)&&ss.not_saved&&!ss.lost&&ss.ms==want_ms);
   want_reason=why[i];CHECK(until(not_saved_shown,5000));
   if(ss.not_saved){(void)ub_sync_link(UB_SYNC_CANCEL,0,&ss);spin(100);}
  }
  cases++;}
 /* E4d: no store answer (a stuck stick): the controller ends the COMMIT itself (P3, its 25 s, through the half's seam):
  * APPLIED with UNKNOWN, never "saved"; dispsrv reads the STATUS that says so (no edit, sync_saved UNKNOWN); the window's
  * CANCEL in "not saved" finds nothing open; engage's late answer changes nothing shown; then the next window's edit is
  * owned and editable, and its CANCEL leaves no edit at the controller (a STATUS dispsrv cannot read would leave it on
  * the COMMIT's, take the new edit for lost and drop its CANCEL: an edit open at bdplay with no window) */
 CHECK(!ub_sync_link(UB_SYNC_BEGIN,0,&ss));CHECK(until(sync_editing,5000));
 want_ms=base+2300;CHECK(!ub_sync_link(UB_SYNC_PREVIEW,want_ms,&ss));CHECK(until(sync_at,5000));
 CHECK(!ub_sync_link(UB_SYNC_COMMIT,0,&ss));CHECK(until(sync_deferred,5000));CHECK(until(commit_at_engage,5000));
 CHECK(ask('U')=='y');
 {uint64_t end=now_ms()+5000;while(now_ms()<end&&!(!ub_sync_link(UB_SYNC_QUERY,0,&ss)&&!ss.pending))pump();}
 CHECK(!ub_sync_link(UB_SYNC_QUERY,0,&ss)&&!ss.pending&&ss.unconfirmed&&!ss.not_saved&&!ss.lost&&ss.ms==want_ms);
 CHECK(until(unknown_shown,5000));
 (void)ub_sync_link(UB_SYNC_CANCEL,0,&ss);spin(100);
 CHECK(ask('S')=='y');spin(300);CHECK(until(unknown_shown,1000));   /* the first terminal result stays */
 CHECK(!ub_sync_link(UB_SYNC_BEGIN,0,&ss));CHECK(until(sync_editing,5000)&&!ss.lost&&ask('e')=='1');
 CHECK(!ub_sync_link(UB_SYNC_CANCEL,0,&ss));CHECK(until(sync_idle,5000)&&until(controller_free,5000));cases++;
 /* E3c: EDIT_BEGIN's DONE carries the admitted D, read off its ticket; with STATUS not decoded on a READY link the
  * link still sends (an owed CANCEL never waits for STATUS) and the engine incarnation stays */
 {struct ub_sub_edit e;uint8_t b[UB_SUB_EDIT_BYTES];uint32_t t=0,inc=sub_link_incarnation();struct sub_ticket tk;
  const struct ub_sub_status *s=sub_link_status();int32_t d=s?s->sync_ms:0;
  CHECK(s&&d&&sub_link_ready()&&inc&&inc==sub_link_server()&&!sub_link_refused());   /* D is not 0 here (E4's saves) */
  e.play_gen=s?s->play_gen:0;e.edit=0x7e00;e.param=UB_LIVE_SYNC;e.value=0;ub_sub_edit_put(b,&e);
  CHECK(!sub_link_send(UB_SUB_EDIT_BEGIN,b,sizeof b,0,5000,&t)&&until_ticket(t,&tk)&&tk.state==UB_BUS_M_DONE&&tk.value==d);
  sub_link_release(t);
  sl.have_status=0;   /* as a STATUS that does not decode leaves it: READY, no STATUS */
  CHECK(!sub_link_up()&&sub_link_ready()&&sub_link_incarnation()==inc);
  CHECK(!sub_link_send(UB_SUB_EDIT_CANCEL,b,sizeof b,0,2000,&t)&&until_ticket(t,&tk)&&tk.state==UB_BUS_M_DONE);
  sub_link_release(t);
  CHECK(until(controller_free,5000));cases++;}
 /* E5: the encoding offer, a SET answering it, TEXT's re-read, APPLIED; the helper's commit carries it */
 CHECK(ask('E')=='y');CHECK(until(enc_offered,5000)&&es0.rec.count==2&&!strcmp(es0.rec.path,subs_view.current));
 {struct ub_enc_choice old=es0.rec;struct ub_sub_enc e;uint8_t b[UB_SUB_ENC_BYTES];uint32_t t=0;struct sub_ticket tk;
  /* a SET naming an older record: STALE before any effect */
  e.play_gen=m.epoch;e.text_session=old.session;e.record_seq=old.seq-1u;e.enc=6;e.flags=0;memcpy(e.key,old.key,32);ub_sub_enc_put(b,&e);
  CHECK(!sub_link_send(UB_SUB_SET_ENCODING,b,sizeof b,0,5000,&t));
  {uint64_t end=now_ms()+5000;while(now_ms()<end&&(!sub_link_ticket(t,&tk)||tk.state==UB_BUS_M_QUEUED||tk.state==UB_BUS_M_SENT))pump();}
  CHECK(sub_link_ticket(t,&tk)&&tk.state==UB_BUS_M_REFUSED&&tk.result==UB_STALE);sub_link_release(t);
  CHECK(!ub_enc_link(UB_ENC_SET,6,0,&old,&es0)&&es0.pending);}
 CHECK(until(enc_deferred,5000));CHECK(ask('C')=='y');   /* TEXT reads the file that way once the SET waits for it */
 CHECK(until(enc_done,5000)&&es0.outcome==UB_ENC_OUT_APPLIED);
 CHECK(until(enc_saved,5000)&&enc_record=='6');cases++;   /* engage's fact: encoding 6 for the offered file's key */
 /* E7: engage restarted (a new incarnation): bdplay stages every fact of this disc again, the current values */
 CHECK(ask('X')=='y');CHECK(until(restaged,8000));cases++;
 /* E8: GREEN: begin, one step down (90 %), OK; the save waits for engage's receipt, then saved */
 CHECK(until(bright_ready,5000));
 CHECK(subs_key(KEY_GREEN)==PK_DONE);
 brightness_key(KEY_DOWN);CHECK(until(bright_previewed,5000));
 brightness_key(KEY_OK);CHECK(until(green_at_engage,5000));
 spin(300);CHECK(brightness_edited());   /* no receipt from engage: the edit's save still waits */
 CHECK(ask('G')=='y');CHECK(until(bright_saved,5000));cases++;
 /* E10: a STATUS dispsrv cannot decode (bdplay's half renders a save code past the reader's range) while a sync
  * edit is open: no status on a READY link, the edit stays the window's (the core answers from it), its CANCEL goes
  * without STATUS and nothing is left at bdplay */
 CHECK(!ub_sync_link(UB_SYNC_BEGIN,0,&ss));CHECK(until(sync_editing,5000));base=ss.ms;
 want_ms=base+500;CHECK(!ub_sync_link(UB_SYNC_PREVIEW,want_ms,&ss));CHECK(until(sync_at,5000));
 bad0=sub_link_status_bad();CHECK(ask('b')=='y');CHECK(until(status_undecoded,5000));
 spin(200);CHECK(!ub_sync_link(UB_SYNC_QUERY,0,&ss)&&(ss.caps&UB_SYNC_CAP_EDIT)&&ss.ms==want_ms&&!ss.lost&&le.r.id&&ask('e')=='1');
 (void)ub_sync_link(UB_SYNC_CANCEL,0,&ss);CHECK(le.r.closing&&!le.sync_id);   /* recorded; no STATUS to answer from */
 CHECK(until(owner_idle,5000)&&until(bdplay_free,5000));
 CHECK(ask('B')=='y');CHECK(until(link_is_up,5000));cases++;
 /* E11: GREEN while the Synchronization window's edit still owes its CANCEL (behind a LINE question): GREEN's
  * BEGIN is held (one live edit per process) and said; once the CANCEL ended the sync edit, GREEN edits and its
  * RETURN leaves nothing at bdplay */
 CHECK(!ub_sync_link(UB_SYNC_BEGIN,0,&ss));CHECK(until(sync_editing,5000));
 CHECK(!ub_sync_link(UB_SYNC_LINE,1,&ss));CHECK(until(line_deferred,3000));
 CHECK(!ub_sync_link(UB_SYNC_CANCEL,0,&ss)&&le.r.id&&le.r.closing&&le.r.out_op==UB_SUB_EDIT_LINE);
 m.notice[0]=0;CHECK(subs_key(KEY_GREEN)==PK_DONE&&!brightness_edited()&&strstr(m.notice,"still finishing"));
 CHECK(until(owner_idle,5000)&&until(controller_free,5000));
 CHECK(subs_key(KEY_GREEN)==PK_DONE&&brightness_edited());brightness_key(KEY_DOWN);CHECK(until(bright_owned,5000));
 brightness_key(KEY_BACK);CHECK(until(owner_idle,5000)&&!brightness_edited()&&until(controller_free,5000));cases++;
 /* E12: the connection to the same bdplay drops and comes back with the edit open, bdplay seeing the new HELLO
  * first (the old socket is held open here, so no EOF reaches it: the new HELLO supersedes it without DETACHED, and
  * bdplay keeps the edit): the owner keeps the edit through the drop (its pump runs while the link is down), its
  * PREVIEW goes after the resume, and RETURN leaves nothing at bdplay. bdplay's loop is held meanwhile (the half's
  * seam), so it writes nothing and the client's silent-peer bound ends the old connection. */
 CHECK(!ub_sync_link(UB_SYNC_BEGIN,0,&ss));CHECK(until(sync_editing,5000));base=ss.ms;
 {struct ub_bus_watch w[UB_UI_WATCH_MAX];unsigned n=ub_bus_client_watch(sub_link_test_client(),w,UB_UI_WATCH_MAX);int keep=n==1u?dup(w[0].fd):-1;
  uint32_t inc=sub_link_incarnation();
  CHECK(keep>=0);conn0=sl.connections;
  CHECK(ask('z')=='y');
  ub_bus_test.send=fail_send;fail_sends=1;
  want_ms=base+300;CHECK(!ub_sync_link(UB_SYNC_PREVIEW,want_ms,&ss)&&!fail_sends);   /* its send fails: the client stops writing */
  CHECK(until(link_dropped,3000));ub_bus_test.send=0;
  CHECK(le.r.id&&le.sync_id==le.r.id&&!le.r.closing&&le.r.admitted);   /* down: the owner kept the edit */
  CHECK(ask('Z')=='y');
  CHECK(until(reconnected,5000)&&sub_link_incarnation()==inc);
  if(keep>=0)close(keep);
  CHECK(until(sync_at,5000)&&le.r.id&&ask('e')=='1');   /* the edit survived at both ends */
  CHECK(!ub_sync_link(UB_SYNC_CANCEL,0,&ss));CHECK(until(owner_idle,5000)&&until(controller_free,5000));}
 /* the page saw the link down (no engine for a moment): it lists again before E6 chooses a file */
 CHECK(send_request(UB_SUB_Q_LIST,"/mnt/usb/sub")==0&&m.pending);CHECK(until(listed,5000)&&!m.needs_list);
 cases++;
 /* E9 the room's preview (6g): ROOM_ENGINE published to the room; a ROOM_PREVIEW's blob read by bdplay before its
  * answer and handed to TEXT (facts and look); TEXT's picture drawn: ROOM_SHOWN names this session's seq; a ROOM_STOP
  * of an older seq changes nothing, the room's own stop ends it; a preview whose blob is gone REFUSED, nothing
  * applied; then the room's connection ends (EOF): the room ends at bdplay */
 {struct ub_sub_room_preview f;uint32_t t=0;struct sub_ticket tk;
  CHECK(ask('V')=='y');CHECK(until(room_engine_up,5000));
  memset(&f,0,sizeof f);f.profile=UB_SUB_RP_SDR;f.plate=4;f.frame=2;f.sample=1;f.font_percent=122;f.position=-8;
  CHECK(!sub_link_room_preview(&f,"preset = yellow\n",16));room_seq=sl.room_seq;
  CHECK(until(room_at_bdplay,5000));
  CHECK(ask('o')=='y');CHECK(until(room_at_bdplay,1000));   /* another session's end: the room stays */
  CHECK(ask('w')=='y');CHECK(until(room_shown_here,5000));
  CHECK(!sub_link_room_preview(&f,"preset = yellow\n",16));room_seq=sl.room_seq;CHECK(until(room_at_bdplay,5000));   /* a newer picture */
  {uint8_t b[UB_SUB_ROOM_STOP_BYTES];ub_sub_room_stop_put(b,room_seq-1u);   /* not the room's latest: nothing ends */
   CHECK(room_seq>1u);CHECK(!sub_link_send(UB_SUB_ROOM_STOP,b,sizeof b,0,5000,&t));CHECK(until_ticket(t,&tk)&&tk.state==UB_BUS_M_DONE);sub_link_release(t);}
  CHECK(until(room_at_bdplay,1000));
  sub_link_room_stop();CHECK(until(room_gone_at_bdplay,5000));
  CHECK(until(room_shown_cleared,5000));   /* the retired request's picture no longer published */
  {uint8_t b[UB_SUB_ROOM_PREVIEW_BYTES];struct ub_sub_room_preview o=f;   /* an older preview after the Stop: nothing */
   o.seq=room_seq;memset(&o.look,0,sizeof o.look);ub_sub_room_preview_put(b,&o);
   CHECK(!sub_link_send(UB_SUB_ROOM_PREVIEW,b,sizeof b,0,5000,&t));CHECK(until_ticket(t,&tk)&&tk.state==UB_BUS_M_DONE);sub_link_release(t);
   CHECK(ask('p')=='n');}
  {struct ub_bus_blob_ref gone;uint8_t b[UB_SUB_ROOM_PREVIEW_BYTES];   /* the blob dropped before bdplay reads it */
   CHECK(!ub_bus_blob_put("preset = classic\n",17,&gone));ub_bus_blob_drop(&gone);
   f.seq=++sl.room_seq;f.look=gone;ub_sub_room_preview_put(b,&f);
   CHECK(!sub_link_send(UB_SUB_ROOM_PREVIEW,b,sizeof b,0,5000,&t));CHECK(until_ticket(t,&tk)&&tk.state==UB_BUS_M_REFUSED&&tk.result==UB_IO_ERROR);sub_link_release(t);
   CHECK(ask('p')=='n');}
  CHECK(!sub_link_room_preview(&f,"preset = yellow\n",16));room_seq=sl.room_seq;CHECK(until(room_at_bdplay,5000));
  sub_link_test_reset();   /* the connection closed: EOF is the stop (asked over the pipe only: no client meanwhile, so
                            * no HELLO of this process can supersede the old connection before bdplay reads its EOF) */
  {uint64_t end=now_ms()+5000;while(now_ms()<end&&!room_gone_at_bdplay())usleep(2000);}CHECK(room_gone_at_bdplay());
  CHECK(!sub_link_start(0));CHECK(until(link_is_up,5000));cases++;}
 /* E6: bdplay restarted while a SELECT is deferred and the page's listing is being read (its catalogue page asked, never
  * answered): LOST, a new engine incarnation and its own STATUS */
 CHECK(ask('H')=='y');
 CHECK(until(walked,5000));   /* the reconnect's catalogue read: no page out but the one below */
 CHECK(send_request(UB_SUB_SELECT,"/mnt/usb/sub/a.srt")>0);CHECK(until(sel_deferred,5000));
 hold_pages=1;ub_bus_test.send=hold_send;
 CHECK(send_request(UB_SUB_Q_LIST,"/mnt/usb/sub")==0&&m.pending);CHECK(until(page_held,5000));
 {uint32_t sel=m.sel_id;struct sub_ticket tk;
  m.auto_epoch=m.epoch;m.auto_server=m.server;   /* this playback was listed automatically */
  old_server=sub_link_server();reap(1);spawn();
  /* the replacement's start-up listing published before this process reads anything of it: its first CATALOGUE names a
   * revision whose pages are not read (no folder of rev 0) */
  {uint64_t end=now_ms()+8000;while(now_ms()<end&&ask('L')!='y')usleep(2000);}CHECK(ask('L')=='y');
  {uint64_t end=now_ms()+8000;while(now_ms()<end&&!new_engine())pump_link();}CHECK(new_engine());
  CHECK(sub_link_incarnation()==old_server+1u&&sub_link_ready());   /* C.16: the incarnation moves only at a new engine */
  /* the link's events only, so the picker does not take the ticket's end before it is seen */
  {uint64_t end=now_ms()+3000;while(now_ms()<end&&sub_link_ticket(sel,&tk)&&tk.state==UB_BUS_M_DEFERRED)pump_link();}
  CHECK(m.sel_id==sel&&sub_link_ticket(sel,&tk)&&tk.state==UB_BUS_M_LOST);
  CHECK(until(page_relisting,3000));
  /* the old page request stays the client's (asked again of this engine): no folder of this engine is read yet, so the
   * automatic relist waits (never the stick's root); a listing asked meanwhile is taken and waits for that request
   * (the client refuses a second one of the op: never "Cannot contact") */
  auto_list();CHECK(!m.pending&&m.needs_list);
  CHECK(!sub_link_list(0,"/mnt/usb/sub")&&sub_link_listing());
  hold_pages=0;ub_bus_test.send=0;
  /* its answer is not this engine's list; this engine's catalogue read anew, the relist goes to its folder (the test's
   * bdplay reuses the playback generation: the incarnation counts) */
  CHECK(until(auto_listed,8000));
  CHECK(until(listed,5000)&&sl.list_server==sub_link_server()&&!strcmp(subs_view.dir,"/mnt/usb/sub"));}
 CHECK(ask('O')=='y');CHECK(until(playing_a,5000));cases++;
 reap(0);
 if(bus_test_failures){printf("dispsrv_bdplay_e2e FAILED: %d checks\n",bus_test_failures);return 1;}
 printf("dispsrv_bdplay_e2e passed: %u cases; E1 link and listing, E2 a fast SELECT then RED, On/Off/On, E3 a live edit with CANCEL, E3b a LINE ended by a PREVIEW, "
        "E4 a sync COMMIT in two hops (SAVED, NOT_SAVED, SUPERSEDED), E4d its UNKNOWN end read and the next edit cancelled at bdplay, E3c BEGIN's admitted value and a send with no STATUS, E5 an encoding for its offer and its fact, E6 bdplay restarted mid-SELECT with a catalogue page out (a listing waits for it, the relist for the new folder), E7 engage restarted: the facts staged again, E8 GREEN in two hops, E10 an undecodable STATUS with a sync edit open, E11 GREEN held behind an owed sync CANCEL, E12 a reconnect to the same bdplay keeps the edit, E9 the room's preview (engine, preview, shown, stop, a gone blob refused, EOF = stop)\n",cases);
 return 0;
}
