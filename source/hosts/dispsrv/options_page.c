/* The Helper pages of apl_dispsrv's OPTIONS (1.82, with Helper's modules) and their window.
 * Two categories are added to the OPTIONS root: "External Subtitles" (the .srt picker, while
 * that module is enabled; features/subtitles/ui/picker.c) and "UB820 Helper" (helper_page.c).
 * Both share one child window; m.kind says which page it shows. The same window is the
 * overlay of either page (a modal of the slot, ov_picker and ov_helper). Everything else is
 * reached through files in /tmp.
 *
 * Like the stock categories, the page is shown as soon as the focus is on its
 * tile (m.preview: no row highlighted, keys still go to the root column); OK
 * or Right moves the focus into it, Return back to the tile.
 *
 * Colour keys: they never reach apl_dispsrv natively (1.82, with Helper). While a
 * Helper page in OPTIONS has the focus, the overlay manager (overlay_mgr.c)
 * publishes PAGE in the key lease and apl_mgr's key filter sends RED/GREEN/YELLOW/
 * BLUE over keys.sock; the manager hands them to page_key(). Picker: RED subtitles on/off, GREEN brightness, YELLOW
 * view, BLUE folder order; the same in the overlay. Everything can also be
 * reached with the D-pad, OK and Return alone. */
#include <stddef.h>
#include <stdint.h>
#include "hosts/dispsrv/dispsrv_internal.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "platform/os/payload_time.h"
#include "generated/ui/tiles_png.h"

#define TILE_TRIES 3u   /* tile image writes per process before giving up */
/* Use a valid root-category identity for unhooked native keyguide tables.
 * Distinguish our rows by (id0,child0), owner and compacted index; the native
 * Operating Menu category is (id0,child1). Never leak a private numeric ID or
 * negative child into stock initializer/preview helpers. */
#define CUSTOM_ID 0u
#define ROOT_SLOTS 6u   /* smngbr_ibtn_01..06 */
/* Our root slots show our own tiles, the caption drawn in white and, for the
 * selected state, in the stock focus colour (tiles_png.h). CTK takes an image
 * path and adds _HD for the HD skin, so both names are written. */
#define TILE_DIR "/tmp/ub820_tile_"
/* Folder rows: a native text button style with its own background (stock
 * buttons draw a fixed light image): white on #707070. */
#ifndef FOLDER_ROW_STYLE
#define FOLDER_ROW_STYLE "Navi_BtnB_e_18"
#endif
#define TITLE_W 190
static int custom_descriptor(const struct descriptor *d){return d->id==CUSTOM_ID&&d->child==0;}
struct menu_state m;
static const char *const root_names[ROOT_SLOTS]={"smngbr_ibtn_01","smngbr_ibtn_02","smngbr_ibtn_03","smngbr_ibtn_04","smngbr_ibtn_05","smngbr_ibtn_06"};
/* The value list is made each time it opens and destroyed when it closes:
 * shown again after a hide, its rows lost their text on the player. */
void close_list(void){
 Widget w=m.list;m.list=m.list_fixed=0;memset(m.drop,0,sizeof m.drop);
 if(w){unregister_window(w);gtk_widget_destroy(w);}
}
static void drop_window(void){
 Widget w=m.window;
 m.window=0;m.active=0;m.log_view=0;m.drop_kind=DROP_NONE;m.hidden=0;
 if(w){unregister_window(w);gtk_widget_destroy(w);}
 m.fixed=m.title=m.info=m.footer=m.crumb=m.counter=m.scroll=m.check=m.check_label=0;m.check_png=0;m.header=0;memset(m.tabframe,0,sizeof m.tabframe);
 memset(m.rows,0,sizeof m.rows);memset(m.keypix,0,sizeof m.keypix);memset(m.keytext,0,sizeof m.keytext);
 memset(m.tab,0,sizeof m.tab);memset(m.vbox,0,sizeof m.vbox);memset(m.vlabel,0,sizeof m.vlabel);
 memset(m.dirrows,0,sizeof m.dirrows);m.uparrow=0;
}
/* The page's widgets go: the overlay's closed(), a build that failed, an OPTIONS page closing.
 * It never asks the slot anything. */
