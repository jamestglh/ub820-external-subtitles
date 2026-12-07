/* UB820 1.82 native OPTIONS extension: the menu payload's hook entry points in apl_dispsrv.
 * Installed hooks run ONLY on the normal display UI thread. The payload is a freestanding PIC
 * DSO, never a standalone player executable. Loader bindings and originals are described in
 * ui_hooks.json; the payload's files in dispsrv_internal.h.
 *
 * Overlay: outside OPTIONS (home screen, menus, playback) the Netflix key opens the
 * UB820 Helper page and, while a subtitle engine runs, the INTERNET key opens External
 * Subtitles (either key switches between them). Every overlay is a modal of the overlay
 * manager (hosts/dispsrv/overlay_mgr.c, the one owner of the modal slot and of the key lease
 * CL0), owned here (ovm): apl_mgr's key filter sends presses over keys.sock and drops them for
 * everything else while the lease shows a modal, except playback keys, which reach the film.
 * The loop adapter (platform/ui/ui_loop.c) is started from the hook on apl_dispsrv's main
 * message callback (0x17c58), so it runs without OPTIONS ever being opened; its 100 ms
 * tick is the payload's timer (timer_tick). The process's one link to engage (hl,
 * platform/ui/helper_link.h) is one of its sources: the SYSTEM topic gives the Helper page's
 * rows, the picker's choices and the overlay manager's button policy, the STYLE topic the
 * room's look. */
#include <stddef.h>
#include <stdint.h>
#include "hosts/dispsrv/dispsrv_internal.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "platform/os/payload_time.h"
#include "platform/log/log.h"
#include "generated/build_info.h"
#include "platform/os/private_record.h"
#include "features/subtitles/ui/live_edit.h"

/* Loader fills these before any branch is installed. ARM function addresses
 * include Thumb bit where appropriate; no fixed-address function calls here. */
unsigned int (*ub_original_root_builder)(int);
void (*ub_original_refresh)(void);
int (*ub_original_key_router)(void);
void *(*ub_get_ctx)(int);
Widget (*ub_lookup)(Widget,const char *);
unsigned int (*ub_get_key)(void *);
int (*ub_register_window)(Widget);
uintptr_t *ub_window_registry;
void *ub_event;
void (*ub_original_input)(void *,int,int);
#define POLL_TICKS 3u     /* the subtitle link's state every 300 ms */
/* The overlay manager, the loop adapter and the link to engage: one each per process. */
struct ub_ov ovm;
static struct ub_ui_loop ui_loop;
struct helper_link hl;
/* ov_end's requests made while the manager was busy (platform/ui/slot.h). */
static struct { uint32_t gen, end; int tail; } ov_want;
void ov_end(uint32_t gen,uint32_t end,int tail){
 if(!gen)return;
 if(ub_ov_busy(&ovm)){ov_want.gen=gen;ov_want.end=end;ov_want.tail=tail;return;}
 if(!(tail&&ub_ov_close_to_tail(&ovm,gen)))(void)ub_ov_close(&ovm,gen,end);
}
void ov_want_act(uint32_t gen,struct ub_ov_action *act){
 if(!ov_want.gen||ov_want.gen!=gen||act->kind!=UB_OV_ACT_KEEP)return;
 act->kind=ov_want.tail?UB_OV_ACT_TAIL:UB_OV_ACT_CLOSE;act->end=ov_want.end;ov_want.gen=0;
}
static void ov_want_flush(void){
 uint32_t g=ov_want.gen;
 if(!g||ub_ov_busy(&ovm))return;
 ov_want.gen=0;
 if(ub_ov_current(&ovm,g))ov_end(g,ov_want.end,ov_want.tail);
}
/* Where the stock routers read this event's key (0x1b69cc, 1.82 and 1.85 alike: a key
 * event, type 2 / 0x36, carries its code at +0x30), or 0 when the event is not of that
 * form. Written only to hand the stock OPTIONS code an OPTION press (0x80), which closes
 * OPTIONS the native way (the PK_EXIT path). */
static uint32_t *event_key_slot(void){
 uint32_t *ev;
 if(!ub_event)return 0;
 ev=*(uint32_t **)ub_event;
 if(!ev||ev[0x1c/4]!=2u||ev[0x20/4]!=0x36u)return 0;
 return &ev[0x30/4];
}
/* Subtitle Settings (stock page 0xb): its rows and value hooks. */
#include "features/subtitles/ui/subtitle_panel.h"
int options_sync_seconds(int32_t *s){
 void *ctx=ub_get_ctx?ub_get_ctx(0x27):0;
 if(!ctx)return -1;
 *s=(int32_t)*field(ctx,SP_SYNC_S_OFF);return 0;
}

