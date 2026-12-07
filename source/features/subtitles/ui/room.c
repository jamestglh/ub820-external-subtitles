/* Subtitle Configurator: the room. Runs on apl_dispsrv's UI thread
 * with the Helper pages' mechanisms: an overlay-class window (CTK layer 3), a modal of the
 * overlay manager (every key through keys.sock while the key lease shows it; apl_mgr lets
 * playback keys reach the film), the payload's 100 ms timer.
 *
 * The room holds only the control panel. The subtitle the user is styling is drawn on the
 * video plane (DAVEX layer 0) by the engine that owns that canvas: the room describes the
 * picture in a ROOM_PREVIEW on bdplay.sock (sub_link.h; its look a blob of this process) and
 * that engine draws it (libubsubtext, the TEXT path in apl_meda_bdplay); ROOM_STOP, or this
 * process's connection ending, ends it. The panel docks away from the subtitle (top, or
 * bottom when the subtitle is anchored at the top), so nothing covers what is styled.
 *
 * Model: the look is subtitle_style.cfg, edited with libubsubtext's own rules
 * (room_model.h); Classic's size and height are the external_subtitles options
 * font_percent and position. Changes are shown at once (the preview), and saved by engage's
 * style owner (STYLE_SAVE on engage.sock, features/subtitles/model/style_wire.h) 2 s after the
 * last one and on closing; the look and Your style come from the STYLE topic as blobs, and
 * what became of a save from that topic's component records.
 *
 * Without an engine that draws styles (ROOM_ENGINE without its canvas) the room offers Classic and
 * its size and height only, with one line saying so (mockup 31).
 *
 * Panel geometry is in CTK's logical 960x540 (the HD skin doubles it): a black panel 880
 * wide at (40,16); Looks is compact (192, 214 with a notice line), Adjust and Details and
 * any tab with a list open are 312 high, so lists stay inside the panel above the key bar.
 * A CTK window keeps the size it was realised with, so a new height rebuilds the panel;
 * the room's state lives apart from its widgets. */
#include <stddef.h>
#include <stdint.h>
#include <signal.h>
#include "platform/ui/ctk.h"
#include "platform/ui/page.h"
#include "platform/ui/slot.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "platform/os/payload_time.h"
#include "features/subtitles/ui/views.h"
#include "features/subtitles/model/room_model.h"
#include "generated/ui/room_png.h"
#include "platform/bus/blob.h"
#include "platform/bus/ops.h"
#include "features/subtitles/model/style_wire.h"

#define RO_X 40
#define RO_Y 16
#define RO_W 880
#define RO_H_FULL 312
#define RO_H_LOOKS 192
#define RO_NOTICE_H 22
#define RO_FOOT_H 30
#define RO_BODY_Y 48
#define RO_ROW 34
#define RO_ROW_H 30
#define RO_TILES 8              /* seven looks and Your style */
#define RO_YOURS 7
#define RO_TILE_W 100
#define RO_TILE_H 75
#define RO_TILE_PITCH 106
#define RO_TILE_Y 4
#define RO_DET_ROWS 6
#define RO_ADJ_ROWS 6
#define RO_BOX_X 236            /* Adjust value boxes */
#define RO_BOX_W 340
#define RO_DBOX_X 530           /* Details value boxes */
#define RO_DBOX_W 262
#define RO_BAR_W_ADJ 236
#define RO_BAR_W_DET 160
#define RO_PNG "/tmp/ub820_room_"           /* CTK adds _HD for the HD skin */
#define RO_STEP_PX 9            /* one Height step: the player's own position step at 1080 lines */
#define RO_CLASSIC_FP 122       /* Classic's own size (font_percent) */
#define RO_CLASSIC_POS (-8)     /* Classic's own height (position), Helper's default */
#define RO_QUIET_MS 2000u       /* save 2 s after the last change */
#define KEY_INFO 0x125u
#define KEY_DIGIT1 0x10u
#define KEY_DIGIT0 0x19u
#define RO_PNG_DIR "/usr/dtvrec/pixmaps/apl_dispsrv/png/"

enum { RT_LOOKS, RT_ADJUST, RT_DETAILS, RT_TABS };
enum { RF_HEADER, RF_BODY, RF_GROUPS };
enum { RH_TAB0, RH_TAB1, RH_TAB2, RH_SCOPE };
enum { OUT_NONE, OUT_SDR, OUT_HDR, OUT_DV };
enum { RP_NONE, RP_FONT, RP_COLOUR, RP_SCOPE, RP_TOOLS, RP_CONFIRM, RP_HUD, RP_MOVE };
enum { RA_FONT, RA_SIZE, RA_BRIGHT, RA_EDGE, RA_COLOUR, RA_HEIGHT };
enum { RC_GROUP, RC_CLASSIC };   /* what the confirmation is for */

static const char *const ro_group_name[RG_N]={"Text","Outline","Shadow","Box","Layout","Advanced"};
/* The palette (Mid grey and Warm gold instead of neon green and pink). */
static const struct { uint32_t rgb; const char *name; } ro_colours[12]={
 {0xFFFFFF,"White"},{0xF2EEE0,"Warm white"},{0xD9D9D9,"Light grey"},{0xB0B0B0,"Mid grey"},{0xFFE14D,"Yellow"},{0xFFF3A8,"Pale yellow"},
 {0xFFB84D,"Amber"},{0xD4B44C,"Warm gold"},{0x9FE6FF,"Ice blue"},{0x000000,"Black"},{0x202020,"Dark grey"},{0x1E3A8A,"Navy"}};
static const char *const ro_plates[]={"Film","Night city","Snow","Forest","Black","Mid grey","White","Red","Yellow","Blue","Test pattern"};
#define RO_PLATES 11u
_Static_assert(RO_PLATES==UB_SUB_ROOM_PLATES,"the plates ROOM_PREVIEW names (their order is TEXT's)");
static const char *const ro_frames[]={"16:9","1.85:1","2.39:1","4:3"};
_Static_assert(sizeof ro_frames/sizeof *ro_frames==UB_SUB_ROOM_FRAMES,"the picture shapes ROOM_PREVIEW names");
static const char *const ro_samples[]={"Two lines","One line","Three lines","Italic","The film's line"};
_Static_assert(sizeof ro_samples/sizeof *ro_samples==UB_SUB_ROOM_SAMPLES,"the samples ROOM_PREVIEW names (the last the film's)");
static const char *const ro_scope_name[RM_SCOPES]={"All screens","SDR only","HDR only","Dolby Vision only"};
static const char *const ro_scope_short[RM_SCOPES]={"All screens","SDR","HDR","Dolby Vision"};
/* Edge: one choice that sets several keys. */
static const char *const ro_edges[]={"None","Classic edge","Smooth edge","Edge and shadow","Soft shadow","Box per line","Box, one block"};
#define RO_EDGES 7u
/* The player's fonts (ub_subtext_looks.h) and, from the font index, the stick's. */
#define RO_FONT_ENTRY(family,file,name) {family,name,file},
/* all four cover every Polish letter (checked in the firmware 1.82 files' cmap) */
static const struct { const char *family,*name,*file; } ro_rom_fonts[UB_ST_ROM_FONTS]={UB_ST_ROM_FONT_LIST(RO_FONT_ENTRY)};
#undef RO_FONT_ENTRY
/* the fonts that come with Helper (pinned in ub_subtext_looks.h; all cover Polish) */
#define RO_BUNDLED_ENTRY(family,file,name,sha) {family,name,file},
static const struct { const char *family,*name,*file; } ro_bundled_fonts[UB_ST_BUNDLED_FONTS]={UB_ST_BUNDLED_FONT_LIST(RO_BUNDLED_ENTRY)};
#undef RO_BUNDLED_ENTRY
#define RO_FIRST_USER (UB_ST_ROM_FONTS+UB_ST_BUNDLED_FONTS)
#define RO_USER_FONTS 16u
struct ro_font { char family[RM_FAMILY_MAX],name[64],file[64],reason[64]; unsigned char ok,polish; };

/* Every widget of the room, cleared as one when the panel goes. */
struct ro_widgets {
 Widget win,fixed,title,tabw[3],tabf[3],tabframe[5],scope_btn,out_pix,out_lbl,usb_pix,body[RT_TABS],foot,notice_w;
 Widget tile[RO_TILES],tile_focus[RO_TILES],tile_digit[RO_TILES],tile_cap[RO_TILES];
 Widget adj_name[RO_ADJ_ROWS],adj_box[RO_ADJ_ROWS],adj_boxl[RO_ADJ_ROWS],adj_bar[RO_ADJ_ROWS],adj_barv[RO_ADJ_ROWS],adj_la[RO_ADJ_ROWS],adj_ra[RO_ADJ_ROWS],adj_sw[RO_ADJ_ROWS];
 Widget card_tile,card_text;
 Widget grp_btn[RG_N],grp_frame[4],det_name[RO_DET_ROWS],det_box[RO_DET_ROWS],det_boxl[RO_DET_ROWS],det_bar[RO_DET_ROWS],det_barv[RO_DET_ROWS],det_chk[RO_DET_ROWS],det_sw[RO_DET_ROWS],det_mark[RO_DET_ROWS],det_la[RO_DET_ROWS],det_ra[RO_DET_ROWS],det_scroll,det_info;
 Widget keypix[4],keytext[4],retpix,rettext,zeropix,zerotext,optpix,opttext;
 Widget pop,pop_fixed,pw[48];
};
static struct rs {
 int open,built_h,dock_bottom,clean,compare,mixer,film,engine,pgs,output,usb;
 unsigned tab,focus,hsel,look_focus,adj_sel,grp,det_sel,det_first,scope,plate,frame,sample;
 unsigned popup,pop_sel,confirm_kind,mix_sel;
 /* GREEN and Height's move mode edit what they found when they opened, also when the
  * output profile changes meanwhile: RETURN restores exactly that */
 unsigned hud_scope;int hud_had;int32_t hud_value;
 unsigned move_scope;int move_classic,move_had,move_pos;int32_t move_value;
 unsigned colour_key;              /* the colour list edits this key */
 int mix[3];
 char notice[128];
 struct ro_font fonts[RO_USER_FONTS];unsigned user_fonts;int font_index;
 unsigned bundled;                 /* bit i: the i-th Helper font is in place (the helper copied and checked it) */
 unsigned compare_wait;            /* Compare met a look being published: drawn again on the next tick */
 struct ro_widgets w;
 uint32_t preview_conn;      /* the link's connection the last preview went over (another: sent again) */
 int render_failed;          /* the last render could not build the panel */
 int opening;                /* room_opened runs: a failed render is its own failure, not a close */
 uint32_t gen;              /* its generation in the modal slot */
} rs;
/* The look and its saving: kept while the room is closed, so a room opened again starts from
 * what it last had (an edit not yet confirmed included), and a save the helper has not
 * answered is finished from the timer. One request is in flight at a time; what changes
 * meanwhile goes in the next one, made against what the helper confirmed. */
static struct ro_model {
 int loaded;                       /* read from the helper's files once */
 struct rm_doc doc;                /* the look being edited */
 int doc_locked;                   /* the saved look could not be read: it is never overwritten */
 int have_yours;                   /* Your style exists (file or the look's own changes) */
 struct rm_doc yours;int yours_valid;  /* Your style as last set aside (newer than the file until saved) */
 int font_percent,position;        /* Classic's size and height */
 uint32_t look_hash;               /* the look as the helper last confirmed it (or as read) */
 int saved_fp,saved_pos;           /* Classic's values as the helper last confirmed them */
 uint32_t look_error;              /* the look of this hash could not be written (too large): not retried */
 unsigned generation;uint32_t gen_ep;   /* the STYLE topic (generation, epoch) last read */
 /* The draft's base: the (epoch, generation) of the snapshot whose look the room read and adopted as its merge base
  * (a load, a rebase, an unlock), never a DONE's; sent only with its own epoch, else 0. */
 unsigned base;uint32_t base_ep;
 int hold;                         /* a rebase met a key the draft and the published look both changed: the base
                                    * stays older (the stick's bytes are kept as before) until the look's next DONE, a
                                    * clean load, an unlock or a new epoch */
 int need;uint32_t need_ep,need_gen;   /* after a look DONE{need_gen}: no request before its topic */
 unsigned unsaved;uint32_t ugen[2];    /* the re-send: parts engage admitted (DONE{ugen}) that its topic has not shown SAVED yet:
                                        * the room's own work, sent again to a new engage */
 int resend_whole;                 /* the re-send: the look goes to a new engage: the next rebase keeps the draft whole */
 int waiting;                      /* the request in flight had no answer in time (UNKNOWN): still waiting */
 int lock_wait;                    /* doc_locked because the look could not be read yet (not a refusal) */
 int dirty,dirty_yours;            /* changed since the last request */
 unsigned retry;                   /* parts whose outcome is unknown: sent again as they are now */
 int refused;                      /* engage refused the last request for good: the draft is kept and not
                                    * sent again until it changes (or another engage starts) */
 uint32_t edits,sent_edits;        /* the draft's edit count, and at the request's send */
 uint32_t sent_epoch,stale_epoch;  /* the request's epoch; a STALE refusal's: resent only on a newer one */
 uint64_t changed_ms;
 /* the request in flight */
 unsigned wait,what;uint32_t ticket;   /* STYLE_SAVE in flight: its client ticket and parts */
 struct ub_bus_blob_ref sent_look,sent_yours;   /* its blobs, dropped when the ticket is final */
 uint32_t saved_gen;unsigned saved_what;  /* the newest save engage admitted: its generation and parts */
 int sent_fp,sent_pos;uint32_t sent_hash;
 unsigned known_gen;uint32_t known_ep;   /* the published (generation, epoch) the room has merged (ro_rebase) */
} ro_m;
static struct rm_doc ro_scratch;      /* the saved look, the preview, a check: one at a time */
static char ro_text[RM_DOC_BYTES+1024];
static struct rm_doc ro_undo;          /* the look as GREEN / Height found it */
/* The rebase (TEXT's GREEN, or another save, published while the room has a draft): the
 * published look the draft started from, as written, the look of the request in flight, and
 * the published look now. */
static char ro_base_text[RM_DOC_BYTES+1024],ro_sent_text[RM_DOC_BYTES+1024];
static uint32_t ro_base_n,ro_sent_n,ro_text_n;   /* ro_text_n: the bytes ro_load_doc read */
static int ro_base_ok,ro_sent_ok;                 /* an empty look is a valid base */
/* the re-send: the published look the admitted-but-unsaved look was made from (pre), and the request in flight's candidate */
static char ro_pre_text[RM_DOC_BYTES+1024],ro_cand_text[RM_DOC_BYTES+1024];
static uint32_t ro_pre_n,ro_cand_n;
static int ro_pre_ok,ro_cand_ok;
static int ro_text_absent;                        /* ro_load_doc: the file does not exist */
static int ro_sent_unknown;                       /* the request with ro_sent_text had no answer */
static struct rm_doc ro_pub;
static int ro_undo_dirty;

/* ---- arithmetic without division (no __aeabi_*div in the player) ---------------------- */
/* round(a / b) for b > 0 */
static int ro_div(int a,int b){
 unsigned ua=(unsigned)(a<0?-a:a)+((unsigned)b>>1),q=0,r=0;int i;
 for(i=31;i>=0;i--){r=r<<1|(ua>>i&1u);if(r>=(unsigned)b){r-=(unsigned)b;q|=1u<<i;}}
 return a<0?-(int)q:(int)q;
}

/* ---- the look: scopes, profiles, what the room shows ------------------------------ */
static unsigned ro_edit_scope(void){return RM_SCOPE_BASE+rs.scope;}
/* The profile the preview resolves: the edited scope, or what the player outputs now. */
static unsigned ro_preview_scope(void){
 if(rs.scope)return RM_SCOPE_BASE+rs.scope;
 return rs.output==OUT_HDR?RM_SCOPE_HDR:rs.output==OUT_DV?RM_SCOPE_DV:RM_SCOPE_SDR;
}
/* Brightness, in Adjust and on GREEN alike, is "the brightness of what you watch": the
 * edited scope, or with All screens the profile the player outputs now ([style] for SDR). */
static unsigned ro_bright_scope(void){
 if(rs.scope)return RM_SCOPE_BASE+rs.scope;
 return rs.output==OUT_HDR?RM_SCOPE_HDR:rs.output==OUT_DV?RM_SCOPE_DV:RM_SCOPE_BASE;
}
static int32_t ro_get(unsigned scope,unsigned k){return rm_get(&ro_m.doc,scope,k,0,0);}
static int ro_look(void){int l=rm_look_find(ro_m.doc.preset);return l<0?0:l;}
/* Your style: the look has changes of its own (brightness is tuning, not a look). */
static int ro_custom(void){unsigned s;for(s=RM_SCOPE_BASE;s<=RM_SCOPE_DV;s++)if(rm_own_keys(&ro_m.doc,s,RMK_BRIGHTNESS))return 1;return 0;}
static unsigned ro_applied(void){return ro_custom()?RO_YOURS:(unsigned)ro_look();}
static unsigned ro_changes(void){unsigned s,n=0;for(s=RM_SCOPE_BASE;s<=RM_SCOPE_DV;s++)n+=rm_own_keys(&ro_m.doc,s,RMK_BRIGHTNESS);return n+(ro_m.font_percent!=RO_CLASSIC_FP)+(ro_m.position!=RO_CLASSIC_POS);}
/* Styles can be shown and saved: an engine draws them and the saved look was readable. */
static int ro_styles(void){return rs.engine&&!ro_m.doc_locked;}
/* Classic's size and height are the player's (font_percent, position): for a look at the
 * native size / place, and for everything while no engine draws styles (the saved look is
 * then never changed). Size and Height read and write the scope being edited. */
static int ro_native_size(unsigned scope){return !ro_styles()||ro_get(scope,RMK_SIZE_MODE)==0;}
static int ro_classic_place(unsigned scope){return !ro_styles()||rm_classic_place(&ro_m.doc,scope);}
static int ro_anchor_top_in(unsigned scope){return ro_get(scope,RMK_ANCHOR)>=7;}
static int ro_anchor_top(void){return ro_anchor_top_in(ro_preview_scope());}   /* the picture: docking */
/* A change Classic cannot draw: the look keeps its place, the player's rasterizer gives
 * way to the styled one (the library draws it; Classic stays bit-exact only untouched). */