void drop_page_widgets(void){
 m.overlay=0;m.ov_gen=0;
 brightness_abort();   /* GREEN's edit, its window open or not: ended at the live-edit owner (it cancels it unless over) */
 close_list();
 m.preview=0;m.close_seq=0;drop_window();
}
/* A page inside stock OPTIONS closes (never the overlay: that one ends through the slot). */
void close_options_page(int restore){
 if(m.overlay)return;
 drop_page_widgets();
 if(restore&&ub_original_refresh&&m.ctx&&root_window(m.ctx)==m.owner)ub_original_refresh();
 ub_ov_refresh(&ovm);   /* the page focus may have gone (a no-op while the manager is busy) */
}
unsigned int total_rows(void){unsigned int ids[HELPER_ROWS];return m.kind==PAGE_HELPER?helper_rows(ids):sub_rows();}
void scroll_rows(unsigned int total){
 if(m.selected>=total)m.selected=total?total-1:0;
 if(m.selected<m.first)m.first=m.selected;
 if(m.selected>=m.first+VIEW_ROWS)m.first=m.selected-VIEW_ROWS+1;
 if(total<=VIEW_ROWS)m.first=0;
 else if(m.first>total-VIEW_ROWS)m.first=total-VIEW_ROWS;
}
void render(void){
 if(!m.active||!m.window)return;
 /* A backend loss/unknown result removes the choice that owns this popup.
  * Close it before rendering the newly compacted rows or their values. */
 if(m.drop_kind==DROP_POWER&&!(hl.model.have_sys&&(hl.model.sys.hdr.flags&UB_SYS_F_POWER_READY))){
  m.drop_kind=DROP_NONE;close_list();
 }
 if(m.drop_kind==DROP_CPU&&!(hl.model.have_sys&&(hl.model.sys.hdr.flags&UB_SYS_F_CPU_ENABLED))){
  m.drop_kind=DROP_NONE;close_list();
 }
 helper_drop_check();
 /* Tuning brightness: only the window at the top, the picture stays free. */
 if(m.drop_kind==DROP_BRIGHTNESS){
  if(!m.hidden){gtk_widget_hide(m.window);m.hidden=1;}
  if(!render_brightness())return;
  /* the window could not be built: the edit is cancelled, the page comes back */
 }
 if(m.hidden){m.hidden=0;gtk_widget_show(m.window);}
 if(m.log_view){render_log();return;}
 if(m.kind==PAGE_SUBS){close_list();render_subs();return;}
 render_helper();
}
int owner_alive(void){
 void *ctx=ub_get_ctx?ub_get_ctx(0x27):0;
 return ctx&&ctx==m.ctx&&m.owner&&root_window(ctx)==m.owner&&*field(ctx,PAGE_OFF)==0&&(*field(ctx,SHOWN_OFF)&1u)&&*field(ctx,0x33f8)==m.media_kind&&*field(ctx,0x33f4)==m.media_number&&*field(ctx,0x33e4)==m.deck_mode;
}
int options_shown(void){void *ctx=ub_get_ctx?ub_get_ctx(0x27):0;return ctx&&(*field(ctx,SHOWN_OFF)&1u);}
/* ---- Child window --------------------------------------------------------- */
/* GTK's "destroy" of the OPTIONS root. While the manager is busy only the root's records go
 * (the timer closes a page whose owner is gone); the overlay is the slot's, never touched here. */
