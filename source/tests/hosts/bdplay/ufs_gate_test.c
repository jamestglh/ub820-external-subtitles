/* The libufs gate of apl_meda_bdplay (hosts/bdplay/ufs_gate.h), host and qemu only, over a fake libufs:
 *   G1  closed: every acquiring call refused without reaching libufs; closes always reach it
 *   G2  quiesce returns 0 only after the call in flight returned
 *   G3  quiesce waits for the open file and folder handles to be closed, and reports the counts
 *   G4  the deadline is absolute on the caller's clock: a call that never returns gives 1 at the deadline
 *   G5  an open or opendir in flight when the gate closes, then succeeding, is closed by the gate (still in flight
 *       until then), its handle zeroed, reported refused; the handle counts never grow after closing
 *   G6  a close at count 0 keeps the count at 0 (no wrap)
 *   G8  a close libufs refuses (explicit, or the gate's own auto-close) is latched with the count it ends: the drain
 *       reports 2 (not released), never 0
 *   G9  the production wake: after the closing's own wake was drained, the last call returning after quiesce's final
 *       generation check leaves the eventfd readable before quiesce polls
 * Interleavings through the gate's seams and a held fake call on a thread of the test; the wait's sleep is the
 * test's (a fake clock moves there): no wall-clock margin decides an outcome. Nothing runs on the player. */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <time.h>
#include "hosts/bdplay/ufs_gate.c"

#define CHECK(c) do { if (!(c)) { printf("ufs_gate_test FAILED: %s:%d: %s (case %s)\n", __FILE__, __LINE__, #c, current); exit(1); } } while (0)
static const char *current = "";

/* ---- a call a thread holds inside the fake libufs until the test lets it go ---- */
static pthread_mutex_t hm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t hc = PTHREAD_COND_INITIALIZER;
static int hold_on, held_at, hold_open;
static void hold_reset(int on) { pthread_mutex_lock(&hm); hold_on = on; held_at = hold_open = 0; pthread_mutex_unlock(&hm); }
static void hold_here(void) {
 pthread_mutex_lock(&hm);
 if (hold_on) { held_at = 1; pthread_cond_broadcast(&hc); while (!hold_open) pthread_cond_wait(&hc, &hm); hold_on = 0; }
 pthread_mutex_unlock(&hm);
}
static void hold_wait_at(void) { pthread_mutex_lock(&hm); while (!held_at) pthread_cond_wait(&hc, &hm); pthread_mutex_unlock(&hm); }
static void hold_release(void) { pthread_mutex_lock(&hm); hold_open = 1; pthread_cond_broadcast(&hc); pthread_mutex_unlock(&hm); }

/* ---- the fake libufs: every call counted ---- */
static unsigned n_init, n_open, n_read, n_seek, n_close, n_opendir, n_readdir, n_closedir, n_media;
static uint32_t last_closed, last_closed_dir;
static int hold_kind;   /* 1 read, 2 open, 3 opendir */
static int t_init(void) { n_init++; return 0; }
static int t_open(const char *p, uint32_t a, uint32_t b, uint32_t *h) { (void)p; (void)a; (void)b; n_open++; *h = 40 + n_open; if (hold_kind == 2) hold_here(); return 0; }
static int t_read(uint32_t h, void *d, uint64_t n, uint64_t *got) { (void)h; (void)d; n_read++; *got = n; if (hold_kind == 1) hold_here(); return 0; }
static int t_seek(uint32_t h, int64_t o, int w, int64_t *p) { (void)h; (void)w; n_seek++; *p = o; return 0; }
static int close_rc;   /* what the fake close and closedir return */
static int t_close(uint32_t h) { n_close++; last_closed = h; return close_rc; }
int UFS_OpenDir(const char *p, uint32_t *h) { (void)p; n_opendir++; *h = 90 + n_opendir; if (hold_kind == 3) hold_here(); return 0; }
int UFS_ReadDir(uint32_t h, void *e, void **r) { (void)h; n_readdir++; *r = e; return 0; }
int UFS_CloseDir(uint32_t h) { n_closedir++; last_closed_dir = h; return close_rc; }
int UFS_GetMediaInfo(const char *p, void *o) { (void)p; (void)o; n_media++; return 0; }

