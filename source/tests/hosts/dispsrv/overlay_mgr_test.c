/* The overlay manager (hosts/dispsrv/overlay_mgr.c) over the real key channel and the real
 * loop adapter on a level-triggered GDK model. An MGR channel in this process stands in for
 * apl_mgr (sends records, publishes CL1); an RO channel reads what CL0 shows. Fake clocks.
 * The cases: OV1-OV24 (T1-T18), RX1-RX13, AB1-AB3, SY1-SY4 (as slot transitions), RM1's
 * end list, and the execution model of overlay_mgr.c (the phase, key()'s action
 * matrix, atomic opened(), the one close point), one case per defect class proving it cannot
 * happen (CLASS-1 expiry, CLASS-2 callback re-entry, CLASS-5 OV16 seen by a reader). */
#include "tests/platform/bus/bus_test.h"
#include "platform/ui/ui_loop.h"
#include "tests/hosts/dispsrv/gdk_model.h"
#include <sys/file.h>
#include "hosts/mgr/key_route.h"
#include "platform/bus/setup.h"
static uint64_t t_ms = 1000000;
static uint32_t t_s = 1000;
static uint64_t t_step;   /* ms the clock moves at every read (0: still) */
static int ov_now_ms(uint64_t *ms) { *ms = t_ms; t_ms += t_step; return 0; }
static int ov_now_s(uint32_t *s) { *s = t_s; return 0; }
#define UB_OV_NOW ov_now_ms
#define UB_OV_NOW_S ov_now_s
#include "hosts/dispsrv/overlay_mgr.c"

/* ---- the host ---- */
static uint32_t h_focus, h_policy = UB_KEY_NETFLIX_HELPER | UB_KEY_INTERNET_SUBS | UB_KEY_EXTSUB_ENABLED;
static int h_options, h_shown, h_engine = 1, h_toggles, h_page_keys;
static struct ub_ov ov;
static struct ub_ui_loop loop;

/* windows: one record per kind; what each callback does is set per case. key() answers with
 * act_kind / act_end / succ (REPLACE). nest: what a callback tries: 1 open, 2 close own gen,
 * 3 tail, 5 a nested GTK loop, 6 close another gen, 7 opened() outlives its lease, 8 keys.sock's
 * watch, 10 key() outlives the lease (4 and 9 are not used) */
struct win { uint32_t kind, opened, closed, last_end, last_gen, keys, last_key, failed; int fail_open;
             uint32_t act_kind, act_end; const struct ub_ov_modal *succ;
             int nest; int nest_rc; uint32_t phase_seen; int busy_seen; };
static struct win W[UB_OV_KINDS];
static struct ub_ov_modal M[UB_OV_KINDS];
static int w_opened(void *self, uint32_t gen) {
 struct win *w = self; w->opened++; w->last_gen = gen; w->phase_seen = ov.phase; w->busy_seen = ub_ov_busy(&ov);
 if (w->nest == 1) w->nest_rc = (int)ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE);
 if (w->nest == 2) w->nest_rc = ub_ov_close(&ov, gen, UB_OV_END_USER);
 if (w->nest == 7) t_ms += 3001;   /* an opened() that outlives its lease */
 if (w->fail_open) w->failed++;    /* atomic: it cleans up itself; closed() must not follow */
 return w->fail_open;
}
static void w_closed(void *self, uint32_t gen, uint32_t end) {
 struct win *w = self; w->closed++; w->last_end = end; w->last_gen = gen; w->phase_seen = ov.phase; w->busy_seen = ub_ov_busy(&ov);
 if (w->nest == 1) w->nest_rc = (int)ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE);
 if (w->nest == 2) w->nest_rc = ub_ov_close(&ov, ov.gen, UB_OV_END_USER);
 if (w->nest == 8) w->nest_rc = installed(ov.ch.sock_fd);   /* keys.sock while the transition runs */
 if (w->nest == 11) t_ms += 3001;   /* the outgoing closed() uses up the successor's lease */   /* the incoming room's lease from the outgoing closed() */
 if (w->nest == 5) {   /* a nested GTK loop inside closed(): keys.sock must not spin */
  int i, before = callbacks[ov.ch.sock_fd]; for (i = 0; i < 5; i++) iterate();
  w->nest_rc = callbacks[ov.ch.sock_fd] - before;
 }
}
static void w_key(void *self, uint32_t gen, uint32_t key, struct ub_ov_action *act) {
 struct win *w = self; w->keys++; w->last_key = key; w->phase_seen = ov.phase; w->busy_seen = ub_ov_busy(&ov);
 CHECK(act->kind == UB_OV_ACT_KEEP && !act->next);
 if (w->nest == 1) w->nest_rc = (int)ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE);
 if (w->nest == 2) w->nest_rc = ub_ov_close(&ov, gen, UB_OV_END_USER);
 if (w->nest == 3) w->nest_rc = ub_ov_close_to_tail(&ov, gen);
 if (w->nest == 6) w->nest_rc = ub_ov_close(&ov, gen + 7, UB_OV_END_USER);   /* not its own gen */
 if (w->nest == 10) t_ms += 3001;   /* a key() that outlives the lease */
 if (w->succ) { act->kind = UB_OV_ACT_REPLACE; act->next = w->succ; }
 else if (w->act_kind) { act->kind = w->act_kind; act->end = w->act_end; }
}
static int h_modal_stall;
static const struct ub_ov_modal *h_modal(void *c, uint32_t kind) { (void)c; if (h_modal_stall) t_ms += 3001; return &M[kind]; }
static int h_options_shown(void *c) { (void)c; return h_options; }
static uint32_t h_page_focus(void *c) { (void)c; return h_focus; }
static int h_helper_shown(void *c) { (void)c; return h_shown; }
static int h_engine_live(void *c) { (void)c; return h_engine; }
static int h_policy_stall;
static uint32_t h_button_policy_stall(void *c) { (void)c; if (h_policy_stall) t_ms += 3001; return h_policy; }
static void h_tail_red(void *c) {
 (void)c; h_toggles++;
 /* a host callback may not change the slot */
 CHECK(!ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE) && !ub_ov_close(&ov, ov.gen, UB_OV_END_USER));
}
static void h_page_key(void *c, uint32_t key) { (void)c; (void)key; h_page_keys++; }
static const struct ub_ov_host host = {0, h_options_shown, h_page_focus, h_helper_shown, h_engine_live, h_button_policy_stall,
                                       h_modal, h_tail_red, h_page_key};

