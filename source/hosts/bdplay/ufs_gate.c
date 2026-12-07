/* The one way into libufs for Helper's code in apl_meda_bdplay; why and the rules: ufs_gate.h.
 *
 * State: struct ufs_gate_state, every counter under its mutex (level 1, a leaf: never held across a libufs call, a log
 * line, a wake or a wait). closing is also read lock-free (ub_bd_ufs_closing) and written once, under the
 * mutex. After closing: inflight drains and files/dirs never grow (an acquiring call is refused at admission;
 * an open that was already in flight and succeeds is closed here while still counted in flight). */
#define _GNU_SOURCE
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <unistd.h>
#include "hosts/bdplay/ufs_gate.h"
#include "platform/os/precision_wake.h"
#include "platform/log/log.h"

/* the firmware's libufs (stock 1.82/1.85 signatures, as apl_meda_bdplay calls them); the only references to it
 * in this payload */
extern int UFS_OpenDir(const char *, uint32_t *);
extern int UFS_ReadDir(uint32_t, void *, void **);
extern int UFS_CloseDir(uint32_t);
extern int UFS_GetMediaInfo(const char *, void *);
#ifndef UB_HOST_TEST
extern int UFS_Init(void);
extern int UFS_Open(const char *, uint32_t, uint32_t, uint32_t *);
extern int UFS_Read(uint32_t, void *, uint64_t, uint64_t *);
extern int UFS_Seek(uint32_t, int64_t, int, int64_t *);
extern int UFS_Close(uint32_t);
#define F_INIT() UFS_Init()
#define F_OPEN(p,a,b,h) UFS_Open(p,a,b,h)
#define F_READ(h,d,n,g) UFS_Read(h,d,n,g)
#define F_SEEK(h,o,w,p) UFS_Seek(h,o,w,p)
#define F_CLOSE(h) UFS_Close(h)
#define UB_UFS_GATE_SEAM(w) do{}while(0)
#else
struct ub_bd_ufs_test_files ub_bd_ufs_test_file;
void (*ub_bd_ufs_test_seam)(int where);
static void (*ub_bd_ufs_test_sleep)(uint32_t left_ms);   /* tests: the wait's sleep (a fake clock moves there) */
#define F_INIT() (ub_bd_ufs_test_file.init?ub_bd_ufs_test_file.init():0)
#define F_OPEN(p,a,b,h) (ub_bd_ufs_test_file.open?ub_bd_ufs_test_file.open(p,a,b,h):-1)
#define F_READ(h,d,n,g) (ub_bd_ufs_test_file.read?ub_bd_ufs_test_file.read(h,d,n,g):-1)
#define F_SEEK(h,o,w,p) (ub_bd_ufs_test_file.seek?ub_bd_ufs_test_file.seek(h,o,w,p):-1)
#define F_CLOSE(h) (ub_bd_ufs_test_file.close?ub_bd_ufs_test_file.close(h):0)
#define UB_UFS_GATE_SEAM(w) do{if(ub_bd_ufs_test_seam)ub_bd_ufs_test_seam(w);}while(0)
#endif

#define UB_UFS_GATE_LINES 4u   /* the gate's own diagnostic lines per process */
static struct ufs_gate_state {
 pthread_mutex_t mu;
 struct ub_precision_wake idle;   /* signalled, after the unlock, when a count drops or the gate closes */
 uint32_t inflight, files, dirs;
 uint32_t close_failed;           /* closes libufs refused: their shared slot may stay (reported at the exit) */
 uint8_t closing;
 uint32_t said;                   /* diagnostic lines written (atomic) */
} ufsg = {PTHREAD_MUTEX_INITIALIZER, {-1, 0}, 0, 0, 0, 0, 0, 0};