/* ---- the caller's clock and the wait's sleep ---- */
static uint32_t clk;
static uint32_t now(void) { return clk; }
static unsigned sleeps;
static void (*on_sleep)(uint32_t left);
static void test_sleep(uint32_t left) { sleeps++; CHECK(sleeps < 50); if (on_sleep) on_sleep(left); }

static struct ub_bd_ufs_counts counts(void) {   /* the counts now (a deadline already past: no wait) */
 struct ub_bd_ufs_counts c;
 (void)ub_bd_ufs_quiesce(now, clk, &c); return c;
}
static void setup(void) {
 ub_bd_ufs_test_reset(); hold_reset(0); hold_kind = 0;
 n_init = n_open = n_read = n_seek = n_close = n_opendir = n_readdir = n_closedir = n_media = 0; last_closed = last_closed_dir = 0; close_rc = 0;
 ub_bd_ufs_test_file = (struct ub_bd_ufs_test_files){t_init, t_open, t_read, t_seek, t_close};
 clk = 1000; sleeps = 0; on_sleep = 0; ub_bd_ufs_test_set_sleep(test_sleep);
}
/* a thread making one call */
struct call { pthread_t t; int kind, rc; uint32_t h; };
static void *call_main(void *p) {
 struct call *c = p; unsigned char e[0x120]; void *r; uint64_t got;
 switch (c->kind) {
 case 1: c->rc = ub_bd_ufs_read(5, e, 8, &got); break;
 case 2: c->rc = ub_bd_ufs_open("/mnt/usb/sub/a.sup", 0, 0, &c->h); break;
 case 3: c->rc = ub_bd_ufs_opendir("/mnt/usb/sub", &c->h); break;
 default: c->rc = ub_bd_ufs_readdir(5, e, &r); break;
 }
 return 0;
}
static void call_start(struct call *c, int kind) { memset(c, 0, sizeof *c); c->kind = kind; c->rc = 99; CHECK(!pthread_create(&c->t, 0, call_main, c)); }