/* engage's link (hl): a topic or an answer changed what a page shows (rendered by the tick). */
static int hl_changed;
static void hl_on_change(void *user){(void)user;hl_changed=1;}
static void hl_on_topic(void *user,uint16_t topic,const uint8_t *body,uint16_t len){(void)user;if(topic==UB_STYLE_TOPIC)room_style_topic(body,len);}
static void hl_on_answer(void *user,uint32_t ticket,uint8_t state,int32_t result,const uint8_t *body,uint16_t len){(void)user;room_style_answer(ticket,state,result,body,len);}
static void hl_on_link(void *user,int up){(void)user;room_style_link(up);}
static int timer_tick(void *unused){
 (void)unused;
 if(ub_ov_busy(&ovm))return 1;   /* the manager runs a callback (a nested GTK loop): nothing of the windows is touched */
 ub_ov_tick(&ovm);       /* the slot: channel, lease, tail, page focus, CL1 aborts */
 ov_want_flush();        /* a close a window asked for while the manager was busy */
 live_edit_pump();       /* the one live edit's owner: its ops to their outcomes, also after their windows closed */
 room_tick(m.ticks+1>=POLL_TICKS);
 timing_tick();
 enc_tick();
 sp_table();
 sp_sync();
 if(++m.ticks<POLL_TICKS)return 1;
 m.ticks=0;
 if(m.active&&!m.overlay&&!owner_alive())close_options_page(0);
 picker_poll();
 subtitle_links_pump();   /* the encoding link's transaction and the room's owed Stop, also after their windows closed */
 /* the subtitle engine's state and every ticket of the picker (the link's RAM: no file read), whatever is shown */
 read_status();
 if(m.active){
  if(m.kind==PAGE_SUBS)auto_list();
  else{int changed=hl_changed;hl_changed=0;if(changed&&!m.log_view)render();}
 }
 select_deadline();   /* after this tick's outcomes: an outcome taken wins over the deadline */
 display_flush();     /* the viewer's On / Off */
 return 1;
}
void ub_hook_refresh(void){
 if(m.refresh_guard||ub_ov_busy(&ovm)){if(ub_original_refresh)ub_original_refresh();return;}
 m.refresh_guard=1;
 if(m.active&&!m.overlay&&!owner_alive())close_options_page(0);
 if(ub_original_refresh)ub_original_refresh();
 if(m.ctx&&ub_get_ctx&&ub_get_ctx(0x27)==m.ctx&&root_window(m.ctx)==m.owner){present_root();sync_preview();if(m.active&&!m.overlay){if(!m.hidden)gtk_widget_show(m.window);render();}}
 m.refresh_guard=0;
}
/* What the overlay manager asks of this process (overlay_mgr.h). */
static int host_options_shown(void *c){(void)c;return options_shown();}
static uint32_t host_page_focus(void *c){
 (void)c;
 if(!m.active||m.overlay||m.preview||!owner_alive())return 0;
 return m.kind==PAGE_SUBS?UB_OV_KIND_PICKER:UB_OV_KIND_HELPER;
}
static int host_helper_page_shown(void *c){(void)c;return m.active&&!m.overlay;}
static int host_engine_live(void *c){(void)c;return subs_engine_live();}
/* The button policy (CL0) from engage's SYSTEM topic: the remote module's NETFLIX_KEY and
 * INTERNET_KEY values while its payload runs (REMOTE_KEYS), and EXTSUB. Before the first snapshot
 * nothing is routed; while engage is gone the last snapshot's policy stays. */
uint32_t ub_button_policy(const struct helper_model *md){
 uint32_t f,policy=0;int32_t netflix=-1,internet=-1;
 if(!md->have_sys)return 0;
 f=md->sys.hdr.flags;
 for(unsigned i=0;i<md->sys.hdr.option_count;i++){
  if(md->sys.opt[i].id==UB_SYS_O_NETFLIX_KEY)netflix=md->sys.opt[i].value;
  if(md->sys.opt[i].id==UB_SYS_O_INTERNET_KEY)internet=md->sys.opt[i].value;
 }
 if(f&UB_SYS_F_REMOTE_KEYS){
  if(netflix==UB_SYS_NETFLIX_HELPER)policy|=UB_KEY_NETFLIX_HELPER;
  if(netflix==UB_SYS_NETFLIX_NOTHING)policy|=UB_KEY_NETFLIX_OFF;
  if(internet==UB_SYS_INTERNET_SUBTITLES)policy|=UB_KEY_INTERNET_SUBS;
 }
 if(f&UB_SYS_F_EXTSUB)policy|=UB_KEY_EXTSUB_ENABLED;
 return policy;
}
static uint32_t host_button_policy(void *c){(void)c;return ub_button_policy(&hl.model);}
static const struct ub_ov_modal *host_modal(void *c,uint32_t kind){(void)c;return kind==UB_OV_KIND_PICKER?&ov_picker:kind==UB_OV_KIND_HELPER?&ov_helper:0;}
/* RED in the tail after the overlay closed itself: the toggle, with no window */
static void host_tail_red(void *c){(void)c;if(!m.active)toggle_subs();}
/* a colour key for the focused OPTIONS page; one after the focus left the page is dropped */
static void host_page_key(void *c,uint32_t key){
 (void)c;
 if(m.active&&!m.overlay&&!m.preview&&key>=KEY_BLUE&&key<=KEY_YELLOW&&owner_alive())(void)page_key(key);
}
static const struct ub_ov_host ov_host={0,host_options_shown,host_page_focus,host_helper_page_shown,host_engine_live,
                                       host_button_policy,host_modal,host_tail_red,host_page_key};
