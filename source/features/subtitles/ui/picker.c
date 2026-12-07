/* External Subtitles (with Helper's modules): the .srt picker in the Helper pages' window
 * (platform/ui/page.h), inside OPTIONS or as the overlay the INTERNET key opens while a subtitle
 * engine runs. It is a picker on the native black panel (the style of the
 * stock Operation Menu, *_CmnP_18). Its header holds the title, two tabs that
 * choose the view, and a "Subtitles" checkbox (on/off) with the counter; the
 * list holds only folders and the subtitle files bdplay lists (.srt, .sup, a
 * recognised .txt), the active file marked and focused.
 *  - "Folders": one folder of the stick (UB_SUB_Q_LIST); OK or Right enters a
 *    folder, Left goes up and focuses the folder that was left; ".." is never
 *    shown. BLUE puts the folders above or below the files.
 *  - "All subtitles": the stick's subtitle files (UB_SUB_Q_LIST_FLAT, folders up
 *    to UB_FLAT_DEPTH deep); when one list cannot hold them the engine answers
 *    with one folder and its reason, and the page changes to Folders.
 * The view and the order are the external_subtitles module's choices
 * (picker_view, picker_folders; UB_PICKER_STATUS): read when the page opens,
 * changed here at once and sent to be saved on the stick with the other menu
 * choices (UB_PICKER_REQUEST). Defaults: Folders, folders first. Up from the
 * first row moves into the header (Left/Right between tabs and checkbox, OK
 * takes it, Down back to the list).
 * The list is read on every opening and again once after an engine change;
 * "Rescan USB" appears only when nothing could be listed.
 * Text brightness is not a row here: GREEN opens a slim brightness window at the
 * top of the screen and hides the page, so the subtitles stay visible while
 * tuning; the Subtitle Configurator has it too (Adjust > Brightness, its GREEN).
 * It is no longer a row of the UB820 Helper page.
 *
 * Its requests go to the subtitle engine (bdplay's controller) over the process's one bdplay.sock link
 * (features/subtitles/ui/sub_link.c): listings, SELECT, ON / OFF and GREEN's live edit, each a ticket of
 * its own; what it shows is the engine's STATUS and catalogue as the link last took them. */
#include <stddef.h>
#include <stdint.h>
#include <signal.h>
#include "platform/ui/page.h"
#include "platform/ui/slot.h"
#include "features/subtitles/ui/views.h"
#include "features/subtitles/ui/live_edit.h"
#include "features/subtitles/model/subtitle_ops.h"   /* enum ub_content: an APPLIED/EMPTY receipt's value */
#include "features/subtitles/model/subtitle_why.h"   /* a REFUSED receipt's words, the controller's too */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "platform/os/payload_time.h"
#include "features/subtitles/model/brightness_scale.h"   /* ub_brightness_level (the percent scale) */

#define SUB_ROWS (UB_MAX_ITEMS+2u)   /* Off, the listed entries, Rescan */
/* Bottom strip under the 10 rows (y 384..444): a folder line, with the native
 * left arrow (icon_chap_left_f) inside a subfolder of the Folders view: Left
 * goes there; then a notice and, only when the focused row is cut, its full
 * name. */
#define STRIP_Y 384
#define STRIP_H 60
#define STRIP_LINE 20
#define UPARROW_W 8
/* Header of the picker (y 6..36): title, tabs, checkbox + "Subtitles", counter;
 * the white native tab line (*_CmnF_18) under the shown view's tab. */
#define TAB_Y 6
/* Header widths keep about 20% spare over the text measured with the firmware
 * Iwata face: on the TV the overlay title was clipped by about one character
 * (measured on the player), which neither apl_ds_style.rc nor apl_ds_style_qhdbold.rc (bold)
 * accounts for: the player draws these labels wider than the style files suggest. */
#define USB_ICON_X 544
#define COUNTER_X 566
#define COUNTER_W 68
#define TAB_H 30
#define TAB_ALL_X 210
#define TAB_ALL_W 124
#define TAB_DIR_X 338
#define TAB_DIR_W 84
#define CHK_X 432
#define CHK_Y 9
#define CHK_LABEL_X 460
#define KEYBAR_RETURN_X 530   /* overlay: "RETURN: Close" after the four badges */
#define PNG_DIR "/usr/dtvrec/pixmaps/apl_dispsrv/png/"   /* CTK adds _HD for the HD skin */
enum { VIEW_FOLDERS, VIEW_ALL };   /* 0: m starts with the Folders view */
enum { HDR_TAB_ALL, HDR_TAB_FOLDERS, HDR_CHECK };
#define SCROLL_X 624
#define SCROLL_W 12
/* Text widths in units: an ASCII character of the Iwata face is one unit
 * (7.5 px at size 18, 7 px at 16), other characters (Polish letters, marks)
 * about two. Rows hold 76 units, the info strip 84 per line; a cut row keeps
 * its last 24 units (language tag and extension). */
#define ROW_UNITS 76u
#define TAIL_UNITS 24u
#define STRIP_UNITS 84u
#define MARK_ON "\xe2\x97\x8f "     /* black circle: the active file */
#define MARK_LAST "\xe2\x96\xb6 "   /* black right-pointing triangle: remembered while subtitles are off */
#define ELLIPSIS "\xe2\x80\xa6"     /* horizontal ellipsis */
#define USB_ROOT "/mnt/usb"
enum { R_ITEM, R_RESCAN };
/* What the page shows of the subtitle engine: its STATUS and catalogue as the link last took them (read_status) */
static struct sub_view subs_view;
/* the file the picker's SELECT / RELOAD named: its receipt's notice says this one (a receipt is sent before the
 * STATUS that shows the file) */
static char sel_path[UB_PATH_BYTES];
/* the strip's second line, what of the loaded file will not show (its own line: the first is the notice, cut to
 * one line); shown only while the notice is still the one it was written with (of), so any other notice ends it */
static struct { char line[sizeof m.notice],of[sizeof m.notice]; } notice2;
/* GREEN's live edit, held by the process's one live-edit owner (live_edit.h): the id it gave (kept until it says the
 * edit is over, then said in the notice), the percent the window shows, whether the viewer moved it, whether this
 * opening saves Original at once (reset), the admitted value taken, the last refused OK said */
static struct {
 uint32_t id;
 unsigned percent;
 int edited,reset,admitted,refused_said;
} brightness;
static unsigned char row_type[SUB_ROWS],row_item[SUB_ROWS];
static int bounded_path(const char *p){return p&&p[0]=='/'&&strnlen(p,UB_PATH_BYTES)<=UB_PATH_LIMIT;}
static void brightness_forget(void);
/* ---- Text: UTF-8 widths, middle cut, wrap, folder names ------------------- */
static unsigned int u8_len(char c){unsigned char b=(unsigned char)c;return b<0x80?1u:b>=0xf0?4u:b>=0xe0?3u:b>=0xc0?2u:1u;}
static unsigned int u8_units(char c){return (unsigned char)c<0x80?1u:2u;}
static unsigned int text_units(const char *s){unsigned int u=0;while(*s){u+=u8_units(*s);s+=u8_len(*s);}return u;}
/* text is valid UTF-8 (ui_display). Fits it in units: a cut keeps the start and
 * the last tail units, joined by an ellipsis (two units). */
static const char *fit_middle(char *out,size_t cap,const char *text,unsigned int units,unsigned int tail){
 size_t len=strlen(text),i=0,head_end,tail_start;unsigned int h=0,t=0,head;
 if(text_units(text)<=units){ui_copy(out,text,cap);return out;}
 if(tail+8>units)tail=units/3u;
 head=units-tail-2u;
 while(i<len){unsigned int u=u8_units(text[i]);if(h+u>head)break;h+=u;i+=u8_len(text[i]);}
 head_end=i;i=len;
 while(i>head_end){size_t j=i-1;while(j>head_end&&((unsigned char)text[j]&0xc0)==0x80)j--;if(t+u8_units(text[j])>tail)break;t+=u8_units(text[j]);i=j;}
 tail_start=i;
 snprintf(out,cap,"%.*s" ELLIPSIS "%s",(int)head_end,text,text+tail_start);
 return out;
}
/* At most `lines` lines of units each, broken after '.', ' ', '_' or '-' near
 * the end of a line; what does not fit ends with "...". */
