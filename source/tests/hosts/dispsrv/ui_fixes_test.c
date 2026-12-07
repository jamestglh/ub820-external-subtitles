/* OPTIONS menu fixes (partial list, lost Cancel, ended engine, overlay focus,
 * tile retry, FIFO close-on-exec, log option from the SYSTEM topic, CTK text, hidden root). Real
 * menu code with the brightness fixture's files, clock and CTK stubs; tile
 * images go to a private folder. */
#define _GNU_SOURCE
#include <errno.h>
#include <assert.h>
#include <fcntl.h>
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <signal.h>
#include <sys/wait.h>
static char tile_folder[64];
static unsigned tile_opens,tile_failures;
static int ui_test_unlink(const char *path){return unlink(path);}
static int ui_test_open(const char *path,int flags,...){
 char moved[128];mode_t mode=0;
 if(flags&O_CREAT){va_list a;va_start(a,flags);mode=(mode_t)va_arg(a,int);va_end(a);}
 if(!strncmp(path,"/tmp/ub820_tile_",16)){
  tile_opens++;if(tile_failures){tile_failures--;errno=ENOSPC;return -1;}
  snprintf(moved,sizeof moved,"%s/%s",tile_folder,path+5);path=moved;
 }
 return open(path,flags,mode);
}
#define open ui_test_open
#define unlink ui_test_unlink
#define main brightness_ui_fixture_main
#include "subtitle_brightness_ui_test.c"
#undef main
#undef open
#undef unlink

/* What gdk_mbstowcs needs: the whole string converts in a UTF-8 locale. */
static int converts(const char *text){return mbstowcs(0,text,0)!=(size_t)-1;}
static uint32_t context[0x3500/sizeof(uint32_t)];
static void *menu_context(int kind){return kind==0x27?context:0;}
static void tick(void){m.ticks=POLL_TICKS-1;assert(timer_tick(0)==1);}
/* CLASS-2: a nested GTK iteration while the manager is busy (inside the picker's opened(), after
 * it marked the page active and before the window is shown; inside a modal's key()) runs the
 * real menu timer and all four native hooks. They see ub_ov_busy() and leave the windows and
 * the stock event alone: the timer returns, router, refresh and root builder pass to stock. */
