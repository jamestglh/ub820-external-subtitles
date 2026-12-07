/* apl_dispsrv's one link to the subtitle engine: the bdplay.sock client and the encoding views' core (sub_link.h,
 * links.h; the live edit's owner is live_edit.c, a user of this link). With Helper's modules, on the GTK main thread only; the bus is pulled (ui_bus.c hands every event here)
 * and nothing here blocks: a listing is a query answered at once, its catalogue a topic and its pages queries; a
 * mutation is a ticket whose state its user reads on its own tick. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "features/subtitles/ui/sub_link.h"
#include "features/subtitles/ui/links.h"
#include "platform/ui/ui_bus.h"
#include "platform/bus/bus.h"
#include "platform/bus/blob.h"
#include "platform/bus/sys.h"
#include "platform/bus/ops.h"
#include "platform/log/log.h"

#define SL_TICKETS 16u
_Static_assert((int)UB_ENC_OUT_APPLIED == (int)UB_BUS_O_APPLIED && (int)UB_ENC_OUT_REFUSED == (int)UB_BUS_O_REFUSED && (int)UB_ENC_OUT_STALE == (int)UB_BUS_O_STALE,
               "the encoding link's outcomes are the bus's");
#define SL_GIVE_UP_MS 5000u            /* an op not admitted by then is given up */
#define SL_ROOM_PV 8u                  /* previews whose ticket is not final yet (their blobs held) */
#define SL_ROOM_KEY 0x524f4f4du        /* ROOM_PREVIEW's coalescing key: a queued older picture is replaced */
static struct {
 struct ub_bus_client c; struct ub_ui_bus bus; int started,attached;
 uint32_t link,server,up_seen;        /* the link's state; the server incarnation's number; it was up once */
 int have_status; struct ub_sub_status st;
 uint32_t status_bad, status_bad_server;   /* STATUS bodies that did not decode; the engine whose first one was logged */
 int have_cat; struct ub_sub_cat cat;  /* the latest CATALOGUE topic */
 /* the complete catalogue: the revision whose items were all read, its items */
 uint32_t have_rev,count,kind; char dir[UB_PATH_BYTES]; struct ub_item items[UB_MAX_ITEMS];   /* kind: the CATALOGUE's, with its items */
 /* the page walk in flight: its query, the engine incarnation it was asked of, the revision it reads, the items so far */
 uint32_t walk_ticket,walk_server,walk_rev,walk_n; struct ub_item walk[UB_MAX_ITEMS];
 /* the latest listing asked: its query, its id (the controller's), the incarnation it is of; its end to report */
 uint32_t list_ticket,list_id,list_server; int list_state;   /* 0 none, 1 asked, 2 listing, 3 done, 4 lost */
 struct { int want,flat; char path[UB_SUB_LIST_PATH_MAX + 1u]; } list_next;
 int have_offer; uint32_t offer_gen; struct ub_enc_choice offer;
 struct { uint32_t ticket; uint8_t used; struct sub_ticket t; } tk[SL_TICKETS];
 /* the room's preview: the seq of the last one sent and whether the room is open at the engine; each sent
  * preview's ticket with the blob it names, dropped once the ticket is final; ROOM_ENGINE and ROOM_SHOWN of this
  * incarnation; the READYs so far (a preview is sent again after one: the engine may not have it) */
 uint32_t room_seq, room_open, connections;
 struct { uint32_t ticket; struct ub_bus_blob_ref ref; uint8_t used; } pv[SL_ROOM_PV];
 /* the latest preview's ticket (a final state other than DONE or COALESCED: the room sends its picture again) and the
  * Stop owed to the engine since the room closed: its seq, the engine incarnation it is owed to, its ticket while
  * out; kept through a refused send, a lost or abandoned ticket and a reconnect to the same engine, until DONE */
 uint32_t pv_last, room_resend, stop_want, stop_seq, stop_server, stop_ticket;
 int have_room_engine, have_room_shown; struct ub_sub_room_engine room_engine; struct ub_sub_room_shown room_shown;
} sl;
static uint64_t sl_now(void *ctx) { (void)ctx; return ub_bus_mono_ms(); }
#ifdef UB_HOST_TEST
/* the menu tests' link without a bus (tests/hosts/dispsrv/sub_link_fake.h): a mutation, a listing and a page go there */
static int (*sl_test_send)(uint16_t op, const void *body, uint16_t len, uint32_t key, uint32_t *ticket);
static int (*sl_test_list)(int flat, const char *path);
static int (*sl_test_page)(uint32_t cursor, uint32_t rev, uint32_t *ticket);
#endif
static void sl_zero(void *p, size_t n) { memset(p, 0, n); }

