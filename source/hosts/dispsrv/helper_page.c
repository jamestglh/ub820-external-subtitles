/* The UB820 Helper page (with Helper's modules): Subtitle Configurator (while External
 * Subtitles is enabled), Blu-ray and DVD region, PAL DVD (on NTSC-only units), Unlock disc controls, Netflix button, auto power-off, CPU
 * optimization, SSH and the helper log, in the Helper pages' window (options_page.c), inside
 * OPTIONS or as the overlay the Netflix key opens. A choice with several values (Blu-ray
 * region) opens a list in its own framed window beside its row, like the player's own OPTIONS
 * lists (0x1a1454): OK takes the highlighted value, Return keeps the old one. The rows show
 * engage's SYSTEM topic through the process's Helper model (platform/ui/helper_link.h,
 * helper_model.h); a choice is SYS_SET_OPTION, Start/Stop SSH and Save log are SYS_ACTION, and
 * the line under the rows says what became of the last one (applying, saved, applied for now,
 * not saved and why), in the model's words. */
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "hosts/dispsrv/dispsrv_internal.h"
#include "platform/ui/helper_choices.h"

/* Helper value rows: name button + native value box (stock panel: 291 + 229 of 535) */
#define HELPER_NAME_W 330
#define VALUE_X 352
#define VALUE_W 264
#define VALUE_H 26
#define LIST_PAD 10
#define LIST_ROW_W 250
#define LIST_W (LIST_ROW_W+2*LIST_PAD)
#define LOG_BYTES 12288u
static char log_text[LOG_BYTES+1];
static int create_list(void);
/* The Helper page's option lists, one registry: opening, the value list and OK (take_drop) all read
 * it, so a list kind is an option list only through its row here and can never be opened without being
 * sent. Kinds that are no option list (DROP_SUBS, DROP_BRIGHTNESS) have their own pages' paths. */
static const struct option_drop { unsigned char kind; uint16_t option; unsigned char list; const char *unavailable; } option_drops[]={
 {DROP_REGION,UB_SYS_O_BD_REGION,HM_LIST_REGION,"Blu-ray region needs the region module ([region] in modules.cfg)"},
 {DROP_NETFLIX,UB_SYS_O_NETFLIX_KEY,HM_LIST_NETFLIX,"Not available"},
 {DROP_DVD,UB_SYS_O_DVD_REGION,HM_LIST_DVD,"Not available"},
 {DROP_PAL,UB_SYS_O_DVD_PAL,HM_LIST_ONOFF,"Not available"},
 {DROP_POWER,UB_SYS_O_AUTO_OFF,HM_LIST_ONOFF,"Power control is not ready"},
 {DROP_CPU,UB_SYS_O_CPU_OPTIMIZE,HM_LIST_ONOFF,"CPU optimization unavailable"},
 {DROP_UOP,UB_SYS_O_UOP,HM_LIST_ONOFF,"Not available"},
};
static const struct option_drop *option_drop(unsigned int kind){
 for(unsigned i=0;i<sizeof option_drops/sizeof *option_drops;i++)if(option_drops[i].kind==kind)return &option_drops[i];
 return 0;
}
/* The value list of the open drop (helper_choices.h). */
static unsigned drop_list(unsigned int kind){const struct option_drop *d=option_drop(kind);return d?d->list:HM_LIST_REGION;}
/* The row the line under the rows talks about: the option or action changed last on this page. */
static uint16_t said_option,said_action;
static int row(uint16_t option,struct hm_row *r){return hm_row_known(&hl.model,option,r);}
static int offered(uint16_t option){struct hm_row r;return row(option,&r)&&r.avail;}
static uint32_t sys_flags(void){return hl.model.have_sys?hl.model.sys.hdr.flags:0u;}
/* The Helper rows as the page opens: the CPU row asks for a fresh state (CPU_REFRESH). */
void helper_load(void){
 said_option=said_action=0;
 if((sys_flags()&UB_SYS_F_CPU_ENABLED)&&offered(UB_SYS_O_CPU_OPTIMIZE))(void)helper_link_action(&hl,UB_SYS_A_CPU_REFRESH);
}
/* ---- Rows of the Helper page ------------------------------------------------ */
/* Native two-column rows (stock OPTIONS panel, captured on the player): the
 * row's name in the button, its value in a value box (*_SWIN_A_18 holding a
 * *_SLBL_B_16 label) on the right; actions are full-width buttons. */
