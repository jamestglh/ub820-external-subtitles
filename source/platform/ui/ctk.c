/* apl_dispsrv's native building blocks (ctk.h): the widgets of apl_ds_style.rc and the
 * firmware's PNG, shared by the Helper pages, the room, the Synchronization and encoding
 * windows. With Helper's modules, apl_dispsrv's UI thread only. */
#include <stdio.h>
#include <string.h>
#include "platform/ui/ctk.h"

#define CTK_PNG "/usr/dtvrec/pixmaps/ctk/png/"
#define DISPSRV_PNG "/usr/dtvrec/pixmaps/apl_dispsrv/png/"

Widget label(Widget fixed,const char *name,int x,int y,int width,int height){
 Widget w=CTK_label_new("");if(!w)return 0;gtk_widget_set_name(w,name);gtk_fixed_put(cast(fixed,gtk_fixed_get_type()),w,x,y);gtk_widget_set_uposition(w,x,y);gtk_widget_set_usize(w,width,height);gtk_label_set_justify(cast(w,gtk_label_get_type()),0);gtk_misc_set_alignment(cast(w,gtk_misc_get_type()),0.0f,0.5f);gtk_widget_show(w);return w;
}

/* ---- widgets (native building blocks of apl_ds_style.rc and the firmware's PNG) ------ */
Widget rw_put(Widget parent,Widget w,const char *name,int x,int y,int width,int height){
 if(!w||!parent)return 0;   /* a widget CTK could not make: nothing is put, the caller sees 0 */
 gtk_widget_set_name(w,name);gtk_fixed_put(cast(parent,gtk_fixed_get_type()),w,x,y);gtk_widget_set_uposition(w,x,y);gtk_widget_set_usize(w,width,height);gtk_widget_show(w);
 return w;
}
void rw_move(Widget parent,Widget w,int x,int y,int width,int height){
 if(!w)return;
 gtk_widget_set_usize(w,width,height);gtk_fixed_move(cast(parent,gtk_fixed_get_type()),w,x,y);gtk_widget_set_uposition(w,x,y);
}
Widget rw_label(Widget p,const char *name,int x,int y,int w,int h,float xa){
 Widget l;
 if(!p)return 0;   /* no parent: no child made at all */
 l=CTK_label_new("");if(!l)return 0;rw_put(p,l,name,x,y,w,h);
 gtk_label_set_justify(cast(l,gtk_label_get_type()),0);gtk_misc_set_alignment(cast(l,gtk_misc_get_type()),xa,0.5f);return l;
}
Widget rw_pix(Widget p,const char *name,const char *path,int x,int y,int w,int h){return p?rw_put(p,CTK_pixmap_new(0,path),name,x,y,w,h):0;}
Widget rw_button(Widget p,const char *name,int x,int y,int w,int h){
 Widget b=p?CTK_stock_button_new(1,""):0;if(!b)return 0;rw_put(p,b,name,x,y,w,h);CTK_button_set_shape(cast(b,CTK_button_get_type()),6);return b;
}
Widget rw_tbutton(Widget p,const char *name,const char *text,int x,int y,int w,int h){return p?rw_put(p,CTK_text_button_new(text),name,x,y,w,h):0;}
Widget rw_fixed(Widget p,const char *name,int x,int y,int w,int h){return p?rw_put(p,CTK_fixed_new(),name,x,y,w,h):0;}
/* a native value box: *_SWIN_A_18 fixed holding a centred *_SLBL_B_16 label */
Widget rw_vbox(Widget p,const char *name,int x,int y,int w,int h,Widget *lbl){
 char n2[80];Widget b=rw_fixed(p,name,x,y,w,h);
 snprintf(n2,sizeof n2,"%s_lbl_SLBL_B_16",name);if(b&&lbl)*lbl=rw_label(b,n2,0,0,w,h,0.5f);return b;
}
/* A bounded amount is a filled progress bar INSIDE the grey value box (its dark track
 * would vanish on the black panel), the value to its right in the same box; the bar never
 * gets a state (PrgA's PRELIGHT floods it). */