static void wrap_text(char *out,size_t cap,const char *text,unsigned int units,unsigned int lines){
 size_t o=0;unsigned int line;
 out[0]=0;
 for(line=0;line<lines&&*text;line++){
  size_t i=0,brk=0;unsigned int u=0,at_brk=0;
  if(text_units(text)<=units){snprintf(out+o,cap-o,"%s%s",line?"\n":"",text);return;}
  if(line+1==lines){char cut[UB_PATH_BYTES*2];ui_copy(cut,text,sizeof cut);
   while(i<strlen(cut)){unsigned int w=u8_units(cut[i]);if(u+w>units-3u)break;u+=w;i+=u8_len(cut[i]);}
   snprintf(out+o,cap-o,"%s%.*s...",line?"\n":"",(int)i,cut);return;}
  while(text[i]){unsigned int w=u8_units(text[i]);if(u+w>units)break;u+=w;
   if(text[i]=='.'||text[i]==' '||text[i]=='_'||text[i]=='-'){brk=i+1;at_brk=u;}
   i+=u8_len(text[i]);}
  if(brk&&at_brk+16u>=u)i=brk;
  o+=(size_t)snprintf(out+o,cap-o,"%s%.*s",line?"\n":"",(int)i,text);
  if(o>=cap)return;
  text+=i;
 }
}
static void dir_of(const char *path,char *out,size_t cap){
 size_t k;ui_copy(out,path,cap);k=strlen(out);
 while(k>8&&out[k-1]!='/')k--;
 if(k>8)out[k-1]=0;else ui_copy(out,USB_ROOT,cap);
}
/* "/mnt/usb/A/B" -> "USB > A > B" */
static const char *crumb_of(char *out,size_t cap,const char *dir){
 const char *p=dir+8;size_t o;
 ui_copy(out,"USB",cap);
 if(strncmp(dir,USB_ROOT,8))return out;
 while(*p=='/'){
  const char *e;p++;e=strchr(p,'/');if(!e)e=p+strlen(p);
  if(e>p){o=strlen(out);snprintf(out+o,cap-o," > %.*s",(int)(e-p),p);}
  p=e;
 }
 return out;
}

/* ---- Rows of the picker ------------------------------------------------------ */
static int at_root(void){return !subs_view.dir[0]||!strcmp(subs_view.dir,USB_ROOT);}
static int is_up(const struct ub_item *it){return it->kind==UB_KIND_DIR&&!strcmp(it->name,"..");}
/* The name shown: the last part of the path. The engine cuts item names at
 * UB_NAME_BYTES, which can remove exactly what tells files apart (".PL.srt"). */
static const char *leaf_of(const char *path){const char *s=strrchr(path,'/');return s?s+1:path;}
/* Rows: the listed entries without "..", folders above the files (the
 * engine's order) or below them (Helper choice), then Rescan when empty. */
unsigned int sub_rows(void){
 unsigned int n=0,i,pass,shown=0;
 for(pass=0;pass<2;pass++)for(i=0;i<subs_view.count&&i<UB_MAX_ITEMS;i++){
  int dir=subs_view.items[i].kind==UB_KIND_DIR;
  if(is_up(&subs_view.items[i])||dir!=((pass==0)!=(m.files_first!=0)))continue;
  row_type[n]=R_ITEM;row_item[n++]=(unsigned char)i;shown++;
 }
 if(!m.pending&&(!shown||m.needs_list||!m.epoch)){row_type[n]=R_RESCAN;row_item[n++]=0;}
 return n;
}
/* the list is a folder's (bdplay's kind of it; never read from its rows) */
static int folder_mode(void){return subs_view.list_kind!=UB_LIST_FLAT;}
/* Another listed file with the same name: the row says which folder. */
static int name_collides(unsigned int k){
 unsigned int i;
 for(i=0;i<subs_view.count&&i<UB_MAX_ITEMS;i++)if(i!=k&&subs_view.items[i].kind==UB_KIND_FILE&&!strcmp(leaf_of(subs_view.items[i].path),leaf_of(subs_view.items[k].path)))return 1;
 return 0;
}
static const char *sub_row_text(unsigned int n,char *buf,size_t cap,int *cut){
 char text[2*UB_PATH_BYTES+16],clean[4*UB_PATH_BYTES+40],dir[UB_PATH_BYTES];
 const struct ub_item *it;const char *mark="";
 *cut=0;
 if(row_type[n]==R_RESCAN)return "Rescan USB";
 it=&subs_view.items[row_item[n]];
 if(it->kind==UB_KIND_DIR)snprintf(text,sizeof text,"%s /",leaf_of(it->path));
 else{
  if(subs_view.current[0]&&!strcmp(it->path,subs_view.current))mark=subs_view.enabled?MARK_ON:MARK_LAST;
  if(name_collides(row_item[n])){
   const char *leaf;dir_of(it->path,dir,sizeof dir);leaf=strrchr(dir,'/');
   snprintf(text,sizeof text,"%s%s / %s",mark,!strcmp(dir,USB_ROOT)?"USB":leaf?leaf+1:dir,leaf_of(it->path));
  }else snprintf(text,sizeof text,"%s%s",mark,leaf_of(it->path));
 }
 ui_display(clean,sizeof clean,text,UB_PATH_BYTES);
 *cut=text_units(clean)>ROW_UNITS;
 return fit_middle(buf,cap,clean,ROW_UNITS,TAIL_UNITS);
}

/* The colour keys reach the page in the overlay, and in OPTIONS while
 * the remote payload runs in apl_mgr (the SYSTEM topic's REMOTE_KEYS; the overlay manager then
 * publishes PAGE for a focused page). */
static int colour_keys(void){
 if(m.overlay)return 1;
 return hl.model.have_sys&&(hl.model.sys.hdr.flags&UB_SYS_F_REMOTE_KEYS);
}
/* Key bar: the native colour-key badges (colkey_A..D = red, green, yellow,
 * blue) with one word each, the same in OPTIONS and in the overlay. OK,
 * RETURN and OPTION have no glyph image in the firmware: OPTIONS leaves them
 * to the native key guide of the OPTIONS column, the overlay (no column) adds
 * "RETURN: Close". BLUE (folder order) shows only in the Folders view, and its
 * word is the current order. Without colour keys (no remote payload) the bar
 * is text, as in 0.3. */
static void footer_at(int x,int w){
 if(!m.footer)return;
 gtk_widget_set_usize(m.footer,w,24);gtk_fixed_move(cast(m.fixed,gtk_fixed_get_type()),m.footer,x,448);gtk_widget_set_uposition(m.footer,x,448);
}
static void render_keys(const char *text){
 unsigned int i;
 for(i=0;i<4;i++){show_if(m.keypix[i],0);show_if(m.keytext[i],0);}
 footer_at(ROW_X,618);set_label(m.footer,text);
}
static void render_colour_keys(void){
 char bright[48];unsigned int i,blue=m.view==VIEW_FOLDERS;
 if(!m.keypix[0]||!m.keypix[1]||!m.keypix[2]||!m.keypix[3]){
  render_keys(m.overlay?"RETURN: Close":"OK: Load   RETURN: Back   OPTION: Close");return;
 }
 if(!subs_view.brightness_available||!subs_view.brightness_known)ui_copy(bright,"Brightness",sizeof bright);
 else if(subs_view.brightness_percent==100)ui_copy(bright,"Brightness 100%",sizeof bright);
 else snprintf(bright,sizeof bright,"Brightness %u%%",subs_view.brightness_percent);
 set_label(m.keytext[0],"Subtitles");set_label(m.keytext[1],bright);set_label(m.keytext[2],"View");
 set_label(m.keytext[3],m.files_first?"Files first":"Folders first");
 for(i=0;i<4;i++){show_if(m.keypix[i],i<3||blue);show_if(m.keytext[i],i<3||blue);}
 footer_at(KEYBAR_RETURN_X,PAGE_W-16-KEYBAR_RETURN_X);
 set_label(m.footer,m.overlay?"RETURN: Close":"");
}
static void render_scroll(unsigned int total){
 if(!m.scroll)return;
 if(total<=VIEW_ROWS){gtk_widget_hide(m.scroll);m.sb_total=0;return;}
 if(m.sb_total!=total||m.sb_first!=m.first){
  void *adj=gtk_adjustment_new((float)m.first,0.0f,(float)total,1.0f,(float)VIEW_ROWS,(float)VIEW_ROWS);
  if(adj)gtk_range_set_adjustment(cast(m.scroll,gtk_range_get_type()),adj);
  m.sb_total=total;m.sb_first=m.first;
 }
 gtk_widget_show(m.scroll);
}
static void place(Widget w,int x,int y,int width,int height){
 if(!w)return;
 gtk_widget_set_usize(w,width,height);gtk_fixed_move(cast(m.fixed,gtk_fixed_get_type()),w,x,y);gtk_widget_set_uposition(w,x,y);
}
/* Header: the two view tabs, the checkbox with its focus variant, the USB
 * drive icon and the counter. The shown view's tab is drawn as the stock
 * OPTIONS tab strip draws its active tag (smngbr_tab_*_fcs, captured on the
 * player): a white outline open at the bottom, standing on a white line
 * (*_CmnF_18, as apl_ds_smngbr_fixed_tag_line1_CmnF_18) that runs under the
 * header and breaks below that tab. *_BtnHTabA_18 colours only the focus
 * (PRELIGHT); both tabs keep its NORMAL colours otherwise. */