static void owner_destroyed(Widget w,void *unused){
 (void)unused;
 if(w!=m.owner)return;
 if(!ub_ov_busy(&ovm)&&!m.overlay)close_options_page(0);
 m.owner=0;memset(m.tiled,0,sizeof m.tiled);m.count=0;
 if(!m.overlay)mb_detach();   /* only the departing OPTIONS page's request; an overlay's stays its own */
}
static Widget row_button(const char *name,int x,int y,int width){
 Widget w=CTK_stock_button_new(1,"");if(!w)return 0;
 gtk_widget_set_name(w,name);gtk_fixed_put(cast(m.fixed,gtk_fixed_get_type()),w,x,y);gtk_widget_set_uposition(w,x,y);gtk_widget_set_usize(w,width,ROW_H);CTK_button_set_shape(cast(w,CTK_button_get_type()),6);
 return w;
}
static int create_child(void){
 unsigned int i;char name[64];int y0=m.kind==PAGE_SUBS?SUBS_ROW_Y:HELPER_ROW_Y;
 m.window=CTK_window_new();if(!m.window)goto bad;   /* the first allocation too: nothing of the page stays */
 gtk_widget_set_name(m.window,"ub820_extsub_window_CmnE_18");gtk_widget_set_uposition(m.window,PAGE_X,PAGE_Y);
 CTK_window_set_layer(cast(m.window,CTK_window_get_type()),m.overlay?3:2);  /* the overlay over everything */
 m.fixed=CTK_fixed_new();if(!m.fixed)goto bad;
 gtk_widget_set_name(m.fixed,"ub820_extsub_fixed_CmnP_18");gtk_widget_set_usize(m.fixed,PAGE_W,PAGE_H);
 CTK_fixed_set_shape(cast(m.fixed,CTK_fixed_get_type()),0);CTK_fixed_set_alpha(cast(m.fixed,CTK_fixed_get_type()),255);
 gtk_container_add(cast(m.window,gtk_container_get_type()),m.fixed);gtk_widget_show(m.fixed);
 m.title=label(m.fixed,"ub820_extsub_title_SLBL_A_20",ROW_X,6,m.kind==PAGE_SUBS?TITLE_W:600,30);
 if(!m.title)goto bad;
 if((m.kind==PAGE_SUBS?create_subs_widgets(y0):create_helper_widgets(y0))!=0)goto bad;
 for(i=0;i<VIEW_ROWS;i++){
  snprintf(name,sizeof name,"ub820_extsub_row_%u_SBTN_A_18",i);
  if(!(m.rows[i]=row_button(name,ROW_X,y0+(int)i*ROW_STRIDE,ROW_W)))goto bad;
  gtk_widget_show(m.rows[i]);
 }
 if(m.kind==PAGE_SUBS)for(i=0;i<VIEW_ROWS;i++){
  /* folder rows: same place as the row, shown instead of it */
  int y=y0+(int)i*ROW_STRIDE;Widget w=CTK_text_button_new("");if(!w)goto bad;
  snprintf(name,sizeof name,"ub820_extsub_dir_%u_" FOLDER_ROW_STYLE,i);gtk_widget_set_name(w,name);
  gtk_fixed_put(cast(m.fixed,gtk_fixed_get_type()),w,ROW_X,y);gtk_widget_set_uposition(w,ROW_X,y);gtk_widget_set_usize(w,ROW_W,ROW_H);
  m.dirrows[i]=w;   /* default shape: shape 6 draws the stock light image over the style colours */
 }
 if(ub_register_window&&ub_register_window(m.window)!=0)goto bad;
 m.active=1;m.first=m.selected=0;m.drop_kind=DROP_NONE;m.moved=0;m.hidden=0;m.header=0;gtk_widget_show(m.window);
 if(m.kind==PAGE_SUBS&&m.epoch)place_focus();
 render();return 0;
bad:drop_page_widgets();return -1;   /* what was built goes; nothing is asked of the slot */
}
/* State a page needs before it is drawn (both entries: OPTIONS and overlay). */
static void page_load(unsigned int kind){
 m.kind=kind;m.notice[0]=0;mb_detach();
 m.extsub=hl.model.have_sys&&(hl.model.sys.hdr.flags&UB_SYS_F_EXTSUB);
 /* Only the Helper page shows (and may cancel) helper actions: previewing the
  * subtitle tile must not drop their waits or query the CPU module. */
 if(kind==PAGE_HELPER)helper_load();
 if(kind==PAGE_SUBS)picker_load();
 if(kind==PAGE_SUBS||m.extsub)read_status();
}
void open_child(unsigned int kind){
 if(m.active)return;
 page_load(kind);
 m.media_kind=*field(m.ctx,0x33f8);m.media_number=*field(m.ctx,0x33f4);m.deck_mode=*field(m.ctx,0x33e4);
 if(create_child()!=0)return;
 if(kind==PAGE_SUBS)list_open();
}
/* ---- OPTIONS root ----------------------------------------------------------- */
/* The tile images, written to /tmp once per process; a failed write is tried
 * again on later builds, TILE_TRIES times in all (the stock icon stays). */
