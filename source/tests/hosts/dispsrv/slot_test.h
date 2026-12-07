/* The menu tests (they include tests/hosts/dispsrv/menu_payload.h) and the modal slot: the overlay manager
 * (hosts/dispsrv/overlay_mgr.c, linked) runs as in apl_dispsrv; a remote key reaches it as
 * apl_mgr would send it, routed by hosts/mgr/key_route.h on the lease the manager published,
 * and handed to the manager as one keys.sock record. Each test job has its own /tmp, so the
 * bus directories are the real ones. Include after menu_payload.h. */
#ifndef UB_TEST_SLOT_H
#define UB_TEST_SLOT_H
#include <stdlib.h>
#include <sys/stat.h>
#include "hosts/mgr/key_route.h"
int gdk_input_add(int fd, int cond, void (*fn)(void *, int, int), void *data);
int gdk_input_add(int fd, int cond, void (*fn)(void *, int, int), void *data) { (void)fd; (void)cond; (void)fn; (void)data; return 1; }
void gdk_input_remove(int tag);
void gdk_input_remove(int tag) { (void)tag; }
void ub_ov_test_record(struct ub_ov *ov, const struct ub_key_event *e);
uint32_t ub_ov_test_now(void);
static struct ub_kr_hold slot_hold;
/* the slot running: the bus directories, the loop adapter, the manager's channel */
static void slot_start(void) {
 if (ovm.open) return;
 mkdir(UB_BUS_ROOT, 0700); mkdir(UB_BUS_RUN_DIR, 0700); chmod(UB_BUS_ROOT, 0700); chmod(UB_BUS_RUN_DIR, 0700);
 if (!m.timer) ensure_timer(); else ub_ov_tick(&ovm);
 if (!ovm.open) { printf("slot_test: the key channel did not open\n"); exit(2); }
}
/* One remote press: 1 when apl_mgr would have sent it to Helper (and it was delivered), 0 when
 * it would have taken its stock way. */
static int remote_key(unsigned int key) {
 struct ub_key_cl0 c; struct ub_kr_in in; struct ub_kr_plan p; struct ub_key_event e;
 slot_start();
 memset(&c, 0, sizeof c);
 in.key = key; in.press = 1; in.bypass = 0; in.now_ms = ub_ov_test_now(); in.cl0 = &c;
 in.cl0_rc = ub_key_cl0_read(&ovm.ch, &c);
 ub_kr_route(&in, &slot_hold, &p);
 if (!p.send) { ub_kr_settle(&slot_hold, &in, &p, p.if_sent); return 0; }
 e.magic = UB_KEY_EVENT_MAGIC; e.flags = p.flags; e.key = key; e.lease_gen = p.lease_gen;
 e.target_pid = p.target_pid; e.target_birth = p.target_birth;
 ub_ov_test_record(&ovm, &e);
 ub_kr_settle(&slot_hold, &in, &p, p.if_sent);
 return 1;
}
static void overlay_key(unsigned int key) { (void)remote_key(key); }
/* The open page ends as production ends it: the overlay through the slot (its closed() tears
 * it down), a page inside OPTIONS by itself. */
static void close_child(int restore) {
 if (m.overlay) { if (!ub_ov_close(&ovm, m.ov_gen, UB_OV_END_USER)) drop_page_widgets(); return; }   /* (a test's page state made by hand) */
 close_options_page(restore);
}
#endif