/* ---- tickets ---- */
static int tk_find(uint32_t ticket) {
 for (unsigned i = 0; i < SL_TICKETS; i++) if (sl.tk[i].used && sl.tk[i].ticket == ticket) return (int)i;
 return -1;
}
/* a preview's ticket at a final state (anything but QUEUED, SENT, UNKNOWN): its blob is dropped */
static void pv_note(const struct ub_bus_outcome *o) {
 if (o->state == UB_BUS_M_QUEUED || o->state == UB_BUS_M_SENT || o->state == UB_BUS_M_UNKNOWN) return;
 if (o->ticket == sl.stop_ticket) { sl.stop_ticket = 0; if (o->state == UB_BUS_M_DONE) sl.stop_want = 0; }   /* else sent again */
 if (o->ticket == sl.pv_last) {
  sl.pv_last = 0;
  if (sl.room_open && o->state != UB_BUS_M_DONE && o->state != UB_BUS_M_COALESCED) sl.room_resend = 1;   /* not shown: again */
 }
 for (unsigned i = 0; i < SL_ROOM_PV; i++)
  if (sl.pv[i].used && sl.pv[i].ticket == o->ticket) {
   if (!ub_bus_blob_none(&sl.pv[i].ref)) ub_bus_blob_drop(&sl.pv[i].ref);
   sl.pv[i].used = 0;
  }
}
static void tk_note(const struct ub_bus_outcome *o) {
 int i = tk_find(o->ticket);
 pv_note(o);
 if (i < 0) return;   /* released: its user no longer asks */
 sl.tk[i].t.state = o->state;
 if (o->state == UB_BUS_M_TERMINAL) sl.tk[i].t.outcome = o->outcome;
 if (o->state != UB_BUS_M_QUEUED && o->state != UB_BUS_M_SENT) { sl.tk[i].t.result = o->result; sl.tk[i].t.detail = o->detail; sl.tk[i].t.value = o->value; }
 /* a DONE whose answer carries one int32 (EDIT_BEGIN: the value admitted with the edit) keeps it as the value */
 if (o->state == UB_BUS_M_DONE && o->body_len == 4u && o->body) sl.tk[i].t.value = (int32_t)ub_bus_get32(o->body);
}
static int tk_open(uint8_t state) { return state == UB_BUS_M_QUEUED || state == UB_BUS_M_SENT || state == UB_BUS_M_DEFERRED || state == UB_BUS_M_UNKNOWN; }