static void ro_to_styled_in(struct rm_doc *d,unsigned scope){
 if(rm_get(d,scope,RMK_BACKEND,0,0)==3)rm_set_text(d,scope,RMK_BACKEND,"ft213");
 if(rm_get(d,scope,RMK_AA,0,0)==0)rm_set_text(d,scope,RMK_AA,"full");
 if(rm_get(d,scope,RMK_ALPHA,0,0)==0)rm_set_text(d,scope,RMK_ALPHA,"straight");
}
static void ro_to_styled(unsigned scope){ro_to_styled_in(&ro_m.doc,scope);}
static void ro_changed(void){uint64_t now;ro_m.dirty=1;ro_m.refused=0;ro_m.edits++;if(!ub_payload_now_ms(&now))ro_m.changed_ms=now;}
/* One edit, the same for the focused preview and for OK: a font (a real bold face is bold;
 * any font but Classic's is drawn by the styled path) and a colour (only the text colour is
 * one Classic draws). 0 changed. */
static int ro_apply_font(struct rm_doc *d,unsigned scope,const char *family){
 if(rm_set_text(d,scope,RMK_FAMILY,family))return -1;
 rm_set_value(d,scope,RMK_WEIGHT,!strcmp(family,"rom:F015T-Bold")?700:400,0);
 if(strcmp(family,RM_CLASSIC_FAMILY))ro_to_styled_in(d,scope);
 /* Helper's and the stick's fonts are registered only with the styled rasterizer */
 if(strncmp(family,"rom:",4)&&rm_get(d,scope,RMK_BACKEND,0,0)!=2)rm_set_text(d,scope,RMK_BACKEND,"ft213");
 return 0;
}
static int ro_apply_colour(struct rm_doc *d,unsigned scope,unsigned key,uint32_t rgb){
 if(rm_set_value(d,scope,key,(int32_t)(rgb&0xFFFFFFu),0))return -1;
 if(key!=RMK_TEXT_COLOR)ro_to_styled_in(d,scope);
 return 0;
}

/* ---- friendly values (the Details tab; the raw text is on the cfg line) ---------------- */
static const char *ro_colour_name(uint32_t rgb,char *b,size_t cap){
 unsigned i;for(i=0;i<12;i++)if(ro_colours[i].rgb==rgb)return ro_colours[i].name;
 snprintf(b,cap,"#%06X",(unsigned)rgb);return b;
}
static int ro_colour_index(uint32_t rgb){unsigned i;for(i=0;i<12;i++)if(ro_colours[i].rgb==rgb)return (int)i;return -1;}
/* The font list: the player's (0..), Helper's (UB_ST_ROM_FONTS..), the stick's (RO_FIRST_USER..). */
static unsigned ro_font_count(void){return RO_FIRST_USER+rs.user_fonts;}
static int ro_font_ok(unsigned i){
 if(i<UB_ST_ROM_FONTS)return 1;
 if(i<RO_FIRST_USER)return (int)(rs.bundled>>(i-UB_ST_ROM_FONTS)&1u);
 return i-RO_FIRST_USER<rs.user_fonts&&rs.fonts[i-RO_FIRST_USER].ok;
}
static const char *ro_font_family(unsigned i){
 return i<UB_ST_ROM_FONTS?ro_rom_fonts[i].family:i<RO_FIRST_USER?ro_bundled_fonts[i-UB_ST_ROM_FONTS].family:rs.fonts[i-RO_FIRST_USER].family;
}
static const char *ro_font_name(const char *family){
 unsigned i;
 for(i=0;i<UB_ST_ROM_FONTS;i++)if(!strcmp(ro_rom_fonts[i].family,family))return ro_rom_fonts[i].name;
 for(i=0;i<UB_ST_BUNDLED_FONTS;i++)if(!strcmp(ro_bundled_fonts[i].family,family))return ro_bundled_fonts[i].name;
 for(i=0;i<rs.user_fonts;i++)if(!strcmp(rs.fonts[i].family,family))return rs.fonts[i].name;
 {const char *c=strchr(family,':');return c&&c[1]?c+1:family;}   /* a family this version does not know: its name, never the prefix */
}
/* q6 pixels as words: "2.5 px" */
static const char *ro_px(int32_t q,char *b,size_t cap){char t[24];rm_format_q6(q,t,sizeof t);snprintf(b,cap,"%s px",t);return b;}
/* a signed offset with its direction: "3 px right", "None (0)" */
static const char *ro_signed(int32_t q,const char *pos,const char *neg,char *b,size_t cap){
 char t[24];
 if(!q)return "None (0)";
 rm_format_q6(q<0?-q:q,t,sizeof t);snprintf(b,cap,"%s px %s",t,q>0?pos:neg);return b;
}
static const char *ro_friendly(unsigned k,int32_t v,const char *fam,char *b,size_t cap){
 static const char *const words[][2]={
  {"native","Player"},{"fixed","Fixed"},{"classic4","Classic 1 px"},{"edt","Smooth"},{"stroker","Stroke"},{"line","Per line"},{"block","One block"},
  {"native-classic","Player's place (Classic)"},{"canvas","Free"},{"left","Left"},{"center","Centre"},{"right","Right"},{"balanced","Balanced"},{"greedy","Fill the line"},
  {"classic16","Classic (16 steps)"},{"full","Full"},{"classic_binary","Classic (hard)"},{"straight","Soft"},{"auto_classic","Player's for Classic"},{"auto","Automatic"},
  {"ft213","FreeType 2.13"},{"fw2311","Player's FreeType"},{"light","Light"},{"none","None"},{"styled","Shown"},{"strip","Ignored"},{"stack","Stacked"},{"off","Off"},{"on","On"},{"oblique","Oblique"}};
 static const char *const anchors[10]={"","Bottom left","Bottom centre","Bottom right","Middle left","Middle","Middle right","Top left","Top centre","Top right"};
 const struct rm_key *K=&rm_keys[k];char raw[64];unsigned i;
 switch(K->kind){
 case RK_FAMILY:return ro_font_name(fam);
 case RK_COLOR:return ro_colour_name((uint32_t)v,b,cap);
 case RK_BRIGHT:if(v<0)return "Player's level";snprintf(b,cap,"%d%%",(int)v);return b;
 case RK_PX:
  if(k==18)return ro_signed(v,"right","left",b,cap);
  if(k==19)return ro_signed(v,"down","up",b,cap);
  if(k==35)return ro_signed(v,"wider","tighter",b,cap);
  return ro_px(v,b,cap);
 case RK_LEN:
  if(v&1){int whole=0,r=v>>1;while(r>=10){r-=10;whole++;}snprintf(b,cap,"%d.%d%% of the width",whole,r);return b;}
  return ro_px(v>>1,b,cap);
 case RK_INT:if(k==RMK_ANCHOR&&v>=1&&v<=9)return anchors[v];snprintf(b,cap,"%d",(int)v);return b;
 case RK_PCT:snprintf(b,cap,"%d%%",(int)v);return b;
 default:break;
 }
 rm_value_format(k,v,fam,raw,sizeof raw);
 if(!strcmp(raw,"native")&&(k==37||k==43||k==44||k==42))return k==42?"Player's":"As the player";
 for(i=0;i<sizeof words/sizeof *words;i++)if(!strcmp(words[i][0],raw))return words[i][1];
 snprintf(b,cap,"%s",raw);return b;
}

/* ---- Height and Size: Classic's knobs or the look's keys ----------------------------- */
/* Height in steps from the look's own place (+ is higher): Classic's position, or the
 * margin from the bottom (top when anchored there) in 9 px steps. */
static int ro_height_in(unsigned es,int classic){
 if(classic)return ro_m.position-RO_CLASSIC_POS;
 {struct rm_vals lv;rm_look_vals(ro_look(),&lv);
  return ro_div((ro_get(es,RMK_MARGIN_V)>>1)-(lv.v[RMK_MARGIN_V]>>1),RM_PX(RO_STEP_PX))*(ro_anchor_top_in(es)?-1:1);}
}
/* The last line's top on the 1080-line screen, for "in the black bar". */
static int ro_in_black_bar_in(unsigned es,int classic){
 int top,bottom=rs.frame==1?1059:rs.frame==2?942:1080;
 if(ro_anchor_top_in(es))return 0;
 if(classic)top=903-RO_STEP_PX*(ro_m.position-RO_CLASSIC_POS)-46;
 else{int32_t mv=ro_get(es,RMK_MARGIN_V);int px=(mv&1)?0:(mv>>1)>>6;top=1080-px-46;}
 return top>bottom;
}
/* The owner's style: "+0", "+2", "-12" (and where it lands, when that is a black bar). */
static const char *ro_height_text_in(char *b,size_t cap,unsigned es,int classic){
 snprintf(b,cap,"%+d%s",ro_height_in(es,classic),ro_in_black_bar_in(es,classic)?"  \xc2\xb7  in black bar":"");
 return b;
}
static const char *ro_height_text(char *b,size_t cap){unsigned es=ro_edit_scope();return ro_height_text_in(b,cap,es,ro_classic_place(es));}
static void ro_height_step_in(int dir,unsigned es,int classic){
 if(classic){int p=ro_m.position+dir;if(p<-32||p>32)return;ro_m.position=p;ro_changed();return;}
 {int32_t mv=ro_get(es,RMK_MARGIN_V),q;
  if(mv&1){int pm=mv>>1;q=ro_div(pm*1080*64,1000);}else q=mv>>1;   /* a permille margin becomes px */
  q+=RM_PX(RO_STEP_PX)*dir*(ro_anchor_top_in(es)?-1:1);if(q<0)q=0;if(q>RM_LEN_MAX_PX)q=RM_LEN_MAX_PX;
  if(!rm_set_value(&ro_m.doc,es,RMK_MARGIN_V,RM_LEN_PX(q),0))ro_changed();}
}
static void ro_height_step(int dir){unsigned es=ro_edit_scope();ro_height_step_in(dir,es,ro_classic_place(es));}
/* Size in percent of the look's own size (Size row: bar 50..200 %). Native size: Classic's
 * font_percent (100 % = 122); a fixed size: font.size against the look's. */
/* Size as a percentage: of Classic's own size (font_percent 122) under the native size, of the
 * look's own size with a fixed one. Its range is the control's real one: font_percent
 * 90..150 (the External Subtitles option, the player's native attribute) is 74..123 %;
 * a fixed size 50..200 % of the look's, within the library's 8..400 px. */
#define RO_FP_MIN 90
#define RO_FP_MAX 150
#define RO_SIZE_MIN 50
#define RO_SIZE_MAX 200
static int ro_look_px(void){struct rm_vals lv;rm_look_vals(ro_look(),&lv);return lv.v[RMK_SIZE_MODE]?lv.v[RMK_SIZE]:RM_PX(63);}
static int ro_size_pct(void){
 unsigned es=ro_edit_scope();
 if(ro_native_size(es))return ro_div(ro_m.font_percent*100,RO_CLASSIC_FP);
 return ro_div(ro_get(es,RMK_SIZE)*100,ro_look_px());
}
static void ro_size_range(int *lo,int *hi){
 int lp;
 if(ro_native_size(ro_edit_scope())){*lo=ro_div(RO_FP_MIN*100,RO_CLASSIC_FP);*hi=ro_div(RO_FP_MAX*100,RO_CLASSIC_FP);return;}
 lp=ro_look_px();
 *lo=ro_div(rm_keys[RMK_SIZE].min*100,lp);if(*lo<RO_SIZE_MIN)*lo=RO_SIZE_MIN;
 *hi=ro_div(rm_keys[RMK_SIZE].max*100,lp);if(*hi>RO_SIZE_MAX)*hi=RO_SIZE_MAX;
}
static int ro_mod5(int v){while(v>=5)v-=5;while(v<0)v+=5;return v;}
/* One press: the next multiple of 5 %, the range's end at most (so both ends are reached). */
static void ro_size_step(int dir){
 unsigned es=ro_edit_scope();int lo,hi,pct=ro_size_pct()+dir;
 while(ro_mod5(pct))pct+=dir;
 ro_size_range(&lo,&hi);if(pct<lo)pct=lo;if(pct>hi)pct=hi;
 if(ro_native_size(es)){
  int fp=ro_div(RO_CLASSIC_FP*pct,100);if(fp<RO_FP_MIN)fp=RO_FP_MIN;if(fp>RO_FP_MAX)fp=RO_FP_MAX;
  if(fp!=ro_m.font_percent){ro_m.font_percent=fp;ro_changed();}
  return;
 }
 {int px=ro_div(ro_look_px()*pct,100);if(px<rm_keys[RMK_SIZE].min)px=rm_keys[RMK_SIZE].min;if(px>rm_keys[RMK_SIZE].max)px=rm_keys[RMK_SIZE].max;
  if(px!=ro_get(es,RMK_SIZE)&&!rm_set_value(&ro_m.doc,es,RMK_SIZE,px,0))ro_changed();}
}
static unsigned ro_edge(unsigned ps){
 int ol=ro_get(ps,RMK_OUTLINE_ON),sh=ro_get(ps,RMK_SHADOW_ON),bx=ro_get(ps,RMK_BOX_ON);
 if(bx)return ro_get(ps,RMK_BOX_MODE)?6:5;
 if(ol&&sh)return 3;
 if(ol)return ro_get(ps,RMK_OUTLINE_MODE)==0?1:2;
 return sh?4:0;
}
/* Each Edge choice sets the outline, shadow and box keys together. */
static void ro_edge_set(unsigned e){
 static const char *const sets[RO_EDGES]={
  "outline.enabled=off;shadow.enabled=off;box.enabled=off",
  "outline.enabled=on;outline.mode=classic4;outline.width=1px;outline.softness=0px;shadow.enabled=off;box.enabled=off",
  "outline.enabled=on;outline.mode=edt;outline.width=2px;outline.softness=0.5px;shadow.enabled=off;box.enabled=off",
  "outline.enabled=on;outline.mode=edt;outline.width=2px;outline.softness=0.5px;shadow.enabled=on;shadow.dx=2px;shadow.dy=2px;shadow.blur=2px;box.enabled=off",
  "outline.enabled=off;shadow.enabled=on;shadow.opacity=85%;shadow.dx=0px;shadow.dy=3px;shadow.blur=6px;box.enabled=off",
  "outline.enabled=off;shadow.enabled=off;box.enabled=on;box.mode=line;box.opacity=65%;box.padding_x=16px;box.padding_y=6px;box.radius=6px",
  "outline.enabled=off;shadow.enabled=off;box.enabled=on;box.mode=block;box.opacity=65%;box.padding_x=24px;box.padding_y=10px;box.radius=8px"};
 unsigned es=ro_edit_scope();const char *p;
 if(e>=RO_EDGES)return;
 for(p=sets[e];*p;){
  const char *s=strchr(p,';'),*eq;size_t n=s?(size_t)(s-p):strlen(p);char key[32],val[24];int k;
  eq=memchr(p,'=',n);
  if(eq&&(size_t)(eq-p)<sizeof key&&n-(size_t)(eq-p)-1<sizeof val){
   memcpy(key,p,(size_t)(eq-p));key[eq-p]=0;memcpy(val,eq+1,n-(size_t)(eq-p)-1);val[n-(size_t)(eq-p)-1]=0;
   if((k=rm_key_find(key,(uint32_t)strlen(key)))>=0)rm_set_text(&ro_m.doc,es,(unsigned)k,val);
  }
  p+=n+(s?1:0);
 }
 if(e!=1)ro_to_styled(es);
 ro_changed();
}

/* ---- the environment: the engine, the film, the stick ------------------------------ */
/* ROOM_ENGINE (the engine's view for the room, sub_link.h): styles only with its canvas */
static void ro_read_engine(void){
 struct ub_sub_room_engine e;
 rs.engine=0;rs.output=OUT_NONE;rs.pgs=0;
 if(!sub_link_room_engine(&e))return;
 rs.engine=e.canvas==1;   /* a boolean (subtitle_wire.h ROOM_ENGINE) */
 switch((enum ub_sub_room_profile)e.profile){
 case UB_SUB_RP_SDR:rs.output=OUT_SDR;break;
 case UB_SUB_RP_HDR:rs.output=OUT_HDR;break;
 case UB_SUB_RP_DV:rs.output=OUT_DV;break;
 case UB_SUB_RP_UNKNOWN:case UB_SUB_RP_END:break;   /* OUT_NONE */
 }
 rs.pgs=e.subtitles==UB_SUB_RS_PGS;
}
/* ---- engage's STYLE topic (style_wire.h): kept by the link's callback, read by the room ---- */
static struct ub_style_topic ro_topic;static int ro_topic_ok;
static void ro_resend_admitted(unsigned parts);
/* the re-send: a part is saved once its component shows SAVED at a version at or after the one engage admitted (a later
 * version is made from it); the topic of the same epoch only (a new epoch clears unsaved first) */
static void ro_unsaved_check(void){
 static const unsigned bit[2]={UB_STYLE_W_LOOK,UB_STYLE_W_YOURS},comp[2]={UB_STYLE_C_LOOK,UB_STYLE_C_YOURS};
 unsigned i;
 if(!ro_topic_ok)return;
 for(i=0;i<2;i++){
  const struct ub_style_component *c=&ro_topic.comp[comp[i]];
  if((ro_m.unsaved&bit[i])&&c->version&&(int32_t)(c->version-ro_m.ugen[i])>=0&&c->saved==UB_STORE_SAVED_V)ro_m.unsaved&=~bit[i];
 }
}
void room_style_topic(const uint8_t *body,uint16_t len){
 struct ub_style_topic t;
 if(ub_style_topic_get(body,len,&t))return;
 /* a new engage: no result of mine, and its generations are not the old one's (they may even be the
  * same numbers): the next save rebases on its look first; a base read from the old one is no base
  * (the room's base), and what the old one admitted but never saved goes again (the re-send) */
 if(ro_topic_ok&&t.epoch!=ro_topic.epoch){
  ro_m.saved_gen=0;ro_m.saved_what=0;ro_m.known_gen=0;ro_m.refused=0;
  ro_m.base=0;ro_m.base_ep=0;ro_m.need=0;ro_m.hold=0;
  if(ro_m.unsaved){ro_resend_admitted(ro_m.unsaved);ro_m.unsaved=0;}
 }
 ro_topic=t;ro_topic_ok=1;
 ro_unsaved_check();
}
/* 1 when the newest admitted save is on the stick (every part it touched SAVED). */
static int ro_saved_view(void){
 uint8_t reason;
 if(!ro_topic_ok)return 0;
 if(!ro_m.saved_gen){
  for(unsigned i=0;i<UB_STYLE_C_COUNT;i++)if(ro_topic.comp[i].version&&ro_topic.comp[i].saved!=UB_STORE_SAVED_V)return 0;
  return 1;
 }
 return ub_style_save_view(&ro_topic,(uint8_t)ro_m.saved_what,ro_m.saved_gen,&reason)<=UB_STYLE_V_SAVED_SPLIT&&
        ub_style_save_view(&ro_topic,(uint8_t)ro_m.saved_what,ro_m.saved_gen,&reason)!=UB_STYLE_V_PENDING;
}
/* The look as engage keeps it now: (generation, epoch) of one topic copy, saved state, Classic's pair. 0 without a
 * topic. */