unsigned int helper_rows(unsigned int *ids){
 unsigned int n=0;uint32_t f=sys_flags();uint8_t log=hl.model.have_sys?hl.model.sys.hdr.log_mode:UB_SYS_LOG_OFF;
 if(m.extsub)ids[n++]=H_ROOM;
 ids[n++]=H_REGION;
 if(offered(UB_SYS_O_DVD_REGION))ids[n++]=H_DVD;
 if(offered(UB_SYS_O_DVD_PAL))ids[n++]=H_PAL;   /* offered on NTSC-only units only: elsewhere no row at all */
 if(offered(UB_SYS_O_UOP))ids[n++]=H_UOP;   /* the disc-controls row: only while its patch units can reach a player */
 if(f&UB_SYS_F_REMOTE_KEYS)ids[n++]=H_NETFLIX;
 if(f&UB_SYS_F_POWER_READY)ids[n++]=H_POWER;
 if(f&UB_SYS_F_CPU_ENABLED)ids[n++]=H_CPU;
 if(f&UB_SYS_F_SSH_ENABLED)ids[n++]=H_SSH;
 ids[n++]=H_LOG;
 if(log!=UB_SYS_LOG_OFF)ids[n++]=H_SAVE;
 return n;
}
static const char *helper_text(unsigned int id){
 switch(id){
 case H_ROOM:return "Subtitle Configurator";
 case H_REGION:return "Blu-ray region";
 case H_DVD:return "DVD region";
 case H_PAL:return "PAL DVD";
 case H_UOP:return "Unlock disc controls";
 case H_NETFLIX:return "Netflix button";
 case H_SSH:return hl.model.sys.facts.ssh_running?"Stop SSH":"Start SSH";
 case H_POWER:return "Auto power-off";
 case H_CPU:return "CPU optimization";
 case H_LOG:return "Helper log";
 default:return hl.model.sys.hdr.log_mode==UB_SYS_LOG_ALWAYS?"Log is saved to USB automatically":"Save log to USB";
 }
}
/* The value box's text, or 0 for an action row. */
static const char *helper_value(unsigned int id,char *buf,size_t cap){
 switch(id){
 case H_ROOM:return room_summary();
 case H_REGION:return hm_region_value(&hl.model,buf,cap);
 case H_DVD:return hm_list_value(&hl.model,UB_SYS_O_DVD_REGION,HM_LIST_DVD);
 case H_PAL:return hm_onoff_value(&hl.model,UB_SYS_O_DVD_PAL,"Off","Off");
 case H_UOP:return hm_onoff_value(&hl.model,UB_SYS_O_UOP,"Off","Off");
 case H_NETFLIX:return hm_list_value(&hl.model,UB_SYS_O_NETFLIX_KEY,HM_LIST_NETFLIX);
 case H_POWER:return hm_onoff_value(&hl.model,UB_SYS_O_AUTO_OFF,"not available","not confirmed");
 case H_CPU:return hm_onoff_value(&hl.model,UB_SYS_O_CPU_OPTIMIZE,"unavailable","unknown");
 default:return 0;
 }
}
unsigned int helper_selected_id(void){unsigned int ids[HELPER_ROWS],c=helper_rows(ids);return m.selected<c?ids[m.selected]:H_LOG;}
/* Reads the last LOG_BYTES of the log into lines, newest at the bottom. */
static void load_log(void){
 int fd=open(LOG_FILE,O_RDONLY);off_t size,from;ssize_t n=0,got;char *p,*end;
 m.log_count=0;log_text[0]=0;
 if(fd>=0){
  size=lseek(fd,0,SEEK_END);from=size>(off_t)LOG_BYTES?size-(off_t)LOG_BYTES:0;
  if(size>=0&&lseek(fd,from,SEEK_SET)==from)while((size_t)n<LOG_BYTES&&(got=read(fd,log_text+n,LOG_BYTES-(size_t)n))>0)n+=got;
  close(fd);
  log_text[n]=0;p=log_text;end=log_text+n;
  if(from>0)while(p<end&&*p!='\n')p++; /* drop the cut first line */
  while(p<end){
   char *line;
   if(*p=='\n'){p++;continue;}
   line=p;while(p<end&&*p!='\n'){if((unsigned char)*p<32||*p==127)*p=' ';p++;}
   if(p<end)*p++=0;
   if(m.log_count==LOG_LINES){memmove(m.log_lines,m.log_lines+1,sizeof m.log_lines-sizeof *m.log_lines);m.log_count--;}
   m.log_lines[m.log_count++]=line;
  }
 }
 m.log_first=m.log_count>VIEW_ROWS?m.log_count-VIEW_ROWS:0;
}
void render_log(void){
 unsigned int i;char text[160],line[200];
 gtk_label_set_text(cast(m.title,gtk_label_get_type()),"Helper log");
 if(m.log_count)snprintf(text,sizeof text,LOG_FILE "   Lines %u-%u of %u",m.log_first+1,m.log_first+VIEW_ROWS<m.log_count?m.log_first+VIEW_ROWS:m.log_count,m.log_count);
 else ui_copy(text,"The log is empty or cannot be read",sizeof text);
 gtk_label_set_text(cast(m.info,gtk_label_get_type()),text);
 for(i=0;i<VIEW_ROWS;i++){
  unsigned int n=m.log_first+i;
  if(n<m.log_count){CTK_button_set_text(cast(m.rows[i],CTK_button_get_type()),ui_display(line,sizeof line,m.log_lines[n],UI_TEXT_CHARS));gtk_widget_show(m.rows[i]);gtk_widget_set_sensitive(m.rows[i],1);gtk_widget_set_state(m.rows[i],0);}
  else gtk_widget_hide(m.rows[i]);
 }
 close_list();
 gtk_label_set_text(cast(m.footer,gtk_label_get_type()),"Up/Down: scroll   OK/Return: back   OPTION: close");
}
/* The open list beside the selected row. */
static const char *drop_text(unsigned int k){
 unsigned int n;const struct hm_choice *c;
 if(m.drop_kind==DROP_SUBS)return k?"Off":"On";
 c=hm_choices(drop_list(m.drop_kind),&n);
 return k<n?c[k].label:"";
}
/* The list window: right-aligned to the page, its first value level with the
 * row, moved up when it would run past the page. */