static void render_header(unsigned int pos,unsigned int files){
 char text[48],path[96];unsigned int i;int focus=m.header&&!m.preview;
 int x=m.view==VIEW_ALL?TAB_ALL_X:TAB_DIR_X,w=m.view==VIEW_ALL?TAB_ALL_W:TAB_DIR_W,base=TAB_Y+TAB_H+2;
 const char *png;
 for(i=0;i<2;i++)if(m.tab[i])gtk_widget_set_state(m.tab[i],focus&&m.hsel==i?2:0);
 place(m.tabframe[0],x-2,TAB_Y-2,w+4,2);                 /* top */
 place(m.tabframe[1],x-2,TAB_Y-2,2,TAB_H+6);             /* left side, down to the line */
 place(m.tabframe[2],x+w,TAB_Y-2,2,TAB_H+6);             /* right side */
 place(m.tabframe[3],ROW_X,base+2,x-2-ROW_X,2);          /* line left of the tab */
 place(m.tabframe[4],x+w+2,base+2,PAGE_W-16-(x+w+2),2);  /* line right of the tab */
 png=subs_view.enabled?(focus&&m.hsel==HDR_CHECK?"chkbox_on_fcson.png":"chkbox_on_fcsoff.png"):(focus&&m.hsel==HDR_CHECK?"chkbox_off_fcson.png":"chkbox_off_fcsoff.png");
 if(m.check&&png!=m.check_png){snprintf(path,sizeof path,PNG_DIR "%s",png);CTK_pixmap_set(cast(m.check,CTK_pixmap_get_type()),path);m.check_png=png;}
 /* the label carries the focus state too (no colour change in SLBL_A_18) */
 if(m.check_label)gtk_widget_set_state(m.check_label,focus&&m.hsel==HDR_CHECK?2:0);
 if(pos)snprintf(text,sizeof text,"%u / %u",pos,files);
 else if(files)snprintf(text,sizeof text,files==1?"%u file":"%u files",files);
 else text[0]=0;
 set_label(m.counter,text);
}
/* The words of an empty view: for what this view searched (one folder, the whole stick, or the part of it bdplay
 * could read: its line says why), never more */
static const char *empty_text(void){
 if(!m.epoch)return "Subtitle helper is not ready: start playback of a disc.";
 if(folder_mode()&&!at_root())return "No subtitle files in this folder.\nPress OK to read it again.";
 if(subs_view.result!=UB_OK)return "No subtitle files found where the USB stick could be read.\nPress OK to read it again.";
 return "No subtitle files found on the USB stick.\nCopy .srt, .sup or .txt subtitle files onto the stick, then press OK.";
}
void render_subs(void){
 unsigned int i,total=sub_rows(),files=0,pos=0,type,lines;int focus_cut=0,up=0;char text[600],text2[400],row[1200],part[400],path[UB_PATH_BYTES];
 const struct ub_item *it=0;
 scroll_rows(total);
 type=total?row_type[m.selected]:R_RESCAN;
 if(total&&type==R_ITEM)it=&subs_view.items[row_item[m.selected]];
 set_label(m.title,"External Subtitles");
 for(i=0;i<subs_view.count&&i<UB_MAX_ITEMS;i++)if(subs_view.items[i].kind==UB_KIND_FILE){files++;if(it==&subs_view.items[i])pos=files;}
 render_header(pos,files);
 for(i=0;i<VIEW_ROWS;i++){
  unsigned int n=m.first+i;int state=n==m.selected&&!m.preview&&!m.header?2:0,cut=0;
  int folder=n<total&&row_type[n]==R_ITEM&&subs_view.items[row_item[n]].kind==UB_KIND_DIR&&m.dirrows[i];
  Widget shown=folder?m.dirrows[i]:m.rows[i],other=folder?m.rows[i]:m.dirrows[i];
  show_if(other,0);
  if(n<total){
   CTK_button_set_text(cast(shown,CTK_button_get_type()),sub_row_text(n,row,sizeof row,&cut));gtk_widget_show(shown);gtk_widget_set_sensitive(shown,1);gtk_widget_set_state(shown,state);
   if(n==m.selected)focus_cut=cut;
  }
  else gtk_widget_hide(shown);
 }
 render_scroll(total);
 /* Bottom strip. Folder line: inside a subfolder of the Folders view the
  * native left arrow and the folder (Left goes up); in the All view the
  * focused file's folder. Then a notice, and the focused name in full only
  * when its row is cut: a whole name is already in the focused row. */
 part[0]=0;
 if(folder_mode()&&!at_root()){ui_display(part,sizeof part,crumb_of(path,sizeof path,subs_view.dir),UB_PATH_BYTES);up=1;}
 else if(m.view==VIEW_ALL&&it&&it->kind==UB_KIND_FILE){
  char where[2*UB_PATH_BYTES];dir_of(it->path,path,sizeof path);
  if(strcmp(path,USB_ROOT))ui_display(part,sizeof part,crumb_of(where,sizeof where,path),UB_PATH_BYTES);
 }
 if(m.header||m.preview)part[0]=0,up=0;
 {char cut[400];set_label(m.crumb,part[0]?fit_middle(cut,sizeof cut,part,STRIP_UNITS-2u,30u):"");}
 show_if(m.uparrow,up);show_if(m.crumb,part[0]!=0);
 lines=part[0]?2u:3u;
 place(m.info,ROW_X,part[0]?STRIP_Y+STRIP_LINE+2:STRIP_Y,618,part[0]?STRIP_H-STRIP_LINE-2:STRIP_H);
 text[0]=text2[0]=0;
 if(m.notice[0]){
  ui_display(text,sizeof text,m.notice,UI_TEXT_CHARS);
  if(notice2.line[0]&&!strcmp(m.notice,notice2.of))ui_display(text2,sizeof text2,notice2.line,UI_TEXT_CHARS);   /* its own line */
 }else if(m.pending&&m.pending_op)ui_copy(text,"Reading the USB stick...",sizeof text);
 else if(subs_view.result!=UB_OK&&subs_view.message[0])ui_display(text,sizeof text,subs_view.message,UI_TEXT_CHARS);
 if(m.header&&!m.preview)ui_copy(row,m.hsel==HDR_CHECK?(subs_view.enabled?"External subtitles are shown. OK hides them; disc subtitles are not affected.":"External subtitles are hidden. OK shows them again."):
                          m.hsel==HDR_TAB_ALL?"All subtitles: the USB stick's subtitle files (.srt, .sup, .txt) in one list.":"Folders: the USB stick's folders, as you sorted them.",sizeof row);
 else if(type==R_RESCAN)ui_copy(row,empty_text(),sizeof row);
 else if(it&&focus_cut){
  char name[2*UB_PATH_BYTES];
  /* the lines the notice and its loss line leave (none under the folder line with both) */
  ui_display(name,sizeof name,leaf_of(it->path),UB_PATH_BYTES);wrap_text(row,sizeof row,name,STRIP_UNITS,text[0]?lines-1u-(text2[0]?1u:0u):lines>2u?2u:lines);
 }else row[0]=0;
 if(text[0]){char cut[1900],cut2[600];size_t o;fit_middle(cut,sizeof cut,text,STRIP_UNITS,24u);o=strlen(cut);
  if(text2[0]){snprintf(cut+o,sizeof cut-o,"\n%s",fit_middle(cut2,sizeof cut2,text2,STRIP_UNITS,24u));o=strlen(cut);}   /* each line cut on its own */
  if(row[0])snprintf(cut+o,sizeof cut-o,"\n%s",row);
  set_label(m.info,cut);
 }else set_label(m.info,row);
 if(m.preview)render_keys("OK: Open   OPTION: Close");
 else if(colour_keys())render_colour_keys();
 else if(m.header)render_keys("OK: Choose   Down: List   RETURN: Back   OPTION: Close");
 else if(!at_root())render_keys("OK: Load   Left: Up a folder   RETURN: Back   OPTION: Close");
 else render_keys("OK: Load   RETURN: Back   OPTION: Close");
}
/* ---- External Subtitles requests (tickets on the process's one bdplay.sock link) ------------------
 * A listing is a LIST query the link follows to its catalogue; SELECT and RELOAD are deferred mutations whose
 * receipt decides; ON / OFF are answered at once. Each is a ticket of its own, never waiting for another (the bus
 * keeps them in order). Every mutation names the playback it targets (STATUS play_gen): one meant for an ended
 * playback is refused before any effect, and a new engine incarnation reports the old one's tickets lost. */
#define UB_SEL_WAIT_S 16u          /* a SELECT until its engine has read the file: the controller's 10 s and the margin */
#define PICK_GIVE_UP_MS 5000u      /* a request not admitted by then (the player was busy opening a subtitle) is given up */
/* the order of the viewer's outstanding intents (RED predicts from the newest): a SELECT not admitted yet (its file
 * comes On), the On / Off out, the On / Off queued */
