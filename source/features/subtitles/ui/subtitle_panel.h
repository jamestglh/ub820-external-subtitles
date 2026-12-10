/* OPTIONS > Subtitle Settings (stock page 0xb), with Helper's modules, firmware 1.82 only.
 * Included by hosts/dispsrv/hooks.c, the menu payload's hook entry points (the OPTIONS context
 * offsets and descriptors of hosts/dispsrv/dispsrv_internal.h).
 *
 * With a subtitle file chosen the page has one set of seven rows; External Subtitle On/Off
 * only changes which of them are live (3) or grey (2, drawn insensitive and skipped by
 * ▲▼, 0x194878 takes only 1 and 3), never the set:
 *
 *   row (type)                   no file     file, On    file, Off
 *   Subtitles (0xb)              stock       live        live
 *   External Subtitle (0x5f)     hidden      live        live
 *   Subtitle Configurator (0x7e) hidden      live        grey
 *   Synchronization (0x5d)       stock       live        grey     OK opens the timing window
 *   Character Code (0x5e)        grey        live/grey   live/grey OK opens the encoding chooser
 *   Style, Position, Luminance   stock       grey        stock
 *   Size (0x5c)                  stock       hidden      hidden
 *
 * Character Code is the file's encoding (encoding.c, links.h): live for a text file read
 * from a code page, grey for no file, a .sup or a Unicode file ("-" / "Unicode"); without
 * the core in the build it stays hidden, as stock's own row did with Helper's modules.
 *
 * Pieces (stock apl_dispsrv 1.82):
 *  - the page's row table at 0x2436f0 (.data, binding ub_page_b_table) is rewritten by this
 *    payload itself, on the UI thread where the stock builder runs (sp_table, panel_rows.h):
 *    0b 5f 7e 5d 5e 4f 5a 5b 5c ff, only over the exact stock bytes. Without these hooks
 *    stock hides 0x7e (0x1877c4's default returns 0), so the table alone is harmless;
 *  - 0x1877c4(type, page) is the row state for the builder: ub_hook_row_state answers
 *    for page 0xb only;
 *  - 0x187f18(page) builds the descriptors (0x14 B from ctx + page*300 + 0x764: type,
 *    kind, label, state, next). For a type >= 0x71 it writes kind 0, label 0x309, next -1;
 *    ub_hook_page_builder gives 0x7e the empty text id 0x12b3 (native_text.c answers
 *    "Subtitle Configurator") and clears the state of slots n..14 (▲▼ scans all 15);
 *  - stock never asks the states of page 0xb again while it is open (0x18886c(page,1)
 *    is called for page 2 only), so the payload's timer does: when a row's wanted state
 *    differs, sp_sync() runs stock's own re-ask 0x18886c(0xb, 1) (bound):
 *    it takes every state from ub_hook_row_state, gives a row going 1/2 -> 3 its
 *    sensitivity back (set_state(4) is set_sensitive(0) in this GTK, so state 0 alone
 *    cannot) and rewrites the values; then the live count (+0x644), the focus off a row
 *    that went grey, and 0x188e4c draws (0 hidden, 1/2 state 4, 3 state 0, the focused
 *    row prelight). No rebuild;
 *  - "a file" and External On are the Helper's status only (one engine): a live publisher with a current file whose engine runs or
 *    reads it (`active`, `subtitle_state` PENDING), and its `enabled`. Every way of switching
 *    updates it (OK in External Subtitle's popup reaches bdplay's ESL_Set_DisplayMode,
 *    hooked; RED and the Helper page ask the Helper). The player's own state (its row-state
 *    provider for 0x5f, ctx+0x3394) follows ESL, which never opens a file now: not asked.
 *    No live status: no file, Off;
 *  - 0x191b78 writes Character Code's value (0x12bc "UTF-8" / 0x12bd "ANSI/GB2312" from
 *    ctx+0x3390) for the same four callers, same prologue: ub_hook_code_text answers the file's
 *    encoding in plain words from the core (stock apl_dispsrv 1.82);
 *  - 0x194c90 (the router, already hooked): OK on a live 0x7e, 0x5d or 0x5e closes OPTIONS
 *    the native way (an OPTION press, as the room's entry from the Helper page) and opens
 *    the room, the timing window or the encoding chooser. ◀▶ on page 0xb stock ignores;
 *  - 0x191b14 writes the Synchronization value for the page row (0x188218 ->
 *    0x1930b0) and the stock popups; its four callers give it at least 32 bytes
 *    (0x19278c, 0x192ae8 and 0x194d88 the ctx's 0x400-byte scratch,
 *    0x1930b0 0x2519b8, 100 B): ub_hook_sync_text writes at most 31;
 *  - 0x191bb4 writes External Subtitle's value (text 0xb03 On / 0xb02 Off from
 *    ctx+0x3394) for the same four callers: ub_hook_ext_text answers from the same External
 *    state as the rows, so the page never shows "Off" next to the On rows (on the
 *    player: after RED from the External Subtitles overlay ctx+0x3394 stayed Off until the
 *    page was reopened; after the popup it followed at once). In that popup itself (0x16
 *    current) stock answers: each ▲▼ sets ctx+0x3394 at once and the status follows a round
 *    trip later, so a fast press left the popup on the previous value;
 *  - while a popup is the current page (External Subtitle's, 0x16) stock greys the page's
 *    other rows for it: sp_sync leaves the states alone until the page is current again;
 *  - the Subtitle Configurator row's label is the payload's own (sp_sync sets the row's
 *    button text once per page build, marked done only when the text went in);
 *    native_text.c also answers 0x12b3 through libmulang, so a window built before the
 *    timer's pass is labelled too.
 * Type 0x7e in stock consumers: the builder range-checks it (kind: type-4 < 0x6d, label:
 * < 0x71, next: < 0x41), 0x1945dc / 0x18abe8 / 0x188e4c compare it or use their
 * default; refresh reads no table by it for kind 0. */