static void ufs_gate_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void ufs_gate_say(const char *fmt, ...) {
 va_list ap;
 if (__atomic_fetch_add(&ufsg.said, 1u, __ATOMIC_RELAXED) >= UB_UFS_GATE_LINES) return;
 va_start(ap, fmt);
 (void)ub_log_vline("life", fmt, ap);
 va_end(ap);
}
/* an acquiring call's admission: refused once the gate is closed, else counted in flight */
static int ufs_gate_admit(void) {
 int ok;
 pthread_mutex_lock(&ufsg.mu);
 ok = !ufsg.closing;
 if (ok) ufsg.inflight++;
 pthread_mutex_unlock(&ufsg.mu);
 if (ok) UB_UFS_GATE_SEAM(1);
 return ok;
}
/* a counted call returned: no longer in flight; the waiter woken only while the gate is closed */
static void ufs_gate_done(void) {
 int wake;
 pthread_mutex_lock(&ufsg.mu);
 ufsg.inflight--;
 wake = ufsg.closing;
 pthread_mutex_unlock(&ufsg.mu);
 if (wake) ub_precision_wake_signal(&ufsg.idle);
}
/* an open (dir 0) or opendir (dir 1) that returned rc: counted as a handle, or, when the gate closed while it
 * was in flight and it succeeded, closed here (still in flight until then) and reported refused */
static int ufs_gate_opened(int rc, uint32_t *handle, int dir) {
 int closing, wake, c;
 UB_UFS_GATE_SEAM(2);
 pthread_mutex_lock(&ufsg.mu);
 closing = ufsg.closing;
 if (!rc && !closing) { if (dir) ufsg.dirs++; else ufsg.files++; }
 if (rc || !closing) ufsg.inflight--;
 wake = ufsg.closing;
 pthread_mutex_unlock(&ufsg.mu);
 if (wake && (rc || !closing)) ub_precision_wake_signal(&ufsg.idle);
 if (rc || !closing) return rc;
 UB_UFS_GATE_SEAM(3);
 c = dir ? UFS_CloseDir(*handle) : F_CLOSE(*handle);
 *handle = 0;
 pthread_mutex_lock(&ufsg.mu);   /* the close's outcome latched with the count it ends */
 if (c) ufsg.close_failed++;
 ufsg.inflight--;
 pthread_mutex_unlock(&ufsg.mu);
 ub_precision_wake_signal(&ufsg.idle);
 ufs_gate_say("USB open closed at exit (%s, close rc %d)", dir ? "folder" : "file", c);
 return UB_BD_UFS_EXITING;
}
/* a close (dir 0) or closedir (dir 1): always admitted; the handle no longer counts as open whatever rc says,
 * never below zero; a failed close is latched in the same section (its shared slot's state is unknowable, so the
 * exit reports it instead of "released") */
static int ufs_gate_closed_begin(void) {
 pthread_mutex_lock(&ufsg.mu);
 ufsg.inflight++;
 pthread_mutex_unlock(&ufsg.mu);
 UB_UFS_GATE_SEAM(4);
 return 0;
}
static int ufs_gate_closed(int rc, int dir) {
 int wake, under = 0;
 pthread_mutex_lock(&ufsg.mu);
 if (dir) { if (ufsg.dirs) ufsg.dirs--; else under = 1; }
 else { if (ufsg.files) ufsg.files--; else under = 1; }
 if (rc) ufsg.close_failed++;
 ufsg.inflight--;
 wake = ufsg.closing;
 pthread_mutex_unlock(&ufsg.mu);
 if (wake) ub_precision_wake_signal(&ufsg.idle);
 if (under) ufs_gate_say("USB %s close without an open handle (rc %d)", dir ? "folder" : "file", rc);
 else if (rc) ufs_gate_say("USB %s close failed: rc %d", dir ? "folder" : "file", rc);
 return rc;
}

