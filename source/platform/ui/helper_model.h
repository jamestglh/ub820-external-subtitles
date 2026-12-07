/* The Helper settings model of a UI process (apl_dispsrv's Helper page, apl_setting's tile).
 * One instance per process, owned by its GTK main thread.
 *
 * Pure: it is fed decoded bus traffic (the SYSTEM and STORE STATE topic bodies, the link state and
 * the answers to its own mutations) and answers what each row shows. It sends nothing, owns no
 * descriptor and keeps no time; the process's bus adapter (ui_bus.h) feeds it and sends the
 * mutations. Every user-visible text of the model is in one table (helper_model.c), so the wording
 * is changed in one place; "Saved" is shown only for a settlement that says SAVED.
 *
 * A change of mine is tracked by its ticket until DONE gives its chg, then by equality with the
 * topic's chg/saved_chg/effect_chg (never "at least"): a newer chg is someone else's later change,
 * and my row then shows the current state without claiming a result for mine. A new engage (a new
 * epoch, or the link going down) drops every change of mine at once.
 */
#ifndef UB_HELPER_MODEL_H
#define UB_HELPER_MODEL_H
#include <stdint.h>
#include "platform/supervisor/system_wire.h"
#include "platform/store/store_wire.h"

/* The one text table (index = enum hm_text). */
enum hm_text {
 HM_T_NONE = 0,         /* "" : nothing to say */
 HM_T_WAITING,          /* before the first snapshot: the row is inert */
 HM_T_NOT_RESPONDING,   /* link down: the last snapshot, greyed */
 HM_T_APPLYING,
 HM_T_SAVING,
 HM_T_SAVED,
 HM_T_APPLIED_ONLY,
 HM_T_NOT_SAVED,        /* detail: the reason's text */
 HM_T_SAVE_UNKNOWN,
 HM_T_EFFECT_FAILED,
 HM_T_EFFECT_UNKNOWN,
 HM_T_WORKING,          /* an action runs */
 HM_T_DONE,
 HM_T_FAILED,
 HM_T_SUPERSEDED,
 HM_T_REFUSED_UNAVAILABLE,
 HM_T_REFUSED_GATE,
 HM_T_REFUSED_OTHER,
 HM_T_BANNER_GATE,
 HM_T_BANNER_NO_MEDIA,
 HM_T_BANNER_AMBIGUOUS,
 HM_T_BANNER_UNREADABLE,
 HM_T_BANNER_UNVERIFIED,
 HM_T_BANNER_OVERDUE,
 HM_T_BANNER_LOCKED_OUT,
 HM_T_COUNT
};
const char *hm_text(unsigned id);
/* The user text of a store reason (enum ub_store_reason), for "Not saved: <reason>". */
const char *hm_reason_text(unsigned reason);

/* What a row shows. status: the line under the value (HM_T_NONE: none); detail: the reason's
 * text for HM_T_NOT_SAVED (else 0); note: engage's own note for the record, NUL-terminated. */
struct hm_row {
 uint16_t id;
 uint8_t known;     /* 0: no snapshot holds this id (the row is inert) */
 uint8_t avail;     /* 1: offered (module enabled and ready) */
 uint8_t stale;     /* 1: link down, the values are the last snapshot's */
 uint8_t mine;      /* 1: the status is about my own newest change */
 int32_t value;     /* effective value, -1 unknown */
 unsigned status;   /* enum hm_text */
 const char *detail;
 char note[UB_SYS_NOTE_MAX + 1];
};

enum { HM_FRESH_SYS = 1, HM_FRESH_STORE = 2 };
enum hm_answer { HM_A_DONE = 1, HM_A_REFUSED = 2, HM_A_GONE = 3 };   /* GONE: coalesced, abandoned or lost */
enum hm_mine_state { HM_M_NONE = 0, HM_M_SENT = 1, HM_M_ADMITTED = 2, HM_M_REFUSED = 3 };
struct hm_mine { uint32_t ticket, chg; uint8_t state, refusal; uint16_t reserved; };

struct helper_model {
 uint8_t link_up, have_sys, have_store;
 uint8_t fresh;                           /* HM_FRESH_*: received on the current connection */
 struct ub_sys_snapshot sys;
 struct ub_store_state_hdr store;
 struct hm_mine opt[UB_SYS_O_LAST + 1];   /* by option id */
 struct hm_mine act[UB_SYS_A_LAST + 1];   /* by action id */
};

void helper_model_init(struct helper_model *m);
/* The link to engage went down (0) or came up (1). Down drops every change of mine at once, before
 * any snapshot of the next engage arrives; the rows keep the last snapshot, greyed, until the current
 * connection has delivered a SYSTEM snapshot (READY alone does not make an old snapshot current), and
 * the banner and the log-save offer need this connection's STORE STATE too. */
void helper_model_link(struct helper_model *m, int up);
/* A SYSTEM topic body. 0 taken; -1 malformed (the model is unchanged). A new epoch drops every change
 * of mine. */
int  helper_model_system(struct helper_model *m, const uint8_t *body, uint32_t len);
/* A STORE STATE topic body. 0 taken; -1 malformed (unchanged). */
int  helper_model_store_state(struct helper_model *m, const uint8_t *body, uint32_t len);
/* A mutation was queued: SET_OPTION of option (action 0) or ACTION action (option 0), with its
 * client ticket. It becomes the one tracked ticket of that row; an older one is forgotten (its
 * later answers are ignored, e.g. a COALESCED). */
void helper_model_sent(struct helper_model *m, uint16_t option, uint16_t action, uint32_t ticket);
/* The answer to a tracked ticket: DONE with its chg, REFUSED with its code, GONE. Unknown tickets
 * are ignored. BUSY is not an answer (the client retries). */
void helper_model_answer(struct helper_model *m, uint32_t ticket, unsigned answer, uint32_t chg_or_code);
/* What option id (or action id) shows. 0 filled, -1 not an id of this build. */
int  helper_model_row(const struct helper_model *m, uint16_t option, struct hm_row *r);
int  helper_model_action_row(const struct helper_model *m, uint16_t action, struct hm_row *r);
/* The banner over the rows (enum hm_text), HM_T_NONE when saving works. */
unsigned helper_model_banner(const struct helper_model *m);
/* 1 when "Save log to USB" can be offered: log mode menu, writes enabled on this firmware. */
int  helper_model_log_save_offered(const struct helper_model *m);
#endif
