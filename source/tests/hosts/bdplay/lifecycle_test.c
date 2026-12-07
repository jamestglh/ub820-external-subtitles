/* The playback lifecycle of apl_meda_bdplay with Helper: the life record
 * under life_lock, the hooks O0-O3, E1-E3, C1-C3 over a fake stock (the Open thread F3 and its creator's mark
 * F4, SessionEnd's wait and its nested Close F1), the controller's K5 settling and its one claim of the natural
 * Open's job, the hooks' posts (6.3). One deterministic test per transition (L1-L15): the controller runs inline
 * (a post runs its pass on the posting thread when it is free) or, where a hook must wait for a decision a held
 * probe delays, on a thread of the test's own. Every case runs twice, the whole list in a shuffled order (LT25:
 * ub_test_reset leaves nothing behind; each case joins its threads first). Host (ASan, UBSan), ThreadSanitizer
 * (lifecycle_tsan_test) and qemu-arm (lifecycle_arm). Nothing runs on the player.
 *
 * Elsewhere: LT15, LT16 subtitle_model_test (readiness, the return with the intent, the retry and recovery on the
 * new controller); LT17-LT19 subtitle_model_test and pgs_test (6a); LT21 is 6d's; LT20 (X1) and LT28's bdplay half
 * are hint_test (6e1), LT28's engage half initial_on_test; LT22-LT24 come with the bus server (6e2). */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
static char play_path[160],lock_path[160];
#define UB_PLAY_DAT play_path
#define UB_PLAY_LOCK lock_path
#include "tests/hosts/bdplay/bdplay_units.h"
#include "tests/hosts/bdplay/picker_world.h"
#include "tests/hosts/bdplay/hint_fixture.h"
#include "tests/platform/log/log_demux.h"   /* the one RAM log's channels read back */
extern void (*ub_log_test_stall)(const char *bytes, size_t len);   /* line.c: between an append's open and write */
#include "fake_engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CHECK(c) do { if (!(c)) { printf("lifecycle_test FAILED: %s:%d: %s (case %s)\n", __FILE__, __LINE__, #c, current); exit(1); } } while (0)
static const char *current = "";

int UFS_OpenDir(const char *p, uint32_t *h) { (void)p; *h = 1; return 0; }
int UFS_ReadDir(uint32_t h, void *r, void **res) { (void)h; (void)r; *res = 0; return 0; }
int UFS_CloseDir(uint32_t h) { (void)h; return 0; }

/* ---- the fake stock ---------------------------------------------------------------------- */
static uint32_t clock_v = 1027;
static volatile unsigned char loaded_v, running_v;   /* 0x434e8, 0x4350d */
static int fs_close_calls, fs_close_rc = -1;
static void (*fs_inside)(void);                       /* the test's step inside the original, before it samples */
static void ms_sleep(unsigned ms) { struct timespec d = {ms / 1000u, (long)(ms % 1000u) * 1000000L}; nanosleep(&d, 0); }
static uint64_t now_ms(void) { uint64_t t = 0; (void)ub_payload_now_ms(&t); return t; }
/* F1: SessionEnd 0x18a90: waits while the Open thread runs (the fake: up to 2 s), then Close only while loaded;
 * Close 0 -> loaded cleared */
static int fake_session_end(int notify) {
 unsigned i;
 (void)notify;
 for (i = 0; i < 2000 && __atomic_load_n(&running_v, __ATOMIC_ACQUIRE); i++) ms_sleep(1);
 if (fs_inside) fs_inside();
 if (!__atomic_load_n(&loaded_v, __ATOMIC_ACQUIRE)) return 0;
 fs_close_calls++; fs_close_rc = ub_hook_close();
 if (!fs_close_rc) __atomic_store_n(&loaded_v, 0, __ATOMIC_RELEASE);
 return 0;
}
static void play_reset(int on) {
 unsigned char rec[8] = {(unsigned char)-8, 0, 0, 0, 0, 1, 0, 0}; int fd = open(play_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
 rec[5] = (unsigned char)on; CHECK(fd >= 0 && write(fd, rec, 8) == 8); close(fd);
}
static void bind_stock(int guard) {
 struct ub_api a; memset(&a, 0, sizeof a); a.clock = &clock_v; a.loaded = &loaded_v; a.open_running = guard ? &running_v : 0;
 ub_test_bind(&a);
}
static void setup(void) {
 bind_stock(0); ub_test_reset(); fe_use(); fe.refuse = "bad";
 loaded_v = 0; running_v = 1; fs_close_calls = 0; fs_close_rc = -1; fs_inside = 0; ub_original_session_end = 0;
 play_reset(1); ub_log_test_stall = 0;
}
static struct ub_life_view view(void) { struct ub_life_view v; ub_life_view(&v); return v; }

/* ---- a gate a thread holds at until the test releases it ------------------------------------------------- */
struct gate { pthread_mutex_t m; pthread_cond_t c; int at, open, once; };
static struct gate g_probe = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0, 0};
static void gate_reset(struct gate *g) { pthread_mutex_lock(&g->m); g->at = g->open = g->once = 0; pthread_mutex_unlock(&g->m); }
static void gate_hold(struct gate *g) {
 pthread_mutex_lock(&g->m);
 if (!g->once) { g->once = 1; g->at = 1; pthread_cond_broadcast(&g->c); while (!g->open) pthread_cond_wait(&g->c, &g->m); }
 pthread_mutex_unlock(&g->m);
}
static void gate_wait_at(struct gate *g) {
 pthread_mutex_lock(&g->m); while (!g->at) pthread_cond_wait(&g->c, &g->m); pthread_mutex_unlock(&g->m);
}
static void gate_release(struct gate *g) { pthread_mutex_lock(&g->m); g->open = 1; pthread_cond_broadcast(&g->c); pthread_mutex_unlock(&g->m); }
static volatile uint32_t probe_entered;
static void probe_held(const char *p) { (void)p; __atomic_store_n(&probe_entered, 1, __ATOMIC_RELEASE); gate_hold(&g_probe); }
/* the hook held at O2's start until the controller entered the probe: its deadline runs out only after the claim */
static void until_probe(int where) {
 unsigned i;
 for (i = 0; where == 1 && i < 5000 && !__atomic_load_n(&probe_entered, __ATOMIC_ACQUIRE); i++) ms_sleep(1);
}

/* ---- the controller on the test's own thread ------------------------------------------------------------ */
static pthread_t ctl_t;
/* the controller and the io unit each on a thread of their own (a held probe holds the io thread, never the
 * controller) */
static pthread_t io_t;
static void ctl_thread_start(void) {
 ub_test_ctl_threaded(1); CHECK(!pthread_create(&ctl_t, 0, ub_test_ctl_thread, 0));
 ub_test_io_mode(IO_THREADED); CHECK(!pthread_create(&io_t, 0, ub_io_main, 0)); ub_test_io_thread(io_t);
}
static void ctl_thread_stop(void) { ub_test_ctl_thread_stop(ctl_t); ub_test_ctl_threaded(0); ub_test_io_thread_stop(); ub_test_io_mode(IO_AUTO); }
/* the controller's state read between its passes: true within 3 s */
static int ctl_until(int (*pred)(void)) {
 unsigned i; int ok = 0;
 for (i = 0; i < 3000 && !ok; i++) { ub_test_ctl_lock(); ok = pred(); ub_test_ctl_unlock(); if (!ok) ms_sleep(1); }
 return ok;
}
static int settled_now(void) { return bd.gen_done; }
static int idle_now(void) { return !bd.cand.phase && !eng_now(); }