int ub_bd_ufs_init(void) {
 int rc;
 if (!ufs_gate_admit()) return UB_BD_UFS_EXITING;
 rc = F_INIT();
 ufs_gate_done();
 return rc;
}
int ub_bd_ufs_open(const char *path, uint32_t a, uint32_t b, uint32_t *handle) {
 if (!ufs_gate_admit()) return UB_BD_UFS_EXITING;
 return ufs_gate_opened(F_OPEN(path, a, b, handle), handle, 0);
}
int ub_bd_ufs_read(uint32_t handle, void *buf, uint64_t n, uint64_t *got) {
 int rc;
 if (!ufs_gate_admit()) return UB_BD_UFS_EXITING;
 rc = F_READ(handle, buf, n, got);
 ufs_gate_done();
 return rc;
}
int ub_bd_ufs_seek(uint32_t handle, int64_t off, int whence, int64_t *pos) {
 int rc;
 if (!ufs_gate_admit()) return UB_BD_UFS_EXITING;
 rc = F_SEEK(handle, off, whence, pos);
 ufs_gate_done();
 return rc;
}
int ub_bd_ufs_close(uint32_t handle) {
 ufs_gate_closed_begin();
 return ufs_gate_closed(F_CLOSE(handle), 0);
}
int ub_bd_ufs_opendir(const char *path, uint32_t *handle) {
 if (!ufs_gate_admit()) return UB_BD_UFS_EXITING;
 return ufs_gate_opened(UFS_OpenDir(path, handle), handle, 1);
}
int ub_bd_ufs_readdir(uint32_t handle, void *entry, void **result) {
 int rc;
 if (!ufs_gate_admit()) return UB_BD_UFS_EXITING;
 rc = UFS_ReadDir(handle, entry, result);
 ufs_gate_done();
 return rc;
}
int ub_bd_ufs_closedir(uint32_t handle) {
 ufs_gate_closed_begin();
 return ufs_gate_closed(UFS_CloseDir(handle), 1);
}
int ub_bd_ufs_mediainfo(const char *path, void *out) {
 int rc;
 if (!ufs_gate_admit()) return UB_BD_UFS_EXITING;
 rc = UFS_GetMediaInfo(path, out);
 ufs_gate_done();
 return rc;
}

void ub_bd_ufs_wake_init(void) { if (ub_precision_wake_fd(&ufsg.idle) < 0) ub_precision_wake_init(&ufsg.idle); }
int ub_bd_ufs_closing(void) { return __atomic_load_n(&ufsg.closing, __ATOMIC_ACQUIRE) != 0; }
void ub_bd_ufs_close_gate(void) {
 pthread_mutex_lock(&ufsg.mu);
 __atomic_store_n(&ufsg.closing, 1, __ATOMIC_RELEASE);
 pthread_mutex_unlock(&ufsg.mu);
 ub_precision_wake_signal(&ufsg.idle);
}
int ub_bd_ufs_quiesce(uint32_t (*now)(void), uint32_t deadline, struct ub_bd_ufs_counts *out) {
 for (;;) {
  uint32_t seen = ub_precision_wake_generation(&ufsg.idle), left;
  struct ub_bd_ufs_counts c;
  int32_t d;
  int fd;
  pthread_mutex_lock(&ufsg.mu);
  c.inflight = ufsg.inflight; c.files = ufsg.files; c.dirs = ufsg.dirs; c.close_failed = ufsg.close_failed;
  pthread_mutex_unlock(&ufsg.mu);
  if (out) *out = c;
  if (!c.inflight && !c.files && !c.dirs) return c.close_failed ? 2 : 0;
  d = (int32_t)(deadline - now());
  if (d <= 0) return 1;
  left = (uint32_t)d;
  if (ub_precision_wake_generation(&ufsg.idle) != seen) continue;   /* a drop between the sample and the sleep */
  UB_UFS_GATE_SEAM(5);
#ifdef UB_HOST_TEST
  if (ub_bd_ufs_test_sleep) { ub_bd_ufs_test_sleep(left); continue; }
#endif
  fd = ub_precision_wake_fd(&ufsg.idle);
  if (fd >= 0) { struct pollfd p = {fd, POLLIN, 0}; (void)poll(&p, 1, (int)left); ub_precision_wake_drain(&ufsg.idle); }
  else usleep(left < 10u ? left * 1000u : 10000u);
 }
}

#ifdef UB_HOST_TEST
void ub_bd_ufs_test_set_sleep(void (*sleep_fn)(uint32_t)) { ub_bd_ufs_test_sleep = sleep_fn; }
void ub_bd_ufs_test_reset(void) {
 if (ufsg.idle.fd >= 0) close(ufsg.idle.fd);
 ufsg = (struct ufs_gate_state){PTHREAD_MUTEX_INITIALIZER, {-1, 0}, 0, 0, 0, 0, 0, 0};
 ub_precision_wake_init(&ufsg.idle);
 ub_bd_ufs_test_file = (struct ub_bd_ufs_test_files){0};
 ub_bd_ufs_test_seam = 0;
 ub_bd_ufs_test_sleep = 0;
}
#endif