/* ---- the catalogue: its pages, then our listing's end ---- */
static void walk_page(uint32_t cursor, uint32_t rev) {
 uint8_t b[8]; uint32_t t = 0; int rc;
 ub_bus_put32(b, cursor); ub_bus_put32(b + 4, rev);
 rc =
#ifdef UB_HOST_TEST
  sl_test_page ? sl_test_page(cursor, rev, &t) :
#endif
  ub_bus_query(&sl.c, UB_SUB_Q_LIST, b, sizeof b, &t);
 if (!rc) { sl.walk_ticket = t; sl.walk_server = sl.server; }
}
/* a catalogue newer than the one read: its pages, once no listing query of the op runs (one walk per op) */
static void walk_kick(void) {
 if (sl.walk_ticket || sl.list_ticket || !sl.have_cat || sl.cat.rev == sl.have_rev || sl.link != UB_BUS_LINK_READY) return;
 sl.walk_n = 0; sl.walk_rev = sl.cat.rev;
 walk_page(0, sl.walk_rev);
}
static void list_track(void) {
 if (sl.list_state != 2 || !sl.have_cat) return;
 if (sl.cat.list_id == sl.list_id) { if (sl.cat.rev == sl.have_rev) sl.list_state = 3; }
 else if (sl.cat.pending_id != sl.list_id) sl.list_state = 4;   /* another listing took its place */
}
static void list_send(int flat, const char *path) {
 struct ub_sub_list q; uint8_t b[UB_SUB_LIST_MAX]; uint16_t n; uint32_t t = 0;
 sl_zero(&q, sizeof q);
 for (unsigned i = 0; i < UB_SUB_LIST_PATH_MAX && path[i]; i++) q.path[i] = path[i];
 n = ub_sub_list_put(b, &q);
 if (!n || ub_bus_query(&sl.c, flat ? UB_SUB_Q_LIST_FLAT : UB_SUB_Q_LIST, b, n, &t)) { sl.list_state = 4; return; }
 sl.list_ticket = t; sl.list_state = 1; sl.list_id = 0;
}
static void walk_answer(int32_t result, uint8_t restarted, const uint8_t *body, uint16_t len) {
 uint32_t rev, next, n, bytes, at = UB_SUB_PAGE_HDR;
 sl.walk_ticket = 0;
 /* asked of an earlier engine: the client asked it again of this one at the old walk's cursor, so its page is not a
  * start of this engine's walk (whatever its revision number); walked again from the topic */
 if (sl.walk_server != sl.server) { sl.walk_n = 0; return; }
 if (result != UB_BUS_OK || len < UB_SUB_PAGE_HDR) return;   /* walked again from the topic */
 rev = ub_bus_get32(body); next = ub_bus_get32(body + 4); n = ub_bus_get16(body + 8); bytes = ub_bus_get16(body + 10);
 if (restarted || !sl.walk_n) { sl.walk_n = 0; sl.walk_rev = rev; }   /* the bus walked again from 0: another revision */
 if (rev != sl.walk_rev || bytes != len - UB_SUB_PAGE_HDR) { sl.walk_n = 0; return; }
 for (uint32_t i = 0; i < n; i++) {
  unsigned used;
  if (sl.walk_n >= UB_MAX_ITEMS) return;   /* more than a catalogue holds: malformed, dropped */
  used = ub_sub_item_get(body + at, len - at, &sl.walk[sl.walk_n]);
  if (!used) { sl.walk_n = 0; return; }
  at += used; sl.walk_n++;
 }
 if (at != len) { sl.walk_n = 0; return; }   /* bytes past the items it names: malformed, dropped */
 if (next) {
  if (sl.list_next.want) { sl.walk_n = 0; return; }   /* a listing asked meanwhile goes first; the walk starts again after it */
  walk_page(next, sl.walk_rev); return;
 }
 if (sl.have_cat && sl.cat.rev == sl.walk_rev) {   /* complete, and still the catalogue the topic names */
  memcpy(sl.items, sl.walk, sizeof sl.walk[0] * sl.walk_n);
  sl.count = sl.walk_n; sl.have_rev = sl.walk_rev; sl.kind = sl.cat.kind;
  memcpy(sl.dir, sl.cat.dir, sizeof sl.dir);
 }
}
static void list_answer(int32_t result, const uint8_t *body, uint16_t len) {
 sl.list_ticket = 0;
 if (result == UB_SUB_R_LISTING && len >= UB_SUB_LISTING_BYTES && sl.list_state == 1) {
  sl.list_id = ub_bus_get32(body); sl.list_server = sl.server; sl.list_state = 2;
 } else if (sl.list_state == 1 && !sl.list_next.want) sl.list_state = 4;
}
/* the listing asked last goes once no query of the op is outstanding (one walk per op, bus.h ub_bus_query) */
static void list_flush(void) {
 if (!sl.list_next.want || sl.list_ticket || sl.walk_ticket || sl.link != UB_BUS_LINK_READY) return;   /* (a fake's: no query out) */
 sl.list_next.want = 0;
#ifdef UB_HOST_TEST
 if (sl_test_list) { sl.list_state = sl_test_list(sl.list_next.flat, sl.list_next.path) ? 4 : 1; return; }
#endif
 list_send(sl.list_next.flat, sl.list_next.path);
}

