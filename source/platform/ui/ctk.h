/* apl_dispsrv's native building blocks (CTK over GTK 1.2), as every view of the menu payload
 * uses them: the widget calls the payload imports, the remote's key codes as the UI event
 * carries them, and the small blocks the pages, the room, the Synchronization and encoding
 * windows share (ctk.c). With Helper's modules, apl_dispsrv's UI thread only.
 *
 * The two window-registry bindings are filled by the loader (hosts/dispsrv/ui_hooks.json)
 * and defined in hosts/dispsrv/hooks.c; they keep their exported names. Everything else
 * declared here is internal to the payload. */
#ifndef UB_UI_CTK_H
#define UB_UI_CTK_H
#include <stddef.h>
#include <stdint.h>
#include "platform/ui/ctk_text.h"

typedef void *Widget;
typedef unsigned int GType;
extern Widget CTK_window_new(void),CTK_fixed_new(void),CTK_label_new(const char *);
extern Widget CTK_stock_button_new(int,const char *);
extern Widget CTK_progressbar_new(void);
extern GType gtk_progress_get_type(void);
extern void gtk_progress_configure(Widget,float,float,float);
extern Widget CTK_pixmap_new(int,const char *);
extern GType CTK_pixmap_get_type(void);
extern void CTK_pixmap_set(Widget,const char *);
extern Widget CTK_text_button_new(const char *);
extern void gtk_fixed_move(Widget,Widget,int,int);
extern Widget CTK_vscrollbar_new(void *);
extern void *gtk_adjustment_new(float,float,float,float,float,float);
extern void gtk_adjustment_set_value(void *,float);
extern GType gtk_range_get_type(void);
extern void gtk_range_set_adjustment(Widget,void *);
extern GType CTK_window_get_type(void),CTK_fixed_get_type(void),CTK_button_get_type(void),CTK_imagebutton_get_type(void);
extern GType gtk_container_get_type(void),gtk_fixed_get_type(void),gtk_label_get_type(void);
extern Widget gtk_type_check_object_cast(Widget,GType);
extern void gtk_widget_set_name(Widget,const char *),gtk_widget_show(Widget),gtk_widget_hide(Widget);
extern void gtk_widget_set_usize(Widget,int,int),gtk_widget_set_uposition(Widget,int,int);
extern void gtk_widget_set_state(Widget,int),gtk_widget_set_sensitive(Widget,int),gtk_widget_destroy(Widget);
extern void gtk_container_add(Widget,Widget),gtk_fixed_put(Widget,Widget,int,int);
extern void gtk_label_set_text(Widget,const char *),gtk_label_set_justify(Widget,int);
extern GType gtk_misc_get_type(void);
extern void gtk_misc_set_alignment(Widget,float,float);
extern void CTK_window_set_layer(Widget,int),CTK_fixed_set_shape(Widget,int),CTK_fixed_set_alpha(Widget,int);
extern void CTK_button_set_text(Widget,const char *),CTK_button_set_shape(Widget,int);
extern void CTK_imagebutton_set_bgpixmap(Widget,int,const char *);
extern unsigned int g_timeout_add(unsigned int,int (*)(void *),void *);
extern unsigned int gtk_signal_connect(Widget,const char *,void (*)(Widget,void *),void *);

/* The loader's window registry of apl_dispsrv (hosts/dispsrv/ui_hooks.json bindings). */
extern int (*ub_register_window)(Widget);
extern uintptr_t *ub_window_registry;

/* The remote's keys as apl_dispsrv's UI event carries them (0x1b69cc, 1.82 and 1.85). */
#define KEY_EXIT 0x80u
#define KEY_BACK 0x81u
#define KEY_OK 0x82u
#define KEY_CLEAR 0x83u
#define KEY_UP 0x85u
#define KEY_DOWN 0x86u
#define KEY_LEFT 0x87u
#define KEY_RIGHT 0x88u
#define KEY_BLUE 0x140u
#define KEY_RED 0x141u
#define KEY_GREEN 0x142u
#define KEY_YELLOW 0x143u
#define KEY_NETFLIX 0x168u
#define KEY_INTERNET 0x159u

/* The slim window at the top of the screen, over the picture (brightness, Synchronization,
 * the room's GREEN and Height): CTK's logical 960x540. */
#define HUD_X 230
#define HUD_Y 18
#define HUD_W 500
#define HUD_H 94

static inline Widget cast(Widget w,GType type){return gtk_type_check_object_cast(w,type);}
/* A window that goes leaves the loader's registry first. */
static inline void unregister_window(Widget w){unsigned int i;if(ub_window_registry)for(i=0;i<100;i++)if(ub_window_registry[i]==(uintptr_t)w)ub_window_registry[i]=0;}
static inline void set_label(Widget w,const char *text){if(w)gtk_label_set_text(cast(w,gtk_label_get_type()),text);}
static inline void show_if(Widget w,int on){if(w){if(on)gtk_widget_show(w);else gtk_widget_hide(w);}}

#pragma GCC visibility push(hidden)
/* A left-aligned label put into a fixed container, shown. */
Widget label(Widget fixed,const char *name,int x,int y,int width,int height);
/* The blocks of apl_ds_style.rc and the firmware's PNG (ctk.c): each puts its widget into a
 * fixed container and returns it, or 0 when CTK could not make it (nothing is put then). */
Widget rw_put(Widget parent,Widget w,const char *name,int x,int y,int width,int height);
void rw_move(Widget parent,Widget w,int x,int y,int width,int height);
Widget rw_label(Widget p,const char *name,int x,int y,int w,int h,float xa);
Widget rw_pix(Widget p,const char *name,const char *path,int x,int y,int w,int h);
Widget rw_button(Widget p,const char *name,int x,int y,int w,int h);
Widget rw_tbutton(Widget p,const char *name,const char *text,int x,int y,int w,int h);
Widget rw_fixed(Widget p,const char *name,int x,int y,int w,int h);
Widget rw_vbox(Widget p,const char *name,int x,int y,int w,int h,Widget *lbl);
Widget rw_bar(Widget box,const char *name,int bar_w,Widget *val,int box_w);
void rw_bar_set(Widget b,int pct);
void rw_text(Widget w,const char *t);
void rw_btext(Widget w,const char *t);
void rw_state(Widget w,int s);
void rw_setpix(Widget w,const char *path);
void rw_outline(Widget p,Widget *f,int x,int y,int w,int h);
Widget rw_focus(Widget p,const char *name,int x,int y,int w,int h);
/* The remote's own key glyphs with one word each (the player's guide glyphs, pixmaps/ctk/png,
 * CTK adds _HD): widgets go to out[*n..cap); a word off (no effect now) is drawn insensitive.
 * Each returns the next x. */
enum { KG_LEFTRIGHT, KG_UPDOWN, KG_OK, KG_RETURN };
int kg_hint(Widget f,Widget *out,unsigned *n,unsigned cap,int x,int y,int kind,const char *word,int on);
int kg_colkey(Widget f,Widget *out,unsigned *n,unsigned cap,int x,int y,const char *png,const char *word,int on);
/* A popup panel's 2 px white frame. */
void ro_frame(Widget f,int w,int h);
#pragma GCC visibility pop
#endif