#ifndef UB_SUBTITLE_PANEL_H
#define UB_SUBTITLE_PANEL_H

#define SP_PAGE 0xbu
#define SP_SLOTS 15u                 /* smngbr_base_btn_01..15 */
#define SP_PAGE_STRIDE 300u
#define SP_WINDOW_OFF 0x400u         /* ctx + page*4: the page's window */
#define SP_POPUP_EXTERNAL 0x16u     /* External Subtitle's popup, while it is the current page */
#define SP_ON_OFF 0x3394u            /* External Subtitle: 1 On (stock guard 0x192a54) */
#define SP_SYNC_S_OFF 0x338cu        /* the native sync row's seconds (0x191b14) */
#define SP_LABEL_CONFIGURATOR 0x12b3u   /* empty in every language column (native_text.c) */
enum { SP_SUBTITLES=0x0b, SP_STYLE=0x4f, SP_POSITION=0x5a, SP_LUMINANCE=0x5b, SP_SIZE=0x5c,
       SP_SYNC=0x5d, SP_CODE=0x5e, SP_EXTERNAL=0x5f, SP_CONFIGURATOR=0x7e };

#define SP_PAGE_REFRESH 1           /* the binding below exists (a model of the page builds on it) */
unsigned int (*ub_original_row_state)(unsigned int,int,unsigned int,unsigned int);
void (*ub_page_refresh)(int,int);   /* 0x18886c(page, requery): stock's in-place re-ask */
unsigned char *ub_page_b_table;     /* 0x2436f0: page 0xb's row types */
#define SP_PAGE_TABLE 1             /* the binding above exists (a model of the page binds its table) */
unsigned int (*ub_original_page_builder)(int);
void (*ub_original_sync_text)(char *,unsigned int *);
void (*ub_original_ext_text)(char *,unsigned int *);
#define SP_EXT_TEXT 1               /* the External value hook exists (a model of the page binds it) */
void (*ub_original_code_text)(char *,unsigned int *);
#define SP_CODE_TEXT 1              /* the Character Code value hook exists (a model of the page binds it) */
extern const char *gettext_ppro2(unsigned int);   /* libmulang, through the hooked lookup */

