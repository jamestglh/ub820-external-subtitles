/* The menu tests' subtitle link without a bus: sub_link.c is compiled into the test's translation unit
 * (menu_payload.h), so the test sets what bdplay's controller would publish (STATUS, the catalogue, the offer) in the
 * link's own state, sees every mutation and listing the page sends (the link's host-test seams), and gives each
 * ticket its outcome as the bus would report it. The real client over a real socket is the e2e test's
 * (tests/integration/dispsrv_bdplay_e2e). Include after menu_payload.h. */
#ifndef UB_TEST_SUB_LINK_FAKE_H
#define UB_TEST_SUB_LINK_FAKE_H
#include <assert.h>
#include <string.h>
static struct { uint16_t op; uint8_t body[UB_BUS_MUTATE_BODY_MAX]; uint16_t len; uint32_t key, ticket; } fl_last;
static uint32_t fl_tickets; static unsigned fl_sends, fl_lists;
static struct { int flat; char path[UB_SUB_LIST_PATH_MAX + 1u]; } fl_listing;
static int fl_refuse_send;   /* the bus refuses locally (queue full) */
/* the room's previews: the last ROOM_PREVIEW's body (its blob held until the next one or a stop, which the
 * fake answers as the bus would: DONE, so the link drops the older blob), the stops and the seq the last one named */