static int ro_read_style_status(unsigned *gen,uint32_t *ep,int *usb,int *fp,int *pos){
 if(!ro_topic_ok||!hl.ready)return 0;
 *gen=ro_topic.generation;*ep=ro_topic.epoch;*usb=ro_saved_view();*fp=ro_topic.font_percent;*pos=ro_topic.position;
 return 1;
}
enum { RO_DOC_LOOK, RO_DOC_YOURS };
/* The topic's document into d (its blob, read from engage). 0: read, or none (a new document);
 * RM_DOC_*: refused as the library refuses it; -9: it could not be read (gone meanwhile: the next
 * snapshot names the current one). On any failure d is a new document and the caller must not save
 * over it. */
#define RO_DOC_UNREADABLE (-9)
static int ro_load_doc(struct rm_doc *d,int which){
 const struct ub_bus_blob_ref *ref=which==RO_DOC_YOURS?&ro_topic.yours:&ro_topic.look;
 int32_t n;
 ro_text_n=0;ro_text_absent=0;
 if(!ro_topic_ok){rm_doc_new(d);return RO_DOC_UNREADABLE;}
 /* no ref: no document only when engage knows it (its known bit); else engage has it but could not publish it yet,
  * and an empty document opened here would be saved over it */
 if(ub_style_ref_zero(ref)&&!(ro_topic.known&(which==RO_DOC_YOURS?2u:1u))){rm_doc_new(d);return RO_DOC_UNREADABLE;}
 if(ub_style_ref_zero(ref)){rm_doc_new(d);ro_text_absent=1;return 0;}
 n=ub_bus_blob_get(&hl.server,ref,ro_text,sizeof ro_text-1);
 if(n<0){rm_doc_new(d);return RO_DOC_UNREADABLE;}
 ro_text_n=(uint32_t)n;
 return rm_doc_parse(d,ro_text,(uint32_t)n);
}
static int ro_doc_exists(int which){return ro_topic_ok&&!ub_style_ref_zero(which==RO_DOC_YOURS?&ro_topic.yours:&ro_topic.look);}
/* FNV-1a of a document as it would be written: a change is what differs from this */
static uint32_t ro_hash_text(const char *t,uint32_t n){uint32_t h=2166136261u,i;for(i=0;i<n;i++)h=(h^(unsigned char)t[i])*16777619u;return h;}
/* 0 is "no look error" (ro_m.look_error) and never a hash; a document that does not
 * serialize hashes as RO_HASH_UNWRITABLE, which no written document has, so it is reported
 * as too large and kept, never mistaken for the saved look. */
#define RO_HASH_UNWRITABLE 0xFFFFFFFFu
static uint32_t ro_doc_hash(const struct rm_doc *d){
 uint32_t used,h;
 if(rm_doc_serialize(d,ro_text,sizeof ro_text,&used))return RO_HASH_UNWRITABLE;
 h=ro_hash_text(ro_text,used);
 return h==0?1u:h==RO_HASH_UNWRITABLE?RO_HASH_UNWRITABLE-1u:h;
}
/* The font index the helper keeps for the stick's fonts (one per line, tab-separated:
 * family, name, file, polish 0|1, ok 0|1, reason). Absent: no font service yet. */
/* a file that exists (open and close: the menu payload already imports both) */
static int ro_exists(const char *path){int fd=open(path,O_RDONLY|O_CLOEXEC);if(fd>=0)close(fd);return fd>=0;}
/* Helper's fonts in place (the helper copies them after it starts, so asked again later) */
static void ro_read_bundled(void){
 unsigned k;rs.bundled=0;
 for(k=0;k<UB_ST_BUNDLED_FONTS;k++){char path[320];snprintf(path,sizeof path,"%s%s",UB_ST_BUNDLED_FONT_PREFIX,ro_bundled_fonts[k].file);if(ro_exists(path))rs.bundled|=1u<<k;}
}
/* The stick's own fonts: no service lists them yet, so none is offered. */
static void ro_read_fonts(void){rs.user_fonts=0;rs.font_index=0;}
static void ro_environment(void){
 unsigned gen;uint32_t ep;int usb,fp,pos;
 ro_read_engine();ro_read_bundled();
 rs.film=subs_engine_live();
 if(ro_read_style_status(&gen,&ep,&usb,&fp,&pos))rs.usb=usb;else rs.usb=0;
 if(!rs.film&&rs.plate==0)rs.plate=1;    /* Film only during playback */
}

/* ---- saving (STYLE_SAVE to engage's style owner) ------------------------------------- */
/* A document as a blob, only when the library would read it back as written: within the room's
 * limits (bytes, lines, keys), so a saved look always opens again. */
#define RO_TOO_LARGE (-1)
static int ro_put_doc(const struct rm_doc *d,struct ub_bus_blob_ref *ref){
 uint32_t used;
 if(rm_doc_serialize(d,ro_text,sizeof ro_text,&used)||rm_doc_parse(&ro_scratch,ro_text,used)!=RM_DOC_OK)return RO_TOO_LARGE;
 if(rm_doc_serialize(d,ro_text,sizeof ro_text,&used))return RO_TOO_LARGE;   /* ro_text again: the check used it */
 return ub_bus_blob_put(ro_text,used,ref)?-2:0;   /* -2: no room for the blob now (tried again) */
}
static void ro_drop_sent(void){
 if(!ub_style_ref_zero(&ro_m.sent_look))ub_bus_blob_drop(&ro_m.sent_look);
 if(!ub_style_ref_zero(&ro_m.sent_yours))ub_bus_blob_drop(&ro_m.sent_yours);
 memset(&ro_m.sent_look,0,sizeof ro_m.sent_look);memset(&ro_m.sent_yours,0,sizeof ro_m.sent_yours);
}
/* Sends what differs from what engage admitted, unless a request is in flight: then the changes
 * wait for its answer (one request at a time, so an older request can never finish after a newer
 * one and undo it). The look is never sent when the saved one could not be read; a look that does
 * not fit the limits is reported once and not retried. */
static int ro_rebase(int before_save);
static void ro_render(void);
static void ro_save(void){
 struct ub_style_save sv;uint8_t body[UB_STYLE_SAVE_BYTES];unsigned what=0;uint32_t hash=ro_m.look_hash;int rc;
 if(ro_m.wait||ro_m.refused||(!ro_m.dirty&&!ro_m.dirty_yours&&!ro_m.retry))return;
 if(ro_m.stale_epoch&&ro_topic_ok&&ro_topic.epoch==ro_m.stale_epoch)return;   /* STALE: the new engage's snapshot first */
 {int r=ro_rebase(1);   /* a look published meanwhile first: never a stale draft */
  if(r<0)return;              /* engage is publishing one now: the next tick */
  if(r>0&&rs.open)ro_render();
  if(ro_m.wait)return;}       /* that redraw ended the room (a failed rebuild): its teardown saved already */
 if(!ro_topic_ok||!hl.ready){ui_copy(rs.notice,"Subtitle look: the helper is not running; not saved",sizeof rs.notice);return;}
 /* no request before the topic of the look engage admitted last (the rebase above has read it when the room can read it;
  * one it cannot read, or a locked room, keeps the older base: engage keeps the stick's bytes as before) */
 if(ro_m.need){if(ro_m.need_ep==ro_topic.epoch&&(int32_t)(ro_topic.generation-ro_m.need_gen)<0)return;ro_m.need=0;}
 memset(&sv,0,sizeof sv);
 if(!ro_m.doc_locked){
  hash=ro_doc_hash(&ro_m.doc);
  if((hash!=ro_m.look_hash||(ro_m.retry&UB_STYLE_W_LOOK))&&hash!=ro_m.look_error){
   rc=ro_put_doc(&ro_m.doc,&sv.look);
   if(!rc){what|=UB_STYLE_W_LOOK;ro_sent_unknown=0;ro_sent_ok=!rm_doc_serialize(&ro_m.doc,ro_sent_text,sizeof ro_sent_text,&ro_sent_n);}
   else if(rc==RO_TOO_LARGE){ro_m.look_error=hash;ui_copy(rs.notice,"Subtitle look is too large to save",sizeof rs.notice);}
  }
 }
 if((ro_m.dirty_yours||(ro_m.retry&UB_STYLE_W_YOURS))&&ro_m.yours_valid&&!ro_put_doc(&ro_m.yours,&sv.yours))what|=UB_STYLE_W_YOURS;
 if(ro_m.font_percent!=ro_m.saved_fp||ro_m.position!=ro_m.saved_pos||(ro_m.retry&UB_STYLE_W_CLASSIC))what|=UB_STYLE_W_CLASSIC;
 /* a look that could not become a blob now stays dirty; one that is too large waits for the next
  * change (it is kept: look_error) */
 ro_m.dirty=!ro_m.doc_locked&&hash!=ro_m.look_hash&&hash!=ro_m.look_error&&!(what&UB_STYLE_W_LOOK);
 if(what&UB_STYLE_W_YOURS)ro_m.dirty_yours=0;
 if(!what)return;
 sv.base_epoch=ro_topic.epoch;sv.base_generation=ro_m.base_ep==ro_topic.epoch?ro_m.base:0;sv.what=(uint8_t)what;
 ro_m.sent_epoch=sv.base_epoch;ro_m.stale_epoch=0;ro_m.sent_edits=ro_m.edits;
 if(what&UB_STYLE_W_CLASSIC){sv.font_percent=(int16_t)ro_m.font_percent;sv.position=(int16_t)ro_m.position;}
 ub_style_save_put(body,&sv);
 ro_m.sent_look=sv.look;ro_m.sent_yours=sv.yours;
 if(helper_link_mutate(&hl,UB_STYLE_SAVE,body,sizeof body,0,&ro_m.ticket)){
  ro_drop_sent();ui_copy(rs.notice,"Subtitle look: cannot reach the helper",sizeof rs.notice);
  ro_m.retry|=what;return;
 }
 ro_m.wait=1;ro_m.what=what;ro_m.waiting=0;
 ro_m.sent_fp=ro_m.font_percent;ro_m.sent_pos=ro_m.position;ro_m.sent_hash=hash;
 /* the re-send: the look this draft was made from (the one an unsaved look was made from, while it is unsaved) */
 if(ro_m.unsaved&UB_STYLE_W_LOOK){memcpy(ro_cand_text,ro_pre_text,ro_pre_n);ro_cand_n=ro_pre_n;ro_cand_ok=ro_pre_ok;}
 else{memcpy(ro_cand_text,ro_base_text,ro_base_n);ro_cand_n=ro_base_n;ro_cand_ok=ro_base_ok;}
}
/* the re-send: parts a gone engage admitted and never saved go again: the look from the look it was made from (pre; the next
 * rebase sends the draft whole), Your style as kept */
static void ro_resend_admitted(unsigned parts){
 if(parts&UB_STYLE_W_LOOK){
  memcpy(ro_base_text,ro_pre_text,ro_pre_n);ro_base_n=ro_pre_n;ro_base_ok=ro_pre_ok;
  ro_m.dirty=1;ro_m.retry|=UB_STYLE_W_LOOK;ro_m.resend_whole=1;
 }
 if((parts&UB_STYLE_W_YOURS)&&ro_m.yours_valid)ro_m.dirty_yours=1;
 ui_copy(rs.notice,"Subtitle look: the helper restarted; saving again",sizeof rs.notice);
}
/* engage's answer to the request in flight (the link's callback): DONE{generation} admitted every
 * part; a refusal admitted none; no answer (lost, abandoned) leaves its outcome unknown, so every
 * part is sent again as it is now, even when that equals the old base. */
static struct { int have;uint8_t state;int32_t result;uint32_t gen; } ro_answer;
void room_style_answer(uint32_t ticket,uint8_t state,int32_t result,const uint8_t *body,uint16_t len){
 uint32_t gen=0;
 if(!ro_m.wait||ticket!=ro_m.ticket||state==UB_BUS_M_QUEUED||state==UB_BUS_M_SENT)return;
 if(state==UB_BUS_M_UNKNOWN){ro_m.waiting=1;return;}   /* UNKNOWN: not an answer; the blobs stay until a terminal one */
 if(state==UB_BUS_M_DONE&&ub_sys_done_get(body,len,&gen))state=UB_BUS_M_LOST;
 ro_answer.have=1;ro_answer.state=state;ro_answer.result=result;ro_answer.gen=gen;
}
void room_style_link(int up){
 if(!up){ro_m.saved_gen=0;ro_m.saved_what=0;}   /* another engage: no result is claimed for mine */
}
static int ro_save_poll(void){
 unsigned applied;
 if(!ro_m.wait||!ro_answer.have)return 0;
 ro_answer.have=0;ro_m.wait=0;ro_m.waiting=0;
 ro_drop_sent();   /* the ticket is final: the blobs go (engage read them before it answered) */
 if(ro_answer.state!=UB_BUS_M_DONE&&ro_answer.state!=UB_BUS_M_REFUSED){
  ui_copy(rs.notice,"Subtitle look: no answer from the helper; trying again",sizeof rs.notice);
  ro_m.retry|=ro_m.what;
  /* the rebase decides what the base is: the request's look when engage published exactly
   * it, else the base the draft had */
  if(ro_m.what&UB_STYLE_W_LOOK)ro_sent_unknown=1;
  return 1;
 }
 applied=ro_answer.state==UB_BUS_M_DONE?ro_m.what:0;
 ro_m.retry&=~applied;
 /* the re-send: admitted by an engage already replaced (its topic gone): sent again as if never answered */
 if(applied&&(!ro_topic_ok||ro_topic.epoch!=ro_m.sent_epoch)){
  memcpy(ro_pre_text,ro_cand_text,ro_cand_n);ro_pre_n=ro_cand_n;ro_pre_ok=ro_cand_ok;
  ro_resend_admitted(applied&(UB_STYLE_W_LOOK|UB_STYLE_W_YOURS));
  ro_m.retry|=applied&UB_STYLE_W_CLASSIC;
  rs.usb=ro_saved_view();
  return 1;
 }
 if(ro_answer.state==UB_BUS_M_REFUSED&&ro_answer.result==UB_SYS_R_STALE){   /* another engage: sent again on its topic */
  ro_m.retry|=ro_m.what;ro_m.stale_epoch=ro_m.sent_epoch;
 }else if(ro_answer.state==UB_BUS_M_REFUSED){
  /* final (the document, the module off, ...): the draft is kept and reported, never retried as
   * it is; the next change sends it again (Your style included). Latched only when nothing changed
   * since the send and the engage that refused is still the one published: a newer edit or a newer
   * engage gets its own request */
  ro_m.refused=ro_m.edits==ro_m.sent_edits&&ro_topic_ok&&ro_topic.epoch==ro_m.sent_epoch;
  if(ro_m.what&UB_STYLE_W_YOURS)ro_m.dirty_yours=1;
  ro_m.retry&=~ro_m.what;
 }
 if(applied&UB_STYLE_W_LOOK){
  /* the re-send: the look an unsaved look was made from, kept until it is saved */
  if(!(ro_m.unsaved&UB_STYLE_W_LOOK)){memcpy(ro_pre_text,ro_cand_text,ro_cand_n);ro_pre_n=ro_cand_n;ro_pre_ok=ro_cand_ok;}
  ro_m.look_hash=ro_m.sent_hash;memcpy(ro_base_text,ro_sent_text,ro_sent_n);ro_base_n=ro_sent_n;ro_base_ok=ro_sent_ok;
  ro_m.hold=0;   /* the draft that won a conflict went out under the older base */
 }
 if(applied&UB_STYLE_W_CLASSIC){ro_m.saved_fp=ro_m.sent_fp;ro_m.saved_pos=ro_m.sent_pos;}
 if(applied!=ro_m.what&&ro_answer.result!=UB_SYS_R_STALE)ui_copy(rs.notice,"Subtitle look was not accepted",sizeof rs.notice);
 else if(!strncmp(rs.notice,"Subtitle look",13)&&strcmp(rs.notice,"Subtitle look is too large to save"))rs.notice[0]=0;
 /* what changed since goes in the next request */
 if(ro_doc_hash(&ro_m.doc)!=ro_m.look_hash||ro_m.font_percent!=ro_m.saved_fp||ro_m.position!=ro_m.saved_pos)ro_m.dirty=1;
 if(applied){
  /* the base and the generation stay the snapshot's the room read: the result is read from its topic first */
  ro_m.saved_gen=ro_answer.gen;ro_m.saved_what=ro_m.what;
  if(applied&UB_STYLE_W_LOOK){ro_m.unsaved|=UB_STYLE_W_LOOK;ro_m.ugen[0]=ro_answer.gen;ro_m.need=1;ro_m.need_ep=ro_m.sent_epoch;ro_m.need_gen=ro_answer.gen;}
  if(applied&UB_STYLE_W_YOURS){ro_m.unsaved|=UB_STYLE_W_YOURS;ro_m.ugen[1]=ro_answer.gen;}
  ro_unsaved_check();
 }
 rs.usb=ro_saved_view();
 return 1;
}

/* ---- looks: try, take, keep Your style ------------------------------------------- */
/* Brightness is tuning for a screen, not part of a look: it stays through a look change. */
static void ro_keep_brightness(struct rm_doc *to,const struct rm_doc *from){
 unsigned s;
 for(s=RM_SCOPE_BASE;s<=RM_SCOPE_DV;s++){
  uint32_t f;int32_t v=rm_get(from,s,RMK_BRIGHTNESS,0,&f);
  if(f==s)rm_set_value(to,s,RMK_BRIGHTNESS,v,0);else rm_unset(to,s,RMK_BRIGHTNESS);
 }
}
/* Your style as last set aside: the room's own copy (newer than the helper's file while a
 * save is on its way), else the published file. 0 when there is one. */
static int ro_yours_doc(struct rm_doc *out){
 if(ro_m.yours_valid){memcpy(out,&ro_m.yours,sizeof *out);return 0;}
 if(ro_load_doc(out,RO_DOC_YOURS)!=0||!ro_doc_exists(RO_DOC_YOURS))return -1;
 memcpy(&ro_m.yours,out,sizeof ro_m.yours);ro_m.yours_valid=1;
 return 0;
}
/* The look as tile i shows it: a preset with no changes, or Your style (the look's own changes, the room's stash or
 * the published file; -1 when none of them can be read: never an empty preset in its place). */
static int ro_tile_doc(unsigned i,struct rm_doc *out){
 if(i==RO_YOURS&&!ro_custom()){if(ro_yours_doc(out))return -1;}
 else if(i==RO_YOURS)memcpy(out,&ro_m.doc,sizeof *out);
 else{
  unsigned s;memcpy(out,&ro_m.doc,sizeof *out);
  for(s=RM_SCOPE_BASE;s<=RM_SCOPE_DV;s++)rm_reset_scope(out,s);
  rm_set_preset(out,rm_looks[i<UB_ST_LOOKS?i:0].id);
 }
 ro_keep_brightness(out,&ro_m.doc);
 return 0;
}
/* Your style goes aside before another look is taken (sub/subtitle_style.yours.cfg): the
 * room keeps it at once and the next save sends it. */
