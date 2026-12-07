/* The Synchronization window, with Helper's modules,
 * 1.82: GREEN's class of window, slim at the top, the page hidden, the film playing.
 * Built from platform/ui/ctk.h's widget and key-glyph blocks.
 *
 *   row 1  "Synchronization"            value: "Earlier (+1.25 s)", "As in file (0)",
 *                                        "Later (-1:05.20)" from a minute on; "..." pending
 *   row 2  ◀▶ 0.05 s   ▲▼ 1 s   OK Save   RETURN Cancel    (the remote's own glyphs)
 *   row 3  RED Last line now   YELLOW As in file   BLUE Next line now
 *
 * D is in ms, + = subtitles earlier, ±5 min, 10 ms resolution. Entry: open_timing(), from
 * the Synchronization row of Subtitle Settings (subtitle_panel.h); a later category of the
 * Helper page can call it as it is. It is a modal of the overlay manager, as the room: keys
 * come over keys.sock while the key lease shows it; playback keys go to the film.
 *
 * Everything shown comes from the Helper core through links.h (ub_sync_link): the value
 * it applies, whether it edits (caps EDIT) and whether it has a cue index (caps LINES). An
 * answer is adopted only when the core gave one. A word whose key has no effect now is drawn
 * insensitive and its key does nothing:
 *  - a build without the core (item #2 not linked yet): every edit key; the value is what
 *    plays (the player's own seconds) and OK closes as RETURN;
 *  - a linked core that stops answering: the value shows "...", no edits until it answers;
 *  - Save: OK sends COMMIT and the window waits ("...") for the core's acknowledgement; saved,
 *    it closes. Refused with the edit still open (the save never happened): it stays editing and
 *    says "save failed"; OK saves again, RETURN goes back. Applied but not on the stick, or the
 *    save's outcome unknown: the edit is over; it says "not saved" / "not confirmed" and OK closes
 *    keeping what is applied (RETURN too: nothing is owned any more).
 * The UI keeps no value of its own. */
#include <stddef.h>
#include <stdint.h>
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
#include "features/subtitles/ui/links.h"

#define TIMING_MAX_MS 300000
#define TIMING_FINE_MS 50
#define TIMING_COARSE_MS 1000
static struct {
 int open;
 struct ub_sync_state st;            /* the last answer adopted (or the player's value, unlinked) */
 int linked;                         /* this build has a core */
 int unavailable;                    /* the linked core is not answering: "...", no edits */
 int saving;                         /* OK sent: waiting for the core's acknowledgement */
 int unsaved;                        /* the edit is over, applied: 1 not on the stick, 2 not confirmed */
 int failed;                         /* the last OK did not save; the edit is still open (OK again) */
 uint32_t gen;                       /* its generation in the modal slot */
 uint32_t retry_s;                   /* the second BEGIN was last asked again (refused while busy) */
 int begun;                          /* the core admitted this window's BEGIN (retried while an older
                                      * transaction still owns the edit) */
 Widget win,fixed,w[24];
 Widget word[7];                     /* each key hint's word: its sensitivity is set in place */
 int builds;                         /* windows built (one per opening) */
} ts;

/* What applies now. 1 known; 0 unknown (no core in this build, no player value); -1 the
 * linked core is not answering (shown as "..."). Unlinked: the player's own seconds row. */