/* ---- the events ---- */
static void on_link(uint32_t state, uint32_t resumed) {
 sl.link = state;
 if (state != UB_BUS_LINK_READY) return;
 sl.up_seen = 1;
 if (!++sl.connections) sl.connections = 1;
 if (resumed) return;
 sl.have_room_engine = sl.have_room_shown = 0;
 /* a new engine (bdplay incarnation): nothing of the old one answers for it; what we queued for it is given up */
 if (!++sl.server) sl.server = 1;
 sl.have_status = sl.have_cat = sl.have_offer = 0; sl.have_rev = 0; sl.count = 0; sl.walk_n = 0;
 sl.kind = UB_LIST_FOLDER; sl.dir[0] = 0;   /* the old incarnation's list is not this one's (its kind and folder go with it) */
 /* a page request still out stays the client's (bus.h ub_bus_query: asked again of the new engine) and its op's walk
  * slot with it: its ticket is kept, so no walk or listing of the op goes before its answer (the client would refuse
  * it), and that answer is not taken (walk_answer: another engine's walk) */
 if (sl.list_state == 2) sl.list_state = 4;
 for (unsigned i = 0; i < SL_TICKETS; i++)
  if (sl.tk[i].used && sl.tk[i].t.state == UB_BUS_M_QUEUED) (void)ub_bus_abandon(&sl.c, sl.tk[i].ticket);
}
static void on_topic(uint16_t topic, const uint8_t *body, uint16_t len) {
 if (topic == UB_SUB_T_STATUS) {
  struct ub_sub_status s;
  if (!ub_sub_status_get(body, len, &s)) { sl.st = s; sl.have_status = 1; return; }
  /* one this reader refuses (a drift of either end's grammar): no status now, never the last one shown as current; its
   * display users say so. Nothing owned depends on it: the live edit's owner reads the link's own getters. */
  sl.have_status = 0; sl.status_bad++;
  if (sl.status_bad_server != sl.server) {
   sl.status_bad_server = sl.server;
   (void)ub_log_line("ui", "bdplay.sock: a STATUS of engine %u does not decode (%u bytes): no status until one does", (unsigned)sl.server, (unsigned)len);
  }
  return;
 }
 if (topic == UB_SUB_T_CATALOGUE) {
  struct ub_sub_cat c;
  if (ub_sub_cat_get(body, len, &c)) return;
  sl.cat = c; sl.have_cat = 1;
  if (!c.rev) { sl.have_rev = 0; sl.count = 0; sl.kind = c.kind; memcpy(sl.dir, c.dir, sizeof sl.dir); }   /* nothing listed yet */
  list_track(); walk_kick(); return;
 }
 if (topic == UB_SUB_T_ENC_OFFER) { uint32_t g; struct ub_enc_choice r; if (!ub_sub_offer_get(body, len, &g, &r)) { sl.offer = r; sl.offer_gen = g; sl.have_offer = 1; } return; }
 if (topic == UB_SUB_T_ROOM_ENGINE) { struct ub_sub_room_engine e; if (!ub_sub_room_engine_get(body, len, &e)) { sl.room_engine = e; sl.have_room_engine = 1; } return; }
 if (topic == UB_SUB_T_ROOM_SHOWN) { struct ub_sub_room_shown r; if (!ub_sub_room_shown_get(body, len, &r)) { sl.room_shown = r; sl.have_room_shown = 1; } }
}
static void on_event(void *user, const struct ub_bus_client_event *ev) {
 (void)user;
 switch (ev->kind) {
 case UB_BUS_CEV_LINK: on_link(ev->u.link.state, ev->u.link.resumed); return;
 case UB_BUS_CEV_EVENT: on_topic(ev->u.event.topic, ev->u.event.body, ev->u.event.body_len); return;
 case UB_BUS_CEV_MUTATION: tk_note(&ev->u.mut); return;
 case UB_BUS_CEV_QUERY:
  if (ev->u.query.ticket && ev->u.query.ticket == sl.walk_ticket) walk_answer(ev->u.query.result, ev->u.query.restarted, ev->u.query.body, ev->u.query.body_len);
  else if (ev->u.query.ticket && ev->u.query.ticket == sl.list_ticket) list_answer(ev->u.query.result, ev->u.query.body, ev->u.query.body_len);
  list_flush(); list_track(); walk_kick();
  return;
 default: return;
 }
}
/* events a call outside the loop committed (a local refusal), and the watch set */
static void sl_sync(void) {
 if (sl.attached) ub_ui_bus_sync(&sl.bus);
#ifdef UB_HOST_TEST
 else sub_link_test_drain();
#endif
}