static void ro_stash_yours(void){
 struct rm_doc *y=&ro_m.yours;unsigned s,k;
 rm_doc_new(y);rm_set_preset(y,ro_m.doc.preset);
 for(s=RM_SCOPE_BASE;s<=RM_SCOPE_DV;s++)for(k=0;k<RM_KEYS;k++){
  const char *fam;uint32_t f;int32_t v;
  if(k==RMK_BRIGHTNESS)continue;
  v=rm_get(&ro_m.doc,s,k,&fam,&f);
  if(f==s)rm_set_value(y,s,k,v,fam);
 }
 ro_m.yours_valid=1;ro_m.dirty_yours=1;ro_m.have_yours=1;
}
static void ro_take_look(unsigned i){
 if(i==ro_applied()||!ro_styles())return;   /* without an engine only Classic, never changed */
 if(i==RO_YOURS&&!ro_m.have_yours)return;
 if(ro_tile_doc(i,&ro_scratch))return;   /* Your style cannot be read now: nothing taken (it never depends on the stash:
                                         * Your style is taken only while the look has no changes of its own) */
 if(ro_custom())ro_stash_yours();
 /* the edited document keeps its text (comments, other keys): only the look's keys move */
 {unsigned s,k;rm_set_preset(&ro_m.doc,ro_scratch.preset);
  for(s=RM_SCOPE_BASE;s<=RM_SCOPE_DV;s++)for(k=0;k<RM_KEYS;k++){
   const char *fam;uint32_t f;int32_t v;if(k==RMK_BRIGHTNESS)continue;
   v=rm_get(&ro_scratch,s,k,&fam,&f);
   if(f==s)rm_set_value(&ro_m.doc,s,k,v,fam);else if(rm_from(&ro_m.doc,s,k)==s)rm_unset(&ro_m.doc,s,k);
  }}
 ro_changed();
}

/* ---- widgets: the building blocks are platform/ui/ctk.c's ---- */
/* Every value bar in the room: where v sits in its control's own range lo..hi, empty at the
 * minimum and full at the maximum (Size 75 % shows a part-filled bar). */
static int ro_fill(int v,int lo,int hi){if(hi<=lo||v>=hi)return 100;if(v<=lo)return 0;return ro_div((v-lo)*100,hi-lo);}
static void rw_bar_range(Widget b,int v,int lo,int hi){rw_bar_set(b,ro_fill(v,lo,hi));}

/* The room's images (room_png.h), written to /tmp once per process; CTK adds _HD. */
static int ro_assets_ready(void){
 static int ready,tries;unsigned i,hd;char path[96];
 if(ready||tries>=3)return ready;
 tries++;
 for(i=0;i<sizeof ub_room_png/sizeof *ub_room_png;i++)for(hd=0;hd<2;hd++){
  int fd,ok;
  snprintf(path,sizeof path,RO_PNG "%s%s.png",ub_room_png[i].name,hd?"_HD":"");
  fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644);if(fd<0)return 0;
  ok=write(fd,ub_room_png[i].png,ub_room_png[i].size)==(ssize_t)ub_room_png[i].size;
  if(close(fd)||!ok)return 0;
 }
 ready=1;return 1;
}

/* ---- panel height and docking ---- */
static int ro_notice_text(char *b,size_t cap){
 if(ro_m.wait&&ro_m.waiting){ui_copy(b,"Subtitle look: waiting for the helper",cap);return 1;}   /* UNKNOWN */
 if(rs.notice[0]){ui_copy(b,rs.notice,cap);return 1;}
 if(ro_m.refused){ui_copy(b,"Subtitle look was not accepted",cap);return 1;}   /* kept with the draft across close and open */
 if(rs.pgs){ui_copy(b,"PGS (.sup) subtitles are on: styles apply to .srt only. The preview shows sample text.",cap);return 1;}
 if(ro_m.doc_locked&&ro_m.lock_wait){ui_copy(b,"Subtitle look: waiting for the helper",cap);return 1;}   /* the unlock: not read yet */
 if(ro_m.doc_locked){ui_copy(b,"subtitle_style.cfg cannot be read here: Classic only, the file is kept.",cap);return 1;}
 if(!rs.engine){ui_copy(b,"No subtitle file is playing. Select a subtitle file first.",cap);return 1;}
 if(!rs.usb&&ro_topic_ok&&ro_m.saved_gen){
  uint8_t reason;unsigned v=ub_style_save_view(&ro_topic,(uint8_t)ro_m.saved_what,ro_m.saved_gen,&reason);
  if(v==UB_STYLE_V_APPLIED_ONLY){ui_copy(b,hm_text(HM_T_APPLIED_ONLY),cap);return 1;}
  if(v==UB_STYLE_V_NOT_SAVED){snprintf(b,cap,"%s: %s",hm_text(HM_T_NOT_SAVED),hm_reason_text(reason));return 1;}
  if(v==UB_STYLE_V_UNKNOWN){ui_copy(b,hm_text(HM_T_SAVE_UNKNOWN),cap);return 1;}
 }
 if(rs.usb&&ro_topic_ok&&ro_m.saved_gen){
  uint8_t reason;unsigned v=ub_style_save_view(&ro_topic,(uint8_t)ro_m.saved_what,ro_m.saved_gen,&reason);
  if(v==UB_STYLE_V_SAVED_SPLIT){ui_copy(b,"Saved on different USB sticks",cap);return 1;}
  if(v==UB_STYLE_V_SAVED){ui_copy(b,hm_text(HM_T_SAVED),cap);return 1;}   /* W4: this room's save settled SAVED */
 }
 if(!rs.usb&&helper_model_banner(&hl.model)){ui_copy(b,hm_text(helper_model_banner(&hl.model)),cap);return 1;}
 if(ro_m.doc.problems){snprintf(b,cap,"subtitle_style.cfg line %u ignored: %s",(unsigned)ro_m.doc.problem_line,ro_m.doc.problem?ro_m.doc.problem:"");return 1;}
 b[0]=0;return 0;
}
static int ro_panel_h(void){
 char b[160];
 if(rs.tab!=RT_LOOKS||(rs.popup!=RP_NONE&&rs.popup!=RP_HUD&&rs.popup!=RP_MOVE))return RO_H_FULL;
 return RO_H_LOOKS+(ro_notice_text(b,sizeof b)?RO_NOTICE_H:0);
}
static int ro_py(void){return rs.dock_bottom?540-RO_Y-RO_H_FULL:RO_Y;}

/* ---- the preview for the canvas owner ------------------------------------------------ */
/* One ROOM_PREVIEW per picture (sub_link.h): the facts in its body, the look itself a blob. */
/* The published look with the status published with it, as one snapshot (the status names
 * the look's bytes). RO_SNAP_OK: d, its bytes in ro_text/ro_text_n, *gen, *fp, *pos;
 * RO_SNAP_BUSY: the helper is between replacing the look and its status (try again soon);
 * RO_SNAP_BAD: no status, or a look the room cannot read (unreadable, too large, refused). */
enum { RO_SNAP_OK, RO_SNAP_BUSY, RO_SNAP_BAD };
static int ro_published(struct rm_doc *d,unsigned *gen,uint32_t *ep,int *fp,int *pos){
 int usb,rc;
 if(!ro_read_style_status(gen,ep,&usb,fp,pos))return RO_SNAP_BAD;
 rc=ro_load_doc(d,RO_DOC_LOOK);
 if(rc==RO_DOC_UNREADABLE)return RO_SNAP_BUSY;   /* replaced meanwhile: the next snapshot names the current one */
 return rc||ro_text_n>=sizeof ro_text?RO_SNAP_BAD:RO_SNAP_OK;
}
#define RO_COMPARE_TRIES 20u   /* ticks (100 ms) a look being published may take before Compare gives up */
static void ro_write_preview(void){
 struct rm_doc *pv=&ro_scratch;unsigned es=ro_edit_scope(),ps=ro_preview_scope();uint32_t used;int fp=ro_m.font_percent,pos=ro_m.position;
 struct ub_sub_room_preview f;
 if(rs.compare){
  unsigned g;uint32_t ep;int r=ro_published(pv,&g,&ep,&fp,&pos);
  /* Compare shows a saved look only as published with its size and height; one it cannot
   * show it does not show (back to the room, as for any key) */
  if(r==RO_SNAP_BUSY&&++rs.compare_wait<RO_COMPARE_TRIES)return;
  if(r!=RO_SNAP_OK){rs.compare=0;rs.compare_wait=1;return;}
  rs.compare_wait=0;
 }
 else{
  int tile=rs.tab==RT_LOOKS&&rs.focus==RF_BODY&&rs.look_focus!=ro_applied();
  if(!tile||ro_tile_doc(rs.look_focus,pv))memcpy(pv,&ro_m.doc,sizeof *pv);   /* Your style unreadable: the look in use */
 }
 /* focus is the preview, made by the same edit as OK: the focused font, colour, mix */
 if(!rs.compare){
  if(rs.popup==RP_FONT&&ro_font_ok(rs.pop_sel))ro_apply_font(pv,es,ro_font_family(rs.pop_sel));
  if(rs.popup==RP_COLOUR&&(rs.mixer||rs.pop_sel<12))ro_apply_colour(pv,es,rs.colour_key,rs.mixer?(uint32_t)(rs.mix[0]<<16|rs.mix[1]<<8|rs.mix[2]):ro_colours[rs.pop_sel].rgb);
 }
 memset(&f,0,sizeof f);
 f.profile=ps==RM_SCOPE_HDR?UB_SUB_RP_HDR:ps==RM_SCOPE_DV?UB_SUB_RP_DV:UB_SUB_RP_SDR;
 f.plate=(uint8_t)(rs.plate<RO_PLATES?rs.plate:0);f.frame=(uint8_t)(rs.frame<UB_SUB_ROOM_FRAMES?rs.frame:0u);
 f.sample=(uint8_t)(rs.pgs&&rs.sample==UB_SUB_ROOM_SAMPLE_FILM?0:rs.sample);
 f.font_percent=(int16_t)(fp>=90&&fp<=150?fp:0);f.position=(int16_t)(pos>=-32&&pos<=32?pos:UB_SUB_ROOM_NO_POSITION);
 if(rm_doc_serialize(pv,ro_text,sizeof ro_text,&used))return;
 /* sent: this connection has the picture; not sent (no engine, or no room for its blob now): tried again at the
  * next environment tick (preview_conn 0 never matches a connection that is up) */
 rs.preview_conn=sub_link_room_preview(&f,ro_text,used)?0u:sub_link_connection();
}

/* ---- build ------------------------------------------------------------------------- */
static void ro_build_looks(Widget b){
 unsigned i;char name[64],path[96];
 for(i=0;i<RO_TILES;i++){
  int x=16+(int)i*RO_TILE_PITCH;
  snprintf(name,sizeof name,"ub820_room_tilefocus_%u_Navi_BtnB_e_18",i);rs.w.tile_focus[i]=rw_focus(b,name,x-4,RO_TILE_Y-4,RO_TILE_W+8,RO_TILE_H+8);
  snprintf(name,sizeof name,"ub820_room_tile_%u_SLBL_B_18",i);snprintf(path,sizeof path,RO_PNG "look%u_N.png",i<RO_YOURS?i:0);
  rs.w.tile[i]=rw_pix(b,name,path,x,RO_TILE_Y,RO_TILE_W,RO_TILE_H);
  snprintf(name,sizeof name,"ub820_room_digit_%u_SLBL_B_18",i);snprintf(path,sizeof path,RO_PNG_DIR "10key_%u_large.png",i+1);
  rs.w.tile_digit[i]=rw_pix(b,name,path,x+4,RO_TILE_Y+4,20,20);
  snprintf(name,sizeof name,"ub820_room_cap_%u_SLBL_A_16",i);
  rs.w.tile_cap[i]=rw_label(b,name,x-4,RO_TILE_Y+RO_TILE_H+3,RO_TILE_W+8,22,0.5f);
 }
}
static const char *const ro_adj_names[RO_ADJ_ROWS]={"Font","Size","Brightness","Edge","Colour","Height"};
static int ro_adj_bar(unsigned i){return i==RA_SIZE||i==RA_BRIGHT;}
static void ro_build_adjust(Widget b){
 unsigned i;char name[64];
 for(i=0;i<RO_ADJ_ROWS;i++){
  int y=(int)i*RO_ROW;
  snprintf(name,sizeof name,"ub820_room_adj_%u_SBTN_A_18",i);rs.w.adj_name[i]=rw_button(b,name,16,y,200,RO_ROW_H);rw_btext(rs.w.adj_name[i],ro_adj_names[i]);
  snprintf(name,sizeof name,"ub820_room_adjbox_%u_SWIN_A_18",i);rs.w.adj_box[i]=rw_vbox(b,name,RO_BOX_X,y+2,RO_BOX_W,26,&rs.w.adj_boxl[i]);
  if(ro_adj_bar(i)){snprintf(name,sizeof name,"ub820_room_adjbar_%u_PrgA_18",i);rs.w.adj_bar[i]=rw_bar(rs.w.adj_box[i],name,RO_BAR_W_ADJ,&rs.w.adj_barv[i],RO_BOX_W);}
  snprintf(name,sizeof name,"ub820_room_adjla_%u_SLBL_B_18",i);rs.w.adj_la[i]=rw_pix(b,name,RO_PNG_DIR "icon_chap_left_f.png",RO_BOX_X-14,y+7,8,15);
  snprintf(name,sizeof name,"ub820_room_adjra_%u_SLBL_B_18",i);rs.w.adj_ra[i]=rw_pix(b,name,RO_PNG_DIR "icon_chap_right_f.png",RO_BOX_X+RO_BOX_W+6,y+7,8,15);
  if(i==RA_COLOUR){snprintf(name,sizeof name,"ub820_room_adjsw_%u_SLBL_B_18",i);rs.w.adj_sw[i]=rw_pix(rs.w.adj_box[i],name,RO_PNG "sw_0.png",8,4,36,18);}
 }
 rs.w.card_tile=rw_pix(b,"ub820_room_card_tile_SLBL_B_18",RO_PNG "look0_N.png",660,4,RO_TILE_W,RO_TILE_H);
 rs.w.card_text=rw_label(b,"ub820_room_card_text_SLBL_A_16",660,84,204,48,0.0f);
 if(rs.w.card_text)gtk_misc_set_alignment(cast(rs.w.card_text,gtk_misc_get_type()),0.0f,0.0f);
}
static void ro_build_details(Widget b){
 unsigned i;char name[64];
 /* the group rail in *_Navi_BtnB_e_18 (white on #707070, yellow focus); the open
  * group carries the tabs' white outline */
 for(i=0;i<RG_N;i++){snprintf(name,sizeof name,"ub820_room_grp_%u_Navi_BtnB_e_18",i);rs.w.grp_btn[i]=rw_tbutton(b,name,ro_group_name[i],16,(int)i*RO_ROW,144,RO_ROW_H);}
 for(i=0;i<4;i++){snprintf(name,sizeof name,"ub820_room_grpframe_%u_CmnF_18",i);rs.w.grp_frame[i]=rw_fixed(b,name,0,0,1,1);}
 for(i=0;i<RO_DET_ROWS;i++){
  int y=(int)i*RO_ROW;
  snprintf(name,sizeof name,"ub820_room_det_%u_SBTN_A_18",i);rs.w.det_name[i]=rw_button(b,name,176,y,330,RO_ROW_H);
  snprintf(name,sizeof name,"ub820_room_detbox_%u_SWIN_A_18",i);rs.w.det_box[i]=rw_vbox(b,name,RO_DBOX_X,y+2,RO_DBOX_W,26,&rs.w.det_boxl[i]);
  snprintf(name,sizeof name,"ub820_room_detbar_%u_PrgA_18",i);rs.w.det_bar[i]=rw_bar(rs.w.det_box[i],name,RO_BAR_W_DET,&rs.w.det_barv[i],RO_DBOX_W);
  snprintf(name,sizeof name,"ub820_room_detchk_%u_SLBL_B_18",i);rs.w.det_chk[i]=rw_pix(b,name,RO_PNG_DIR "chkbox_on_fcsoff.png",649,y+3,24,24);
  snprintf(name,sizeof name,"ub820_room_detsw_%u_SLBL_B_18",i);rs.w.det_sw[i]=rw_pix(rs.w.det_box[i],name,RO_PNG "sw_0.png",8,4,36,18);
  snprintf(name,sizeof name,"ub820_room_detla_%u_SLBL_B_18",i);rs.w.det_la[i]=rw_pix(b,name,RO_PNG_DIR "icon_chap_left_f.png",516,y+7,8,15);
  snprintf(name,sizeof name,"ub820_room_detra_%u_SLBL_B_18",i);rs.w.det_ra[i]=rw_pix(b,name,RO_PNG_DIR "icon_chap_right_f.png",798,y+7,8,15);
  snprintf(name,sizeof name,"ub820_room_detmark_%u_SLBL_B_18",i);rs.w.det_mark[i]=rw_pix(b,name,RO_PNG_DIR "navi_dot.png",814,y+3,24,24);
 }
 {void *adj=gtk_adjustment_new(0.0f,0.0f,1.0f,1.0f,1.0f,1.0f);rs.w.det_scroll=adj?CTK_vscrollbar_new(adj):0;}
 if(rs.w.det_scroll)rw_put(b,rs.w.det_scroll,"ub820_room_det_scroll_ScrA_18",846,0,12,RO_DET_ROWS*RO_ROW-4);
 rs.w.det_info=rw_label(b,"ub820_room_det_info_SLBL_A_16",176,RO_DET_ROWS*RO_ROW+2,688,24,0.0f);
}
static const int ro_tab_x[3]={256,340,428},ro_tab_w[3]={80,84,88};
static int ro_build(void){
 unsigned i;char name[64];int h=ro_panel_h();
 static const char *const badge[4]={"colkey_A.png","colkey_B.png","colkey_C.png","colkey_D.png"};
 static const int bx[4]={16,116,298,476},tw[4]={56,136,132,104};
 static const char *const tn[3]={"Looks","Adjust","Details"};
 rs.w.win=CTK_window_new();if(!rs.w.win)return -1;
 gtk_widget_set_name(rs.w.win,"ub820_room_window_CmnE_18");
 CTK_window_set_layer(cast(rs.w.win,CTK_window_get_type()),3);
 rs.w.fixed=CTK_fixed_new();if(!rs.w.fixed)return -1;
 gtk_widget_set_name(rs.w.fixed,"ub820_room_fixed_CmnP_18");gtk_widget_set_usize(rs.w.fixed,RO_W,h);gtk_widget_set_usize(rs.w.win,RO_W,h);rs.built_h=h;
 CTK_fixed_set_shape(cast(rs.w.fixed,CTK_fixed_get_type()),0);CTK_fixed_set_alpha(cast(rs.w.fixed,CTK_fixed_get_type()),255);
 gtk_container_add(cast(rs.w.win,gtk_container_get_type()),rs.w.fixed);gtk_widget_show(rs.w.fixed);
 rs.w.title=rw_label(rs.w.fixed,"ub820_room_title_SLBL_A_20",16,6,232,30,0.0f);rw_text(rs.w.title,"Subtitle Configurator");
 for(i=0;i<3;i++){
  snprintf(name,sizeof name,"ub820_room_tab_%u_BtnHTabA_18",i);rs.w.tabw[i]=rw_tbutton(rs.w.fixed,name,tn[i],ro_tab_x[i],6,ro_tab_w[i],30);
  /* the focused tab in the native focus yellow, shown over the tab only while it has the focus */
  snprintf(name,sizeof name,"ub820_room_tabfocus_%u_Navi_BtnB_e_18",i);rs.w.tabf[i]=rw_tbutton(rs.w.fixed,name,tn[i],ro_tab_x[i],6,ro_tab_w[i],30);rw_state(rs.w.tabf[i],2);
 }
 for(i=0;i<5;i++){snprintf(name,sizeof name,"ub820_room_tabframe_%u_CmnF_18",i);rs.w.tabframe[i]=rw_fixed(rs.w.fixed,name,0,0,1,1);}
 rs.w.scope_btn=rw_button(rs.w.fixed,"ub820_room_scope_SBTN_A_18",524,8,190,26);
 rs.w.out_pix=rw_pix(rs.w.fixed,"ub820_room_out_SLBL_B_18",RO_PNG_DIR "navi_HDR.png",722,11,20,20);
 rs.w.out_lbl=rw_label(rs.w.fixed,"ub820_room_out_lbl_SLBL_A_16",752,8,92,26,0.0f);
 rs.w.usb_pix=rw_pix(rs.w.fixed,"ub820_room_usb_SLBL_B_18",RO_PNG_DIR "icon_drive_usb.png",846,13,19,16);
 for(i=0;i<RT_TABS;i++){snprintf(name,sizeof name,"ub820_room_body_%u_CmnP_18",i);rs.w.body[i]=rw_fixed(rs.w.fixed,name,0,RO_BODY_Y,RO_W,RO_H_FULL-RO_BODY_Y-RO_FOOT_H-2);}
 if(!rs.w.body[0]||!rs.w.body[1]||!rs.w.body[2])return -1;
 ro_build_looks(rs.w.body[0]);ro_build_adjust(rs.w.body[1]);ro_build_details(rs.w.body[2]);
 rs.w.notice_w=rw_label(rs.w.fixed,"ub820_room_notice_SLBL_A_16",16,0,848,RO_NOTICE_H,0.0f);
 /* key bar: the four colour keys, then the 0, OPTION (with a word: the firmware's
  * navi_option is a plain dot) and RETURN glyphs with one word each */
 rs.w.foot=rw_fixed(rs.w.fixed,"ub820_room_foot_CmnP_18",0,RO_H_FULL-RO_FOOT_H,RO_W,RO_FOOT_H);
 if(!rs.w.foot)return -1;
 for(i=0;i<4;i++){
  char p[96];snprintf(p,sizeof p,RO_PNG_DIR "%s",badge[i]);
  snprintf(name,sizeof name,"ub820_room_colkey_%u_SLBL_B_18",i);rs.w.keypix[i]=rw_pix(rs.w.foot,name,p,bx[i],4,36,21);
  snprintf(name,sizeof name,"ub820_room_keyword_%u_SLBL_A_16",i);rs.w.keytext[i]=rw_label(rs.w.foot,name,bx[i]+40,2,tw[i],24,0.0f);
 }
 rs.w.zeropix=rw_pix(rs.w.foot,"ub820_room_zero_SLBL_B_18",RO_PNG_DIR "key_guide_0.png",626,5,20,19);
 rs.w.zerotext=rw_label(rs.w.foot,"ub820_room_zero_lbl_SLBL_A_16",650,2,50,24,0.0f);
 rs.w.optpix=rw_pix(rs.w.foot,"ub820_room_opt_SLBL_B_18",RO_PNG_DIR "navi_option.png",704,5,19,19);
 rs.w.opttext=rw_label(rs.w.foot,"ub820_room_opt_lbl_SLBL_A_16",728,2,48,24,0.0f);
 rs.w.retpix=rw_pix(rs.w.foot,"ub820_room_ret_SLBL_B_18","/usr/dtvrec/pixmaps/ctk/png/rem_modoru_l2_flat.png",780,6,16,16);
 rs.w.rettext=rw_label(rs.w.foot,"ub820_room_ret_lbl_SLBL_A_16",800,2,62,24,0.0f);
 if(ub_register_window&&ub_register_window(rs.w.win)!=0)return -1;
 return 0;
}
static void ro_destroy(Widget *w){Widget x=*w;*w=0;if(x){unregister_window(x);gtk_widget_destroy(x);}}
static void ro_drop_panel(void){
 ro_destroy(&rs.w.pop);rs.w.pop_fixed=0;memset(rs.w.pw,0,sizeof rs.w.pw);
 ro_destroy(&rs.w.win);
 memset(&rs.w,0,sizeof rs.w);   /* every child widget went with its window */
}