/* The rule of the table above. stock: what the player says; file: the Helper has a subtitle
 * file (its engine runs it or reads it); on: External Subtitle is On. */
static unsigned int sp_row_state(unsigned int type,unsigned int stock,int file,int on){
 if(!file)return type==SP_CONFIGURATOR||type==SP_EXTERNAL?0u:stock;
 switch(type){
 case SP_EXTERNAL:return 3u;
 case SP_CONFIGURATOR:case SP_SYNC:return on?3u:2u;
 case SP_STYLE:case SP_POSITION:case SP_LUMINANCE:return on?2u:stock;
 case SP_SIZE:case SP_CODE:return 0u;
 default:return stock;
 }
}
#include "panel_rows.h"
/* One line into the helper's log, as the settings payload does (one write per line). */
static void sp_log(const char *text){
 char line[160];int fd,n=snprintf(line,sizeof line,"ui: %s\n",text);
 if(n<=0||n>=(int)sizeof line)return;
 fd=open(LOG_FILE,O_WRONLY|O_APPEND|O_CLOEXEC);if(fd<0)return;
 if(write(fd,line,(size_t)n)<0){}
 close(fd);
}
/* The row table, once, on the UI thread (the payload's timer), serialised with the builder. */
static void sp_table(void){
 static int done;int rc;
 if(done||!ub_page_b_table)return;
 done=1;rc=panel_rows_apply(ub_page_b_table);
 sp_log(rc>0?"Subtitle Settings rows: Subtitle Configurator and Synchronization added":
        rc==0?"Subtitle Settings rows already set":"Subtitle Settings row table differs from 1.82; left unchanged");
}
static uint32_t sp_labelled;   /* the page window whose Configurator row has the payload's label */
/* The Helper's file and External On from the engine's STATUS (the subtitle link, sub_link.h): 0 no engine linked
 * now: then no file, Off */
static int sp_helper(int *file,int *on){
 const struct ub_sub_status *st=sub_link_status();
 *file=*on=0;
 if(!st)return 0;
 *file=st->current[0]&&((st->flags&UB_SUB_F_ACTIVE)||st->subtitle_state==UB_SUBTITLE_PENDING);
 *on=*file&&(st->flags&UB_SUB_F_ENABLED)!=0;return 1;
}
/* One state for the rows and for External Subtitle's value, from the Helper's status. While
 * sp_sync draws, every hook answers from its one snapshot (sp_ext.frozen). */
static struct { int frozen,value,file; } sp_ext;
static int sp_ext_sample(void *ctx){
 int file,on;(void)ctx;
 (void)sp_helper(&file,&on);
 sp_ext.file=file;sp_ext.value=on;
 return sp_ext.value;
}
static int sp_on(void *ctx){return sp_ext.frozen?sp_ext.value:sp_ext_sample(ctx);}
static int sp_file(void *ctx){if(!sp_ext.frozen)(void)sp_ext_sample(ctx);return sp_ext.file;}
static int sp_ext_rendered=-1;   /* the External value last handed to the page (-1: none to track) */
unsigned int ub_hook_row_state(unsigned int type,int page,unsigned int a,unsigned int b){
 unsigned int stock=ub_original_row_state?ub_original_row_state(type,page,a,b):0u;
 void *ctx=ub_get_ctx?ub_get_ctx(0x27):0;
 if(page!=(int)SP_PAGE||!ctx)return stock;
 if(type==SP_CODE){unsigned int c=enc_row_state(sp_file(ctx));return c?c:sp_row_state(type,stock,sp_file(ctx),sp_on(ctx));}
 return sp_row_state(type,stock,sp_file(ctx),sp_on(ctx));
}
static struct descriptor *sp_rows(void *ctx){return (struct descriptor *)((char *)ctx+SP_PAGE*SP_PAGE_STRIDE+ROW_OFF);}
unsigned int ub_hook_page_builder(int page){
 unsigned int n=ub_original_page_builder?ub_original_page_builder(page):0u,i;
 void *ctx=ub_get_ctx?ub_get_ctx(0x27):0;
 if(page!=(int)SP_PAGE||!ctx)return n;
 sp_labelled=0;   /* a new build: its window gets the label again */
 {struct descriptor *r=sp_rows(ctx);
  for(i=0;i<SP_SLOTS;i++){
   if(i>=n){r[i].state=0;continue;}
   if(r[i].id==SP_CONFIGURATOR){r[i].type=0;r[i].label=SP_LABEL_CONFIGURATOR;r[i].child=-1;}
  }}
 return n;
}
/* The Subtitle Configurator row's label: the payload's own text on its button. 1 when it went
 * in (or there is no such row). */