static void render_drop(void){
 unsigned int i,top=m.selected>=m.first?m.selected-m.first:0;int x,y,h;
 if(m.drop_kind==DROP_NONE){close_list();return;}
 if(m.drop_kind==DROP_BRIGHTNESS){render_brightness();return;}
 if(!m.list&&create_list()!=0){close_list();m.drop_kind=DROP_NONE;return;}
 h=LIST_PAD+(int)m.drop_count*35+LIST_PAD-4;
 x=PAGE_X+PAGE_W-LIST_W;y=PAGE_Y+HELPER_ROW_Y+(int)top*ROW_STRIDE-LIST_PAD;
 if(y+h>PAGE_Y+PAGE_H)y=PAGE_Y+PAGE_H-h;
 gtk_widget_set_uposition(m.list,x,y);gtk_widget_set_usize(m.list,LIST_W,h);gtk_widget_set_usize(m.list_fixed,LIST_W,h);
 for(i=0;i<DROP_ROWS;i++){
  if(i<m.drop_count){
   CTK_button_set_text(cast(m.drop[i],CTK_button_get_type()),drop_text(i));
   gtk_widget_set_state(m.drop[i],i==m.drop_sel?2:0);gtk_widget_show(m.drop[i]);
  }else gtk_widget_hide(m.drop[i]);
 }
 gtk_widget_show(m.list);
}
void render_helper(void){
 unsigned int i,total=total_rows(),ids[HELPER_ROWS];char text[512],value[96],said[256];const char *note,*v;
 scroll_rows(total);
 set_label(m.title,"UB820 Helper");
 {unsigned b=helper_model_banner(&hl.model);
  set_label(m.info,!hl.model.link_up?hm_text(HM_T_NOT_RESPONDING):b?hm_text(b):"Choices are kept on the USB stick");}
 helper_rows(ids);
 for(i=0;i<VIEW_ROWS;i++){
  unsigned int n=m.first+i;
  if(n<total){
   v=helper_value(ids[n],value,sizeof value);
   CTK_button_set_text(cast(m.rows[i],CTK_button_get_type()),helper_text(ids[n]));
   gtk_widget_set_usize(m.rows[i],v?HELPER_NAME_W:ROW_W,ROW_H);
   gtk_widget_show(m.rows[i]);gtk_widget_set_sensitive(m.rows[i],1);gtk_widget_set_state(m.rows[i],n==m.selected&&!m.preview?2:0);
   if(v&&m.vlabel[i])set_label(m.vlabel[i],v);
   show_if(m.vbox[i],v!=0);
  }else{gtk_widget_hide(m.rows[i]);show_if(m.vbox[i],0);}
 }
 render_drop();
 /* brightness notices (m.notice: a save finishing after GREEN's window) show here too */
 hm_said(&hl.model,said_option,said_action,said,sizeof said);
 note=m.notice[0]?m.notice:said;
 if(m.drop_kind!=DROP_NONE)ui_copy(text,"Up/Down: choose   OK: take   Return: keep as it was",sizeof text);
 else if(m.preview)snprintf(text,sizeof text,"%s\nOK: open   OPTION: close",note);
 else snprintf(text,sizeof text,"%s\nUp/Down: choose   OK: select   %s",note,m.overlay?"Return: close":"Return: back   OPTION: close");
 set_label(m.footer,text);
}
/* The value list, built like the stock one (0x1a1454): a framed window
 * over the page (made after it, so it is drawn on top). Its rows keep the
 * default (centred) text: with a text draw attribute (left-aligned, as the
 * stock lists) CTK_button_set_text text showed only on the first opening,
 * and the highlighted row's text moved. */
