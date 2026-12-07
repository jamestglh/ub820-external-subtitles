/* The one way into the firmware's libufs for Helper's code in apl_meda_bdplay (the engines' probes and readers,
 * the io thread's listings and .txt reads). Stock signatures; every call counted.
 *
 * Why (stock 1.82 and 1.85, same addresses): libufs's DFAT keeps raw pointers in a SysV segment shared by every
 * process that uses the stick (key 0x68060001) and re-bases them per process on the first DFAT call after
 * another PID (0x28345950), storing the header's PID and base only at the end (0x28345a2c). The only guard is a
 * semaphore with SEM_UNDO (0x68060000). A process that ends inside that rebase leaves the pointers in two frames:
 * every later DFAT user in every process faults (GetMediaInfo at 0x283418a6) until the stick is remounted or the
 * player restarts. A process that ends with a handle open leaks the handle's shared slot. And apl_meda_bdplay
 * ends with _exit right after SessionEnd(0) (0x12662 then 0x12672, nothing between), killing its threads
 * wherever they are.
 *
 * So, at the process exit only (SessionEnd(0), lifecycle.c): ub_bd_ufs_close_gate at E1, then from there no
 * acquiring call (init, open, opendir, mediainfo, read, seek, readdir) reaches libufs: it returns
 * UB_BD_UFS_EXITING; closes are always admitted; an open already in flight that succeeds is closed here and
 * reported refused, so the open handles only drain. ub_bd_ufs_quiesce at E3 waits, bounded, until no call is
 * in flight and no handle is open. A refusal is never evidence about a file: it belongs to an ended playback.
 *
 * Lock: the gate's mutex is level 1 and a leaf, never held across a libufs call, a log line, a wake or a wait.
 * The wait is the gate's ub_precision_wake (eventfd + generation; a finite poll without a descriptor). */
#ifndef UB_HOSTS_BDPLAY_UFS_GATE_H
#define UB_HOSTS_BDPLAY_UFS_GATE_H
#include <stdint.h>
#include "hosts/bdplay/bdplay.h"

/* A refusal of the closed gate: not a code libufs returns (its error map at 0x28343260, stock 1.82/1.85), not
 * one io.c retries (0xffffd75c, 0xffffd827, 0xffffd75f) or skips (0xffffd88b). */
#define UB_BD_UFS_EXITING (-0x2900)
/* the exit's own bound for Helper's libufs calls and handles to drain (beside the 500 ms END/facts budget) */
#define UB_LIFE_USB_EXIT_WAIT_MS 3000u

struct ub_bd_ufs_counts { uint32_t inflight, files, dirs, close_failed; };

int ub_bd_ufs_init(void) UB_BD_LOCAL;
int ub_bd_ufs_open(const char *path, uint32_t a, uint32_t b, uint32_t *handle) UB_BD_LOCAL;
int ub_bd_ufs_read(uint32_t handle, void *buf, uint64_t n, uint64_t *got) UB_BD_LOCAL;
int ub_bd_ufs_seek(uint32_t handle, int64_t off, int whence, int64_t *pos) UB_BD_LOCAL;
int ub_bd_ufs_close(uint32_t handle) UB_BD_LOCAL;
/* stock: entry >= 288 B; *result = entry, or NULL at the end; on an error *result is not written */
int ub_bd_ufs_opendir(const char *path, uint32_t *handle) UB_BD_LOCAL;
int ub_bd_ufs_readdir(uint32_t handle, void *entry, void **result) UB_BD_LOCAL;
int ub_bd_ufs_closedir(uint32_t handle) UB_BD_LOCAL;
int ub_bd_ufs_mediainfo(const char *path, void *out) UB_BD_LOCAL;

void ub_bd_ufs_wake_init(void) UB_BD_LOCAL;   /* the composition root, beside the life record's wakes */
int ub_bd_ufs_closing(void) UB_BD_LOCAL;      /* the gate is closed (the process is exiting); lock-free */
void ub_bd_ufs_close_gate(void) UB_BD_LOCAL;  /* SessionEnd(0) at E1; never undone in a process */
/* 0 when nothing is in flight and no handle open, 2 the same but a close failed in this process (its shared slot
 * may stay), 1 at the deadline (on now's clock); out: the counts seen last. Holds no lock while it waits. */
int ub_bd_ufs_quiesce(uint32_t (*now)(void), uint32_t deadline, struct ub_bd_ufs_counts *out) UB_BD_LOCAL;

#ifdef UB_HOST_TEST
/* tests: the file calls under the gate (unset: init 0, open/read/seek fail -1, close 0); the directory calls are
 * the test's own UFS_OpenDir/ReadDir/CloseDir/GetMediaInfo, as in the payload */
struct ub_bd_ufs_test_files {
 int (*init)(void);
 int (*open)(const char *, uint32_t, uint32_t, uint32_t *);
 int (*read)(uint32_t, void *, uint64_t, uint64_t *);
 int (*seek)(uint32_t, int64_t, int, int64_t *);
 int (*close)(uint32_t);
};
extern struct ub_bd_ufs_test_files ub_bd_ufs_test_file;
/* 1 an acquiring call passed admission, 2 its libufs call returned (before the accounting), 3 an in-flight open's
 * auto-close is next, 4 a release passed admission, 5 quiesce is about to sleep (its last generation check done) */
extern void (*ub_bd_ufs_test_seam)(int where);
void ub_bd_ufs_test_set_sleep(void (*sleep_fn)(uint32_t left_ms));   /* the wait's sleep (a fake clock moves there) */
void ub_bd_ufs_test_reset(void);
#endif
#endif