static int sp_label(void *ctx,const struct descriptor *r,unsigned int n){
 Widget win=(Widget)(uintptr_t)*field(ctx,SP_WINDOW_OFF+SP_PAGE*4u);unsigned int i;
 if(!win||!ub_lookup)return 0;
 for(i=0;i<n;i++)if(r[i].id==SP_CONFIGURATOR){
  char name[32];Widget b;
  snprintf(name,sizeof name,"smngbr_base_btn_%02u",i+1);   /* 0x243350 */
  b=ub_lookup(win,name);
  if(!b)return 0;
  CTK_button_set_text(cast(b,CTK_button_get_type()),"Subtitle Configurator");
 }
 return 1;
}
/* The live rows' states again (the payload's timer, while page 0xb is open): only 2 <-> 3
 * changes, the rows themselves are the builder's. 1 when something was redrawn. */
static int sp_sync(void){
 void *ctx=ub_get_ctx?ub_get_ctx(0x27):0;struct descriptor *r;unsigned int n,i,live=0,sel,changed=0;
 if(!ctx||!*field(ctx,SP_WINDOW_OFF+SP_PAGE*4u)){sp_labelled=0;return 0;}
 if(!ub_original_row_state||!ub_page_refresh)return 0;
 if(*field(ctx,PAGE_OFF)!=SP_PAGE)return 0;   /* a popup is current: stock greys the page for it */
 n=*field(ctx,COUNT_OFF+SP_PAGE*4u);if(n>SP_SLOTS)return 0;
 r=sp_rows(ctx);
 sp_ext.frozen=0;(void)sp_ext_sample(ctx);sp_ext.frozen=1;   /* one External state for this pass */
 if(*field(ctx,SP_WINDOW_OFF+SP_PAGE*4u)!=sp_labelled&&sp_label(ctx,r,n))sp_labelled=*field(ctx,SP_WINDOW_OFF+SP_PAGE*4u);   /* once per page build */
 for(i=0;i<n&&!changed;i++){
  unsigned int now=r[i].state,want;
  if(now!=2u&&now!=3u)continue;
  want=ub_hook_row_state(r[i].id,(int)SP_PAGE,0,0);
  changed=(want==2u||want==3u)&&want!=now;
 }
 /* the rows agree and External Subtitle shows this state's value (or has no row): nothing to
  * redraw. A value drawn apart from the rows (stock's own redraw, a status published between
  * its two reads) is caught here. */
 if(!changed&&(sp_ext_rendered<0||sp_ext_rendered==sp_ext.value)){sp_ext.frozen=0;return 0;}
 sp_ext_rendered=-1;   /* the re-ask sets it again if the page has the row */
 ub_page_refresh((int)SP_PAGE,1);   /* states from the hook, sensitivity back for 2 -> 3, values */
 for(i=0;i<n;i++)if(r[i].state==1u||r[i].state==3u)live++;
 *field(ctx,ENABLED_OFF+SP_PAGE*4u)=live;
 /* the focus never stays on a grey row: the next live one below, else above */
 sel=*field(ctx,SELECT_OFF+SP_PAGE*4u);
 if(sel<n&&r[sel].state==2u){
  unsigned int k;
  for(k=1;k<n;k++){
   if(sel+k<n&&(r[sel+k].state|2u)==3u){sel+=k;break;}
   if(sel>=k&&(r[sel-k].state|2u)==3u){sel-=k;break;}
  }
  *field(ctx,SELECT_OFF+SP_PAGE*4u)=sel;
 }
 ub_hook_refresh();
 sp_ext.frozen=0;
 return 1;
}
/* The focused row of page 0xb when it is the open page and that row is live; else 0. */
static unsigned int sp_focused(void *ctx){
 unsigned int sel,n;struct descriptor *r;
 if(!ctx||*field(ctx,PAGE_OFF)!=SP_PAGE)return 0;
 sel=*field(ctx,SELECT_OFF+SP_PAGE*4u);n=*field(ctx,COUNT_OFF+SP_PAGE*4u);
 if(sel>=n||n>SP_SLOTS)return 0;
 r=sp_rows(ctx);
 return r[sel].state==3u||r[sel].state==1u?r[sel].id:0u;
}
/* OK on Subtitle Configurator or Synchronization: OPTIONS closes as on OPTION (stock is
 * handed that press), then the room or the timing window opens over the picture. -1: not
 * ours, the stock router goes on. */