static unsigned intent_clock,sel_stamp,sent_stamp,queued_stamp;
/* the picker's own outcome texts for a request refused at once (its result, subtitle_ops.h) */
static const char *refused_text(int32_t r){
 return r==UB_SUB_E_PLAYBACK?"Playback changed; refresh the menu":r==UB_NO_ENGINE?"Playback subtitle session is closed":
        r==UB_BAD_PATH?"Choose a listed subtitle file":r==UB_IO_ERROR?"Cannot save subtitle setting; try again":r==UB_STALE?"Subtitle file changed":
        "Subtitle helper refused the request";
}
/* A page change no longer wants the picker's listing: it ends on the link, nothing is applied to the page. */
void mb_detach(void){m.pending_op=0;}
static int send_request(unsigned int op,const char *path){
 uint8_t b[UB_SUB_SELECT_MAX];uint16_t n=UB_SUB_GEN_BYTES;uint32_t t=0,now;int listing=op==UB_SUB_Q_LIST||op==UB_SUB_Q_LIST_FLAT;
 if(!sub_link_up()){ui_copy(m.notice,m.epoch?"Subtitle helper did not answer; choose Rescan USB to retry":"Subtitle helper is not ready: start playback of a disc",sizeof m.notice);render();return -1;}
 if(ub_payload_now(&now))goto bad;
 /* a new playback's list is not needed for the viewer's On / Off */
 if(!listing&&m.needs_list&&op!=UB_SUB_ON&&op!=UB_SUB_OFF){ui_copy(m.notice,"Reading the USB stick; try again in a moment",sizeof m.notice);render();return -1;}
 if(path&&path[0]&&!bounded_path(path)){ui_copy(m.notice,"Path is too long or invalid",sizeof m.notice);render();return -1;}
 if(listing){
  if(path&&strnlen(path,UB_PATH_BYTES)>UB_SUB_LIST_PATH_MAX){ui_copy(m.notice,"Folder path is too long to open",sizeof m.notice);render();return -1;}
  if(sub_link_list(op==UB_SUB_Q_LIST_FLAT,path?path:""))goto bad;
  m.pending=1;m.pending_op=op;
 }else{
  if(op==UB_SUB_SELECT)n=ub_sub_select_put(b,m.epoch,path);else ub_sub_gen_put(b,m.epoch);
  if(!n||sub_link_send((uint16_t)op,b,n,0,PICK_GIVE_UP_MS,&t))goto bad;
  if(op==UB_SUB_SELECT||op==UB_SUB_RELOAD){   /* kept until its outcome (select_settle) */
   sub_link_release(m.sel_id);
   m.sel_id=t;m.sel_deadline=now+UB_SEL_WAIT_S;m.sel_server=m.server;m.sel_preparing=0;
   sel_stamp=op==UB_SUB_SELECT?++intent_clock:0;   /* a RELOAD keeps the intent */
   ui_copy(sel_path,op==UB_SUB_SELECT?path:subs_view.current,sizeof sel_path);
  }
 }
 m.notice[0]=0;render();return (int)t;
bad:ui_copy(m.notice,"Cannot contact subtitle helper",sizeof m.notice);render();return -1;
}
/* The picker's list for the view: the folder of the active file (Folders, or
 * All when the stick holds more than 64 files), or every file of the stick. */
void list_open(void){
 char path[UB_PATH_BYTES];
 if(subs_view.current[0]&&bounded_path(subs_view.current))dir_of(subs_view.current,path,sizeof path);
 else ui_copy(path,subs_view.dir[0]?subs_view.dir:USB_ROOT,sizeof path);
 if(m.flat_unsupported)m.view=VIEW_FOLDERS;
 (void)send_request(m.view==VIEW_ALL?UB_SUB_Q_LIST_FLAT:UB_SUB_Q_LIST,path);
}
/* The saved view and order (the SYSTEM options PICKER_VIEW and PICKER_FOLDERS), read when the
 * page opens. */
void picker_load(void){
 struct hm_row r;
 if(!helper_model_row(&hl.model,UB_SYS_O_PICKER_VIEW,&r)&&r.known&&r.value>=0)m.view=r.value==1?VIEW_ALL:VIEW_FOLDERS;
 if(!helper_model_row(&hl.model,UB_SYS_O_PICKER_FOLDERS,&r)&&r.known&&r.value>=0)m.files_first=r.value==1;
}
/* A change made on the page: in effect at once, sent to engage to be saved (a newer value of the
 * same choice replaces one still queued). Without engage it lasts while apl_dispsrv runs. */
static void picker_save(uint16_t option){
 int32_t value=option==UB_SYS_O_PICKER_VIEW?(m.view==VIEW_ALL?1:0):(m.files_first?1:0);
 if(!helper_link_set(&hl,option,value))m.picker_said=option;
}
/* What became of the last change: said once it is final and not saved. */
void picker_poll(void){
 struct hm_row r;
 if(!m.picker_said||helper_model_row(&hl.model,m.picker_said,&r)||!r.mine)return;
 if(r.status==HM_T_APPLYING||r.status==HM_T_SAVING)return;
 m.picker_said=0;
 if(r.status==HM_T_SAVED||r.status==HM_T_NONE)return;
 snprintf(m.notice,sizeof m.notice,"View choice: %s%s%s",hm_text(r.status),r.detail?": ":"",r.detail?r.detail:"");
 render();
}
static void set_view(unsigned int view){
 m.view=view;m.moved=0;m.came_from[0]=0;
 picker_save(UB_SYS_O_PICKER_VIEW);
 list_open();
}
/* Focus after a new list: the folder just left, else the active (or last
 * used) file, else the first file, else the first row. */
void place_focus(void){
 unsigned int i,total,first_file,cur,came;
 if(m.kind!=PAGE_SUBS)return;
 total=sub_rows();first_file=cur=came=total;
 for(i=0;i<total;i++){
  const struct ub_item *it;
  if(row_type[i]!=R_ITEM)continue;
  it=&subs_view.items[row_item[i]];
  if(it->kind==UB_KIND_FILE&&first_file==total)first_file=i;
  if(it->kind==UB_KIND_FILE&&subs_view.current[0]&&!strcmp(it->path,subs_view.current))cur=i;
  if(it->kind==UB_KIND_DIR&&m.came_from[0]&&!strcmp(it->path,m.came_from))came=i;
 }
 m.selected=came<total?came:cur<total?cur:first_file<total?first_file:0;
 m.first=m.selected>VIEW_ROWS/2?m.selected-VIEW_ROWS/2:0;
 m.came_from[0]=0;
 scroll_rows(total);
}
/* What one request settled in this tick says (read_status decides the notice once from all of them, T20): nothing;
 * OWN only its own "Preparing" goes; UNSURE its outcome cannot be known, said unless a restart in the same tick
 * explains it; FINAL its outcome, said. */
enum { SAY_NOTHING=0, SAY_OWN, SAY_UNSURE, SAY_FINAL };
struct say { int how; char w[sizeof m.notice],w2[sizeof m.notice]; };   /* w2: the strip's second line */
static void say(struct say *s,int how,const char *w){s->how=how;ui_copy(s->w,w,sizeof s->w);s->w2[0]=0;}
static const char unsure_text[]="The subtitle file may not have loaded; choose it again";
/* A chosen file its engine has read (its APPLIED receipt; the detail is the session's state, controller.c: NORMAL or
 * EMPTY): loaded, or read but empty (1: the overlay may close). Any other detail is not a SELECT's completion: its
 * outcome is not known (0; a switch on the enum's type listing the end, no default).
 * The value is the content and what of it will not show (UB_SUB_LOADED); read only when
 * it is readable (no reserved bit, a content below the end), else no loss is claimed. A load that loses something
 * says it on the strip's second line (ub_subtitle_loss_text) and keeps the overlay open (0), so the viewer reads it;
 * so does an empty read whose file was damaged (TRUNCATED) or held blocks that could not be read (SKIPPED). */
static int select_notice(struct say *s,int32_t detail,int32_t value){
 char name[2*UB_NAME_BYTES],cut[96];const char *leaf=strrchr(sel_path,'/'),*loss;
 int known=value>=0&&!UB_SUB_LOADED_RESERVED(value)&&UB_SUB_LOADED_CONTENT(value)<UB_CONTENT_END;
 uint32_t content=known?UB_SUB_LOADED_CONTENT(value):UB_CONTENT_UNKNOWN,lost=known?UB_SUB_LOADED_LOST(value):0u;
 ui_display(name,sizeof name,leaf?leaf+1:sel_path,UB_NAME_BYTES);
 s->how=SAY_FINAL;s->w2[0]=0;
 switch((enum ub_subtitle_state)detail){
 /* read with nothing to show: a damaged file (content TRUNCATED), one whose blocks could not be read
  * as subtitles (SKIPPED: no timing line parsed), or one without subtitles */
 case UB_SUBTITLE_EMPTY:
  fit_middle(cut,sizeof cut,name,44u,20u);
  if(content==UB_CONTENT_TRUNCATED){snprintf(s->w,sizeof s->w,"Subtitle file damaged: %s",cut);return 0;}
  if(lost&UB_SUB_LOST_SKIPPED){snprintf(s->w,sizeof s->w,"No subtitle could be read in %s",cut);return 0;}
  snprintf(s->w,sizeof s->w,"No subtitles found in %s",cut);return 1;
 case UB_SUBTITLE_NORMAL:
  snprintf(s->w,sizeof s->w,"Loaded %s   OPTION: back to the film",fit_middle(cut,sizeof cut,name,44u,20u));
  if((loss=ub_subtitle_loss_text(lost))!=0){ui_copy(s->w2,loss,sizeof s->w2);return 0;}
  return 1;
 case UB_SUBTITLE_PENDING:case UB_SUBTITLE_UNAVAILABLE:case UB_SUBTITLE_STATE_END:break;
 }
 say(s,SAY_UNSURE,unsure_text);
 return 0;
}
/* the picker's SELECT past its deadline: said once (its ticket stays the link's until its outcome) */
void select_deadline(void){
 uint32_t now;
 if(m.sel_id&&!ub_payload_now(&now)&&(int32_t)(now-m.sel_deadline)>0){sub_link_release(m.sel_id);m.sel_id=0;m.sel_preparing=0;ui_copy(m.notice,"The subtitle file was not ready in time",sizeof m.notice);render();}
}
static const char preparing_text[]="Preparing the subtitle file...";
/* The picker's SELECT / RELOAD, settled from its own ticket on every tick into s (its words for this tick; T20):
 * 1 when it opened and the overlay sent it (the overlay closes). Admitted and not yet read (DEFERRED, its own
 * state, not the engine's): "Preparing". Every end replaces it or takes it down: overtaken
 * or the playback's end clear it (the newer request or the new playback speaks); an end whose outcome cannot be
 * known says so. Every ticket state and receipt outcome is listed (bus.h, wire.h): a new one does not build. */
