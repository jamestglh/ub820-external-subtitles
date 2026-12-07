/* The subtitle views of apl_dispsrv (with Helper's modules): what each offers the host
 * (hosts/dispsrv) and the others. All of them run on apl_dispsrv's UI thread, as modals of the
 * slot (platform/ui/slot.h) or inside the Helper pages (platform/ui/page.h).
 *   picker.c    External Subtitles: the list, its header and the brightness window, over the process's one
 *               link to the subtitle engine (sub_link.c: bdplay.sock; also the encoding link's core, links.h);
 *               GREEN's edit through the process's one live-edit owner (live_edit.c, also the Synchronization
 *               link's core)
 *   room.c      the Subtitle Configurator
 *   timing.c    the Synchronization window
 *   encoding.c  the file's encoding: the question and the Character Code chooser */
#ifndef UB_SUBTITLES_UI_VIEWS_H
#define UB_SUBTITLES_UI_VIEWS_H
#include <stddef.h>
#include <stdint.h>
#include "platform/ui/slot.h"
#include "features/subtitles/ui/sub_link.h"

enum { ENC_ASK = 1, ENC_ROW = 2 };   /* open_encoding: the question, the Character Code chooser */

#pragma GCC visibility push(hidden)
/* ---- picker.c: the page's part the host draws and routes ---- */
unsigned int sub_rows(void);              /* the rows the list shows now */
void render_subs(void);
int create_subs_widgets(int y0);
void place_focus(void);                   /* after a new list */
int subs_key(unsigned int key);           /* PK_*: a key on the list or its header */
void picker_load(void);                   /* the saved view and order, when the page opens */
void list_open(void);                     /* the list for the view */
void mb_detach(void);                     /* a page change no longer wants the picker's answer */
void toggle_subs(void);                   /* RED, CLEAR, the checkbox: subtitles on or off */
/* the brightness window (GREEN) */
int render_brightness(void);              /* 0 shown; -1 it could not be built (the edit is cancelled) */
void brightness_key(unsigned key);
void brightness_abort(void);              /* GREEN's edit, if any, ended at the live-edit owner (every close path) */
void brightness_pump(void);
int brightness_edited(void);              /* a brightness edit of this process is open or being restored */
/* the engine's state and the page's tickets, from the host's timer (the link's RAM: no I/O) */
void read_status(void);
void picker_poll(void);
void auto_list(void);
void select_deadline(void);
void display_flush(void);
void subtitle_links_pump(void);           /* the encoding link to its outcome, the room's owed Stop (sub_link.c) */
int subs_engine_live(void);               /* a subtitle engine runs now (the link is up) */
int subs_engine_gone(void);               /* the link that was up is down: no engine runs */

/* ---- room.c ---- */
void room_open(int adjust);
const struct ub_ov_modal *room_modal_for(int adjust);
void room_tick(int poll);
const char *room_summary(void);           /* the Helper page row's value */
/* engage's STYLE topic, the answers to the room's STYLE_SAVE, the link going down or up (the
 * process's link to engage, hosts/dispsrv/hooks.c, hands them over; bodies borrowed) */
void room_style_topic(const uint8_t *body,uint16_t len);
void room_style_answer(uint32_t ticket,uint8_t state,int32_t result,const uint8_t *body,uint16_t len);
void room_style_link(int up);
int room_shown(void);

/* ---- timing.c ---- */
void open_timing(void);
void timing_tick(void);
int timing_value(int *ms,unsigned int *caps);
void timing_format(int ms,char *out,size_t cap);
int timing_shown(void);

/* ---- encoding.c ---- */
void open_encoding(int mode);
void enc_tick(void);
unsigned int enc_row_state(int file);
const char *enc_row_value(int file);
#pragma GCC visibility pop
#endif