static int sp_key(unsigned int key){
 void *ctx=ub_get_ctx?ub_get_ctx(0x27):0;unsigned int type;uint32_t *slot;int rc;
 if(key!=KEY_OK||!ctx)return -1;
 type=sp_focused(ctx);
 if(type!=SP_CONFIGURATOR&&type!=SP_SYNC&&type!=SP_CODE)return -1;
 slot=event_key_slot();
 if(!slot||!ub_original_key_router)return 0;   /* the page stays as it is */
 *slot=KEY_EXIT;rc=ub_original_key_router();
 if(type==SP_CONFIGURATOR)room_open(0);else if(type==SP_CODE)open_encoding(2);else open_timing();
 return rc;
}
/* External Subtitle's value: On / Off (texts 0xb03 / 0xb02, as stock) from the same External
 * state as the rows (sp_on); in its own popup stock's (the player's field leads the status). */
void ub_hook_ext_text(char *out,unsigned int *kind){
 void *ctx=ub_get_ctx?ub_get_ctx(0x27):0;const char *t;int on;
 if(!out)return;
 if(ctx&&*field(ctx,PAGE_OFF)!=SP_POPUP_EXTERNAL&&(t=gettext_ppro2((on=sp_on(ctx))!=0?0xb03u:0xb02u))!=0&&strlen(t)<32){
  memcpy(out,t,strlen(t)+1);if(kind)*kind=1;sp_ext_rendered=on;return;
 }
 sp_ext_rendered=-1;
 if(ub_original_ext_text)ub_original_ext_text(out,kind);
}
/* Character Code's value: the file's encoding in plain words from the core ("Auto", "Western
 * (Windows)", "Unicode", "-"); without the core in the build stock's own. */
void ub_hook_code_text(char *out,unsigned int *kind){
 void *ctx=ub_get_ctx?ub_get_ctx(0x27):0;const char *t=ctx?enc_row_value(sp_file(ctx)):0;
 if(!out)return;
 if(t&&strlen(t)<32){memcpy(out,t,strlen(t)+1);if(kind)*kind=1;return;}
 if(ub_original_code_text)ub_original_code_text(out,kind);
}
/* The Synchronization row's value: what applies, in ms ("Earlier (+1.25 s)"): the core's D, or
 * without a core in the build the player's own seconds; "..." while a linked core is not
 * answering. */
void ub_hook_sync_text(char *out,unsigned int *kind){
 int ms,known;unsigned int caps;
 if(!out)return;
 known=timing_value(&ms,&caps);
 if(known){char b[32];if(known>0)timing_format(ms,b,sizeof b);else ui_copy(b,"...",sizeof b);memcpy(out,b,strlen(b)+1);if(kind)*kind=1;return;}
 if(ub_original_sync_text)ub_original_sync_text(out,kind);
}
#endif