static void menu_tick(void *unused){(void)timer_tick(unused);}
void ensure_timer(void){
 if(m.timer)return;
 ub_ov_init(&ovm,&ov_host,&ui_loop);
 if(ub_ui_loop_start(&ui_loop,menu_tick,0))return;
 m.timer=1;
 hl.changed=hl_on_change;hl.topic=hl_on_topic;hl.answer=hl_on_answer;hl.link=hl_on_link;
 (void)helper_link_start(&hl,&ui_loop,UB_BUS_ROLE_DISPSRV,UB_ENGAGE_SUB_SYSTEM|UB_ENGAGE_SUB_STORE_STATE|UB_ENGAGE_SUB_STYLE);
 (void)sub_link_start(&ui_loop);   /* bdplay.sock: the subtitle engine */
 ub_ov_tick(&ovm);       /* the key channel, at once */
}
/* the payload's identity line in the one RAM log, once, at its first Helper code path */
static uint32_t identity_said;
static void payload_identity(void){
 if(!__atomic_load_n(&identity_said,__ATOMIC_ACQUIRE)&&!__atomic_exchange_n(&identity_said,1,__ATOMIC_ACQ_REL))
  (void)ub_log_payload_identity("dispsrv","ui_menu",UB_HELPER_VERSION,(unsigned)UB_BUILD_ID);
}
/* apl_dispsrv's main message callback (gdk_input_add, UI thread): starts the
 * payload's timer the first time it runs. */
void ub_hook_input(void *data,int source,int condition){
 payload_identity();
 ensure_timer();
 if(ub_original_input)ub_original_input(data,source,condition);
}
int ub_hook_key_router(void){
 unsigned int key=ub_get_key?ub_get_key(ub_event):0;void *ctx=ub_get_ctx?ub_get_ctx(0x27):0;unsigned int s;
 int rc;
 /* the stock event as it came while the slot changes (its key is never rewritten for an open
  * the slot would refuse) or while an overlay holds the keys */
 if(ub_ov_busy(&ovm)||(m.active&&m.overlay))return ub_original_key_router?ub_original_key_router():0;
 if(m.active&&!m.preview){
  if(!owner_alive()){close_options_page(0);return ub_original_key_router?ub_original_key_router():0;}
  switch(page_key(key)){
  case PK_EXIT:close_options_page(1);return ub_original_key_router?ub_original_key_router():0;
  /* Subtitle Configurator: OPTIONS closes as on OPTION, then the room opens over the picture */
  case PK_ROOM:{
   /* only when stock can be handed the OPTION press: else the page stays as it is */
   uint32_t *slot=event_key_slot();
   if(!slot||!ub_original_key_router)return 0;
   close_options_page(1);*slot=KEY_EXIT;rc=ub_original_key_router();room_open(0);return rc;
  }
  /* Return: the focus goes back to the tile, the page stays as its preview */
  case PK_CLOSE:m.preview=1;m.header=0;m.drop_kind=DROP_NONE;m.log_view=0;ub_ov_refresh(&ovm);render();ub_hook_refresh();return 0;
  /* Playback/status keys still reach stock global handling after closing the
   * child. Unknown direction/repeat keys must never mutate hidden stock rows. */
  case PK_OTHER:close_options_page(1);rc=ub_original_key_router?ub_original_key_router():0;sync_preview();return rc;
  default:return 0;
  }
 }
 {int r=sp_key(key);if(r>=0)return r;}   /* Subtitle Settings: the room, the timing window */
 if(ctx&&ctx==m.ctx&&root_window(ctx)==m.owner&&*field(ctx,PAGE_OFF)==0&&(key==KEY_OK||key==KEY_RIGHT)){
  s=*field(ctx,SELECT_OFF);
  if(m.count&&s>=m.base&&s<m.base+m.count){
   unsigned int kind=m.kinds[s-m.base];
   if(m.active&&m.kind!=kind)close_options_page(0);
   if(!m.active)open_child(kind);
   if(m.active){m.preview=0;render();ub_ov_refresh(&ovm);}
   return 0;
  }
 }
 rc=ub_original_key_router?ub_original_key_router():0;
 sync_preview();
 ub_ov_refresh(&ovm);
 return rc;
}
