/* The overlay manager's host side in apl_dispsrv (with Helper's modules): what the rest of
 * the process gives it and calls on it. The windows' side is platform/ui/overlay.h.
 * One manager per process, on the GTK main thread.
 */
#ifndef UB_DISPSRV_OVERLAY_MGR_H
#define UB_DISPSRV_OVERLAY_MGR_H
#include <stdint.h>
#include "platform/ui/overlay.h"
#include "platform/ui/ui_loop.h"
#include "platform/bus/keys.h"
#include "platform/bus/key_check.h"

/* The one re-entrancy rule: the manager runs one thing at a time.
 * Outside IDLE every slot change, refresh, tick and key dispatch is refused, keys.sock is
 * masked, and ub_ov_busy() is 1 for the process's native hooks. No call is accepted outside
 * IDLE (none from inside a callback either). */
enum ub_ov_phase {
 UB_OV_P_IDLE    = 0,
 UB_OV_P_HOST    = 1,   /* a host callback (ub_ov_host) runs */
 UB_OV_P_CLOSING = 2,   /* a transition: published, a modal's closed() runs */
 UB_OV_P_OPENING = 3,   /* a transition: published, the new modal's opened() runs */
 UB_OV_P_KEY     = 4    /* a modal's key() runs; its action follows */
};

/* What the manager asks of the process. Every function is a read or an action on the
 * process's own pages; none of them may open or close a modal (the manager refuses it). */
struct ub_ov_host {
 void *ctx;
 int (*options_shown)(void *ctx);        /* stock OPTIONS is up (WAIT admission) */
 uint32_t (*page_focus)(void *ctx);      /* UB_OV_KIND_PICKER/HELPER: a Helper page has the focus in OPTIONS; 0 none */
 int (*helper_page_shown)(void *ctx);    /* a Helper page is shown in OPTIONS, focused or as the tile's preview */
 int (*engine_live)(void *ctx);          /* a subtitle engine runs (INTERNET opens the picker only then) */
 uint32_t (*button_policy)(void *ctx);   /* UB_KEY_NETFLIX_HELPER | ... (the existing marker files) */
 const struct ub_ov_modal *(*modal)(void *ctx, uint32_t kind);   /* the PICKER and HELPER overlays */
 void (*tail_red)(void *ctx);            /* RED in the tail: the viewer's toggle, no window */
 void (*page_key)(void *ctx, uint32_t key);   /* a colour key for the focused page */
};

struct ub_ov {
 const struct ub_ov_host *host;
 struct ub_ui_loop *loop;
 struct ub_key_channel ch;
 int open, tried;
 uint32_t next_try_ms;
 /* the slot */
 uint32_t state, kind, gen, tail_until, lease_until, policy;
 struct ub_ov_modal modal;               /* the current MODAL's callbacks (a copy) */
 uint32_t phase;                         /* enum ub_ov_phase: what runs now (IDLE: nothing) */
 uint32_t key_watch_gen;                 /* keys.sock's watch set: masked while not IDLE */
 struct ub_key_abort_seen seen;
 /* counters for tests and the log */
 uint32_t publications, refused;
 uint32_t last_end;                      /* the end the last closed() was given (tests, the log) */
};

/* The process's one manager. init does not open the channel; the first tick does. */
void ub_ov_init(struct ub_ov *ov, const struct ub_ov_host *host, struct ub_ui_loop *loop);
/* The host's 100 ms tick: the channel (first open, then at most once a second while it
 * fails), lapse, renewal, the tail's end, page focus, button policy and the CL1 consume
 * path. */
void ub_ov_tick(struct ub_ov *ov);
/* Page focus or the button policy may have changed (the host calls it after its own
 * routing); a no-op while busy. A policy change never extends a lease. */
void ub_ov_refresh(struct ub_ov *ov);
/* The slot's state for the host's own decisions (UB_OV_S_*, kind, gen). */
uint32_t ub_ov_state(const struct ub_ov *ov, uint32_t *kind, uint32_t *gen);
/* keys.sock as a loop source (the channel's receiver; masked during transitions). */
const struct ub_ui_source *ub_ov_key_source(struct ub_ov *ov);
/* Close the channel (tests; the process never does). */
void ub_ov_shutdown(struct ub_ov *ov);
#endif