static void g1(void) {
 unsigned char e[0x120]; void *r = 0; uint64_t got = 0; int64_t pos = 0; uint32_t h = 0;
 setup();
 CHECK(ub_bd_ufs_open("/mnt/usb/a.srt", 0, 0, &h) == 0 && ub_bd_ufs_opendir("/mnt/usb", &h) == 0);
 ub_bd_ufs_close_gate(); CHECK(ub_bd_ufs_closing());
 n_init = n_open = n_read = n_seek = n_opendir = n_readdir = n_media = 0;
 CHECK(ub_bd_ufs_init() == UB_BD_UFS_EXITING && ub_bd_ufs_open("/mnt/usb/b.srt", 0, 0, &h) == UB_BD_UFS_EXITING);
 CHECK(ub_bd_ufs_read(41, e, 8, &got) == UB_BD_UFS_EXITING && ub_bd_ufs_seek(41, 0, 0, &pos) == UB_BD_UFS_EXITING);
 CHECK(ub_bd_ufs_opendir("/mnt/usb", &h) == UB_BD_UFS_EXITING && ub_bd_ufs_readdir(91, e, &r) == UB_BD_UFS_EXITING);
 CHECK(ub_bd_ufs_mediainfo("/mnt/usb", e) == UB_BD_UFS_EXITING);
 CHECK(!n_init && !n_open && !n_read && !n_seek && !n_opendir && !n_readdir && !n_media);
 CHECK(ub_bd_ufs_close(41) == 0 && n_close == 1 && ub_bd_ufs_closedir(91) == 0 && n_closedir == 1);
 { struct ub_bd_ufs_counts c = counts(); CHECK(!c.inflight && !c.files && !c.dirs); }
 /* the refusal is outside every code the picker retries or skips */
 CHECK(UB_BD_UFS_EXITING != (int)0xffffd75cu && UB_BD_UFS_EXITING != (int)0xffffd827u && UB_BD_UFS_EXITING != (int)0xffffd75fu &&
       UB_BD_UFS_EXITING != (int)0xffffd88bu && UB_BD_UFS_EXITING != 0);
}
static struct call g2c;
static void g2_sleep(uint32_t left) { (void)left; CHECK(counts().inflight == 1); hold_release(); CHECK(!pthread_join(g2c.t, 0)); }
static void g2(void) {
 struct ub_bd_ufs_counts c;
 setup(); hold_kind = 1; hold_reset(1);
 call_start(&g2c, 1); hold_wait_at();
 ub_bd_ufs_close_gate(); on_sleep = g2_sleep;
 CHECK(ub_bd_ufs_quiesce(now, clk + 3000, &c) == 0 && sleeps >= 1 && g2c.rc == 0 && !c.inflight);
}
static uint32_t g3_file, g3_dir;
static void g3_sleep(uint32_t left) { (void)left; if (sleeps == 1) CHECK(ub_bd_ufs_close(g3_file) == 0); else CHECK(ub_bd_ufs_closedir(g3_dir) == 0); }
static void g3(void) {
 struct ub_bd_ufs_counts c;
 setup();
 CHECK(ub_bd_ufs_open("/mnt/usb/a.sup", 0, 0, &g3_file) == 0 && ub_bd_ufs_opendir("/mnt/usb", &g3_dir) == 0);
 c = counts(); CHECK(c.files == 1 && c.dirs == 1 && !c.inflight);
 ub_bd_ufs_close_gate(); on_sleep = g3_sleep;
 CHECK(ub_bd_ufs_quiesce(now, clk + 3000, &c) == 0 && sleeps == 2 && !c.files && !c.dirs);
 CHECK(last_closed == g3_file && last_closed_dir == g3_dir);
}
static void g4_sleep(uint32_t left) { clk += left; }   /* the whole wait passes: the call never returns */
static struct call g4c;
static void g4(void) {
 struct ub_bd_ufs_counts c; uint32_t deadline;
 setup(); hold_kind = 1; hold_reset(1);
 call_start(&g4c, 1); hold_wait_at();
 ub_bd_ufs_close_gate(); on_sleep = g4_sleep; clk = 0xfffffff0u; deadline = clk + 3000;   /* across the wrap (0x00000ba8) */
 CHECK(ub_bd_ufs_quiesce(now, deadline, &c) == 1 && clk == deadline && c.inflight == 1);
 hold_release(); CHECK(!pthread_join(g4c.t, 0));
}
/* G5: the auto-close is seen in flight (seam 3, before it): the counts then show the call still in flight and no
 * handle */
