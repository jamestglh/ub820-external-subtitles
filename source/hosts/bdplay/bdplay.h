/* bdplay's internal interface (apl_meda_bdplay with Helper): how
 * the units of the engine payload meet. Stateless: every unit keeps its own state static and is reached only
 * through the functions below (hidden: no dynamic symbol, direct calls). Grouped by owner, each with the thread
 * it runs on. The hooks never run controller code: the lifecycle hooks move the life record under
 * life_lock (lifecycle.h) and the other hooks post latest-value records under hook_q_lock; both wake the
 * controller, the one thread that owns Helper's subtitle state.
 *
 *   lifecycle.c   the Open, Close and SessionEnd hooks, the life record (life_lock), the stock globals,
 *                 bootstrap (every thread start)
 *   hooks.c       the Draw, Set_DisplayMode, Set_Attr and popup-toggle hooks; their posts (hook_q_lock)
 *   controller.c  the one state owner: requests, receipts, candidate, D, live edits, encodings, the status,
 *                 the presenter binding; its thread acts on the life record and drains the posts
 *   clock.c       the clock thread and the one media clock (media_clock.h)
 *   io.c          the io thread: the engines' file probes and the listings (libufs, the one USB lock)
 *   playdat.c     play_dat (the stock 8-byte record) under its lock
 *   present/host_rt.c  the presenter's runtime (DAVEX, the vsync grid), the output-profile observer
 *   features/subtitles/engines/engines.c  PGS and TEXT (engines.h) */
#ifndef UB_BDPLAY_H
#define UB_BDPLAY_H
#include <stdint.h>
#include "features/subtitles/model/sub_present.h"
#include "features/subtitles/engines/engines.h"

#define UB_BD_LOCAL __attribute__((visibility("hidden")))

/* What Helper reads and writes of the firmware's subtitle session: the
 * play-info seconds (the coarse clock, 0x4440c), the loaded flag its Draw,
 * Close and OPTIONS calls follow (0x434e8; the firmware sets it when Open
 * returns 0) and the "Open thread running" byte 0x4350d (lifecycle.c
 * O0; 0 in a test that does not model it). Nothing of the ESL engine itself. */
struct ub_api {
 volatile uint32_t *clock;
 volatile unsigned char *loaded;
 volatile unsigned char *open_running;
};

/* ---- lifecycle.c (stock Open thread, stock main thread; the life record is lifecycle.h) ------------------ */
uint32_t ub_life_play_gen(void) UB_BD_LOCAL;        /* the record's generation, published without a lock (any thread) */
int ub_life_live(void) UB_BD_LOCAL;                 /* the record is OPENING or ACTIVE, published without a lock */
uint32_t ub_life_live_gen(void) UB_BD_LOCAL;        /* the generation while OPENING or ACTIVE, else 0: one word written at
                                                     * every transition under life_lock, one acquire load (any thread) */
#ifdef UB_HOST_TEST
extern unsigned ub_life_test_reads;                 /* tests: the record's reads (ub_life_view, ub_life_current) */
extern __thread unsigned ub_life_test_reads_here;   /* tests: the same, by the calling thread */
#endif
uint32_t ub_life_coarse_seconds(void) UB_BD_LOCAL;  /* the stock play-info seconds */
int ub_life_bootstrap(void) UB_BD_LOCAL;            /* once per process: the presenter, observer, controller, clock;
                                                     * 1 when the controller runs */

/* ---- hooks.c (the Draw, Set_DisplayMode, Set_Attr callers post; the controller takes) ---------------------
 * Latest value per slot (the viewer's toggle, the firmware's display switches, one per Set_Attr selector),
 * each stamped from one monotonic seq under hook_q_lock and with the playback generation
 * the hook saw. */
enum { UB_POST_VIEWER=1, UB_POST_FW=2, UB_POST_ATTR=3 };
#define UB_HOOK_SLOTS 7u
struct ub_hook_post { uint32_t seq, play_gen, kind; int32_t rec[5]; };   /* display: rec[0] the mode */
/* the controller: every record posted since its last take, oldest first; the count */
unsigned ub_hooks_take(struct ub_hook_post out[UB_HOOK_SLOTS]) UB_BD_LOCAL;

