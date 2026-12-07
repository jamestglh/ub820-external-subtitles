/* What the one presenter of apl_meda_bdplay (present.c) needs from its host: the
 * backend (DAVEX over UCDD 0x333 in the payload: davex_rt.h; a fake in host tests), the clock thread's
 * snapshot and the vsync grid. Internal to hosts/bdplay: the controller and the lifecycle hooks call
 * present.h only.
 *
 * Every function here is called on the presenter thread only, with no presenter lock held, and may
 * block for one X round trip. None of them may call any ub_pres_* function. */
#ifndef UB_PRESENT_RT_H
#define UB_PRESENT_RT_H
#include <stdint.h>
#include "features/subtitles/model/sub_present.h"
#include "hosts/bdplay/present/present.h"

/* The outcome of one confirmation attempt. */
enum {UB_PRES_CONFIRMED=0,          /* the buffer cleared, unmapped, XSync returned, no X error counted */
      UB_PRES_X_ERROR=-1,           /* an X protocol error was counted during the sequence */
      UB_PRES_BAD_WINDOW=-2};       /* ... and it was BadWindow on the unmap: the window no longer exists */

struct ub_pres_rt {
 const struct ub_present_ops *ops;  /* the backend: open, close (release), show, begin, submit, abort, landed;
                                     * a submit with content maps the window when it is not mapped (one
                                     * round trip: a catch-up, On) */
 void *p;
 /* clear the whole buffer, unmap, XSync: UB_PRES_CONFIRMED or an error code above */
 int (*confirm_hide)(void *p);
 /* XSync with no window request; 0 when no new X error was counted */
 int (*bare_sync)(void *p);
 /* after UB_PRES_RETRIES failed retries: destroy and close without confirmation (ops->close) is done by
  * the presenter; this opens a fresh connection, XSync, closes it: 0 when that succeeded */
 int (*reconnect)(void *p);
 /* the clock of a source kind for play_gen: the clock thread's snapshot (media_clock.h ub_mc_read
  * semantics); until PGS reads it, PGS's own estimator for kind UB_SRC_PGS */
 int (*clock)(struct ub_clock_snap *io, uint32_t play_gen, uint32_t kind);
 /* the grid and the lead of a source kind: plan a commit due at due_ms (wake and target frame, frame -1
  * when the grid is not locked), and learn from a landed commit only when taught */
 void (*plan)(void *p, uint32_t kind, int64_t due_ms, int64_t *wake_ms, int64_t *frame);
 /* The planned send of the begun commit: its pixels are written over `written` (the backend keeps them as
  * the buffer's, pending damage if the commit is refused and aborted); blocks until the send time of the
  * plan made for frame, when that plan still holds (no wait for frame -1, an unlocked grid or a plan of
  * another grid revision). The presenter waits here, then authorises, then submits: whatever arrives
  * during the wait is seen by the authorisation, right before the commit's first X call. A wait of a few
  * ms at most (the presenter woke the compose estimate before the send time). */
 void (*wait_send)(void *p, const struct ub_rect *written, unsigned n, int64_t frame);
 void (*landed)(void *p, uint32_t kind, int taught);
 /* a new binding of kind: the kind's per-binding estimates and probe runs start afresh (its lead stays) */
 void (*bound)(void *p, uint32_t kind);
 /* one probe step while IDLE_TRANSPARENT, nothing sent this close to deadline_ms: the ms until the next
  * step (>= 0), or -1 when no probe run is wanted or the run is over */
 int (*probe)(void *p, uint32_t kind, int64_t deadline_ms);
 void (*rate_hint)(void *p, uint32_t mhz);
 /* the backend's part of the health snapshot (grid, X errors); optional */
 void (*health)(void *p, struct ub_pres_health *h);
 uint64_t (*now_ms)(void);
 /* the kind's learnt cost of a commit not aimed at a vsync, ms (stage 1's lead while unlocked); optional */
 int64_t (*cost_ms)(void *p, uint32_t kind);
 /* the presenter's own log lines (binds, switches, visibility, ENDs and their confirmation); optional, any
  * thread may call it */
 void (*log)(const char *fmt, ...);
 /* (The room's request reaches TEXT from the controller, which wakes the presenter: one wake, no
  * second descriptor in the presenter's poll.) */
};

#define UB_PRES_RETRIES 3u
#define UB_PRES_DETACH_IDLE_MS 3000u   /* T8: the window kept this long with no source bound */
#define UB_PRES_POLL_MAX_MS 1000u
#define UB_PRES_PROBE_QUIET_MS 500u    /* probes only with nothing due within this */
#define UB_PRES_STAGE1_WAKE_MAX_MS 250u   /* stage 1: a vsync-aimed choice looks at most this far ahead (= UB_PGS_VS_WAKE_MAX) */
#define UB_PRES_REACQUIRE_MS 300u      /* after presenting starts, a frame waits at most this long for a
                                        * current clock (the lane's first samples come within ~100 ms) */

/* A source's producer published a frame, or the clock thread's snapshot changed: the
 * presenter looks again at once. Signals its command eventfd; any thread, never blocks. */
void ub_pres_wake(void);
/* The host hands its runtime over before ub_pres_start (or a test before stepping). */
void ub_pres_setup(const struct ub_pres_rt *rt);
/* One presenter step on the calling thread, which becomes the presenter thread for the
 * process when ub_pres_start was not called (host tests). Returns the poll timeout in ms the step asks for
 * (0: step again at once). */
int ub_pres_step(void);
/* Tests and diagnostics: the number of presenter-thread locks held now, and the count of refused
 * re-entries (a source operation calling ub_pres_* from inside the presenter). */
unsigned ub_pres_locks_held(void);
uint32_t ub_pres_reentries(void);
#ifdef UB_HOST_TEST
void ub_pres_test_reset(void);
void ub_pres_test_started(int on);
void ub_pres_test_wakes(void);
/* Host tests that step the presenter inline (no thread): ub_pres_start marks it started without a thread,
 * and ub_pres_wait steps it on the waiter's thread (at most 200 steps) instead of waiting for it. */
void ub_pres_test_inline(int on);
extern void (*ub_pres_wait_hook)(void);   /* runs in ub_pres_wait between its last read and the deadline */
/* runs on the presenter thread right after an END's confirmation (or a quiescence, 0) is published and before
 * the waiter is woken: from here on the waiter may return and the process may exit */
extern void (*ub_pres_confirm_hook)(uint32_t end_seq);
#endif
#endif