static int create_list(void){
 unsigned int i;char name[64];
 m.list=CTK_window_new();if(!m.list)return -1;
 gtk_widget_set_name(m.list,"ub820_list_window_CmnE_18");
 CTK_window_set_layer(cast(m.list,CTK_window_get_type()),m.overlay?3:2);
 m.list_fixed=CTK_fixed_new();if(!m.list_fixed)return -1;
 gtk_widget_set_name(m.list_fixed,"ub820_list_fixed_SWIN_C_18");
 CTK_fixed_set_shape(cast(m.list_fixed,CTK_fixed_get_type()),3);CTK_fixed_set_alpha(cast(m.list_fixed,CTK_fixed_get_type()),255);
 gtk_container_add(cast(m.list,gtk_container_get_type()),m.list_fixed);gtk_widget_show(m.list_fixed);
 for(i=0;i<DROP_ROWS;i++){
  Widget w=CTK_stock_button_new(1,"");if(!w)return -1;
  snprintf(name,sizeof name,"ub820_list_%u_SBTN_A_18",i);gtk_widget_set_name(w,name);
  gtk_fixed_put(cast(m.list_fixed,gtk_fixed_get_type()),w,LIST_PAD,LIST_PAD+(int)i*35);gtk_widget_set_uposition(w,LIST_PAD,LIST_PAD+(int)i*35);gtk_widget_set_usize(w,LIST_ROW_W,31);
  CTK_button_set_shape(cast(w,CTK_button_get_type()),6);
  m.drop[i]=w;
 }
 if(ub_register_window&&ub_register_window(m.list)!=0)return -1;
 return 0;
}
int create_helper_widgets(int y0){
 unsigned int i;char name[64];
 m.info=label(m.fixed,"ub820_extsub_info_SLBL_A_16",ROW_X,38,618,22);
 m.footer=label(m.fixed,"ub820_extsub_help_SLBL_A_16",ROW_X,410,618,64);
 if(!m.info||!m.footer)return -1;
 for(i=0;i<VIEW_ROWS;i++){
  int y=y0+(int)i*ROW_STRIDE+(ROW_H-VALUE_H)/2;
  Widget box=CTK_fixed_new();if(!box)return -1;
  snprintf(name,sizeof name,"ub820_helper_value_%u_SWIN_A_18",i);gtk_widget_set_name(box,name);
  gtk_fixed_put(cast(m.fixed,gtk_fixed_get_type()),box,VALUE_X,y);gtk_widget_set_uposition(box,VALUE_X,y);gtk_widget_set_usize(box,VALUE_W,VALUE_H);
  snprintf(name,sizeof name,"ub820_helper_value_lbl_%u_SLBL_B_16",i);
  m.vlabel[i]=label(box,name,0,0,VALUE_W,VALUE_H);if(!m.vlabel[i])return -1;
  gtk_misc_set_alignment(cast(m.vlabel[i],gtk_misc_get_type()),0.5f,0.5f);
  m.vbox[i]=box;
 }
 return 0;
}
/* The list for a choice row, its current value highlighted; a row not offered says why. */
static void open_drop(unsigned int kind){
 const struct option_drop *d=option_drop(kind);
 struct hm_row r;unsigned int n;const struct hm_choice *c;
 if(!d)return;   /* not an option list */
 m.drop_kind=kind;
 memset(&r,0,sizeof r);
 if(!row(d->option,&r)||!r.avail||r.stale){
  ui_copy(m.notice,r.stale?hm_text(HM_T_NOT_RESPONDING):d->unavailable,sizeof m.notice);
  m.drop_kind=DROP_NONE;render();return;
 }
 m.notice[0]=0;
 c=hm_choices(drop_list(kind),&n);
 m.drop_count=n;   /* Blu-ray Auto is listed; without [region] bd_auto=1 engage refuses it ("Not available") */
 m.drop_sel=0;
 for(unsigned int i=0;i<n;i++)if(c[i].value==(r.value<0?(kind==DROP_CPU||kind==DROP_PAL||kind==DROP_UOP?UB_SYS_OFF:c[0].value):r.value))m.drop_sel=i;
 render();
}
/* OK in the list: only a different value is sent (and saved). */
void take_drop(void){
 unsigned int kind=m.drop_kind,k=m.drop_sel,n;const struct hm_choice *c=hm_choices(drop_list(kind),&n);struct hm_row r;
 const struct option_drop *d=option_drop(kind);
 m.drop_kind=DROP_NONE;
 if(d&&k<n&&row(d->option,&r)&&r.avail&&!r.stale&&(r.value!=c[k].value||r.status==HM_T_NOT_SAVED||r.status==HM_T_APPLIED_ONLY)){
  said_option=d->option;said_action=0;m.notice[0]=0;
  if(helper_link_set(&hl,said_option,c[k].value))ui_copy(m.notice,"Cannot contact the helper",sizeof m.notice);
 }
 render();
}
/* An option's list stays open only while its option is offered: a row that left the page (PAL DVD when
 * the gate is gone) takes its list with it before the compacted rows are drawn. */