/* ---- render ------------------------------------------------------------------------ */
static int ro_head_on(unsigned h);
static void ro_render_header(void){
 int x=ro_tab_x[rs.tab],w=ro_tab_w[rs.tab],base=6+30+2,focus=rs.focus==RF_HEADER;unsigned i;char t[64];
 for(i=0;i<3;i++){show_if(rs.w.tabf[i],focus&&rs.hsel==i);show_if(rs.w.tabw[i],!(focus&&rs.hsel==i));if(rs.w.tabw[i])gtk_widget_set_sensitive(rs.w.tabw[i],ro_head_on(i));}
 if(rs.w.scope_btn)gtk_widget_set_sensitive(rs.w.scope_btn,ro_head_on(RH_SCOPE));
 rw_move(rs.w.fixed,rs.w.tabframe[0],x-2,4,w+4,2);rw_move(rs.w.fixed,rs.w.tabframe[1],x-2,4,2,36);rw_move(rs.w.fixed,rs.w.tabframe[2],x+w,4,2,36);
 rw_move(rs.w.fixed,rs.w.tabframe[3],16,base+2,x-2-16,2);rw_move(rs.w.fixed,rs.w.tabframe[4],x+w+2,base+2,RO_W-16-(x+w+2),2);
 snprintf(t,sizeof t,"Applies to: %s",ro_scope_short[rs.scope]);rw_btext(rs.w.scope_btn,t);
 rw_state(rs.w.scope_btn,focus&&rs.hsel==RH_SCOPE?2:0);
 show_if(rs.w.out_pix,rs.output!=OUT_NONE);
 if(rs.output==OUT_HDR){rw_setpix(rs.w.out_pix,RO_PNG_DIR "navi_HDR.png");rw_move(rs.w.fixed,rs.w.out_pix,724,11,20,20);}
 else if(rs.output==OUT_DV){rw_setpix(rs.w.out_pix,RO_PNG_DIR "guibar_dolby_logo.png");rw_move(rs.w.fixed,rs.w.out_pix,720,13,26,16);}
 else{rw_setpix(rs.w.out_pix,RO_PNG_DIR "guibar_icon_hdmi_video.png");rw_move(rs.w.fixed,rs.w.out_pix,718,10,30,22);}
 /* C5: the only caption is the warning when the preview cannot be true */
 if(rs.output==OUT_SDR&&(rs.scope==2||rs.scope==3))rw_text(rs.w.out_lbl,rs.scope==2?"HDR in SDR":"DV in SDR");
 else rw_text(rs.w.out_lbl,rs.output==OUT_HDR?"HDR10":rs.output==OUT_DV?"DV":rs.output==OUT_SDR?"SDR":"");
 show_if(rs.w.usb_pix,rs.usb);
}
static int ro_brightness_pct(unsigned scope,unsigned *from){
 uint32_t f;int32_t v=rm_get(&ro_m.doc,scope,RMK_BRIGHTNESS,0,&f);
 if(from)*from=f;
 return v<0?100:v;   /* the player's own level is 100 % of it */
}
static void ro_render_footer(int h){
 char b[48];
 rw_move(rs.w.fixed,rs.w.foot,0,h-RO_FOOT_H,RO_W,RO_FOOT_H);
 snprintf(b,sizeof b,"Brightness %d%%",ro_brightness_pct(ro_bright_scope(),0));
 rw_text(rs.w.keytext[0],"Reset");rw_text(rs.w.keytext[1],b);
 if(rs.w.keytext[1])gtk_widget_set_sensitive(rs.w.keytext[1],ro_styles());
 snprintf(b,sizeof b,"Plate: %s",ro_plates[rs.plate]);rw_text(rs.w.keytext[2],b);
 snprintf(b,sizeof b,"Frame: %s",ro_frames[rs.frame<UB_SUB_ROOM_FRAMES?rs.frame:0]);rw_text(rs.w.keytext[3],b);
 rw_text(rs.w.zerotext,"Hide");rw_text(rs.w.opttext,"More");rw_text(rs.w.rettext,"Close");
}
static int ro_tile_on(unsigned i){
 if(i==RO_YOURS)return ro_styles()&&(ro_m.have_yours||ro_custom());
 return i==0||ro_styles();
}
static void ro_render_looks(int h){
 unsigned i,applied=ro_applied();char path[96],cap[48],n[160];int focus=rs.focus==RF_BODY;
 for(i=0;i<RO_TILES;i++){
  int on=ro_tile_on(i),f=focus&&rs.look_focus==i;
  /* Your style shows the look it was made from (its own render needs the engine) */
  unsigned base=i==RO_YOURS?(unsigned)ro_look():i;
  if(i==RO_YOURS&&!on)snprintf(path,sizeof path,RO_PNG "yours_D.png");
  else snprintf(path,sizeof path,RO_PNG "look%u_%s.png",base,on?"N":"X");
  rw_setpix(rs.w.tile[i],path);
  show_if(rs.w.tile_focus[i],f);
  show_if(rs.w.tile_digit[i],on);
  if(i==applied)snprintf(cap,sizeof cap,"\xe2\x97\x8f %s",i==RO_YOURS?"Your style":rm_looks[i].name);
  else ui_copy(cap,i==RO_YOURS?"Your style":rm_looks[i].name,sizeof cap);
  rw_text(rs.w.tile_cap[i],cap);
  if(rs.w.tile_cap[i])gtk_widget_set_sensitive(rs.w.tile_cap[i],on);
 }
 /* C10: no description; one notice line only for an exception */
 if(ro_notice_text(n,sizeof n)){rw_move(rs.w.fixed,rs.w.notice_w,16,h-RO_FOOT_H-RO_NOTICE_H-2,848,RO_NOTICE_H);rw_text(rs.w.notice_w,n);show_if(rs.w.notice_w,1);}
 else show_if(rs.w.notice_w,0);
}
static int ro_adj_on(unsigned i){return ro_styles()||i==RA_SIZE||i==RA_HEIGHT;}
/* ---- what can take the focus ----------------------------------------------------------
 * One rule per kind of control, used three ways: the drawing (the native insensitive look),
 * the arrows (a disabled control is skipped, as CTK skips an insensitive widget) and the
 * actions (nothing acts on one). The room's keys come through the FIFO, not CTK's focus
 * chain, so the room walks its own rows with these rules. */
static unsigned ro_group_keys(unsigned g,unsigned *ids){unsigned k,n=0;for(k=0;k<RM_KEYS;k++)if(rm_keys[k].group==g)ids[n++]=k;return n;}
static int ro_tab_on(unsigned t){return t!=RT_DETAILS||ro_styles();}   /* Details: only the look's keys */
static int ro_head_on(unsigned h){return h==RH_SCOPE?ro_styles():ro_tab_on(h);}   /* Classic's size and height have no scope */
static int ro_det_on(unsigned k){return ro_styles()&&!rm_inert(&ro_m.doc,ro_edit_scope(),k);}
static int ro_grp_on(unsigned g){unsigned ids[RM_KEYS],n=ro_group_keys(g,ids),i;for(i=0;i<n;i++)if(ro_det_on(ids[i]))return 1;return 0;}
static int ro_det_row_on(unsigned r){unsigned ids[RM_KEYS],n=ro_group_keys(rs.grp,ids);return r<n&&ro_det_on(ids[r]);}
/* The next enabled index after cur in dir (-1, +1) within [0,n); cur when there is none. */
static unsigned ro_step_on(unsigned cur,unsigned n,int dir,int (*on)(unsigned)){
 unsigned i=cur;
 if(cur>=n)return cur;
 while(dir<0?i>0:i+1<n){i=dir<0?i-1:i+1;if(on(i))return i;}
 return cur;
}
/* The enabled index nearest cur (below first); n when none is. */
static unsigned ro_near_on(unsigned cur,unsigned n,int (*on)(unsigned)){
 unsigned d;
 if(!n)return n;
 if(cur>=n)cur=n-1;
 if(on(cur))return cur;
 for(d=1;d<n;d++){if(cur+d<n&&on(cur+d))return cur+d;if(cur>=d&&cur-d<n&&on(cur-d))return cur-d;}
 return n;
}
/* The focus never rests on a disabled control, also when one becomes disabled under it (the
 * engine stops, a feature is switched off, the scope changes). */