int timing_value(int *ms,unsigned int *caps){
 struct ub_sync_state st;int rc=ub_sync_link(UB_SYNC_QUERY,0,&st);
 if(!rc){*ms=st.ms;*caps=st.caps;return 1;}
 if(rc==UB_SYNC_UNAVAILABLE)return -1;
 *caps=0;
 {int32_t s;if(options_sync_seconds(&s))return 0;if(s<-300||s>300)return 0;*ms=(int)s*1000;}
 return 1;
}
/* one op; its answer is adopted only when the core gave one */
static int timing_op(unsigned int op,int value){
 struct ub_sync_state st;int rc=ub_sync_link(op,value,&st);
 if(!rc){ts.st=st;ts.unavailable=0;}
 else if(rc==UB_SYNC_UNAVAILABLE)ts.unavailable=1;
 return rc;
}
/* "+1.25 s" / "-1:05.20": no division in the payload (counted down) */
void timing_format(int ms,char *out,size_t cap){
 unsigned int v=(unsigned int)(ms<0?-ms:ms),min=0,sec=0,cs=0;
 const char *word=ms>0?"Earlier":"Later";char sign=ms>0?'+':'-';
 if(!ms){ui_copy(out,"As in file (0)",cap);return;}
 while(v>=60000u){v-=60000u;min++;}
 while(v>=1000u){v-=1000u;sec++;}
 while(v>=10u){v-=10u;cs++;}
 if(v>=5u)cs++;
 if(cs>=100u){cs-=100u;sec++;}
 if(sec>=60u){sec-=60u;min++;}
 if(min)snprintf(out,cap,"%s (%c%u:%02u.%02u)",word,sign,min,sec,cs);
 else snprintf(out,cap,"%s (%c%u.%02u s)",word,sign,sec,cs);
}
static int timing_editable(void){return ts.linked&&!ts.unavailable&&!ts.saving&&!ts.st.pending&&(ts.st.caps&UB_SYNC_CAP_EDIT);}

/* ---- the window ---- */
static void timing_destroy(void){Widget w=ts.win;ts.win=ts.fixed=0;memset(ts.w,0,sizeof ts.w);memset(ts.word,0,sizeof ts.word);if(w){unregister_window(w);gtk_widget_destroy(w);}}
/* The window is built once per opening (its size never changes); every later answer only
 * sets the value's text and the hints' sensitivity (decision 30: no window per key). */
static void timing_update(void){
 char v[48];int edit=timing_editable(),lines=edit&&(ts.st.caps&UB_SYNC_CAP_LINES)!=0;
 static const unsigned char on_edit[7]={1,1,1,0,2,1,2};   /* 0 always, 1 edit, 2 lines */
 unsigned int i;
 if(ts.unavailable||ts.st.pending||ts.saving)ui_copy(v,"...",sizeof v);
 else{char d[32];timing_format(ts.st.ms,d,sizeof d);snprintf(v,sizeof v,ts.unsaved==2?"%s, not confirmed":ts.unsaved?"%s, not saved":ts.failed?"%s, save failed":"%s",d);}
 rw_text(ts.w[1],v);
 for(i=0;i<7;i++)if(ts.word[i])gtk_widget_set_sensitive(ts.word[i],on_edit[i]==0?1:on_edit[i]==1?edit:lines);
}
/* 0 built; -1 no window could be made */
static int timing_build(void){
 Widget f;unsigned int n=2,k=0;int x;
 timing_destroy();
 ts.win=CTK_window_new();if(!ts.win)return -1;
 ts.builds++;
 gtk_widget_set_name(ts.win,"ub820_timing_window_CmnE_18");CTK_window_set_layer(cast(ts.win,CTK_window_get_type()),3);
 ts.fixed=f=CTK_fixed_new();if(!f){timing_destroy();return -1;}
 gtk_widget_set_name(f,"ub820_brightness_fixed_CmnP_18");CTK_fixed_set_shape(cast(f,CTK_fixed_get_type()),3);CTK_fixed_set_alpha(cast(f,CTK_fixed_get_type()),255);
 gtk_widget_set_usize(f,HUD_W,HUD_H);gtk_container_add(cast(ts.win,gtk_container_get_type()),f);gtk_widget_show(f);
 gtk_widget_set_uposition(ts.win,HUD_X,HUD_Y);gtk_widget_set_usize(ts.win,HUD_W,HUD_H);
 if(ub_register_window&&ub_register_window(ts.win)!=0){gtk_widget_destroy(ts.win);ts.win=ts.fixed=0;return -1;}
 ts.w[0]=rw_label(f,"ub820_timing_title_SLBL_A_18",16,6,250,26,0.0f);rw_text(ts.w[0],"Synchronization");
 ts.w[1]=rw_label(f,"ub820_timing_value_SLBL_A_18",230,6,254,26,1.0f);
#define TIMING_WORD(call) do{unsigned int b=n;x=call;ts.word[k++]=n>b?ts.w[n-1]:0;}while(0)
 TIMING_WORD(kg_hint(f,ts.w,&n,24,16,34,KG_LEFTRIGHT,"0.05 s",1));TIMING_WORD(kg_hint(f,ts.w,&n,24,x,34,KG_UPDOWN,"1 s",1));
 TIMING_WORD(kg_hint(f,ts.w,&n,24,x,34,KG_OK,"Save",1));TIMING_WORD(kg_hint(f,ts.w,&n,24,x,34,KG_RETURN,"Cancel",1));
 TIMING_WORD(kg_colkey(f,ts.w,&n,24,16,64,"colkey_A.png","Last line now",1));
 TIMING_WORD(kg_colkey(f,ts.w,&n,24,x,64,"colkey_C.png","As in file",1));
 TIMING_WORD(kg_colkey(f,ts.w,&n,24,x,64,"colkey_D.png","Next line now",1));
#undef TIMING_WORD
 gtk_widget_show(ts.win);
 return 0;
}
/* 0 drawn; -1 no window could be made */
static int timing_render(void){
 if(!ts.win&&timing_build())return -1;
 timing_update();
 return 0;
}
/* closes; a linked window always ends its edit at the core (CANCEL): an edit still open goes
 * back, one that is over (saved, applied but not on the stick, lost) is left as it is, and a
 * BEGIN still out is cancelled once admitted. The core's owner sends the CANCEL once nothing of
 * the edit is out (a Save out is answered first). */
