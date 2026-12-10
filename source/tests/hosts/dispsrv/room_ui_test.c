/* The Subtitle Configurator room (features/subtitles/ui/room.c, tests/hosts/dispsrv/menu_payload.h) on the host: CTK stubs
 * that remember names, texts and visibility, its own files for every /tmp path, the
 * helper's side played by the test: engage's style owner (its look, Your style and
 * "generation usb font_percent position" kept in files the cases write, published as the STYLE
 * topic with blobs before every room tick; the room's STYLE_SAVE read from the blobs it sent and
 * answered after the next publication), and the engine's status. Checks what the remote does to the look, what the preview and the saved files
 * hold, and the room's rules: a look keeps the file's text, brightness stays through a
 * look change, Your style goes aside, no engine means Classic only, the OPTION rewrite. Shape S of the look save:
 * the base of every request read from the body the room sent (sent_save), DONE handed over
 * before its topic (engage_answer, tick_quiet: the real bus's order), engage restarts (another epoch). */
#define _GNU_SOURCE
#ifndef UB_HOST_TEST
#error "Room UI fixtures require UB_HOST_TEST"
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
static char d_style[256],d_yours[256],d_next[256],d_ynext[256],d_status[256],d_request[256],d_fonts[256];
static uint32_t seconds=100;
static int test_clock(clockid_t id,struct timespec *out){assert(id==CLOCK_MONOTONIC);out->tv_sec=seconds;out->tv_nsec=0;return 0;}
#define clock_gettime test_clock
#define RO_FONT_INDEX d_fonts
static char d_font[256];   /* Helper fonts in place: d_font<file> */
#define UB_ST_BUNDLED_FONT_PREFIX d_font
#define UB_SYNC_LINK_CORE test_sync_core   /* a Helper core behind links.h's ub_sync_link, below */
#define UB_ENC_LINK_CORE test_enc_core     /* and one behind ub_enc_link */
#define helper_link_mutate test_link_mutate   /* the room's requests as sent (sent_save), then the real link */
#include "tests/hosts/dispsrv/menu_payload.h"
#undef helper_link_mutate
int helper_link_mutate(struct helper_link *l, uint16_t op, const void *body, uint16_t len, uint32_t key, uint32_t *ticket);
static uint8_t sent_body[UB_STYLE_SAVE_BYTES];static unsigned sent_n;
int test_link_mutate(struct helper_link *l, uint16_t op, const void *body, uint16_t len, uint32_t key, uint32_t *ticket){
 if(op==UB_STYLE_SAVE&&len==sizeof sent_body){memcpy(sent_body,body,len);sent_n++;}
 return helper_link_mutate(l,op,body,len,key,ticket);
}
/* the last STYLE_SAVE the room sent, decoded as engage decodes it */
static struct ub_style_save sent_save(void){struct ub_style_save s;assert(sent_n&&!ub_style_save_get(sent_body,sizeof sent_body,&s));return s;}
#undef clock_gettime
#include "tests/hosts/dispsrv/slot_test.h"
#include "tests/hosts/dispsrv/sub_link_fake.h"

/* ---- CTK stubs that remember what the room shows ---- */
struct widget {char name[96],text[160];int state,shown,sensitive,progress;};
#define POOL 16384
static struct widget pool[POOL];static unsigned used;
static Widget wnew(void){assert(used<POOL);pool[used].sensitive=1;return &pool[used++];}
static struct widget *W_(Widget w){assert((struct widget *)w>=pool&&(struct widget *)w<pool+POOL);return w;}
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#define VOID(name,args) void name args {}
#define TYPE(name) GType name(void){return 1;}
static int fail_window_new;
Widget CTK_window_new(void){if(fail_window_new)return 0;return wnew();}Widget CTK_fixed_new(void){return wnew();}
Widget CTK_progressbar_new(void){return wnew();}TYPE(gtk_progress_get_type)
void gtk_progress_configure(Widget w,float value,float min,float max){W_(w)->progress=(int)value;}
Widget CTK_label_new(const char *text){return wnew();}
Widget CTK_stock_button_new(int style,const char *text){return wnew();}
Widget CTK_text_button_new(const char *text){Widget w=wnew();snprintf(W_(w)->text,sizeof W_(w)->text,"%s",text);return w;}
Widget CTK_pixmap_new(int kind,const char *path){Widget w=wnew();snprintf(W_(w)->text,sizeof W_(w)->text,"%s",path);return w;}
TYPE(CTK_window_get_type) TYPE(CTK_fixed_get_type) TYPE(CTK_button_get_type) TYPE(CTK_imagebutton_get_type) TYPE(CTK_pixmap_get_type)
TYPE(gtk_container_get_type) TYPE(gtk_fixed_get_type) TYPE(gtk_label_get_type) TYPE(gtk_range_get_type) TYPE(gtk_misc_get_type)
Widget gtk_type_check_object_cast(Widget w,GType type){return w;}
void gtk_widget_set_name(Widget w,const char *name){snprintf(W_(w)->name,sizeof W_(w)->name,"%s",name);}
static unsigned show_calls;
void gtk_widget_show(Widget w){W_(w)->shown=1;show_calls++;}void gtk_widget_hide(Widget w){W_(w)->shown=0;}
void gtk_widget_set_state(Widget w,int s){W_(w)->state=s;}void gtk_widget_set_sensitive(Widget w,int s){W_(w)->sensitive=s;}
void gtk_widget_destroy(Widget w){W_(w)->name[0]=0;}
VOID(gtk_widget_set_usize,(Widget w,int width,int height)) VOID(gtk_widget_set_uposition,(Widget w,int x,int y))
VOID(gtk_container_add,(Widget w,Widget child)) VOID(gtk_fixed_put,(Widget w,Widget child,int x,int y)) VOID(gtk_fixed_move,(Widget w,Widget child,int x,int y))
void gtk_label_set_text(Widget w,const char *t){snprintf(W_(w)->text,sizeof W_(w)->text,"%s",t);}
void CTK_button_set_text(Widget w,const char *t){gtk_label_set_text(w,t);}
void CTK_pixmap_set(Widget w,const char *p){gtk_label_set_text(w,p);}
VOID(gtk_label_set_justify,(Widget w,int alignment))
VOID(CTK_window_set_layer,(Widget w,int layer)) VOID(CTK_fixed_set_shape,(Widget w,int shape)) VOID(CTK_fixed_set_alpha,(Widget w,int alpha))
VOID(CTK_button_set_shape,(Widget w,int shape)) VOID(CTK_imagebutton_set_bgpixmap,(Widget w,int state,const char *path))
Widget CTK_vscrollbar_new(void *adjustment){return wnew();} void *gtk_adjustment_new(float v,float lo,float hi,float step,float page,float size){return (void *)1;}
static float adj_value;static int adj_sets;void gtk_adjustment_set_value(void *a,float v){(void)a;adj_value=v;adj_sets++;}
VOID(gtk_range_set_adjustment,(Widget w,void *adjustment)) VOID(gtk_misc_set_alignment,(Widget w,float x,float y))
unsigned int g_timeout_add(unsigned int interval,int (*fn)(void *),void *arg){return 1;}
unsigned int gtk_signal_connect(Widget w,const char *name,void (*fn)(Widget,void *),void *arg){return 1;}
#pragma GCC diagnostic pop

static unsigned checks;
static void put(const char *path,const char *text){FILE *f=fopen(path,"w");assert(f);assert(fputs(text,f)>=0);assert(!fclose(f));}
static char *slurp(const char *path){static char b[1<<16];FILE *f=fopen(path,"r");size_t n;if(!f)return 0;n=fread(b,1,sizeof b-1,f);fclose(f);b[n]=0;return b;}
static const char *text_of(Widget w){return W_(w)->text;}
/* ---- engage's style owner, played by the test ---------------------------------------------------
 * Its state: d_style (the look), d_yours (Your style), d_status ("generation usb fp pos ..."). Before
 * every room tick it publishes them as the STYLE topic (the documents as its own blobs, every
 * component at that generation, SAVED on attachment 1 when usb is 1, else NOT_SAVED), then hands
 * over the answer to a request taken by answer_save (DONE carrying that generation, or REFUSED). */
static char tag[64],look_doc[400],yours_doc[400];   /* the documents of the last request, as files */
static unsigned applied_only=~0u,last_base;          /* what a publication takes of a request; the request's base */
static struct ub_bus_peer engage_self;               /* engage's incarnation: this process */
static uint32_t eng_epoch=1;                        /* its STYLE epoch (a restart: another one) */
static struct { struct ub_bus_blob_ref ref; char text[1<<16]; size_t n; int have; } eng_doc[2];
static struct { int have; uint32_t ticket; uint8_t state; int32_t result; } eng_answer;
static int eng_look_unknown;   /* engage has a look it could not publish yet: no ref, known bit clear */
static void engage_doc(unsigned i,const char *path,struct ub_bus_blob_ref *out){
 char *t=slurp(path);size_t n=t?strlen(t):0;
 if(!t||!n){if(eng_doc[i].have)ub_bus_blob_drop(&eng_doc[i].ref);eng_doc[i].have=0;memset(out,0,sizeof *out);return;}
 if(!eng_doc[i].have||n!=eng_doc[i].n||memcmp(t,eng_doc[i].text,n)){
  if(eng_doc[i].have)ub_bus_blob_drop(&eng_doc[i].ref);
  memcpy(eng_doc[i].text,t,n);eng_doc[i].n=n;
  assert(!ub_bus_blob_put(eng_doc[i].text,(uint32_t)n,&eng_doc[i].ref));eng_doc[i].have=1;
 }
 *out=eng_doc[i].ref;
}
/* The client never reaches engage here: an answered ticket leaves its queue as if sent (abandoned:
 * the room has its answer already and ignores the ticket's later event). */
static void engage_took(uint32_t ticket){(void)ub_bus_abandon(&hl.client,ticket);ub_ui_bus_sync(&hl.bus);}
static void engage_publish(void){
 struct ub_style_topic t;uint8_t body[UB_STYLE_TOPIC_BYTES];unsigned gen=0,usb=0;int fp=122,pos=-8;char *st=slurp(d_status);
 if(st)(void)sscanf(st,"%u %u %d %d",&gen,&usb,&fp,&pos);
 memset(&t,0,sizeof t);t.epoch=eng_epoch;t.generation=gen;t.font_percent=(int16_t)fp;t.position=(int16_t)pos;
 engage_doc(0,d_style,&t.look);engage_doc(1,d_yours,&t.yours);
 if(!ub_style_ref_zero(&t.look))t.look_hash=0x5eed0000u|(uint32_t)eng_doc[0].n;
 t.known=3;   /* engage read the stick (absent documents included) */
 if(eng_look_unknown){memset(&t.look,0,sizeof t.look);t.look_hash=0;t.known&=~1u;}
 for(unsigned i=0;i<UB_STYLE_C_COUNT;i++){
  t.comp[i].version=gen;t.comp[i].saved=gen?(usb?UB_STORE_SAVED_V:1u):UB_SYS_SAVED_NONE;
  t.comp[i].reason=gen&&!usb?UB_STORE_W_NO_MEDIA:0;t.comp[i].media_gen=gen&&usb?1u:0u;
 }
 ub_style_topic_put(body,&t);
 hl.ready=1;hl.server=engage_self;
 room_style_topic(body,sizeof body);
 if(eng_answer.have){uint8_t done[UB_SYS_DONE_BYTES];eng_answer.have=0;ub_sys_done_put(done,gen);engage_took(eng_answer.ticket);room_style_answer(eng_answer.ticket,eng_answer.state,eng_answer.result,done,sizeof done);}
}
/* The document a request carried (which 0 look, 1 Your style), written to path; 0 when none. */
static int sent_doc(int which,const char *path){
 static char b[1<<16];int32_t n;
 const struct ub_bus_blob_ref *ref=which?&ro_m.sent_yours:&ro_m.sent_look;
 if(ub_style_ref_zero(ref))return 0;
 n=ub_bus_blob_get(&engage_self,ref,b,sizeof b-1);assert(n>=0);b[n]=0;
 put(path,b);return 1;
}
static char *sent_look_text(void){static char path[300];snprintf(path,sizeof path,"%s.sent",d_next);return sent_doc(0,path)?slurp(path):0;}
/* Take the room's request in flight: 0 when there is none; else its ticket, with what it carries.
 * code 0 or 1: admitted (DONE at the next publication, whose status says what became of it on the
 * stick), the documents published as applied_only allows; code 2: refused. */
static unsigned answer_save(unsigned *what,int *fp,int *pos,int code){
 if(!ro_m.wait||eng_answer.have)return 0;
 *what=ro_m.what;*fp=ro_m.sent_fp;*pos=ro_m.sent_pos;last_base=ro_m.base;
 snprintf(tag,sizeof tag,"req%u",ro_m.ticket);
 snprintf(look_doc,sizeof look_doc,"%s.%s",d_next,tag);snprintf(yours_doc,sizeof yours_doc,"%s.%s",d_ynext,tag);
 /* a request carries the documents it names, as blobs */
 assert(!(*what&UB_STYLE_W_LOOK)||sent_doc(0,look_doc));assert(!(*what&UB_STYLE_W_YOURS)||sent_doc(1,yours_doc));
 if(code!=2&&(*what&applied_only&UB_STYLE_W_LOOK)){char *t=slurp(look_doc);assert(t);put(d_style,t);}   /* published (a copy: the tests read the request's own document) */
 if(code!=2&&(*what&applied_only&UB_STYLE_W_YOURS)){char *t=slurp(yours_doc);assert(t);put(d_yours,t);}
 /* admitted: a new generation, Classic's pair as sent (a case may write the status again after) */
 if(code!=2){unsigned gen=0,usb=0;int f=122,q=-8;char line[96],*st=slurp(d_status);
  if(st)(void)sscanf(st,"%u %u %d %d",&gen,&usb,&f,&q);
  if(*what&UB_STYLE_W_CLASSIC){f=*fp;q=*pos;}
  snprintf(line,sizeof line,"%u %u %d %d admitted\n",gen+1,code?0u:1u,f,q);put(d_status,line);}
 eng_answer.have=1;eng_answer.ticket=ro_m.ticket;eng_answer.state=code==2?UB_BUS_M_REFUSED:UB_BUS_M_DONE;eng_answer.result=code==2?UB_SYS_R_VALUE:0;
 return ro_m.ticket;
}
/* engage publishes what the case wrote before the room opens, as it would have long before */
#define room_open(x) (engage_publish(),room_open(x))
/* The request's answer never comes (the client gave up, or engage restarted): LOST. */
static void lose_answer(void){if(ro_m.wait){uint32_t t=ro_m.ticket;engage_took(t);room_style_answer(t,UB_BUS_M_LOST,0,0,0);}}
static void key(unsigned k){overlay_key(k);}
static void tick(unsigned n){while(n--){seconds++;engage_publish();room_tick(1);}}
/* engage's answer to the request it took, handed over before (without) the topic of its generation: the order of the
 * real bus (DONE is sent before the commit publishes) */
static void engage_answer(void){
 if(eng_answer.have){uint8_t done[UB_SYS_DONE_BYTES];unsigned gen=0,usb=0;char *st=slurp(d_status);
  if(st)(void)sscanf(st,"%u %u",&gen,&usb);
  eng_answer.have=0;ub_sys_done_put(done,gen);engage_took(eng_answer.ticket);room_style_answer(eng_answer.ticket,eng_answer.state,eng_answer.result,done,sizeof done);}
}
/* room ticks with no publication between them */
static void tick_quiet(unsigned n){while(n--){seconds++;room_tick(1);}}
/* every request out answered (admitted, saved) and its topic read: a scene starts from a settled room */
static void room_settle(void){unsigned w;int f,q,k;for(k=0;k<4;k++){answer_save(&w,&f,&q,0);tick(1);}}
/* the engine's view for the room (ROOM_ENGINE through the link, sub_link_fake.h): alive 0, no topic of a live engine */
static void engine(const char *profile,const char *subs,int alive){
 if(!sl_test_send)fl_reset();
 if(!sub_link_up())fl_up(1);
 sl.room_engine.profile=!strcmp(profile,"hdr")?UB_SUB_RP_HDR:!strcmp(profile,"dv")?UB_SUB_RP_DV:!strcmp(profile,"sdr")?UB_SUB_RP_SDR:UB_SUB_RP_UNKNOWN;
 sl.room_engine.subtitles=!strcmp(subs,"pgs")?UB_SUB_RS_PGS:!strcmp(subs,"text")?UB_SUB_RS_TEXT:UB_SUB_RS_OFF;
 sl.room_engine.canvas=1;sl.have_room_engine=alive;
}
/* the room's last ROOM_PREVIEW (sub_link_fake.h): its facts, and its look as the engine reads it (the blob of this
 * process, which plays the room); 0 when none was sent */
static int pv_facts(struct ub_sub_room_preview *f){return fl_room.n&&!ub_sub_room_preview_get(fl_room.body,sizeof fl_room.body,f);}
static char *pv(void){
 static char b[UB_BUS_BLOB_MAX+1];struct ub_sub_room_preview f;int32_t n;
 if(!pv_facts(&f))return 0;
 if(ub_bus_blob_none(&f.look)){b[0]=0;return b;}
 n=ub_bus_blob_get(&engage_self,&f.look,b,sizeof b-1);if(n<0)return 0;
 b[n]=0;return b;
}

/* Subtitle Settings: stock modelled with its real drawing semantics (stock 1.82):
 *  - 0x1877c4: the mask hides 0x5c-0x5f without a file; an unknown type (0x7e) is 0;
 *  - 0x187f18 for page 0xb from the rewritten table, through the row-state hook;
 *  - 0x188e4c's page loop: 0 hidden, 1/2 set_state(4), 3 set_state(0), the focused row
 *    set_sensitive(1) + prelight; GTK 1.2: set_state(4) is set_sensitive(0), and
 *    set_state(0) cannot bring back an insensitive widget (propagate_state keeps 4);
 *  - 0x18886c(page, 1): every state from the hook; old 1/2 -> 3 set_sensitive(1). */