Widget rw_bar(Widget box,const char *name,int bar_w,Widget *val,int box_w){
 char n2[80];Widget b=box?rw_put(box,CTK_progressbar_new(),name,8,7,bar_w,12):0;
 snprintf(n2,sizeof n2,"%s_val_SLBL_B_16",name);if(val)*val=rw_label(box,n2,bar_w+12,0,box_w-bar_w-20,26,1.0f);
 return b;
}
void rw_bar_set(Widget b,int pct){if(b)gtk_progress_configure(cast(b,gtk_progress_get_type()),(float)(pct<0?0:pct>100?100:pct),0.0f,100.0f);}
void rw_text(Widget w,const char *t){if(w)gtk_label_set_text(cast(w,gtk_label_get_type()),t);}
void rw_btext(Widget w,const char *t){if(w)CTK_button_set_text(cast(w,CTK_button_get_type()),t);}
void rw_state(Widget w,int s){if(w)gtk_widget_set_state(w,s);}
void rw_setpix(Widget w,const char *path){if(w)CTK_pixmap_set(cast(w,CTK_pixmap_get_type()),path);}
/* a white 2 px outline (the tab outline's *_CmnF_18 line) */
void rw_outline(Widget p,Widget *f,int x,int y,int w,int h){
 rw_move(p,f[0],x,y,w,2);rw_move(p,f[1],x,y+h-2,w,2);rw_move(p,f[2],x,y,2,h);rw_move(p,f[3],x+w-2,y,2,h);
}
/* The native focus yellow behind an image: a *_Navi_BtnB_e_18 button in PRELIGHT. */
Widget rw_focus(Widget p,const char *name,int x,int y,int w,int h){Widget f=rw_tbutton(p,name,"",x,y,w,h);rw_state(f,2);return f;}

/* ---- the remote's own key glyphs with one word each: the player's guide glyphs (pixmaps/ctk/png, CTK adds _HD), instead of "</>: 1%".
 * Widgets go to out[*n..cap); a word off (no effect now) is drawn insensitive. ---- */
static Widget kg_pix(Widget f,Widget *out,unsigned *n,unsigned cap,const char *path,int x,int y,int w,int h){
 char name[48];Widget p;
 if(*n>=cap||!f)return 0;
 snprintf(name,sizeof name,"ub820_kg_%u_SLBL_B_18",*n);p=rw_pix(f,name,path,x,y,w,h);out[(*n)++]=p;return p;
}
/* one key: its glyph(s), then the word; returns the next x */
int kg_hint(Widget f,Widget *out,unsigned *n,unsigned cap,int x,int y,int kind,const char *word,int on){
 char name[48];Widget w;
 switch(kind){
 case KG_LEFTRIGHT:kg_pix(f,out,n,cap,CTK_PNG "rem_cursor_s_hidari_flat.png",x,y+5,7,13);kg_pix(f,out,n,cap,CTK_PNG "rem_cursor_s_migi_flat.png",x+10,y+5,7,13);x+=22;break;
 case KG_UPDOWN:kg_pix(f,out,n,cap,CTK_PNG "rem_cursor_s_ue_flat.png",x,y+3,13,7);kg_pix(f,out,n,cap,CTK_PNG "rem_cursor_s_shita_flat.png",x,y+14,13,7);x+=18;break;
 case KG_OK:kg_pix(f,out,n,cap,CTK_PNG "rem_cursor_s_enter_flat.png",x,y+6,11,11);x+=16;break;
 default:kg_pix(f,out,n,cap,CTK_PNG "rem_modoru_l2_flat.png",x,y+4,16,16);x+=21;break;
 }
 if(*n>=cap||!f)return x;
 snprintf(name,sizeof name,"ub820_kw_%u_SLBL_A_16",*n);w=rw_label(f,name,x,y,8*(int)strlen(word)+8,24,0.0f);out[(*n)++]=w;rw_text(w,word);
 if(w&&!on)gtk_widget_set_sensitive(w,0);
 return x+(int)strlen(word)*8+14;
}
/* one colour key: its badge, then the word (off: the word insensitive, the badge stays). The
 * word's area is as wide as its text (8 px a character, as kg_hint), so the next key placed at
 * the returned x never lies under it. */
int kg_colkey(Widget f,Widget *out,unsigned *n,unsigned cap,int x,int y,const char *png,const char *word,int on){
 char name[48],path[96];Widget w;int wide=8*(int)strlen(word)+8;
 snprintf(path,sizeof path,DISPSRV_PNG "%s",png);kg_pix(f,out,n,cap,path,x,y+2,36,21);
 if(*n>=cap||!f)return x+40+wide+14;
 snprintf(name,sizeof name,"ub820_kw_%u_SLBL_A_16",*n);w=rw_label(f,name,x+40,y,wide,24,0.0f);out[(*n)++]=w;rw_text(w,word);
 if(w&&!on)gtk_widget_set_sensitive(w,0);
 return x+40+wide+14;
}
void ro_frame(Widget f,int w,int h){
 static const char *const n[4]={"ub820_room_popframe_t_CmnF_18","ub820_room_popframe_b_CmnF_18","ub820_room_popframe_l_CmnF_18","ub820_room_popframe_r_CmnF_18"};
 rw_fixed(f,n[0],0,0,w,2);rw_fixed(f,n[1],0,h-2,w,2);rw_fixed(f,n[2],0,0,2,h);rw_fixed(f,n[3],w-2,0,2,h);
}