/* ---- an Open on the stock Open thread --------------------------------------------------------------------- */
struct open_call { pthread_t t; const char *path; volatile int rc, done; struct gate *hold_after; uint64_t took; };
static void *open_main(void *p) {
 struct open_call *o = p; uint64_t t0 = now_ms();
 o->rc = ub_hook_open(o->path); o->took = now_ms() - t0;
 if (o->hold_after) gate_hold(o->hold_after);
 if (!o->rc) __atomic_store_n(&loaded_v, 1, __ATOMIC_RELEASE);   /* F3: loaded after Open returned 0 */
 __atomic_store_n(&running_v, 0, __ATOMIC_RELEASE);               /* F3: the thread ends */
 __atomic_store_n(&o->done, 1, __ATOMIC_RELEASE);
 return 0;
}
static void open_start(struct open_call *o, const char *path) { memset(o, 0, sizeof *o); o->path = path; o->rc = -1; CHECK(!pthread_create(&o->t, 0, open_main, o)); }
static int open_done(struct open_call *o) { return __atomic_load_n(&o->done, __ATOMIC_ACQUIRE); }
static int open_join(struct open_call *o) { CHECK(!pthread_join(o->t, 0)); return o->rc; }

/* ---- the menu ------------------------------------------------------------------------------------------- */
static uint32_t seqn = 100;
static struct ub_sub_state st;
static void list_files(const char *a, const char *b) {
 const char *p[2] = {a, b}; unsigned i;
 ub_test_ctl_lock(); bd.state.count = 0;
 for (i = 0; i < 2; i++) if (p[i]) { bd.state.items[bd.state.count].kind = UB_KIND_FILE; copy(bd.state.items[bd.state.count].path, p[i], UB_PATH_BYTES); bd.state.count++; }
 ub_test_ctl_unlock();
}
static int request_raw(uint32_t op, const char *path) {
 struct ub_sub_req r; memset(&r, 0, sizeof r); r.seq = ++seqn; r.epoch = bd.state.epoch; r.op = op;
 if (path) copy(r.path, path, sizeof r.path);
 return ub_test_process(&r, &st);
}
static const struct ub_sub_receipt *receipt(uint32_t id) { ub_test_refresh(&st); return ub_receipt_find(&st, id); }
static const struct ub_sub_receipt *receipt_find_locked(uint32_t id) { return ub_receipt_find(&bd.state, id); }


/* ---- the teardown evidence: every append of a case, seen between its open and its write ---- */
/* (line.c's stall seam): its first line, the life record's state then, and whether life_lock or bootstrap_lock was
 * held by anyone (only asserted in cases where the test's thread is the only one) */
extern void (*ub_log_test_stall)(const char *bytes, size_t len);
static struct { char line[200]; uint32_t state, end_seq; int locked; } seen_lines[96];
static unsigned seen_n;
static void seen_append(const char *bytes, size_t len) {
 unsigned k = __atomic_fetch_add(&seen_n, 1, __ATOMIC_ACQ_REL);
 size_t n = 0; int held = 0; uint32_t state = 99; struct ub_pres_health h;
 if (pthread_mutex_trylock(&lfs.lock)) held = 1; else { state = life.state; pthread_mutex_unlock(&lfs.lock); }
 memset(&h, 0, sizeof h); ub_pres_health(&h);
 if (pthread_mutex_trylock(&lfs.boot)) held |= 2; else pthread_mutex_unlock(&lfs.boot);
 if (k >= sizeof seen_lines / sizeof seen_lines[0]) return;
 while (n < len && n < sizeof seen_lines[k].line - 1 && bytes[n] != '\n') { seen_lines[k].line[n] = bytes[n]; n++; }
 seen_lines[k].line[n] = 0; seen_lines[k].state = state; seen_lines[k].locked = held; seen_lines[k].end_seq = h.end_seq;
}
static void seen_reset(void) { memset(seen_lines, 0, sizeof seen_lines); seen_n = 0; ub_log_test_stall = seen_append; }
static unsigned seen_count_n(void) { unsigned n = __atomic_load_n(&seen_n, __ATOMIC_ACQUIRE); return n < 96 ? n : 96; }
/* the index of the first append whose line holds what, -1 none; and how many hold it */
static int seen_at(const char *what) { unsigned i, n = seen_count_n(); for (i = 0; i < n; i++) if (strstr(seen_lines[i].line, what)) return (int)i; return -1; }
/* the life lines' event numbers ("life: #<n> ...") in append order: each one more than the one before */
static int seen_ev_in_order(void) {
 unsigned i, n = seen_count_n(), last = 0, k = 0; const char *p;
 for (i = 0; i < n; i++) {
  if (!(p = strstr(seen_lines[i].line, " life: #"))) continue;
  unsigned ev = (unsigned)strtoul(p + 8, 0, 10);
  if (k++ && ev != last + 1) return 0;
  last = ev;
 }
 return k > 0;
}
static unsigned seen_count(const char *what) { unsigned i, k = 0, n = seen_count_n(); for (i = 0; i < n; i++) k += strstr(seen_lines[i].line, what) != 0; return k; }

/* ---- the cases ------------------------------------------------------------------------------------------ */
/* LT1 (L1, L2): the first Open: OPENING(1) admitted, the controller claims it, an engine takes the file: rc 0,
 * ACTIVE(1), loaded 1 with the decision, the candidate NATURAL */
static void lt1(void) {
 struct ub_life_view v;
 setup(); fe.ready_at_start = 0;
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0);
 v = view(); CHECK(v.state == UB_LIFE_ACTIVE && v.gen == 1 && v.open_gen == 1 && v.open_phase == UB_OPEN_DECIDED && !v.ended_gen);
 CHECK(loaded_v == 1 && eng_now() == &fake_engine && bd.cand.phase && bd.cand.origin == CAND_NATURAL && bd.gen == 1 && fe.probes == 1 && ub_life_play_gen() == 1 && ub_life_live());
}
/* LT1b (6.3): the stock post-Open path calls Set_DisplayMode on the Open thread right after the hook
 * returned 0: it is answered 0 (an engine), with the controller on its own thread */
static void *open_then_display(void *p) {
 struct open_call *o = p;
 o->rc = ub_hook_open(o->path);
 o->took = (uint64_t)ub_hook_set_display(0);
 return 0;
}
static struct gate g_decided = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0, 0};
static void decided_held(int where) { if (where == 13) gate_hold(&g_decided); }
static void lt1b(void) {
 struct open_call o;
 setup(); gate_reset(&g_decided); ub_test_switch_seam = decided_held; ctl_thread_start();
 memset(&o, 0, sizeof o); o.path = "/mnt/usb/sub/sub.srt"; o.rc = -1;
 CHECK(!pthread_create(&o.t, 0, open_then_display, &o));
 gate_wait_at(&g_decided);                              /* the controller decided, its step not finished */
 CHECK(!pthread_join(o.t, 0));
 gate_release(&g_decided);
 ctl_thread_stop(); ub_test_switch_seam = 0;
 CHECK(o.rc == 0 && o.took == 0);
 /* an ended playback's engine (the controller not yet settled): 3, as stock after Close */
 ub_test_ctl_lock(); running_v = 0; CHECK(ub_hook_session_end(0) == 0); CHECK(eng_now() && ub_hook_set_display(0) == 3); ub_test_ctl_unlock();
}
/* the clock thread's sample names the session it was taken for: passed through to the engine, and PGS takes no
 * sample of another session */
static void lt_clock_session(void) {
 struct clock_to t; uint32_t g0;
 setup(); CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0);
 t = clock_target(); CHECK(t.e == &fake_engine && t.session == fe.session);
 fe.session++;                                          /* the engine restarted meanwhile */
 clock_apply_to(t, 45000, 1000, 1, 0, 1000); CHECK(fe.clock_session == t.session && fe.clock_session != fe.session);
 pthread_mutex_lock(&ub_pgs_ctl.lock); g0 = ub_pgs_ctl.gen = 7; ub_pgs_ctl.clock_valid = 0; pthread_mutex_unlock(&ub_pgs_ctl.lock);
 ub_engine_pgs.clock(45000, 1000, 1, g0 - 1); CHECK(!ub_pgs_ctl.clock_valid);
 ub_engine_pgs.clock_coarse(45000, 1000, g0 + 1); CHECK(!ub_pgs_ctl.clock_valid);
 ub_engine_pgs.clock(45000, 1000, 1, g0); CHECK(ub_pgs_ctl.clock_valid);
 pthread_mutex_lock(&ub_pgs_ctl.lock); ub_pgs_ctl.gen = 0; ub_pgs_ctl.clock_valid = 0; pthread_mutex_unlock(&ub_pgs_ctl.lock);
}
/* LT2 (L3): a file no engine takes: rc 3, ACTIVE(1) with nothing loaded; a later SELECT opens a file and sets
 * loaded under ACTIVE(1) (4.4) */