static int g5_seen;
static void g5_seam(int where) {
 if (where != 3) return;
 struct ub_bd_ufs_counts c = counts();
 g5_seen = 1; CHECK(c.inflight == 1 && !c.files && !c.dirs);
}
static struct call g5c;
static void g5_sleep(uint32_t left) { (void)left; hold_release(); CHECK(!pthread_join(g5c.t, 0)); }
static void g5_one(int kind) {
 struct ub_bd_ufs_counts c;
 setup(); hold_kind = kind; hold_reset(1); g5_seen = 0; ub_bd_ufs_test_seam = g5_seam;
 call_start(&g5c, kind); hold_wait_at();
 ub_bd_ufs_close_gate(); on_sleep = g5_sleep;
 CHECK(ub_bd_ufs_quiesce(now, clk + 3000, &c) == 0 && !c.inflight && !c.files && !c.dirs);
 CHECK(g5c.rc == UB_BD_UFS_EXITING && g5c.h == 0 && g5_seen);
 if (kind == 2) CHECK(n_close == 1 && last_closed == 41); else CHECK(n_closedir == 1 && last_closed_dir == 91);
}
static void g5(void) { g5_one(2); g5_one(3); }
static void g6(void) {
 struct ub_bd_ufs_counts c; uint32_t h = 0;
 setup();
 CHECK(ub_bd_ufs_close(7) == 0 && ub_bd_ufs_closedir(8) == 0);
 c = counts(); CHECK(!c.files && !c.dirs && !c.inflight);
 CHECK(ub_bd_ufs_open("/mnt/usb/a.sup", 0, 0, &h) == 0);
 c = counts(); CHECK(c.files == 1);
 CHECK(ub_bd_ufs_close(h) == 0);
 c = counts(); CHECK(!c.files && !c.dirs);
}
static struct call g8c;
static void g8_sleep(uint32_t left) { (void)left; hold_release(); CHECK(!pthread_join(g8c.t, 0)); }
static void g8(void) {
 struct ub_bd_ufs_counts c; uint32_t h = 0;
 setup(); close_rc = -5;   /* an explicit close refused */
 CHECK(ub_bd_ufs_open("/mnt/usb/a.sup", 0, 0, &h) == 0);
 CHECK(ub_bd_ufs_close(h) == -5);
 ub_bd_ufs_close_gate();
 CHECK(ub_bd_ufs_quiesce(now, clk + 3000, &c) == 2 && !c.inflight && !c.files && c.close_failed == 1);
 setup(); close_rc = -5; hold_kind = 2; hold_reset(1);   /* the gate's own close of an in-flight open refused */
 call_start(&g8c, 2); hold_wait_at();
 ub_bd_ufs_close_gate(); on_sleep = g8_sleep;
 CHECK(ub_bd_ufs_quiesce(now, clk + 3000, &c) == 2 && g8c.rc == UB_BD_UFS_EXITING && !c.inflight && !c.files && c.close_failed == 1);
}
/* G9: quiesce's real poll path (no test sleep): the first seam-5 hit sleeps on the closing's own wake (poll returns
 * at once, the wake drained); at the second the held read returns: its completion must leave the eventfd readable */
static struct call g9c;
static int g9_hits, g9_readable;
static void g9_seam(int where) {
 if (where != 5 || ++g9_hits != 2) return;
 hold_release(); CHECK(!pthread_join(g9c.t, 0));
 { struct pollfd p = {ufsg.idle.fd, POLLIN, 0}; g9_readable = poll(&p, 1, 0) == 1 && (p.revents & POLLIN); }
}
static uint32_t real_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)(t.tv_sec * 1000u + t.tv_nsec / 1000000); }
static void g9(void) {
 struct ub_bd_ufs_counts c;
 setup(); ub_bd_ufs_test_set_sleep(0); hold_kind = 1; hold_reset(1); g9_hits = g9_readable = 0;
 CHECK(ufsg.idle.fd >= 0);
 call_start(&g9c, 1); hold_wait_at();
 ub_bd_ufs_close_gate(); ub_bd_ufs_test_seam = g9_seam;
 CHECK(ub_bd_ufs_quiesce(real_ms, real_ms() + 5000u, &c) == 0 && !c.inflight);
 CHECK(g9_hits == 2 && g9_readable);
}

static const struct { const char *name; void (*fn)(void); } cases[] = {
 {"G1", g1}, {"G2", g2}, {"G3", g3}, {"G4", g4}, {"G5", g5}, {"G6", g6}, {"G8", g8}, {"G9", g9},
};
int main(void) {
 unsigned i, round;
 for (round = 0; round < 2; round++)
  for (i = 0; i < sizeof cases / sizeof cases[0]; i++) { current = cases[i].name; cases[i].fn(); }
 ub_bd_ufs_test_reset();
 printf("ufs_gate_test passed: %u cases twice; G1 (closed: acquiring refused, closes admitted), G2 (waits for the call in flight), "
        "G3 (waits for the handles), G4 (absolute deadline across the wrap), G5 (an in-flight open closed by the gate), "
        "G6 (no count below zero), G8 (a refused close latched: not released), G9 (the eventfd readable after the last call)\n", (unsigned)(sizeof cases / sizeof cases[0]));
 return 0;
}