static void timing_teardown(void){
 int cancel;
 if(!ts.open)return;
 cancel=ts.linked;
 ts.open=0;ts.gen=0;   /* closed first */
 if(cancel)(void)timing_op(UB_SYNC_CANCEL,0);
 ts.linked=ts.unavailable=ts.saving=ts.unsaved=ts.failed=ts.begun=0;timing_destroy();
}
/* keep: the window's own end (SELF: what applies is kept); else the viewer's RETURN (USER) */
static void timing_close(int keep){if(ts.open)ov_end(ts.gen,keep?UB_OV_END_SELF:UB_OV_END_USER,0);}
/* every end: the edit ends at the core (SELF comes only after a save ended it, so what applies stays) */
static void timing_closed(void *self,uint32_t gen,uint32_t end){(void)self;(void)end;if(ts.open&&ts.gen==gen)timing_teardown();}
/* the window shows the adopted answer; one it could not draw ends (no key-eating state) */
static void timing_show(void){if(ts.open&&timing_render())ov_end(ts.gen,UB_OV_END_LOST,0);}
/* Over the picture, from Subtitle Settings (OPTIONS already closed by its OPTION press): the
 * slot admits it (a viewer's open replaces any other modal), then timing_opened begins the edit. */
static int timing_opened(void *self,uint32_t gen){
 int ms,rc;unsigned int caps;
 (void)self;
 memset(&ts.st,0,sizeof ts.st);ts.unavailable=ts.saving=ts.unsaved=ts.failed=0;
 rc=ub_sync_link(UB_SYNC_BEGIN,0,&ts.st);
 ts.linked=rc!=UB_SYNC_UNLINKED;ts.unavailable=rc==UB_SYNC_UNAVAILABLE;ts.begun=rc==0;
 if(rc==UB_SYNC_UNLINKED){if(timing_value(&ms,&caps)!=1)ms=0;ts.st.ms=ms;ts.st.caps=0;}
 ts.open=1;ts.gen=gen;
 if(!timing_render())return 0;
 /* atomic: no window, so no edit is left behind either */
 if(ts.linked)(void)timing_op(UB_SYNC_CANCEL,0);
 ts.open=0;ts.gen=0;ts.linked=ts.unavailable=ts.begun=0;timing_destroy();
 return -1;
}
static void timing_key(unsigned int key);
static void timing_key_cb(void *self,uint32_t gen,uint32_t key,struct ub_ov_action *act){(void)self;if(ts.open&&ts.gen==gen)timing_key(key);ov_want_act(gen,act);}
static const struct ub_ov_modal sync_modal={UB_OV_KIND_SYNC,timing_opened,timing_key_cb,timing_closed,0};
int timing_shown(void){return ts.open;}
void open_timing(void){(void)ub_ov_open(&ovm,&sync_modal,UB_OV_REPLACE);}
static void timing_set(int ms){
 if(!timing_editable())return;
 if(ms>TIMING_MAX_MS)ms=TIMING_MAX_MS;
 if(ms<-TIMING_MAX_MS)ms=-TIMING_MAX_MS;
 if(ms==ts.st.ms)return;
 ts.failed=0;(void)timing_op(UB_SYNC_PREVIEW,ms);
 timing_show();
}
/* the save's end, once the core has it: saved closes (1); applied but not on the stick, or not
 * confirmed, says so (the edit is over: OK closes keeping it); refused with the edit still open
 * says so and stays editing (OK saves again); lost is the tick's */
