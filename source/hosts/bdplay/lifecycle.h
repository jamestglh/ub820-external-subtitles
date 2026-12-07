/* The playback lifecycle of apl_meda_bdplay (with Helper): one record under life_lock, the single
 * linearization point of Open admission, the end of a playback and the stock loaded byte
 * (lifecycle.c). life_lock is a short RAM mutex: never held across USB, X, MOC, a socket, a sleep, a wait
 * or any ub_bus_* call, and never together with another lock.
 *
 * Stock facts (1.82 and 1.85, identical bytes): ESL_Open 0x1cd94 runs only on the
 * detached Open thread started by 0x18b84 (event 0xb233); SessionEnd 0x18a90 (event 0xb234, main thread)
 * waits up to 60 x 1 s for that thread, then calls ESL_Close 0x1cfc8 (its only caller) synchronously
 * while the loaded byte is set.
 *
 * The hooks (ub_hook_open, ub_hook_close, ub_hook_session_end) are manifest entry points defined in
 * lifecycle.c; this header is what the controller, its bus handlers and the diagnostics call. */
#ifndef UB_LIFECYCLE_H
#define UB_LIFECYCLE_H
#include <stddef.h>
#include <stdint.h>

enum ub_life_state {UB_LIFE_IDLE=0,UB_LIFE_OPENING=1,UB_LIFE_ACTIVE=2,UB_LIFE_ENDING=3};
/* POSTED by the hook; CLAIMED once by the controller (ub_life_take_open); DECIDED by the controller;
 * ABANDONED by the hook (timeout); INVALID by E1 or a newer Open. DECIDED, ABANDONED, INVALID are terminal
 * and each wakes the hook. */
enum ub_open_phase {UB_OPEN_NONE=0,UB_OPEN_POSTED=1,UB_OPEN_CLAIMED=2,UB_OPEN_DECIDED=3,UB_OPEN_ABANDONED=4,UB_OPEN_INVALID=5};

/* A copy of the record (taken and released inside ub_life_view). All u32. */
struct ub_life_view {
 uint32_t state;      /* enum ub_life_state */
 uint32_t gen;        /* playback generation: +1 at every Open admission, never 0 once one happened */
 uint32_t depth;      /* 0 outside ENDING, 1 in SessionEnd, 2 in its nested Close */
 uint32_t settled;    /* this ENDING quiesced the presenter */
 uint32_t open_gen;   /* the natural Open in flight (0 none) */
 uint32_t open_phase; /* enum ub_open_phase */
 uint32_t quiesce;    /* this ENDING's presenter END cmd_seq (0 none) */
 uint32_t ended_gen;  /* durable: the newest generation that entered ENDING. The controller settles every
                       * generation <= ended_gen even if it never saw ENDING (E1 and E3 ran between two of its
                       * wakes) */
};

#define UB_LIFE_PATH_BYTES 1024u
/* The natural Open the hook posted (copied out for the controller). */
struct ub_open_job {
 uint32_t gen;
 uint32_t deadline_ms;   /* low 32 bits of the monotonic ms by which the hook stops waiting (wrap-safe) */
 char path[UB_LIFE_PATH_BYTES];
};

void ub_life_view(struct ub_life_view *out);
/* Controller: claims the POSTED natural Open once (POSTED -> CLAIMED) and copies it. 1 claimed, 0 none.
 * The job carries the absolute monotonic deadline set at admission (all retries and the fallback included). */
int ub_life_take_open(struct ub_open_job *out);
/* Controller: decides the natural Open of gen. Under life_lock: only if state is OPENING(gen), the job of
 * gen is CLAIMED and its deadline has not passed: state ACTIVE(gen), job DECIDED with rc (0 an engine took the file, 3 none), and for
 * rc 0 the loaded byte 1; then wakes the hook. 0 decided; -1 stale (the hook gave up, a newer Open or
 * SessionEnd came): the caller stops the engine it started for gen. */
int ub_life_decide_open(uint32_t gen, int rc);
/* Controller: an engine started by SELECT/RELOAD/retry/return in playback gen sets the loaded byte, only
 * while ACTIVE(gen) (a write after SessionEnd sampled it would make stock refuse every later Open).
 * 0 written; -1 stale: the caller stops that engine. */
int ub_life_set_loaded(uint32_t gen);
/* Controller: loaded byte 0, only while ACTIVE(gen) (a candidate failed with no previous source). Never in
 * ENDING or IDLE: there stock samples and clears it itself (Close, then its clear). 0 / -1 stale. */
int ub_life_clear_loaded(uint32_t gen);
/* 1 if gen is the current playback and it is OPENING or ACTIVE. A hint for handlers; effects that
 * stock can see go through ub_life_decide_open / ub_life_set_loaded. */
int ub_life_current(uint32_t gen);
/* Controller: every fact for engage it held when it saw ending number `ending` (the view's
 * ending) is admitted by engage (failed 0: DONE or DEFERRED, never only sent), or can never be (failed 1: refused, the
 * link refused or none). Takes life_lock; wakes that ending's one wait (C2, else E3), within the ending's one budget. */
void ub_life_admitted(uint32_t ending, int failed);
/* Controller: the newest ending's number, +1 at every E1 and every Close outside a session end, never 0 once one
 * happened; a nested Close shares its SessionEnd's (two endings of one generation, SessionEnd(1) then SessionEnd(0),
 * differ here). Read before ub_life_view: the view is then at least as new as that ending (both move under life_lock). */
uint32_t ub_life_ending(void);

#define UB_OPEN_WAIT_MS 10000u     /* the Open hook's bound for the controller's decision (= candidate deadline) */
/* rule O0: the hook does not return before 0x18b84 stored the "Open thread running" byte; that store follows
 * every successful pthread_create unconditionally, so the wait has no bound (a log line after 1000 ms) */
#define UB_OPEN_GUARD_LOG_MS 1000u
#define UB_LIFE_QUIESCE_WAIT_MS 500u
/* Stock globals the hooks read or write (same addresses in 1.82 and 1.85). */
#define UB_BDPLAY_LOADED_VA 0x434e8u        /* ESL loaded (byte) */
#define UB_BDPLAY_OPEN_RUNNING_VA 0x4350du  /* the Open thread is running (byte) */

_Static_assert(sizeof(struct ub_life_view) == 32 && offsetof(struct ub_life_view, ended_gen) == 28, "ub_life_view: 8 u32 words");
_Static_assert(offsetof(struct ub_open_job, path) == 8 && sizeof(struct ub_open_job) == 8 + UB_LIFE_PATH_BYTES,
               "ub_open_job layout");
#endif