/* ---- the API ---- */
int sub_link_start(struct ub_ui_loop *loop) {
 struct ub_bus_client_cfg cfg;
 if (sl.started) return 0;
 sl_zero(&cfg, sizeof cfg);
 cfg.service = UB_BUS_SVC_BDPLAY; cfg.role = UB_BUS_ROLE_DISPSRV; cfg.server_role = UB_BUS_ROLE_BDPLAY;
 cfg.topics = UB_BDPLAY_SUB_STATUS | UB_BDPLAY_SUB_CATALOGUE | UB_BDPLAY_SUB_ENC_OFFER | UB_BDPLAY_SUB_ROOM_ENGINE | UB_BDPLAY_SUB_ROOM_SHOWN;
 cfg.now = sl_now;
 if (ub_bus_client_open(&sl.c, &cfg)) return -1;
 if (loop) {
  if (ub_ui_bus_attach(&sl.bus, &sl.c, loop, on_event, 0)) { ub_bus_client_close(&sl.c); return -1; }
  sl.attached = 1;
 }
 sl.started = 1;
 sl_sync();
 return 0;
}
int sub_link_up(void) { return sl.started && sl.link == UB_BUS_LINK_READY && sl.have_status; }
/* the link's own state, whatever STATUS says: what a sender and an owner of bdplay's state need. The
 * incarnation moves only at a new engine (on_link, resumed 0) and is never 0 again once the link was READY. */