static const struct { const char *name; const unsigned char *png; size_t size; } tile_files[4]={
 {"subs",ub_tile_subs_png,sizeof ub_tile_subs_png},{"subs_focus",ub_tile_subs_focus_png,sizeof ub_tile_subs_focus_png},
 {"helper",ub_tile_helper_png,sizeof ub_tile_helper_png},{"helper_focus",ub_tile_helper_focus_png,sizeof ub_tile_helper_focus_png}};
static unsigned int tile_tries; /* renewed when a new OPTIONS root is built */
static int tile_ready(void){
 static int ready;unsigned int i,hd;char path[64];unsigned int *tries=&tile_tries;
 if(ready||*tries>=TILE_TRIES)return ready;
 ++*tries;
 for(i=0;i<4;i++)for(hd=0;hd<2;hd++){
  int fd,ok;
  snprintf(path,sizeof path,"%s%s%s.png",TILE_DIR,tile_files[i].name,hd?"_HD":"");
  fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);if(fd<0)return 0;
  ok=write(fd,tile_files[i].png,tile_files[i].size)==(ssize_t)tile_files[i].size;
  if(close(fd)||!ok)return 0;
 }
 ready=1;return 1;
}
void present_root(void){
 unsigned int i;
 if(!m.ctx||!m.owner||!ub_lookup)return;
 for(i=0;i<m.count;i++){
  unsigned int idx=m.base+i;int on;Widget w;
  if(idx>=ROOT_SLOTS)break;
  w=ub_lookup(m.owner,root_names[idx]);if(!w)continue;
  on=*field(m.ctx,PAGE_OFF)==0&&*field(m.ctx,SELECT_OFF)==idx;
  /* The slot keeps the stock button (focus, input, geometry); only its
   * normal (0) and selected (2) images become ours, as the stock builder
   * sets N and F images (0x187d48). */
  if(!m.tiled[i]&&tile_ready()){
   char path[64];const char *kind=m.kinds[i]==PAGE_HELPER?"helper":"subs";Widget b=cast(w,CTK_imagebutton_get_type());
   snprintf(path,sizeof path,"%s%s.png",TILE_DIR,kind);CTK_imagebutton_set_bgpixmap(b,0,path);
   snprintf(path,sizeof path,"%s%s_focus.png",TILE_DIR,kind);CTK_imagebutton_set_bgpixmap(b,2,path);
   m.tiled[i]=1;
  }
  gtk_widget_show(w);gtk_widget_set_sensitive(w,1);gtk_widget_set_state(w,on?2:0);
 }
}
/* Our categories moved or changed: their slots get their tiles again, and
 * icons that are no longer ours are hidden (the stock builder shows its own). */