static int timing_saved(void){
 if(ts.st.lost)return 0;
 if(ts.st.refused){ts.failed=1;return 0;}
 if(ts.st.not_saved||ts.st.unconfirmed){ts.unsaved=ts.st.unconfirmed?2:1;return 0;}
 timing_close(1);return 1;
}
/* OK: with a core, COMMIT and wait for its acknowledgement (timing_saved). After "not saved" or
 * "not confirmed" (the edit over): closes keeping what is applied. Without a core: closes. */
static void timing_save(void){
 if(!ts.linked){timing_close(0);return;}
 if(ts.unsaved){timing_close(1);return;}
 if(!timing_editable())return;
 ts.failed=0;
 if(timing_op(UB_SYNC_COMMIT,0)){timing_show();return;}   /* not taken: the edit is not the window's now (the tick says why) */
 if(ts.st.pending){ts.saving=1;timing_show();return;}
 if(!timing_saved())timing_show();
}
static void timing_key(unsigned int key){
 if(ts.saving&&key!=KEY_BACK&&key!=KEY_EXIT)return;   /* waiting for the core's acknowledgement */
 switch(key){
 case KEY_LEFT:timing_set(ts.st.ms-TIMING_FINE_MS);break;
 case KEY_RIGHT:timing_set(ts.st.ms+TIMING_FINE_MS);break;
 case KEY_UP:timing_set(ts.st.ms+TIMING_COARSE_MS);break;
 case KEY_DOWN:timing_set(ts.st.ms-TIMING_COARSE_MS);break;
 case KEY_YELLOW:timing_set(0);break;
 case KEY_RED:case KEY_BLUE:
  if(timing_editable()&&(ts.st.caps&UB_SYNC_CAP_LINES)){ts.failed=0;(void)timing_op(UB_SYNC_LINE,key==KEY_RED?-1:1);timing_show();}
  break;
 case KEY_OK:timing_save();break;
 case KEY_BACK:case KEY_EXIT:timing_close(0);break;
 default:break;
 }
}
/* The payload's timer: the core's answers while open (a pending op or save, a value moved by
 * the core, the core gone or back). */
void timing_tick(void){
 struct ub_sync_state before=ts.st;int was=ts.unavailable,rc;
 if(!ts.open)return;
 if(!ts.linked)return;
 if(!ts.begun){   /* an older transaction owned the edit when this window opened: begin when it is free */
  rc=timing_op(UB_SYNC_BEGIN,0);ts.begun=rc==0;
  if(!ts.begun&&subs_engine_gone()){ov_end(ts.gen,UB_OV_END_LOST,0);return;}   /* no engine (said by a readable status): nothing will begin */
  if(was!=ts.unavailable||memcmp(&before,&ts.st,sizeof before))timing_show();
  return;
 }
 rc=timing_op(UB_SYNC_QUERY,0);
 /* the core says this window's edit is gone (another engine or playback, the controller ended
  * it, BEGIN never admitted; also while a Save is out): the window ends and the slot is free
  * for what waits (the encoding question). A status that could not be read never says that (the
  * core answers from its edit); an applied Save that missed the stick is not a loss */
 if(!rc&&ts.st.lost){ov_end(ts.gen,UB_OV_END_LOST,0);return;}
 /* BEGIN refused while the controller was busy: begin again, at most once a second */
 if(!rc&&ts.st.retry&&!ts.saving){uint32_t now;if(!ub_payload_now(&now)&&now!=ts.retry_s){ts.retry_s=now;ts.begun=0;}}
 if(ts.saving&&!rc&&!ts.st.pending){
  ts.saving=0;
  if(timing_saved())return;
 }
 if(was!=ts.unavailable||memcmp(&before,&ts.st,sizeof before))timing_show();
}