/* ---- apl_mgr's stand-in and a reader ---- */
static struct ub_key_channel mgr, ro;
static void send_rec(uint32_t flags, uint32_t key, uint32_t gen) {
 struct ub_key_event e;
 e.magic = UB_KEY_EVENT_MAGIC; e.flags = flags; e.key = key; e.lease_gen = gen;
 e.target_pid = ov.ch.lease->cl0.writer_pid; e.target_birth = ov.ch.lease->cl0.writer_birth;
 CHECK(ub_key_send(&mgr, &e) == 0);
}
static void pump(void) { int i; for (i = 0; i < 3; i++) iterate(); }
static void press(uint32_t key) { send_rec(UB_KEY_F_PRESS, key, ov.gen); pump(); }
static struct ub_key_cl0 cl0(void) { struct ub_key_cl0 c; memset(&c, 0, sizeof c); CHECK(ub_key_cl0_read(&ro, &c) == 0); return c; }
static void tick(uint32_t ms) { t_ms += ms; t_s += ms / 1000u; ub_ov_tick(&ov); }
static void reset_wins(void) {
 unsigned k;
 for (k = 1; k < UB_OV_KINDS; k++) {
  memset(&W[k], 0, sizeof W[k]); W[k].kind = k;
  M[k].kind = k; M[k].opened = w_opened; M[k].key = w_key; M[k].closed = w_closed; M[k].self = &W[k];
 }
}
static void to_none(void) {
 unsigned k;
 for (k = 1; k < UB_OV_KINDS; k++) W[k].nest = 0, W[k].succ = 0, W[k].fail_open = 0, W[k].act_kind = 0, W[k].act_end = 0;
 if (ov.state == UB_OV_S_MODAL) CHECK(ub_ov_close(&ov, ov.gen, UB_OV_END_USER) == 1);
 h_focus = 0; h_options = 0; h_shown = 0; h_engine = 1;
 tick(2000);   /* a tail ends, a page goes */
 CHECK(ov.state == UB_OV_S_NONE);
}

