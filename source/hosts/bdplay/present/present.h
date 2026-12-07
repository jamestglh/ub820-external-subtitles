/* The one presenter of apl_meda_bdplay (with Helper): the only thread that calls Xlib, DAVEX and UCDD
 * 0x333, owns the window and its mapping, writes the vsync grid and commits frames
 * (present.c). This header is what the rest of bdplay calls: the controller (attach, detach, visible),
 * the lifecycle hooks (end, wait) and the diagnostics (health).
 *
 * Commands are a level-triggered want register under one leaf mutex (pres_q_lock): every accepted change
 * returns a new cmd_seq and the presenter converges to the newest want; a superseded want is never
 * executed. Two completions, both written under pres_q_lock:
 *   - done_seq: ordinary convergence (cumulative);
 *   - the END record {end_seq, end_gen, end_result}: sticky; it is satisfied only by a *confirmed*
 *     quiescence (clear, unmap, XSync without an X error) covering that playback generation. A failed
 *     confirmation is retried and keeps every attach for a newer playback fenced until it succeeds.
 * Nothing here blocks except ub_pres_wait (bounded, poll() on the waiter's own eventfd with an absolute
 * monotonic deadline). The presenter holds no lock across any X call. */
#ifndef UB_PRESENT_H
#define UB_PRESENT_H
#include <stddef.h>
#include <stdint.h>
#include "features/subtitles/model/sub_present.h"

/* A source the controller binds (static tables and context: no lifetime question). */
struct ub_pres_source {
 uint32_t size;                       /* sizeof(struct ub_pres_source) */
 uint32_t kind;                       /* enum ub_src_kind: picks the lead and the policy */
 const struct ub_source_ops *ops;
 void *ctx;
 uint32_t session;                    /* the engine's own session number (handed to ops->bind) */
 uint32_t premap_ms;                  /* map this long before content (PGS 1500, TEXT 1500) */
 uint32_t unmap_idle_ms;              /* unmap after this long with nothing due (PGS 3000, TEXT 30000) */
 uint32_t reserved;                   /* 0 */
};

/* Presenter states. UB_P_FAULT_UNCONFIRMED is the handle's: an END not yet confirmed
 * after a waiter's timeout, or a failed confirmation being retried. */
enum ub_pres_state {UB_P_IDLE=0,UB_P_ATTACHING=1,UB_P_ACTIVE=2,UB_P_QUIESCING=3,UB_P_FAULT_UNCONFIRMED=4};
/* Visibility sub-states of UB_P_ACTIVE. */
enum ub_pres_vis {UB_PV_NONE=0,UB_PV_VIEWER_HIDDEN=1,UB_PV_IDLE_TRANSPARENT=2,UB_PV_SHOWING=3,UB_PV_IDLE_UNMAPPED=4};
/* The outcome of the newest window open for (play_gen, bind_id). */
enum ub_pres_attach {UB_PA_NONE=0,UB_PA_OPEN=1,UB_PA_WINDOW_FAILED=2};

/* One snapshot for engage ctl dump bdplay and the SUBTITLE STATUS topic. All u32. */
struct ub_pres_health {
 uint32_t size;                       /* sizeof(struct ub_pres_health) */
 uint32_t state;                      /* enum ub_pres_state */
 uint32_t vis;                        /* enum ub_pres_vis */
 uint32_t play_gen, bind_id, kind;    /* the bound source, 0 none */
 uint32_t want_seq;                   /* newest accepted cmd_seq */
 uint32_t done_seq;                   /* newest converged cmd_seq (ordinary convergence) */
 uint32_t end_seq;                    /* newest END requested (ub_pres_end) */
 uint32_t end_gen;                    /* the playback generation that END covers (= ended_gen) */
 uint32_t end_done_seq;               /* newest END confirmed; == end_seq when no END is outstanding */
 int32_t  end_result;                 /* the presenter's confirmation status only: 0 confirmed, -EIO the last
                                       * confirmation failed (retrying, fence held); a waiter's timeout is fault_seq */
 uint32_t fault_seq;                  /* the END a waiter timed out on, 0 none; cleared only with its confirmation */
 uint32_t attach;                     /* enum ub_pres_attach for (play_gen, bind_id) */
 uint32_t grid_locked, grid_gen, grid_rev;   /* vsync_grid.h view */
 uint32_t x_errors;                   /* the counting X error handler's total */
 uint32_t commits, clears, abandoned; /* since the process started */
};

/* Starts the presenter thread once per process (and the observer). 0 running, -1 not possible. */
int ub_pres_start(void);
/* Binds src as (play_gen, bind_id). bind_id: issued by the controller, unique within the playback (never
 * an engine's session number: TEXT and PGS count independently). A play_gen other than the bound one goes
 * through a confirmed END first; another bind_id of the same playback keeps the window, clears it and keeps
 * the grid. A new play_gen starts hidden until ub_pres_visible. Returns the new cmd_seq, or 0 refused
 * (play_gen <= the END generation, or older than the register's). */
uint32_t ub_pres_attach(uint32_t play_gen, uint32_t bind_id, const struct ub_pres_source *src);
/* Unbinds (play_gen, bind_id) if it is the bound one: cleared, window kept until idle. cmd_seq or 0. */
uint32_t ub_pres_detach(uint32_t play_gen, uint32_t bind_id);
/* The viewer's display intent for play_gen: 0 VIEWER_HIDDEN, 1 shown. cmd_seq or 0. */
uint32_t ub_pres_visible(uint32_t play_gen, int on);
/* Ends play_gen (sticky): END generation = max(it, play_gen); source none; clear, unmap, XSync (the
 * confirmation), then release. Never refused. Cold rule: only before ub_pres_start() has started the
 * presenter thread (presenter_started, set under pres_q_lock when the thread is spawned) is the END
 * confirmed inside this call; once the thread runs, the presenter confirms every END on its own thread,
 * after any attach it is applying, and this call never reads presenter-owned state. Returns the END's
 * cmd_seq to wait for.
 * Sequence numbers compare wrap-safe: (int32_t)(a - b) < 0. */
uint32_t ub_pres_end(uint32_t play_gen);
/* Waits until the END end_seq is confirmed, at most timeout_ms. One waiter at a time (the stock main
 * thread). 0 confirmed; -1 not confirmed in time: under pres_q_lock, if still unconfirmed, fault_seq =
 * end_seq (cleared by the presenter with the confirmation, in the same critical section). Never call
 * with a lock held. */
int ub_pres_wait(uint32_t end_seq, uint32_t timeout_ms);
/* The current snapshot; any thread. */
void ub_pres_health(struct ub_pres_health *out);

#define UB_PRES_END_WAIT_MS 500u
#define UB_PRES_END_RETRY_MS 500u       /* a failed confirmation is retried this often, fence held */

_Static_assert(sizeof(struct ub_pres_health) == 84, "ub_pres_health: 21 u32 words");
_Static_assert(offsetof(struct ub_pres_health, end_seq) == 32 && offsetof(struct ub_pres_health, end_result) == 44 &&
               offsetof(struct ub_pres_health, fault_seq) == 48, "ub_pres_health offsets");
_Static_assert(offsetof(struct ub_pres_source, ops) == 8, "ub_pres_source: ops after size and kind");
_Static_assert(offsetof(struct ub_pres_source, session) == 8 + 2 * sizeof(void *), "ub_pres_source: session after ops, ctx");
#endif
