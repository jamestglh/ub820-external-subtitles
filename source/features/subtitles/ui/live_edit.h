/* apl_dispsrv's one owner of bdplay's live edit (with Helper's modules): the Synchronization
 * window and GREEN both edit through it. bdplay's controller holds one live edit at a time (EDIT_* ops of the SUBTITLE
 * family, its param UB_LIVE_SYNC or UB_LIVE_BRIGHTNESS); this module holds the process's one record of it.
 *
 * Invariant (one owner, ownership ends only on evidence): the record ends only on bdplay's terminal evidence for that
 * edit id (an answer or receipt that says the edit is over or was never admitted), on a new bdplay incarnation, or on
 * a link refused for good. STATUS is display only: no STATUS, an undecodable one or one that does not show the edit
 * never ends the record. The one stated exception: a CANCEL refused with UB_BAD_PATH or a negative bus result, or
 * refused twice with any other unexpected result, ends the record and logs it (re-sending the same bytes cannot
 * succeed; unreachable with one build and one codec).
 *
 * Shape: pure pull. live_edit_pump() runs from the menu's 100 ms timer and at the end of every call below that
 * changes the record (ub_edit_query only reads); it reads
 * the link's level getters (sub_link_ready, sub_link_incarnation, sub_link_refused) and its own ticket, reduces a
 * final outcome, then sends at most one op. The link never calls into this module (boundaries.json include_owner:
 * sub_link.c does not reach this header), so nothing here runs on the link's stack; a pump is never nested (one that
 * would run inside another returns at once), and a want set during a send is kept.
 *
 * One op of the edit is out at a time. A window's wants (a value, a line step, a save, its end) are kept and sent in
 * that order: CANCEL once the edit's window is gone; PREVIEW of the newest value; LINE; COMMIT of the value bdplay is
 * known to hold (else that value is previewed first). Depth 1: a BEGIN is not even sent while a record exists.
 *
 * GTK main thread only (the menu payload). */
#ifndef UB_SUBTITLES_UI_LIVE_EDIT_H
#define UB_SUBTITLES_UI_LIVE_EDIT_H
#include <stdint.h>

/* a window's view of its edit (ub_edit_query) */
enum { UB_EDIT_S_BEGIN = 1,      /* BEGIN out: not admitted yet (the window may already set a value) */
       UB_EDIT_S_OWNED = 2,      /* admitted and the window's */
       UB_EDIT_S_CLOSING = 3,    /* the window ended it (ub_edit_end): its CANCEL goes or is out */
       UB_EDIT_S_ENDED = 4 };    /* over: end says how */
enum { UB_EDIT_END_NONE = 0,
       UB_EDIT_END_SAVED = 1,       /* COMMIT applied and on the stick */
       UB_EDIT_END_NOT_SAVED = 2,   /* COMMIT applied, not on the stick (detail says why) */
       UB_EDIT_END_UNCONFIRMED = 3, /* COMMIT applied, the save's outcome unknown */
       UB_EDIT_END_CANCELLED = 4,   /* its window ended it and the CANCEL was answered DONE: the value before is back */
       UB_EDIT_END_RETRY = 5,       /* BEGIN not admitted while another edit ran (BUSY past the give-up): ask again */
       UB_EDIT_END_LOST = 6,        /* refused, never admitted, ended by bdplay, another engine, or unknown */
       UB_EDIT_END_CLOSED = 7 };    /* its window ended it, and it ended without that evidence (the CANCEL refused: not
                                     * ours any more, no engine; another engine): nothing says the value went back */
struct ub_edit_q {
 int state;          /* UB_EDIT_S_* */
 int end;            /* UB_EDIT_END_* when ENDED */
 int32_t value;      /* the edit's value as the owner knows it (ENDED by a COMMIT: the value committed) */
 int pending;        /* an op of the edit is out or wanted ("..."): BEGIN, PREVIEW, LINE, COMMIT, CANCEL */
 int commit;         /* a save is wanted or out (keys that change the value are not taken) */
 int saving;         /* its COMMIT is out (admitted: the save runs) */
 int refused;        /* OWNED: the last OK did not save (the edit is still open: OK may save again) */
 int32_t result;     /* the refusal's result (UB_SUB_E_LAG, UB_NO_ENGINE, ...; 0 given up or lost) */
 int32_t detail;     /* ENDED by a COMMIT: its receipt's detail (UB_SYNC_SAVE_* or UB_SUB_BRIGHT_*) */
 uint32_t epoch;     /* not ENDED: the playback the edit was begun in (STATUS play_gen) */
};

#pragma GCC visibility push(hidden)
/* A new edit of param (UB_LIVE_SYNC needs an ACTIVE subtitle): its id, or 0 when none can begin now (a record
 * exists, the link is not ready, no decoded STATUS of this engine, no subtitle). The window asks again later. */
uint32_t ub_edit_begin(uint32_t param);
/* The window's wants for its edit id: 0 taken, -1 not (not that edit, or it is closing or over). A value and a save
 * may be asked while BEGIN is out (they go once it is admitted; a value set then is kept over the admitted one); a
 * line step needs the edit admitted. */
int ub_edit_set(uint32_t id, int32_t value);
int ub_edit_line(uint32_t id, int dir);          /* UB_LIVE_SYNC: -1 last, +1 next line now */
int ub_edit_commit(uint32_t id);
/* The window of (param, id) is gone or no longer wants the edit: its CANCEL goes once nothing of it is out; an edit
 * that ended already, or another param's or id's, is left as it is. Called by every close path of a window before it
 * drops its id. */
void ub_edit_end(uint32_t param, uint32_t id);
/* What became of edit id, as of the owner's last pump (a read: it sends nothing, so a window may call it while it
 * draws): 1 the current record or an edit that ended last for its param, 0 unknown (ENDED, LOST). */
int ub_edit_query(uint32_t id, struct ub_edit_q *q);
/* the owner's turn: the link's state, the out op's outcome, the next op */
void live_edit_pump(void);
#ifdef UB_HOST_TEST
void live_edit_test_reset(void);
#endif
#pragma GCC visibility pop
#endif