static void lt2(void) {
 struct ub_life_view v;
 setup(); fe.probe_rc = -2;
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 3);
 v = view(); CHECK(v.state == UB_LIFE_ACTIVE && v.gen == 1 && v.open_phase == UB_OPEN_DECIDED && !loaded_v && !eng_now());
 fe.probe_rc = 0; list_files("/mnt/usb/sub/A.srt", 0);
 CHECK(request_raw(UB_SUB_SELECT, "/mnt/usb/sub/A.srt") == UB_OK && loaded_v == 1 && eng_now() == &fake_engine);
}
/* LT3 (L4): the probe held past the hook's bound (on the io thread): rc 3, the job ABANDONED, ACTIVE(1) without an
 * engine; the probe released: its late result is dropped, nothing starts, no attach, no receipt */
static void lt3(void) {
 struct open_call o; struct ub_life_view v; uint32_t receipts;
 setup(); gate_reset(&g_probe); fe.on_probe = probe_held; ub_life_test_open_wait(60);
 probe_entered = 0; ub_life_test_seam = until_probe;
 seen_reset();
 receipts = bd.state.receipt_next;
 ctl_thread_start();
 open_start(&o, "/mnt/usb/sub/sub.srt"); gate_wait_at(&g_probe);
 CHECK(open_join(&o) == 3 && o.took >= 60);
 v = view(); CHECK(v.state == UB_LIFE_ACTIVE && v.gen == 1 && v.open_phase == UB_OPEN_ABANDONED && !loaded_v);
 CHECK(seen_count(" Open gen 1 -> rc 3 in ") == 1 && seen_at(" ms (deadline)") == seen_at(" Open gen 1 -> rc 3 in "));
 ub_log_test_stall = 0;
 gate_release(&g_probe);
 CHECK(ctl_until(idle_now));
 ctl_thread_stop();
 CHECK(fe.starts == 0 && fe.stops == 0 && !eng_now() && !bd.pres_bound && !loaded_v && bd.state.receipt_next == receipts);   /* the late result dropped: nothing started */
 v = view(); CHECK(v.state == UB_LIFE_ACTIVE && v.open_phase == UB_OPEN_ABANDONED && bd.gen == 1 && !bd.gen_done);
 fe.on_probe = 0; list_files("/mnt/usb/sub/A.srt", 0);   /* the playback goes on: a SELECT works in it */
 CHECK(request_raw(UB_SUB_SELECT, "/mnt/usb/sub/A.srt") == UB_OK && loaded_v == 1);
}
/* LT3b (L4, 4.4, K5): the probe's result comes after the hook's deadline but before the hook looked again (O3):
 * dropped by the deadline itself, nothing started; the job, still CLAIMED, is not claimed or probed again on the controller's later passes;
 * the hook then abandons it */
static struct gate g_o3 = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0, 0};
static void o3_held(int where) { until_probe(where); if (where == 4) gate_hold(&g_o3); }
static int probes_after_refusal(void) { return !bd.cand.phase && !eng_now(); }   /* the late result dropped (J6) */
static void lt3b(void) {
 struct open_call o; struct ub_life_view v;
 setup(); gate_reset(&g_probe); gate_reset(&g_o3); fe.on_probe = probe_held; ub_life_test_open_wait(60); probe_entered = 0; ub_life_test_seam = o3_held;
 ctl_thread_start();
 open_start(&o, "/mnt/usb/sub/sub.srt"); gate_wait_at(&g_probe); gate_wait_at(&g_o3);   /* the hook past its deadline, before O3 */
 gate_release(&g_probe);
 CHECK(ctl_until(probes_after_refusal));
 ms_sleep(100);                                         /* the controller's later passes (20 ms each) */
 v = view(); CHECK(v.state == UB_LIFE_OPENING && v.open_phase == UB_OPEN_CLAIMED && fe.probes == 1 && fe.starts == 0 && !loaded_v);   /* nothing started */
 gate_release(&g_o3);
 CHECK(open_join(&o) == 3);
 ctl_thread_stop();
 v = view(); CHECK(v.state == UB_LIFE_ACTIVE && v.open_phase == UB_OPEN_ABANDONED && fe.probes == 1 && !eng_now());
}
/* LT4 (L5): an Open while ACTIVE with a SELECT loading: the SELECT settles (STALE in the legacy mailbox; ABORTED on
 * the bus at 6e), its engine stops, a new generation decides */
static void lt4(void) {
 uint32_t sel; const struct ub_sub_receipt *rc; int stops;
 setup(); CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0);
 list_files("/mnt/usb/sub/A.srt", "/mnt/usb/sub/B.srt"); fe.ready_at_start = 0;
 CHECK(request_raw(UB_SUB_SELECT, "/mnt/usb/sub/B.srt") == UB_OK); sel = seqn; CHECK(bd.cand.phase && !receipt(sel));
 stops = fe.stops;
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0);
 rc = receipt(sel); CHECK(rc && rc->outcome == UB_BUS_O_ABORTED);   /* R7: a new Open */
 CHECK(view().gen == 2 && view().state == UB_LIFE_ACTIVE && bd.gen == 2 && fe.stops > stops && bd.cand.origin == CAND_NATURAL);
}
/* LT5 (L6): an Open while OPENING (stock cannot: 0x4350d; driven directly): the older hook returns 3 at once, the
 * newer decides; nothing of the older one starts */
static void lt5(void) {
 struct open_call a, b; struct ub_life_view v;
 setup(); gate_reset(&g_probe); fe.on_probe = probe_held;
 ctl_thread_start();
 open_start(&a, "/mnt/usb/sub/a.srt"); gate_wait_at(&g_probe);
 open_start(&b, "/mnt/usb/sub/b.srt");
 CHECK(open_join(&a) == 3 && a.took < 5000);          /* INVALID: woken, while the probe is still held */
 v = view(); CHECK(v.gen == 2 && v.state == UB_LIFE_OPENING);
 gate_release(&g_probe);
 CHECK(open_join(&b) == 0);
 ctl_thread_stop();
 v = view(); CHECK(v.state == UB_LIFE_ACTIVE && v.gen == 2 && v.open_gen == 2 && v.open_phase == UB_OPEN_DECIDED);
 CHECK(fe.starts == 1 && !strcmp(fe.path, "/mnt/usb/sub/b.srt") && bd.gen == 2);
}
/* LT6 (L7, L11): SessionEnd with nothing loaded: the original does not call Close; the END settled after it; IDLE */
static void lt6(void) {
 struct ub_life_view v;
 setup(); fe.probe_rc = -2; CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 3); running_v = 0;
 ub_original_session_end = fake_session_end;
 CHECK(ub_hook_session_end(1) == 0 && fs_close_calls == 0);
 v = view(); CHECK(v.state == UB_LIFE_IDLE && v.gen == 1 && v.ended_gen == 1 && !v.depth && v.settled && bd.gen_done);
}
/* LT7 (L8, L11): SessionEnd, the nested Close and a late parse: the engine's READY after E1 commits nothing and
 * writes no loaded byte (stock samples 1 and calls Close); Close settles the END once (one presenter wait), a
 * second Close settles nothing; only the outer SessionEnd leaves ENDING */