int sub_link_ready(void) { return sl.started && sl.link == UB_BUS_LINK_READY; }
uint32_t sub_link_incarnation(void) { return sl.server; }
int sub_link_refused(void) { return sl.started && sl.link == UB_BUS_LINK_REFUSED; }
int sub_link_gone(void) { return sl.started && sl.up_seen && sl.link != UB_BUS_LINK_READY; }
uint32_t sub_link_server(void) { return sub_link_up() ? sl.server : 0; }
const struct ub_sub_status *sub_link_status(void) { return sub_link_up() ? &sl.st : 0; }
void sub_link_view(struct sub_view *v) {
 const struct ub_sub_status *s = &sl.st;
 sl_zero(v, sizeof *v);
 if (!sub_link_up()) return;
 v->epoch = s->play_gen; v->active = !!(s->flags & UB_SUB_F_ACTIVE); v->enabled = !!(s->flags & UB_SUB_F_ENABLED);
 v->display_intent = s->display_intent; v->subtitle_state = s->subtitle_state;
 v->brightness_percent = s->brightness_percent; v->brightness_known = !!(s->flags & UB_SUB_F_BRIGHT_KNOWN);
 v->brightness_available = !!(s->flags & UB_SUB_F_BRIGHT_AVAIL); v->text_level = s->text_level;
 v->edit_id = s->edit_id; v->edit_owner = s->edit_owner; v->edit_param = s->edit_param; v->edit_phase = s->edit_phase;
 v->sync_ms = s->sync_ms; v->sync_gen = s->sync_gen; v->sync_window = !!(s->flags & UB_SUB_F_SYNC_WINDOW); v->sync_lines = !!(s->flags & UB_SUB_F_SYNC_LINES);
 v->recover_engine = s->recover_engine; v->recover_session = s->recover_session; v->text_session = s->text_session; v->text_encoding = s->text_encoding;
 memcpy(v->current, s->current, sizeof v->current);
 v->cat_rev = sl.have_rev; v->count = sl.count; v->list_kind = sl.kind;
 memcpy(v->dir, sl.dir, sizeof v->dir);
 memcpy(v->items, sl.items, sizeof sl.items[0] * sl.count);
 if (sl.have_cat) { v->result = sl.cat.result; memcpy(v->message, sl.cat.message, sizeof v->message); }
}
int sub_link_send(uint16_t op, const void *body, uint16_t len, uint32_t key, uint32_t give_up_ms, uint32_t *ticket) {
 int slot = -1, rc;
 uint32_t t = 0;
 if (!sub_link_ready()) return -1;   /* not gated on STATUS: an owed CANCEL must go while STATUS does not decode */
 for (unsigned i = 0; i < SL_TICKETS && slot < 0; i++) if (!sl.tk[i].used) slot = (int)i;
 if (slot < 0) return -1;
 rc =
#ifdef UB_HOST_TEST
  sl_test_send ? sl_test_send(op, body, len, key, &t) :
#endif
  ub_bus_mutate(&sl.c, op, body, len, key, give_up_ms, &t);
 if (rc) { sl_sync(); return -1; }
 sl.tk[slot].used = 1; sl.tk[slot].ticket = t; sl_zero(&sl.tk[slot].t, sizeof sl.tk[slot].t); sl.tk[slot].t.state = UB_BUS_M_QUEUED;
 *ticket = t;
 sl_sync();
 return 0;
}
int sub_link_ticket(uint32_t ticket, struct sub_ticket *out) {
 int i = ticket ? tk_find(ticket) : -1;
 if (i < 0) return 0;
 *out = sl.tk[i].t;
 return 1;
}
void sub_link_release(uint32_t ticket) { int i = ticket ? tk_find(ticket) : -1; if (i >= 0) sl.tk[i].used = 0; }
int sub_link_abandon(uint32_t ticket) { int rc = sl.started ? ub_bus_abandon(&sl.c, ticket) : -1; sl_sync(); return rc ? -1 : 0; }
int sub_link_list(int flat, const char *path) {
 unsigned n = 0;
 while (n <= UB_SUB_LIST_PATH_MAX && path[n]) n++;
 if (!sub_link_up() || n > UB_SUB_LIST_PATH_MAX) return -1;   /* never a shorter path: another folder */
 sl.list_next.want = 1; sl.list_next.flat = flat; sl_zero(sl.list_next.path, sizeof sl.list_next.path);
 for (unsigned i = 0; i < UB_SUB_LIST_PATH_MAX && path[i]; i++) sl.list_next.path[i] = path[i];
 sl.list_state = 1; sl.list_id = 0;
 list_flush();
 sl_sync();
 return sl.list_state == 4 ? -1 : 0;
}
int sub_link_listed(void) {
 if (sl.list_state == 2 && sl.list_server != sl.server) sl.list_state = 4;
 if (sl.list_state == 3) { sl.list_state = 0; return 1; }
 if (sl.list_state == 4) { sl.list_state = 0; return -1; }
 return 0;
}
int sub_link_listing(void) { return sl.list_state == 1 || sl.list_state == 2; }
/* ---- the room's preview ---- */
int sub_link_room_preview(const struct ub_sub_room_preview *facts, const char *look, uint32_t n) {
 struct ub_sub_room_preview p = *facts; uint8_t b[UB_SUB_ROOM_PREVIEW_BYTES]; uint32_t t = 0; int slot = -1, rc;
 if (!sub_link_up()) return -1;
 for (unsigned i = 0; i < SL_ROOM_PV && slot < 0; i++) if (!sl.pv[i].used) slot = (int)i;
 if (slot < 0) return -2;
 memset(&p.look, 0, sizeof p.look);
 if (n && ub_bus_blob_put(look, n, &p.look)) return -2;   /* no room for the blob now: sent again at the next change */
 if (!++sl.room_seq) sl.room_seq = 1;
 p.seq = sl.room_seq;
 ub_sub_room_preview_put(b, &p);
 rc =
#ifdef UB_HOST_TEST
  sl_test_send ? sl_test_send(UB_SUB_ROOM_PREVIEW, b, sizeof b, SL_ROOM_KEY, &t) :
#endif
  ub_bus_mutate(&sl.c, UB_SUB_ROOM_PREVIEW, b, sizeof b, SL_ROOM_KEY, SL_GIVE_UP_MS, &t);
 if (rc) { if (n) ub_bus_blob_drop(&p.look); sl_sync(); return -1; }
 sl.pv[slot].used = 1; sl.pv[slot].ticket = t; sl.pv[slot].ref = p.look;
 sl.room_open = 1; sl.pv_last = t; sl.room_resend = 0;
 sl.stop_want = 0;   /* a newer picture: an owed older Stop would change nothing (the engine compares seqs) */
 sl_sync();
 return 0;
}
/* the owed Stop goes when the link is up and none is out; an engine incarnation other than the one it is owed to never
 * had a preview of ours (every preview not admitted was abandoned at the close): nothing is owed to it */