static int select_settle(struct say *s){
 struct sub_ticket t;int close;
 if(!m.sel_id)return 0;
 if(!sub_link_ticket(m.sel_id,&t)){m.sel_id=0;m.sel_preparing=0;s->how=SAY_OWN;return 0;}
 switch((enum ub_bus_mstate)t.state){
 case UB_BUS_M_DEFERRED:case UB_BUS_M_UNKNOWN:
  if(!m.sel_preparing){say(s,SAY_FINAL,preparing_text);m.sel_preparing=1;}
  return 0;
 case UB_BUS_M_QUEUED:case UB_BUS_M_SENT:return 0;
 case UB_BUS_M_DONE:case UB_BUS_M_REFUSED:case UB_BUS_M_TERMINAL:case UB_BUS_M_LOST:case UB_BUS_M_COALESCED:
 case UB_BUS_M_ABANDONED:break;
 }
 close=m.overlay&&m.close_seq&&m.close_seq==m.sel_id;
 sub_link_release(m.sel_id);m.sel_id=0;m.sel_preparing=0;
 switch((enum ub_bus_mstate)t.state){
 case UB_BUS_M_TERMINAL:
  switch((enum ub_bus_receipt_outcome)t.outcome){
  case UB_BUS_O_APPLIED:return select_notice(s,t.detail,t.value)&&close;
  case UB_BUS_O_REFUSED:
   s->how=SAY_FINAL;
   if(t.value)snprintf(s->w,sizeof s->w,"%s; previous subtitle back",ub_subtitle_why_text(t.detail));
   else ui_copy(s->w,ub_subtitle_why_text(t.detail),sizeof s->w);
   return 0;
  case UB_BUS_O_EXPIRED:say(s,SAY_FINAL,"The subtitle file was not ready in time");return 0;
  case UB_BUS_O_STALE:case UB_BUS_O_PREEMPTED:case UB_BUS_O_ABORTED:s->how=SAY_OWN;return 0;
  case UB_BUS_O_NONE:break;
  }
  break;   /* a receipt without an outcome: not known */
 case UB_BUS_M_REFUSED:say(s,SAY_FINAL,refused_text(t.result));return 0;
 case UB_BUS_M_ABANDONED:say(s,SAY_FINAL,"The player was busy opening a subtitle; choose the file again");return 0;
 case UB_BUS_M_DONE:case UB_BUS_M_COALESCED:s->how=SAY_OWN;return 0;
 case UB_BUS_M_LOST:break;   /* SENT or later and then lost: not known, whatever was said before */
 case UB_BUS_M_QUEUED:case UB_BUS_M_SENT:case UB_BUS_M_DEFERRED:case UB_BUS_M_UNKNOWN:s->how=SAY_OWN;return 0;   /* not reached */
 }
 say(s,SAY_UNSURE,unsure_text);
 return 0;
}
/* the answer to a listing of the page: a new list places the focus; LIST_FLAT that bdplay could not give as one list
 * comes back as a folder's listing, its kind FALLBACK (2: the list is asked again). Its words (into s, the tick's)
 * are bdplay's (io.c: more than 64 files, too many folders or files); a flat list that is partial stays in the All
 * view, its line saying why. A folder's list is never shown as All (a switch listing the end). */
static int list_answered(unsigned int op,struct say *s){
 if(op==UB_SUB_Q_LIST_FLAT&&subs_view.result==UB_BAD_PATH){m.flat_unsupported=1;return 2;}
 if(op==UB_SUB_Q_LIST_FLAT&&m.view==VIEW_ALL)switch((enum ub_sub_list_kind)subs_view.list_kind){
 case UB_LIST_FLAT:break;
 case UB_LIST_FALLBACK:m.view=VIEW_FOLDERS;say(s,SAY_FINAL,subs_view.message);break;
 case UB_LIST_FOLDER:case UB_LIST_KIND_END:m.view=VIEW_FOLDERS;break;
 }
 if(!m.moved)place_focus();
 return 0;
}
/* The viewer's On / Off settled from its own ticket: done; refused for a passing reason (I/O: play_dat busy past
 * the bus's retries) queued again, within display_flush's bounded tries, unless a newer choice waits; given up or
 * lost (the playback or the engine changed): dropped, said. */
static int display_settle(struct say *s){
 struct sub_ticket t;uint32_t op=m.display_sent_op;
 if(!m.display_sent||!sub_link_ticket(m.display_sent,&t)||t.state==UB_BUS_M_QUEUED||t.state==UB_BUS_M_SENT||t.state==UB_BUS_M_UNKNOWN)return 0;
 sub_link_release(m.display_sent);m.display_sent=0;
 if(t.state==UB_BUS_M_DONE)return 0;
 if(t.state==UB_BUS_M_REFUSED&&t.result==UB_IO_ERROR&&!m.display_queued){m.display_queued=op;queued_stamp=sent_stamp;}
 else if(t.state==UB_BUS_M_ABANDONED)say(s,SAY_FINAL,"Subtitles on/off was not confirmed; press RED again");
 return 0;
}
/* One tick's notice (T20): each request settled in this tick said its words from its own evidence; the notice is
 * written once, in this order (a later one wins): the listing (a partial list clears an older notice, a fallback
 * gives its reason), the viewer's On / Off, the engine's restart, the SELECT (its FINAL words; its UNSURE words unless
 * the restart explains them; OWN takes down only its own "Preparing"). A failed session's words and GREEN's end
 * follow (read_status). */
static void notice_decide(const struct say *list,const struct say *onoff,int restarted,const struct say *sel){
 if(list->how==SAY_OWN)m.notice[0]=0;
 if(list->how==SAY_FINAL)ui_copy(m.notice,list->w,sizeof m.notice);
 if(onoff->how==SAY_FINAL)ui_copy(m.notice,onoff->w,sizeof m.notice);
 if(restarted)ui_copy(m.notice,"Helper restarted; reading the USB stick again",sizeof m.notice);
 if(sel->how==SAY_FINAL||(sel->how==SAY_UNSURE&&!restarted)){
  ui_copy(m.notice,sel->w,sizeof m.notice);
  ui_copy(notice2.line,sel->w2,sizeof notice2.line);ui_copy(notice2.of,m.notice,sizeof notice2.of);   /* its own line, or none */
 }
 else if(sel->how!=SAY_NOTHING&&!strcmp(m.notice,preparing_text))m.notice[0]=0;
}
void read_status(void){
 int after=0,prepared,listed,restarted=0,relist=0;unsigned int answered=0;uint32_t srv=sub_link_server();
 struct say list={0,"",""},onoff={0,"",""},sel={0,"",""};
 if(!sub_link_up()){
  /* GREEN's edit is the live-edit owner's whatever STATUS is: its end (a save's receipt, the link refused) is taken,
   * said and its window closed here too */
  if(brightness.id){brightness_pump();render();}
  /* no engine now (the link down, or not yet up): nothing pending will answer for the page */
  if(m.server&&sub_link_gone()){
   m.server=0;m.pending=0;m.needs_list=1;m.display_queued=0;
   ui_copy(m.notice,"Subtitle engine has ended; start playback to choose subtitles",sizeof m.notice);
   /* the overlay outlives playback: the External Subtitles one closes */
   if(m.active&&m.overlay&&m.kind==PAGE_SUBS){ov_end(m.ov_gen,UB_OV_END_LOST,0);return;}
   render();
  }
  return;
 }
 {struct sub_view v;sub_link_view(&v);
  /* another engine or playback: what the page held was the old one's; its list is read again */
  if(m.server&&(srv!=m.server||v.epoch!=m.epoch)){
   m.needs_list=1;
   restarted=srv!=m.server;
  }
  if(!m.server)m.needs_list=1;
  m.server=srv;m.epoch=v.epoch;subs_view=v;}
 prepared=select_settle(&sel);
 after=display_settle(&onoff);
 listed=sub_link_listed();
 if(listed&&m.pending){
  answered=m.pending_op;m.pending=0;
  if(listed>0&&(subs_view.result==UB_OK||subs_view.result==UB_LIMIT))m.needs_list=0;
  if(listed>0&&subs_view.result==UB_LIMIT)list.how=SAY_OWN;   /* a partial list is as current as a full one: its line says why */
  if(listed<0)m.needs_list=1;
 }
 if(answered&&m.active&&m.kind==PAGE_SUBS)relist=list_answered(answered,&list);
 notice_decide(&list,&onoff,restarted,&sel);
 /* an engine's session failed for good: said until it is replaced, also over a listing's answer */
 {static const char recover_notice[]="Subtitles stopped: choose the file again to reload it";
  if(subs_view.recover_engine&&(!m.notice[0]||subs_view.recover_session!=m.recover_seen)){
   m.recover_seen=subs_view.recover_session;ui_copy(m.notice,recover_notice,sizeof m.notice);
  }else if(!subs_view.recover_engine){m.recover_seen=0;if(!strcmp(m.notice,recover_notice))m.notice[0]=0;}}
 brightness_pump();
 if(relist==2){list_open();return;}
 if(prepared&&m.active&&m.overlay&&m.kind==PAGE_SUBS)after=1;   /* the waited-for file opened */
 if(after==1&&m.active&&m.kind==PAGE_SUBS){
  /* closed itself on the chosen file: RED stays the viewer's toggle a moment. MODAL to TAIL
   * is one publication of the key lease, so apl_mgr never sees neither */
  if(m.overlay)ov_end(m.ov_gen,UB_OV_END_SELF,prepared);else close_options_page(0);
  return;
 }
 render();
}
/* ---- GREEN: the live edit of the text brightness (UB_LIVE_BRIGHTNESS), through the process's live-edit owner ----
 * The owner sends the ops, one at a time, and keeps the edit until bdplay's own evidence ends it; GREEN keeps only its
 * id and what the window shows. Every path that closes the window or no longer wants the edit (RETURN in any phase,
 * the page leaving, a window that cannot be built) ends it at the owner first (brightness_abort); the id is dropped
 * only once the owner says the edit is over, with its notice. */