static int c2_waits, lt7_state_after_close;
static void count_c2(int where) { if (where == 2) c2_waits++; }
static void lt7_inside(void) {
 fe.ready = 1; fe.cues = 3;                            /* the late parse, after E1 */
 cand_tick(); engine_failure_tick();                   /* the controller's tick, held by the test: nothing of it */
 CHECK(loaded_v == 1 && bd.cand.phase && view().state == UB_LIFE_ENDING && view().depth == 1);
}
static int lt7_close_twice(int notify) {
 int rc = fake_session_end(notify);
 CHECK(fs_close_calls == 1 && fs_close_rc == 0);
 CHECK(ub_hook_close() == 0);                           /* a second Close (test): settles nothing */
 lt7_state_after_close = (int)view().state;
 return rc + 7;
}
static void lt7(void) {
 struct ub_pres_health h0, h1; uint32_t sel;
 setup(); CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0); running_v = 0;
 list_files("/mnt/usb/sub/B.srt", 0); fe.ready_at_start = 0;
 CHECK(request_raw(UB_SUB_SELECT, "/mnt/usb/sub/B.srt") == UB_OK); sel = seqn;
 ub_pres_health(&h0); c2_waits = 0; ub_life_test_seam = count_c2;
 fs_inside = lt7_inside; ub_original_session_end = lt7_close_twice;
 ub_test_ctl_lock();                                    /* the controller sees the ending only after it */
 CHECK(ub_hook_session_end(1) == 7);
 CHECK(c2_waits == 1 && lt7_state_after_close == UB_LIFE_ENDING && view().state == UB_LIFE_IDLE && !loaded_v);
 ub_pres_health(&h1); CHECK(h1.end_seq != h0.end_seq && h1.end_done_seq == h1.end_seq);   /* one END, confirmed */
 ub_test_ctl_unlock();                                  /* now it settles: the candidate ABORTED (R7), nothing committed */
 CHECK(!bd.cand.phase && !eng_now() && bd.state.subtitle_state == UB_SUBTITLE_NORMAL && !bd.committed_path[0]);
 CHECK(receipt(sel) && receipt(sel)->outcome == UB_BUS_O_ABORTED);
}
/* LT7b (K5): E1 between the candidate tick's life check and its read of the engine's outcome (READY):
 * nothing commits; the settle makes the SELECT ABORTED (R7) */
static void lt7b_end(void) { running_v = 0; fe.ready = 1; fe.cues = 2; CHECK(ub_hook_session_end(0) == 0); }
static void lt7b(void) {
 uint32_t sel;
 setup(); CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0);
 list_files("/mnt/usb/sub/B.srt", 0); fe.ready_at_start = 0;
 CHECK(request_raw(UB_SUB_SELECT, "/mnt/usb/sub/B.srt") == UB_OK); sel = seqn;
 ub_test_ctl_lock();
 fe.on_now = lt7b_end; cand_tick();
 CHECK(bd.cand.phase && !receipt_find_locked(sel));
 ub_test_ctl_unlock();
 CHECK(!bd.cand.phase && receipt(sel) && receipt(sel)->outcome == UB_BUS_O_ABORTED && !bd.committed_path[0]);
}
/* LT7c (R7): a line question still out when the playback ends: the settle ends it ABORTED at
 * once (not left for the engine's answer nor a later STALE) */
static int edit_req(uint32_t op, uint32_t edit, int32_t value) {
 struct ub_sub_req r; memset(&r, 0, sizeof r); r.seq = ++seqn; r.epoch = bd.state.epoch; r.op = op;
 r.live.edit = edit; r.live.param = UB_LIVE_SYNC; r.live.value = value; r.session = 5; r.pid = (uint32_t)getpid();
 return ub_test_process(&r, &st);
}
static void lt7c(void) {
 uint32_t line;
 setup(); fe.line_ready = 1; CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && eng_now()); ub_test_tick(); running_v = 0;
 CHECK(edit_req(UB_SUB_EDIT_BEGIN, 41, 0) == UB_OK);
 CHECK(edit_req(UB_SUB_EDIT_LINE, 41, 1) == UB_OK); line = seqn;
 CHECK(bd.line_q.seq && !receipt(line));                 /* asked; the engine has not answered */
 ub_original_session_end = fake_session_end;
 CHECK(ub_hook_session_end(1) == 0);
 CHECK(!bd.line_q.seq && receipt(line) && receipt(line)->outcome == UB_BUS_O_ABORTED);
}
/* LT8 (L9): Close not nested (unreachable on stock 1.82/1.85, F2): an ending of its own, then IDLE */
static void lt8(void) {
 struct ub_life_view v;
 setup(); CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0);
 CHECK(ub_hook_close() == 0);
 v = view(); CHECK(v.state == UB_LIFE_IDLE && v.ended_gen == 1 && !v.depth && !eng_now() && bd.gen_done);
}
/* LT9 (L10): an Open while the nested Close waits (depth 2): 3, no admission, no wait */
static int lt9_rc = -1; static uint32_t lt9_gen, lt9_depth;
static void lt9_seam(int where) {
 if (where != 2) return;
 lt9_depth = view().depth; lt9_rc = ub_hook_open("/mnt/usb/sub/sub.srt"); lt9_gen = view().gen;
}
static void lt9(void) {
 setup(); CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0); running_v = 0;
 ub_life_test_seam = lt9_seam; ub_original_session_end = fake_session_end;
 CHECK(ub_hook_session_end(1) == 0);
 CHECK(lt9_depth == 2 && lt9_rc == 3 && lt9_gen == 1 && view().state == UB_LIFE_IDLE && view().open_phase == UB_OPEN_DECIDED);
}
/* LT10 (L12): SessionEnd while the natural Open's probe is held: the hook is woken and returns 3 at once; the
 * probe completes: nothing starts, loaded stays 0 */
static void lt10(void) {
 struct open_call o; struct ub_life_view v;
 setup(); gate_reset(&g_probe); fe.on_probe = probe_held;
 ctl_thread_start();
 open_start(&o, "/mnt/usb/sub/sub.srt"); gate_wait_at(&g_probe);
 CHECK(ub_hook_session_end(1) == 0);
 CHECK(open_join(&o) == 3 && o.took < 5000);
 v = view(); CHECK(v.state == UB_LIFE_IDLE && v.ended_gen == 1 && v.open_phase == UB_OPEN_INVALID);
 gate_release(&g_probe);
 CHECK(ctl_until(settled_now));
 ctl_thread_stop();
 CHECK(fe.probes == 1 && fe.starts == 0 && !eng_now() && !loaded_v);
}
/* LT11 (L13): the presenter does not confirm the END (started, no thread): SessionEnd returns after its bound,
 * IDLE anyway, the fault set; the next Open is admitted */
static struct ub_pres_rt lt11_rt;   /* the presenter's runtime: only its clock (nothing steps it) */
static void lt11(void) {
 struct ub_pres_health h; uint64_t t0;
 setup(); CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0); running_v = 0;
 lt11_rt.now_ms = now_ms; ub_pres_setup(&lt11_rt); ub_pres_test_started(1);
 t0 = now_ms(); CHECK(ub_hook_session_end(1) == 0); CHECK(now_ms() - t0 >= UB_LIFE_QUIESCE_WAIT_MS - 10);
 ub_pres_health(&h); CHECK(h.state == UB_P_FAULT_UNCONFIRMED && view().state == UB_LIFE_IDLE);
 running_v = 1; CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && view().gen == 2 && view().state == UB_LIFE_ACTIVE);
 ub_pres_test_started(0); ub_pres_setup(0);
}
/* LT12 (O0, C4): the creator's mark comes 5 ms or 2 s after the hook starts: the hook returns only after it */
static volatile uint32_t lt12_entered;
static void lt12_seam(int where) { if (!where) __atomic_store_n(&lt12_entered, 1, __ATOMIC_RELEASE); }
static void lt12_one(unsigned delay_ms) {
 struct open_call o; unsigned i;
 setup(); bind_stock(1); running_v = 0; lt12_entered = 0; ub_life_test_seam = lt12_seam;
 open_start(&o, "/mnt/usb/sub/sub.srt");
 for (i = 0; i < 5000 && !__atomic_load_n(&lt12_entered, __ATOMIC_ACQUIRE); i++) ms_sleep(1);
 CHECK(lt12_entered);                                    /* the hook runs: it waits in O0 from here */
 ms_sleep(delay_ms); CHECK(!open_done(&o) && view().gen == 0);   /* nothing admitted before the mark */
 __atomic_store_n(&running_v, 1, __ATOMIC_RELEASE);
 CHECK(open_join(&o) == 0 && view().gen == 1);
 bind_stock(0);
}
static void lt12(void) { lt12_one(5); lt12_one(2000); }
/* LT13 (4.4): SELECT's loaded write races E1 (SessionEnd inside the engine's start): loaded stays 0, the start
 * stops; a candidate failing in ENDING does not clear loaded (stock samples it) */
