/* The overlay manager: the one owner of apl_dispsrv's modal slot and of the
 * key lease snapshot CL0 (bytes: platform/bus/keys.h).
 *
 * With Helper's modules, apl_dispsrv's GTK main thread is the only thread that
 * calls these functions. The implementation lives in hosts/dispsrv/
 * (overlay_mgr.c); this interface sits in platform/ui/ because the subtitle
 * views in features/subtitles/ui/ (room, Synchronization, encoding) and the
 * host's own pages both open modals, and a feature may not include a host.
 *
 * One slot, four states:
 *   NONE                 every key takes its stock way
 *   PAGE(kind, gen)      a Helper page has the focus inside stock OPTIONS:
 *                        apl_mgr hands this process the colour keys
 *   MODAL(kind, gen)     one Helper window over the picture holds the keys
 *                        (playback, tray and power keys still reach stock)
 *   TAIL(gen, deadline)  the picker closed itself on the chosen file: for at
 *                        most UB_OV_TAIL_MS, RED is still the viewer's toggle
 * Every state change is one CL0 publication (ub_ov_cl0_state maps the state to
 * the CL0 bits). gen grows by one on every entry into PAGE or MODAL and is 0 in
 * NONE; TAIL keeps the gen of the picker it came from and accepts from it only RED.
 *
 * Rules (each has a transition test):
 *  - open(REPLACE) (a viewer's action) closes the current modal first, with
 *    UB_OV_END_REPLACED; open(WAIT) (the encoding question) is admitted only
 *    in NONE with stock OPTIONS not shown, and never pre-empts.
 *  - close(gen) acts only when gen is the current one: a stale close is a no-op.
 *  - One close point: every way out of MODAL ends with the end it was asked
 *    for, unless the modal's published lease has lapsed: then it ends
 *    UB_OV_END_EXPIRED (and a picker gets no tail). A republication of the
 *    button policy never extends a lease.
 *  - No callback calls the manager: opened(), key(), closed()
 *    and the host's callbacks run in a phase in which ub_ov_busy() is 1 and
 *    open, close, close_to_tail, refresh and tick are refused.
 *    key() asks for what follows through its action
 *    instead.
 *    Every native hook of the process checks ub_ov_busy() first and, when it
 *    is 1, leaves the windows alone.
 *  - While the manager is busy, key input is not dispatched: the key socket is
 *    masked out of the loop's watch set (ub_ui_loop_sync on entry and exit),
 *    so GDK's level-triggered watch never spins on records left queued.
 *  - No open is admitted before the key channel is open; apl_dispsrv retries
 *    the channel at most once a second from its tick.
 *  - The state is published before a closed modal's widgets go, and before an
 *    opened modal builds its widgets (opened()). opened() is atomic: when it
 *    fails it has already destroyed what it built, and closed() is not called.
 *    closed() runs exactly once for every modal whose opened() returned 0,
 *    after the publication, and is the one place a modal's window goes.
 *  - Keys reach a modal only through its key() callback, only with its gen,
 *    and only while its published lease is live (an expired one is closed first).
 */
#ifndef UB_UI_OVERLAY_H
#define UB_UI_OVERLAY_H
#include <stdint.h>
#include "platform/bus/keys.h"

/* What holds the keys; published as CL0 modal_kind (engage ctl dump keys).
 * Values are frozen: append only. */
enum ub_ov_kind {
 UB_OV_KIND_NONE    = 0,
 UB_OV_KIND_PICKER  = 1,   /* External Subtitles (overlay; also its OPTIONS page, and TAIL) */
 UB_OV_KIND_HELPER  = 2,   /* UB820 Helper page (overlay; also its OPTIONS page) */
 UB_OV_KIND_ROOM    = 3,   /* Subtitle Configurator */
 UB_OV_KIND_SYNC    = 4,   /* Synchronization window */
 UB_OV_KIND_ENC_ASK = 5,   /* encoding question (system-initiated) */
 UB_OV_KIND_ENC_ROW = 6,   /* Character Code chooser */
 UB_OV_KINDS        = 7
};
/* Local state numbers; never published as such (see ub_ov_cl0_state). */
enum ub_ov_state { UB_OV_S_NONE = 0, UB_OV_S_PAGE = 1, UB_OV_S_MODAL = 2, UB_OV_S_TAIL = 3 };
static inline uint32_t ub_ov_cl0_state(uint32_t s) {
 return s == UB_OV_S_MODAL ? UB_KEY_MODAL : s == UB_OV_S_PAGE ? UB_KEY_PAGE : s == UB_OV_S_TAIL ? UB_KEY_TAIL : 0u;
}