static uint32_t sp_ctx[0x3400/4];
static unsigned sp_routed;
static int sp_file_on;
static struct { int sens,state,shown; } sp_w[15];
static void *sp_get_ctx(int res){return res==0x27?sp_ctx:0;}
static unsigned int sp_stock_state(unsigned int t,int pg,unsigned int a,unsigned int b){
 (void)pg;(void)a;(void)b;
 if(t==0x0b||t==0x4f||t==0x5a||t==0x5b)return 3u;
 if(t>=0x5c&&t<=0x5f)return sp_file_on?3u:0u;
 return 0u;
}
static struct descriptor *sp_r(void){return (struct descriptor *)((char *)sp_ctx+SP_PAGE*SP_PAGE_STRIDE+ROW_OFF);}
static void sp_gtk_state(unsigned i,int st){if(st==4){sp_w[i].sens=0;sp_w[i].state=4;}else if(sp_w[i].sens)sp_w[i].state=st;}
/* External Subtitle's value as the page shows it (0x191bb4 into its row), and a status the
 * Helper publishes in the middle of a re-ask (between the value and the row states): -1 none */
static char sp_ext_shown[32];static int sp_publish_mid=-1;
static void sp_helper_status(int enabled);
static unsigned int sp_stock_builder(int pg){
 static const unsigned char table[]={0x0b,0x5f,0x7e,0x5d,0x5e,0x4f,0x5a,0x5b,0x5c,0xff};
 struct descriptor *r=(struct descriptor *)((char *)sp_ctx+(unsigned)pg*SP_PAGE_STRIDE+ROW_OFF);unsigned i,n=0,live=0;
 *field(sp_ctx,SELECT_OFF+(unsigned)pg*4u)=0xff;
 for(i=0;table[i]!=0xff;i++){
  unsigned st=ub_hook_row_state(table[i],pg,0,0);
  if(!st)continue;
  r[n].id=table[i];r[n].type=table[i]>=0x71?0u:1u;r[n].label=table[i]>=0x71?0x309u:0x1200u+table[i];r[n].state=st;r[n].child=-1;
  if(st!=2u){live++;if(n<*field(sp_ctx,SELECT_OFF+(unsigned)pg*4u))*field(sp_ctx,SELECT_OFF+(unsigned)pg*4u)=n;}
  n++;
 }
 *field(sp_ctx,COUNT_OFF+(unsigned)pg*4u)=n;*field(sp_ctx,ENABLED_OFF+(unsigned)pg*4u)=live;
 for(i=0;i<15;i++){sp_w[i].sens=1;sp_w[i].state=0;sp_w[i].shown=0;}   /* the page's new window */
 for(i=0;i<n;i++)if(r[i].id==0x5f){unsigned k;ub_hook_ext_text(sp_ext_shown,&k);}   /* and its values */
 return n;
}
static void sp_stock_refresh(void){
 unsigned i,n=*field(sp_ctx,COUNT_OFF+SP_PAGE*4u),sel=*field(sp_ctx,SELECT_OFF+SP_PAGE*4u);struct descriptor *r=sp_r();
 for(i=0;i<n;i++){
  sp_w[i].shown=r[i].state!=0;
  if(r[i].state==1u||r[i].state==2u)sp_gtk_state(i,4);
  else if(r[i].state==3u)sp_gtk_state(i,0);
 }
 if(*field(sp_ctx,PAGE_OFF)==SP_PAGE&&sel<n){sp_w[sel].sens=1;sp_w[sel].state=2;}
}
/* External Subtitle's value as the page shows it (0x191bb4 into its row), and a status the
 * Helper publishes in the middle of a re-ask (between the value and the row states): -1 none */
static void sp_stock_page_refresh(int pg,int requery){
 unsigned i,n=*field(sp_ctx,COUNT_OFF+(unsigned)pg*4u),k;struct descriptor *r=sp_r();
 if(!*field(sp_ctx,SP_WINDOW_OFF+(unsigned)pg*4u)||!requery)return;
 for(i=0;i<n;i++)if(r[i].id==0x5f)ub_hook_ext_text(sp_ext_shown,&k);
 if(sp_publish_mid>=0){sp_helper_status(sp_publish_mid);sp_publish_mid=-1;}
 for(i=0;i<n;i++){
  unsigned st=ub_hook_row_state(r[i].id,pg,0,0),old=r[i].state;
  if((old==1u||old==2u)&&st==3u){sp_w[i].sens=1;sp_w[i].state=0;}
  r[i].state=st;
 }
}
static int sp_stock_router(void){sp_routed++;return 7;}
static void sp_stock_ext_text(char *out,unsigned int *kind){strcpy(out,"stock");if(kind)*kind=1;}
/* libmulang's lookup as the payload imports it: stock's On / Off texts */
const char *gettext_ppro2(unsigned int id){return id==0xb03u?"On":id==0xb02u?"Off":"";}
/* drawn as a live row: sensitive (or the focus) */
static int sp_drawn_live(unsigned i){return sp_w[i].sens;}
static Widget sp_buttons[15];
static Widget sp_lookup(Widget win,const char *name){unsigned k;(void)win;if(strncmp(name,"smngbr_base_btn_",16))return 0;k=(unsigned)atoi(name+16);return k>=1&&k<=15?sp_buttons[k-1]:0;}
/* the Helper's status (external_subtitles), External On or Off */
/* the Helper's status: a file (sp_file_on: its engine runs it) and External On */
/* (the link to the engine is up with a STATUS of playback 1, sub_link_fake.h) */
static void sp_helper_status(int enabled){
 struct ub_sub_status *st;
 if(!sl_test_send)fl_reset();
 fl_up(1);st=fl_status();memset(st,0,sizeof *st);st->play_gen=1;
 st->flags=enabled?UB_SUB_F_ENABLED:0;
 if(sp_file_on){st->flags|=UB_SUB_F_ACTIVE;snprintf(st->current,sizeof st->current,"/mnt/usb/sub/a.srt");}
}
/* a Helper core behind links.h (UB_SYNC_LINK_CORE): applies a preview at once, keeps the
 * saved value, restores it on CANCEL of an edit still open; "off": not linked. As the live-edit
 * owner's core: a COMMIT out (pending) owns the edit, so BEGIN is UNAVAILABLE until its receipt,
 * and a CANCEL meanwhile waits for it and is dropped when the COMMIT ended the edit; an edit that
 * is over (saved, applied but not saved) ignores a CANCEL; a refused COMMIT leaves it open */
static int core_on,core_down,core_commit_pending,core_commit_unsaved,core_commit_unconfirmed,core_commit_refused,core_want_cancel,core_lost,core_edit;
static struct ub_sync_state core;static int core_saved;static unsigned core_last=99;
int test_sync_core(unsigned int op,int value,struct ub_sync_state *out){
 if(!core_on)return UB_SYNC_UNLINKED;    /* as a build without the core */
 if(core_down)return UB_SYNC_UNAVAILABLE;
 core_last=op;
 if(!core.pending)core_want_cancel=0;     /* the COMMIT's receipt ended the edit: nothing to cancel */
 if(op==UB_SYNC_BEGIN&&(core.pending||core_want_cancel))return UB_SYNC_UNAVAILABLE;
 if(op==UB_SYNC_CANCEL&&core.pending){core_want_cancel=1;*out=core;return 0;}
 switch(op){
 case UB_SYNC_BEGIN:core_edit=1;core.refused=core.not_saved=core.unconfirmed=0;break;
 case UB_SYNC_PREVIEW:core.ms=value;core.gen++;core.refused=0;break;
 case UB_SYNC_LINE:core.ms+=value*1230;core.gen++;core.refused=0;break;
 case UB_SYNC_COMMIT:
  core.refused=core_commit_refused;core.pending=core_commit_pending;
  if(core.refused)break;   /* not saved, the edit still open */
  core_saved=core.ms;core.not_saved=core_commit_unsaved;core.unconfirmed=core_commit_unconfirmed;
  if(!core.pending)core_edit=0;
  break;
 case UB_SYNC_CANCEL:if(core_edit){core.ms=core_saved;core.gen++;}core_edit=0;break;   /* an edit that is over stays as it is */
 default:break;
 }
 *out=core;out->lost=core_lost;return 0;
}
/* a Helper core behind links.h (UB_ENC_LINK_CORE): the record of the current file; a SET
 * waits for the next QUERY, which settles it (enc_settle 1 APPLIED: the record follows; 2
 * REFUSED; 0 stays pending); "off": not linked */