static int lt13_once;
static void lt13_start(const char *p) { (void)p; if (!lt13_once++) CHECK(ub_hook_session_end(0) == 0); }
static void lt13_fail_inside(void) {
 ub_test_fresh_soft=1;cand_fail(UB_ENGINE_FAIL_PARSE);ub_test_fresh_soft=0;   /* the controller's failure path, in ENDING (driven
                                                         * white-box, with no decision of its own before it) */
 CHECK(loaded_v == 1 && view().state == UB_LIFE_ENDING);
}
static void lt13(void) {
 setup(); ub_test_playback(); list_files("/mnt/usb/sub/A.srt", 0);
 lt13_once = 0; fe.on_start = lt13_start;
 CHECK(request_raw(UB_SUB_SELECT, "/mnt/usb/sub/A.srt") == UB_OK);   /* admitted; its start, on the next pass, is refused */
 CHECK(!loaded_v && !eng_now() && fe.starts == 1 && fe.stops >= 1 && view().state == UB_LIFE_IDLE);
 CHECK(receipt(seqn) && receipt(seqn)->outcome == UB_BUS_O_ABORTED);   /* R7: the playback went */
 fe.on_start = 0;
 setup(); fe.ready_at_start = 0; CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && loaded_v == 1 && bd.cand.phase); running_v = 0;
 fs_inside = lt13_fail_inside; ub_original_session_end = fake_session_end;
 ub_test_ctl_lock(); CHECK(ub_hook_session_end(1) == 0); ub_test_ctl_unlock();
 CHECK(fs_close_calls == 1 && !loaded_v);               /* Close called because loaded stayed 1; stock cleared it */
}
/* LT13b (C5): the Open thread held after its hook returned 0: SessionEnd's stock wait orders its loaded write
 * before the sample: Close is called, loaded cleared */
static struct gate g_after = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0, 0};
static void *release_later(void *p) { (void)p; ms_sleep(20); gate_release(&g_after); return 0; }
static void lt13b(void) {
 struct open_call o; pthread_t r;
 setup(); gate_reset(&g_after); running_v = 1;
 memset(&o, 0, sizeof o); o.path = "/mnt/usb/sub/sub.srt"; o.rc = -1; o.hold_after = &g_after;
 CHECK(!pthread_create(&o.t, 0, open_main, &o));
 gate_wait_at(&g_after); CHECK(o.rc == 0 && view().state == UB_LIFE_ACTIVE);
 CHECK(!pthread_create(&r, 0, release_later, 0));
 ub_original_session_end = fake_session_end;
 CHECK(ub_hook_session_end(1) == 0);
 CHECK(!pthread_join(r, 0) && open_join(&o) == 0);
 CHECK(fs_close_calls == 1 && fs_close_rc == 0 && !loaded_v && view().state == UB_LIFE_IDLE);
}
/* LT14 (6.3): the two display slots and the one Set_Attr sequence. A firmware switch moves the display only; the
 * popup's toggle on its own thread sets the intent (and a switch on another thread meanwhile stays a firmware
 * one); Set_Attr records queued together are applied in their order; a record of an ended playback is dropped */
static int popup_on;
static struct gate g_toggle = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0, 0};
static int popup_original(int how) { (void)how; gate_hold(&g_toggle); return ub_hook_set_display(popup_on ? 0u : 1u); }
static void *popup_main(void *p) { (void)p; ub_original_srt_toggle = popup_original; (void)ub_hook_srt_toggle(1); return 0; }
static void lt14(void) {
 uint32_t v0; pthread_t t;
 setup(); CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && display_intent() == 1);
 CHECK(ub_hook_set_display(0) == 0 && fe_shown());
 v0 = ub_test_display_facts;
 CHECK(ub_hook_set_display(1) == 0 && !fe_shown() && display_intent() == 1 && ub_test_display_facts == v0);   /* STOP: firmware */
 CHECK(ub_hook_set_display(0) == 0 && fe_shown() && display_intent() == 1);
 /* the viewer's Off on the popup's thread, a firmware On on this one while the toggle runs */
 gate_reset(&g_toggle); popup_on = 0;
 CHECK(!pthread_create(&t, 0, popup_main, 0)); gate_wait_at(&g_toggle);
 CHECK(ub_hook_set_display(0) == 0 && display_intent() == 1 && ub_test_display_facts == v0);   /* not the viewer's */
 gate_release(&g_toggle); CHECK(!pthread_join(t, 0));
 CHECK(display_intent() == 0 && ub_test_display_facts == v0 + 1 && !fe_shown());
 ub_original_srt_toggle = 0;
 /* Set_Attr: a WHOLE queued before a Position keeps the Position; one queued after it is merged as today */
 {int32_t whole[5] = {0, 1, 8, 1, 0}, pos[5] = {2, 0, 3, 0, 0}, pos2[5] = {2, 0, 5, 0, 0}, whole2[5] = {0, 1, 9, 1, 0}, late[5] = {2, 0, 7, 0, 0};
  ub_test_ctl_lock(); CHECK(!ub_hook_set_attr(whole) && !ub_hook_set_attr(pos)); ub_test_ctl_unlock();
  CHECK(bd.settings.rec[2] == 3 && bd.settings.rec[1] == 1);
  ub_test_ctl_lock(); CHECK(!ub_hook_set_attr(pos2) && !ub_hook_set_attr(whole2)); ub_test_ctl_unlock();
  CHECK(bd.settings.rec[2] == 9);
  running_v = 0;
  ub_test_ctl_lock(); CHECK(!ub_hook_set_attr(late)); CHECK(ub_hook_session_end(0) == 0); ub_test_ctl_unlock();
  CHECK(bd.settings.rec[2] == 9 && bd.gen_done);}       /* the ended playback's record dropped */
}
/* LT14c (6.3): a Set_Attr record of a playback that ended after the controller's look at the life
 * record, before its drain: dropped (D and play_dat untouched) */
static void lt14c(void) {
 int32_t row[5] = {4, 0, 0, 0, 3};
 setup(); CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0); ub_test_tick(); running_v = 0;
 ub_test_ctl_lock();
 CHECK(!ub_hook_set_attr(row));
 ctl_life();                                            /* the pass's look: still ACTIVE */
 CHECK(ub_hook_session_end(0) == 0);                    /* then E1-E3 */
 hook_drain();
 CHECK(sync_now() == 0 && !(bd.sm.pend & UB_SUBMEM_SYNC) && bd.state.sync_save == UB_SYNC_SAVE_NONE);
 ub_test_ctl_unlock();
 CHECK(bd.gen_done && sync_now() == 0);
}
/* LT14b (O0b): the controller could not start: the Open returns 3 at once, nothing admitted */
static void lt14b(void) {
 uint64_t t0;
 setup(); ub_life_test_no_controller(1);
 t0 = now_ms(); CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 3 && now_ms() - t0 < 1000 && view().gen == 0 && view().state == UB_LIFE_IDLE);
 ub_life_test_no_controller(0);
}
/* T4 (lifecycle side): cold teardown (no controller, gen 0) does not wait; with no engage client a
 * fact held at the ending can never be admitted: reported failed at once, the hook does not wait for the budget */