/* Why a modal ended (closed() callback). */
enum ub_ov_end {
 UB_OV_END_USER     = 1,   /* RETURN / its own close key */
 UB_OV_END_SELF     = 2,   /* the modal finished its job (saved, applied) */
 UB_OV_END_TAIL     = 3,   /* the picker closed itself on the chosen file; TAIL follows */
 UB_OV_END_REPLACED = 4,   /* a viewer's open of another modal (also from its own key()) */
 UB_OV_END_ABORT    = 5,   /* apl_mgr's CL1 abort aimed at this gen (power, tray, failed delivery) */
 UB_OV_END_EXPIRED  = 6,   /* its published lease lapsed (this thread stalled >= UB_OV_LEASE_MS) */
 UB_OV_END_LOST     = 7    /* what it shows is gone (subtitle engine ended, OPTIONS owner gone) */
 /* 8 reserved (never published: a failed opened() cleans up itself) */
};
enum ub_ov_how { UB_OV_REPLACE = 1, UB_OV_WAIT = 2 };

/* What key() asks for: the manager carries it out after key()
 * has returned, as the one transition of that press. */
enum ub_ov_act_kind {
 UB_OV_ACT_KEEP    = 0,    /* the modal stays */
 UB_OV_ACT_CLOSE   = 1,    /* close it with end */
 UB_OV_ACT_TAIL    = 2,    /* PICKER only: MODAL -> TAIL, closed(gen, UB_OV_END_TAIL) */
 UB_OV_ACT_REPLACE = 3     /* open next with UB_OV_REPLACE (this one ends REPLACED) */
};
struct ub_ov_action {
 uint32_t kind;                       /* enum ub_ov_act_kind; KEEP when key() leaves it */
 uint32_t end;                        /* CLOSE: enum ub_ov_end */
 const struct ub_ov_modal *next;      /* REPLACE: static or feature-owned, never the stack */
};

#define UB_OV_TAIL_MS   1500u   /* RED tail after the picker's self-close */
#define UB_OV_LEASE_MS  3000u   /* overlay / page deadline ahead of now; == UB_KEY_AHEAD_MAX_MS */
#define UB_OV_RENEW_MS  2000u   /* MODAL and PAGE republished when at most this much remains */

struct ub_ov;                   /* one per process, owned by hosts/dispsrv; opaque here */

/* A modal's callbacks; self is the feature's own context. None of them calls the
 * manager (refused).
 *  opened(gen)    after admission and publication: build the widgets. 0 ok;
 *                 nonzero: opened() has already destroyed what it built and
 *                 cleared its own state; the manager publishes the base state
 *                 again and closed() is not called.
 *  key(gen, key, act)  a press for this gen (repeat and release never reach
 *                 this process as input). act arrives as {KEEP, 0, 0}; key()
 *                 sets it to close the modal, turn the picker into its tail or
 *                 open the modal that replaces this one (e.g. the Helper
 *                 page's OK on Subtitle Configurator).
 *  closed(gen, end)  exactly once for every modal whose opened() returned 0,
 *                 after the new state is published: destroys the widgets (the
 *                 view marks itself closed first). It settles nothing on the
 *                 bus by itself; an op already admitted keeps its own receipt. */
struct ub_ov_modal {
 uint32_t kind;                                     /* enum ub_ov_kind, not NONE */
 int (*opened)(void *self, uint32_t gen);
 void (*key)(void *self, uint32_t gen, uint32_t key, struct ub_ov_action *act);
 void (*closed)(void *self, uint32_t gen, uint32_t end);
 void *self;
};

/* The modal's gen (!= 0), or 0 not admitted: WAIT while not NONE or while stock
 * OPTIONS is shown; key channel not open (no lease can be published, so no
 * modal could receive keys); the manager is busy (a callback runs); opened()
 * failed (it cleaned up itself); opened() outlived its lease (closed EXPIRED). */
uint32_t ub_ov_open(struct ub_ov *ov, const struct ub_ov_modal *m, uint32_t how);
/* 1 closed (with end, or UB_OV_END_EXPIRED when its lease lapsed); 0 gen is not the
 * current modal (stale close: no effect), or refused while the manager is busy. */
int ub_ov_close(struct ub_ov *ov, uint32_t gen, uint32_t end);
/* PICKER only: MODAL(PICKER, gen) -> TAIL(gen, now + UB_OV_TAIL_MS) in one
 * publication, then closed(gen, UB_OV_END_TAIL); a lapsed picker ends EXPIRED
 * without a tail. 1 done; 0 stale, not a picker, or busy. */
int ub_ov_close_to_tail(struct ub_ov *ov, uint32_t gen);
/* 1 when gen is the current MODAL (a feature checks before acting on a late answer). */
int ub_ov_current(const struct ub_ov *ov, uint32_t gen);
/* 1 while the manager runs a callback or a transition: every native
 * hook checks it first and then leaves the windows and the stock event alone. */
int ub_ov_busy(const struct ub_ov *ov);

#endif