int main(void) {
 uint32_t g, p0;
 struct ub_key_cl0 c;
 bus_test_setup();
 reset_wins();
 CHECK(ub_ui_loop_start(&loop, 0, 0) == 0);
 ub_ov_init(&ov, &host, &loop);

 CASE("cold start: no bus directories yet: the channel stays shut (opens refused), retried once a second; engage's ub_bus_dirs_create() makes it openable");
 { CHECK(!rmdir(UB_BUS_ROOT "/blob") && !rmdir(UB_BUS_RUN_DIR) && !rmdir(UB_BUS_ROOT));
   ub_ov_tick(&ov); CHECK(!ov.open && ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE) == 0 && W[UB_OV_KIND_HELPER].opened == 0);
   tick(1001); CHECK(!ov.open);                                     /* still absent: refused again */
   CHECK(ub_bus_dirs_create() == 0);                                 /* engage's start (platform/bus/dirs.c) */
   { struct ub_key_channel probe;                                    /* what the manager's next retry needs */
     CHECK(ub_key_channel_open(&probe, UB_KEY_MODE_DISPSRV) == 0); ub_key_channel_close(&probe); }
   t_ms += 1000; }   /* due: the manager's own retry (with a blocker first, then without) is OV19 */
 CASE("OV19 the DISPSRV channel blocked by another holder: open refused, retried once a second, then T14");
 { int lock = open(UB_KEY_CL0_LOCK, O_CREAT | O_RDWR, 0600); CHECK(lock >= 0 && !flock(lock, LOCK_EX | LOCK_NB));
   ub_ov_tick(&ov); CHECK(!ov.open && ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE) == 0);
   close(lock);                                                     /* released */
   tick(500); CHECK(!ov.open);                                      /* not before the second */
   tick(501); CHECK(ov.open && installed(ov.ch.sock_fd) == 1); }
 CHECK(ub_key_channel_open(&mgr, UB_KEY_MODE_MGR) == 0 && ub_key_cl1_restart(&mgr) == 0);
 CHECK(ub_key_channel_open(&ro, UB_KEY_MODE_RO) == 0);
 CASE("T14 NONE with the button policy");
 c = cl0(); CHECK(c.state == 0 && c.button_policy == h_policy && c.lease_gen == 0);

 CASE("OV1 T1 open: one publication, then opened()");
 p0 = ov.publications;
 g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE);
 c = cl0();
 CHECK(g && ov.publications == p0 + 1 && W[UB_OV_KIND_HELPER].opened == 1 && c.state == UB_KEY_MODAL &&
       c.lease_gen == g && c.modal_kind == UB_OV_KIND_HELPER && c.overlay_until_ms == (uint32_t)t_ms + UB_OV_LEASE_MS);
 CASE("RX1 modal key with the current gen reaches key(); a stale gen does not");
 press(0x85); CHECK(W[UB_OV_KIND_HELPER].keys == 1 && W[UB_OV_KIND_HELPER].last_key == 0x85);
 send_rec(UB_KEY_F_PRESS, 0x86, g - 1); pump(); CHECK(W[UB_OV_KIND_HELPER].keys == 1);
 CASE("RX6 probes drained, never acted on; another target dropped");
 send_rec(UB_KEY_F_TAIL, UB_KR_RED, g); send_rec(0, 0x85, g); pump(); CHECK(W[UB_OV_KIND_HELPER].keys == 1 && h_toggles == 0);
 { struct ub_key_event e = {UB_KEY_EVENT_MAGIC, UB_KEY_F_PRESS, 0x85, g, 1, 2}; CHECK(ub_key_send(&mgr, &e) == 0); pump();
   CHECK(W[UB_OV_KIND_HELPER].keys == 1); }
 CASE("RX8 exact flags only");
 send_rec(UB_KEY_F_PRESS | UB_KEY_F_PAGE, 0x141, g); send_rec(UB_KEY_F_PRESS | UB_KEY_F_TAIL, 0x85, g);
 send_rec(UB_KEY_F_PRESS | UB_KEY_F_OPENER | UB_KEY_F_TAIL, UB_KR_NETFLIX, g); pump();
 CHECK(W[UB_OV_KIND_HELPER].keys == 1 && ov.state == UB_OV_S_MODAL && ov.gen == g && h_page_keys == 0);

 CASE("OV20 T16 the Helper overlay's OK on the Configurator: key() returns REPLACE(ROOM); one T2");
 W[UB_OV_KIND_HELPER].succ = &M[UB_OV_KIND_ROOM];
 p0 = ov.publications;
 press(0x82);
 CHECK(ov.state == UB_OV_S_MODAL && ov.kind == UB_OV_KIND_ROOM && ov.gen == g + 1 && ov.publications == p0 + 1);
 CHECK(W[UB_OV_KIND_HELPER].closed == 1 && W[UB_OV_KIND_HELPER].last_end == UB_OV_END_REPLACED && W[UB_OV_KIND_ROOM].opened == 1);
 W[UB_OV_KIND_HELPER].succ = 0;
 CASE("RX11 NETFLIX over ROOM: one T2 with REPLACED");
 g = ov.gen; p0 = ov.publications;
 send_rec(UB_KEY_F_PRESS | UB_KEY_F_OPENER, UB_KR_NETFLIX, 0); pump();
 CHECK(ov.kind == UB_OV_KIND_HELPER && ov.gen == g + 1 && ov.publications == p0 + 1);
 CHECK(W[UB_OV_KIND_ROOM].closed == 1 && W[UB_OV_KIND_ROOM].last_end == UB_OV_END_REPLACED);
 CASE("RX2 two NETFLIX presses routed under the pre-open gen: open, then close");
 to_none();
 send_rec(UB_KEY_F_PRESS | UB_KEY_F_OPENER, UB_KR_NETFLIX, 0); send_rec(UB_KEY_F_PRESS | UB_KEY_F_OPENER, UB_KR_NETFLIX, 0); pump();
 CHECK(ov.state == UB_OV_S_NONE && W[UB_OV_KIND_HELPER].closed >= 2);
 CASE("RX9 an opener while a Helper page is shown in OPTIONS (preview): ignored");
 h_shown = 1; send_rec(UB_KEY_F_PRESS | UB_KEY_F_OPENER, UB_KR_NETFLIX, 0); pump(); CHECK(ov.state == UB_OV_S_NONE); h_shown = 0;
 CASE("RX10 INTERNET with no engine over SYNC: one close with REPLACED, no picker");
 g = ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE); h_engine = 0; p0 = ov.publications;
 send_rec(UB_KEY_F_PRESS | UB_KEY_F_OPENER, UB_KR_INTERNET, 0); pump();
 CHECK(ov.state == UB_OV_S_NONE && ov.publications == p0 + 1 && W[UB_OV_KIND_SYNC].last_end == UB_OV_END_REPLACED && !W[UB_OV_KIND_PICKER].opened);
 CHECK(cl0().state == 0);
 h_engine = 1;
 CASE("SY1 Synchronization opened while the encoding question is up: replaced");
 to_none();
 g = ub_ov_open(&ov, &M[UB_OV_KIND_ENC_ASK], UB_OV_WAIT); CHECK(g);
 CHECK(ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE) == g + 1 && W[UB_OV_KIND_ENC_ASK].last_end == UB_OV_END_REPLACED);
 press(0x85); CHECK(W[UB_OV_KIND_SYNC].keys == 1);
 send_rec(UB_KEY_F_PRESS, 0x85, g); pump(); CHECK(W[UB_OV_KIND_ENC_ASK].keys == 0);   /* the question's late key */
 CASE("SY2-SY4 a stale close after a swap: no effect, no publication");
 p0 = ov.publications;
 CHECK(ub_ov_close(&ov, g, UB_OV_END_USER) == 0 && ov.state == UB_OV_S_MODAL && ov.gen == g + 1 && ov.publications == p0);
 CHECK(ub_ov_close_to_tail(&ov, g) == 0);
 CASE("OV3/T3/T4 WAIT: admitted only in NONE without OPTIONS");
 to_none();
 h_options = 1; CHECK(ub_ov_open(&ov, &M[UB_OV_KIND_ENC_ASK], UB_OV_WAIT) == 0); h_options = 0;
 g = ub_ov_open(&ov, &M[UB_OV_KIND_PICKER], UB_OV_REPLACE);
 CHECK(ub_ov_open(&ov, &M[UB_OV_KIND_ENC_ASK], UB_OV_WAIT) == 0);
 CASE("OV6/T6 picker to tail in one publication; RX3/RX4/RX7");
 p0 = ov.publications;
 CHECK(ub_ov_close_to_tail(&ov, g) == 1 && ov.publications == p0 + 1 && ov.state == UB_OV_S_TAIL && ov.gen == g);
 c = cl0(); CHECK(c.state == UB_KEY_TAIL && c.lease_gen == g && c.tail_until_ms == (uint32_t)t_ms + UB_OV_TAIL_MS && W[UB_OV_KIND_PICKER].last_end == UB_OV_END_TAIL);
 CHECK(ub_ov_open(&ov, &M[UB_OV_KIND_ENC_ASK], UB_OV_WAIT) == 0);                       /* the question waits for NONE */
 send_rec(UB_KEY_F_PRESS | UB_KEY_F_TAIL, UB_KR_RED, g); pump(); CHECK(h_toggles == 1);
 send_rec(UB_KEY_F_PRESS, UB_KR_RED, g); pump(); CHECK(h_toggles == 2);                  /* RX4: routed under the picker */
 send_rec(UB_KEY_F_PRESS, 0x85, g); pump(); CHECK(W[UB_OV_KIND_PICKER].keys == 0);       /* non-RED of the picker's gen */
 CASE("OV24 the tail is never renewed");
 p0 = ov.publications; tick(100); tick(100); tick(100); CHECK(ov.publications == p0);
 CASE("RX3 late tail RED after a new modal opened: dropped");
 { uint32_t tg = g; g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE);
   send_rec(UB_KEY_F_PRESS | UB_KEY_F_TAIL, UB_KR_RED, tg); pump(); CHECK(h_toggles == 2); }
 CASE("OV8/T8 the tail ends at its deadline");
 to_none(); g = ub_ov_open(&ov, &M[UB_OV_KIND_PICKER], UB_OV_REPLACE); CHECK(ub_ov_close_to_tail(&ov, g));
 tick(1499); CHECK(ov.state == UB_OV_S_TAIL); tick(2); CHECK(ov.state == UB_OV_S_NONE && cl0().state == 0);

 CASE("OV9/OV10 page focus: PAGE(kind, g+1), a new focus a new gen, focus lost NONE; RX5 late colour");
 h_focus = UB_OV_KIND_PICKER; tick(100); CHECK(ov.state == UB_OV_S_PAGE && cl0().state == UB_KEY_PAGE); g = ov.gen;
 send_rec(UB_KEY_F_PRESS | UB_KEY_F_PAGE, 0x142, g); pump(); CHECK(h_page_keys == 1);
 h_focus = UB_OV_KIND_HELPER; tick(100); CHECK(ov.gen == g + 1 && ov.kind == UB_OV_KIND_HELPER);
 send_rec(UB_KEY_F_PRESS | UB_KEY_F_PAGE, 0x142, g); pump(); CHECK(h_page_keys == 1);      /* late colour */
 CASE("an expired PAGE: a queued colour key dropped (socket before timer); the tick re-enters PAGE with a new gen");
 { uint32_t pg = ov.gen, k0;
   t_ms += 3001; k0 = (uint32_t)h_page_keys;
   send_rec(UB_KEY_F_PRESS | UB_KEY_F_PAGE, 0x142, pg); pump(); CHECK((uint32_t)h_page_keys == k0);
   tick(1); c = cl0(); CHECK(ov.state == UB_OV_S_PAGE && ov.gen == pg + 1 && c.page_until_ms == (uint32_t)t_ms + UB_OV_LEASE_MS);
   CASE("timer before socket: the re-entered PAGE drops the old gen's queued key");
   pg = ov.gen; t_ms += 3001; send_rec(UB_KEY_F_PRESS | UB_KEY_F_PAGE, 0x142, pg); tick(1); pump();
   CHECK((uint32_t)h_page_keys == k0 && ov.gen == pg + 1);
   send_rec(UB_KEY_F_PRESS | UB_KEY_F_PAGE, 0x142, ov.gen); pump(); CHECK((uint32_t)h_page_keys == k0 + 1); }
 CASE("OV5 a modal closed over a focused page: PAGE in the same publication");
 g = ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE); p0 = ov.publications;
 CHECK(ub_ov_close(&ov, g, UB_OV_END_USER) == 1 && ov.state == UB_OV_S_PAGE && ov.publications == p0 + 1 && cl0().state == UB_KEY_PAGE);
 h_focus = 0; tick(100); CHECK(ov.state == UB_OV_S_NONE);
 CASE("OV13 button policy change: one publication");
 p0 = ov.publications; h_policy = UB_KEY_NETFLIX_OFF; tick(100);
 CHECK(ov.publications == p0 + 1 && cl0().button_policy == UB_KEY_NETFLIX_OFF);
 h_policy = UB_KEY_NETFLIX_HELPER | UB_KEY_INTERNET_SUBS | UB_KEY_EXTSUB_ENABLED; tick(100);

 CASE("OV12/T12 renewal about once a second while MODAL");
 g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE); p0 = ov.publications;
 tick(500); CHECK(ov.publications == p0); tick(500); CHECK(ov.publications == p0 + 1);
 CASE("OV21/T11 lease lapsed (stall); a queued key dispatched before the timer: closed EXPIRED first, dropped");
 send_rec(UB_KEY_F_PRESS, 0x85, g); t_ms += 3001;
 { uint32_t k0 = W[UB_OV_KIND_HELPER].keys; pump();
   if (!(ov.state == UB_OV_S_NONE)) printf("  state %u kind %u gen %u/%u until %u now %u\n", ov.state, ov.kind, ov.gen, g, ov.lease_until, (uint32_t)t_ms);
   CHECK(ov.state == UB_OV_S_NONE && W[UB_OV_KIND_HELPER].last_end == UB_OV_END_EXPIRED && W[UB_OV_KIND_HELPER].keys == k0); }
 CASE("RX12 an opener after a lapse: T11 first, then the opener on NONE");
 g = ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE); t_ms += 3001;
 send_rec(UB_KEY_F_PRESS | UB_KEY_F_OPENER, UB_KR_NETFLIX, 0); pump();
 CHECK(W[UB_OV_KIND_SYNC].last_end == UB_OV_END_EXPIRED && ov.kind == UB_OV_KIND_HELPER && ov.state == UB_OV_S_MODAL);

 CASE("AB1 CL1 abort at the current gen: ABORT once, by the wake-up (and the tick finds nothing more)");
 to_none(); g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE);
 { struct ub_key_cl1 a; memset(&a, 0, sizeof a); a.abort_count = 1; a.target_pid = cl0().writer_pid; a.target_birth = cl0().writer_birth; a.target_lease_gen = g;
   CHECK(ub_key_cl1_publish(&mgr, &a) == 0); send_rec(UB_KEY_F_SYSTEM_ABORT, 0, g); pump();
   CHECK(ov.state == UB_OV_S_NONE && W[UB_OV_KIND_HELPER].last_end == UB_OV_END_ABORT);
   CASE("AB1 the same abort by the tick only (no wake-up)");
   g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE); a.abort_count = 2; a.target_lease_gen = g;
   CHECK(ub_key_cl1_publish(&mgr, &a) == 0); tick(100); CHECK(ov.state == UB_OV_S_NONE);
   CASE("AB2 an abort at an older gen after a swap: the new modal stays");
   g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE); a.abort_count = 3; a.target_lease_gen = g;
   CHECK(ub_key_cl1_publish(&mgr, &a) == 0);
   CHECK(ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE) == g + 1);
   send_rec(UB_KEY_F_SYSTEM_ABORT, 0, g); pump(); tick(100); CHECK(ov.state == UB_OV_S_MODAL && ov.kind == UB_OV_KIND_SYNC);
   CASE("AB3 aborts never act on PAGE or TAIL");
   to_none(); g = ub_ov_open(&ov, &M[UB_OV_KIND_PICKER], UB_OV_REPLACE); CHECK(ub_ov_close_to_tail(&ov, g));
   a.abort_count = 4; a.target_lease_gen = g; CHECK(ub_key_cl1_publish(&mgr, &a) == 0); send_rec(UB_KEY_F_SYSTEM_ABORT, 0, g); pump();
   CHECK(ov.state == UB_OV_S_TAIL); }

 CASE("EXEC opened() runs in OPENING: busy; it may not open or close; it may set its own room lease");
 to_none();
 { uint32_t so = W[UB_OV_KIND_SYNC].opened, r = ov.refused;
   W[UB_OV_KIND_HELPER].nest = 1; g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE);
   CHECK(g && W[UB_OV_KIND_HELPER].nest_rc == 0 && ov.kind == UB_OV_KIND_HELPER && W[UB_OV_KIND_SYNC].opened == so && ov.refused == r + 1);
   CHECK(W[UB_OV_KIND_HELPER].phase_seen == UB_OV_P_OPENING && W[UB_OV_KIND_HELPER].busy_seen == 1 && !ub_ov_busy(&ov)); }
 W[UB_OV_KIND_HELPER].nest = 2; to_none();
 g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE); CHECK(g && W[UB_OV_KIND_HELPER].nest_rc == 0 && ov.state == UB_OV_S_MODAL);
 CASE("EXEC key() runs in KEY: open, close (own or another gen) and tail all refused; nothing changes");
 { int n; for (n = 1; n <= 6; n++) {
    uint32_t r;
    if (n == 4 || n == 5) continue;
    W[UB_OV_KIND_HELPER].nest = n; W[UB_OV_KIND_HELPER].nest_rc = -1; r = ov.refused;
    press(0x85);
    CHECK(W[UB_OV_KIND_HELPER].nest_rc == 0 && ov.refused == r + 1 && ov.state == UB_OV_S_MODAL && ov.gen == g);
    CHECK(W[UB_OV_KIND_HELPER].phase_seen == UB_OV_P_KEY && W[UB_OV_KIND_HELPER].busy_seen == 1 && !ub_ov_busy(&ov)); } }
 W[UB_OV_KIND_HELPER].nest = 0;
 CASE("EXEC the action matrix: KEEP, CLOSE(USER), CLOSE(SELF), TAIL (picker; ignored elsewhere), REPLACE(next)");
 { uint32_t p1;
   p1 = ov.publications; press(0x85); CHECK(ov.state == UB_OV_S_MODAL && ov.gen == g && ov.publications == p1);   /* KEEP */
   W[UB_OV_KIND_HELPER].act_kind = UB_OV_ACT_CLOSE; W[UB_OV_KIND_HELPER].act_end = UB_OV_END_USER; p1 = ov.publications; press(0x85);
   CHECK(ov.state == UB_OV_S_NONE && W[UB_OV_KIND_HELPER].last_end == UB_OV_END_USER && W[UB_OV_KIND_HELPER].last_gen == g && ov.publications == p1 + 1 && !ub_ov_busy(&ov));
   g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE); W[UB_OV_KIND_HELPER].act_end = UB_OV_END_SELF; press(0x85);
   CHECK(ov.state == UB_OV_S_NONE && W[UB_OV_KIND_HELPER].last_end == UB_OV_END_SELF);
   g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE); W[UB_OV_KIND_HELPER].act_kind = UB_OV_ACT_TAIL; press(0x85);
   CHECK(ov.state == UB_OV_S_MODAL && ov.gen == g);                                          /* TAIL is the picker's */
   W[UB_OV_KIND_HELPER].act_kind = 0;
   g = ub_ov_open(&ov, &M[UB_OV_KIND_PICKER], UB_OV_REPLACE); W[UB_OV_KIND_PICKER].act_kind = UB_OV_ACT_TAIL; p1 = ov.publications; press(0x82);
   CHECK(ov.state == UB_OV_S_TAIL && ov.gen == g && W[UB_OV_KIND_PICKER].last_end == UB_OV_END_TAIL && ov.publications == p1 + 1);
   W[UB_OV_KIND_PICKER].act_kind = 0; to_none();
   g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE); W[UB_OV_KIND_HELPER].succ = &M[UB_OV_KIND_SYNC]; p1 = ov.publications; press(0x85);
   CHECK(ov.kind == UB_OV_KIND_SYNC && ov.gen == g + 1 && W[UB_OV_KIND_HELPER].last_end == UB_OV_END_REPLACED && ov.publications == p1 + 1);
   W[UB_OV_KIND_HELPER].succ = 0; }
 CASE("CLASS-1 key() outlives the lease: KEEP, CLOSE(SELF), TAIL and REPLACE all end EXPIRED (no tail, no successor)");
 { int n; for (n = 0; n < 4; n++) {
    uint32_t kind = n == 2 ? UB_OV_KIND_PICKER : UB_OV_KIND_HELPER, so = W[UB_OV_KIND_SYNC].opened;
    to_none(); g = ub_ov_open(&ov, &M[kind], UB_OV_REPLACE);
    W[kind].nest = 10; W[kind].act_kind = n == 1 ? UB_OV_ACT_CLOSE : n == 2 ? UB_OV_ACT_TAIL : 0; W[kind].act_end = UB_OV_END_SELF;
    W[kind].succ = n == 3 ? &M[UB_OV_KIND_SYNC] : 0;
    press(0x85);
    CHECK(ov.state == UB_OV_S_NONE && W[kind].last_end == UB_OV_END_EXPIRED && W[kind].last_gen == g && W[UB_OV_KIND_SYNC].opened == so && cl0().state == 0);
    W[kind].nest = 0; W[kind].act_kind = 0; W[kind].succ = 0; } }
 CASE("CLASS-1 an ordinary close after the lapse ends EXPIRED (the requested SELF is not kept)");
 to_none(); g = ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE); t_ms += 3001;
 CHECK(ub_ov_close(&ov, g, UB_OV_END_SELF) == 1 && W[UB_OV_KIND_SYNC].last_end == UB_OV_END_EXPIRED && ov.state == UB_OV_S_NONE);
 CASE("CLASS-1 a refresh whose host callback crosses the deadline: EXPIRED, the lease not renewed");
 to_none(); g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE);
 { uint32_t until = cl0().overlay_until_ms;
   h_policy_stall = 1; h_policy ^= UB_KEY_NETFLIX_OFF; ub_ov_refresh(&ov); h_policy_stall = 0;
   c = cl0();
   CHECK(ov.state == UB_OV_S_NONE && W[UB_OV_KIND_HELPER].last_end == UB_OV_END_EXPIRED && c.state == 0 && c.overlay_until_ms != until + 3001u);
   h_policy ^= UB_KEY_NETFLIX_OFF; tick(100); }
 CASE("CLASS-1 a policy republication never extends a live lease");
 g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE);
 { uint32_t until = cl0().overlay_until_ms; t_ms += 500;
   h_policy ^= UB_KEY_NETFLIX_OFF; ub_ov_refresh(&ov); c = cl0();
   CHECK(c.state == UB_KEY_MODAL && c.button_policy == h_policy && c.overlay_until_ms == until && ov.lease_until == until);
   h_policy ^= UB_KEY_NETFLIX_OFF; ub_ov_refresh(&ov); }
 CASE("CLASS-1 a gen-bound NETFLIX whose host callback crosses the deadline: EXPIRED, then dropped (no opener)");
 to_none(); g = ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE);
 { uint32_t ho = W[UB_OV_KIND_HELPER].opened;
   h_modal_stall = 1; send_rec(UB_KEY_F_PRESS, UB_KR_NETFLIX, g); pump(); h_modal_stall = 0;
   CHECK(ov.state == UB_OV_S_NONE && W[UB_OV_KIND_SYNC].last_end == UB_OV_END_EXPIRED && W[UB_OV_KIND_HELPER].opened == ho); }
 CASE("the lease lapses between a REPLACE key's check and the admission (the clock moves 1 ms a read): EXPIRED, no successor");
 to_none(); g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE);
 { uint32_t so = W[UB_OV_KIND_SYNC].opened;
   W[UB_OV_KIND_HELPER].succ = &M[UB_OV_KIND_SYNC];
   t_ms = ov.lease_until - 2u; t_step = 1; press(0x85); t_step = 0; W[UB_OV_KIND_HELPER].succ = 0;
   CHECK(ov.state == UB_OV_S_NONE && W[UB_OV_KIND_HELPER].last_end == UB_OV_END_EXPIRED && W[UB_OV_KIND_SYNC].opened == so);
   CASE("a gen-bound NETFLIX whose lease lapses at admission: dropped; an opener NETFLIX opens");
   g = ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE);
   { uint32_t ho = W[UB_OV_KIND_HELPER].opened;
     t_ms = ov.lease_until - 2u; t_step = 1; send_rec(UB_KEY_F_PRESS, UB_KR_NETFLIX, g); pump(); t_step = 0;
     CHECK(ov.state == UB_OV_S_NONE && W[UB_OV_KIND_SYNC].last_end == UB_OV_END_EXPIRED && W[UB_OV_KIND_HELPER].opened == ho);
     send_rec(UB_KEY_F_PRESS | UB_KEY_F_OPENER, UB_KR_NETFLIX, 0); pump();
     CHECK(ov.state == UB_OV_S_MODAL && ov.kind == UB_OV_KIND_HELPER && W[UB_OV_KIND_HELPER].opened == ho + 1); } }
 CASE("CLASS-1 a live replacement whose outgoing closed() uses up the new lease: the successor is never built");
 to_none(); W[UB_OV_KIND_SYNC].nest = 11; g = ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE);
 { uint32_t ho = W[UB_OV_KIND_HELPER].opened, hc = W[UB_OV_KIND_HELPER].closed;
   CHECK(ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE) == 0);
   CHECK(W[UB_OV_KIND_SYNC].last_end == UB_OV_END_REPLACED && W[UB_OV_KIND_HELPER].opened == ho && W[UB_OV_KIND_HELPER].closed == hc &&
         ov.state == UB_OV_S_NONE && cl0().state == 0); }
 W[UB_OV_KIND_SYNC].nest = 0;
 CASE("EXEC closed() runs in CLOSING: may not open or close");
 to_none();
 W[UB_OV_KIND_SYNC].nest = 1; g = ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE);
 CHECK(ub_ov_close(&ov, g, UB_OV_END_USER) == 1 && W[UB_OV_KIND_SYNC].nest_rc == 0 && ov.state == UB_OV_S_NONE);
 CHECK(W[UB_OV_KIND_SYNC].phase_seen == UB_OV_P_CLOSING && W[UB_OV_KIND_SYNC].busy_seen == 1);
 W[UB_OV_KIND_SYNC].nest = 2; g = ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE);
 CHECK(ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE) && W[UB_OV_KIND_SYNC].nest_rc == 0 && ov.kind == UB_OV_KIND_HELPER);
 CASE("EXEC host callbacks run in HOST: may not change the slot (tail_red tries)");
 to_none(); g = ub_ov_open(&ov, &M[UB_OV_KIND_PICKER], UB_OV_REPLACE); CHECK(ub_ov_close_to_tail(&ov, g));
 { uint32_t r = ov.refused; send_rec(UB_KEY_F_PRESS | UB_KEY_F_TAIL, UB_KR_RED, g); pump(); CHECK(ov.refused >= r + 2 && ov.state == UB_OV_S_TAIL); }
 CASE("OV23 a nested GTK loop inside closed() with a key queued: keys.sock masked, no spin, the key after");
 to_none(); W[UB_OV_KIND_SYNC].nest = 5; g = ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE);
 { int rem = removes[ov.ch.sock_fd], add = adds[ov.ch.sock_fd];
   send_rec(UB_KEY_F_PRESS | UB_KEY_F_OPENER, UB_KR_NETFLIX, 0);             /* queued, unread */
   CHECK(ub_ov_close(&ov, g, UB_OV_END_USER) == 1);
   CHECK(W[UB_OV_KIND_SYNC].nest_rc == 0 && removes[ov.ch.sock_fd] == rem + 1 && adds[ov.ch.sock_fd] == add + 1);
   pump(); CHECK(ov.state == UB_OV_S_MODAL && ov.kind == UB_OV_KIND_HELPER); }          /* handled after the transition */
 W[UB_OV_KIND_SYNC].nest = 0;
 CASE("OV22/T17 opened() fails: atomic; back to the base state in a second publication, no closed(), open returns 0");
 to_none(); W[UB_OV_KIND_ROOM].fail_open = 1; p0 = ov.publications;
 { uint32_t cl = W[UB_OV_KIND_ROOM].closed, f = W[UB_OV_KIND_ROOM].failed;
   CHECK(ub_ov_open(&ov, &M[UB_OV_KIND_ROOM], UB_OV_REPLACE) == 0);
   CHECK(ov.state == UB_OV_S_NONE && W[UB_OV_KIND_ROOM].closed == cl && W[UB_OV_KIND_ROOM].failed == f + 1 && ov.publications == p0 + 2 && cl0().state == 0);
   CHECK(!ub_ov_busy(&ov)); }
 CASE("OV22 the same over a live modal: the old one ends REPLACED, the failed one leaves NONE");
 g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE);
 { uint32_t cl = W[UB_OV_KIND_ROOM].closed;
   CHECK(ub_ov_open(&ov, &M[UB_OV_KIND_ROOM], UB_OV_REPLACE) == 0 && W[UB_OV_KIND_HELPER].last_end == UB_OV_END_REPLACED &&
         W[UB_OV_KIND_ROOM].closed == cl && ov.state == UB_OV_S_NONE); }
 W[UB_OV_KIND_ROOM].fail_open = 0; W[UB_OV_KIND_ROOM].nest = 0;
 CASE("RX13 a full receive queue at one wakeup: all drained in that callback");
 to_none(); g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE);
 { int i, n = 0, presses = 0, k0 = (int)W[UB_OV_KIND_HELPER].keys, before = callbacks[ov.ch.sock_fd];
   for (i = 0; i < 64; i++) {   /* until the kernel's queue is full (max_dgram_qlen, 10 by default) */
    struct ub_key_event e = {UB_KEY_EVENT_MAGIC, (i & 1) ? UB_KEY_F_PRESS : UB_KEY_F_TAIL, 0x85, g,
                             ov.ch.lease->cl0.writer_pid, ov.ch.lease->cl0.writer_birth};
    if (ub_key_send(&mgr, &e)) break;
    n++; presses += i & 1;
   }
   iterate(); CHECK(n >= 10 && (int)W[UB_OV_KIND_HELPER].keys == k0 + presses && callbacks[ov.ch.sock_fd] == before + 1); }

 CASE("MAJOR-1 an expired modal is never revived or relabelled");
 to_none(); g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE); t_ms += 3001;
 h_policy ^= UB_KEY_NETFLIX_OFF; ub_ov_refresh(&ov);                       /* a policy change after the lapse */
 CHECK(ov.state == UB_OV_S_NONE && W[UB_OV_KIND_HELPER].last_end == UB_OV_END_EXPIRED && cl0().state == 0);
 h_policy ^= UB_KEY_NETFLIX_OFF; tick(100);
 g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE); t_ms += 3001;
 CHECK(ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE) && W[UB_OV_KIND_HELPER].last_end == UB_OV_END_EXPIRED);   /* not REPLACED */
 to_none(); g = ub_ov_open(&ov, &M[UB_OV_KIND_PICKER], UB_OV_REPLACE); t_ms += 3001;
 CHECK(ub_ov_close_to_tail(&ov, g) == 1 && ov.state == UB_OV_S_NONE && W[UB_OV_KIND_PICKER].last_end == UB_OV_END_EXPIRED);
 W[UB_OV_KIND_ROOM].nest = 7;
 CHECK(ub_ov_open(&ov, &M[UB_OV_KIND_ROOM], UB_OV_REPLACE) == 0 && W[UB_OV_KIND_ROOM].last_end == UB_OV_END_EXPIRED && ov.state == UB_OV_S_NONE);
 W[UB_OV_KIND_ROOM].nest = 0;
 CASE("row 1 a wake-up on a lapsed modal: EXPIRED, as the timer would");
 g = ub_ov_open(&ov, &M[UB_OV_KIND_HELPER], UB_OV_REPLACE);
 { struct ub_key_cl1 a2; memset(&a2, 0, sizeof a2); CHECK(ub_key_cl1_read(&mgr, &a2) == 0 || 1);
   a2.abort_count = 9; a2.target_pid = cl0().writer_pid; a2.target_birth = cl0().writer_birth; a2.target_lease_gen = g;
   CHECK(ub_key_cl1_publish(&mgr, &a2) == 0); t_ms += 3001; send_rec(UB_KEY_F_SYSTEM_ABORT, 0, g); pump();
   CHECK(ov.state == UB_OV_S_NONE && W[UB_OV_KIND_HELPER].last_end == UB_OV_END_EXPIRED); }
 CASE("MINOR-1 a socket-driven T2 with a record queued behind: keys.sock removed during the transition");
 to_none(); g = ub_ov_open(&ov, &M[UB_OV_KIND_SYNC], UB_OV_REPLACE); W[UB_OV_KIND_SYNC].nest = 8; W[UB_OV_KIND_SYNC].nest_rc = -1;
 { uint32_t k0 = W[UB_OV_KIND_SYNC].keys;
   send_rec(UB_KEY_F_PRESS | UB_KEY_F_OPENER, UB_KR_NETFLIX, 0); send_rec(UB_KEY_F_PRESS, 0x85, g); iterate();
   CHECK(W[UB_OV_KIND_SYNC].nest_rc == 0 && ov.kind == UB_OV_KIND_HELPER && W[UB_OV_KIND_SYNC].keys == k0 && installed(ov.ch.sock_fd) == 1); }
 W[UB_OV_KIND_SYNC].nest = 0;

 CASE("OV16 T6 seen by a reader process: never NONE right after MODAL(PICKER)");
 to_none();
 { int pfd[2], ack[2]; pid_t child; CHECK(!pipe(pfd) && !pipe(ack));
   fflush(stdout); child = fork();
   if (!child) {
    struct ub_key_channel r; struct ub_key_cl0 s; uint32_t last_state = 0, last_kind = 0, last_seq = 0, bad = 0, seen_tail = 0, seen_modal = 0, modal_seq = 0; char go;
    close(pfd[1]); close(ack[0]);
    if (ub_key_channel_open(&r, UB_KEY_MODE_RO)) _exit(3);
    fcntl(pfd[0], F_SETFL, O_NONBLOCK);
    if (write(ack[1], "r", 1) != 1) _exit(4);
    for (;;) {
     if (read(pfd[0], &go, 1) == 0) break;
     if (ub_key_cl0_read(&r, &s)) continue;
     if (s.seq != last_seq) {
      /* the publication right after MODAL(PICKER) (seq + 2) is never NONE; a skipped one proves nothing */
      if (last_state == UB_KEY_MODAL && last_kind == UB_OV_KIND_PICKER && s.seq == last_seq + 2 && s.state == 0) bad++;
      if (s.state == UB_KEY_MODAL && s.modal_kind == UB_OV_KIND_PICKER) { seen_modal++; modal_seq = s.seq; if (write(ack[1], "m", 1) != 1) _exit(4); }
      if (s.state == UB_KEY_TAIL) {
       seen_tail++;
       if (s.seq != modal_seq + 2) bad++;   /* TAIL is the very next publication after the acknowledged MODAL: no NONE between */
       if (write(ack[1], "t", 1) != 1) _exit(4);
      }
      last_state = s.state; last_kind = s.modal_kind; last_seq = s.seq;
     }
    }
    _exit(bad ? 1 : seen_tail && seen_modal ? 0 : 2);
   }
   close(pfd[0]); close(ack[1]);
   { char c; CHECK(read(ack[0], &c, 1) == 1 && c == 'r'); }                     /* the reader runs */
   { int i; for (i = 0; i < 50; i++) { char c; g = ub_ov_open(&ov, &M[UB_OV_KIND_PICKER], UB_OV_REPLACE);
       CHECK(read(ack[0], &c, 1) == 1 && c == 'm');                              /* it saw this MODAL ... */
       ub_ov_close_to_tail(&ov, g);
       CHECK(read(ack[0], &c, 1) == 1 && c == 't');                              /* ... and then this TAIL */
       tick(1600); } }
   close(pfd[1]);
   { int rc = bus_wait(child); CHECK(rc == 0); } close(ack[0]); }

 ub_ov_shutdown(&ov);
 ub_key_channel_close(&mgr); ub_key_channel_close(&ro);
 return bus_test_end("overlay_mgr_test", "OV1-OV24, RX1-RX13, AB1-AB3, SY1-SY4, the phases and actions, CLASS-1/5");
}
