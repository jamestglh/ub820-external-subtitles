/* The other native entry points of apl_meda_bdplay with Helper:
 * ESL_Draw_Subtitle, ESL_Set_DisplayMode, ESL_Set_Attr and the OPTIONS popup's External row, as
 * backend_hooks.json installs them (1.82 and 1.85). The ESL originals are never called; the popup's toggle
 * calls its stock original. None of them runs controller code or waits: Set_DisplayMode and Set_Attr post
 * latest-value records under hook_q_lock (a leaf) and wake the controller, Draw gives its whole second to the
 * clock thread's mailbox; each returns its native value from what the controller publishes (an engine runs:
 * 0, else 3, as stock answers without a file). This unit's own state: which thread is inside the popup's
 * toggle, and the posts. */
#define _GNU_SOURCE
#include <pthread.h>
#include "hosts/bdplay/bdplay.h"
#include "features/subtitles/model/set_attr_record.h"

/* the stock entries the manifest fills (backend_hooks.json) */
int (*ub_original_draw)(uint32_t);
int (*ub_original_set_attr)(const int32_t *);
int (*ub_original_set_display)(uint32_t);
int (*ub_original_srt_toggle)(int);

/* The slots: the viewer's toggle, the firmware's display switches (two slots, never
 * merged), one per Set_Attr selector; each the latest record posted, seq 0 empty. */
enum { SLOT_VIEWER=0, SLOT_FW=1, SLOT_ATTR=2 };
_Static_assert(SLOT_ATTR+UB_ATTR_SYNC+1==UB_HOOK_SLOTS,"one slot per display kind and per Set_Attr selector");
/* inside the popup's toggle (0x18544): the calling thread, and how many such calls are in progress;
 * seq and slot under hook_q_lock */
static struct ub_hooks_ctx {
 volatile uint32_t viewer_toggle;pthread_t viewer_thread;
 uint32_t seq;
 struct ub_hook_post slot[UB_HOOK_SLOTS];
} hk;
static struct ub_hooks_start { pthread_mutex_t q; } hks={PTHREAD_MUTEX_INITIALIZER};   /* hook_q_lock */

/* one record into its slot, stamped from the one sequence and with the playback the hook saw */
static void hook_post(unsigned slot,uint32_t kind,const int32_t rec[5]){
 struct ub_hook_post *p=&hk.slot[slot];unsigned i;
 pthread_mutex_lock(&hks.q);
 if(!++hk.seq)hk.seq=1;
 p->seq=hk.seq;p->play_gen=ub_life_play_gen();p->kind=kind;   /* read in the lock: a later post never names an older playback */
 for(i=0;i<5;i++)p->rec[i]=rec[i];
 pthread_mutex_unlock(&hks.q);
 ub_ctl_wake();
}
unsigned ub_hooks_take(struct ub_hook_post out[UB_HOOK_SLOTS]){
 unsigned n=0,i,j;
 pthread_mutex_lock(&hks.q);
 for(i=0;i<UB_HOOK_SLOTS;i++)if(hk.slot[i].seq){out[n++]=hk.slot[i];hk.slot[i].seq=0;}
 pthread_mutex_unlock(&hks.q);
 for(i=1;i<n;i++)for(j=i;j&&(int32_t)(out[j].seq-out[j-1].seq)<0;j--){struct ub_hook_post t=out[j];out[j]=out[j-1];out[j-1]=t;}
 return n;
}

/* ESL_Draw_Subtitle 0x1d194: the firmware's whole-second play time, once a second while it plays. It goes to
 * the clock thread (media_clock.h's Draw mailbox), which decides whether it is the coarse clock. */
int ub_hook_draw(uint32_t time) {
 int rc=ub_ctl_engine_present()?0:3;
 ub_clock_draw_post(ub_life_play_gen(),time,(uint32_t)ub_engines.ms());
 ub_clock_wake();ub_life_bootstrap();return rc;
}
/* ESL_Set_DisplayMode (0x1d4e0, 0 = on) from the firmware's OPTIONS toggle and its own switches (STOP, PLAY,
 * the post-Open path 0x189a0(1) on the Open thread): the viewer's own toggle when it comes from inside the
 * popup's toggle on that same thread (the controller keeps the two apart). */
int ub_hook_set_display(uint32_t mode) {
 int viewer=atomic_read(&hk.viewer_toggle)&&pthread_equal(hk.viewer_thread,pthread_self());
 int32_t rec[5]={(int32_t)mode,0,0,0,0};
 hook_post(viewer?SLOT_VIEWER:SLOT_FW,viewer?UB_POST_VIEWER:UB_POST_FW,rec);
 return ub_ctl_engine_present()?0:3;
}
/* Stock APL_MEDA_BDPLAY_chg_srt_to_ds (0x18544 in 1.82 and 1.85): event 0x8eb5,
 * the OPTIONS popup's External row (UP / DOWN in the popup). It toggles play_dat b5 and calls
 * the display wrapper 0x14370 -> ESL_Set_DisplayMode (ub_hook_set_display) on this
 * thread: switches inside it are the viewer's. The firmware's main loop is one thread, so no
 * firmware switch interleaves; the thread is checked all the same. */
int ub_hook_srt_toggle(int how) {
 int rc;
 hk.viewer_thread=pthread_self();__sync_add_and_fetch(&hk.viewer_toggle,1);
 rc=ub_original_srt_toggle?ub_original_srt_toggle(how):0;
 __sync_sub_and_fetch(&hk.viewer_toggle,1);
 return rc;
}
/* ESL_Set_Attr 0x1d2ac: the player's subtitle settings, for Helper's kept settings and TEXT. A record the
 * controller would ignore (a selector the player does not send, out-of-range fields even without the sync
 * field) is not posted, so it never displaces a valid one of its selector. */
int ub_hook_set_attr(const int32_t *attrs) {
 if(attrs&&attrs[0]>=UB_ATTR_WHOLE&&attrs[0]<=UB_ATTR_SYNC){
  int32_t rec[5];unsigned i;
  for(i=0;i<5;i++)rec[i]=attrs[i];
  if(!ub_attr_valid(rec)&&(rec[0]==UB_ATTR_WHOLE||rec[0]==UB_ATTR_SYNC)){int32_t s=rec[UB_ATTR_SYNC];rec[UB_ATTR_SYNC]=0;i=(unsigned)ub_attr_valid(rec);rec[UB_ATTR_SYNC]=s;}
  else i=(unsigned)ub_attr_valid(rec);
  if(i)hook_post(SLOT_ATTR+(unsigned)rec[0],UB_POST_ATTR,rec);
 }
 return ub_ctl_engine_present()?0:3;
}

#ifdef UB_HOST_TEST
void ub_hooks_test_reset(void) UB_BD_LOCAL;
void ub_hooks_test_reset(void){hk=(struct ub_hooks_ctx){0};hks=(struct ub_hooks_start){PTHREAD_MUTEX_INITIALIZER};}
#endif