static void drop_tiles(unsigned int total){
 unsigned int i;
 for(i=0;i<m.count;i++){
  unsigned int idx=m.base+i;
  if(idx>=total&&idx<ROOT_SLOTS&&ub_lookup&&m.owner){Widget old=ub_lookup(m.owner,root_names[idx]);if(old)gtk_widget_hide(old);}
 }
 memset(m.tiled,0,sizeof m.tiled);
}
unsigned int ub_hook_root_builder(int update){
 unsigned int ret,n,k,i,want,was=MAX_CUSTOM;void *ctx;Widget owner;struct descriptor *rows;int subs;
 if(ub_get_ctx){
  ctx=ub_get_ctx(0x27);
  if(ctx&&ctx==m.ctx&&root_window(ctx)==m.owner&&m.count){
   unsigned int s=*field(ctx,SELECT_OFF);
   if(s>=m.base&&s<m.base+m.count&&custom_descriptor(&((struct descriptor *)((char *)ctx+ROW_OFF))[s]))was=s-m.base;
  }
 }
 ret=ub_original_root_builder?ub_original_root_builder(update):0;
 if(!ub_get_ctx||ub_ov_busy(&ovm))return ret;   /* while the manager is busy: stock's build only, no Helper window changes */
 ctx=ub_get_ctx(0x27);if(!ctx)return ret;owner=root_window(ctx);
 if(m.ctx!=ctx||m.owner!=owner){if(!m.overlay)close_options_page(0);memset(m.tiled,0,sizeof m.tiled);tile_tries=0;m.count=0;m.ctx=ctx;m.owner=owner;if(!m.overlay)mb_detach();if(owner)gtk_signal_connect(owner,"destroy",owner_destroyed,0);}
 n=*field(ctx,COUNT_OFF);rows=(struct descriptor *)((char *)ctx+ROW_OFF);
 /* already appended (a nested build) */
 for(k=0;k<n&&k<m.count&&custom_descriptor(&rows[n-1-k]);k++){}
 if(k&&k==m.count&&n<=ROOT_SLOTS){m.base=n-k;present_root();return n;}
 subs=hl.model.have_sys&&(hl.model.sys.hdr.flags&UB_SYS_F_EXTSUB);
 want=subs?2u:1u;
 if(n+want>ROOT_SLOTS)want=n<ROOT_SLOTS?ROOT_SLOTS-n:0;
 if(!want||!owner)return ret;
 if(m.base!=n||m.count!=want)drop_tiles(n+want);
 m.base=n;m.count=want;
 m.kinds[0]=subs?PAGE_SUBS:PAGE_HELPER;m.kinds[1]=PAGE_HELPER;
 for(i=0;i<want;i++){memset(&rows[n+i],0,sizeof rows[n+i]);rows[n+i].id=CUSTOM_ID;rows[n+i].state=3;rows[n+i].child=0;}
 *field(ctx,COUNT_OFF)=n+want;*field(ctx,ENABLED_OFF)+=want;
 /* The overlay is not an OPTIONS page: it never moves the stock focus. */
 if(m.active&&!m.overlay){for(i=0;i<want&&m.kinds[i]!=m.kind;i++){}if(i<want)was=i;}
 if(was<want)*field(ctx,SELECT_OFF)=n+was;
 else if(*field(ctx,SELECT_OFF)==0xff)*field(ctx,SELECT_OFF)=n;
 present_root();ensure_timer();return n+want;
}
/* The page of the focused root tile is shown without being entered, as the
 * stock categories show theirs; it goes when the focus leaves our tiles. */