/* ---- controller.c --------------------------------------------------------------------------------------- */
void *ub_ctl_main(void *unused) UB_BD_LOCAL;
void ub_ctl_wake(void) UB_BD_LOCAL;                 /* any thread: the controller looks again (a post, never a call) */
const struct sub_engine *ub_ctl_engine(void) UB_BD_LOCAL;   /* the engine running now, 0 none (any thread) */
int ub_ctl_engine_present(void) UB_BD_LOCAL;        /* the hooks' answer: an engine runs after the controller's last step */
int ub_ctl_subtitle_live(void) UB_BD_LOCAL;         /* an engine runs with its display on (any thread) */

/* ---- clock.c (the clock thread; readers on any thread) -------------------------------------------------- */
void *ub_clock_main(void *unused) UB_BD_LOCAL;
int ub_clock_read(struct ub_clock_snap *io) UB_BD_LOCAL;   /* for the current playback (the engines' platform) */
int ub_clock_read_gen(struct ub_clock_snap *io, uint32_t play_gen) UB_BD_LOCAL;   /* for play_gen (the presenter) */
void ub_clock_draw_post(uint32_t play_gen, uint32_t seconds, uint32_t mono_lo) UB_BD_LOCAL;   /* the Draw hook */
void ub_clock_wake(void) UB_BD_LOCAL;               /* the clock thread looks again */
void ub_clock_invalidate(void) UB_BD_LOCAL;         /* any thread (a post): the lane's samples so far are not used */
void ub_clock_precision(int on) UB_BD_LOCAL;        /* the controller: the start-up hint's precision_on, a post */

/* ---- io.c (the io thread; the controller posts and takes: hosts/bdplay/io.h) ------------------------------ */
void *ub_io_main(void *unused) UB_BD_LOCAL;

/* ---- playdat.c (play_dat under its lock; the controller thread; Helper's only writer of it) --------------- */
struct ub_playdat { int lock_fd, data_fd; unsigned char record[8]; };
/* the lock (one non-blocking try) and the record: 0, -2 busy, -1 unreadable */
int ub_playdat_begin(struct ub_playdat *h) UB_BD_LOCAL;
int ub_playdat_write(struct ub_playdat *h, unsigned offset, unsigned char value) UB_BD_LOCAL;   /* 0 / -1 */
void ub_playdat_end(struct ub_playdat *h) UB_BD_LOCAL;
int ub_playdat_set_byte5(unsigned char value) UB_BD_LOCAL;    /* the External On/Off byte: 0, -2, -1 */
int ub_playdat_set_sync(int8_t sync) UB_BD_LOCAL;             /* b3, only when it differs: 0, -2, -1 */
int ub_playdat_attrs(int32_t attributes[5], uint32_t *display) UB_BD_LOCAL;   /* the stock Open's record */
/* the natural Open's start bytes from the start-up hint (b0 and b2 with pair, b3, b4, and b5 when on >= 0; was: b0
 * and b2 before): 0, -2, -1 */
int ub_playdat_start(int pair, int8_t position, uint8_t size, int8_t sync, uint8_t code, int on, unsigned char was[2]) UB_BD_LOCAL;
int ub_playdat_pair(int8_t position, uint8_t size, unsigned char was[2]) UB_BD_LOCAL;   /* b0, b2 when they differ: 0, -2, -1 */

/* ---- present/host_rt.c (presenter thread, observer thread) -------------------------------------------- */
void ub_hrt_init_payload(void) UB_BD_LOCAL;         /* bootstrap: the presenter's runtime on the firmware's X */
void ub_hrt_observer_reset(void) UB_BD_LOCAL;       /* bootstrap: the observer from nothing, on the firmware's MOC */
void *ub_hrt_observer_main(void *unused) UB_BD_LOCAL;
int ub_hrt_obs_read(struct ub_output_snap *out) UB_BD_LOCAL;
int ub_hrt_next_vsync(int64_t after_us, int64_t *mono_us, uint32_t *period_us) UB_BD_LOCAL;
int ub_hrt_moc_get(void *pairs, int count) UB_BD_LOCAL;

/* ---- shared helpers (stateless) ------------------------------------------------------------------------- */
__attribute__((unused)) static uint32_t atomic_read(volatile uint32_t *p) {return __atomic_load_n(p,__ATOMIC_ACQUIRE);}
__attribute__((unused)) static void atomic_write(volatile uint32_t *p,uint32_t v) {__atomic_store_n(p,v,__ATOMIC_RELEASE);}
#endif