static void ro_hud_key(unsigned key);
static void ro_move_key(unsigned key);
static void ro_focus_fix(void){
 unsigned ids[RM_KEYS],n,r;
 switch(rs.popup){
 case RP_HUD:if(!ro_styles())ro_hud_key(KEY_BACK);break;
 case RP_MOVE:if(!rs.move_classic&&!ro_styles())ro_move_key(KEY_BACK);break;
 case RP_FONT:
  if(!ro_styles())rs.popup=RP_NONE;
  else{r=ro_near_on(rs.pop_sel,ro_font_count(),ro_font_ok);rs.pop_sel=r<ro_font_count()?r:0;}
  break;
 case RP_COLOUR:if(!ro_styles()||(rs.tab==RT_DETAILS&&!ro_det_on(rs.colour_key)))rs.popup=RP_NONE;break;
 case RP_SCOPE:if(!ro_head_on(RH_SCOPE))rs.popup=RP_NONE;break;
 case RP_CONFIRM:if(rs.confirm_kind==RC_GROUP&&!ro_grp_on(rs.grp))rs.popup=RP_NONE;break;
 default:break;
 }
 if(!ro_tab_on(rs.tab)){rs.tab=RT_ADJUST;rs.focus=RF_HEADER;rs.hsel=RT_ADJUST;}
 if(rs.focus==RF_HEADER&&!ro_head_on(rs.hsel))rs.hsel=rs.tab;
 r=ro_near_on(rs.look_focus,RO_TILES,ro_tile_on);rs.look_focus=r<RO_TILES?r:0;
 r=ro_near_on(rs.adj_sel,RO_ADJ_ROWS,ro_adj_on);rs.adj_sel=r<RO_ADJ_ROWS?r:RA_SIZE;
 if(rs.tab!=RT_DETAILS)return;
 r=ro_near_on(rs.grp,RG_N,ro_grp_on);
 if(r==RG_N){rs.focus=RF_HEADER;rs.hsel=RT_DETAILS;return;}
 if(r!=rs.grp){rs.grp=r;rs.det_sel=rs.det_first=0;}
 if(rs.focus!=RF_BODY)return;
 n=ro_group_keys(rs.grp,ids);r=ro_near_on(rs.det_sel,n,ro_det_row_on);
 if(r==n)rs.focus=RF_GROUPS;else rs.det_sel=r;
}
static void ro_render_adjust(void){
 unsigned i,ps=ro_edit_scope();int focus=rs.focus==RF_BODY;char b[64];   /* the rows show the scope they edit */
 show_if(rs.w.notice_w,0);
 for(i=0;i<RO_ADJ_ROWS;i++){
  int f=focus&&rs.adj_sel==i,on=ro_adj_on(i);
  rw_state(rs.w.adj_name[i],f?2:0);if(rs.w.adj_name[i])gtk_widget_set_sensitive(rs.w.adj_name[i],on);
  show_if(rs.w.adj_la[i],f&&on);show_if(rs.w.adj_ra[i],f&&on);
  switch(i){
  case RA_FONT:{const char *fam;rm_get(&ro_m.doc,ps,RMK_FAMILY,&fam,0);rw_text(rs.w.adj_boxl[i],ro_font_name(fam));break;}
  case RA_SIZE:{int pct=ro_size_pct();snprintf(b,sizeof b,"%d%%",pct);rw_text(rs.w.adj_barv[i],b);{int lo,hi;ro_size_range(&lo,&hi);rw_bar_range(rs.w.adj_bar[i],pct,lo,hi);}rw_text(rs.w.adj_boxl[i],"");break;}
  case RA_BRIGHT:{unsigned bs=ro_bright_scope();int p=ro_brightness_pct(bs,0);
   snprintf(b,sizeof b,"%d%%",p);rw_text(rs.w.adj_barv[i],b);rw_bar_range(rs.w.adj_bar[i],p,0,100);rw_text(rs.w.adj_boxl[i],"");
   /* the row names the profile it edits, like the GREEN window */
   rw_btext(rs.w.adj_name[i],bs==RM_SCOPE_HDR?"Brightness  \xc2\xb7  HDR":bs==RM_SCOPE_DV?"Brightness  \xc2\xb7  DV":"Brightness");break;}
  case RA_EDGE:{rw_text(rs.w.adj_boxl[i],ro_edges[ro_edge(ps)]);break;}
  case RA_COLOUR:{int32_t c=rm_get(&ro_m.doc,ps,RMK_TEXT_COLOR,0,0);int ci=ro_colour_index((uint32_t)c);char sw[96];
   snprintf(sw,sizeof sw,RO_PNG "sw_%d.png",ci<0?0:ci);rw_setpix(rs.w.adj_sw[i],sw);rw_text(rs.w.adj_boxl[i],ro_colour_name((uint32_t)c,b,sizeof b));break;}
  default:rw_text(rs.w.adj_boxl[i],ro_height_text(b,sizeof b));break;
  }
 }
 rw_move(rs.w.adj_box[RA_COLOUR],rs.w.adj_boxl[RA_COLOUR],44,0,RO_BOX_W-52,26);
 /* C7: the card is the look's thumbnail, its name and how far you are from it */
 {char p[96],t[96];unsigned n=ro_changes();snprintf(p,sizeof p,RO_PNG "look%u_N.png",(unsigned)ro_look());rw_setpix(rs.w.card_tile,p);
  if(n)snprintf(t,sizeof t,"%s\n%u change%s",ro_custom()?"Your style":rm_looks[ro_look()].name,n,n==1?"":"s");
  else ui_copy(t,rm_looks[ro_look()].name,sizeof t);
  rw_text(rs.w.card_text,t);}
}
static int ro_bar_key(unsigned k){return (rm_keys[k].kind==RK_PCT&&k!=34)||k==RMK_BRIGHTNESS;}   /* opacities and brightness: 0..100 %; line spacing is not */
static void ro_render_details(void){
 unsigned ids[RM_KEYS],n=ro_group_keys(rs.grp,ids),i,es=ro_edit_scope();char b[64];int rows=rs.focus==RF_BODY;
 show_if(rs.w.notice_w,0);
 for(i=0;i<RG_N;i++){rw_state(rs.w.grp_btn[i],rs.focus==RF_GROUPS&&i==rs.grp?2:0);if(rs.w.grp_btn[i])gtk_widget_set_sensitive(rs.w.grp_btn[i],ro_grp_on(i));}
 rw_outline(rs.w.body[2],rs.w.grp_frame,14,(int)rs.grp*RO_ROW-2,148,RO_ROW_H+4);
 for(i=0;i<4;i++)show_if(rs.w.grp_frame[i],rows);
 if(rs.det_sel>=n)rs.det_sel=n?n-1:0;
 if(rs.det_sel<rs.det_first)rs.det_first=rs.det_sel;
 if(rs.det_sel>=rs.det_first+RO_DET_ROWS)rs.det_first=rs.det_sel-RO_DET_ROWS+1;
 for(i=0;i<RO_DET_ROWS;i++){
  unsigned r=rs.det_first+i,k;uint32_t from;const char *fam;int32_t v;int f,on;
  if(r>=n){show_if(rs.w.det_name[i],0);show_if(rs.w.det_box[i],0);show_if(rs.w.det_chk[i],0);show_if(rs.w.det_mark[i],0);show_if(rs.w.det_la[i],0);show_if(rs.w.det_ra[i],0);continue;}
  k=ids[r];f=rows&&r==rs.det_sel;on=ro_det_on(k);
  v=rm_get(&ro_m.doc,es,k,&fam,&from);
  /* a key that cannot show now is drawn disabled, value and all, and never focused */
  show_if(rs.w.det_name[i],1);rw_state(rs.w.det_name[i],f?2:0);
  if(rs.w.det_name[i])gtk_widget_set_sensitive(rs.w.det_name[i],on);
  if(rs.w.det_box[i])gtk_widget_set_sensitive(rs.w.det_box[i],on);
  if(rs.w.det_chk[i])gtk_widget_set_sensitive(rs.w.det_chk[i],on);
  rw_btext(rs.w.det_name[i],k==RMK_MARGIN_V?(ro_anchor_top()?"From top":"From bottom"):rm_keys[k].label);   /* the bottom margin says from where it counts */
  show_if(rs.w.det_box[i],1);show_if(rs.w.det_sw[i],0);show_if(rs.w.det_bar[i],0);show_if(rs.w.det_barv[i],0);show_if(rs.w.det_chk[i],0);
  show_if(rs.w.det_la[i],f&&rm_keys[k].kind!=RK_BOOL);show_if(rs.w.det_ra[i],f&&rm_keys[k].kind!=RK_BOOL);
  if(rm_keys[k].kind==RK_BOOL){
   char p[96];snprintf(p,sizeof p,RO_PNG_DIR "chkbox_%s_%s.png",v?"on":"off",f?"fcson":"fcsoff");
   rw_setpix(rs.w.det_chk[i],p);show_if(rs.w.det_chk[i],1);rw_text(rs.w.det_boxl[i],"");
  }else if(ro_bar_key(k)){   /* C1: bounded 0..100 % */
   if(v<0)ui_copy(b,"Player's",sizeof b);else snprintf(b,sizeof b,"%d%%",(int)v);rw_text(rs.w.det_boxl[i],"");rw_bar_range(rs.w.det_bar[i],v<0?100:v,rm_keys[k].min<0?0:rm_keys[k].min,rm_keys[k].max);rw_text(rs.w.det_barv[i],b);show_if(rs.w.det_bar[i],1);show_if(rs.w.det_barv[i],1);
  }else if(rm_keys[k].kind==RK_COLOR){
   int ci=ro_colour_index((uint32_t)v);char p[96],nm[24];snprintf(p,sizeof p,RO_PNG "sw_%d.png",ci<0?9:ci);rw_setpix(rs.w.det_sw[i],p);show_if(rs.w.det_sw[i],1);
   snprintf(b,sizeof b,"      %s",ro_colour_name((uint32_t)v,nm,sizeof nm));rw_text(rs.w.det_boxl[i],b);
  }else rw_text(rs.w.det_boxl[i],ro_friendly(k,v,fam,b,sizeof b));
  /* the white dot: this scope has its own value */
  show_if(rs.w.det_mark[i],from==es);
 }
 if(rs.w.det_scroll){
  if(n>RO_DET_ROWS){void *adj=gtk_adjustment_new((float)rs.det_first,0.0f,(float)n,1.0f,(float)RO_DET_ROWS,(float)RO_DET_ROWS);if(adj)gtk_range_set_adjustment(cast(rs.w.det_scroll,gtk_range_get_type()),adj);gtk_widget_show(rs.w.det_scroll);}
  else gtk_widget_hide(rs.w.det_scroll);
 }
 /* C8: the enthusiast's bridge to the file, bare */
 if(rows&&rs.det_sel<n){
  unsigned k=ids[rs.det_sel];char v[64],t[200];
  rm_get_text(&ro_m.doc,es,k,v,sizeof v,0);
  snprintf(t,sizeof t,"[style%s]  %s = %s",es==RM_SCOPE_HDR?".hdr":es==RM_SCOPE_DV?".dv":es==RM_SCOPE_SDR?".sdr":"",rm_keys[k].name,v);
  rw_text(rs.w.det_info,t);
 }else rw_text(rs.w.det_info,"");
}

/* ---- lists and windows inside the panel, above the key bar ---- */
static Widget ro_popup_window(int x,int y,int w,int h,const char *fixed_style){
 rs.w.pop=CTK_window_new();if(!rs.w.pop)return 0;
 gtk_widget_set_name(rs.w.pop,"ub820_room_pop_window_CmnE_18");CTK_window_set_layer(cast(rs.w.pop,CTK_window_get_type()),3);
 rs.w.pop_fixed=CTK_fixed_new();if(!rs.w.pop_fixed)return 0;
 gtk_widget_set_name(rs.w.pop_fixed,fixed_style);CTK_fixed_set_shape(cast(rs.w.pop_fixed,CTK_fixed_get_type()),3);CTK_fixed_set_alpha(cast(rs.w.pop_fixed,CTK_fixed_get_type()),255);
 gtk_widget_set_usize(rs.w.pop_fixed,w,h);gtk_container_add(cast(rs.w.pop,gtk_container_get_type()),rs.w.pop_fixed);gtk_widget_show(rs.w.pop_fixed);
 gtk_widget_set_uposition(rs.w.pop,x,y);gtk_widget_set_usize(rs.w.pop,w,h);
 if(ub_register_window&&ub_register_window(rs.w.pop)!=0)return 0;
 return rs.w.pop_fixed;
}
#define RO_POP_X (RO_X+RO_BOX_X-6)
#define RO_POP_W (RO_W-RO_BOX_X+6-8)
#define RO_POP_TOP 42
#define RO_POP_H (RO_H_FULL-RO_FOOT_H-4-RO_POP_TOP)
/* Fonts: the player's, then the stick's (from the font index); C9: two lines of facts. */
static void ro_popup_font(void){
 static const char *const sections[3]={"Built into the player","Come with UB820 Helper","On your USB stick (sub/fonts)"};
 Widget f;unsigned i,n=0,line,first,sel_line=0,cnt=0,kind[RO_USER_FONTS+16],idx[RO_USER_FONTS+16];char name[64],facts[160];const char *title;
 for(i=0;i<ro_font_count();i++){
  if(i==0||i==UB_ST_ROM_FONTS||i==RO_FIRST_USER){kind[cnt]=1;idx[cnt++]=i==0?0:i==UB_ST_ROM_FONTS?1:2;}
  if(i==rs.pop_sel)sel_line=cnt;
  kind[cnt]=0;idx[cnt++]=i;
 }
 if(!rs.user_fonts){kind[cnt]=1;idx[cnt++]=2;kind[cnt]=2;idx[cnt++]=0;}
 first=sel_line>5?sel_line-5:0;if(first+8>cnt)first=cnt>8?cnt-8:0;
 f=ro_popup_window(RO_POP_X,ro_py()+RO_POP_TOP,RO_POP_W,RO_POP_H,"ub820_room_pop_fixed_CmnP_18");if(!f)return;
 ro_frame(f,RO_POP_W,RO_POP_H);
 for(line=first;line<cnt&&line<first+8;line++){
  int y=10+(int)(line-first)*28;
  if(kind[line]==1){snprintf(name,sizeof name,"ub820_room_pop_sect_%u_SLBL_A_16",line);rs.w.pw[n]=rw_label(f,name,14,y+2,330,24,0.0f);rw_text(rs.w.pw[n++],sections[idx[line]]);}
  else if(kind[line]==2){rs.w.pw[n]=rw_label(f,"ub820_room_pop_nofonts_SLBL_A_16",26,y,330,24,0.0f);rw_text(rs.w.pw[n++],"No fonts in sub/fonts.");}
  else{
   i=idx[line];snprintf(name,sizeof name,"ub820_room_pop_font_%u_SBTN_A_18",i);rs.w.pw[n]=rw_button(f,name,14,y,330,26);
   if(i<RO_FIRST_USER)rw_btext(rs.w.pw[n],ro_font_name(ro_font_family(i)));
   else{const struct ro_font *u=&rs.fonts[i-RO_FIRST_USER];char t[140];if(u->ok)rw_btext(rs.w.pw[n],u->name);else{snprintf(t,sizeof t,"%s: %s",u->file,u->reason);rw_btext(rs.w.pw[n],t);}}
   rw_state(rs.w.pw[n],i==rs.pop_sel?2:0);if(!ro_font_ok(i)&&rs.w.pw[n])gtk_widget_set_sensitive(rs.w.pw[n],0);n++;
  }
 }
 if(cnt>8){void *adj=gtk_adjustment_new((float)first,0.0f,(float)cnt,1.0f,8.0f,8.0f);Widget sb=adj?CTK_vscrollbar_new(adj):0;if(sb){rw_put(f,sb,"ub820_room_pop_scroll_ScrA_18",350,10,10,220);rs.w.pw[n++]=sb;}}
 /* C9: two lines of facts; a Helper font not on the stick says where it belongs */
 if(rs.pop_sel<UB_ST_ROM_FONTS)snprintf(facts,sizeof facts,"%s\nPolish: yes",strrchr(ro_rom_fonts[rs.pop_sel].file,'/')+1);
 else if(rs.pop_sel<RO_FIRST_USER){unsigned k=rs.pop_sel-UB_ST_ROM_FONTS;
  if(rs.bundled>>k&1u)snprintf(facts,sizeof facts,"%s\nPolish: yes",ro_bundled_fonts[k].file);
  else snprintf(facts,sizeof facts,"Not on the stick:\n" UB_ST_BUNDLED_FONT_DIR "/%s",ro_bundled_fonts[k].file);}
 else{const struct ro_font *u=&rs.fonts[rs.pop_sel-RO_FIRST_USER];snprintf(facts,sizeof facts,"%s\nPolish: %s",u->file,u->polish?"yes":"no");}
 title=ro_font_name(ro_font_family(rs.pop_sel));
 rs.w.pw[n]=rw_label(f,"ub820_room_pop_finfo_t_SLBL_A_18",376,10,250,26,0.0f);rw_text(rs.w.pw[n++],title);
 rs.w.pw[n]=rw_label(f,"ub820_room_pop_finfo_SLBL_A_16",376,40,250,48,0.0f);if(rs.w.pw[n])gtk_misc_set_alignment(cast(rs.w.pw[n],gtk_misc_get_type()),0.0f,0.0f);
 rw_text(rs.w.pw[n++],facts);
 gtk_widget_show(rs.w.pop);
}
/* Colour: 12 swatches and "Mix my own..."; the mixer is three R/G/B bars in the same window;
 * the subtitle itself shows the colour. */
static void ro_popup_colour(void){
 Widget f;unsigned i;char name[64],p[96],t[64];
 f=ro_popup_window(RO_POP_X,ro_py()+RO_POP_TOP,RO_POP_W,RO_POP_H,"ub820_room_pop_fixed_CmnP_18");if(!f)return;
 ro_frame(f,RO_POP_W,RO_POP_H);
 if(!rs.mixer){
  for(i=0;i<12;i++){
   int c=(int)(i<6?i:i-6),r=i<6?0:1;
   snprintf(name,sizeof name,"ub820_room_pop_swf_%u_Navi_BtnB_e_18",i);
   if(i==rs.pop_sel)rs.w.pw[14+i]=rw_focus(f,name,16+c*62-4,14+r*52-4,64,50);
   snprintf(name,sizeof name,"ub820_room_pop_sw_%u_SLBL_B_18",i);snprintf(p,sizeof p,RO_PNG "pal_%u.png",i);
   rs.w.pw[i]=rw_pix(f,name,p,16+c*62,14+r*52,56,42);
  }
  rs.w.pw[12]=rw_label(f,"ub820_room_pop_cname_SLBL_A_18",16,126,300,26,0.0f);
  if(rs.pop_sel<12){snprintf(t,sizeof t,"%s   #%06X",ro_colours[rs.pop_sel].name,(unsigned)ro_colours[rs.pop_sel].rgb);rw_text(rs.w.pw[12],t);}
  rs.w.pw[13]=rw_button(f,"ub820_room_pop_custom_SBTN_A_18",16,164,220,28);rw_btext(rs.w.pw[13],"Mix my own...");rw_state(rs.w.pw[13],rs.pop_sel==12?2:0);
 }else{
  static const char *const ch[3]={"Red","Green","Blue"};
  rs.w.pw[0]=rw_label(f,"ub820_room_pop_mix_t_SLBL_A_18",16,10,300,26,0.0f);rw_text(rs.w.pw[0],"Mix my own");
  for(i=0;i<3;i++){
   int y=46+(int)i*RO_ROW;Widget box,v=0;
   snprintf(name,sizeof name,"ub820_room_pop_mixch_%u_SBTN_A_18",i);rs.w.pw[1+i]=rw_button(f,name,16,y,110,RO_ROW_H);rw_btext(rs.w.pw[1+i],ch[i]);rw_state(rs.w.pw[1+i],rs.mix_sel==i?2:0);
   snprintf(name,sizeof name,"ub820_room_pop_mixbox_%u_SWIN_A_18",i);box=rw_vbox(f,name,148,y+2,340,26,0);
   snprintf(name,sizeof name,"ub820_room_pop_mixbar_%u_PrgA_18",i);rs.w.pw[4+i]=rw_bar(box,name,260,&v,340);snprintf(t,sizeof t,"%d",rs.mix[i]);rw_text(v,t);
   rw_bar_range(rs.w.pw[4+i],rs.mix[i],0,255);
   if(rs.mix_sel==i){rs.w.pw[7]=rw_pix(f,"ub820_room_pop_mixla_SLBL_B_18",RO_PNG_DIR "icon_chap_left_f.png",134,y+7,8,15);rs.w.pw[8]=rw_pix(f,"ub820_room_pop_mixra_SLBL_B_18",RO_PNG_DIR "icon_chap_right_f.png",494,y+7,8,15);}
  }
  rs.w.pw[9]=rw_label(f,"ub820_room_pop_mixhex_SLBL_A_18",16,154,300,26,0.0f);snprintf(t,sizeof t,"#%02X%02X%02X",rs.mix[0],rs.mix[1],rs.mix[2]);rw_text(rs.w.pw[9],t);
 }
 gtk_widget_show(rs.w.pop);
}
/* h: the window height, ending on a row boundary of the panel under it */
static void ro_popup_list(const char *const *rows,unsigned n,int x,int y,int w,int h){
 Widget f;unsigned i;char name[64];
 f=ro_popup_window(x,y,w+20,h?h:10+(int)n*35+6,"ub820_list_fixed_SWIN_C_18");if(!f)return;
 for(i=0;i<n&&i<40;i++){
  snprintf(name,sizeof name,"ub820_room_list_%u_SBTN_A_18",i);rs.w.pw[i]=rw_button(f,name,10,10+(int)i*35,w,31);
  rw_btext(rs.w.pw[i],rows[i]);rw_state(rs.w.pw[i],i==rs.pop_sel?2:0);
 }
 gtk_widget_show(rs.w.pop);
}
static void ro_popup_scope(void){
 static char r[RM_SCOPES][64];const char *rows[RM_SCOPES];unsigned i;
 for(i=0;i<RM_SCOPES;i++){
  int now=(i==2&&rs.output==OUT_HDR)||(i==3&&rs.output==OUT_DV)||(i==1&&rs.output==OUT_SDR);
  snprintf(r[i],sizeof r[i],"%s%s%s%s",i==rs.scope?"\xe2\x97\x8f ":"",ro_scope_name[i],now?"  (now)":"",i&&rm_own_keys(&ro_m.doc,RM_SCOPE_BASE+i,RM_KEYS)?"  +":"");
  rows[i]=r[i];
 }
 ro_popup_list(rows,RM_SCOPES,RO_X+RO_W-8-330,ro_py()+RO_POP_TOP,310,RO_BODY_Y+5*RO_ROW-6-RO_POP_TOP);
}
/* OPTION: the room's tools, inside the panel; RETURN closes, RED resets. */
static unsigned ro_tools(const char **rows){
 static char r[6][64];unsigned n=0;
 snprintf(r[0],64,"Plate: %s",ro_plates[rs.plate]);snprintf(r[1],64,"Picture shape: %s",ro_frames[rs.frame<UB_SUB_ROOM_FRAMES?rs.frame:0]);
 snprintf(r[2],64,"Sample text: %s",ro_samples[rs.sample]);ui_copy(r[3],rs.compare?"Show my change":"Compare with saved",64);
 ui_copy(r[4],"Back to Classic...",64);ui_copy(r[5],"Rescan fonts",64);
 for(n=0;n<(rs.font_index?6u:5u);n++)rows[n]=r[n];
 return n;
}
/* six rows fill the panel down to the key bar; five (no font service) end on the panel's
 * sixth row boundary, so no row under the list is cut in half */