static void brightness_forget(void){   /* its own state only */
 memset(&brightness,0,sizeof brightness);
 if(m.drop_kind==DROP_BRIGHTNESS){m.drop_kind=DROP_NONE;close_list();}
}
void brightness_abort(void){if(brightness.id)ub_edit_end(UB_LIVE_BRIGHTNESS,brightness.id);}
/* the edit is over: what became of it (a save's receipt detail, a refusal's result), then the window closes */
static void brightness_ended(const struct ub_edit_q *q){
 const char *t;
 switch(q->end){
 /* a save's result: the class live_edit gave its detail (le_save_end, the one reader of UB_SUB_BRIGHT_*), so the
  * words never say another class than the edit's end */
 case UB_EDIT_END_SAVED:t="Text brightness saved";break;
 case UB_EDIT_END_UNCONFIRMED:t="Brightness applied; USB save result is unconfirmed";break;
 case UB_EDIT_END_NOT_SAVED:t=q->detail==UB_SUB_BRIGHT_STALE?"Playback changed; brightness was not saved":"Brightness applied; not saved to USB";break;
 case UB_EDIT_END_CANCELLED:t="Brightness restored; no choice saved";break;
 case UB_EDIT_END_CLOSED:t="Brightness edit closed; no choice saved";break;   /* no evidence the level went back */
 case UB_EDIT_END_RETRY:t="The previous brightness change is still finishing";break;
 default:t=q->result==UB_NO_ENGINE?"Text brightness is not available yet":q->result==UB_SUB_E_PLAYBACK?"Playback changed; brightness edit closed":
           "Brightness change was not confirmed";
 }
 ui_copy(m.notice,t,sizeof m.notice);
 brightness_forget();
}
void brightness_pump(void){
 struct ub_edit_q q;const struct ub_sub_status *s;
 if(!brightness.id)return;
 live_edit_pump();(void)ub_edit_query(brightness.id,&q);
 if(q.state==UB_EDIT_S_ENDED){brightness_ended(&q);return;}
 if(q.state!=UB_EDIT_S_OWNED)return;
 /* admitted: the value its answer named, unless the viewer already moved it (the owner keeps the viewer's) */
 if(!brightness.admitted){
  brightness.admitted=1;
  if(!brightness.edited&&!brightness.reset){brightness.percent=q.value>=0&&q.value<=100?(unsigned)q.value:brightness.percent;if(m.drop_kind==DROP_BRIGHTNESS)m.drop_sel=brightness.percent;}
 }
 if(q.refused&&!brightness.refused_said){
  brightness.refused_said=1;
  ui_copy(m.notice,q.result==UB_NO_ENGINE?"Text brightness is not available yet; press OK again":"Brightness was not saved; press OK again",sizeof m.notice);
 }
 /* a decoded STATUS of this engine shows a newer playback: the edit is over at bdplay (its CANCEL says PLAYBACK) */
 s=sub_link_status();
 if(s&&s->play_gen!=q.epoch&&!q.commit)brightness_abort();
}
static void brightness_begin(unsigned reset){
 uint32_t id;
 if(brightness.id){
  struct ub_edit_q q;live_edit_pump();(void)ub_edit_query(brightness.id,&q);
  if(q.state==UB_EDIT_S_ENDED)brightness_ended(&q);   /* over, not said yet: said, then a new edit */
  else if(q.state==UB_EDIT_S_BEGIN||(q.state==UB_EDIT_S_OWNED&&!q.commit)){if(m.drop_kind!=DROP_BRIGHTNESS)close_list();m.drop_kind=DROP_BRIGHTNESS;m.drop_sel=brightness.percent;render();return;}
  else{ui_copy(m.notice,"The previous brightness change is still finishing",sizeof m.notice);render();return;}
 }
 if(!sub_link_up()||m.needs_list||!m.epoch){
  ui_copy(m.notice,"Subtitle helper is getting ready; press OK again in a moment",sizeof m.notice);
  if(!m.pending&&m.epoch)list_open();
  render();return;
 }
 if(!subs_view.brightness_available||!subs_view.brightness_known){ui_copy(m.notice,"Text brightness is not available yet",sizeof m.notice);render();return;}
 /* one live edit at a time in this process: held while another (the Synchronization window's) is still open or closing */
 if(!(id=ub_edit_begin(UB_LIVE_BRIGHTNESS))){ui_copy(m.notice,"The previous change is still finishing; press GREEN again in a moment",sizeof m.notice);render();return;}
 memset(&brightness,0,sizeof brightness);
 brightness.id=id;brightness.percent=reset?100:subs_view.brightness_percent;brightness.reset=reset;   /* shown until admitted */
 if(reset){(void)ub_edit_set(id,100);(void)ub_edit_commit(id);}
 if(m.drop_kind!=DROP_BRIGHTNESS)close_list();
 m.drop_kind=DROP_BRIGHTNESS;m.drop_sel=brightness.percent;
 render();
}
void brightness_key(unsigned key){
 struct ub_edit_q q;unsigned value=brightness.percent;
 if(!brightness.id||m.drop_kind!=DROP_BRIGHTNESS)return;
 (void)ub_edit_query(brightness.id,&q);
 if(key==KEY_BACK){
  /* in every phase: the owner cancels it unless it is over; a save running closes the window at once (its receipt
   * says the save), else the window says "Restoring..." until the owner ends it */
  if(q.saving){m.drop_kind=DROP_NONE;close_list();}
  brightness_abort();brightness_pump();render();return;
 }
 if((q.state!=UB_EDIT_S_BEGIN&&q.state!=UB_EDIT_S_OWNED)||q.commit)return;   /* closing, over, or a save asked */
 if(key==KEY_OK){brightness.refused_said=0;(void)ub_edit_commit(brightness.id);brightness_pump();render();return;}
 if(key==KEY_LEFT){if(value)value--;}
 else if(key==KEY_RIGHT){if(value<100)value++;}
 else if(key==KEY_UP)value=value>90?100:value+10;
 else if(key==KEY_DOWN)value=value<10?0:value-10;
 else if(key==KEY_YELLOW)value=100;   /* Original; OK still saves */
 else return;
 /* a changed value, and Original while BEGIN is out (an explicit choice even where the window already shows 100%:
  * the level admitted may be another), go to the owner; a step that changes nothing stays nothing */
 if(value!=brightness.percent||(key==KEY_YELLOW&&q.state==UB_EDIT_S_BEGIN)){brightness.edited=1;brightness.percent=value;(void)ub_edit_set(brightness.id,(int32_t)value);}
 m.drop_sel=value;brightness_pump();render();
}
/* The picker reads the list again once after an engine change (no Refresh row), in that engine's folder (list_open):
 * its file's, or its catalogue's once read. Until it names one (a new engine's catalogue is not the old one's,
 * sub_link.c on_link) the relist waits, never the stick's root for want of it. */
void auto_list(void){
 if(!m.active||m.kind!=PAGE_SUBS||!m.needs_list||m.pending||brightness.id||!m.epoch||(m.auto_epoch==m.epoch&&m.auto_server==m.server))return;
 if(!subs_view.current[0]&&!subs_view.dir[0])return;
 m.auto_epoch=m.epoch;m.auto_server=m.server;m.moved=0;list_open();
}
/* A brightness edit of this process is open. */
int brightness_edited(void){return brightness.id!=0;}
/* The brightness window: native black panel at the top of the screen, the
 * value as a filled CTK progress bar (*_PrgA_18: #55ffff on a #1b1f2b track)
 * inside a native grey value box (*_SWIN_A_18; the dark track alone would
 * vanish on the black panel), the value in words above it, and the keys. The
 * bar is never given a state (PrgA's PRELIGHT colour would flood it). The
 * page under it is hidden, so the subtitles stay visible. */