static void lt_t4(void) {
 uint64_t t0; int x;
 setup(); seen_reset(); ub_life_test_no_controller(1);
 t0 = now_ms(); CHECK(ub_hook_session_end(1) == 0 && now_ms() - t0 < 100);
 x = seen_at(" SessionEnd exit in "); CHECK(x >= 0 && strstr(seen_lines[x].line, "facts not waited for)"));
 ub_life_test_no_controller(0); ub_log_test_stall = 0;
 setup(); seen_reset();
 (void)ub_hook_open("/mnt/usb/sub/sub.srt"); CHECK(view().gen != 0);
 ub_test_ctl_lock(); CHECK(bd.link_state == UB_LINK_NONE); bd.sm.pend |= UB_SUBMEM_LAST_DIR; ub_test_ctl_unlock();   /* a folder learned, no engage */
 t0 = now_ms(); CHECK(ub_hook_session_end(1) == 0 && now_ms() - t0 < UB_LIFE_QUIESCE_WAIT_MS / 2);
 x = seen_at(" SessionEnd exit in "); CHECK(x >= 0 && strstr(seen_lines[x].line, "facts refused)"));
 CHECK(life.admit_failed_end == ub_life_ending() && ub_life_ending() != 0);
 ub_log_test_stall = 0;
}
/* LT26 (L14): E1 and E3 both between two of the controller's passes: on its next wake (IDLE, the same gen) it
 * settles what it held: a candidate being read (STALE, its engine stopped); a preview of D (reverted) */
static int lt26_live(uint32_t op, uint32_t edit, uint32_t value) {
 struct ub_sub_req r;
 memset(&r, 0, sizeof r); r.seq = ++seqn; r.epoch = bd.state.epoch; r.op = op;
 r.live.param = UB_LIVE_SYNC; r.live.edit = edit ? edit : 41; r.live.value = (int32_t)value;
 return ub_test_process(&r, &st);
}
static void lt26(void) {
 uint32_t sel, edit;
 /* a candidate being read */
 setup(); CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0); ub_test_tick(); running_v = 0;
 list_files("/mnt/usb/sub/B.srt", 0); fe.ready_at_start = 0;
 CHECK(request_raw(UB_SUB_SELECT, "/mnt/usb/sub/B.srt") == UB_OK); sel = seqn;
 ub_test_ctl_lock();
 CHECK(ub_hook_session_end(0) == 0 && view().state == UB_LIFE_IDLE && view().gen == 1);
 CHECK(bd.cand.phase && eng_now() && !bd.gen_done);    /* nothing seen yet */
 ub_test_ctl_unlock();
 CHECK(!bd.cand.phase && !eng_now() && bd.gen_done && receipt(sel) && receipt(sel)->outcome == UB_BUS_O_ABORTED);   /* R7 */
 /* a preview of D */
 setup(); CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0); ub_test_tick(); running_v = 0;
 ub_test_ctl_lock(); bd.brightness.seed_ok = 1; ub_test_ctl_unlock();
 CHECK(lt26_live(UB_SUB_EDIT_BEGIN, 0, 0) == UB_OK); edit = 41;   /* the edit id its client named */
 CHECK(lt26_live(UB_SUB_EDIT_PREVIEW, edit, 1200) == UB_OK && sync_now() == 1200);
 ub_test_ctl_lock();
 CHECK(ub_hook_session_end(0) == 0 && bd.brightness.phase == UB_SUB_PHASE_PREVIEW && sync_now() == 1200);
 ub_test_ctl_unlock();
 CHECK(bd.gen_done && !bd.brightness.phase && sync_now() == 0 && !eng_now());
}
/* LT27 (L15, K5): a SELECT while OPENING is BUSY; the job is claimed and probed once over many passes; the hook's
 * deadline is absolute from admission across the sub.srt fallback */
static void *open_from(void *p) { struct open_call *o = p; return open_main(o); }
static void slow_probe(const char *p) { (void)p; __atomic_store_n(&probe_entered, 1, __ATOMIC_RELEASE); ms_sleep(200); }
static void lt27(void) {
 struct open_call o; struct ub_life_view v; int probes, i;
 setup(); CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0); list_files("/mnt/usb/sub/A.srt", 0);
 probes = fe.probes;
 ub_test_ctl_lock();                                    /* the controller busy: the Open waits */
 memset(&o, 0, sizeof o); o.path = "/mnt/usb/sub/sub.srt"; o.rc = -1; CHECK(!pthread_create(&o.t, 0, open_from, &o));
 for (i = 0; i < 3000 && view().state != UB_LIFE_OPENING; i++) ms_sleep(1);
 v = view(); CHECK(v.state == UB_LIFE_OPENING && v.gen == 2 && v.open_phase == UB_OPEN_POSTED);
 bd.txn_now.id = ++seqn; bd.txn_now.op = UB_SUB_SELECT;
 {struct ub_sub_req r; memset(&r, 0, sizeof r); r.op = UB_SUB_SELECT; copy(r.path, "/mnt/usb/sub/A.srt", sizeof r.path);
  r.epoch = bd.state.epoch; CHECK(ctl_admit(&r) == UB_BUSY);}   /* L15 is the admission's (ctl_admit) */
 zero(&bd.txn_now, sizeof bd.txn_now);
 for (i = 0; i < 5; i++) { ctl_pass(); ctl_results(); }   /* many passes: one claim, one probe */
 CHECK(fe.probes == probes + 1 && view().open_phase == UB_OPEN_DECIDED);
 ub_test_ctl_unlock();
 CHECK(open_join(&o) == 0);
 /* the deadline across the re-probe: the remembered file's two probes (-2: D7) take 200 ms each, the bound is 300 ms */
 setup();
 ub_test_reset(); fe_use(); fe.refuse = "bad"; fe.on_probe = slow_probe; ub_life_test_open_wait(300);
 hint_fixture(UB_HINT_D_AUTOLOAD, 0, "/mnt/usb/sub/bad_slow.srt", 0);   /* the remembered file, answered at the claim */
 probe_entered = 0; ub_life_test_seam = until_probe;   /* the bound runs from admission; the first probe has begun */
 ctl_thread_start();
 open_start(&o, UB_DEFAULT_SRT);
 CHECK(open_join(&o) == 3);
 CHECK(ctl_until(idle_now));
 ctl_thread_stop();
 CHECK(fe.probes == 2 && fe.starts == 0 && fe.stops == 0 && !eng_now() && view().open_phase == UB_OPEN_ABANDONED);   /* the re-probe's late result dropped (J6) */
 fe.on_probe = 0;
}

/* LOG1: a natural Open decided, an Open refused inside the ending, SessionEnd with its nested
 * Close: the payload's identity line once, first; every "life" line once, in the record's order; no line written
 * while life_lock or bootstrap_lock is held; the Open's admission written while OPENING (before the controller's
 * decision) and the SessionEnd's exit while ENDING (before IDLE admits the next Open) */