static unsigned nest_stock_calls,nest_refresh_calls,nest_builder_calls,nest_runs;
static int nest_stock_router(void){nest_stock_calls++;return 7;}
static void nest_stock_refresh(void){nest_refresh_calls++;}
static unsigned int nest_stock_builder(int u){(void)u;nest_builder_calls++;return 5;}
static void nest_hooks(uint32_t gen,uint32_t phase){
 unsigned ticks,r=nest_stock_calls,f=nest_refresh_calls,b=nest_builder_calls;struct menu_state before;
 assert(ub_ov_busy(&ovm)&&ovm.phase==phase);
 m.ticks=POLL_TICKS-1;ticks=m.ticks;before=m;
 assert(timer_tick(0)==1);                     /* the full poll would see no engine and close */
 assert(m.active&&m.overlay&&m.ov_gen==gen&&m.ticks==ticks);
 assert(ub_hook_key_router()==7&&nest_stock_calls==r+1);   /* passed through untouched */
 ub_hook_refresh();assert(nest_refresh_calls==f+1);
 {void *(*old_ctx)(int)=ub_get_ctx;ub_get_ctx=menu_context;   /* an OPTIONS root the builder would adopt */
  assert(ub_hook_root_builder(0)==5&&nest_builder_calls==b+1);
  ub_get_ctx=old_ctx;}
 assert(!memcmp(&before,&m,sizeof m));         /* nothing of the page changed */
 nest_runs++;
}
static int nest_opened(void *self,uint32_t gen){
 (void)self;m.active=1;m.overlay=1;m.kind=PAGE_SUBS;m.window=0;m.ov_gen=gen;
 nest_hooks(gen,UB_OV_P_OPENING);
 return 0;
}
static void nest_key(void *self,uint32_t gen,uint32_t key,struct ub_ov_action *act){(void)self;(void)key;(void)act;nest_hooks(gen,UB_OV_P_KEY);}
static void nest_closed(void *self,uint32_t gen,uint32_t end){(void)self;(void)end;if(m.ov_gen==gen){m.active=0;m.overlay=0;m.ov_gen=0;}}
static const struct ub_ov_modal nest_picker={UB_OV_KIND_PICKER,nest_opened,nest_key,nest_closed,(void *)(uintptr_t)PAGE_SUBS};
/* CLASS-2: the page's real build fails after CTK_window_new (its registration refused) */
static Widget reg_w;static unsigned page_closed_calls;
static int refuse_register(Widget w){reg_w=w;return -1;}
static void counted_closed(void *self,uint32_t gen,uint32_t end){page_closed_calls++;ov_page_closed(self,gen,end);}
static const struct ub_ov_modal counted_picker={UB_OV_KIND_PICKER,ov_page_opened,ov_page_key,counted_closed,(void *)(uintptr_t)PAGE_SUBS};
int main(void){
 char dir[]="/tmp/ub820-ui-fixes-XXXXXX",row[200],name[UB_NAME_BYTES];unsigned cases=0;
 assert(setlocale(LC_CTYPE,"C.UTF-8"));
 assert(mkdtemp(dir));
 snprintf(tile_folder,sizeof tile_folder,"%s",dir);
 /* CLASS-2: the picker's build fails after CTK_window_new: opened() fails atomically. The window
  * is destroyed exactly once, closed() never runs, nothing of the page stays, the slot is NONE. */
 reset(100,255);slot_start();
 {int (*old_reg)(Widget)=ub_register_window;unsigned p0=ovm.publications;
  ub_register_window=refuse_register;reg_w=0;page_closed_calls=0;
  assert(ub_ov_open(&ovm,&counted_picker,UB_OV_REPLACE)==0);
  assert(reg_w&&widget(reg_w)->destroyed==1&&page_closed_calls==0);
  assert(!m.window&&!m.active&&!m.overlay&&!m.ov_gen&&ovm.state==UB_OV_S_NONE&&ovm.publications==p0+2&&!ub_ov_busy(&ovm));
  ub_register_window=old_reg;
  /* and the next open builds it */
  {uint32_t g=ub_ov_open(&ovm,&counted_picker,UB_OV_REPLACE);
   assert(g&&m.active&&m.overlay&&m.ov_gen==g);overlay_key(KEY_BACK);assert(ovm.state==UB_OV_S_NONE&&page_closed_calls==1&&!m.active);}}
 cases++;
 /* CLASS-2: the very first allocation fails (CTK_window_new returns none): the same atomic
  * failure; nothing of the overlay stays in the page state, so OPTIONS previews work after */
 {struct descriptor *d;unsigned c0=page_closed_calls;
  reset(100,255);slot_start();fail_window_new=1;
  assert(ub_ov_open(&ovm,&counted_picker,UB_OV_REPLACE)==0&&page_closed_calls==c0);
  assert(!m.window&&!m.active&&!m.overlay&&!m.ov_gen&&ovm.state==UB_OV_S_NONE);
  fail_window_new=0;
  memset(&m,0,sizeof m);memset(context,0,sizeof context);
  *field(context,ROOT_WINDOW_OFF)=1;*field(context,SHOWN_OFF)=1;*field(context,PAGE_OFF)=0;
  *field(context,SELECT_OFF)=0;m.base=0;m.count=1;m.kinds[0]=PAGE_HELPER;
  m.ctx=context;m.owner=root_window(context);ub_get_ctx=menu_context;
  d=(struct descriptor *)((char *)context+ROW_OFF);d->id=CUSTOM_ID;d->child=0;
  ub_hook_key_router();assert(m.active&&m.preview&&!m.overlay);   /* the tile's preview shows */
  close_child(0);ub_get_ctx=0;memset(&m,0,sizeof m);}
 cases++;
 /* the OPTIONS root rebuilt with another context while an overlay waits for its LIST:
  * the overlay's request stays its own */
 {void *(*old_ctx)(int)=ub_get_ctx;
  reset(100,255);m.timer=1;   /* the payload's timer runs (the builder would start it) */
  m.overlay=1;m.active=1;m.ctx=0;m.owner=0;m.pending=1;m.pending_op=UB_SUB_Q_LIST;
  memset(context,0,sizeof context);*field(context,ROOT_WINDOW_OFF)=1;ub_get_ctx=menu_context;
  (void)ub_hook_root_builder(0);
  assert(m.ctx==context&&m.pending==1&&m.pending_op==UB_SUB_Q_LIST&&m.overlay&&m.active);
  ub_get_ctx=old_ctx;m.overlay=0;m.active=0;m.pending=0;m.pending_op=0;m.ctx=0;m.owner=0;}
 cases++;
 /* the OPTIONS root destroyed (GTK "destroy") while an overlay
  * holds the mailbox: only the root's records go, the overlay's request stays its own */
 {Widget owner=(Widget)(uintptr_t)context;
  reset(100,255);m.owner=owner;m.count=2;m.overlay=1;m.active=1;m.pending=1;m.pending_op=UB_SUB_Q_LIST;
  owner_destroyed(owner,0);
  assert(!m.owner&&!m.count&&m.pending==1&&m.pending_op==UB_SUB_Q_LIST&&m.overlay&&m.active);
  m.overlay=0;m.active=0;m.pending=0;m.pending_op=0;}
 cases++;
 /* CLASS-2: the timer and the four native hooks nested inside opened() and inside key() */
 {int (*old_router)(void)=ub_original_key_router;void (*old_refresh)(void)=ub_original_refresh;unsigned int (*old_builder)(int)=ub_original_root_builder;uint32_t g;
  reset(100,255);slot_start();ub_original_key_router=nest_stock_router;ub_original_refresh=nest_stock_refresh;ub_original_root_builder=nest_stock_builder;
  g=ub_ov_open(&ovm,&nest_picker,UB_OV_REPLACE);
  assert(g&&nest_runs==1&&ovm.state==UB_OV_S_MODAL&&!ub_ov_busy(&ovm)&&m.active&&m.ov_gen==g);
  overlay_key(KEY_DOWN);assert(nest_runs==2&&ovm.state==UB_OV_S_MODAL&&ovm.gen==g);
  assert(ub_ov_close(&ovm,g,UB_OV_END_USER)&&ovm.state==UB_OV_S_NONE);
  ub_original_key_router=old_router;ub_original_refresh=old_refresh;ub_original_root_builder=old_builder;m.active=0;m.overlay=0;m.ov_gen=0;cases++;}

 /* 14. The normal key path never shows a preview under a hidden root. */
 {struct descriptor *d;
  memset(&m,0,sizeof m);memset(context,0,sizeof context);
  *field(context,ROOT_WINDOW_OFF)=1;*field(context,SHOWN_OFF)=0;*field(context,PAGE_OFF)=0;
  *field(context,SELECT_OFF)=0;m.base=0;m.count=1;m.kinds[0]=PAGE_HELPER;
  m.ctx=context;m.owner=root_window(context);ub_get_ctx=menu_context;
  d=(struct descriptor *)((char *)context+ROW_OFF);d->id=CUSTOM_ID;d->child=0;
  ub_hook_key_router();assert(!m.active&&!m.preview);
  *field(context,SHOWN_OFF)=1;ub_hook_key_router();assert(m.active&&m.preview);close_child(0);
  ub_get_ctx=0;memset(&m,0,sizeof m);cases++;}
 /* 14b. Previewing the subtitle tile leaves the Helper page's actions alone:
  * no notice cleared, no CPU_REFRESH sent. */
 {struct descriptor *d;uint32_t cpu_ticket;int32_t v[UB_SYS_O_LAST+1];
  for(unsigned i=0;i<=UB_SYS_O_LAST;i++){v[i]=-1;}
  v[UB_SYS_O_CPU_OPTIMIZE]=0;
  sys_feed_init(UB_SYS_F_CPU_ENABLED,UB_SYS_LOG_MENU,v);sys_feed_send();cpu_ticket=hl.model.act[UB_SYS_A_CPU_REFRESH].ticket;
  memset(&m,0,sizeof m);memset(context,0,sizeof context);
  *field(context,ROOT_WINDOW_OFF)=1;*field(context,SHOWN_OFF)=1;*field(context,PAGE_OFF)=0;
  *field(context,SELECT_OFF)=0;m.base=0;m.count=1;m.kinds[0]=PAGE_SUBS;
  m.ctx=context;m.owner=root_window(context);ub_get_ctx=menu_context;
  d=(struct descriptor *)((char *)context+ROW_OFF);d->id=CUSTOM_ID;d->child=0;
  ub_hook_key_router();assert(m.active&&m.preview&&m.kind==PAGE_SUBS);
  assert(hl.model.act[UB_SYS_A_CPU_REFRESH].ticket==cpu_ticket);
  close_child(0);ub_get_ctx=0;memset(&m,0,sizeof m);cases++;}
 /* 8. The key channel's descriptors are closed on exec (apl_dispsrv starts programs). */
 slot_start();
 assert((fcntl(ovm.ch.sock_fd,F_GETFD)&FD_CLOEXEC)&&(fcntl(ovm.ch.lease_fd,F_GETFD)&FD_CLOEXEC)&&(fcntl(ovm.ch.lock_fd,F_GETFD)&FD_CLOEXEC));cases++;

 /* 11. A root hidden by the native "hide all panels" path (bit 0 of ctx+0x5b4 clear) is not a live owner. */
 memset(&m,0,sizeof m);memset(context,0,sizeof context);
 *field(context,ROOT_WINDOW_OFF)=1;*field(context,COUNT_OFF)=2;*field(context,SELECT_OFF)=0;
 m.ctx=context;m.owner=root_window(context);ub_get_ctx=menu_context;
 *field(context,SHOWN_OFF)=1;assert(owner_alive());*field(context,SHOWN_OFF)=3;assert(owner_alive());
 *field(context,SHOWN_OFF)=2;assert(!owner_alive());*field(context,SHOWN_OFF)=1;
 *field(context,0x33e4)=1;assert(!owner_alive());*field(context,0x33e4)=0;cases++;

 /* 6. Building OPTIONS while the overlay is open leaves the stock focus alone. */
 m.overlay=1;m.active=1;m.kind=PAGE_HELPER;ub_hook_root_builder(0);
 assert(*field(context,COUNT_OFF)>2&&*field(context,SELECT_OFF)==0);
 m.overlay=0;memset(&m,0,sizeof m);*field(context,COUNT_OFF)=2;*field(context,SELECT_OFF)=0;
 m.ctx=context;m.owner=root_window(context);m.active=1;m.kind=PAGE_HELPER;ub_hook_root_builder(0);
 assert(m.kinds[*field(context,SELECT_OFF)-m.base]==PAGE_HELPER);cases++;  /* an open OPTIONS page still keeps its tile */
 m.active=0;ub_get_ctx=0;

 /* 7. A failed tile write is retried on a later build (bounded, TILE_TRIES). */
 tile_failures=2;tile_opens=0;
 assert(!tile_ready()&&tile_opens==1);assert(!tile_ready()&&tile_opens==2);
 assert(tile_ready()&&tile_opens==10);assert(tile_ready()&&tile_opens==10);cases++;

 /* 9. "Save log to USB" is offered only while the log module runs (the SYSTEM topic's log mode is
  * not OFF); with save=always the row says so and pressing it sends nothing. */
 {unsigned ids[HELPER_ROWS],n;int32_t v[UB_SYS_O_LAST+1];uint32_t t;
  for(unsigned i=0;i<=UB_SYS_O_LAST;i++){v[i]=-1;}
  v[UB_SYS_O_BD_REGION]=0;
  memset(&m,0,sizeof m);m.kind=PAGE_HELPER;
  sys_feed_init(0,UB_SYS_LOG_MENU,v);sys_feed_send();n=helper_rows(ids);assert(ids[n-1]==H_SAVE&&!strcmp(helper_text(H_SAVE),"Save log to USB"));
  sys_feed_init(0,UB_SYS_LOG_OFF,v);sys_feed_send();n=helper_rows(ids);assert(ids[n-1]==H_LOG);
  sys_feed_init(0,UB_SYS_LOG_ALWAYS,v);sys_feed_send();n=helper_rows(ids);assert(ids[n-1]==H_SAVE&&strstr(helper_text(H_SAVE),"automatically"));
  t=hl.model.act[UB_SYS_A_LOG_SAVE].ticket;m.selected=n-1;choose_helper();assert(hl.model.act[UB_SYS_A_LOG_SAVE].ticket==t);
  sys_feed_init(0,UB_SYS_LOG_MENU,v);sys_feed_send();choose_helper();assert(hl.model.act[UB_SYS_A_LOG_SAVE].ticket!=t);
  memset(&m,0,sizeof m);cases++;}

 /* 9b. Every list of the Helper page sends its choice (Auto power-off and
  * CPU optimization must not close without a send): every drop kind is either in the one
  * registry of option lists or one of the kinds with their own paths; for each option list, OK on
  * another value sends a SET_OPTION for its option */
 {int32_t v[UB_SYS_O_LAST+1];unsigned opened=0;
  for(unsigned i=0;i<=UB_SYS_O_LAST;i++){v[i]=-1;}
  v[UB_SYS_O_BD_REGION]=0;v[UB_SYS_O_DVD_REGION]=0;v[UB_SYS_O_NETFLIX_KEY]=0;v[UB_SYS_O_AUTO_OFF]=0;v[UB_SYS_O_CPU_OPTIMIZE]=0;v[UB_SYS_O_DVD_PAL]=0;v[UB_SYS_O_UOP]=0;
  memset(&m,0,sizeof m);m.kind=PAGE_HELPER;
  sys_feed_init(UB_SYS_F_CPU_ENABLED,UB_SYS_LOG_MENU,v);sys_feed_send();
  for(unsigned kind=0;kind<DROP_KINDS;kind++){
   const struct option_drop *d=option_drop(kind);uint32_t before;unsigned n;const struct hm_choice *c;
   if(!d){assert(kind==DROP_NONE||kind==DROP_SUBS||kind==DROP_BRIGHTNESS);continue;}
   open_drop(kind);assert(m.drop_kind==kind);
   c=hm_choices(d->list,&n);assert(n>1);
   m.drop_sel=c[0].value==0?1:0;before=hl.model.opt[d->option].ticket;
   take_drop();assert(m.drop_kind==DROP_NONE&&hl.model.opt[d->option].ticket!=before);
   opened++;
  }
  assert(opened==sizeof option_drops/sizeof *option_drops);
  sys_feed_fresh_queue();   /* one queued choice per option list: the cases below start with room */
  memset(&m,0,sizeof m);cases++;}
 /* 9c. PAL DVD: offered (an NTSC-only unit) it is the row after DVD region, Off/On, its list opens on
  * the current value and OK on the other one sends DVD_PAL; not offered (a unit that plays PAL
  * itself) there is no row at all, the rows around it close up */
 {unsigned ids[HELPER_ROWS],n,k;int32_t v[UB_SYS_O_LAST+1];char buf[64];uint32_t before;
  for(unsigned i=0;i<=UB_SYS_O_LAST;i++){v[i]=-1;}
  v[UB_SYS_O_BD_REGION]=0;v[UB_SYS_O_DVD_REGION]=0;v[UB_SYS_O_NETFLIX_KEY]=0;v[UB_SYS_O_DVD_PAL]=UB_SYS_OFF;
  memset(&m,0,sizeof m);m.kind=PAGE_HELPER;
  sys_feed_init(UB_SYS_F_REMOTE_KEYS,UB_SYS_LOG_OFF,v);sys_feed_send();n=helper_rows(ids);
  for(k=0;k<n&&ids[k]!=H_PAL;k++){}
  assert(k<n&&k>0&&ids[k-1]==H_DVD&&ids[k+1]==H_NETFLIX&&!strcmp(helper_text(H_PAL),"PAL DVD")&&!strcmp(helper_value(H_PAL,buf,sizeof buf),"Off"));
  m.selected=k;choose_helper();assert(m.drop_kind==DROP_PAL&&m.drop_count==2&&hm_choices(HM_LIST_ONOFF,&n)[m.drop_sel].value==UB_SYS_OFF);
  before=hl.model.opt[UB_SYS_O_DVD_PAL].ticket;m.drop_sel=hm_choice_index(HM_LIST_ONOFF,UB_SYS_ON);take_drop();
  assert(m.drop_kind==DROP_NONE&&hl.model.opt[UB_SYS_O_DVD_PAL].ticket!=before);
  v[UB_SYS_O_DVD_PAL]=UB_SYS_ON;sys_feed_init(UB_SYS_F_REMOTE_KEYS,UB_SYS_LOG_OFF,v);sys_feed_send();assert(!strcmp(helper_value(H_PAL,buf,sizeof buf),"On"));
  v[UB_SYS_O_DVD_PAL]=-1;sys_feed_init(UB_SYS_F_REMOTE_KEYS,UB_SYS_LOG_OFF,v);sys_feed_send();n=helper_rows(ids);
  for(k=0;k<n;k++)assert(ids[k]!=H_PAL);
  for(k=0;k<n&&ids[k]!=H_DVD;k++){}
  assert(k+1<n&&ids[k+1]==H_NETFLIX);
  memset(&m,0,sizeof m);cases++;}
 /* 9d. The PAL DVD list open when the option stops being offered (the gate gone): OK sends nothing,
  * and the page closes the list before it draws the compacted rows */
 {unsigned ids[HELPER_ROWS],n,k;int32_t v[UB_SYS_O_LAST+1];uint32_t before;
  for(unsigned i=0;i<=UB_SYS_O_LAST;i++){v[i]=-1;}
  v[UB_SYS_O_BD_REGION]=0;v[UB_SYS_O_DVD_REGION]=0;v[UB_SYS_O_DVD_PAL]=UB_SYS_OFF;
  memset(&m,0,sizeof m);m.kind=PAGE_HELPER;
  sys_feed_init(0,UB_SYS_LOG_OFF,v);sys_feed_send();n=helper_rows(ids);
  for(k=0;k<n&&ids[k]!=H_PAL;k++){}
  m.selected=k;choose_helper();assert(m.drop_kind==DROP_PAL);
  v[UB_SYS_O_DVD_PAL]=-1;sys_feed_init(0,UB_SYS_LOG_OFF,v);sys_feed_send();
  before=hl.model.opt[UB_SYS_O_DVD_PAL].ticket;m.drop_sel=hm_choice_index(HM_LIST_ONOFF,UB_SYS_ON);take_drop();
  assert(m.drop_kind==DROP_NONE&&hl.model.opt[UB_SYS_O_DVD_PAL].ticket==before);
  m.selected=0;choose_helper();m.drop_kind=DROP_PAL;helper_drop_check();assert(m.drop_kind==DROP_NONE);
  memset(&m,0,sizeof m);cases++;}
 /* 9e. Unlock disc controls: offered it is the row after DVD region, Off/On, its list opens on the
  * current value and OK on the other one sends UOP; not offered there is no row at all, the rows
  * around it close up */
 {unsigned ids[HELPER_ROWS],n,k;int32_t v[UB_SYS_O_LAST+1];char buf[64];uint32_t before;
  for(unsigned i=0;i<=UB_SYS_O_LAST;i++){v[i]=-1;}
  v[UB_SYS_O_BD_REGION]=0;v[UB_SYS_O_DVD_REGION]=0;v[UB_SYS_O_NETFLIX_KEY]=0;v[UB_SYS_O_UOP]=UB_SYS_OFF;
  memset(&m,0,sizeof m);m.kind=PAGE_HELPER;
  sys_feed_init(UB_SYS_F_REMOTE_KEYS,UB_SYS_LOG_OFF,v);sys_feed_send();n=helper_rows(ids);
  for(k=0;k<n&&ids[k]!=H_UOP;k++){}
  assert(k<n&&k>0&&ids[k-1]==H_DVD&&ids[k+1]==H_NETFLIX&&!strcmp(helper_text(H_UOP),"Unlock disc controls")&&!strcmp(helper_value(H_UOP,buf,sizeof buf),"Off"));
  m.selected=k;choose_helper();assert(m.drop_kind==DROP_UOP&&m.drop_count==2&&hm_choices(HM_LIST_ONOFF,&n)[m.drop_sel].value==UB_SYS_OFF);
  before=hl.model.opt[UB_SYS_O_UOP].ticket;m.drop_sel=hm_choice_index(HM_LIST_ONOFF,UB_SYS_ON);take_drop();
  assert(m.drop_kind==DROP_NONE&&hl.model.opt[UB_SYS_O_UOP].ticket!=before);
  v[UB_SYS_O_UOP]=UB_SYS_ON;sys_feed_init(UB_SYS_F_REMOTE_KEYS,UB_SYS_LOG_OFF,v);sys_feed_send();assert(!strcmp(helper_value(H_UOP,buf,sizeof buf),"On"));
  m.drop_kind=DROP_NONE;
  v[UB_SYS_O_UOP]=-1;sys_feed_init(UB_SYS_F_REMOTE_KEYS,UB_SYS_LOG_OFF,v);sys_feed_send();
  n=helper_rows(ids);for(k=0;k<n;k++)assert(ids[k]!=H_UOP);
  for(k=0;k<n&&ids[k]!=H_DVD;k++){}
  assert(k+1<n&&ids[k+1]==H_NETFLIX);
  memset(&m,0,sizeof m);cases++;}
 /* 9f. The Unlock disc controls list open when the option stops being offered: OK sends nothing, and
  * the page closes the list before it draws the compacted rows (the one check for every option list) */
 {unsigned ids[HELPER_ROWS],n,k;int32_t v[UB_SYS_O_LAST+1];uint32_t before;
  for(unsigned i=0;i<=UB_SYS_O_LAST;i++){v[i]=-1;}
  v[UB_SYS_O_BD_REGION]=0;v[UB_SYS_O_DVD_REGION]=0;v[UB_SYS_O_UOP]=UB_SYS_OFF;
  memset(&m,0,sizeof m);m.kind=PAGE_HELPER;
  sys_feed_init(0,UB_SYS_LOG_OFF,v);sys_feed_send();n=helper_rows(ids);
  for(k=0;k<n&&ids[k]!=H_UOP;k++){}
  m.selected=k;choose_helper();assert(m.drop_kind==DROP_UOP);
  v[UB_SYS_O_UOP]=-1;sys_feed_init(0,UB_SYS_LOG_OFF,v);sys_feed_send();
  before=hl.model.opt[UB_SYS_O_UOP].ticket;m.drop_sel=hm_choice_index(HM_LIST_ONOFF,UB_SYS_ON);take_drop();
  assert(m.drop_kind==DROP_NONE&&hl.model.opt[UB_SYS_O_UOP].ticket==before);
  m.selected=0;choose_helper();m.drop_kind=DROP_UOP;helper_drop_check();assert(m.drop_kind==DROP_NONE);
  memset(&m,0,sizeof m);cases++;}
 /* 9g. Every row at once (an NTSC-only unit, both new rows offered, every module on): PAL DVD, then
  * Unlock disc controls, right after DVD region; HELPER_ROWS holds them all */
 {unsigned ids[HELPER_ROWS],n;int32_t v[UB_SYS_O_LAST+1];
  for(unsigned i=1;i<=UB_SYS_O_LAST;i++){v[i]=0;}v[0]=-1;
  memset(&m,0,sizeof m);m.kind=PAGE_HELPER;m.extsub=1;
  sys_feed_init(UB_SYS_F_REMOTE_KEYS|UB_SYS_F_POWER_READY|UB_SYS_F_CPU_ENABLED|UB_SYS_F_SSH_ENABLED,UB_SYS_LOG_MENU,v);sys_feed_send();
  n=helper_rows(ids);
  assert(n==HELPER_ROWS&&ids[0]==H_ROOM&&ids[1]==H_REGION&&ids[2]==H_DVD&&ids[3]==H_PAL&&ids[4]==H_UOP&&ids[5]==H_NETFLIX&&ids[n-1]==H_SAVE);
  memset(&m,0,sizeof m);cases++;}
 /* 10. CTK text: complete valid UTF-8 only, at most UI_TEXT_CHARS characters. */
 assert(!strcmp(ui_display(row,sizeof row,"abc\xc3",UI_TEXT_CHARS),"abc?"));
 assert(!strcmp(ui_display(row,sizeof row,"\xc3\xa9t\xc3\xa9",UI_TEXT_CHARS),"\xc3\xa9t\xc3\xa9"));
 assert(!strcmp(ui_display(row,sizeof row,"a\xe2\x82",UI_TEXT_CHARS),"a??"));
 assert(!strcmp(ui_display(row,sizeof row,"\xed\xa0\x80|\xc0\xaf|\xf4\x90\x80\x80|\xf0\x9f\x98\x80",UI_TEXT_CHARS),"???|??|????|\xf0\x9f\x98\x80"));
 assert(!strcmp(ui_display(row,sizeof row,"a\tb\x7f",UI_TEXT_CHARS),"a b "));
 {char line[600];memset(line,'x',sizeof line-1);line[sizeof line-1]=0;
  ui_display(row,sizeof row,line,UI_TEXT_CHARS);assert(strlen(row)==UI_TEXT_CHARS+3&&!strcmp(row+UI_TEXT_CHARS,"..."));
  for(unsigned i=0;i+2<sizeof line;i+=2){line[i]='\xc3';line[i+1]='\xa9';}line[sizeof line-1]=0;
  ui_display(row,40,line,UI_TEXT_CHARS);assert(strlen(row)<40&&converts(row)&&strstr(row,"..."));
  /* Log lines (up to ~510 bytes) cut inside a character reach CTK as valid, bounded text. */
  reset(50,128);memset(line,'y',sizeof line);line[500]='\xe2';line[501]='\x82';line[502]=0;memcpy(line,"z\xc3",2);
  m.log_lines[0]=line;m.log_count=1;m.log_view=1;render();
  assert(converts(widget(m.rows[0])->text)&&strlen(widget(m.rows[0])->text)<=UI_TEXT_CHARS+3&&!strncmp(widget(m.rows[0])->text,"z?",2));
  m.log_view=0;m.log_count=0;}
 /* Invalid raw path bytes are only sanitized for display (row, folder line, full name). */
 reset(50,128);strcpy(subs_view.dir,"/mnt/usb/Caf\xe9");subs_view.count=1;subs_view.items[0].kind=UB_KIND_FILE;
 strcpy(subs_view.items[0].name,"sub\xe9.srt");strcpy(subs_view.items[0].path,"/mnt/usb/Caf\xe9/sub\xe9.srt");strcpy(subs_view.current,subs_view.items[0].path);m.selected=0;
 render();assert(converts(widget(m.rows[0])->text)&&converts(widget(m.crumb)->text));
 /* the folder line has the folder; a whole name is not repeated under the list */
 assert(strstr(widget(m.crumb)->text,"Caf?")&&strstr(widget(m.rows[0])->text,"sub?.srt")&&!widget(m.info)->text[0]);
 assert((unsigned char)subs_view.dir[strlen(subs_view.dir)-1]==0xe9);cases++;
 /* A file name cut inside a character: rows show the path's last part, cut
  * in the middle (U+2026) to fit, always as complete UTF-8. */
 reset(50,128);memset(name,'n',sizeof name);memcpy(name+UB_NAME_BYTES-3,"\xe2\x82",2);name[UB_NAME_BYTES-1]=0;
 subs_view.count=1;subs_view.items[0].kind=UB_KIND_FILE;memcpy(subs_view.items[0].name,name,sizeof name);snprintf(subs_view.items[0].path,UB_PATH_BYTES,"/mnt/usb/%s",name);
 render();assert(converts(widget(m.rows[0])->text)&&strstr(widget(m.rows[0])->text,"\xe2\x80\xa6"));
 /* a cut row: its whole name is shown under the list */
 assert(converts(widget(m.info)->text)&&strstr(widget(m.info)->text,"nnnnnnnnnnnnnnnnnnnn"));
 strcpy(subs_view.items[0].path,"/mnt/usb/nnn\xc3");render();assert(!strcmp(widget(m.rows[0])->text,"nnn?"));cases++;
 /* D5 (G1): a loaded file's loss line is the strip's own second line, each line cut on its own; the focused name gets
  * the lines left (one at the root, none under the folder line); another notice ends the loss line */
 {static const char *const loaded="Loaded long.srt   OPTION: back to the film",*loss="Right-to-left text is shown left to right";
  const char *t,*nl;unsigned lines;
  reset(50,128);memset(name,'n',sizeof name);name[UB_NAME_BYTES-1]=0;strcpy(subs_view.dir,"/mnt/usb");
  subs_view.count=1;subs_view.items[0].kind=UB_KIND_FILE;memcpy(subs_view.items[0].name,name,sizeof name);
  snprintf(subs_view.items[0].path,UB_PATH_BYTES,"/mnt/usb/%s",name);m.selected=0;
  ui_copy(m.notice,loaded,sizeof m.notice);ui_copy(notice2.line,loss,sizeof notice2.line);ui_copy(notice2.of,m.notice,sizeof notice2.of);
  render();t=widget(m.info)->text;
  for(lines=1,nl=t;(nl=strchr(nl,'\n'));nl++)lines++;
  assert(!strncmp(t,loaded,strlen(loaded))&&t[strlen(loaded)]=='\n'&&!strncmp(t+strlen(loaded)+1,loss,strlen(loss))&&lines==3);
  assert(strstr(t,"nnnnnnnnnn"));                                  /* the cut name: one line left */
  /* under a folder line: two lines, notice and loss, the name dropped */
  strcpy(subs_view.dir,"/mnt/usb/Folder");snprintf(subs_view.items[0].path,UB_PATH_BYTES,"/mnt/usb/Folder/%s",name);
  m.view=VIEW_FOLDERS;render();t=widget(m.info)->text;
  assert(widget(m.crumb)->text[0]);for(lines=1,nl=t;(nl=strchr(nl,'\n'));nl++)lines++;
  assert(lines==2&&strstr(t,loss)&&!strstr(t,"nnnnnnnnnn"));
  /* another notice: the loss line is not its line */
  strcpy(subs_view.dir,"/mnt/usb");snprintf(subs_view.items[0].path,UB_PATH_BYTES,"/mnt/usb/%s",name);
  ui_copy(m.notice,"Subtitles on   OPTION: back to the film",sizeof m.notice);render();t=widget(m.info)->text;
  assert(!strstr(t,loss)&&strstr(t,"nnnnnnnnnn"));
  /* M1: a one-line notice stays the strip's first line while a listing runs or a partial list is
   * shown; neither replaces it (the else-chain belongs to the notice, not to its loss line) */
  ui_copy(m.notice,"Subtitles on   OPTION: back to the film",sizeof m.notice);
  m.pending=1;m.pending_op=UB_SUB_Q_LIST;render();t=widget(m.info)->text;
  assert(!strncmp(t,"Subtitles on",12)&&!strstr(t,"Reading the USB stick"));
  m.pending=0;m.pending_op=0;subs_view.result=UB_LIMIT;ui_copy(subs_view.message,"Some folders not searched",sizeof subs_view.message);
  render();t=widget(m.info)->text;
  assert(!strncmp(t,"Subtitles on",12)&&!strstr(t,"Some folders not searched"));
  /* with no notice, each still says its own words */
  m.notice[0]=0;render();assert(strstr(widget(m.info)->text,"Some folders not searched"));
  subs_view.result=UB_OK;subs_view.message[0]=0;m.pending=1;m.pending_op=UB_SUB_Q_LIST;render();
  assert(strstr(widget(m.info)->text,"Reading the USB stick"));
  m.pending=0;m.pending_op=0;
  memset(&notice2,0,sizeof notice2);cases++;}

 close_child(0);
 for(unsigned i=0;i<4;i++)for(unsigned hd=0;hd<2;hd++){char path[160];snprintf(path,sizeof path,"%s/ub820_tile_%s%s.png",dir,tile_files[i].name,hd?"_HD":"");unlink(path);}
 assert(!rmdir(dir));
 printf("ui_fixes_test passed (%u scenarios)\n",cases);return 0;
}
