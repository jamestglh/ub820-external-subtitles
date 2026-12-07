/* The controller's request and state model (hosts/bdplay/controller.c): a decoded
 * SUBTITLE request (subtitle_wire.h's bodies) and the state STATUS and CATALOGUE are rendered from. Types only, for
 * the controller and the tests that drive process() (with Helper; bdplay's payload). No state, no platform/bus/bus.h. */
#ifndef UB_BDPLAY_SUB_STATE_H
#define UB_BDPLAY_SUB_STATE_H
#include <stdint.h>
#include "features/subtitles/model/subtitle_ops.h"
#include "features/subtitles/model/subtitle_wire.h"
struct ub_sub_req {
 uint32_t op,seq,epoch;               /* epoch: the playback generation the request names (STATUS play_gen) */
 uint32_t session,pid;                /* the sender's bus session and pid (0: a test's) */
 char path[UB_PATH_BYTES];            /* SELECT; LIST, LIST_FLAT */
 struct { uint32_t value; } text_level;                 /* SET_TEXT_LEVEL */
 struct { uint32_t edit,param; int32_t value; } live;   /* EDIT_* */
 struct ub_sub_enc enc;               /* SET_ENCODING: the offer it answers, the encoding, the flags */
};
struct ub_sub_receipt { uint32_t id,session,op,outcome; int32_t result,detail,value; };
#define UB_SUB_RECEIPTS 8u
/* The controller's published state: STATUS and CATALOGUE are rendered from it (sv_render); result and message are
 * the last answer and its line (the dump's, never a topic: every request's own answer is its bus answer). */
struct ub_sub_state {
 uint32_t epoch;                      /* the playback generation: +1 at every adopt and settle */
 int32_t result;
 uint32_t enabled,active,count;
 char current[UB_PATH_BYTES],dir[UB_PATH_BYTES],message[128];
 struct ub_item items[UB_MAX_ITEMS];
 /* the catalogue's own answer: its revision (+1 at every list installed), the listing it answers (its io ticket),
  * the listing in flight, its result and line */
 uint32_t cat_rev,cat_list,cat_pending,cat_kind; int32_t cat_result; char cat_message[128];
 uint32_t text_level,brightness_percent,brightness_known,brightness_available;
 uint32_t brightness_edit,brightness_edit_epoch,brightness_base_raw,brightness_phase;
 uint32_t brightness_owner_pid,brightness_owner_session;
 uint32_t brightness_commit_seq,brightness_commit_epoch,brightness_commit_percent,brightness_commit_level;
 uint32_t brightness_pid;             /* this process (the edit's owner checks and the dump) */
 uint32_t edit_param; int32_t sync_ms; uint32_t sync_gen,sync_caps,sync_save,sync_commit_seq; int32_t sync_commit_ms;
 uint32_t subtitle_state,text_encoding,recover_engine,recover_session,text_session,display_intent;
 struct ub_sub_sync_saved sync_saved; /* the playback's last sync save, its first terminal result (STATUS, 4.1) */
 uint32_t receipt_next; struct ub_sub_receipt receipts[UB_SUB_RECEIPTS];
};
#define UB_STATUS_SYNC_LINES 1u      /* sync_caps: a cue index (Last / Next line now) */
#define UB_STATUS_SYNC_WINDOW 2u     /* sync_caps: the live edit of D is open */
/* the last answer or receipt with this id (tests, the dump) */
static inline const struct ub_sub_receipt *ub_receipt_find(const struct ub_sub_state *s,uint32_t id){
 if(!id)return 0;
 for(unsigned i=0;i<UB_SUB_RECEIPTS;i++){unsigned k=(s->receipt_next-1u-i)&(UB_SUB_RECEIPTS-1u);if(s->receipts[k].id==id&&s->receipts[k].outcome)return &s->receipts[k];}
 return 0;
}
_Static_assert((UB_SUB_RECEIPTS&(UB_SUB_RECEIPTS-1u))==0u,"the ring's index is a mask");
#endif