static void room_stop_try(void) {
 uint8_t b[UB_SUB_ROOM_STOP_BYTES]; uint32_t t = 0; int rc;
 if (!sl.stop_want || sl.stop_ticket || !sub_link_ready()) return;
 if (sl.server != sl.stop_server) { sl.stop_want = 0; return; }
 ub_sub_room_stop_put(b, sl.stop_seq);
 rc =
#ifdef UB_HOST_TEST
  sl_test_send ? sl_test_send(UB_SUB_ROOM_STOP, b, sizeof b, 0, &t) :
#endif
  ub_bus_mutate(&sl.c, UB_SUB_ROOM_STOP, b, sizeof b, 0, SL_GIVE_UP_MS, &t);
 if (!rc) sl.stop_ticket = t ? t : 1u;   /* refused locally (a full queue): tried again at the next pump */
}
void sub_link_room_stop(void) {
 if (!sl.room_open) return;
 sl.room_open = 0; sl.room_resend = 0;
 /* a preview still queued never reaches the engine (ABANDONED: its blob dropped); one already out is ended by the Stop */
#ifdef UB_HOST_TEST
 if (!sl_test_send)
#endif
  if (sl.started) for (unsigned i = 0; i < SL_ROOM_PV; i++) if (sl.pv[i].used) (void)ub_bus_abandon(&sl.c, sl.pv[i].ticket);
 sl.stop_want = 1; sl.stop_seq = sl.room_seq; sl.stop_server = sl.server; sl.stop_ticket = 0;
 room_stop_try();
 sl_sync();
}
int sub_link_room_resend(void) { int r = sl.room_resend; sl.room_resend = 0; return r; }
int sub_link_room_engine(struct ub_sub_room_engine *out) {
 if (!sub_link_up() || !sl.have_room_engine) return 0;
 *out = sl.room_engine; return 1;
}
int sub_link_room_shown(struct ub_sub_room_shown *out) {
 if (!sub_link_up() || !sl.have_room_shown) return 0;
 *out = sl.room_shown; return 1;
}
uint32_t sub_link_connection(void) { return sub_link_up() ? sl.connections : 0; }
const struct ub_enc_choice *sub_link_offer(void) {
 if (!sub_link_up() || !sl.have_offer || !sl.offer.session || sl.offer_gen != sl.st.play_gen) return 0;
 return &sl.offer;
}