static int create_brightness(void){
 Widget box,bar;
 m.list=CTK_window_new();if(!m.list)return -1;
 gtk_widget_set_name(m.list,"ub820_brightness_window_CmnE_18");
 CTK_window_set_layer(cast(m.list,CTK_window_get_type()),m.overlay?3:2);
 m.list_fixed=CTK_fixed_new();if(!m.list_fixed)return -1;
 gtk_widget_set_name(m.list_fixed,"ub820_brightness_fixed_CmnP_18");
 CTK_fixed_set_shape(cast(m.list_fixed,CTK_fixed_get_type()),3);CTK_fixed_set_alpha(cast(m.list_fixed,CTK_fixed_get_type()),255);
 gtk_container_add(cast(m.list,gtk_container_get_type()),m.list_fixed);gtk_widget_show(m.list_fixed);
 m.drop[0]=label(m.list_fixed,"ub820_brightness_title_SLBL_A_18",16,6,250,26);
 m.drop[1]=label(m.list_fixed,"ub820_brightness_value_SLBL_A_18",270,6,214,26);
 box=CTK_fixed_new();if(!box)return -1;
 gtk_widget_set_name(box,"ub820_brightness_box_SWIN_A_18");
 gtk_fixed_put(cast(m.list_fixed,gtk_fixed_get_type()),box,20,34);gtk_widget_set_uposition(box,20,34);gtk_widget_set_usize(box,460,24);gtk_widget_show(box);m.drop[6]=box;
 bar=CTK_progressbar_new();if(!bar)return -1;
 gtk_widget_set_name(bar,"ub820_brightness_bar_PrgA_18");
 gtk_fixed_put(cast(box,gtk_fixed_get_type()),bar,6,6);gtk_widget_set_uposition(bar,6,6);gtk_widget_set_usize(bar,448,12);
 gtk_widget_show(bar);m.drop[2]=bar;
 /* the keys as the remote's glyphs (glyph, glyph, word, glyph, glyph, word, glyph, word,
  * glyph, word: 10); a glyph whose image is missing leaves its word, the window still opens */
 {static Widget kg[12];unsigned n=0;int x;memset(kg,0,sizeof kg);
  x=kg_hint(m.list_fixed,kg,&n,12,16,64,KG_LEFTRIGHT,"1%",1);
  x=kg_hint(m.list_fixed,kg,&n,12,x,64,KG_UPDOWN,"10%",1);x=kg_hint(m.list_fixed,kg,&n,12,x,64,KG_OK,"Save",1);
  kg_hint(m.list_fixed,kg,&n,12,x,64,KG_RETURN,"Cancel",1);m.drop[3]=kg[2];}   /* the first word, "1%" */
 /* YELLOW: Original (100%), with the native badge */
 m.drop[4]=CTK_pixmap_new(0,PNG_DIR "colkey_C.png");
 if(m.drop[4]){gtk_widget_set_name(m.drop[4],"ub820_brightness_colkey_SLBL_B_18");gtk_fixed_put(cast(m.list_fixed,gtk_fixed_get_type()),m.drop[4],372,66);gtk_widget_set_uposition(m.drop[4],372,66);gtk_widget_set_usize(m.drop[4],36,21);}
 m.drop[5]=label(m.list_fixed,"ub820_brightness_original_SLBL_A_16",412,64,80,24);
 if(!m.drop[0]||!m.drop[1]||!m.drop[3])return -1;
 gtk_misc_set_alignment(cast(m.drop[1],gtk_misc_get_type()),1.0f,0.5f);
 if(ub_register_window&&ub_register_window(m.list)!=0)return -1;
 return 0;
}
/* 0: shown. -1: the window could not be built; the edit is ended at the owner
 * (an accepted BEGIN must not stay open with no window to end it: the owner
 * sends CANCEL once BEGIN is answered) and the caller shows the page again. */
int render_brightness(void){
 char text[96];
 if(!m.list&&create_brightness()){close_list();m.drop_kind=DROP_NONE;brightness_abort();brightness_pump();return -1;}
 gtk_widget_set_uposition(m.list,HUD_X,HUD_Y);gtk_widget_set_usize(m.list,HUD_W,HUD_H);gtk_widget_set_usize(m.list_fixed,HUD_W,HUD_H);
 gtk_label_set_text(cast(m.drop[0],gtk_label_get_type()),"Text brightness");
 {struct ub_edit_q q;(void)ub_edit_query(brightness.id,&q);
  if(q.state==UB_EDIT_S_CLOSING)ui_copy(text,"Restoring...",sizeof text);
  else if(q.commit)ui_copy(text,"Saving to USB...",sizeof text);
  else if(q.refused&&!q.pending)ui_copy(text,"Not saved: press OK",sizeof text);   /* the last OK did not save; OK tries again */
  else if(m.drop_sel==100)ui_copy(text,q.pending?"Original (100%) ...":"Original (100%)",sizeof text);
  else snprintf(text,sizeof text,q.pending?"%u%% ...":"%u%%",m.drop_sel);}
 gtk_label_set_text(cast(m.drop[1],gtk_label_get_type()),text);
 gtk_progress_configure(cast(m.drop[2],gtk_progress_get_type()),(float)m.drop_sel,0.0f,100.0f);
 if(m.drop[5])gtk_label_set_text(cast(m.drop[5],gtk_label_get_type()),"Original");
 {int keys=colour_keys();if(m.drop[4]){if(keys)gtk_widget_show(m.drop[4]);else gtk_widget_hide(m.drop[4]);}if(m.drop[5]){if(keys)gtk_widget_show(m.drop[5]);else gtk_widget_hide(m.drop[5]);}}
 gtk_widget_show(m.list);
 return 0;
}
/* A firmware image (apl_dispsrv/png) as a CTK pixmap in the page. */
static Widget pixmap(const char *name,const char *png,int x,int y,int w,int h){
 char path[128];Widget p;
 snprintf(path,sizeof path,PNG_DIR "%s",png);
 p=CTK_pixmap_new(0,path);if(!p)return 0;
 gtk_widget_set_name(p,name);
 gtk_fixed_put(cast(m.fixed,gtk_fixed_get_type()),p,x,y);gtk_widget_set_uposition(p,x,y);gtk_widget_set_usize(p,w,h);
 gtk_widget_show(p);return p;
}
/* A view tab: the native horizontal-tab button style (*_BtnHTabA_18). */
static Widget tab_button(const char *name,const char *text,int x,int w){
 Widget b=CTK_text_button_new(text);if(!b)return 0;
 gtk_widget_set_name(b,name);gtk_fixed_put(cast(m.fixed,gtk_fixed_get_type()),b,x,TAB_Y);
 gtk_widget_set_uposition(b,x,TAB_Y);gtk_widget_set_usize(b,w,TAB_H);gtk_widget_show(b);
 return b;
}
int create_subs_widgets(int y0){
 Widget usb;
 m.counter=label(m.fixed,"ub820_extsub_count_SLBL_A_16",COUNTER_X,10,COUNTER_W,24);
 m.info=label(m.fixed,"ub820_extsub_strip_SLBL_A_16",ROW_X,STRIP_Y,618,STRIP_H);
 m.crumb=label(m.fixed,"ub820_extsub_crumb_SLBL_A_16",ROW_X+UPARROW_W+4,STRIP_Y,618-UPARROW_W-4,STRIP_LINE);
 m.uparrow=pixmap("ub820_extsub_uparrow_SLBL_B_18","icon_chap_left_f.png",ROW_X,STRIP_Y+3,UPARROW_W,15);
 if(!m.crumb)return -1;
 m.footer=label(m.fixed,"ub820_extsub_keys_SLBL_A_16",ROW_X,448,618,24);
 m.check_label=label(m.fixed,"ub820_extsub_check_lbl_SLBL_A_18",CHK_LABEL_X,6,USB_ICON_X-4-CHK_LABEL_X,30);
 m.tab[0]=tab_button("ub820_extsub_tab_all_BtnHTabA_18","All subtitles",TAB_ALL_X,TAB_ALL_W);
 m.tab[1]=tab_button("ub820_extsub_tab_folders_BtnHTabA_18","Folders",TAB_DIR_X,TAB_DIR_W);
 if(!m.counter||!m.info||!m.footer||!m.check_label||!m.tab[0]||!m.tab[1])return -1;
 set_label(m.check_label,"Subtitles");
 gtk_misc_set_alignment(cast(m.counter,gtk_misc_get_type()),1.0f,0.5f);gtk_misc_set_alignment(cast(m.info,gtk_misc_get_type()),0.0f,0.0f);
 {unsigned int i;char name[48];
  for(i=0;i<5;i++){
   Widget f=CTK_fixed_new();if(!f)continue;
   snprintf(name,sizeof name,"ub820_extsub_tabframe_%u_CmnF_18",i);gtk_widget_set_name(f,name);
   gtk_fixed_put(cast(m.fixed,gtk_fixed_get_type()),f,0,0);gtk_widget_show(f);m.tabframe[i]=f;
  }}
 m.check=pixmap("ub820_extsub_check_SLBL_B_18","chkbox_off_fcsoff.png",CHK_X,CHK_Y,24,24);m.check_png="chkbox_off_fcsoff.png";
 usb=pixmap("ub820_extsub_usb_SLBL_B_18","icon_drive_usb.png",USB_ICON_X,14,19,16);(void)usb;
 {void *adj=gtk_adjustment_new(0.0f,0.0f,1.0f,1.0f,1.0f,1.0f);m.scroll=adj?CTK_vscrollbar_new(adj):0;}
 if(m.scroll){gtk_widget_set_name(m.scroll,"ub820_extsub_scroll_ScrA_18");gtk_fixed_put(cast(m.fixed,gtk_fixed_get_type()),m.scroll,SCROLL_X,y0);
  gtk_widget_set_uposition(m.scroll,SCROLL_X,y0);gtk_widget_set_usize(m.scroll,SCROLL_W,(int)VIEW_ROWS*ROW_STRIDE-(ROW_STRIDE-ROW_H));}
 m.sb_total=m.sb_first=0;
 {/* key bar, OPTIONS and overlay: badge + word, red 16, green 136, yellow 294, blue 380 */
  static const char *const badge[4]={"colkey_A.png","colkey_B.png","colkey_C.png","colkey_D.png"};
  static const int bx[4]={ROW_X,136,294,380},tw[4]={76,114,44,104};
  unsigned int i;char name[48];
  for(i=0;i<4;i++){
   snprintf(name,sizeof name,"ub820_extsub_colkey_%u_SLBL_B_18",i);m.keypix[i]=pixmap(name,badge[i],bx[i],450,36,21);
   snprintf(name,sizeof name,"ub820_extsub_keyword_%u_SLBL_A_16",i);m.keytext[i]=label(m.fixed,name,bx[i]+40,448,tw[i],24);
  }}
 return 0;
}
/* A SELECT whose success closes the overlay (OK on a file): its ticket is the one to close on. */
static void send_closing(unsigned int op,const char *path){
 int t=send_request(op,path);
 if(t>0&&m.overlay)m.close_seq=(unsigned)t;
}
static void folder_list(const char *path){m.moved=0;(void)send_request(UB_SUB_Q_LIST,path);}
static void go_up(void){
 char path[UB_PATH_BYTES];
 ui_copy(m.came_from,subs_view.dir,sizeof m.came_from);dir_of(subs_view.dir,path,sizeof path);
 folder_list(path);
}
static void choose_sub(void){
 unsigned int total=sub_rows();const struct ub_item *it;
 if(m.selected>=total)return;
 if(row_type[m.selected]==R_RESCAN){m.moved=0;m.auto_epoch=m.epoch;m.auto_server=m.server;list_open();return;}
 it=&subs_view.items[row_item[m.selected]];
 if(it->kind==UB_KIND_DIR){m.came_from[0]=0;folder_list(it->path);}
 else send_closing(UB_SUB_SELECT,it->path);
}
/* The checkbox, 0, CLEAR, RED: subtitles on or off, the page stays. The viewer's choice is never lost: it toggles
 * the intent as it will be (a queued choice, one not answered yet, a SELECT not admitted yet turns it On, else the
 * controller's published intent: STATUS display_intent, not `enabled`, which follows the engine), and goes out as
 * soon as the On / Off before it was answered (display_flush, every timer tick, page shown or not), the latest
 * choice winning. A RELOAD keeps the current intent. */