void helper_drop_check(void){
 const struct option_drop *d=option_drop(m.drop_kind);
 if(d&&!offered(d->option)){m.drop_kind=DROP_NONE;close_list();}
}
static void helper_act(uint16_t action){
 said_action=action;said_option=0;m.notice[0]=0;
 if(helper_link_action(&hl,action))ui_copy(m.notice,"Cannot contact the helper",sizeof m.notice);
 render();
}
void choose_helper(void){
 unsigned int ids[HELPER_ROWS],c=helper_rows(ids);
 if(m.selected>=c)return;
 switch(ids[m.selected]){
 case H_REGION:open_drop(DROP_REGION);break;
 case H_DVD:open_drop(DROP_DVD);break;
 case H_PAL:open_drop(DROP_PAL);break;
 case H_UOP:open_drop(DROP_UOP);break;
 case H_NETFLIX:open_drop(DROP_NETFLIX);break;
 case H_POWER:open_drop(DROP_POWER);break;
 case H_CPU:open_drop(DROP_CPU);break;
 case H_SSH:helper_act(hl.model.sys.facts.ssh_running?UB_SYS_A_SSH_STOP:UB_SYS_A_SSH_START);break;
 case H_LOG:load_log();m.log_view=1;render();break;
 default:if(hl.model.sys.hdr.log_mode==UB_SYS_LOG_MENU)helper_act(UB_SYS_A_LOG_SAVE);break;
 }
}