static void ro_popup_tools(void){const char *rows[6];unsigned n=ro_tools(rows);ro_popup_list(rows,n,RO_X+RO_W-8-300,ro_py()+RO_POP_TOP,280,n==6?RO_H_FULL-RO_FOOT_H-4-RO_POP_TOP:RO_BODY_Y+6*RO_ROW-RO_POP_TOP);}
static unsigned ro_group_own(unsigned g){unsigned ids[RM_KEYS],n=ro_group_keys(g,ids),i,c=0;int s=rm_sc(ro_edit_scope());for(i=0;i<n;i++)if(rm_bit(ro_m.doc.set[s],ids[i]))c++;return c;}
static void ro_popup_confirm(void){
 Widget f=ro_popup_window(RO_X+220,ro_py()+80,440,150,"ub820_room_pop_fixed_CmnP_18");char t[160];if(!f)return;ro_frame(f,440,150);
 rs.w.pw[0]=rw_label(f,"ub820_room_conf_t_SLBL_A_18",20,12,400,28,0.0f);
 rs.w.pw[1]=rw_label(f,"ub820_room_conf_d_SLBL_A_16",20,44,400,26,0.0f);
 if(rs.confirm_kind==RC_CLASSIC){rw_text(rs.w.pw[0],"Back to Classic?");rw_text(rs.w.pw[1],"Every change and profile setting goes.");}
 else{unsigned c=ro_group_own(rs.grp);
  snprintf(t,sizeof t,"Reset %s for %s?",ro_group_name[rs.grp],ro_scope_short[rs.scope]);rw_text(rs.w.pw[0],t);
  snprintf(t,sizeof t,"%u setting%s go%s back to %s.",c,c==1?"":"s",c==1?"es":"",rs.scope?"All screens":"the look");rw_text(rs.w.pw[1],t);}
 rs.w.pw[2]=rw_button(f,"ub820_room_conf_yes_SBTN_A_18",20,100,190,30);rw_btext(rs.w.pw[2],rs.confirm_kind==RC_CLASSIC?"Back to Classic":"Reset");
 rs.w.pw[3]=rw_button(f,"ub820_room_conf_no_SBTN_A_18",230,100,190,30);rw_btext(rs.w.pw[3],"Cancel");
 rw_state(rs.w.pw[2],rs.pop_sel==0?2:0);rw_state(rs.w.pw[3],rs.pop_sel==1?2:0);
 gtk_widget_show(rs.w.pop);
}
/* GREEN and Height's move mode: External Subtitles' slim window at the top, the
 * panel hidden. GREEN has the filled bar in a value box; Height is signed, no bar. */
static void ro_popup_hud(int move){
 Widget f=ro_popup_window(HUD_X,HUD_Y,HUD_W,HUD_H,"ub820_brightness_fixed_CmnP_18");char t[96];if(!f)return;
 rs.w.pw[0]=rw_label(f,"ub820_brightness_title_SLBL_A_18",16,6,250,26,0.0f);
 rs.w.pw[1]=rw_label(f,"ub820_brightness_value_SLBL_A_18",250,6,234,26,1.0f);
 if(!move){
  unsigned bs=rs.hud_scope;int p=ro_brightness_pct(bs,0);Widget box;
  snprintf(t,sizeof t,"Text brightness  \xc2\xb7  %s",bs==RM_SCOPE_HDR?"HDR":bs==RM_SCOPE_DV?"Dolby Vision":"SDR");rw_text(rs.w.pw[0],t);
  if(p==100)ui_copy(t,"Original (100%)",sizeof t);else snprintf(t,sizeof t,"%d%%",p);rw_text(rs.w.pw[1],t);
  box=rw_vbox(f,"ub820_brightness_box_SWIN_A_18",20,34,460,24,0);
  rs.w.pw[2]=box?rw_put(box,CTK_progressbar_new(),"ub820_brightness_bar_PrgA_18",6,6,448,12):0;rw_bar_range(rs.w.pw[2],p,0,100);
  {unsigned n=6;int x=kg_hint(f,rs.w.pw,&n,48,16,64,KG_LEFTRIGHT,"1%",1);x=kg_hint(f,rs.w.pw,&n,48,x,64,KG_UPDOWN,"10%",1);
   x=kg_hint(f,rs.w.pw,&n,48,x,64,KG_OK,"Save",1);kg_hint(f,rs.w.pw,&n,48,x,64,KG_RETURN,"Cancel",1);
   kg_colkey(f,rs.w.pw,&n,48,372,64,"colkey_C.png","Original",1);}
 }else{
  unsigned n=6;int x;
  rw_text(rs.w.pw[0],"Height");rw_text(rs.w.pw[1],ro_height_text_in(t,sizeof t,rs.move_scope,rs.move_classic));
  x=kg_hint(f,rs.w.pw,&n,48,16,64,KG_UPDOWN,"Move",1);x=kg_hint(f,rs.w.pw,&n,48,x,64,KG_OK,"Save",1);kg_hint(f,rs.w.pw,&n,48,x,64,KG_RETURN,"Cancel",1);
 }
 gtk_widget_show(rs.w.pop);
}
static void ro_popup_render(void){
 ro_destroy(&rs.w.pop);rs.w.pop_fixed=0;memset(rs.w.pw,0,sizeof rs.w.pw);
 switch(rs.popup){
 case RP_FONT:ro_popup_font();break;
 case RP_COLOUR:ro_popup_colour();break;
 case RP_SCOPE:ro_popup_scope();break;
 case RP_TOOLS:ro_popup_tools();break;
 case RP_CONFIRM:ro_popup_confirm();break;
 case RP_HUD:ro_popup_hud(0);break;
 case RP_MOVE:ro_popup_hud(1);break;
 default:
  if(rs.compare){   /* C8: a native banner, two words */
   Widget f=ro_popup_window(40,24,200,34,"ub820_room_banner_fixed_Banner_CmnB_18");
   if(f){rs.w.pw[0]=rw_label(f,"ub820_room_banner_lbl_Banner_CmnB_18",12,2,180,30,0.0f);rw_text(rs.w.pw[0],"Saved look");gtk_widget_show(rs.w.pop);}
  }
  break;
 }
}

static void room_close(void);
static void ro_render(void){
 unsigned i;int h;
 if(!rs.open)return;
 ro_focus_fix();
 rs.dock_bottom=ro_styles()&&ro_anchor_top()&&!rm_classic_place(&ro_m.doc,ro_preview_scope());
 if(!rs.w.win||rs.built_h!=ro_panel_h()){
  ro_drop_panel();
  if(ro_build()!=0){rs.render_failed=1;if(!rs.opening)ov_end(rs.gen,UB_OV_END_LOST,0);return;}   /* no panel: the room ends through the slot */
 }
 h=ro_panel_h();
 gtk_widget_set_uposition(rs.w.win,RO_X,rs.dock_bottom?540-RO_Y-h:RO_Y);gtk_widget_set_usize(rs.w.win,RO_W,h);gtk_widget_set_usize(rs.w.fixed,RO_W,h);
 if(rs.clean||rs.compare||rs.popup==RP_HUD||rs.popup==RP_MOVE)gtk_widget_hide(rs.w.win);else gtk_widget_show(rs.w.win);
 for(i=0;i<RT_TABS;i++){rw_move(rs.w.fixed,rs.w.body[i],0,RO_BODY_Y,RO_W,h-RO_BODY_Y-RO_FOOT_H-2);show_if(rs.w.body[i],i==rs.tab);}
 ro_render_header();ro_render_footer(h);
 if(rs.tab==RT_LOOKS)ro_render_looks(h);else if(rs.tab==RT_ADJUST)ro_render_adjust();else ro_render_details();
 if(!rs.clean)ro_popup_render();else{ro_destroy(&rs.w.pop);rs.w.pop_fixed=0;memset(rs.w.pw,0,sizeof rs.w.pw);}
 ro_write_preview();
}

/* ---- open / close -------------------------------------------------------------------- */
/* The look from the helper's files, unless the room still has one of its own (an edit not
 * yet confirmed, a request in flight): then that is kept. */
static void ro_load(void){
 unsigned gen;uint32_t ep;int usb,fp=RO_CLASSIC_FP,pos=RO_CLASSIC_POS,rc;
 if(ro_read_style_status(&gen,&ep,&usb,&fp,&pos)){ro_m.generation=gen;ro_m.gen_ep=ep;rs.usb=usb;}
 /* parts engage admitted and not yet saved are the room's own work too (the re-send) */
 if(ro_m.loaded&&(ro_m.wait||ro_m.dirty||ro_m.dirty_yours||ro_m.retry||ro_m.look_error||ro_m.unsaved))return;
 ro_m.loaded=1;ro_m.dirty=ro_m.dirty_yours=0;ro_m.retry=0;ro_m.look_error=0;ro_m.refused=0;ro_m.stale_epoch=0;
 ro_m.base=ro_m.generation;ro_m.base_ep=ro_m.gen_ep;ro_m.hold=0;ro_m.resend_whole=0;
 ro_m.font_percent=ro_m.saved_fp=fp;ro_m.position=ro_m.saved_pos=pos;
 rc=ro_load_doc(&ro_m.doc,RO_DOC_LOOK);
 ro_base_ok=!rc;if(!rc){memcpy(ro_base_text,ro_text,ro_text_n);ro_base_n=ro_text_n;}   /* the published bytes, before ro_text is reused */
 /* a look the room cannot read is never written over: Classic only, the file kept (the
  * stick's own copy is guarded by engage's style owner: a flush reads it before it writes) */
 ro_m.doc_locked=rc!=0;ro_m.lock_wait=rc==RO_DOC_UNREADABLE;
 ro_m.look_hash=rc?0:ro_doc_hash(&ro_m.doc);
 ro_m.known_gen=ro_m.generation;ro_m.known_ep=ro_m.gen_ep;ro_sent_unknown=0;
 ro_m.yours_valid=0;
 ro_m.have_yours=ro_custom()||ro_doc_exists(RO_DOC_YOURS);
}
/* The room is a modal of the overlay manager: room_open asks the slot, the slot calls
 * room_opened; room_close asks the slot (ov_end), the slot calls room_closed, the one place the
 * room's panel goes. */
static void room_teardown(int save){
 if(!rs.open)return;
 rs.open=0;rs.gen=0;   /* closed first: a save that rebases never draws the closing room */
 rs.popup=RP_NONE;rs.clean=rs.compare=0;
 if(save)ro_save();   /* or, with a request in flight, from the timer once it is answered */
 ro_drop_panel();
 sub_link_room_stop();
}
static void room_close(void){if(rs.open)ov_end(rs.gen,UB_OV_END_USER,0);}
int room_shown(void){return rs.open;}
static int room_adjust_arg;
/* adjust: open on the Adjust tab with the focus on Brightness (the GREEN window's "more") */
static int room_opened(void *self,uint32_t gen){
 int adjust=room_adjust_arg;
 (void)self;
 memset(&rs,0,sizeof rs);
 ro_assets_ready();ro_environment();ro_read_fonts();ro_load();
 rs.plate=rs.film?0:1;rs.tab=adjust?RT_ADJUST:RT_LOOKS;rs.adj_sel=adjust?RA_BRIGHT:0;rs.focus=RF_BODY;rs.look_focus=ro_applied();
 rs.open=1;rs.gen=gen;
 rs.opening=1;rs.render_failed=0;
 ro_render();
 rs.opening=0;
 if(!rs.render_failed)return 0;
 /* atomic: nothing of a room that could not open stays (no draft was edited: no save) */
 ro_drop_panel();rs.open=0;rs.gen=0;sub_link_room_stop();
 return -1;
}
static void room_key_cb(void *self,uint32_t gen,uint32_t key,struct ub_ov_action *act);
/* every end saves the draft */
static void room_closed(void *self,uint32_t gen,uint32_t end){(void)self;(void)end;if(rs.open&&rs.gen==gen)room_teardown(1);}
static const struct ub_ov_modal room_modal={UB_OV_KIND_ROOM,room_opened,room_key_cb,room_closed,0};
const struct ub_ov_modal *room_modal_for(int adjust){room_adjust_arg=adjust;return &room_modal;}
void room_open(int adjust){(void)ub_ov_open(&ovm,room_modal_for(adjust),UB_OV_REPLACE);}
/* The Helper row's value: the look in use. */
const char *room_summary(void){
 static char b[48];int l;
 if(rs.open)return ro_custom()?"Your style":rm_looks[ro_look()].name;
 if(ro_load_doc(&ro_scratch,RO_DOC_LOOK)!=0)return "Classic";
 l=rm_look_find(ro_scratch.preset);
 {unsigned s;for(s=RM_SCOPE_BASE;s<=RM_SCOPE_DV;s++)if(rm_own_keys(&ro_scratch,s,RMK_BRIGHTNESS))return "Your style";}
 ui_copy(b,rm_looks[l<0?0:l].name,sizeof b);return b;
}