static void log1_inside(void) { CHECK(ub_hook_open("/mnt/usb/sub/late.srt") == 3); }
static void lt_log1(void) {
 static const char identity[] = " bdplay[";
 char want[96]; int id, a, d, e, r1, c, o, x; unsigned i, n;
 setup(); fe.ready_at_start = 0; seen_reset();
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && loaded_v == 1);
 running_v = 0; fs_inside = log1_inside; ub_original_session_end = fake_session_end;
 CHECK(ub_hook_session_end(1) == 0 && fs_close_calls == 1 && view().state == UB_LIFE_IDLE);
 ub_log_test_stall = 0;
 n = seen_count_n(); CHECK(n > 0 && n < 96);
 for (i = 0; i < n; i++) CHECK(!seen_lines[i].locked);
 snprintf(want, sizeof want, "%s%d]: Helper %s build 0x%08x payload external_subtitles_engine", identity, (int)getpid(), UB_HELPER_VERSION, (unsigned)UB_BUILD_ID);
 id = seen_at(identity); CHECK(id == 0 && strstr(seen_lines[0].line, want) && seen_count(identity) == 1);
 a = seen_at(" life: #1 Open gen 1 admitted"); d = seen_at(" life: #2 Open gen 1 -> rc 0 in "); e = seen_at(" life: #3 SessionEnd(1) enter gen 1");
 r1 = seen_at(" life: #4 Open gen 1 refused (ENDING)"); c = seen_at(" life: #5 Close nested gen 1"); o = seen_at(" life: #6 SessionEnd original returned in ");
 x = seen_at(" life: #7 SessionEnd exit in ");
 CHECK(a > id && d > a && e > d && r1 > e && c > r1 && o > c && x > o);
 CHECK(strstr(seen_lines[d].line, " ms (decided)") && strstr(seen_lines[x].line, " ms (END confirmed, facts admitted)"));   /* 5.4: nothing for engage held */
 CHECK(seen_lines[a].state == UB_LIFE_OPENING && seen_lines[e].state == UB_LIFE_ENDING && seen_lines[x].state == UB_LIFE_ENDING);
 CHECK(seen_count(" life: #") == 7 && seen_count(" SessionEnd exit") == 1 && seen_count(" Open gen") == 3 && seen_ev_in_order());
 /* the enter line before the presenter was told the playback ended, the exit after its END */
 CHECK(seen_lines[e].end_seq == seen_lines[a].end_seq && seen_lines[x].end_seq != seen_lines[e].end_seq);
}
/* LOG2 (7.3): the heartbeat, one "life: alive" line per UB_CTL_ALIVE_MS while a playback is live, the first one a
 * period after it became live, none while IDLE; written with no lock held */
static uint64_t alive_clock;
static uint64_t alive_fake_now(void) { return alive_clock; }
static void lt_log2(void) {
 int at;
 setup(); seen_reset(); ub_test_ctl_now = alive_fake_now; alive_clock = 5000;
 ub_test_ctl_turn(); CHECK(seen_count(" life: alive") == 0);                       /* IDLE */
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && view().state == UB_LIFE_ACTIVE);
 ub_test_ctl_turn(); CHECK(seen_count(" life: alive") == 0);                       /* the first live turn anchors the period at 5000 */
 alive_clock = 5000 + UB_CTL_ALIVE_MS - 1; ub_test_ctl_turn(); CHECK(seen_count(" life: alive") == 0);
 alive_clock = 5000 + UB_CTL_ALIVE_MS; ub_test_ctl_turn(); ub_test_ctl_turn();
 CHECK(seen_count(" life: alive") == 1);
 at = seen_at(" life: alive gen 1 ACTIVE, engine fake complete, present ");
 CHECK(at >= 0 && !seen_lines[at].locked);
 alive_clock += UB_CTL_ALIVE_MS; ub_test_ctl_turn(); CHECK(seen_count(" life: alive") == 2);
 CHECK(strstr(seen_lines[at].line, ", link engage none, log lost 0"));   /* no engage.sock client in this harness (6e1) */
 running_v = 0; CHECK(ub_hook_session_end(0) == 0 && view().state == UB_LIFE_IDLE);
 alive_clock += 10 * UB_CTL_ALIVE_MS; ub_test_ctl_turn(); CHECK(seen_count(" life: alive") == 2);   /* IDLE: none */
 /* a second playback: its own period from its first live turn, its own generation */
 CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 0 && view().state == UB_LIFE_ACTIVE && view().gen == 2);
 ub_test_ctl_turn(); alive_clock += UB_CTL_ALIVE_MS - 1; ub_test_ctl_turn(); CHECK(seen_count(" life: alive") == 2);
 alive_clock += 1; ub_test_ctl_turn(); CHECK(seen_count(" life: alive") == 3 && seen_count(" life: alive gen 2 ACTIVE") == 1);
 /* a newer playback the controller has not adopted yet (its pass held): no line naming the old one's engine */
 ub_test_ctl_lock();
 running_v = 0; CHECK(ub_hook_session_end(0) == 0);
 ub_life_test_open_wait(30); CHECK(ub_hook_open("/mnt/usb/sub/sub.srt") == 3);   /* undecided: the controller is held */
 CHECK(view().gen == 3 && bd.gen == 2);
 alive_clock += 5 * UB_CTL_ALIVE_MS; alive_tick(); alive_clock += 5 * UB_CTL_ALIVE_MS; alive_tick();
 CHECK(seen_count(" life: alive") == 3);
 ub_test_ctl_unlock();
 ub_log_test_stall = 0; ub_test_ctl_now = 0;
}

/* ADM: the ending's admission report counts only when it was made before the wait's
 * deadline (its own time on the lifecycle's clock, life_ms), whenever the waiter reads it: made after the deadline and
 * read later is "not admitted", at the deadline too (life_left's rule); made before it and read after it is "admitted";
 * the same for a refusal; across the clock's wrap. Each case is a new ending number, read past its deadline (no wait). */
static uint32_t adm_clock;
static uint32_t adm_now(void) { return adm_clock; }
static uint32_t adm_e, adm_deadline; static int adm_published, adm_inside;
static uint32_t adm_gap_now(void) {
 if (!adm_inside && !pthread_mutex_trylock(&lfs.lock)) {   /* sampled outside life_lock: the controller reports now */
  pthread_mutex_unlock(&lfs.lock);
  adm_inside = 1; adm_clock = adm_deadline - 1u; ub_life_admitted(adm_e, 0); adm_inside = 0; adm_published = 1;
 }
 if (adm_inside) return adm_clock;
 adm_clock = adm_deadline; return adm_clock;   /* the deadline reached */
}
static void lt_adm(void) {
 setup(); ub_life_test_clock = adm_now; life.controller_started = 2;
 adm_clock = 1501; ub_life_admitted(1, 0); adm_clock = 1550; CHECK(life_wait_admitted(1, 1, 1500) == LIFE_FACTS_LATE);
 adm_clock = 2500; ub_life_admitted(2, 0); adm_clock = 2600; CHECK(life_wait_admitted(1, 2, 2500) == LIFE_FACTS_LATE);
 adm_clock = 3499; ub_life_admitted(3, 0); adm_clock = 3600; CHECK(life_wait_admitted(1, 3, 3500) == LIFE_FACTS_ADMITTED);
 adm_clock = 3900; CHECK(life_wait_admitted(1, 3, 4000) == LIFE_FACTS_ADMITTED);                      /* read in time */
 adm_clock = 4501; ub_life_admitted(4, 1); adm_clock = 4600; CHECK(life_wait_admitted(1, 4, 4500) == LIFE_FACTS_LATE);
 adm_clock = 5499; ub_life_admitted(5, 1); adm_clock = 5600; CHECK(life_wait_admitted(1, 5, 5500) == LIFE_FACTS_REFUSED);
 adm_clock = 0xfffffff0u; ub_life_admitted(6, 0); adm_clock = 0x20u; CHECK(life_wait_admitted(1, 6, 0x10u) == LIFE_FACTS_ADMITTED);
 adm_clock = 0x11u; ub_life_admitted(7, 0); adm_clock = 0x30u; CHECK(life_wait_admitted(1, 7, 0xfffffff0u + 0x20u) == LIFE_FACTS_LATE);
 /* the controller's report landing between the waiter's read of the reports and its expiry check: the clock seam
  * plays the controller whenever the waiter samples the clock outside life_lock (stamped one before the deadline,
  * then the deadline reached). The waiter must never answer "not admitted" for a report made in time: it samples
  * the clock in the same section as the reports, so the gap does not exist */
 adm_e = 8; adm_deadline = 9000; adm_clock = 8999; adm_published = 0; ub_life_test_clock = adm_gap_now;
 { uint32_t r = life_wait_admitted(1, 8, 9000); CHECK(adm_published ? r == LIFE_FACTS_ADMITTED : r == LIFE_FACTS_LATE); }
 ub_life_test_clock = 0;
}