static struct { uint8_t body[UB_SUB_ROOM_PREVIEW_BYTES]; unsigned n, stops; uint32_t ticket, stop_seq; } fl_room;
static void fl_room_done(void) {
 struct ub_bus_outcome o; memset(&o, 0, sizeof o);
 if (!fl_room.ticket) return;
 o.ticket = fl_room.ticket; o.state = UB_BUS_M_DONE; tk_note(&o); fl_room.ticket = 0;
}
static int fl_send(uint16_t op, const void *body, uint16_t len, uint32_t key, uint32_t *ticket) {
 if (fl_refuse_send) return UB_BUS_E_CAPACITY;
 fl_last.op = op; memcpy(fl_last.body, body, len); fl_last.len = len; fl_last.key = key;
 *ticket = fl_last.ticket = ++fl_tickets; fl_sends++;
 if (op == UB_SUB_ROOM_PREVIEW && len == UB_SUB_ROOM_PREVIEW_BYTES) { fl_room_done(); memcpy(fl_room.body, body, len); fl_room.n++; fl_room.ticket = *ticket; }
 if (op == UB_SUB_ROOM_STOP && len == UB_SUB_ROOM_STOP_BYTES) { fl_room_done(); fl_room.stops++; fl_room.stop_seq = ub_bus_get32(body); }
 return 0;
}
static int fl_list(int flat, const char *path) { fl_listing.flat = flat; snprintf(fl_listing.path, sizeof fl_listing.path, "%s", path); fl_lists++; return 0; }
/* the link with no engine, its seams set; the live-edit owner (live_edit.c, a user of the link) without a record */
static void fl_reset(void) {
 sub_link_test_reset(); live_edit_test_reset(); memset(&fl_last, 0, sizeof fl_last); memset(&fl_listing, 0, sizeof fl_listing); memset(&fl_room, 0, sizeof fl_room);
 fl_tickets = 0; fl_sends = fl_lists = 0; fl_refuse_send = 0;
 sl_test_send = fl_send; sl_test_list = fl_list;
}
/* the link's own listing path (its checks) for a moment, the seams off and back */
static void fl_test_unseam(void) { sl_test_list = 0; }
static void fl_test_reseam(void) { sl_test_list = fl_list; }
/* an engine (server incarnation) up with a STATUS of playback gen */
static void fl_up(uint32_t gen) {
 sl.started = 1; sl.link = UB_BUS_LINK_READY; sl.up_seen = 1; sl.have_status = 1;
 if (!sl.server) sl.server = 1;
 sl.st.play_gen = gen;
}
static void fl_new_engine(uint32_t gen) { on_link(UB_BUS_LINK_READY, 0); fl_up(gen); }
static void fl_down(void) { sl.link = UB_BUS_LINK_DOWN; }
/* the same engine back after a drop (a resumed READY: the incarnation stays) */
static void fl_resumed(void) { on_link(UB_BUS_LINK_READY, 1); }
/* the link refused for good (another build, version or role: no retry in this process) */
static void fl_link_refused(void) { on_link(UB_BUS_LINK_REFUSED, 0); }
/* a STATUS body this reader refuses arrives (the link's own decode path: no status now, counted) */
static void fl_status_undecodable(void) { uint8_t b[UB_SUB_STATUS_BYTES]; memset(b, 0xff, sizeof b); on_topic(UB_SUB_T_STATUS, b, sizeof b); }
/* a decodable STATUS arrives again (the link's own decode path), as fl_status() holds it */
static void fl_status_arrives(void) { uint8_t b[UB_SUB_STATUS_BYTES]; ub_sub_status_put(b, &sl.st); on_topic(UB_SUB_T_STATUS, b, sizeof b); }
static struct ub_sub_status *fl_status(void) { return &sl.st; }
/* a ticket's outcome as the bus reports it */
static void fl_outcome(uint32_t ticket, uint8_t state, uint8_t outcome, int32_t result, int32_t detail, int32_t value) {
 struct ub_bus_outcome o; memset(&o, 0, sizeof o);
 o.ticket = ticket; o.state = state; o.outcome = outcome; o.result = result; o.detail = detail; o.value = value;
 tk_note(&o);
}
static void fl_done(uint32_t t) { fl_outcome(t, UB_BUS_M_DONE, 0, 0, 0, 0); }
/* DONE whose answer carries one int32 (EDIT_BEGIN: the value admitted with the edit), through the link's body path */
static void fl_done_val(uint32_t t, int32_t v) {
 struct ub_bus_outcome o; uint8_t b[4]; memset(&o, 0, sizeof o);
 ub_bus_put32(b, (uint32_t)v); o.ticket = t; o.state = UB_BUS_M_DONE; o.body = b; o.body_len = 4;
 tk_note(&o);
}
static void fl_refused(uint32_t t, int32_t result) { fl_outcome(t, UB_BUS_M_REFUSED, 0, result, 0, 0); }
static void fl_deferred(uint32_t t) { fl_outcome(t, UB_BUS_M_DEFERRED, 0, 0, 0, 0); }
static void fl_receipt(uint32_t t, uint8_t outcome, int32_t result, int32_t detail, int32_t value) { fl_outcome(t, UB_BUS_M_TERMINAL, outcome, result, detail, value); }
/* the last mutation, decoded */
static struct ub_sub_edit fl_edit(void) { struct ub_sub_edit e; assert(!ub_sub_edit_get(fl_last.body, fl_last.len, &e)); return e; }
static const char *fl_select_path(void) { static char p[UB_PATH_BYTES]; uint32_t g; assert(!ub_sub_select_get(fl_last.body, fl_last.len, &g, p)); return p; }
static uint32_t fl_gen(void) { return ub_bus_get32(fl_last.body); }
/* the listing asked is answered (its id) and its catalogue published complete: rev+1, the items given */
static uint32_t fl_list_ids;
static void fl_catalogue_kind(uint32_t kind, int32_t result, unsigned count, const struct ub_item *items, const char *dir, const char *message) {
 uint32_t id = ++fl_list_ids;
 if (sl.list_state == 1) { sl.list_id = id; sl.list_server = sl.server; sl.list_state = 2; }
 sl.cat.rev++; sl.cat.list_id = id; sl.cat.pending_id = 0; sl.cat.result = result; sl.cat.count = count;
 snprintf(sl.cat.dir, sizeof sl.cat.dir, "%s", dir); snprintf(sl.cat.message, sizeof sl.cat.message, "%s", message ? message : "");
 sl.have_cat = 1;
 if (count) memcpy(sl.items, items, sizeof *items * count);
 sl.cat.kind = kind; sl.kind = kind;
 sl.count = count; sl.have_rev = sl.cat.rev; memcpy(sl.dir, sl.cat.dir, sizeof sl.dir);
 list_track();
}
/* a folder's listing (CATALOGUE kind FOLDER); a flat list or a fallback names its kind (fl_catalogue_kind) */
static void fl_catalogue(int32_t result, unsigned count, const struct ub_item *items, const char *dir, const char *message) {
 fl_catalogue_kind(UB_LIST_FOLDER, result, count, items, dir, message);
}
/* the listing was superseded on the controller: it was answered (its id), then the controller published the
 * catalogue of another listing with none pending for this one (the link's own tracking decides) */
static void fl_listing_lost(void) {
 if (sl.list_state == 1) { sl.list_id = ++fl_list_ids; sl.list_server = sl.server; sl.list_state = 2; }
 sl.cat.rev++; sl.cat.list_id = ++fl_list_ids; sl.cat.pending_id = 0; sl.have_cat = 1;
 list_track();
}
#endif