/* ---- keys (all through the FIFO; playback keys never come here) ------------------------ */
static void ro_open_list(unsigned kind);
static void ro_details_key(unsigned key){
 unsigned ids[RM_KEYS],n=ro_group_keys(rs.grp,ids),k,es=ro_edit_scope();
 if(rs.det_sel>=n||!ro_det_on(ids[rs.det_sel]))return;   /* never on a disabled key */
 k=ids[rs.det_sel];
 if(rm_keys[k].kind==RK_COLOR){rs.popup=RP_COLOUR;rs.mixer=0;{int c=ro_colour_index((uint32_t)ro_get(es,k));rs.pop_sel=c<0?12u:(unsigned)c;}rs.colour_key=k;return;}
 if(rm_keys[k].kind==RK_FAMILY){ro_open_list(RP_FONT);return;}
 if(!rm_step(&ro_m.doc,es,k,key==KEY_LEFT?-1:1)){
  if(k!=RMK_BRIGHTNESS&&k!=RMK_TEXT_COLOR&&k!=RMK_OUTLINE_MODE&&rm_keys[k].group!=RG_ADV&&k!=RMK_SIZE_MODE&&k!=RMK_SIZE)ro_to_styled(es);
  if(k==RMK_ANCHOR&&rm_classic_place(&ro_m.doc,es))rm_set_text(&ro_m.doc,es,RMK_GEOMETRY,"canvas");
  ro_changed();
 }
}
static void ro_open_list(unsigned kind){
 unsigned es=ro_edit_scope();
 rs.popup=kind;rs.mixer=0;
 if(kind==RP_FONT){const char *fam;unsigned i;rm_get(&ro_m.doc,es,RMK_FAMILY,&fam,0);rs.pop_sel=0;
  for(i=0;i<ro_font_count();i++)if(!strcmp(ro_font_family(i),fam))rs.pop_sel=i;}
 if(kind==RP_COLOUR){int c=ro_colour_index((uint32_t)ro_get(es,RMK_TEXT_COLOR));rs.pop_sel=c<0?12u:(unsigned)c;rs.colour_key=RMK_TEXT_COLOR;}
}
static void ro_popup_key(unsigned key){
 unsigned n=rs.popup==RP_FONT?ro_font_count():rs.popup==RP_SCOPE?RM_SCOPES:rs.popup==RP_TOOLS?(rs.font_index?6u:5u):2u,es=ro_edit_scope();
 if(rs.popup==RP_COLOUR&&rs.mixer){
  if(key==KEY_UP&&rs.mix_sel)rs.mix_sel--;else if(key==KEY_DOWN&&rs.mix_sel<2)rs.mix_sel++;
  else if(key==KEY_LEFT||key==KEY_RIGHT){int v=rs.mix[rs.mix_sel]+(key==KEY_RIGHT?5:-5);rs.mix[rs.mix_sel]=v<0?0:v>255?255:v;}
  else if(key==KEY_OK){if(!ro_apply_colour(&ro_m.doc,es,rs.colour_key,(uint32_t)(rs.mix[0]<<16|rs.mix[1]<<8|rs.mix[2])))ro_changed();rs.mixer=0;rs.popup=RP_NONE;}
  else if(key==KEY_BACK){rs.mixer=0;rs.pop_sel=12;}
  return;
 }
 if(rs.popup==RP_COLOUR){
  if(rs.pop_sel==12){if(key==KEY_UP)rs.pop_sel=6;}
  else if(key==KEY_LEFT&&rs.pop_sel!=0&&rs.pop_sel!=6)rs.pop_sel--;
  else if(key==KEY_RIGHT&&rs.pop_sel!=5&&rs.pop_sel!=11)rs.pop_sel++;
  else if(key==KEY_DOWN)rs.pop_sel=rs.pop_sel<6?rs.pop_sel+6:12;
  else if(key==KEY_UP&&rs.pop_sel>=6)rs.pop_sel-=6;
  if(key==KEY_OK&&rs.pop_sel==12){int32_t c=ro_get(es,rs.colour_key);rs.mixer=1;rs.mix_sel=0;rs.mix[0]=c>>16&255;rs.mix[1]=c>>8&255;rs.mix[2]=c&255;return;}
  if(key==KEY_OK&&rs.pop_sel<12){if(!ro_apply_colour(&ro_m.doc,es,rs.colour_key,ro_colours[rs.pop_sel].rgb))ro_changed();rs.popup=RP_NONE;return;}
 }
 else if(rs.popup==RP_CONFIRM){if(key==KEY_LEFT||key==KEY_RIGHT)rs.pop_sel^=1u;}
 else if(key==KEY_UP){do rs.pop_sel=rs.pop_sel?rs.pop_sel-1:n-1;while(rs.popup==RP_FONT&&!ro_font_ok(rs.pop_sel)&&rs.pop_sel);}
 else if(key==KEY_DOWN){do rs.pop_sel=rs.pop_sel+1<n?rs.pop_sel+1:0;while(rs.popup==RP_FONT&&!ro_font_ok(rs.pop_sel)&&rs.pop_sel);}
 if(key==KEY_OK){
  unsigned kind=rs.popup;rs.popup=RP_NONE;
  if(kind==RP_FONT&&ro_font_ok(rs.pop_sel)&&!ro_apply_font(&ro_m.doc,es,ro_font_family(rs.pop_sel)))ro_changed();
  if(kind==RP_SCOPE&&rs.pop_sel<RM_SCOPES)rs.scope=rs.pop_sel;
  if(kind==RP_CONFIRM&&rs.pop_sel==0){
   if(rs.confirm_kind==RC_CLASSIC){
    unsigned s,k;
    if(ro_styles()){
     if(ro_custom())ro_stash_yours();
     for(s=RM_SCOPE_BASE;s<=RM_SCOPE_DV;s++)for(k=0;k<RM_KEYS;k++)if(rm_from(&ro_m.doc,s,k)==s)rm_unset(&ro_m.doc,s,k);
     rm_set_preset(&ro_m.doc,"classic");
    }
    ro_m.font_percent=RO_CLASSIC_FP;ro_m.position=RO_CLASSIC_POS;ro_changed();
   }
   else if(ro_styles()){unsigned ids[RM_KEYS],c=ro_group_keys(rs.grp,ids),i;for(i=0;i<c;i++)if(rm_from(&ro_m.doc,es,ids[i])==es)rm_unset(&ro_m.doc,es,ids[i]);ro_changed();}
  }
  if(kind==RP_TOOLS){
   rs.popup=RP_TOOLS;   /* the tools stay open: their rows change the picture */
   switch(rs.pop_sel){
   case 0:rs.plate=rs.plate+1<RO_PLATES?rs.plate+1:(rs.film?0:1);break;
   case 1:rs.frame=rs.frame+1<UB_SUB_ROOM_FRAMES?rs.frame+1:0;break;
   case 2:rs.sample=rs.sample+1<UB_SUB_ROOM_SAMPLES?rs.sample+1:0;if(rs.sample==UB_SUB_ROOM_SAMPLE_FILM&&!rs.film)rs.sample=0;break;
   case 3:rs.compare=!rs.compare;rs.popup=RP_NONE;break;
   case 4:rs.confirm_kind=RC_CLASSIC;rs.pop_sel=1;rs.popup=RP_CONFIRM;break;
   default:rs.popup=RP_NONE;break;
   }
  }
 }else if(key==KEY_BACK||key==KEY_EXIT)rs.popup=RP_NONE;
}
/* GREEN works on the scope and the value it found when it opened. */
static void ro_hud_key(unsigned key){
 unsigned bs=rs.hud_scope;int p=ro_brightness_pct(bs,0),np=p;
 if(key==KEY_LEFT&&p)np=p-1;else if(key==KEY_RIGHT&&p<100)np=p+1;
 else if(key==KEY_UP)np=p>90?100:p+10;else if(key==KEY_DOWN)np=p<10?0:p-10;
 else if(key==KEY_YELLOW)np=100;
 else if(key==KEY_OK||key==KEY_GREEN){rs.popup=RP_NONE;return;}
 else if(key==KEY_BACK){   /* back to exactly the document before GREEN */
  memcpy(&ro_m.doc,&ro_undo,sizeof ro_m.doc);ro_m.dirty=ro_undo_dirty;rs.popup=RP_NONE;return;
 }
 if(np!=p&&!rm_set_value(&ro_m.doc,bs,RMK_BRIGHTNESS,np,0))ro_changed();
}
static void ro_hud_open(void){
 uint32_t from;unsigned bs=ro_bright_scope();int32_t v=rm_get(&ro_m.doc,bs,RMK_BRIGHTNESS,0,&from);
 rs.hud_scope=bs;rs.hud_had=from==bs;rs.hud_value=v;
 memcpy(&ro_undo,&ro_m.doc,sizeof ro_undo);ro_undo_dirty=ro_m.dirty;
 rs.popup=RP_HUD;
}
/* Height's move mode works on the scope and the kind of place it found when it opened. */
static void ro_move_key(unsigned key){
 if(key==KEY_UP)ro_height_step_in(1,rs.move_scope,rs.move_classic);else if(key==KEY_DOWN)ro_height_step_in(-1,rs.move_scope,rs.move_classic);
 else if(key==KEY_OK)rs.popup=RP_NONE;
 else if(key==KEY_BACK){   /* back to exactly what Height found */
  ro_m.position=rs.move_pos;memcpy(&ro_m.doc,&ro_undo,sizeof ro_m.doc);ro_m.dirty=ro_undo_dirty;rs.popup=RP_NONE;
 }
}
static void ro_move_open(void){
 uint32_t f;unsigned es=ro_edit_scope();
 rs.move_scope=es;rs.move_classic=ro_classic_place(es);rs.move_pos=ro_m.position;
 rs.move_value=rm_get(&ro_m.doc,es,RMK_MARGIN_V,0,&f);rs.move_had=f==es;
 memcpy(&ro_undo,&ro_m.doc,sizeof ro_undo);ro_undo_dirty=ro_m.dirty;
 rs.popup=RP_MOVE;
}
static void ro_adjust_key(unsigned key){
 unsigned i=rs.adj_sel;
 if(key==KEY_UP){rs.adj_sel=ro_step_on(i,RO_ADJ_ROWS,-1,ro_adj_on);if(rs.adj_sel==i){rs.focus=RF_HEADER;rs.hsel=RT_ADJUST;}return;}
 if(key==KEY_DOWN){rs.adj_sel=ro_step_on(i,RO_ADJ_ROWS,1,ro_adj_on);return;}
 if(!ro_adj_on(i))return;
 if(key!=KEY_LEFT&&key!=KEY_RIGHT&&key!=KEY_OK)return;
 switch(i){
 case RA_FONT:ro_open_list(RP_FONT);break;
 case RA_COLOUR:ro_open_list(RP_COLOUR);break;
 case RA_BRIGHT:ro_hud_open();if(key!=KEY_OK)ro_hud_key(key),rs.popup=RP_NONE;break;
 case RA_SIZE:if(key!=KEY_OK)ro_size_step(key==KEY_RIGHT?1:-1);break;
 case RA_EDGE:if(key!=KEY_OK){unsigned e=ro_edge(ro_edit_scope());ro_edge_set(key==KEY_RIGHT?(e+1<RO_EDGES?e+1:0):(e?e-1:RO_EDGES-1));}break;
 default:
  if(key==KEY_OK)ro_move_open();
  else ro_height_step(key==KEY_RIGHT?1:-1);
  break;
 }
}
static void room_key(unsigned key){
 if(rs.popup==RP_HUD){ro_hud_key(key);ro_render();return;}
 if(rs.popup==RP_MOVE){ro_move_key(key);ro_render();return;}
 if(rs.clean){rs.clean=0;ro_render();return;}
 if(rs.compare&&rs.popup==RP_NONE){if(key==KEY_INFO||key==KEY_BACK){rs.compare=0;ro_render();}return;}
 if(rs.popup!=RP_NONE){ro_popup_key(key);ro_render();return;}
 switch(key){
 case KEY_GREEN:if(ro_styles())ro_hud_open();ro_render();return;   /* as the Brightness row: only an engine draws it */
 case KEY_YELLOW:rs.plate=rs.plate+1<RO_PLATES?rs.plate+1:(rs.film?0:1);ro_render();return;
 case KEY_BLUE:rs.frame=rs.frame+1<UB_SUB_ROOM_FRAMES?rs.frame+1:0;ro_render();return;
 case KEY_RED:
  if(rs.tab==RT_DETAILS&&rs.focus==RF_GROUPS){if(ro_grp_on(rs.grp)&&ro_group_own(rs.grp)){rs.confirm_kind=RC_GROUP;rs.pop_sel=1;rs.popup=RP_CONFIRM;}}
  else if(rs.tab==RT_DETAILS&&rs.focus==RF_BODY){unsigned ids[RM_KEYS],n=ro_group_keys(rs.grp,ids);if(rs.det_sel<n&&ro_det_on(ids[rs.det_sel])){rm_unset(&ro_m.doc,ro_edit_scope(),ids[rs.det_sel]);ro_changed();}}
  else if(rs.tab==RT_ADJUST&&rs.focus==RF_BODY&&ro_adj_on(rs.adj_sel)){
   unsigned es=ro_edit_scope();
   switch(rs.adj_sel){
   case RA_FONT:rm_unset(&ro_m.doc,es,RMK_FAMILY);rm_unset(&ro_m.doc,es,RMK_WEIGHT);break;
   case RA_SIZE:if(ro_native_size(es))ro_m.font_percent=RO_CLASSIC_FP;else rm_unset(&ro_m.doc,es,RMK_SIZE);break;
   case RA_BRIGHT:rm_unset(&ro_m.doc,ro_bright_scope(),RMK_BRIGHTNESS);break;
   case RA_COLOUR:rm_unset(&ro_m.doc,es,RMK_TEXT_COLOR);break;
   case RA_HEIGHT:if(ro_classic_place(es))ro_m.position=RO_CLASSIC_POS;else rm_unset(&ro_m.doc,es,RMK_MARGIN_V);break;
   default:{unsigned k;for(k=9;k<28;k++)rm_unset(&ro_m.doc,es,k);}break;   /* Edge: the outline, shadow and box keys */
   }
   ro_changed();
  }
  ro_render();return;
 case KEY_DIGIT0:rs.clean=1;ro_render();return;
 case KEY_INFO:rs.compare=1;ro_render();return;
 case KEY_EXIT:rs.popup=RP_TOOLS;rs.pop_sel=0;ro_render();return;
 default:break;
 }
 if(key>=KEY_DIGIT1&&key<KEY_DIGIT1+RO_TILES){
  unsigned i=key-KEY_DIGIT1;
  if(ro_tile_on(i)){rs.tab=RT_LOOKS;rs.focus=RF_BODY;rs.look_focus=i;ro_take_look(i);}
  ro_render();return;
 }
 if(rs.focus==RF_HEADER){
  if(key==KEY_LEFT||key==KEY_RIGHT)rs.hsel=ro_step_on(rs.hsel,RH_SCOPE+1,key==KEY_LEFT?-1:1,ro_head_on);
  else if(key==KEY_DOWN)rs.focus=rs.tab==RT_DETAILS?RF_GROUPS:RF_BODY;
  else if(key==KEY_OK){if(rs.hsel==RH_SCOPE){if(ro_head_on(RH_SCOPE)){rs.popup=RP_SCOPE;rs.pop_sel=rs.scope;}}else rs.focus=rs.tab==RT_DETAILS?RF_GROUPS:RF_BODY;}
  else if(key==KEY_BACK){room_close();return;}
  if(rs.hsel<3){rs.tab=rs.hsel;if(rs.tab==RT_LOOKS)rs.look_focus=ro_applied();}
  ro_render();return;
 }
 if(key==KEY_BACK){
  if(rs.tab==RT_LOOKS&&rs.look_focus!=ro_applied()&&ro_tile_on(ro_applied())){rs.look_focus=ro_applied();ro_render();return;}
  if(rs.tab==RT_DETAILS&&rs.focus==RF_BODY){rs.focus=RF_GROUPS;ro_render();return;}
  rs.focus=RF_HEADER;rs.hsel=rs.tab;ro_render();return;
 }
 if(rs.tab==RT_LOOKS){
  if(key==KEY_LEFT||key==KEY_RIGHT)rs.look_focus=ro_step_on(rs.look_focus,RO_TILES,key==KEY_LEFT?-1:1,ro_tile_on);
  else if(key==KEY_UP){rs.focus=RF_HEADER;rs.hsel=RT_LOOKS;}
  else if(key==KEY_OK&&ro_tile_on(rs.look_focus))ro_take_look(rs.look_focus);
 }else if(rs.tab==RT_ADJUST)ro_adjust_key(key);
 else{
  unsigned ids[RM_KEYS],n=ro_group_keys(rs.grp,ids);
  if(rs.focus==RF_GROUPS){
   if(key==KEY_UP||key==KEY_DOWN){
    unsigned g=ro_step_on(rs.grp,RG_N,key==KEY_UP?-1:1,ro_grp_on);
    if(g!=rs.grp){rs.grp=g;rs.det_sel=rs.det_first=0;}
    else if(key==KEY_UP){rs.focus=RF_HEADER;rs.hsel=RT_DETAILS;}
   }
   else if((key==KEY_RIGHT||key==KEY_OK)&&ro_grp_on(rs.grp)){rs.focus=RF_BODY;rs.det_sel=ro_near_on(0,n,ro_det_row_on);}
  }else{
   if(key==KEY_UP||key==KEY_DOWN){unsigned r=ro_step_on(rs.det_sel,n,key==KEY_UP?-1:1,ro_det_row_on);if(key==KEY_UP&&r==rs.det_sel)rs.focus=RF_GROUPS;else rs.det_sel=r;}
   else if(key==KEY_LEFT||key==KEY_RIGHT||key==KEY_OK)ro_details_key(key);
  }
 }
 ro_render();
}
/* A look published while the room has a draft of its own (TEXT's GREEN during playback, or
 * the helper merging GREEN into the room's own save): a three-way merge, base = the published
 * look the draft started from (its bytes as published or sent). The draft's own edits since
 * are replayed onto the published look, which keeps everything else, comments and unknown
 * keys included (room_model.h rm_replay); the published look becomes the base. Runs before
 * every save and on the timer's poll, never while GREEN or Height holds an undo copy or a
 * request is out (its answer comes first). 1 when the draft changed. */
static int ro_rebase(int before_save){
 unsigned g;uint32_t ep;int u,f,q,r,whole;uint32_t h;
 if(ro_m.wait||ro_m.doc_locked||!ro_base_ok||rs.popup==RP_HUD||rs.popup==RP_MOVE)return 0;
 if(!before_save&&(!ro_read_style_status(&g,&ep,&u,&f,&q)||(g==ro_m.known_gen&&ep==ro_m.known_ep)))return 0;
 r=ro_published(&ro_pub,&g,&ep,&f,&q);
 if(r==RO_SNAP_BUSY)return -1;   /* the helper is publishing: the save waits */
 if(r!=RO_SNAP_OK||(g==ro_m.known_gen&&ep==ro_m.known_ep))return 0;
 /* the request with no answer: its look is the base only when the helper published exactly it */
 if(ro_sent_unknown&&ro_sent_ok&&ro_text_n==ro_sent_n&&!memcmp(ro_text,ro_sent_text,ro_sent_n)){memcpy(ro_base_text,ro_sent_text,ro_sent_n);ro_base_n=ro_sent_n;}
 ro_sent_unknown=0;
 if(rm_doc_parse(&ro_scratch,ro_base_text,ro_base_n)!=RM_DOC_OK)return 0;
 ro_m.known_gen=g;ro_m.known_ep=ep;ro_m.generation=g;ro_m.gen_ep=ep;
 whole=ro_m.resend_whole;ro_m.resend_whole=0;
 memcpy(ro_base_text,ro_text,ro_text_n);ro_base_n=ro_text_n;   /* the published look is the base now */
 h=ro_doc_hash(&ro_pub);
 /* the look the draft started from, unchanged: the draft stands on this snapshot (the room's base) */
 if(ro_doc_hash(&ro_scratch)==h){if(!ro_m.hold){ro_m.base=g;ro_m.base_ep=ep;}return 0;}
 /* the re-send: a look the gone engage admitted goes whole; any difference from the new engage's look holds the base, so
  * the stick's bytes (older or newer, bytes cannot tell) are kept as before */
 if(whole){ro_m.look_hash=h;if(ro_doc_hash(&ro_m.doc)!=h){ro_m.hold=1;ro_m.dirty=1;}return 1;}
 /* a conflict, the draft winning a key the published look changed too: the base stays older (before rm_replay writes the
  * draft's values into ro_pub) */
 if(rm_conflict(&ro_pub,&ro_m.doc,&ro_scratch))ro_m.hold=1;
 rm_replay(&ro_pub,&ro_m.doc,&ro_scratch);
 memcpy(&ro_m.doc,&ro_pub,sizeof ro_m.doc);
 ro_m.look_hash=h;
 if(!ro_m.hold){ro_m.base=g;ro_m.base_ep=ep;}   /* the draft now stands on this look */
 if(ro_doc_hash(&ro_m.doc)!=h)ro_m.dirty=1;
 return 1;
}
/* the unlock: a look locked because it could not be read opens on a new snapshot, Classic's own values (dirty or not) kept.
 * 1 when it opened. */
static int ro_unlock(unsigned g,uint32_t ep){
 int rc;
 ro_m.generation=g;ro_m.gen_ep=ep;
 rc=ro_load_doc(&ro_pub,RO_DOC_LOOK);
 if(rc){ro_m.lock_wait=rc==RO_DOC_UNREADABLE;return 0;}
 memcpy(&ro_m.doc,&ro_pub,sizeof ro_m.doc);
 memcpy(ro_base_text,ro_text,ro_text_n);ro_base_n=ro_text_n;ro_base_ok=1;
 ro_m.doc_locked=0;ro_m.lock_wait=0;ro_m.look_hash=ro_doc_hash(&ro_m.doc);ro_m.hold=0;ro_sent_unknown=0;
 ro_m.base=g;ro_m.base_ep=ep;ro_m.known_gen=g;ro_m.known_ep=ep;
 ro_m.have_yours=ro_custom()||ro_doc_exists(RO_DOC_YOURS);
 return 1;
}
/* The payload's timer (100 ms): the lease, quiet saves, the helper's answers, and every
 * 300 ms the environment (engine, film, stick) and a look saved from elsewhere. */
void room_tick(int poll){
 uint64_t now;
 int answered=ro_save_poll();   /* the answer first: the next request is made against it */
 if(!rs.open){if(!ro_m.wait&&(ro_m.dirty||ro_m.dirty_yours||ro_m.retry))ro_save();return;}
 if(ro_m.dirty&&!ub_payload_now_ms(&now)&&now-ro_m.changed_ms>=RO_QUIET_MS&&rs.popup!=RP_HUD&&rs.popup!=RP_MOVE)ro_save();
 else if((ro_m.dirty_yours||ro_m.retry)&&!ro_m.wait&&rs.popup!=RP_HUD&&rs.popup!=RP_MOVE)ro_save();
 if(answered||rs.compare_wait){if(!rs.compare)rs.compare_wait=0;ro_render();}
 if(poll){
  int engine=rs.engine,output=rs.output,film=rs.film,pgs=rs.pgs,usb=rs.usb;unsigned gen=ro_m.generation,bundled=rs.bundled;uint32_t gep=ro_m.gen_ep;
  ro_environment();
  {unsigned g;uint32_t ep;int u,f,q,changed=ro_read_style_status(&g,&ep,&u,&f,&q)&&(g!=gen||ep!=gep);
   if(changed&&!ro_m.wait&&!ro_m.dirty&&!ro_m.dirty_yours&&!ro_m.retry&&!ro_m.look_error&&!ro_m.unsaved&&rs.popup==RP_NONE){
    ro_m.loaded=0;ro_load();rs.look_focus=ro_applied();ro_render();   /* nothing of the room's own is lost */
   }
   else if(changed&&ro_m.doc_locked&&!ro_m.wait&&rs.popup==RP_NONE){if(ro_unlock(g,ep)){rs.look_focus=ro_applied();ro_render();}}
   else if(ro_rebase(0)>0)ro_render();   /* a draft of its own: merged with what was published */
  }
  if(engine!=rs.engine||output!=rs.output||film!=rs.film||pgs!=rs.pgs||usb!=rs.usb||bundled!=rs.bundled||
     rs.preview_conn!=sub_link_connection()||sub_link_room_resend())ro_render();   /* a new connection, or the latest picture
                                                                                     * not taken: the engine has not got it */
 }
}
/* the room's key() in the slot: every key while the room is open */
static void room_key_cb(void *self,uint32_t gen,uint32_t key,struct ub_ov_action *act){(void)self;if(rs.open&&rs.gen==gen)room_key(key);ov_want_act(gen,act);}