static int enc_on,enc_down,enc_settle=1,enc_sets,enc_set_settles;static uint32_t enc_pid=100;static uint32_t enc_set_enc,enc_set_flags;static struct ub_enc_state enc_core;
int test_enc_core(unsigned int op,uint32_t enc,uint32_t flags,const struct ub_enc_choice *offer,struct ub_enc_state *out){
 if(!enc_on)return UB_ENC_UNLINKED;
 if(enc_down)return UB_ENC_UNAVAILABLE;
 if(op==UB_ENC_SET){
  /* as sub_link.c's encoding core: a SET settles the one still out first and is then
   * admitted at once */
  if(enc_core.pending&&enc_settle&&enc_set_settles){enc_core.pending=0;enc_core.seq++;enc_core.outcome=enc_settle==1?UB_ENC_OUT_APPLIED:UB_ENC_OUT_REFUSED;}
  if(enc_core.pending)return UB_ENC_UNAVAILABLE;
  assert(offer&&!memcmp(offer->key,enc_core.rec.key,32));
  enc_sets++;enc_set_enc=enc;enc_set_flags=flags;enc_core.pending=1;
 }else if(enc_core.pending&&enc_settle){
  enc_core.pending=0;enc_core.seq++;enc_core.outcome=enc_settle==1?UB_ENC_OUT_APPLIED:UB_ENC_OUT_REFUSED;
  if(enc_settle==1){enc_core.rec.chosen=enc_set_enc;enc_core.rec.flags&=~UB_ENC_ASK;enc_core.rec.seq++;}
 }
 *out=enc_core;return 0;
}
/* a record: La.mere.2014.FR.srt read as CP1250 (a tie), CP1252 second, a Hebrew reading third */
static void enc_record(uint32_t seq,uint32_t flags,unsigned char k){
 struct ub_enc_choice *r=&enc_core.rec;
 memset(&enc_core,0,sizeof enc_core);enc_core.have=1;
 r->seq=seq;r->session=1;memset(r->key,k,32);
 enc_core.server=enc_pid;   /* the engine incarnation the core reports the offer of */
 ui_copy(r->path,"/mnt/usb/La.mere.2014.FR.srt",sizeof r->path);r->detected=4;r->flags=flags;r->count=3;r->asked=2;
 r->cand[0].enc=4;ui_copy(r->cand[0].sample,"Ma m\xc4\x8dre arrive demain.",UB_ENC_SAMPLE);
 r->cand[1].enc=6;ui_copy(r->cand[1].sample,"Ma m\xc3\xa8re arrive demain.",UB_ENC_SAMPLE);
 r->cand[2].enc=18;ui_copy(r->cand[2].sample,"Ma m\xd7\x98re arrive demain.",UB_ENC_SAMPLE);
}
/* a window registration the CTK refuses (a build that fails after CTK_window_new) */
static unsigned refused_regs;static int refuse_reg(Widget w){(void)w;refused_regs++;return -1;}
/* a window that only holds the slot */
static int occ_opened(void *self,uint32_t gen){(void)self;(void)gen;return 0;}
static void occ_key(void *self,uint32_t gen,uint32_t key,struct ub_ov_action *act){(void)self;(void)gen;(void)key;(void)act;}
static void occ_closed(void *self,uint32_t gen,uint32_t end){(void)self;(void)gen;(void)end;}
int main(void){
 char dir[]="/tmp/ub820-room-ui-XXXXXX",*p;unsigned what,ids[HELPER_ROWS];int fp,pos;
 struct rm_doc *chk=malloc(sizeof *chk);
 assert(chk&&mkdtemp(dir));
#define PATH(v,n) snprintf(v,sizeof v,"%s/%s",dir,n)
 PATH(d_style,"style.cfg");PATH(d_yours,"yours.cfg");PATH(d_next,"style.next");PATH(d_ynext,"yours.next");PATH(d_status,"style.status");
 PATH(d_request,"style.request");
 PATH(d_fonts,"fonts.index");PATH(d_font,"font_");
 mkdir(UB_BUS_ROOT,0700);mkdir(UB_BUS_BLOB_DIR,0700);
 {uint64_t b=0;assert(!ub_bus_proc_birth((uint32_t)getpid(),&b));engage_self.pid=(uint32_t)getpid();engage_self.birth=b;engage_self.role=UB_BUS_ROLE_ENGAGE;}
 slot_start();   /* the overlay manager: every window is a modal of its slot */

 /* the Helper page: the room is its first row while External Subtitles is on */
 m.extsub=1;assert(helper_rows(ids)>=2&&ids[0]==H_ROOM&&ids[1]==H_REGION);   /* no brightness row */
 put(d_style,"# my notes\n[subtitle_style]\npreset = classic\n[style.hdr]\ntext.brightness = 70%  ; bright TV\n");
 assert(!strcmp(room_summary(),"Classic"));checks++;

 /* open, during an HDR10 film, the engine drawing styles */
 put(d_status,"3 1 122 -8 loaded\n");engine("hdr","text",1);
 room_open(0);assert(rs.open&&rs.engine&&rs.output==OUT_HDR&&rs.usb&&rs.tab==RT_LOOKS&&rs.look_focus==0);
 {struct ub_sub_room_preview f;assert(sl.room_open&&pv_facts(&f)&&f.seq&&f.profile==UB_SUB_RP_HDR&&f.plate==0&&f.font_percent==122&&f.position==-8);}
 p=pv();assert(p&&strstr(p,"# my notes\n"));
 assert(rm_doc_parse(chk,p,(uint32_t)strlen(p))==RM_DOC_OK&&chk->problems==0);checks++;
 /* the footer names brightness of what is watched: HDR here, 70 % */
 assert(!strcmp(text_of(rs.w.keytext[1]),"Brightness 70%")&&!strcmp(text_of(rs.w.out_lbl),"HDR10"));
 assert(strstr(text_of(rs.w.tile_cap[0]),"\xe2\x97\x8f Classic"));checks++;

 /* focus is the preview: Cinema Box shown, the look in use unchanged */
 key(KEY_RIGHT);key(KEY_RIGHT);key(KEY_RIGHT);key(KEY_RIGHT);
 assert(rs.look_focus==4&&!strcmp(ro_m.doc.preset,"classic")&&W_(rs.w.tile_focus[4])->shown&&!W_(rs.w.tile_focus[0])->shown);
 p=pv();assert(strstr(p,"preset = cinema-box")&&strstr(p,"text.brightness = 70%"));checks++;
 key(KEY_BACK);assert(rs.look_focus==0);p=pv();assert(strstr(p,"preset = classic"));
 /* OK takes it: the file's notes stay, brightness stays */
 key(KEY_RIGHT);key(KEY_RIGHT);key(KEY_RIGHT);key(KEY_RIGHT);key(KEY_OK);
 assert(!strcmp(ro_m.doc.preset,"cinema-box")&&ro_applied()==4&&strstr(text_of(rs.w.tile_cap[4]),"\xe2\x97\x8f"));checks++;

 /* GREEN: the HDR profile's brightness, the panel hidden */
 key(KEY_GREEN);assert(rs.popup==RP_HUD&&!W_(rs.w.win)->shown&&strstr(text_of(rs.w.pw[0]),"HDR"));
 key(KEY_LEFT);key(KEY_LEFT);key(KEY_DOWN);assert(rm_get(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,0,0)==58&&W_(rs.w.pw[2])->progress==58);
 key(KEY_BACK);assert(rs.popup==RP_NONE&&rm_get(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,0,0)==70);
 key(KEY_GREEN);key(KEY_RIGHT);key(KEY_OK);assert(rm_get(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,0,0)==71&&W_(rs.w.win)->shown);checks++;

 /* saved 2 s after the last change, through the helper */
 tick(1);assert(!ro_m.wait);tick(2);assert(ro_m.wait);   /* 2 s after the last change, not before */
 assert(answer_save(&what,&fp,&pos,0)&&what==UB_STYLE_W_LOOK);
 p=slurp(look_doc);assert(p&&strstr(p,"# my notes\n")&&strstr(p,"preset = cinema-box\n")&&strstr(p,"text.brightness = 71%  ; bright TV\n"));
 put(d_status,"4 1 122 -8 saved\n");tick(1);assert(!ro_m.wait&&ro_m.generation==4);checks++;

 /* Adjust: Size moves font.size of the look (fixed size), Height the margin (9 px steps) */
 key(KEY_UP);key(KEY_RIGHT);assert(rs.tab==RT_ADJUST&&rs.focus==RF_HEADER);
 key(KEY_DOWN);key(KEY_DOWN);assert(rs.focus==RF_BODY&&rs.adj_sel==RA_SIZE);
 key(KEY_RIGHT);assert(rm_get(&ro_m.doc,RM_SCOPE_BASE,RMK_SIZE,0,0)==ro_div(RM_PX(54)*105,100)&&!strcmp(text_of(rs.w.adj_barv[RA_SIZE]),"105%"));
 assert(ro_custom()&&ro_applied()==RO_YOURS&&strstr(text_of(rs.w.card_text),"Your style\n1 change"));checks++;   /* the card counts the changes (no per-row dots) */
 key(KEY_DOWN);key(KEY_DOWN);key(KEY_DOWN);key(KEY_DOWN);assert(rs.adj_sel==RA_HEIGHT&&!strcmp(text_of(rs.w.adj_boxl[RA_HEIGHT]),"+0"));
 key(KEY_RIGHT);key(KEY_RIGHT);assert(!strcmp(text_of(rs.w.adj_boxl[RA_HEIGHT]),"+2")&&(rm_get(&ro_m.doc,RM_SCOPE_BASE,RMK_MARGIN_V,0,0)>>1)==RM_PX(160+18));
 /* OK: move mode, RETURN puts it back */
 key(KEY_OK);assert(rs.popup==RP_MOVE&&!W_(rs.w.win)->shown);key(KEY_UP);key(KEY_UP);assert(!strcmp(text_of(rs.w.pw[1]),"+4"));
 key(KEY_BACK);assert(rs.popup==RP_NONE&&!strcmp(text_of(rs.w.adj_boxl[RA_HEIGHT]),"+2"));checks++;
 /* the card: Your style, how far from the look */
 assert(strstr(text_of(rs.w.card_text),"Your style\n2 changes"));
 /* Edge: one choice, several keys */
 key(KEY_UP);key(KEY_UP);assert(rs.adj_sel==RA_EDGE&&!strcmp(text_of(rs.w.adj_boxl[RA_EDGE]),"Box per line"));
 key(KEY_RIGHT);assert(!strcmp(text_of(rs.w.adj_boxl[RA_EDGE]),"Box, one block")&&rm_get(&ro_m.doc,RM_SCOPE_BASE,RMK_BOX_MODE,0,0)==1);checks++;
 /* Colour: the list previews the focused swatch, OK takes it */
 key(KEY_DOWN);key(KEY_OK);assert(rs.popup==RP_COLOUR&&rs.pop_sel==0);key(KEY_RIGHT);
 p=pv();assert(strstr(p,"text.color = #F2EEE0"));assert(rm_get(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0,0)==0xFFFFFF);
 key(KEY_OK);assert(rm_get(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0,0)==0xF2EEE0&&!strcmp(text_of(rs.w.adj_boxl[RA_COLOUR]),"Warm white"));checks++;
 /* Font: the player's fonts; a bold face is bold */
 key(KEY_UP);key(KEY_UP);key(KEY_UP);key(KEY_UP);assert(rs.adj_sel==RA_FONT);key(KEY_OK);assert(rs.popup==RP_FONT&&rs.pop_sel==2);   /* Nimbus Sans */
 key(KEY_UP);p=pv();assert(strstr(p,"font.family = rom:F015T-Bold"));
 {unsigned k;for(k=0;k<48;k++)assert(!rs.w.pw[k]||!strstr(text_of(rs.w.pw[k]),"Polish"));}   /* a player font's facts: no language line */
 key(KEY_OK);
 assert(rm_get(&ro_m.doc,RM_SCOPE_BASE,RMK_WEIGHT,0,0)==700&&!strcmp(text_of(rs.w.adj_boxl[RA_FONT]),"Player font Bold"));checks++;
 /* the fonts that come with Helper: offered once the helper has put them in place */
 key(KEY_OK);assert(rs.popup==RP_FONT&&rs.pop_sel==1&&rs.bundled==0);
 {unsigned k,seen=0;for(k=0;k<48;k++)if(rs.w.pw[k]&&!strcmp(text_of(rs.w.pw[k]),"Come with UB820 Helper"))seen=1;assert(seen);}
 key(KEY_DOWN);key(KEY_DOWN);assert(rs.pop_sel==3);   /* Letter Gothic; the disabled Helper fonts are skipped */
 key(KEY_DOWN);assert(rs.pop_sel==0);key(KEY_BACK);
 {char path[400];snprintf(path,sizeof path,"%sAtkinsonHyperlegible-Regular.ttf",d_font);put(path,"in place");}
 tick(1);assert(rs.bundled==4u);
 key(KEY_OK);key(KEY_DOWN);key(KEY_DOWN);key(KEY_DOWN);assert(rs.pop_sel==UB_ST_ROM_FONTS+2);   /* F015T Bold, Nimbus, Letter Gothic, Atkinson (Noto, Liberation not in place) */
 /* the font's facts: its file name only (no language line) */
 {unsigned k,seen=0,lang=0;for(k=0;k<48;k++)if(rs.w.pw[k]){if(!strcmp(text_of(rs.w.pw[k]),"AtkinsonHyperlegible-Regular.ttf"))seen=1;if(strstr(text_of(rs.w.pw[k]),"Polish"))lang=1;}assert(seen&&!lang);}
 p=pv();assert(strstr(p,"font.family = bundled:AtkinsonHyperlegible"));   /* the look already draws with ft213 */
 key(KEY_OK);assert(!strcmp(text_of(rs.w.adj_boxl[RA_FONT]),"Atkinson Hyperlegible")&&rm_get(&ro_m.doc,RM_SCOPE_BASE,RMK_WEIGHT,0,0)==400);checks++;
 /* a font only the styled rasterizer has: picked over a look that names the player's, the
  * look moves to it; a document too large to write never hashes as "no error" */
 {struct rm_doc *d=&ro_scratch;rm_doc_new(d);assert(!rm_set_text(d,RM_SCOPE_BASE,RMK_BACKEND,"fw2311"));
  assert(!ro_apply_font(d,RM_SCOPE_BASE,"bundled:NotoSans")&&rm_get(d,RM_SCOPE_BASE,RMK_BACKEND,0,0)==2);
  rm_doc_new(d);assert(!ro_apply_font(d,RM_SCOPE_BASE,"rom:NimbusSans")&&rm_get(d,RM_SCOPE_BASE,RMK_BACKEND,0,0)==2);
  assert(ro_doc_hash(d)!=0&&ro_doc_hash(d)!=RO_HASH_UNWRITABLE);checks++;}

 /* Details: the HDR scope; the dot marks its own values; RED gives a value back */
 key(KEY_UP);key(KEY_RIGHT);key(KEY_RIGHT);assert(rs.hsel==RH_SCOPE);key(KEY_OK);assert(rs.popup==RP_SCOPE);
 key(KEY_DOWN);key(KEY_DOWN);key(KEY_OK);assert(rs.scope==2&&!strcmp(text_of(rs.w.scope_btn),"Applies to: HDR"));
 key(KEY_LEFT);assert(rs.tab==RT_DETAILS);key(KEY_DOWN);assert(rs.focus==RF_GROUPS&&rs.grp==RG_TEXT);key(KEY_OK);
 {unsigned i;for(i=0;i<8;i++)key(KEY_DOWN);}assert(rs.det_sel==8);   /* text.brightness */
 assert(strstr(text_of(rs.w.det_info),"[style.hdr]  text.brightness = 71%"));
 {unsigned r=rs.det_sel-rs.det_first;assert(W_(rs.w.det_mark[r])->shown&&W_(rs.w.det_bar[r])->shown&&W_(rs.w.det_bar[r])->progress==71);}
 key(KEY_RED);assert(rm_from(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS)==RM_SCOPE_PRESET&&strstr(text_of(rs.w.det_info),"text.brightness = native"));checks++;
 /* RED on a group: confirmation, Cancel by default */
 key(KEY_BACK);assert(rs.focus==RF_GROUPS);
 rm_set_text(&ro_m.doc,RM_SCOPE_HDR,RMK_TEXT_COLOR,"#FFE14D");key(KEY_RED);assert(rs.popup==RP_CONFIRM&&rs.pop_sel==1);
 assert(!strcmp(text_of(rs.w.pw[1]),"1 setting goes back to All screens."));key(KEY_OK);assert(rm_from(&ro_m.doc,RM_SCOPE_HDR,RMK_TEXT_COLOR)==RM_SCOPE_HDR);
 key(KEY_RED);key(KEY_LEFT);key(KEY_OK);assert(rm_from(&ro_m.doc,RM_SCOPE_HDR,RMK_TEXT_COLOR)==RM_SCOPE_BASE);checks++;

 /* Your style goes aside when another look is taken (digit 1 = Classic) */
 assert(!ro_m.have_yours||ro_custom());
 key(KEY_DIGIT1);assert(rs.tab==RT_LOOKS&&!strcmp(ro_m.doc.preset,"classic")&&!ro_custom()&&ro_m.have_yours&&ro_m.dirty_yours&&ro_m.yours_valid);
 assert(W_(rs.w.tile_digit[RO_YOURS])->shown);checks++;
 /* and comes back with digit 8 at once, before any save: the room keeps it */
 key(KEY_DIGIT1+RO_YOURS);assert(!strcmp(ro_m.doc.preset,"cinema-box")&&ro_custom()&&rm_get(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0,0)==0xF2EEE0);checks++;

 /* the save carries both files */
 tick(3);{unsigned base0=ro_m.base;
 assert(answer_save(&what,&fp,&pos,1)&&what==(UB_STYLE_W_LOOK|UB_STYLE_W_YOURS)&&last_base==base0);
 p=slurp(yours_doc);assert(p&&strstr(p,"preset = cinema-box")&&strstr(p,"box.mode = block")&&strstr(p,"text.color = #F2EEE0")&&!strstr(p,"brightness"));
 /* engage admits the request whole (one STYLE_SAVE, all or nothing); the stick did not take it:
  * not saved, nothing sent again (the store carries it), the base is the admitted generation */
 put(d_status,"5 0 122 -8 not saved to USB (no stick)\n");tick(1);assert(!rs.usb&&ro_m.base==5u&&!ro_m.retry&&!ro_m.wait);
 put(d_status,"6 0 122 -8 not saved to USB (no stick)\n");tick(1);assert(!ro_m.retry&&!ro_m.wait);}checks++;

 /* PLAYBACK INFO: the saved look, with the native banner */
 {unsigned n0=fl_room.n;key(KEY_INFO);assert(rs.compare&&!W_(rs.w.win)->shown&&!strcmp(text_of(rs.w.pw[0]),"Saved look")&&fl_room.n==n0+1u);}
 key(KEY_INFO);assert(!rs.compare);
 /* 0: clean view, any key back */
 key(KEY_DIGIT0);assert(rs.clean&&!W_(rs.w.win)->shown);key(KEY_UP);assert(!rs.clean&&W_(rs.w.win)->shown);checks++;
 /* OPTION: the tools; Back to Classic asks first */
 /* (the engine's link is up: a film plays, its own plate first) */
 key(KEY_EXIT);assert(rs.popup==RP_TOOLS&&!strcmp(text_of(rs.w.pw[0]),"Plate: Film"));key(KEY_OK);assert(rs.plate==1&&rs.popup==RP_TOOLS&&!strcmp(text_of(rs.w.pw[0]),"Plate: Night city"));
 key(KEY_DOWN);key(KEY_DOWN);key(KEY_DOWN);key(KEY_DOWN);key(KEY_OK);assert(rs.popup==RP_CONFIRM&&!strcmp(text_of(rs.w.pw[0]),"Back to Classic?"));
 key(KEY_LEFT);key(KEY_OK);assert(!strcmp(ro_m.doc.preset,"classic")&&!ro_custom());checks++;

 /* no engine that draws styles: Classic only, one line says so */
 engine("hdr","text",0);tick(1);assert(!rs.engine&&rs.output==OUT_NONE);
 assert(!strcmp(text_of(rs.w.notice_w),"No subtitle file is playing. Select a subtitle file first.")&&W_(rs.w.notice_w)->shown);
 assert(!W_(rs.w.tile_digit[3])->shown&&strstr(text_of(rs.w.tile[3]),"look3_X"));
 key(KEY_DIGIT1+3);assert(!strcmp(ro_m.doc.preset,"classic"));
 key(KEY_GREEN);assert(rs.popup==RP_NONE&&!W_(rs.w.keytext[1])->sensitive);   /* GREEN as the Brightness row: engine only */
 /* Classic's own size and height: the player's font_percent and position */
 /* a disabled control is skipped as CTK skips an insensitive widget: the tiles, the header
  * (Details and the scope have nothing to change), the rows */
 key(KEY_LEFT);key(KEY_RIGHT);assert(rs.look_focus==0);
 key(KEY_UP);assert(rs.focus==RF_HEADER&&rs.hsel==RT_LOOKS);key(KEY_RIGHT);assert(rs.hsel==RT_ADJUST);
 key(KEY_RIGHT);assert(rs.hsel==RT_ADJUST&&rs.tab==RT_ADJUST&&!W_(rs.w.tabw[RT_DETAILS])->sensitive&&!W_(rs.w.scope_btn)->sensitive);
 key(KEY_DOWN);assert(rs.focus==RF_BODY&&rs.adj_sel==RA_SIZE&&!W_(rs.w.adj_name[RA_FONT])->sensitive);key(KEY_RIGHT);assert(ro_m.font_percent==128);
 key(KEY_DOWN);assert(rs.adj_sel==RA_HEIGHT);key(KEY_RIGHT);assert(ro_m.position==-7&&!strcmp(text_of(rs.w.adj_boxl[RA_HEIGHT]),"+1"));
 key(KEY_DOWN);assert(rs.adj_sel==RA_HEIGHT);key(KEY_UP);assert(rs.adj_sel==RA_SIZE);
 key(KEY_UP);assert(rs.focus==RF_HEADER&&rs.hsel==RT_ADJUST);   /* Font is never reached */
 key(KEY_DOWN);assert(rs.adj_sel==RA_SIZE);checks++;

 /* NETFLIX closes the room, saved, and opens the Helper page (the preview ends: ROOM_STOP naming its last seq; the
  * key lease shows the Helper page) */
 {unsigned st=fl_room.stops;struct ub_sub_room_preview f;assert(pv_facts(&f));
  key(KEY_NETFLIX);assert(!rs.open&&!sl.room_open&&fl_room.stops==st+1u&&fl_room.stop_seq==f.seq&&m.active&&m.overlay&&m.kind==PAGE_HELPER&&ovm.kind==UB_OV_KIND_HELPER);}
 key(KEY_NETFLIX);assert(!m.active);
 /* a request still out when it closed is answered; the closed room's timer sends the rest */
 {int found=0,k;for(k=0;k<3&&!found;k++){if(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_CLASSIC)&&fp==128&&pos==-7)found=1;tick(1);}
  assert(found&&!ro_m.wait&&!ro_m.dirty);}checks++;

 /* the OPTIONS entry hands stock an OPTION press: only a key event of the known form */
 {uint32_t ev[16]={0},*evp=ev;void *old=ub_event;ub_event=&evp;ev[7]=2;ev[8]=0x36;ev[12]=KEY_OK;
  assert(event_key_slot()==&ev[12]);ev[8]=0x35;assert(!event_key_slot());ub_event=0;assert(!event_key_slot());ub_event=old;checks++;}

 /* one request in flight; what changes meanwhile waits for its answer and goes
  * in the next request, made against what the helper confirmed */
 engine("hdr","text",1);put(d_status,"6 1 122 -8 saved\n");put(d_style,"[subtitle_style]\npreset = classic\n");
 room_open(0);assert(rs.open&&rs.engine&&!ro_m.doc_locked&&!ro_m.wait);
 key(KEY_DIGIT1+1);tick(3);assert(ro_m.wait);
 {unsigned first=ro_m.ticket;
  key(KEY_DIGIT1+2);tick(3);assert(ro_m.wait&&ro_m.ticket==first);   /* nothing new while the first is out */
  assert(answer_save(&what,&fp,&pos,0)==first&&(what&UB_STYLE_W_LOOK));p=slurp(look_doc);assert(p&&strstr(p,"preset = soft-grey"));
  tick(1);assert(ro_m.wait&&ro_m.ticket!=first);   /* answered: the newer look goes at once */
  assert(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_LOOK));p=slurp(look_doc);assert(p&&strstr(p,"preset = clean"));}
 tick(1);assert(!ro_m.wait&&!ro_m.dirty);checks++;
 /* a value changed and changed back while its request is out is sent again */
 key(KEY_DIGIT1);tick(3);assert(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_LOOK));tick(1);assert(!ro_m.wait);   /* Classic: Size is font_percent */
 key(KEY_UP);key(KEY_RIGHT);key(KEY_DOWN);key(KEY_DOWN);assert(rs.adj_sel==RA_SIZE);
 {int before=ro_m.font_percent;
  assert(ro_native_size(ro_edit_scope()));{
   key(KEY_RIGHT);tick(3);assert(ro_m.wait&&ro_m.sent_fp!=before);key(KEY_LEFT);assert(ro_m.font_percent==before);
   assert(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_CLASSIC));tick(3);   /* 2 s after the change back */
   assert(ro_m.wait);assert(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_CLASSIC)&&fp==before);tick(1);assert(!ro_m.wait);
  }}
 /* a request the helper refuses for good is reported and kept, never retried as it is
  * (also not after the room closes); the next change sends the draft again */
 key(KEY_UP);key(KEY_UP);key(KEY_LEFT);key(KEY_DOWN);assert(rs.tab==RT_LOOKS);key(KEY_DIGIT1+3);tick(3);assert(answer_save(&what,&fp,&pos,2)&&(what&UB_STYLE_W_LOOK));
 tick(3);assert(!ro_m.wait&&ro_m.refused&&strstr(rs.notice,"not accepted"));
 key(KEY_DIGIT1+2);tick(3);assert(ro_m.wait&&!ro_m.refused);assert(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_LOOK));tick(1);assert(!ro_m.wait);checks++;
 /* an edit made while the refused request was out is not stranded by that refusal:
  * it goes in its own request; the refusal notice stays with a kept draft across close and open */
 key(KEY_DIGIT1+3);tick(3);assert(ro_m.wait);
 key(KEY_DIGIT1+1);assert(!ro_m.refused);
 assert(answer_save(&what,&fp,&pos,2));tick(1);assert(!ro_m.refused);
 tick(3);assert(ro_m.wait);assert(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_LOOK));tick(1);assert(!ro_m.wait);
 key(KEY_DIGIT1+3);tick(3);assert(answer_save(&what,&fp,&pos,2));tick(3);assert(ro_m.refused&&!ro_m.wait);
 room_close();tick(3);assert(!ro_m.wait);room_open(0);
 {char b[160];assert(ro_m.refused&&ro_notice_text(b,sizeof b)&&strstr(b,"not accepted"));}
 key(KEY_DIGIT1+2);tick(3);assert(answer_save(&what,&fp,&pos,0));tick(1);assert(!ro_m.wait&&!ro_m.refused);checks++;
 /* a STALE refusal (another engage) is sent again only on the new engage's snapshot */
 key(KEY_DIGIT1+3);tick(3);assert(ro_m.wait);
 {uint32_t t=ro_m.ticket;assert(answer_save(&what,&fp,&pos,2));eng_answer.result=UB_SYS_R_STALE;(void)t;}
 tick(3);assert(!ro_m.wait&&!ro_m.refused&&ro_m.retry);   /* the same epoch: held */
 eng_epoch++;tick(1);assert(ro_m.wait&&ro_m.sent_epoch==eng_epoch);
 assert(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_LOOK));tick(1);assert(!ro_m.wait);checks++;
 /* a save whose parts were saved on two attachments says so (W4), not a plain saved */
 {char b[160],keep_notice[sizeof rs.notice];struct ub_style_topic keep=ro_topic;unsigned w=ro_m.saved_what;
  memcpy(keep_notice,rs.notice,sizeof rs.notice);rs.notice[0]=0;
  ro_m.saved_what=UB_STYLE_W_LOOK|UB_STYLE_W_CLASSIC;
  ro_topic.comp[UB_STYLE_C_LOOK].version=ro_topic.comp[UB_STYLE_C_CLASSIC].version=ro_m.saved_gen;
  ro_topic.comp[UB_STYLE_C_LOOK].saved=ro_topic.comp[UB_STYLE_C_CLASSIC].saved=UB_STORE_SAVED_V;
  ro_topic.comp[UB_STYLE_C_LOOK].media_gen=1;ro_topic.comp[UB_STYLE_C_CLASSIC].media_gen=2;
  rs.usb=ro_saved_view();assert(rs.usb&&ro_notice_text(b,sizeof b)&&!strcmp(b,"Saved on different USB sticks"));
  /* W4: a save settled SAVED on one stick says "Saved"; pending, or superseded by a newer save, says nothing */
  ro_topic.comp[UB_STYLE_C_CLASSIC].media_gen=1;assert(ro_notice_text(b,sizeof b)&&!strcmp(b,"Saved"));
  ro_topic.comp[UB_STYLE_C_CLASSIC].saved=UB_SYS_SAVED_NONE;rs.usb=ro_saved_view();assert(!rs.usb&&(!ro_notice_text(b,sizeof b)||strcmp(b,"Saved")));
  ro_topic.comp[UB_STYLE_C_CLASSIC].saved=UB_STORE_SAVED_V;ro_topic.comp[UB_STYLE_C_LOOK].version=ro_m.saved_gen+1;
  rs.usb=ro_saved_view();assert(!ro_notice_text(b,sizeof b)||strcmp(b,"Saved"));
  ro_topic=keep;ro_m.saved_what=w;rs.usb=ro_saved_view();memcpy(rs.notice,keep_notice,sizeof rs.notice);}
 checks++;
 /* GREEN's RETURN gives back exactly the value it found, also 45 % (no sentinel) */
 rm_set_text(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,"45%");
 key(KEY_GREEN);key(KEY_LEFT);assert(rm_get(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,0,0)==44);key(KEY_BACK);
 assert(rm_from(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS)==RM_SCOPE_HDR&&rm_get(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,0,0)==45);
 /* and it stays on the scope it opened with when the output changes meanwhile */
 key(KEY_GREEN);engine("sdr","text",1);tick(1);key(KEY_RIGHT);key(KEY_OK);
 assert(rm_get(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,0,0)==46&&rm_from(&ro_m.doc,RM_SCOPE_BASE,RMK_BRIGHTNESS)==RM_SCOPE_PRESET);checks++;
 /* closed with a save on its way, opened again at once: the room starts from that edit */
 key(KEY_DIGIT1+5);key(KEY_NETFLIX);assert(!rs.open&&ro_m.wait);key(KEY_NETFLIX);   /* the Helper page closes again */
 room_open(0);assert(rs.open&&!strcmp(ro_m.doc.preset,"yellow"));
 assert(answer_save(&what,&fp,&pos,0));tick(1);assert(!ro_m.wait);room_close();checks++;
 /* a saved look the room cannot read is never written over: Classic only, the file kept */
 put(d_style,"[subtitle_style]\npreset = yellow\n\xff\xfe broken\n");
 room_open(0);assert(rs.open&&ro_m.doc_locked&&!ro_styles()&&strstr(text_of(rs.w.notice_w),"cannot be read here"));
 key(KEY_DIGIT1+4);assert(!strcmp(ro_m.doc.preset,"classic"));   /* no look taken */
 key(KEY_UP);key(KEY_RIGHT);key(KEY_DOWN);assert(rs.adj_sel==RA_SIZE);key(KEY_RIGHT);assert(ro_m.font_percent==128);   /* Classic's size still works (Font skipped) */
 tick(3);assert(answer_save(&what,&fp,&pos,0)&&what==UB_STYLE_W_CLASSIC&&fp==128);
 p=slurp(d_style);assert(p&&strstr(p,"preset = yellow"));room_close();checks++;
 /* A look engage has but could not publish (no ref, known bit clear) is not "no look": never an empty
  * document the room could save over it; once published, the room opens it */
 put(d_style,"[subtitle_style]\npreset = yellow\n");tick(3);
 room_open(0);assert(rs.open&&!ro_m.doc_locked&&!ro_m.dirty&&!ro_m.wait&&!strcmp(ro_m.doc.preset,"yellow"));room_close();   /* a clean room first */
 eng_look_unknown=1;engage_publish();
 assert(ub_style_ref_zero(&ro_topic.look)&&!(ro_topic.known&1u));
 room_open(0);assert(rs.open&&ro_m.doc_locked&&!ro_styles()&&!ro_base_ok);
 key(KEY_DIGIT1+4);assert(!strcmp(ro_m.doc.preset,"classic"));
 tick(3);assert(!answer_save(&what,&fp,&pos,0)||!(what&UB_STYLE_W_LOOK));room_close();
 eng_look_unknown=0;engage_publish();
 room_open(0);assert(rs.open&&!ro_m.doc_locked&&ro_base_ok&&!strcmp(ro_m.doc.preset,"yellow"));room_close();checks++;
 /* no answer at all (the outcome unknown) after a value was changed back:
  * the value as it is now is sent again, although it equals the old confirmed one */
 put(d_style,"[subtitle_style]\npreset = classic\n");engine("hdr","text",1);tick(1);   /* the last answer read first */
 room_open(0);assert(rs.open&&!ro_m.wait&&!ro_m.doc_locked);
 {int base=ro_m.saved_fp;
  key(KEY_UP);key(KEY_RIGHT);key(KEY_DOWN);key(KEY_DOWN);assert(rs.adj_sel==RA_SIZE);key(KEY_RIGHT);tick(3);assert(ro_m.wait&&ro_m.sent_fp!=base);
  key(KEY_LEFT);assert(ro_m.font_percent==base);
  lose_answer();tick(1);   /* no answer (the client gave up): the outcome unknown */
  assert(ro_m.retry&UB_STYLE_W_CLASSIC||ro_m.wait);
  {int found=0,k;for(k=0;k<4&&!found;k++){if(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_CLASSIC)&&fp==base)found=1;tick(3);}assert(found);}
  assert(!ro_m.retry);}
 room_close();checks++;
 /* Details with the engine: the settings of a box that is off are disabled and skipped;
  * switching the box on brings them back */
 room_open(0);assert(rs.open&&ro_styles()&&!ro_get(RM_SCOPE_BASE,RMK_BOX_ON));
 key(KEY_UP);key(KEY_RIGHT);key(KEY_RIGHT);assert(rs.tab==RT_DETAILS&&W_(rs.w.tabw[RT_DETAILS])->sensitive);
 key(KEY_DOWN);assert(rs.focus==RF_GROUPS&&rs.grp==RG_TEXT);
 key(KEY_DOWN);key(KEY_DOWN);key(KEY_DOWN);assert(rs.grp==RG_BOX);
 key(KEY_OK);assert(rs.focus==RF_BODY&&rs.det_sel==0&&W_(rs.w.det_name[0])->sensitive&&!W_(rs.w.det_name[1])->sensitive&&!W_(rs.w.det_box[3])->sensitive);
 key(KEY_DOWN);assert(rs.det_sel==0);key(KEY_RIGHT);assert(ro_get(RM_SCOPE_BASE,RMK_BOX_ON)==1);   /* only Box itself acts */
 assert(W_(rs.w.det_name[1])->sensitive);key(KEY_DOWN);assert(rs.det_sel==1);
 key(KEY_UP);key(KEY_OK);assert(!ro_get(RM_SCOPE_BASE,RMK_BOX_ON));key(KEY_DOWN);assert(rs.det_sel==0);
 /* the Text group: Size waits for the fixed size; the Layout margins for the canvas */
 key(KEY_BACK);key(KEY_UP);key(KEY_UP);key(KEY_UP);assert(rs.grp==RG_TEXT);key(KEY_OK);key(KEY_DOWN);
 assert(rs.det_sel==RMK_SIZE_MODE);key(KEY_DOWN);assert(rs.det_sel==RMK_WEIGHT);   /* font.size skipped: native size */
 room_close();checks++;
 /* the room's previews over a new connection to the engine (another READY): the picture is sent again; the room's
  * end stops it once (ROOM_STOP), and a preview sent over the link's own session names this process's seq */
 {int k;for(k=0;k<3;k++){answer_save(&what,&fp,&pos,0);tick(1);}assert(!ro_m.wait&&!ro_m.dirty&&!ro_m.retry);}   /* the last scene's save answered */
 put(d_style,"[subtitle_style]\npreset = classic\n");put(d_status,"20 1 122 -8 saved\n");engine("hdr","text",1);
 room_open(0);assert(rs.open&&ro_styles());
 {unsigned n0=fl_room.n;struct ub_sub_room_preview f0,f1;assert(pv_facts(&f0));
  tick(1);assert(fl_room.n==n0);                       /* nothing changed: nothing sent */
  on_link(UB_BUS_LINK_READY,1);tick(1);                /* a new connection (resumed): the engine may have lost it */
  assert(fl_room.n==n0+1u&&pv_facts(&f1)&&f1.seq==f0.seq+1u);
  /* the latest picture not taken (ABANDONED: never admitted): sent again at the next tick */
  {struct ub_bus_outcome o;uint32_t t=fl_room.ticket;memset(&o,0,sizeof o);o.ticket=t;o.state=UB_BUS_M_ABANDONED;tk_note(&o);fl_room.ticket=0;
   tick(1);assert(fl_room.n==n0+2u);}}
 checks++;
 /* the room's Stop is owed until the engine has it: refused locally (a full queue), it goes at the next pump with the
  * room's last seq; while the link is down it waits for the same engine; another engine never had the preview */
 {struct ub_sub_room_preview f;unsigned st=fl_room.stops,g=rs.gen;assert(pv_facts(&f));
  fl_refuse_send=1;room_close();assert(!rs.open&&!ub_ov_current(&ovm,g)&&fl_room.stops==st&&sl.stop_want);
  fl_refuse_send=0;subtitle_links_pump();assert(fl_room.stops==st+1u&&fl_room.stop_seq==f.seq);
  {struct ub_bus_outcome o;memset(&o,0,sizeof o);o.ticket=fl_last.ticket;o.state=UB_BUS_M_LOST;tk_note(&o);}   /* lost: owed again */
  fl_down();subtitle_links_pump();assert(fl_room.stops==st+1u);                     /* down: kept */
  fl_up(1);subtitle_links_pump();assert(fl_room.stops==st+2u&&fl_room.stop_seq==f.seq);   /* the same engine: sent */
  {struct ub_bus_outcome o;memset(&o,0,sizeof o);o.ticket=fl_last.ticket;o.state=UB_BUS_M_DONE;tk_note(&o);}
  subtitle_links_pump();assert(fl_room.stops==st+2u&&!sl.stop_want);               /* answered: nothing owed */
  room_open(0);assert(rs.open);room_close();assert(sl.stop_want);
  {unsigned s2=fl_room.stops;struct ub_bus_outcome o;memset(&o,0,sizeof o);o.ticket=fl_last.ticket;o.state=UB_BUS_M_LOST;tk_note(&o);
   fl_new_engine(1);subtitle_links_pump();assert(fl_room.stops==s2&&!sl.stop_want);}   /* another engine: nothing owed */
  engine("hdr","text",1);room_open(0);assert(rs.open);}
 checks++;
 /* a look published while the room has a draft (TEXT's GREEN during playback): what the
  * draft did not change takes the published value, the draft's own edit stays */
 assert(!rm_set_value(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0xFFE14D,0));ro_changed();
 put(d_style,"[subtitle_style]\npreset = classic\n[style.hdr]\ntext.brightness = 60%\n");put(d_status,"21 1 122 -8 saved\n");
 tick(1);
 assert(rm_get(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,0,0)==60&&rm_get(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0,0)==0xFFE14D&&ro_m.known_gen==21u&&ro_m.dirty);
 tick(3);assert(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_LOOK));
 p=slurp(d_style);assert(p&&strstr(p,"text.brightness = 60%")&&strstr(p,"text.color = #FFE14D"));
 put(d_status,"22 1 122 -8 saved\n");tick(1);assert(!ro_m.wait&&!ro_m.dirty);
 /* the helper merged GREEN into the room's own save: the draft takes it, nothing is sent back */
 assert(!rm_set_value(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0xF2EEE0,0));ro_changed();
 tick(3);assert(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_LOOK));
 p=slurp(d_style);assert(p);{char merged[600];snprintf(merged,sizeof merged,"%s",p);
  {char *b=strstr(merged,"text.brightness = 60%");assert(b);memcpy(b,"text.brightness = 55%",21);}
  put(d_style,merged);}
 put(d_status,"23 1 122 -8 saved\n");tick(1);tick(1);
 assert(rm_get(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,0,0)==55&&rm_get(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0,0)==0xF2EEE0);
 tick(3);assert(!ro_m.wait);   /* the draft equals what was published: no request */
 /* the rebase replays the draft's edits onto the published look, which keeps its
  * comments and unknown keys */
 room_open(0);assert(rs.open&&!ro_m.wait&&!ro_m.dirty);
 assert(!rm_set_value(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0xFFE14D,0));ro_changed();
 put(d_style,"# saved by GREEN\n[subtitle_style]\npreset = classic\n[style.hdr]\ntext.brightness = 62%\nfuture.key = 3\n");put(d_status,"30 1 122 -8 saved\n");
 tick(3);assert(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_LOOK));
 p=slurp(look_doc);assert(p&&strstr(p,"# saved by GREEN")&&strstr(p,"future.key = 3")&&strstr(p,"text.brightness = 62%")&&strstr(p,"text.color = #FFE14D"));
 put(d_status,"31 1 122 -8 saved\n");tick(1);assert(!ro_m.wait&&!ro_m.dirty);checks++;
 /* CLASS-2: the room ends with a draft while a newer look was published: closed() marks the
  * room closed before it saves, so the save's rebase never draws the closing room */
 assert(!rm_set_value(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0xF2EEE0,0));ro_changed();
 put(d_style,"[subtitle_style]\npreset = classic\n[style.hdr]\ntext.brightness = 64%\n");put(d_status,"33 1 122 -8 saved\n");engage_publish();
 {unsigned s0=show_calls,g=rs.gen;
  room_close();
  assert(!rs.open&&!ub_ov_current(&ovm,g)&&show_calls==s0&&!sl.room_open);
  assert(rm_get(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,0,0)==64&&rm_get(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0,0)==0xF2EEE0);   /* rebased, then saved */
  assert(ro_m.wait&&answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_LOOK));
  put(d_status,"34 1 122 -8 saved\n");tick(1);assert(!ro_m.wait&&!ro_m.dirty);
  room_open(0);assert(rs.open);checks++;}
 /* the save's redraw after a rebase rebuilds the panel and the rebuild fails: the room
  * ends inside that save (its teardown saves once); the outer save sends nothing more */
 assert(!rm_set_value(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0xFFE14D,0));ro_changed();
 put(d_style,"[subtitle_style]\npreset = classic\n[style.hdr]\ntext.brightness = 66%\n");put(d_status,"35 1 122 -8 saved\n");engage_publish();
 {unsigned c0=ro_m.ticket;
  rs.built_h=-1;fail_window_new=1;ro_save();fail_window_new=0;
  assert(!rs.open&&ovm.last_end==UB_OV_END_LOST&&ro_m.wait&&ro_m.ticket==c0+1);   /* exactly one request */
  assert(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_LOOK));
  put(d_status,"36 1 122 -8 saved\n");tick(1);assert(!ro_m.wait&&!ro_m.dirty);
  room_open(0);assert(rs.open);checks++;}
 /* a look reverted while its request is out, the answer lost although the
  * helper published it: the revert survives (the request's look is the base) */
 key(KEY_DIGIT1+1);tick(3);assert(ro_m.wait&&(ro_m.what&UB_STYLE_W_LOOK));
 {char *t=sent_look_text();assert(t&&strstr(t,"preset = soft-grey"));put(d_style,t);}   /* engage publishes it */
 key(KEY_DIGIT1);assert(!strcmp(ro_m.doc.preset,"classic"));
 put(d_status,"32 1 122 -8 saved\n");
 lose_answer();tick(1);   /* no answer: the outcome unknown */
 {int found=0,k;for(k=0;k<4&&!found;k++){if(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_LOOK)){p=slurp(look_doc);found=p&&strstr(p,"preset = classic")!=0;assert(found);}tick(3);}assert(found);}
 tick(1);assert(!ro_m.wait&&!strcmp(ro_m.doc.preset,"classic"));checks++;
 /* Details, UP past the first live row goes back to the groups */
 key(KEY_UP);key(KEY_UP);key(KEY_RIGHT);key(KEY_RIGHT);assert(rs.tab==RT_DETAILS);key(KEY_DOWN);key(KEY_OK);assert(rs.focus==RF_BODY&&rs.det_sel==0);
 key(KEY_UP);assert(rs.focus==RF_GROUPS);checks++;
 /* an open popup whose control goes disabled closes; GREEN gives back what it found */
 key(KEY_UP);key(KEY_LEFT);key(KEY_DOWN);assert(rs.tab==RT_ADJUST&&rs.focus==RF_BODY);
 rs.adj_sel=RA_COLOUR;key(KEY_OK);assert(rs.popup==RP_COLOUR);
 engine("hdr","text",0);tick(1);assert(!rs.engine&&rs.popup==RP_NONE);
 engine("hdr","text",1);tick(1);assert(rs.engine);
 {int32_t before=rm_get(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,0,0);
  key(KEY_GREEN);key(KEY_LEFT);assert(rs.popup==RP_HUD&&rm_get(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,0,0)!=before);
  engine("hdr","text",0);tick(1);assert(rs.popup==RP_NONE&&rm_get(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,0,0)==before);}
 checks++;
 /* Looks with the applied look disabled (Your style, no engine): RETURN goes to
  * the header instead of bouncing */
 room_close();{int k;for(k=0;k<3;k++){answer_save(&what,&fp,&pos,0);tick(1);}}
 put(d_style,"[subtitle_style]\npreset = classic\n[style]\ntext.color = #FFE14D\n");put(d_status,"40 1 122 -8 saved\n");
 room_open(0);assert(rs.open&&!rs.engine&&ro_applied()==RO_YOURS&&rs.tab==RT_LOOKS&&rs.look_focus==0);
 key(KEY_BACK);assert(rs.focus==RF_HEADER);room_close();checks++;
 /* every value bar maps its control's own range, empty at the minimum and full
  * at the maximum; a press moves 5 % on the grid and reaches both ends; the text is the bar's */
 {int k;for(k=0;k<3;k++){answer_save(&what,&fp,&pos,0);tick(1);}}
 put(d_style,"[subtitle_style]\npreset = classic\n");put(d_status,"50 1 122 -8 saved\n");engine("sdr","text",0);
 room_open(1);assert(rs.open&&!rs.engine&&rs.tab==RT_ADJUST&&rs.adj_sel==RA_SIZE);   /* Brightness is off: Size */
 assert(ro_m.font_percent==122&&!strcmp(text_of(rs.w.adj_barv[RA_SIZE]),"100%")&&W_(rs.w.adj_bar[RA_SIZE])->progress==53);   /* the native default */
 {static const char *const up[]={"105%","110%","115%","120%","123%","123%"};unsigned k;
  for(k=0;k<6;k++){key(KEY_RIGHT);assert(!strcmp(text_of(rs.w.adj_barv[RA_SIZE]),up[k]));}
  assert(ro_m.font_percent==150&&W_(rs.w.adj_bar[RA_SIZE])->progress==100);}   /* the maximum: full */
 key(KEY_LEFT);assert(!strcmp(text_of(rs.w.adj_barv[RA_SIZE]),"120%"));
 {unsigned k;for(k=0;k<12;k++)key(KEY_LEFT);}
 assert(ro_m.font_percent==90&&!strcmp(text_of(rs.w.adj_barv[RA_SIZE]),"74%")&&W_(rs.w.adj_bar[RA_SIZE])->progress==0);   /* the minimum: empty */
 key(KEY_RIGHT);assert(!strcmp(text_of(rs.w.adj_barv[RA_SIZE]),"75%"));
 room_close();checks++;
 /* the shared mapping itself, and a fixed size: 50..200 % of the look's own */
 assert(ro_fill(0,0,100)==0&&ro_fill(100,0,100)==100&&ro_fill(-1,0,100)==0&&ro_fill(300,0,100)==100&&ro_fill(5,0,10)==50&&ro_fill(7,7,7)==100);
 assert(ro_fill(128,0,255)==50&&ro_fill(255,0,255)==100);
 engine("sdr","text",1);put(d_style,"[subtitle_style]\npreset = cinema-box\n");put(d_status,"51 1 122 -8 saved\n");
 {int k;for(k=0;k<3;k++){answer_save(&what,&fp,&pos,0);tick(1);}}
 room_open(1);assert(rs.open&&ro_styles()&&!ro_native_size(ro_edit_scope()));
 rs.adj_sel=RA_SIZE;ro_render();assert(!strcmp(text_of(rs.w.adj_barv[RA_SIZE]),"100%")&&W_(rs.w.adj_bar[RA_SIZE])->progress==33);
 {unsigned k;for(k=0;k<40;k++)key(KEY_RIGHT);}
 assert(!strcmp(text_of(rs.w.adj_barv[RA_SIZE]),"200%")&&W_(rs.w.adj_bar[RA_SIZE])->progress==100);
 {unsigned k;for(k=0;k<40;k++)key(KEY_LEFT);}
 assert(!strcmp(text_of(rs.w.adj_barv[RA_SIZE]),"50%")&&W_(rs.w.adj_bar[RA_SIZE])->progress==0);
 /* Brightness: 0 % empty, the player's own level (100 %) full */
 rs.adj_sel=RA_BRIGHT;ro_render();assert(W_(rs.w.adj_bar[RA_BRIGHT])->progress==100&&!strcmp(text_of(rs.w.adj_barv[RA_BRIGHT]),"100%"));
 assert(!rm_set_value(&ro_m.doc,ro_bright_scope(),RMK_BRIGHTNESS,0,0));ro_render();
 assert(W_(rs.w.adj_bar[RA_BRIGHT])->progress==0&&!strcmp(text_of(rs.w.adj_barv[RA_BRIGHT]),"0%"));
 room_close();checks++;
 /* Compare takes the look and Classic's pair as one snapshot: engage's STYLE
  * topic names both, and its look blob is that very look (no window between a file and a status) */
 {int k;for(k=0;k<3;k++){answer_save(&what,&fp,&pos,0);tick(1);}}
 {static const char look_y[]="[subtitle_style]\npreset = yellow\n";
  put(d_style,look_y);put(d_status,"60 1 130 -3 saved\n");
  room_open(0);assert(rs.open);
  key(KEY_INFO);assert(rs.compare&&!rs.compare_wait);p=pv();
  {struct ub_sub_room_preview f;assert(p&&pv_facts(&f)&&f.font_percent==130&&f.position==-3&&strstr(p,"preset = yellow"));}
  key(KEY_INFO);assert(!rs.compare);
  /* no look document: Classic with the topic's pair */
  unlink(d_style);put(d_status,"62 1 122 -8 saved\n");engage_publish();
  key(KEY_INFO);assert(rs.compare&&!rs.compare_wait);p=pv();{struct ub_sub_room_preview f;assert(p&&pv_facts(&f)&&f.font_percent==122);}
  key(KEY_INFO);assert(!rs.compare);room_close();checks++;}
 /* the base is the published bytes as read (a [style] setting kept) */
 {int k;for(k=0;k<3;k++){answer_save(&what,&fp,&pos,0);tick(1);}}
 engine("hdr","text",1);
 {static const char pub[]="[style]\ntext.color = #FFE14D\n";
  put(d_style,pub);put(d_status,"70 1 122 -8 saved\n");room_open(0);assert(rs.open&&!ro_m.wait);
  assert(ro_base_ok&&ro_base_n==strlen(pub)&&!memcmp(ro_base_text,pub,ro_base_n));
  /* the published look drops the colour while the room edits something else: the colour goes */
  assert(!rm_set_text(&ro_m.doc,RM_SCOPE_BASE,RMK_OUTLINE_WIDTH,"2px"));ro_changed();
  put(d_style,"[subtitle_style]\npreset = classic\n");put(d_status,"71 1 122 -8 saved\n");
  tick(3);assert(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_LOOK));
  p=slurp(look_doc);assert(p&&!strstr(p,"#FFE14D")&&strstr(p,"outline.width = 2px"));
  put(d_status,"72 1 122 -8 saved\n");tick(1);assert(!ro_m.wait);room_close();checks++;}
 /* a request that expired unapplied while another look was published: the
  * draft's own edit (since the old base) survives */
 {int k;for(k=0;k<3;k++){answer_save(&what,&fp,&pos,0);tick(1);}}
 put(d_style,"[subtitle_style]\npreset = classic\n");put(d_status,"80 1 122 -8 saved\n");room_open(0);assert(rs.open&&!ro_m.dirty);
 assert(!rm_set_value(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0xFFE14D,0));ro_changed();
 tick(3);assert(ro_m.wait&&(ro_m.what&UB_STYLE_W_LOOK));   /* B goes, never applied */
 put(d_style,"[subtitle_style]\npreset = classic\n[style.hdr]\ntext.brightness = 64%\n");put(d_status,"81 1 122 -8 saved\n");   /* C: GREEN */
 lose_answer();tick(1);   /* B never answered */
 {int found=0,k;for(k=0;k<4&&!found;k++){if(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_LOOK)){p=slurp(look_doc);found=1;assert(p&&strstr(p,"text.color = #FFE14D")&&strstr(p,"text.brightness = 64%"));}tick(3);}assert(found);}
 tick(1);room_close();checks++;
 /* Outline Style steps away from Classic's and back (it never converts the look) */
 {int k;for(k=0;k<3;k++){answer_save(&what,&fp,&pos,0);tick(1);}}
 put(d_style,"[subtitle_style]\npreset = classic\n");put(d_status,"90 1 122 -8 saved\n");room_open(0);
 key(KEY_UP);key(KEY_RIGHT);key(KEY_RIGHT);key(KEY_DOWN);key(KEY_DOWN);assert(rs.tab==RT_DETAILS&&rs.grp==RG_OUTLINE);
 key(KEY_OK);key(KEY_DOWN);assert(rs.det_sel==1&&ro_det_on(RMK_OUTLINE_MODE));
 key(KEY_RIGHT);assert(ro_get(RM_SCOPE_BASE,RMK_OUTLINE_MODE)==1&&ro_det_on(RMK_OUTLINE_MODE)&&rs.det_sel==1&&ro_get(RM_SCOPE_BASE,RMK_AA)==0);
 key(KEY_LEFT);assert(ro_get(RM_SCOPE_BASE,RMK_OUTLINE_MODE)==0);
 /* All screens: it counts where a screen that takes it from here is Classic otherwise */
 assert(!rm_set_text(&ro_m.doc,RM_SCOPE_HDR,RMK_AA,"full")&&ro_det_on(RMK_OUTLINE_MODE));   /* SDR, DV still Classic */
 assert(!rm_set_text(&ro_m.doc,RM_SCOPE_SDR,RMK_AA,"full")&&!rm_set_text(&ro_m.doc,RM_SCOPE_DV,RMK_AA,"full")&&!ro_det_on(RMK_OUTLINE_MODE));
 room_close();checks++;
 /* Compare does not show a look it cannot read (published meanwhile as one the room
  * refuses): back to the room */
 {int k;for(k=0;k<3;k++){answer_save(&what,&fp,&pos,0);tick(1);}}
 put(d_style,"[subtitle_style]\npreset = yellow\n");put(d_status,"95 1 122 -8 saved\n");room_open(0);
 put(d_style,"[subtitle_style]\npreset = yellow\n\xff\xfe broken\n");put(d_status,"96 1 122 -8 saved\n");engage_publish();
 key(KEY_INFO);assert(!rs.compare);tick(1);assert(W_(rs.w.win)->shown&&!rs.compare_wait);
 room_close();checks++;
 /* engage restarted (another epoch) at the same generation number with another look:
  * the room's draft rebases onto that look before its next save */
 {int k;for(k=0;k<3;k++){answer_save(&what,&fp,&pos,0);tick(1);}}
 put(d_style,"[subtitle_style]\npreset = classic\n");put(d_status,"97 1 122 -8 saved\n");engine("hdr","text",1);
 room_open(0);assert(rs.open&&!ro_m.dirty&&ro_m.known_gen==97u);
 assert(!rm_set_value(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0xFFE14D,0));ro_changed();
 eng_epoch++;put(d_style,"[subtitle_style]\npreset = classic\n[style.hdr]\ntext.brightness = 61%\n");   /* generation 97 again */
 tick(1);assert(ro_m.known_gen==97u&&rm_get(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,0,0)==61&&rm_get(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0,0)==0xFFE14D);
 tick(3);assert(answer_save(&what,&fp,&pos,0)&&(what&UB_STYLE_W_LOOK));p=slurp(look_doc);assert(p&&strstr(p,"text.brightness = 61%")&&strstr(p,"#FFE14D"));
 tick(1);room_close();checks++;
 /* ---- shape S: the room's base, its waits and its
  * re-sends, read from the STYLE_SAVE body the room sent (sent_save) ---- */
 /* done_then_topic (R1, R1b): DONE{101} first, its topic later: the base stays the snapshot the room read, the next
  * request waits for the topic of 101 and is then based on it */
 room_settle();
 put(d_style,"[subtitle_style]\npreset = classic\n");put(d_status,"100 1 122 -8 saved\n");engine("hdr","text",1);
 room_open(0);assert(rs.open&&!ro_m.dirty&&!ro_m.unsaved);
 key(KEY_DIGIT1+1);tick(3);assert(ro_m.wait);
 {struct ub_style_save s=sent_save();assert(s.base_epoch==eng_epoch&&s.base_generation==100u);}
 assert(answer_save(&what,&fp,&pos,0));engage_answer();tick_quiet(1);   /* DONE{101}; the topic is still 100's */
 assert(!ro_m.wait&&ro_m.base==100u&&ro_m.need);
 key(KEY_DIGIT1+2);tick_quiet(3);assert(!ro_m.wait);                    /* R1b: not before the topic of 101 */
 tick(1);assert(ro_m.wait);                                             /* the topic read, then the request */
 {struct ub_style_save s=sent_save();p=sent_look_text();assert(s.base_generation==101u&&p&&strstr(p,"preset = clean"));}
 room_settle();room_close();checks++;
 /* done_before_topic (R1, R4): a room locked on a look engage could not publish yet saves Classic; its DONE{111}
  * comes before the topic of 111, which publishes the look: that topic is new to the room, which opens */
 room_settle();
 put(d_style,"[subtitle_style]\npreset = yellow\n");put(d_status,"110 1 122 -8 saved\n");
 eng_look_unknown=1;room_open(0);assert(rs.open&&ro_m.doc_locked);
 {int f0=ro_m.font_percent+6;ro_m.font_percent=f0;ro_changed();tick_quiet(3);assert(ro_m.wait&&ro_m.what==UB_STYLE_W_CLASSIC);
  assert(answer_save(&what,&fp,&pos,0)&&fp==f0);engage_answer();tick_quiet(1);assert(!ro_m.wait&&ro_m.doc_locked&&!ro_m.dirty);
  eng_look_unknown=0;tick(1);                                           /* the topic of 111: the look readable */
  assert(!ro_m.doc_locked&&!strcmp(ro_m.doc.preset,"yellow")&&ro_m.font_percent==f0);}
 room_close();checks++;
 /* stale_reload_keeps_classic (R1, A23): a Classic save's DONE{121} before its topic: the room never reloads the
  * older snapshot over what engage admitted */
 room_settle();
 put(d_style,"[subtitle_style]\npreset = classic\n");put(d_status,"120 1 122 -8 saved\n");
 room_open(0);assert(rs.open&&!ro_m.doc_locked);
 {int f0=ro_m.font_percent+6;ro_m.font_percent=f0;ro_changed();tick_quiet(3);assert(ro_m.wait&&ro_m.what==UB_STYLE_W_CLASSIC);
  assert(answer_save(&what,&fp,&pos,0)&&fp==f0);engage_answer();
  tick_quiet(1);tick_quiet(1);assert(!ro_m.wait&&ro_m.font_percent==f0&&!ro_m.dirty);
  tick(1);assert(ro_m.font_percent==f0);}
 room_close();checks++;
 /* unknown_waits (R3) and busy_waits (T9): UNKNOWN is no answer: the request and its blobs stay, the room says it
  * waits; given up unadmitted (ABANDONED), the draft goes again as it is, on the same base */
 room_settle();
 put(d_style,"[subtitle_style]\npreset = classic\n");put(d_status,"130 1 122 -8 saved\n");
 room_open(0);key(KEY_DIGIT1+1);tick(3);assert(ro_m.wait);
 {uint32_t t=ro_m.ticket;struct ub_style_save s0=sent_save();char b[160];
  room_style_answer(t,UB_BUS_M_UNKNOWN,0,0,0);tick_quiet(1);
  assert(ro_m.wait&&ro_m.ticket==t&&sent_look_text()&&ro_notice_text(b,sizeof b)&&!strcmp(b,"Subtitle look: waiting for the helper"));
  engage_took(t);room_style_answer(t,UB_BUS_M_ABANDONED,0,0,0);tick(1);
  assert(ro_m.wait&&ro_m.ticket!=t);
  {struct ub_style_save s=sent_save();p=sent_look_text();assert(s.base_generation==s0.base_generation&&p&&strstr(p,"preset = soft-grey"));}}
 room_settle();room_close();checks++;
 /* conflict_keeps_before (R1c): the draft and a newly published look changed the same key: the draft's value goes out
  * under the older base (the stick's 60 % kept as before); after its DONE the next request stands on the result */
 room_settle();
 put(d_style,"[subtitle_style]\npreset = classic\n[style.hdr]\ntext.brightness = 70%\n");put(d_status,"140 1 122 -8 saved\n");
 room_open(0);assert(rs.open&&!ro_m.dirty);
 assert(!rm_set_value(&ro_m.doc,RM_SCOPE_HDR,RMK_BRIGHTNESS,75,0));ro_changed();
 put(d_style,"[subtitle_style]\npreset = classic\n[style.hdr]\ntext.brightness = 60%\n");put(d_status,"141 1 122 -8 saved\n");
 tick(3);assert(ro_m.wait);
 {struct ub_style_save s=sent_save();p=sent_look_text();assert(s.base_epoch==eng_epoch&&s.base_generation==140u&&p&&strstr(p,"text.brightness = 75%"));}
 assert(answer_save(&what,&fp,&pos,0));tick(1);assert(!ro_m.wait&&!ro_m.hold);
 assert(!rm_set_value(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0xFFE14D,0));ro_changed();tick(3);
 {struct ub_style_save s=sent_save();assert(ro_m.wait&&s.base_generation==142u);}
 room_settle();room_close();checks++;
 /* stash_keeps_brightness (R1): Your style set aside and a look taken while GREEN published 60 %: the request is based
  * on the look it merged (GREEN's 60 % in it), although Your style still waits */
 room_settle();
 put(d_style,"[subtitle_style]\npreset = cinema-box\n[style]\ntext.color = #F2EEE0\n");put(d_status,"150 1 122 -8 saved\n");
 room_open(0);assert(rs.open&&ro_custom());
 key(KEY_DIGIT1+2);assert(ro_m.dirty_yours&&!ro_custom()&&!ro_m.wait);
 put(d_style,"[subtitle_style]\npreset = cinema-box\n[style]\ntext.color = #F2EEE0\n[style.hdr]\ntext.brightness = 60%\n");put(d_status,"151 1 122 -8 saved\n");
 tick(3);assert(ro_m.wait&&(ro_m.what&UB_STYLE_W_YOURS)&&(ro_m.what&UB_STYLE_W_LOOK));
 {struct ub_style_save s=sent_save();p=sent_look_text();assert(s.base_generation==151u&&p&&strstr(p,"text.brightness = 60%")&&strstr(p,"preset = clean"));}
 room_settle();room_close();checks++;
 /* new_epoch_base (F6, R1): engage restarted at the same generation number; the room opened on the old topic (its blob
  * gone: locked); the new engage's topic is a new snapshot by its epoch: the room opens on it and is based on it */
 room_settle();
 put(d_style,"[subtitle_style]\npreset = classic\n");put(d_status,"160 1 122 -8 saved\n");
 room_open(0);assert(rs.open&&!ro_m.doc_locked);room_close();
 eng_epoch++;if(eng_doc[0].have){ub_bus_blob_drop(&eng_doc[0].ref);eng_doc[0].have=0;}
 (room_open)(0);assert(rs.open&&ro_m.doc_locked);
 put(d_style,"[subtitle_style]\npreset = yellow\n");tick(1);   /* generation 160 again */
 assert(!ro_m.doc_locked&&!strcmp(ro_m.doc.preset,"yellow"));
 key(KEY_DIGIT1+1);tick(3);
 {struct ub_style_save s=sent_save();assert(ro_m.wait&&s.base_epoch==eng_epoch&&s.base_generation==160u);}
 room_settle();room_close();checks++;
 /* unlock_dirty (R4) and wording_waiting: a look engage could not publish yet: "waiting for the helper", Classic only;
  * the next snapshot with a readable look opens it while Classic's change is still unsaved (kept) */
 room_settle();
 put(d_style,"[subtitle_style]\npreset = yellow\n");put(d_status,"170 1 122 -8 saved\n");
 eng_look_unknown=1;room_open(0);assert(rs.open&&ro_m.doc_locked);
 {char b[160];assert(ro_notice_text(b,sizeof b)&&!strcmp(b,"Subtitle look: waiting for the helper"));}
 {int f0=ro_m.font_percent+6;ro_m.font_percent=f0;ro_changed();
  eng_look_unknown=0;put(d_status,"171 1 122 -8 saved\n");tick(1);
  assert(!ro_m.doc_locked&&!strcmp(ro_m.doc.preset,"yellow")&&ro_m.font_percent==f0&&ro_m.dirty&&!ro_m.wait);
  tick(2);assert(ro_m.wait&&ro_m.what==UB_STYLE_W_CLASSIC&&ro_m.sent_fp==f0);}
 room_settle();room_close();checks++;
 /* tile_never_empty (R4): Your style published but its blob gone before the room read it: the tile takes nothing and
  * previews the look in use, never an empty preset */
 room_settle();
 put(d_style,"[subtitle_style]\npreset = yellow\n");put(d_yours,"[subtitle_style]\npreset = cinema-box\n[style]\ntext.color = #F2EEE0\n");
 put(d_status,"180 1 122 -8 saved\n");
 room_open(0);assert(rs.open&&!ro_custom()&&ro_m.have_yours&&!ro_m.yours_valid);
 ub_bus_blob_drop(&eng_doc[1].ref);eng_doc[1].have=0;
 key(KEY_DIGIT1+RO_YOURS);assert(!strcmp(ro_m.doc.preset,"yellow")&&!ro_m.dirty);
 rs.tab=RT_LOOKS;rs.focus=RF_BODY;rs.look_focus=RO_YOURS;ro_render();p=pv();assert(p&&strstr(p,"preset = yellow"));
 unlink(d_yours);room_settle();room_close();checks++;
 /* restart_resends_admitted (R5, X1): the look engage admitted but never saved (no stick), made from a published look
  * with GREEN's 60 % the stick never got; a new engage reads the stick's older look: the room sends its whole look
  * again under a held base (the stick's bytes kept as before), GREEN's 60 % and its own edit both in it */
 room_settle();
 put(d_style,"[subtitle_style]\npreset = classic\n[style.hdr]\ntext.brightness = 60%\n");put(d_status,"190 0 122 -8 not saved\n");
 room_open(0);assert(rs.open&&!ro_m.dirty);
 assert(!rm_set_value(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0xFFE14D,0));ro_changed();
 tick(3);assert(ro_m.wait&&answer_save(&what,&fp,&pos,1));tick(1);assert(!ro_m.wait&&(ro_m.unsaved&UB_STYLE_W_LOOK));
 eng_epoch++;put(d_style,"[subtitle_style]\npreset = classic\n");put(d_status,"2 1 122 -8 loaded\n");
 engage_publish();assert(ro_rebase(0)==1);                            /* the new engage: the draft goes whole */
 put(d_status,"3 1 122 -8 loaded\n");tick(1);assert(ro_m.wait);         /* a newer snapshot of the same look first */
 {struct ub_style_save s=sent_save();p=sent_look_text();
  assert(s.base_epoch==eng_epoch&&s.base_generation==0u&&(s.what&UB_STYLE_W_LOOK)&&p&&strstr(p,"text.brightness = 60%")&&strstr(p,"#FFE14D"));}
 room_settle();room_close();checks++;
 /* restart_done_after_epoch (R5): engage admitted the look and restarted before the room read the answer: the new
  * engage's topic comes first, then the DONE: the look goes again to the new engage, whole */
 room_settle();
 put(d_style,"[subtitle_style]\npreset = classic\n[style.hdr]\ntext.brightness = 60%\n");put(d_status,"200 0 122 -8 not saved\n");
 room_open(0);assert(!rm_set_value(&ro_m.doc,RM_SCOPE_BASE,RMK_TEXT_COLOR,0xFFE14D,0));ro_changed();
 tick(3);assert(ro_m.wait&&answer_save(&what,&fp,&pos,1));
 eng_epoch++;put(d_style,"[subtitle_style]\npreset = classic\n");put(d_status,"2 1 122 -8 loaded\n");
 tick(1);tick(3);assert(ro_m.wait);
 {struct ub_style_save s=sent_save();p=sent_look_text();
  assert(s.base_epoch==eng_epoch&&s.base_generation==0u&&p&&strstr(p,"text.brightness = 60%")&&strstr(p,"#FFE14D"));}
 room_settle();room_close();checks++;
 /* restart_resends_yours (R5): Your style engage admitted but never saved; a newer generation of the same engage comes
  * first (no clean reload while a part is unsaved: the room keeps its copy), then a restart: Your style goes again */
 room_settle();
 put(d_style,"[subtitle_style]\npreset = cinema-box\n[style]\ntext.color = #F2EEE0\n");put(d_status,"210 0 122 -8 not saved\n");
 room_open(0);assert(ro_custom());
 key(KEY_DIGIT1+2);tick(3);assert(ro_m.wait&&(ro_m.what&UB_STYLE_W_YOURS)&&answer_save(&what,&fp,&pos,1));tick(1);
 assert(!ro_m.wait&&(ro_m.unsaved&UB_STYLE_W_YOURS));
 put(d_status,"212 0 122 -8 not saved\n");tick(1);
 eng_epoch++;put(d_style,"[subtitle_style]\npreset = cinema-box\n[style]\ntext.color = #F2EEE0\n");unlink(d_yours);put(d_status,"2 1 122 -8 loaded\n");
 tick(3);assert(ro_m.wait&&(ro_m.what&UB_STYLE_W_YOURS));
 {struct ub_style_save s=sent_save();assert(s.base_epoch==eng_epoch&&(s.what&UB_STYLE_W_YOURS));
  assert(answer_save(&what,&fp,&pos,0));p=slurp(yours_doc);assert(p&&strstr(p,"preset = cinema-box")&&strstr(p,"#F2EEE0"));}
 room_settle();room_close();checks++;
 /* R1b's wait ends at the topic of the admitted look even when the room cannot read that look (it locks): Classic's
  * next change is still sent */
 room_settle();
 put(d_style,"[subtitle_style]\npreset = classic\n");put(d_status,"220 1 122 -8 saved\n");
 room_open(0);key(KEY_DIGIT1+1);tick(3);assert(ro_m.wait&&answer_save(&what,&fp,&pos,0));engage_answer();tick_quiet(1);assert(ro_m.need);
 put(d_style,"[subtitle_style]\npreset = yellow\n\xff\xfe broken\n");tick(1);   /* the topic of 221: a look the room cannot read */
 assert(ro_m.doc_locked);
 {int f0=ro_m.font_percent+6;ro_m.font_percent=f0;ro_changed();tick(3);assert(ro_m.wait&&(ro_m.what&UB_STYLE_W_CLASSIC)&&ro_m.sent_fp==f0);}
 put(d_style,"[subtitle_style]\npreset = classic\n");room_settle();room_close();checks++;
 /* ---- Subtitle Settings (page 0xb, subtitle_panel.h) and the timing window (timing.c) ---- */
 {void *(*old_ctx)(int)=ub_get_ctx;void (*old_refresh)(void)=ub_original_refresh;int (*old_router)(void)=ub_original_key_router;
  uint32_t ev[16]={0},*evp=ev;void *old_event=ub_event;struct descriptor *r=sp_r();
  unsigned n,i;char v[40];
  {int k;for(k=0;k<3;k++){answer_save(&what,&fp,&pos,0);tick(1);}}
  /* the rule */
  assert(sp_row_state(0x7e,0,0,1)==0&&sp_row_state(0x5d,0,0,1)==0&&sp_row_state(0x4f,3,0,0)==3);
  assert(sp_row_state(0x7e,0,1,1)==3&&sp_row_state(0x5d,3,1,1)==3&&sp_row_state(0x4f,3,1,1)==2&&sp_row_state(0x5a,3,1,1)==2&&sp_row_state(0x5b,3,1,1)==2);
  assert(sp_row_state(0x7e,0,1,0)==2&&sp_row_state(0x5d,3,1,0)==2&&sp_row_state(0x4f,3,1,0)==3&&sp_row_state(0x5c,3,1,0)==0&&sp_row_state(0x5e,3,1,1)==0);
  assert(sp_row_state(0x0b,3,1,1)==3&&sp_row_state(0x5f,3,1,0)==3&&sp_row_state(0x5f,3,0,0)==0);checks++;
  ub_get_ctx=sp_get_ctx;ub_original_row_state=sp_stock_state;ub_original_page_builder=sp_stock_builder;ub_original_refresh=sp_stock_refresh;
  ub_original_key_router=sp_stock_router;ub_page_refresh=sp_stock_page_refresh;
  /* no file: the stock page, Configurator hidden; other pages are stock */
  sp_file_on=0;memset(sp_ctx,0xee,sizeof sp_ctx);*field(sp_ctx,SP_ON_OFF)=0;fl_down();
  n=ub_hook_page_builder((int)SP_PAGE);assert(n==4&&r[0].id==0x0b&&r[1].id==0x4f&&r[3].id==0x5b);
  for(i=n;i<SP_SLOTS;i++)assert(r[i].state==0);   /* ▲▼ scans all 15 slots */
  assert(ub_hook_row_state(0x7e,3,0,0)==0&&ub_hook_row_state(0x4f,3,0,0)==3);
  /* a file, External On (the Helper's status, the only source: one engine): seven rows,
   * Configurator and Synchronization live, Style/Position/Luminance grey; the player's own
   * field says Off and is not asked */
  sp_file_on=1;*field(sp_ctx,SP_ON_OFF)=0;sp_helper_status(1);
  n=ub_hook_page_builder((int)SP_PAGE);
  assert(n==7&&r[0].id==0x0b&&r[1].id==0x5f&&r[2].id==0x7e&&r[3].id==0x5d&&r[4].id==0x4f&&r[5].id==0x5a&&r[6].id==0x5b);
  assert(r[2].label==SP_LABEL_CONFIGURATOR&&r[2].type==0&&r[2].child==-1&&r[2].state==3&&r[3].state==3&&r[4].state==2&&r[5].state==2&&r[6].state==2);
  *field(sp_ctx,SP_WINDOW_OFF+SP_PAGE*4u)=1;*field(sp_ctx,SELECT_OFF+SP_PAGE*4u)=3;*field(sp_ctx,PAGE_OFF)=SP_PAGE;sp_stock_refresh();
  assert(sp_drawn_live(2)&&sp_drawn_live(3)&&!sp_drawn_live(4)&&!sp_drawn_live(5)&&!sp_drawn_live(6));
  checks++;
  /* External goes Off while the page is open (the Helper's status): stock's own re-ask greys
   * Configurator and Synchronization and gives the disc rows back their sensitivity (with
   * set_state(0) alone they stayed drawn grey), the focus leaves the grey row */
  assert(!sp_sync());   /* nothing changed: nothing drawn */
  sp_helper_status(0);assert(sp_sync());
  assert(r[2].state==2&&r[3].state==2&&r[4].state==3&&r[5].state==3&&r[6].state==3&&*field(sp_ctx,ENABLED_OFF+SP_PAGE*4u)==5);
  assert(*field(sp_ctx,SELECT_OFF+SP_PAGE*4u)==4);   /* from Synchronization to Style, the next live row */
  assert(!sp_drawn_live(2)&&!sp_drawn_live(3)&&sp_drawn_live(4)&&sp_drawn_live(5)&&sp_drawn_live(6));
  sp_helper_status(1);assert(sp_sync()&&r[2].state==3&&r[3].state==3&&r[4].state==2);
  assert(*field(sp_ctx,SELECT_OFF+SP_PAGE*4u)==3);   /* Style went grey: back up to Synchronization */
  assert(sp_drawn_live(2)&&sp_drawn_live(3)&&!sp_drawn_live(4)&&!sp_drawn_live(5)&&!sp_drawn_live(6));
  /* without a live status: no file, Off (the player's own field is not asked) */
  {char t[32];unsigned k=0;ub_original_ext_text=0;
   fl_down();*field(sp_ctx,SP_ON_OFF)=1;ub_hook_ext_text(t,&k);assert(!strcmp(t,"Off"));
   sp_helper_status(1);(void)sp_sync();assert(r[3].state==3);}
  /* a popup over the page (0x16): stock greys the page for it, so the states wait (on the
   * player they lit the target rows while the popup was open); back on the page, they follow */
  *field(sp_ctx,PAGE_OFF)=0x16;sp_helper_status(0);assert(!sp_sync()&&r[3].state==3);
  *field(sp_ctx,PAGE_OFF)=SP_PAGE;assert(sp_sync()&&r[3].state==2);sp_helper_status(1);assert(sp_sync()&&r[3].state==3);
  /* External Subtitle's value follows the same state as the rows (on the player, after
   * RED from the overlay stock's value stayed "Off" next to On rows) */
  {char t[32];unsigned k=0;ub_original_ext_text=0;
   sp_helper_status(0);assert(sp_sync()&&r[3].state==2&&!strcmp(sp_ext_shown,"Off"));
   sp_helper_status(1);assert(sp_sync()&&r[3].state==3&&!strcmp(sp_ext_shown,"On"));   /* RED: the Helper moved */
   ub_hook_ext_text(t,&k);assert(!strcmp(t,"On")&&k==1);
   /* the player's own field moving (its popup) changes nothing by itself: the popup's OK
    * reaches the Helper (Set_DisplayMode), whose status then moves */
   *field(sp_ctx,SP_ON_OFF)=0;ub_hook_ext_text(t,&k);assert(!strcmp(t,"On")&&!sp_sync());
   /* a status published in the middle of the re-ask: the pass draws from one
    * snapshot, and the next pass redraws for the new state */
   sp_helper_status(0);sp_publish_mid=1;assert(sp_sync()&&r[3].state==2&&!strcmp(sp_ext_shown,"Off"));
   assert(sp_sync()&&r[3].state==3&&!strcmp(sp_ext_shown,"On"));assert(!sp_sync());
   /* the value shown differs while the rows agree (a stock redraw between two reads): redrawn */
   sp_helper_status(0);ub_hook_ext_text(t,&k);sp_helper_status(1);assert(sp_sync()&&!strcmp(sp_ext_shown,"On"));assert(!sp_sync());
   /* no engine linked now (the link down): Off */
   fl_down();ub_hook_ext_text(t,&k);assert(!strcmp(t,"Off"));
   /* no context: stock's own provider */
   ub_get_ctx=0;ub_original_ext_text=sp_stock_ext_text;t[0]=0;ub_hook_ext_text(t,&k);assert(!strcmp(t,"stock"));
   ub_get_ctx=sp_get_ctx;
   /* External Subtitle's own popup (0x16) is current: each ▲▼ moves the player's field at once and
    * the Helper's status a round trip later, so the popup's value is stock's (on the player, fast
    * presses left the popup on the previous value while the subtitles followed each press) */
   sp_helper_status(1);*field(sp_ctx,SP_ON_OFF)=0;*field(sp_ctx,PAGE_OFF)=SP_POPUP_EXTERNAL;
   t[0]=0;ub_hook_ext_text(t,&k);assert(!strcmp(t,"stock"));
   *field(sp_ctx,PAGE_OFF)=SP_PAGE;ub_hook_ext_text(t,&k);assert(!strcmp(t,"On"));
   ub_original_ext_text=0;sp_helper_status(1);(void)sp_sync();}
  /* the page closed: nothing */
  *field(sp_ctx,SP_WINDOW_OFF+SP_PAGE*4u)=0;sp_helper_status(0);assert(!sp_sync());sp_helper_status(1);*field(sp_ctx,SP_WINDOW_OFF+SP_PAGE*4u)=1;
  checks++;
  /* OK on Synchronization without the core (not linked): the window shows what plays (the
   * player's seconds), every edit word insensitive, the edit keys do nothing, nothing kept */
  ub_event=&evp;ev[7]=2;ev[8]=0x36;ev[12]=KEY_OK;sp_routed=0;*field(sp_ctx,SP_SYNC_S_OFF)=2;core_on=0;
  *field(sp_ctx,SELECT_OFF+SP_PAGE*4u)=3;
  assert(sp_key(KEY_OK)==7&&ev[12]==KEY_EXIT&&sp_routed==1&&ts.open&&W_(ts.win)->shown);
  assert(!strcmp(text_of(ts.w[0]),"Synchronization")&&!strcmp(text_of(ts.w[1]),"Earlier (+2.00 s)"));
  {unsigned k,off=0;for(k=0;k<24;k++)if(ts.w[k]&&!W_(ts.w[k])->sensitive)off++;assert(off==6);}   /* all but Cancel */
  timing_key(KEY_RIGHT);timing_key(KEY_UP);timing_key(KEY_YELLOW);timing_key(KEY_RED);assert(ts.st.ms==2000&&!strcmp(text_of(ts.w[1]),"Earlier (+2.00 s)"));
  timing_key(KEY_OK);assert(!ts.open);
  ub_original_sync_text=0;ub_hook_sync_text(v,&i);assert(!strcmp(v,"Earlier (+2.00 s)")&&i==1);   /* the player's value, not a kept one */
  /* with the core: what it applies is shown; 0.05 s, 1 s, YELLOW 0, the ±5 min edge, Last/Next line */
  core_on=1;memset(&core,0,sizeof core);core.caps=UB_SYNC_CAP_EDIT|UB_SYNC_CAP_LINES;core.ms=core_saved=1250;
  ev[12]=KEY_OK;assert(sp_key(KEY_OK)==7&&ts.open&&!strcmp(text_of(ts.w[1]),"Earlier (+1.25 s)"));
  {int b0=ts.builds;   /* CT1: one window per opening, every later change in place */
  {unsigned k,off=0;for(k=0;k<24;k++)if(ts.w[k]&&!W_(ts.w[k])->sensitive)off++;assert(!off);}
  timing_key(KEY_RIGHT);assert(core.ms==1300&&!strcmp(text_of(ts.w[1]),"Earlier (+1.30 s)"));
  timing_key(KEY_YELLOW);assert(core.ms==0&&!strcmp(text_of(ts.w[1]),"As in file (0)"));
  for(i=0;i<70;i++)timing_key(KEY_DOWN);
  assert(core.ms==-70000&&!strcmp(text_of(ts.w[1]),"Later (-1:10.00)"));
  core.ms=299980;timing_tick();timing_key(KEY_RIGHT);assert(core.ms==300000);timing_key(KEY_RIGHT);assert(core.ms==300000&&core_last==UB_SYNC_PREVIEW);
  timing_key(KEY_BLUE);assert(core_last==UB_SYNC_LINE&&core.ms==301230);
  assert(ts.builds==b0);}
  timing_key(KEY_BACK);assert(!ts.open&&core_last==UB_SYNC_CANCEL&&core.ms==1250);   /* RETURN: the core restores */
  /* OK saved: the window closes, its CANCEL finds the edit over (the core keeps the saved value) */
  ev[12]=KEY_OK;assert(sp_key(KEY_OK)==7&&ts.open);timing_key(KEY_UP);timing_key(KEY_OK);assert(!ts.open&&core_last==UB_SYNC_CANCEL&&core_saved==2250&&core.ms==2250);
  ub_hook_sync_text(v,&i);assert(!strcmp(v,"Earlier (+2.25 s)"));
  /* the core moves the value meanwhile (another client): the window follows it */
  ev[12]=KEY_OK;assert(sp_key(KEY_OK)==7&&ts.open);core.ms=-800;timing_tick();assert(!strcmp(text_of(ts.w[1]),"Later (-0.80 s)"));timing_key(KEY_BACK);
  timing_format(1255,v,sizeof v);assert(!strcmp(v,"Earlier (+1.26 s)"));
  /* a linked core that stops answering shows "...", no edits, and the last
   * adopted answer stays (no stock value put in its place) */
  ev[12]=KEY_OK;assert(sp_key(KEY_OK)==7&&ts.open);
  core_down=1;timing_tick();assert(!strcmp(text_of(ts.w[1]),"..."));
  {unsigned k,off=0;for(k=0;k<24;k++)if(ts.w[k]&&!W_(ts.w[k])->sensitive)off++;assert(off==6);}
  {int before=ts.st.ms;timing_key(KEY_RIGHT);assert(ts.st.ms==before);}
  ub_hook_sync_text(v,&i);assert(!strcmp(v,"..."));
  core_down=0;timing_tick();assert(strcmp(text_of(ts.w[1]),"..."));
  /* Save: pending until the core acknowledges; then closed */
  timing_key(KEY_UP);core_commit_pending=1;timing_key(KEY_OK);assert(ts.open&&ts.saving&&!strcmp(text_of(ts.w[1]),"..."));
  timing_key(KEY_UP);assert(core_last==UB_SYNC_QUERY||core_last==UB_SYNC_COMMIT);   /* no edit while saving */
  core.pending=0;timing_tick();assert(!ts.open);core_commit_pending=0;
 /* RETURN while that COMMIT is still out, then reopened at once: the old transaction owns the
  * edit, so the new window's BEGIN is refused and retried by its timer until the COMMIT's
  * receipt frees it; the RETURN's CANCEL waits behind the COMMIT and is dropped by it */
 ev[12]=KEY_OK;assert(sp_key(KEY_OK)==7&&ts.open&&ts.begun);
 timing_key(KEY_UP);core_commit_pending=1;timing_key(KEY_OK);assert(ts.open&&ts.saving&&core.pending);
 timing_key(KEY_BACK);assert(!ts.open&&core_last==UB_SYNC_CANCEL&&core_want_cancel);
 ev[12]=KEY_OK;assert(sp_key(KEY_OK)==7&&ts.open&&!ts.begun&&ts.unavailable);
 {unsigned k,off=0;for(k=0;k<24;k++)if(ts.w[k]&&!W_(ts.w[k])->sensitive)off++;assert(off==6);}   /* no edit yet */
 timing_tick();assert(!ts.begun&&core_last==UB_SYNC_BEGIN);   /* still owned: refused again */
 {int saved=core_saved;
  core.pending=0;core_commit_pending=0;timing_tick();
  assert(ts.begun&&!ts.unavailable&&!core_want_cancel&&core.ms==saved);   /* the commit kept */
  timing_key(KEY_RIGHT);assert(core_last==UB_SYNC_PREVIEW&&core.ms==saved+50);
  timing_key(KEY_BACK);assert(!ts.open&&core_last==UB_SYNC_CANCEL&&core.ms==saved);}
 /* CLASS-4: the core says the window's edit is gone: the window ends LOST, the slot is free and
  * the encoding question waiting for it opens at the next tick */
 ev[12]=KEY_OK;assert(sp_key(KEY_OK)==7&&ts.open&&ts.begun);
 {int was_on=enc_on;uint32_t g=ts.gen;
  enc_on=1;enc_record(60,UB_ENC_ASK,0x7a);enc_settle=1;memset(&offer,0,sizeof offer);
  enc_tick();assert(!es.open);                                   /* WAIT: the Synchronization window holds the slot */
  core_lost=1;timing_tick();
  assert(!ts.open&&!ub_ov_current(&ovm,g)&&ovm.state==UB_OV_S_NONE&&ovm.last_end==UB_OV_END_LOST);
  core_lost=0;enc_tick();assert(es.open&&es.mode==ENC_ASK);
  /* the same file reloaded in a new TEXT session (same key) while the question shows:
   * another offer: the old view ends LOST and the new offer asks */
  {uint32_t g2=es.gen;enc_core.rec.session++;enc_tick();assert(!ub_ov_current(&ovm,g2)&&ovm.last_end==UB_OV_END_LOST);
   enc_tick();assert(es.open&&es.mode==ENC_ASK&&offer.session==enc_core.rec.session);}
  key(KEY_NETFLIX);if(m.active)close_child(0);memset(&offer,0,sizeof offer);memset(&enc_core,0,sizeof enc_core);enc_on=was_on;}
  /* applied but not on the stick: said so, OK again closes and keeps it */
  ev[12]=KEY_OK;assert(sp_key(KEY_OK)==7&&ts.open);timing_key(KEY_UP);core_commit_unsaved=1;timing_key(KEY_OK);
  assert(ts.open&&strstr(text_of(ts.w[1]),", not saved"));timing_key(KEY_OK);assert(!ts.open&&core_last==UB_SYNC_CANCEL&&core.ms==core_saved);   /* the edit is over: its Cancel changes nothing */core_commit_unsaved=0;core.not_saved=0;
  /* applied, the save's outcome unknown: "not confirmed", OK closes keeping it */
  ev[12]=KEY_OK;assert(sp_key(KEY_OK)==7&&ts.open);timing_key(KEY_UP);core_commit_unconfirmed=1;timing_key(KEY_OK);
  assert(ts.open&&strstr(text_of(ts.w[1]),", not confirmed"));timing_key(KEY_OK);assert(!ts.open&&core_last==UB_SYNC_CANCEL&&core.ms==core_saved);core_commit_unconfirmed=0;core.unconfirmed=0;
  /* C.16 (the timing.c save seam): a Save refused with the edit still open (value lag, no engine link, given up):
   * "save failed", the window stays editing and OK saves again (never "close keeping" an owned edit); RETURN
   * then goes back */
  {int before=core_saved;
   ev[12]=KEY_OK;assert(sp_key(KEY_OK)==7&&ts.open);timing_key(KEY_UP);core_commit_refused=1;timing_key(KEY_OK);
   assert(ts.open&&!ts.saving&&ts.failed&&!ts.unsaved&&strstr(text_of(ts.w[1]),", save failed")&&core_edit);
   {unsigned k,off=0;for(k=0;k<24;k++)if(ts.w[k]&&!W_(ts.w[k])->sensitive)off++;assert(!off);}   /* still editing */
   core_commit_refused=0;timing_key(KEY_OK);assert(!ts.open&&core_saved==before+1000&&core.ms==core_saved&&!core_edit);   /* OK saved it */
   ev[12]=KEY_OK;assert(sp_key(KEY_OK)==7&&ts.open);timing_key(KEY_UP);core_commit_refused=1;timing_key(KEY_OK);assert(ts.open&&ts.failed);
   timing_key(KEY_BACK);assert(!ts.open&&core_last==UB_SYNC_CANCEL&&core.ms==core_saved&&!core_edit);core_commit_refused=0;core.refused=0;}   /* RETURN: back */
  core_on=0;checks++;
  /* the Configurator row's label is the payload's own button text, set once
   * per page build and only marked done when it went in (english_text not needed) */
  {Widget (*old_lookup)(Widget,const char *)=ub_lookup;unsigned k;
   memset(sp_buttons,0,sizeof sp_buttons);(void)k;ub_lookup=sp_lookup;sp_helper_status(1);
   n=ub_hook_page_builder((int)SP_PAGE);*field(sp_ctx,SP_WINDOW_OFF+SP_PAGE*4u)=0x1234;
   sp_sync();assert(!sp_labelled);   /* its button not there yet: tried again */
   sp_buttons[2]=wnew();sp_sync();assert(sp_labelled==0x1234&&!strcmp(text_of(sp_buttons[2]),"Subtitle Configurator"));
   CTK_button_set_text(sp_buttons[2],"x");sp_sync();assert(!strcmp(text_of(sp_buttons[2]),"x"));   /* once per build */
   n=ub_hook_page_builder((int)SP_PAGE);assert(!sp_labelled);sp_sync();assert(!strcmp(text_of(sp_buttons[2]),"Subtitle Configurator"));
   ub_lookup=old_lookup;*field(sp_ctx,SP_WINDOW_OFF+SP_PAGE*4u)=1;}
  /* the payload rewrites the row table itself (UI thread), once */
  {static unsigned char table[16]={0x0b,0x5f,0x4f,0x5a,0x5b,0x5c,0x5d,0x5e,0xff};
   ub_page_b_table=table;sp_table();assert(table[2]==0x7e&&table[3]==0x5d&&table[9]==0xff);
   table[2]=0x4f;sp_table();assert(table[2]==0x4f);ub_page_b_table=0;}
  checks++;
  /* no window, no key-eating state */
  {Widget (*old_new)(void)=0;(void)old_new;*field(sp_ctx,SELECT_OFF+SP_PAGE*4u)=3;fail_window_new=1;ev[12]=KEY_OK;assert(sp_key(KEY_OK)==7&&!ts.open);fail_window_new=0;}
  checks++;
  /* OK on Subtitle Configurator: the room; a grey row is not ours (stock goes on); no event
   * slot: the page stays */
  *field(sp_ctx,SELECT_OFF+SP_PAGE*4u)=2;ev[12]=KEY_OK;sp_routed=0;
  assert(sp_key(KEY_OK)==7&&ev[12]==KEY_EXIT&&rs.open);room_close();
  ub_event=0;ev[12]=KEY_OK;assert(sp_key(KEY_OK)==0&&!rs.open&&!ts.open);ub_event=&evp;
  sp_helper_status(0);sp_sync();*field(sp_ctx,SELECT_OFF+SP_PAGE*4u)=2;assert(sp_key(KEY_OK)==-1);
  assert(sp_key(KEY_LEFT)==-1);*field(sp_ctx,PAGE_OFF)=0;assert(sp_key(KEY_OK)==-1);
  checks++;
  ub_get_ctx=old_ctx;ub_original_refresh=old_refresh;ub_original_key_router=old_router;ub_original_row_state=0;ub_original_page_builder=0;ub_page_refresh=0;ub_event=old_event;
 }
 /* The file's encoding (encoding.c, links.h): without the core nothing shows */
 {
  void *(*old_ctx)(int)=ub_get_ctx;char v[32];unsigned k=0;
  ub_get_ctx=0;m.active=0;enc_on=0;
  assert(enc_row_state(1)==0&&!enc_row_value(1));
  enc_tick();assert(!es.open);
  ub_original_code_text=0;v[0]='x';v[1]=0;ub_hook_code_text(v,&k);assert(!strcmp(v,"x"));   /* stock's own (none here) */
  checks++;
  /* the question: two readings, what Auto reads focused; ▼, YELLOW Advanced and back, OK */
  enc_on=1;enc_record(1,UB_ENC_ASK,0x11);enc_settle=1;enc_sets=0;
  enc_tick();assert(es.open&&es.mode==ENC_ASK&&es.n==2&&es.sel==0&&ovm.state==UB_OV_S_MODAL&&ovm.kind==UB_OV_KIND_ENC_ASK);
  assert(!strcmp(text_of(es.w[0]),"Which line looks right?")&&!strcmp(text_of(es.w[1]),"La.mere.2014.FR.srt"));
  {int b0=es.builds,s0=adj_sets;   /* CT2: Up/Down change states in place, no new window */
   key(KEY_DOWN);assert(es.sel==1);key(KEY_DOWN);assert(es.sel==1);   /* no wrap */
   assert(es.builds==b0&&adj_sets==s0);}
  {int b0=es.builds;
  key(KEY_YELLOW);assert(es.advanced&&es.n==1+UB_ENC_ADVANCED&&es.sel==0&&!strcmp(es.text[0],"Auto")&&!strcmp(text_of(es.w[0]),"Character Code"));
  key(KEY_YELLOW);assert(!es.advanced&&es.n==2);
  assert(es.builds==b0+2);   /* one rebuild per shape change (2 rows -> 5 rows with a scroll bar -> 2) */
  {int b1=es.builds;key(KEY_YELLOW);key(KEY_DOWN);key(KEY_DOWN);key(KEY_DOWN);key(KEY_DOWN);key(KEY_DOWN);key(KEY_DOWN);
   assert(es.builds==b1+1&&es.first==2&&adj_value==2.0f);key(KEY_YELLOW);}}   /* scrolled in place */
  key(KEY_DOWN);key(KEY_OK);assert(enc_sets==1&&enc_set_enc==6&&enc_set_flags==UB_ENC_SET_ASKED&&es.waiting);
  assert(!strcmp(text_of(es.w[1]),"Reading the file again..."));
  key(KEY_UP);assert(es.sel==1);   /* waiting: only RETURN acts */
  enc_tick();assert(!es.open&&enc_core.rec.chosen==6);
  enc_tick();assert(!es.open);   /* answered: never again for this record */
  checks++;
  /* "Not now": Auto, remembered; a core that cannot take it now does not bring the question
   * back at once either */
  enc_record(5,UB_ENC_ASK,0x11);enc_sets=0;enc_tick();assert(es.open);
  key(KEY_BACK);assert(!es.open&&enc_sets==1&&enc_set_enc==0&&enc_set_flags==UB_ENC_SET_ASKED);
  enc_tick();enc_tick();assert(!es.open);
  enc_record(6,UB_ENC_ASK,0x11);enc_core.pending=1;enc_settle=0;enc_tick();assert(es.open);
  key(KEY_BACK);assert(!es.open);enc_tick();assert(!es.open);enc_settle=1;
  /* EN2: "Not now" while another SET is out (the link refuses it now): the window closes at
   * once, the intent waits QUEUED, goes out when the link is free and settles APPLIED */
  enc_record(30,UB_ENC_ASK,0x55);enc_core.pending=0;enc_settle=0;enc_sets=0;enc_tick();assert(es.open);
  enc_core.pending=1;key(KEY_BACK);assert(!es.open&&offer.state==ENC_OFFER_NOTNOW_QUEUED&&enc_sets==0);
  enc_tick();assert(offer.state==ENC_OFFER_NOTNOW_QUEUED&&!es.open);                       /* still out: kept, not asked again */
  enc_core.pending=0;enc_tick();assert(offer.state==ENC_OFFER_NOTNOW_SENT&&enc_sets==1&&enc_set_flags==UB_ENC_SET_ASKED);
  enc_settle=1;enc_tick();assert(offer.state==ENC_OFFER_DONE&&!es.open);         /* EN6: kept to its outcome */
  enc_tick();assert(!es.open);
  /* EN3/EN4: a QUEUED intent whose offer ends (another file) is lifted; the new offer asks */
  enc_record(31,UB_ENC_ASK,0x66);enc_core.pending=0;enc_settle=0;enc_tick();assert(es.open);
  enc_core.pending=1;key(KEY_BACK);assert(offer.state==ENC_OFFER_NOTNOW_QUEUED);
  enc_core.pending=0;enc_record(32,UB_ENC_ASK,0x67);enc_settle=0;enc_tick();assert(offer.seq==32&&offer.state==ENC_OFFER_SHOWN&&es.open);   /* EN7: the old intent dropped, the new offer asks */
  key(KEY_BACK);enc_core.pending=0;enc_settle=1;
  /* REFUSED lifts it: that offer may be asked once more */
  enc_record(33,UB_ENC_ASK,0x68);enc_settle=0;enc_tick();assert(es.open);key(KEY_BACK);assert(offer.state==ENC_OFFER_NOTNOW_SENT);
  enc_core.pending=0;enc_core.seq++;enc_core.outcome=UB_ENC_OUT_REFUSED;enc_tick();assert(offer.state==ENC_OFFER_SHOWN&&es.open);   /* back to IDLE, asked again at once */
  enc_tick();assert(es.open);key(KEY_NETFLIX);if(m.active)close_child(0);enc_settle=1;enc_core.pending=0;
  /* the Character Code chooser right after a "Not now" still out: its SET waits until the
   * dismissal has its own outcome, so the dismissal never inherits the chooser's (a core that
   * settles the older SET inside the next SET and admits it at once) */
  memset(&offer,0,sizeof offer);enc_set_settles=1;
  enc_record(34,UB_ENC_ASK,0x69);enc_settle=0;enc_sets=0;enc_tick();assert(es.open&&es.mode==ENC_ASK);
  key(KEY_BACK);assert(!es.open&&offer.state==ENC_OFFER_NOTNOW_SENT&&enc_sets==1);
  open_encoding(ENC_ROW);assert(es.open&&es.mode==ENC_ROW);
  key(KEY_DOWN);key(KEY_OK);assert(enc_sets==1&&!es.waiting&&offer.state==ENC_OFFER_NOTNOW_SENT);   /* held: the dismissal is out */
  enc_settle=2;key(KEY_OK);   /* now it settles (REFUSED) by its own QUERY, then the chooser's SET goes */
  assert(offer.state==ENC_OFFER_IDLE&&enc_sets==2&&es.waiting&&enc_core.pending);
  enc_settle=1;enc_tick();assert(!es.open&&offer.state==ENC_OFFER_IDLE);   /* the chooser's APPLIED stays the chooser's */
  enc_set_settles=0;
  /* a lift that arrives while the slot is taken is kept with its offer until the retry opens */
  {static const struct ub_ov_modal occupy={UB_OV_KIND_HELPER,occ_opened,occ_key,occ_closed,0};uint32_t g;
   memset(&offer,0,sizeof offer);
   enc_record(35,UB_ENC_ASK,0x6a);enc_settle=0;enc_tick();assert(es.open);key(KEY_BACK);assert(offer.state==ENC_OFFER_NOTNOW_SENT);
   g=ub_ov_open(&ovm,&occupy,UB_OV_REPLACE);assert(g&&ovm.state==UB_OV_S_MODAL);
   enc_core.pending=0;enc_core.seq++;enc_core.outcome=UB_ENC_OUT_REFUSED;enc_tick();
   assert(offer.state==ENC_OFFER_IDLE&&offer.seq==35&&!es.open);   /* back to IDLE, but WAIT is refused: the slot is taken */
   enc_tick();enc_tick();assert(!es.open&&offer.state==ENC_OFFER_IDLE&&offer.seq==35);
   assert(ub_ov_close(&ovm,g,UB_OV_END_USER)&&ovm.state==UB_OV_S_NONE);
   enc_tick();assert(es.open&&es.mode==ENC_ASK&&offer.state==ENC_OFFER_SHOWN&&offer.seq==35);   /* asked again */
   key(KEY_NETFLIX);if(m.active)close_child(0);enc_settle=1;enc_core.pending=0;memset(&offer,0,sizeof offer);}
  checks++;
  /* CLASS-3: a "Not now" that ends without APPLIED, then the question's retry fails to build:
   * opened() fails atomically (no closed(), nothing kept), the offer stays IDLE, and the next
   * tick asks again cleanly */
  {int (*old_reg)(Widget)=ub_register_window;int b0;
   memset(&offer,0,sizeof offer);
   enc_record(36,UB_ENC_ASK,0x6b);enc_settle=0;enc_tick();assert(es.open&&offer.state==ENC_OFFER_SHOWN);key(KEY_BACK);assert(offer.state==ENC_OFFER_NOTNOW_SENT);
   ub_register_window=refuse_reg;refused_regs=0;b0=es.builds;
   enc_core.pending=0;enc_core.seq++;enc_core.outcome=UB_ENC_OUT_REFUSED;enc_tick();
   assert(refused_regs==1&&es.builds==b0+1&&!es.open&&!es.win&&offer.state==ENC_OFFER_IDLE&&offer.seq==36&&ovm.state==UB_OV_S_NONE);
   ub_register_window=old_reg;
   enc_tick();assert(es.open&&offer.state==ENC_OFFER_SHOWN&&offer.seq==36);   /* asked again, cleanly */
   key(KEY_NETFLIX);if(m.active)close_child(0);assert(offer.state==ENC_OFFER_DONE);
   enc_tick();assert(!es.open);enc_settle=1;memset(&offer,0,sizeof offer);}
  /* EN8: the UI's queue and the link's wait are separate: QUEUED lifts after 10 s (the question
   * comes back); SENT stays until its own outcome, whatever the UI's clock */
  memset(&offer,0,sizeof offer);
  enc_record(37,UB_ENC_ASK,0x6c);enc_settle=0;enc_tick();assert(es.open);
  enc_core.pending=1;key(KEY_BACK);assert(offer.state==ENC_OFFER_NOTNOW_QUEUED);
  seconds+=10;enc_tick();assert(offer.state==ENC_OFFER_NOTNOW_QUEUED&&!es.open);
  seconds+=1;enc_tick();assert(es.open&&offer.state==ENC_OFFER_SHOWN&&offer.seq==37);              /* lifted: the question comes back (the slot is NONE) */
  enc_core.pending=0;key(KEY_BACK);assert(offer.state==ENC_OFFER_NOTNOW_SENT);
  seconds+=20;enc_tick();enc_tick();assert(offer.state==ENC_OFFER_NOTNOW_SENT&&!es.open);       /* the link's wait bounds it, not the UI */
  enc_core.pending=0;enc_core.seq++;enc_core.outcome=UB_ENC_OUT_APPLIED;enc_tick();assert(offer.state==ENC_OFFER_DONE&&!es.open);
  enc_settle=1;memset(&offer,0,sizeof offer);
  checks++;
  /* NETFLIX closes it unanswered: it does not come back now */
  enc_record(7,UB_ENC_ASK,0x11);enc_tick();assert(es.open);key(KEY_NETFLIX);assert(!es.open);
  enc_tick();assert(!es.open||m.active);if(m.active)close_child(0);
  /* a dismissal belongs to its file: another file's first question with the same seq (a new
   * publisher counts from 1 again) is still asked */
  enc_record(20,UB_ENC_ASK,0x11);enc_tick();assert(es.open);key(KEY_BACK);assert(!es.open);enc_core.pending=0;
  enc_record(20,UB_ENC_ASK,0x33);enc_tick();assert(es.open);key(KEY_BACK);assert(!es.open);enc_core.pending=0;
  enc_record(20,UB_ENC_ASK,0x33);enc_tick();assert(!es.open);
  /* a restarted engine (another bdplay incarnation) with the same file and seq asks again */
  fl_new_engine(1);enc_pid=101;enc_record(20,UB_ENC_ASK,0x33);enc_tick();assert(es.open);key(KEY_BACK);assert(!es.open);enc_core.pending=0;
  fl_new_engine(1);enc_record(20,UB_ENC_ASK,0x33);enc_tick();assert(es.open);key(KEY_BACK);enc_core.pending=0;
  /* a waiting window closes when its publisher is lost (the link gives no record: the SET
   * ends GONE in the core) or replaced */
  memset(&offer,0,sizeof offer);   /* the stub core above never reported those dismissals' outcomes */
  enc_pid=102;enc_record(21,UB_ENC_ASK,0x44);enc_settle=0;enc_tick();assert(es.open);key(KEY_OK);assert(es.waiting);
  enc_core.have=0;enc_tick();assert(!es.open);
  enc_core.pending=0;enc_record(22,0,0x44);open_encoding(ENC_ROW);assert(es.open);key(KEY_OK);assert(es.waiting);
  enc_core.server=103;enc_tick();assert(!es.open);   /* another engine */
  enc_core.pending=0;enc_settle=1;enc_pid=100;
  checks++;
  /* refused: the window stays and says so; another file closes it */
  enc_record(8,UB_ENC_ASK,0x11);enc_settle=2;enc_tick();assert(es.open);key(KEY_OK);assert(es.waiting);
  enc_tick();assert(es.open&&es.refused&&!es.waiting&&!strcmp(text_of(es.w[1]),"Could not read the file this way"));
  enc_core.rec.key[0]=0x22;enc_tick();assert(!es.open);
  enc_settle=1;
  /* OPTIONS up: the question waits */
  enc_record(9,UB_ENC_ASK,0x11);ub_get_ctx=sp_get_ctx;*field(sp_ctx,SHOWN_OFF)=1;enc_tick();assert(!es.open);
  *field(sp_ctx,SHOWN_OFF)=0;enc_tick();assert(es.open);enc_close();ub_get_ctx=0;
  checks++;
  /* the row: its state and value; the chooser: Auto, every reading (Hebrew named), the one in
   * force marked and focused; Advanced picks any code */
  enc_record(10,0,0x11);
  assert(enc_row_state(0)==2&&!strcmp(enc_row_value(0),"-"));
  assert(enc_row_state(1)==3&&!strcmp(enc_row_value(1),"Auto"));
  enc_core.rec.chosen=6;assert(!strcmp(enc_row_value(1),"Western (Windows)"));
  ub_get_ctx=sp_get_ctx;sp_helper_status(1);v[0]=0;ub_hook_code_text(v,&k);assert(!strcmp(v,"Western (Windows)")&&k==1);ub_get_ctx=0;
  open_encoding(ENC_ROW);assert(es.open&&es.n==4&&es.sel==2&&!strcmp(es.text[0],"Auto"));
  assert(!strcmp(es.text[3],"Hebrew letters (the menus cannot show them)")&&strstr(text_of(es.w[4]),"\xe2\x97\x8f ")==text_of(es.w[4]));
  assert(!strcmp(text_of(es.w[0]),"Character Code"));
  key(KEY_YELLOW);assert(es.advanced);{unsigned i;for(i=0;i<es.n&&es.enc[i]!=4u;i++){}assert(i<es.n&&!strcmp(es.text[i],"Central European (Windows-1250)"));
   while(es.sel<i){key(KEY_DOWN);}
   while(es.sel>i){key(KEY_UP);}
   assert(es.first+ENC_ROWS>es.sel);}
  enc_sets=0;key(KEY_OK);assert(enc_sets==1&&enc_set_enc==4&&enc_set_flags==0);enc_tick();assert(!es.open&&!strcmp(enc_row_value(1),"Central European (Windows)"));
  key(KEY_BACK);   /* nothing open: nothing happens */
  /* one reading only (nothing to compare, no question): the row is live and its chooser opens
   * on Advanced; YELLOW shows Auto and the file's reading, YELLOW again every code */
  enc_core.rec.count=1;enc_core.rec.asked=0;enc_core.rec.chosen=0;enc_core.rec.flags=UB_ENC_ASK;
  assert(enc_row_state(1)==3&&!strcmp(enc_row_value(1),"Auto"));
  enc_tick();assert(!es.open);   /* never a question with one reading */
  open_encoding(ENC_ROW);assert(es.open&&es.advanced&&es.n==1+UB_ENC_ADVANCED&&es.sel==0&&!strcmp(text_of(es.w[0]),"Character Code"));
  key(KEY_YELLOW);assert(!es.advanced&&es.n==2&&!strcmp(es.text[1],"Ma m\xc4\x8dre arrive demain."));
  key(KEY_YELLOW);assert(es.advanced);
  {unsigned i;for(i=0;i<es.n&&es.enc[i]!=6u;i++){}assert(i<es.n);while(es.sel<i){key(KEY_DOWN);}}
  enc_sets=0;key(KEY_OK);assert(enc_sets==1&&enc_set_enc==6&&enc_set_flags==0);enc_tick();assert(!es.open&&!strcmp(enc_row_value(1),"Western (Windows)"));
  enc_core.rec.count=0;assert(enc_row_state(1)==3);open_encoding(ENC_ROW);assert(es.open&&es.advanced);key(KEY_YELLOW);assert(es.n==1);key(KEY_BACK);assert(!es.open);
  enc_core.rec.count=3;enc_core.rec.asked=2;
  enc_core.rec.flags=UB_ENC_UNICODE;assert(enc_row_state(1)==2&&!strcmp(enc_row_value(1),"Unicode"));open_encoding(ENC_ROW);assert(!es.open);
  enc_core.have=0;assert(enc_row_state(1)==2&&!strcmp(enc_row_value(1),"-"));
  enc_down=1;assert(enc_row_state(1)==2);enc_down=0;
  checks++;
  /* on the page: Character Code right under Synchronization; OK closes OPTIONS (OPTION to
   * stock) and opens the chooser over the picture */
  {
   unsigned int n;struct descriptor *r=sp_r();uint32_t ev[16]={0},*evp=ev;
   enc_record(11,0,0x11);
   ub_get_ctx=sp_get_ctx;ub_original_row_state=sp_stock_state;ub_original_page_builder=sp_stock_builder;ub_original_refresh=sp_stock_refresh;
   ub_original_key_router=sp_stock_router;ub_page_refresh=sp_stock_page_refresh;ub_event=&evp;
   sp_file_on=1;sp_helper_status(1);*field(sp_ctx,PAGE_OFF)=SP_PAGE;*field(sp_ctx,SHOWN_OFF)=0;
   n=ub_hook_page_builder((int)SP_PAGE);
   assert(n==8&&r[3].id==0x5d&&r[4].id==0x5e&&r[4].state==3&&r[5].id==0x4f);
   *field(sp_ctx,SP_WINDOW_OFF+SP_PAGE*4u)=1;*field(sp_ctx,SELECT_OFF+SP_PAGE*4u)=4;ev[7]=2;ev[8]=0x36;ev[12]=KEY_OK;sp_routed=0;
   assert(sp_key(KEY_OK)==7&&ev[12]==KEY_EXIT&&sp_routed==1&&es.open&&es.mode==ENC_ROW);enc_close();
   enc_core.have=0;assert(!sp_sync()||r[4].state==2);assert(r[4].state==2);   /* no record now: grey */
   *field(sp_ctx,SP_WINDOW_OFF+SP_PAGE*4u)=0;ub_original_row_state=0;ub_original_page_builder=0;ub_original_refresh=0;ub_original_key_router=0;ub_page_refresh=0;ub_event=0;
  }
  enc_on=0;ub_get_ctx=old_ctx;fl_down();
  checks++;
 }
 free(chk);
 printf("room_ui_test passed (%u scenarios)\n",checks);
 return 0;
}