/* ---- the process exit and the libufs gate (ufs_gate.h) ---------------------------------------------------- */
/* LX1 + G7a: SessionEnd(0) with a Helper file handle open whose close is inside libufs (held): the gate closed at
 * E1 (seen in the original, E2), the hook waits after E3 with no lock held, while the record is ENDING and before
 * its exit line, and returns only after the close returned; the USB line, then the exit line */
static struct gate g_close = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0, 0};
static uint32_t lx_h; static volatile int lx_closed, lx_closing_e2, lx_waits, lx_unlocked, lx_ending, lx_before_exit;
static pthread_t lx_t;
static int lx_open(const char *p, uint32_t a, uint32_t b, uint32_t *h) { (void)p; (void)a; (void)b; *h = 77; return 0; }
static int lx_close(uint32_t h) { CHECK(h == 77); gate_hold(&g_close); return 0; }
static void *lx_closer(void *p) {
 (void)p;
 while (!ub_bd_ufs_closing()) sched_yield();   /* the engine's close comes after the ending (ctl_settle) */
 CHECK(ub_bd_ufs_close(lx_h) == 0); __atomic_store_n(&lx_closed, 1, __ATOMIC_RELEASE);
 return 0;
}
static void lx_seam(int where) { if (where == 3) lx_closing_e2 = ub_bd_ufs_closing(); }
/* the gate's wait: it waits only while the close is in libufs; the checks, then the close let go and joined */
static void lx_sleep(uint32_t left) {
 (void)left;
 if (lx_waits++) return;
 gate_wait_at(&g_close);
 if (!pthread_mutex_trylock(&lfs.lock)) { lx_unlocked = 1; lx_ending = life.state == UB_LIFE_ENDING; pthread_mutex_unlock(&lfs.lock); }
 lx_before_exit = seen_at(" SessionEnd exit") < 0;
 CHECK(!lx_closed);
 gate_release(&g_close); CHECK(!pthread_join(lx_t, 0));
}
static void lx1(void) {
 int u, x;
 setup(); gate_reset(&g_close); seen_reset();
 lx_closed = lx_closing_e2 = lx_waits = lx_unlocked = lx_ending = lx_before_exit = 0;
 ub_bd_ufs_test_file.open = lx_open; ub_bd_ufs_test_file.close = lx_close; ub_bd_ufs_test_set_sleep(lx_sleep);
 CHECK(ub_bd_ufs_open("/mnt/usb/sub/film.sup", 0, 0, &lx_h) == 0 && !ub_bd_ufs_closing());
 ub_life_test_seam = lx_seam;
 CHECK(!pthread_create(&lx_t, 0, lx_closer, 0));
 CHECK(ub_hook_session_end(0) == 0);
 ub_life_test_seam = 0; ub_log_test_stall = 0;
 CHECK(lx_closing_e2 && lx_waits >= 1 && lx_closed && lx_unlocked && lx_ending && lx_before_exit);
 CHECK(view().state == UB_LIFE_IDLE);
 u = seen_at(" USB released at exit in "); x = seen_at(" SessionEnd exit in ");
 CHECK(u >= 0 && x > u && seen_count(" USB released at exit") == 1 && seen_count(" USB not released") == 0);
 CHECK(strstr(seen_lines[u].line, "(calls 0, files 0, dirs 0)") && seen_lines[u].state == UB_LIFE_ENDING && seen_ev_in_order());
}
/* LX2: SessionEnd(1) (no exit) leaves the gate open: the next playback's file calls are admitted */
static void lx2(void) {
 uint32_t h = 0;
 setup(); ub_bd_ufs_test_file.open = lx_open;
 CHECK(ub_hook_session_end(1) == 0 && !ub_bd_ufs_closing());
 CHECK(ub_bd_ufs_open("/mnt/usb/sub/film.sup", 0, 0, &h) == 0 && h == 77 && ub_bd_ufs_close(h) == 0);
}
/* G7d: a natural Open's probe that libufs refuses because the process exit closed the gate during it: the
 * refusal is no evidence about the file: no reason recorded, no re-probe, no start; the candidate ends with the
 * playback (ctl_settle) */
static void g7d_probe(const char *p) {
 uint32_t h = 0;
 probe_held(p);
 fe.probe_rc = ub_bd_ufs_open(p, 0, 0, &h) == UB_BD_UFS_EXITING ? -2 : 0;   /* the probe's open, as pgs_mode.h's */
}
static void g7d(void) {
 struct open_call o;
 setup(); gate_reset(&g_probe); fe.on_probe = g7d_probe; ub_bd_ufs_test_file.open = lx_open; seen_reset();
 ctl_thread_start();
 open_start(&o, "/mnt/usb/sub/sub.srt"); gate_wait_at(&g_probe);
 running_v = 0; CHECK(ub_hook_session_end(0) == 0 && ub_bd_ufs_closing());
 gate_release(&g_probe);
 CHECK(open_join(&o) == 3);
 CHECK(ctl_until(settled_now));
 ctl_thread_stop();
 ub_test_tick();   /* the io result published after the controller's last threaded pass is taken now */
 ub_log_test_stall = 0;
 CHECK(fe.probes == 1 && fe.probe_rc == -2 && fe.starts == 0 && !eng_now());
 CHECK(bd.refuse_why == 0 && seen_count("probing") == 0);
}

static const struct { const char *name; void (*fn)(void); } cases[] = {
 {"LT1", lt1}, {"LT1b", lt1b}, {"clock-session", lt_clock_session}, {"LT2", lt2}, {"LT3", lt3}, {"LT3b", lt3b}, {"LT4", lt4}, {"LT5", lt5}, {"LT6", lt6}, {"LT7", lt7}, {"LT8", lt8}, {"LT9", lt9},
 {"LT10", lt10}, {"LT11", lt11}, {"LT12", lt12}, {"LT13", lt13}, {"LT13b", lt13b}, {"LT7b", lt7b}, {"LT7c", lt7c}, {"LT14", lt14}, {"LT14b", lt14b}, {"LT14c", lt14c},
 {"LT26", lt26}, {"LT27", lt27}, {"LOG1", lt_log1}, {"LOG2", lt_log2}, {"T4", lt_t4}, {"ADM", lt_adm},
 {"LX1", lx1}, {"LX2", lx2}, {"G7d", g7d},
};
#define NCASES (sizeof cases / sizeof cases[0])
int main(int argc, char **argv) {
 unsigned order[2 * NCASES], i, seed = argc > 1 ? (unsigned)strtoul(argv[1], 0, 10) : (unsigned)time(0);
 char dir[] = "/tmp/ub820-lifecycle-XXXXXX";
 picker_world();
 CHECK(mkdtemp(dir));
 snprintf(play_path, sizeof play_path, "%s/play", dir); snprintf(lock_path, sizeof lock_path, "%s/lock", dir);
 /* LT25: every case twice, in a shuffled order (the seed printed for a rerun) */
 for (i = 0; i < 2 * NCASES; i++) order[i] = i % NCASES;
 srand(seed);
 for (i = 2 * NCASES - 1; i > 0; i--) { unsigned j = (unsigned)rand() % (i + 1), t = order[i]; order[i] = order[j]; order[j] = t; }
 for (i = 0; i < 2 * NCASES; i++) { current = cases[order[i]].name; if (getenv("LT_TRACE")) fprintf(stderr, "%s\n", current); cases[order[i]].fn(); }
 current = "end"; setup();
 printf("lifecycle_test passed: %u cases twice in a shuffled order (seed %u); LT1-LT14c (LT1b, LT3b, LT7b, LT7c), LT26, LT27, LOG1, LOG2, T4, ADM, LX1 (G7a), LX2, G7d over the fake stock "
        "(F1 SessionEnd's wait and nested Close, F3/F4 the Open thread and its mark)\n", (unsigned)NCASES, seed);
 return 0;
}