void toggle_subs(void){
 struct sub_ticket t;const struct ub_sub_status *s=sub_link_status();unsigned newest=0;
 int select_out=m.sel_id&&sel_stamp&&sub_link_ticket(m.sel_id,&t)&&(t.state==UB_BUS_M_QUEUED||t.state==UB_BUS_M_SENT);
 /* the intent as published now (the link's STATUS, fresher than the page's copy), then each outstanding intent
  * newer than the last */
 int on=s?(s->display_intent<=1u?(int)s->display_intent:!!(s->flags&UB_SUB_F_ENABLED)):
          subs_view.display_intent<=1u?(int)subs_view.display_intent:(int)subs_view.enabled;
 unsigned int want;
 if(select_out&&sel_stamp>newest){on=1;newest=sel_stamp;}
 if(m.display_sent&&sent_stamp>newest){on=m.display_sent_op==UB_SUB_ON;newest=sent_stamp;}
 if(m.display_queued&&queued_stamp>newest){on=m.display_queued==UB_SUB_ON;newest=queued_stamp;}
 want=on?UB_SUB_OFF:UB_SUB_ON;
 if(!on&&!subs_view.current[0]&&!m.sel_id){ui_copy(m.notice,"Choose a subtitle file first",sizeof m.notice);render();return;}
 m.display_queued=want;m.display_tries=0;m.display_server=m.server;m.display_epoch=m.epoch;queued_stamp=++intent_clock;
 display_flush();
 ui_copy(m.notice,want==UB_SUB_OFF?"Subtitles off   OPTION: back to the film":"Subtitles on   OPTION: back to the film",sizeof m.notice);render();
}
/* the queued On / Off, once the one before it was answered (every timer tick, the page shown or not); never to
 * another engine or playback than the one it was chosen for */
void display_flush(void){
 unsigned int op=m.display_queued;int t;
 if(!op||m.display_sent)return;
 if(!sub_link_up()||m.server!=m.display_server||m.epoch!=m.display_epoch){m.display_queued=0;return;}
 if(m.display_tries>=4){m.display_queued=0;ui_copy(m.notice,"Subtitles on/off was not confirmed; press RED again",sizeof m.notice);render();return;}
 t=send_request(op,"");
 if(t<=0)return;   /* not sent: kept for the next tick */
 m.display_queued=0;m.display_sent=(unsigned)t;m.display_sent_op=op;m.display_tries++;sent_stamp=queued_stamp;
}
/* YELLOW: the other view. */
static void toggle_view(void){m.flat_unsupported=0;set_view(m.view==VIEW_ALL?VIEW_FOLDERS:VIEW_ALL);}
/* BLUE: folders above or below the files (Folders view only: the All view has
 * no folders). The focus stays on the same entry. Product: saved on the stick. */
static void toggle_order(void){
 unsigned int total=sub_rows(),i,item=total&&m.selected<total&&row_type[m.selected]==R_ITEM?row_item[m.selected]:UB_MAX_ITEMS;
 if(m.view!=VIEW_FOLDERS)return;
 m.files_first=!m.files_first;
 picker_save(UB_SYS_O_PICKER_FOLDERS);
 total=sub_rows();
 for(i=0;i<total;i++)if(row_type[i]==R_ITEM&&row_item[i]==item){m.selected=i;break;}
 render();
}

/* Keys on any part of the picker. The colour keys arrive over keys.sock
 * (overlay, or a focused OPTIONS page while the key lease shows PAGE). */
static int subs_common_key(unsigned int key){
 switch(key){
 case KEY_BACK:return PK_CLOSE;
 case KEY_CLEAR:case KEY_RED:toggle_subs();return PK_DONE;
 case KEY_GREEN:brightness_begin(0);return PK_DONE;
 case KEY_YELLOW:toggle_view();return PK_DONE;
 case KEY_BLUE:toggle_order();return PK_DONE;
 default:break;
 }
 return key>=0x90?PK_OTHER:PK_DONE;
}
/* The header: tabs and checkbox in a row; Left past the first tab goes back to
 * the OPTIONS column like Left on the list. */
static int header_key(unsigned int key){
 switch(key){
 case KEY_LEFT:if(!m.hsel)return m.overlay?PK_DONE:PK_CLOSE;m.hsel--;render();return PK_DONE;
 case KEY_RIGHT:if(m.hsel<HDR_CHECK)m.hsel++;render();return PK_DONE;
 case KEY_DOWN:m.header=0;render();return PK_DONE;
 case KEY_UP:return PK_DONE;
 case KEY_OK:
  if(m.hsel==HDR_CHECK)toggle_subs();
  else{unsigned int v=m.hsel==HDR_TAB_ALL?VIEW_ALL:VIEW_FOLDERS;m.flat_unsupported=0;if(v!=m.view)set_view(v);else render();}
  return PK_DONE;
 default:return subs_common_key(key);
 }
}
int subs_key(unsigned int key){
 unsigned int total=sub_rows();
 if(m.header)return header_key(key);
 switch(key){
 case KEY_UP:
  /* from the first row into the header, on the shown view's tab */
  if(!m.selected||!total){m.header=1;m.hsel=m.view==VIEW_ALL?HDR_TAB_ALL:HDR_TAB_FOLDERS;render();return PK_DONE;}
  m.moved=1;m.selected--;render();return PK_DONE;
 case KEY_DOWN:m.moved=1;m.selected++;if(m.selected>=total)m.selected=0;render();return PK_DONE;
 case KEY_OK:choose_sub();return PK_DONE;
 case KEY_RIGHT:
  /* never loads a file: enters a folder, or pages down a long list */
  if(m.selected<total&&row_type[m.selected]==R_ITEM&&subs_view.items[row_item[m.selected]].kind==UB_KIND_DIR){choose_sub();return PK_DONE;}
  if(total>VIEW_ROWS){m.moved=1;m.selected=m.selected+VIEW_ROWS-1<total?m.selected+VIEW_ROWS-1:total-1;render();}
  return PK_DONE;
 case KEY_LEFT:
  if(!at_root()){go_up();return PK_DONE;}
  if(m.overlay){m.moved=1;m.selected=m.selected>VIEW_ROWS-1?m.selected-(VIEW_ROWS-1):0;render();return PK_DONE;}
  return PK_CLOSE;
 default:return subs_common_key(key);
 }
}
/* A subtitle engine is running now (Blu-ray playback in apl_meda_bdplay): the link to its controller is
 * up. Without one the page has nothing to act on, so INTERNET does not open it. */
int subs_engine_live(void){return sub_link_up();}
/* 1 only when the link that was up is down: no subtitle engine runs (before the first, nothing is said) */
int subs_engine_gone(void){return sub_link_gone();}
