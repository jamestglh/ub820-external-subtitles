/* apl_dispsrv's one link to the subtitle engine (with Helper's modules):
 * the bdplay.sock client (role DISPSRV), a source of the process's GTK loop adapter
 * (platform/ui/ui_bus.h), on the GTK main thread only. It keeps what bdplay's controller publishes (STATUS, the
 * last complete catalogue: the CATALOGUE topic and its LIST pages, ENC_OFFER) and the state of every mutation its
 * users sent, by ticket. Its users are the picker (listings, SELECT, ON / OFF), the live edit's owner (live_edit.c:
 * the Synchronization window's and GREEN's EDIT_* ops) and the encoding views (ub_enc_link, links.h). Nothing is
 * called back: a user asks for its ticket's state on its own tick (level-triggered); this file never includes a
 * user's header (boundaries.json include_owner).
 *
 * STATUS: a body that does not decode leaves no status (sub_link_up 0, sub_link_status 0) on a READY link, counted
 * and logged once per engine incarnation; its display users say so, and nothing owned depends on it.
 *
 * The room's preview: sub_link_room_preview puts the look as a blob of this process and sends ROOM_PREVIEW
 * with the next seq of this process; the blob is dropped once its ticket is final; sub_link_room_stop
 * ends it at the engine. ROOM_ENGINE (TEXT's view for the room) and ROOM_SHOWN (the last picture drawn) are kept.
 *
 * The engine's incarnation: every new bdplay (a LINK READY that is not resumed) is a new server number; a ticket,
 * a listing or an offer of an older one never answers for the new one (the bus reports its tickets LOST).
 */
#ifndef UB_SUBTITLES_UI_SUB_LINK_H
#define UB_SUBTITLES_UI_SUB_LINK_H
#include <stdint.h>
#include "platform/ui/ui_loop.h"
#include "features/subtitles/model/subtitle_ops.h"
#include "features/subtitles/model/subtitle_wire.h"

/* What the picker, the Subtitle Settings panel and the windows show: bdplay's STATUS and its last complete
 * catalogue (the catalogue's own result and line: shown when not OK). */
struct sub_view {
 uint32_t epoch;              /* STATUS play_gen: the playback every mutation names (0: no status) */
 uint32_t active,enabled,display_intent,subtitle_state;
 uint32_t brightness_percent,brightness_known,brightness_available,text_level;
 uint32_t edit_id,edit_owner,edit_param,edit_phase;
 int32_t sync_ms; uint32_t sync_gen,sync_window,sync_lines;
 uint32_t recover_engine,recover_session,text_session,text_encoding;
 char current[UB_PATH_BYTES];
 uint32_t cat_rev,count,list_kind; int32_t result; char dir[UB_PATH_BYTES],message[UB_SUB_MESSAGE_BYTES];   /* list_kind: ub_sub_list_kind */
 struct ub_item items[UB_MAX_ITEMS];
};
/* a ticket's state as the bus reported it last (UB_BUS_M_*; outcome, result, detail, value of its answer or
 * receipt) */
struct sub_ticket { uint8_t state, outcome; int32_t result, detail, value; };

#pragma GCC visibility push(hidden)
int  sub_link_start(struct ub_ui_loop *loop);   /* opens the client and adds it to the loop; 0 / -1; once */
int  sub_link_up(void);                          /* READY, with a STATUS of this server incarnation */
int  sub_link_gone(void);                        /* a link that was up is not (no engine now); 0 before the first */
uint32_t sub_link_server(void);                  /* the server incarnation's number while up (0 none, or not up) */
/* The link alone, whatever STATUS says: READY; the engine incarnation's number (+1 at every new engine, 0 before
 * the first READY, never 0 again: a reconnect to the same engine keeps it); LINK_REFUSED (for good in this process).
 * Level-triggered: their users read them at their own pump; nothing is called back. */
int  sub_link_ready(void);
uint32_t sub_link_incarnation(void);
int  sub_link_refused(void);
void sub_link_view(struct sub_view *v);          /* the latest status and complete catalogue (zero when none) */
const struct ub_sub_status *sub_link_status(void);   /* 0 while not up */
/* a mutation of the family: 0 queued (*ticket); -1 not (the link not READY, no free ticket, the bus refused it locally).
 * A DONE answer with a 4-byte body sets the ticket's value from it (EDIT_BEGIN's admitted value). */
int  sub_link_send(uint16_t op, const void *body, uint16_t len, uint32_t key, uint32_t give_up_ms, uint32_t *ticket);
int  sub_link_ticket(uint32_t ticket, struct sub_ticket *out);   /* 1 known, 0 not (never sent, or released) */
void sub_link_release(uint32_t ticket);
int  sub_link_abandon(uint32_t ticket);          /* 0 abandoned (it was not admitted yet) */
/* A listing of a folder (flat: every file of the stick, path its fallback folder): 0 asked. The latest asked is
 * the one sub_link_listed follows: 1 once when its catalogue is complete (sub_link_view has it), -1 once when it
 * was superseded or lost (another listing, another engine), 0 while it runs or none. */
int  sub_link_list(int flat, const char *path);
int  sub_link_listed(void);
int  sub_link_listing(void);                     /* a listing of ours runs */
/* The room's preview: 0 sent; -1 no engine or refused locally; -2 no room for its blob now (sent again at the next
 * change). facts' seq and look are the link's. */
int  sub_link_room_preview(const struct ub_sub_room_preview *facts, const char *look, uint32_t n);
void sub_link_room_stop(void);                  /* owed to the engine until it answers (sent again by the pump) */
int  sub_link_room_resend(void);                 /* 1 once when the latest preview did not reach the engine: send again */
int  sub_link_room_engine(struct ub_sub_room_engine *out);   /* 1 with TEXT's view of this incarnation, 0 none */
int  sub_link_room_shown(struct ub_sub_room_shown *out);     /* 1 with the last picture drawn, 0 none */
uint32_t sub_link_connection(void);              /* +1 at every READY (0 while not up): the room sends its picture again */
/* TEXT's record for its current file (ENC_OFFER) of this incarnation and playback; 0 none */
const struct ub_enc_choice *sub_link_offer(void);
#ifdef UB_HOST_TEST
uint32_t sub_link_status_bad(void);              /* STATUS bodies that did not decode, this process */
struct ub_bus_client *sub_link_test_client(void);   /* the e2e test drives the client's descriptors itself */
void sub_link_test_drain(void);                  /* its events taken, as the loop source does */
void sub_link_test_reset(void);
#endif
#pragma GCC visibility pop
#endif