void sync_preview(void){
 unsigned int s,kind;
 if(m.overlay||!m.ctx||!m.owner||!ub_get_ctx||ub_get_ctx(0x27)!=m.ctx||root_window(m.ctx)!=m.owner)return;
 if(m.active&&!m.preview)return;
 /* A hidden root (hidden, not destroyed) has no preview. */
 if(!(*field(m.ctx,SHOWN_OFF)&1u)){if(m.active)close_options_page(0);return;}
 s=*field(m.ctx,SELECT_OFF);
 if(*field(m.ctx,PAGE_OFF)!=0||!m.count||s<m.base||s>=m.base+m.count||!custom_descriptor(&((struct descriptor *)((char *)m.ctx+ROW_OFF))[s])){
  if(m.active)close_options_page(0);
  return;
 }
 kind=m.kinds[s-m.base];
 if(m.active&&m.kind==kind)return;
 if(m.active)close_options_page(0);
 m.preview=1;open_child(kind);
 if(!m.active)m.preview=0;
}
int page_key(unsigned int key){
 if(key==KEY_EXIT)return PK_EXIT;
 if(m.log_view&&key<0x90){
  if(key==KEY_UP&&m.log_first)m.log_first--;
  else if(key==KEY_DOWN&&m.log_first+VIEW_ROWS<m.log_count)m.log_first++;
  else if(key==KEY_OK||key==KEY_BACK||key==KEY_LEFT||key==KEY_RIGHT)m.log_view=0;
  render();return PK_DONE;
 }
 if(m.drop_kind==DROP_BRIGHTNESS){
  if(key<0x90||key==KEY_YELLOW){brightness_key(key);return PK_DONE;}
  if(key==KEY_RED||key==KEY_GREEN||key==KEY_BLUE)return PK_DONE;
  return PK_OTHER;
 }
 if(m.drop_kind!=DROP_NONE&&key<0x90){
  if(key==KEY_UP)m.drop_sel=m.drop_sel?m.drop_sel-1:m.drop_count-1;
  else if(key==KEY_DOWN){m.drop_sel++;if(m.drop_sel>=m.drop_count)m.drop_sel=0;}
  else if(key==KEY_OK||key==KEY_RIGHT){take_drop();return PK_DONE;}
  else if(key==KEY_BACK||key==KEY_LEFT)m.drop_kind=DROP_NONE;
  render();return PK_DONE;
 }
 if(m.kind==PAGE_SUBS)return subs_key(key);
 if(key>=KEY_BLUE&&key<=KEY_YELLOW)return PK_DONE;   /* no colour-key role on the Helper page */
 if(key==KEY_BACK||key==KEY_LEFT)return PK_CLOSE;
 if(key==KEY_UP){m.selected=m.selected?m.selected-1:total_rows()-1;render();return PK_DONE;}
 if(key==KEY_DOWN){m.selected++;if(m.selected>=total_rows())m.selected=0;render();return PK_DONE;}
 if(key==KEY_OK||key==KEY_RIGHT){if(helper_selected_id()==H_ROOM)return PK_ROOM;choose_helper();return PK_DONE;}
 return key>=0x90?PK_OTHER:PK_DONE;
}
/* The overlay: the Netflix key opens and closes the UB820 Helper page,
 * the INTERNET key the External Subtitles page, only while a subtitle engine
 * runs (either key switches between them); while it is open every press comes
 * here (keys.c lets playback keys pass to the film). It is not opened over the
 * Helper's own page inside OPTIONS, which takes only the colour keys this way
 * (PAGE in the key lease). Over native OPTIONS (a stock page such as Subtitle Settings) it
 * opens as over the film: stock's page stays underneath and gets no key until the
 * overlay closes; what the overlay changes (RED: External on/off) shows on that page
 * at once (subtitle_panel.h). */
/* The two page overlays as modals of the slot: opened builds the page over the picture,
 * key hands a press to the page (OK on Subtitle Configurator returns the room as the
 * successor), closed tears the page down. self is the page kind. */
/* atomic: a page that could not be built is gone again when it returns -1 (no closed()) */
static int ov_page_opened(void *self,uint32_t gen){
 unsigned int kind=(unsigned int)(uintptr_t)self;
 if(m.active&&!m.overlay)close_options_page(0);
 m.overlay=1;m.ov_gen=gen;m.preview=0;page_load(kind);
 if(create_child()!=0)return -1;   /* create_child dropped what it built */
 if(!m.active){drop_page_widgets();return -1;}
 if(kind==PAGE_SUBS)list_open();
 return 0;
}
static void ov_page_key(void *self,uint32_t gen,uint32_t key,struct ub_ov_action *act){
 (void)self;
 if(!m.active||!m.overlay||m.ov_gen!=gen)return;
 switch(page_key(key)){
 case PK_CLOSE:case PK_EXIT:act->kind=UB_OV_ACT_CLOSE;act->end=UB_OV_END_USER;return;
 case PK_ROOM:act->kind=UB_OV_ACT_REPLACE;act->next=room_modal_for(0);return;
 default:break;
 }
 ov_want_act(gen,act);   /* a close the page asked for while handling the press */
}
static void ov_page_closed(void *self,uint32_t gen,uint32_t end){
 (void)self;(void)end;
 if(!m.overlay||m.ov_gen!=gen)return;
 drop_page_widgets();
}
const struct ub_ov_modal ov_picker={UB_OV_KIND_PICKER,ov_page_opened,ov_page_key,ov_page_closed,(void *)(uintptr_t)PAGE_SUBS};
const struct ub_ov_modal ov_helper={UB_OV_KIND_HELPER,ov_page_opened,ov_page_key,ov_page_closed,(void *)(uintptr_t)PAGE_HELPER};