/* ---- the encoding views' core (links.h ub_enc_link; SET_ENCODING answering the ENC_OFFER record) ---- */
#ifdef UB_SUBTITLE_ENC_CORE
static struct { uint32_t out, outcome, seq; } en;
static int en_have(void) {
 const struct ub_sub_status *s = sub_link_status();
 const struct ub_enc_choice *o = sub_link_offer();
 return s && o && (s->flags & UB_SUB_F_ACTIVE) && s->text_session && o->session == s->text_session && !strcmp(o->path, s->current);
}
static void en_pump(void) {
 struct sub_ticket t;
 if (!en.out) return;
 if (!sub_link_ticket(en.out, &t)) { en.out = 0; en.outcome = UB_BUS_O_STALE; en.seq++; return; }
 if (tk_open(t.state)) return;
 /* DONE ("Not now": in effect at once) and an APPLIED receipt are APPLIED; a refused reading REFUSED; anything else
  * (overtaken, another offer, lost, given up) did not happen for this offer: STALE */
 en.outcome = t.state == UB_BUS_M_DONE || (t.state == UB_BUS_M_TERMINAL && t.outcome == UB_BUS_O_APPLIED) ? UB_BUS_O_APPLIED :
              t.state == UB_BUS_M_TERMINAL && t.outcome == UB_BUS_O_REFUSED ? UB_BUS_O_REFUSED : UB_BUS_O_STALE;
 sub_link_release(en.out); en.out = 0; en.seq++;
}
int ub_enc_link_core(unsigned int op, uint32_t enc, uint32_t flags, const struct ub_enc_choice *offer, struct ub_enc_state *out) {
 const struct ub_enc_choice *o;
 en_pump();
 if (!sub_link_up()) return UB_ENC_UNAVAILABLE;
 o = sub_link_offer();
 switch (op) {
 case UB_ENC_QUERY: break;
 case UB_ENC_SET: {
  struct ub_sub_enc e; uint8_t b[UB_SUB_ENC_BYTES]; uint32_t t = 0;
  if (en.out || !offer || (flags & ~UB_ENC_SET_ASKED) || !en_have()) return UB_ENC_UNAVAILABLE;
  /* a SET answers the offer its caller shows: that record must still be the current one */
  if (offer->session != o->session || offer->seq != o->seq || memcmp(offer->key, o->key, sizeof o->key)) return UB_ENC_UNAVAILABLE;
  e.play_gen = sub_link_status()->play_gen; e.text_session = o->session; e.record_seq = o->seq; e.enc = enc; e.flags = flags;
  memcpy(e.key, o->key, sizeof e.key);
  ub_sub_enc_put(b, &e);
  if (sub_link_send(UB_SUB_SET_ENCODING, b, sizeof b, 0, SL_GIVE_UP_MS, &t)) return UB_ENC_UNAVAILABLE;
  en.out = t;
  en_pump();
  break;
 }
 default: return UB_ENC_UNAVAILABLE;
 }
 out->have = en_have();
 if (out->have) out->rec = *o; else memset(&out->rec, 0, sizeof out->rec);
 out->server = sub_link_server();
 out->pending = en.out != 0; out->outcome = en.outcome; out->seq = en.seq;
 return 0;
}
static void enc_pump(void) { en_pump(); }
#else
static void enc_pump(void) {}
#endif
/* The encoding link's transaction to its outcome and the room's owed Stop, from the menu's timer, also after their
 * windows closed. (The live edit's owner has its own pump: live_edit.c.) */
void subtitle_links_pump(void) { enc_pump(); room_stop_try(); }

#ifdef UB_HOST_TEST
uint32_t sub_link_status_bad(void) { return sl.status_bad; }
struct ub_bus_client *sub_link_test_client(void) { return &sl.c; }
void sub_link_test_drain(void) { struct ub_bus_client_event ev; if (sl_test_send) return; while (ub_bus_client_next(&sl.c, &ev)) on_event(0, &ev); }
void sub_link_test_reset(void) {
 /* a link the menu's loop holds as a source keeps its client and source (the loop reaches them); the rest is reset */
 int attached = sl.attached;
 for (unsigned i = 0; i < SL_ROOM_PV; i++) if (sl.pv[i].used && !ub_bus_blob_none(&sl.pv[i].ref)) ub_bus_blob_drop(&sl.pv[i].ref);
 if (sl.started && !attached && !sl_test_send) ub_bus_client_close(&sl.c);
 sl_test_send = 0; sl_test_list = 0; sl_test_page = 0;
 if (attached) {
  size_t keep = offsetof(__typeof__(sl), link);
  memset((char *)&sl + keep, 0, sizeof sl - keep);
 } else memset(&sl, 0, sizeof sl);
#ifdef UB_SUBTITLE_ENC_CORE
 memset(&en, 0, sizeof en);
#endif
}
#endif
