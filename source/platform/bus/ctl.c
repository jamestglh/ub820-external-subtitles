/* engage ctl (bus.h): the read-only diagnostics of the bus, run as
 *     <engage> ctl dump [engage|bdplay|keys|all]
 *     <engage> ctl trace [engage|bdplay] [--count N]
 * in a subprocess of the engage executable, so the servers derive the role CTL from its
 * executable. dump prints one JSON object: {"format":"ub820-ctl","version":1,...} with one
 * section per server (the server's own DUMP text, walked page by page and restarted when its
 * revision moves) and the key lease read directly through a read-only channel. trace prints
 * one JSON object per record of a server's trace ring: with --count N the last N records,
 * else every new record as it comes (polled every 100 ms). A section or a run that cannot
 * be read says so ({"error":...}). Consumers pin "format" and "version" and ignore keys
 * they do not know; adding a key keeps the version, any other change increments it.
 * A diagnostic build (UB_CTL_MUTATIONS, build.py experiment ctl_mutations) also has
 *     <engage> ctl diag native-ev on|off
 * the one CTL mutation (platform/bus/ops.h SYS_DIAG_NATIVE_EV): one JSON line
 * {"format":"ub820-ctl-diag","version":1,"native_ev":"on","state":"done",...}, exit 0 only on
 * DONE (engage answers once launch.cfg carries it). A public build has no such command.
 * engage only (a static executable that owns its process): no payload links this file. */
#include "platform/bus/sys.h"
#include "platform/bus/frame.h"
#include "platform/bus/keys.h"
#ifdef UB_CTL_MUTATIONS
#include "platform/bus/ops.h"
#endif

#define CTL_TIMEOUT_MS 3000u
#define CTL_POLL_MS 100u
#define CTL_TEXT_MAX 65536u

/* the client and what its events said; ans is the answer of the query asked, its body
 * borrowed from the client until the next client call */
static struct {
 struct ub_bus_client client;
 int ready, refused, answered, had_ready, new_incarnation;
 uint32_t ticket;
 struct ub_bus_client_event ans;
#ifdef UB_CTL_MUTATIONS
 int settled;                  /* the mutation asked has its final state in mut */
 uint32_t mticket;
 struct ub_bus_outcome mut;
#endif
} ctl;
static char text_engage[CTL_TEXT_MAX], text_bdplay[CTL_TEXT_MAX];

static void out(const char *p, size_t n) {
 while (n) {
  ssize_t w = write(1, p, n);
  if (w < 0 && errno == EINTR) continue;
  if (w <= 0) return;
  p += w; n -= (size_t)w;
 }
}
/* the client's events until *flag is set (the answer asked for stops the drain, so its body
 * stays the client's buffer until the next client call) */
static void drain(const int *flag) {
 struct ub_bus_client_event ev;
 while (!*flag && ub_bus_client_next(&ctl.client, &ev)) {
  if (ev.kind == UB_BUS_CEV_LINK) {
   ctl.ready = ev.u.link.state == UB_BUS_LINK_READY;
   ctl.refused = ev.u.link.state == UB_BUS_LINK_REFUSED;
   /* a replacement server: every cursor into the old one is meaningless */
   if (ctl.ready && ctl.had_ready && !ev.u.link.resumed) ctl.new_incarnation = 1;
   if (ctl.ready) ctl.had_ready = 1;
  } else if (ev.kind == UB_BUS_CEV_QUERY && ev.u.query.ticket == ctl.ticket) {
   ctl.ans = ev; ctl.answered = 1;
  }
#ifdef UB_CTL_MUTATIONS
  else if (ev.kind == UB_BUS_CEV_MUTATION && ev.u.mut.ticket == ctl.mticket && ev.u.mut.state != UB_BUS_M_QUEUED &&
           ev.u.mut.state != UB_BUS_M_SENT && ev.u.mut.state != UB_BUS_M_UNKNOWN && ev.u.mut.state != UB_BUS_M_DEFERRED) {
   ctl.mut = ev.u.mut; ctl.mut.body = 0; ctl.mut.body_len = 0; ctl.settled = 1;   /* a final state; no body kept */
  }
#endif
 }
}
/* runs the client until *flag is set or the deadline passes: 1 / 0 */
static int wait_for(const int *flag, uint64_t until) {
 for (;;) {
  struct ub_bus_watch w[2]; struct pollfd p[2];
  uint64_t now = ub_bus_mono_ms(), d;
  drain(flag);
  if (*flag) return 1;
  if (ctl.refused || now >= until) return 0;
  d = ub_bus_client_deadline(&ctl.client);
  if (d > until) d = until;
  unsigned n = ub_bus_client_watch(&ctl.client, w, 2);
  for (unsigned i = 0; i < n; i++) { p[i].fd = w[i].fd; p[i].events = w[i].events; p[i].revents = 0; }
  int r = poll(p, n, d > now ? (int)(d - now) : 0);
  for (unsigned i = 0; r > 0 && i < n; i++) if (p[i].revents) ub_bus_client_dispatch(&ctl.client, p[i].fd, p[i].revents);
  ub_bus_client_tick(&ctl.client);
 }
}
static int connect_to(const char *service, uint32_t role) {
 struct ub_bus_client_cfg cfg;
 memset(&ctl, 0, sizeof ctl);
 memset(&cfg, 0, sizeof cfg);
 cfg.service = service; cfg.role = UB_BUS_ROLE_CTL; cfg.server_role = role;
 if (ub_bus_client_open(&ctl.client, &cfg)) return -1;
 /* no socket after the first attempt: no server (or not the one named); a diagnostic says
  * so at once instead of retrying */
 struct ub_bus_watch w[2];
 if (!ub_bus_client_watch(&ctl.client, w, 2) && !ctl.ready) { ub_bus_client_close(&ctl.client); return -1; }
 if (!wait_for(&ctl.ready, ub_bus_mono_ms() + CTL_TIMEOUT_MS)) { ub_bus_client_close(&ctl.client); return -1; }
 return 0;
}
/* one query, its answer in ctl: 0 answered, -1 not */
static int ask(uint16_t op, uint32_t cursor, uint32_t rev) {
 uint8_t b[8];
 ub_bus_page_req_put(b, cursor, rev);
 ctl.answered = 0;
 if (ub_bus_query(&ctl.client, op, b, 8, &ctl.ticket)) return -1;
 return wait_for(&ctl.answered, ub_bus_mono_ms() + CTL_TIMEOUT_MS) ? 0 : -1;
}

/* The page in ctl's answer, checked whole: a successful answer whose body is exactly the
 * prefix and count items of item_bytes each (text: count bytes). 0 valid, -1 not. */
static int page_of(struct ub_bus_page *p, uint16_t item_bytes, uint32_t max_items) {
 if (ctl.ans.u.query.result < 0 || ctl.ans.u.query.body_len < 12u) return -1;
 ub_bus_page_get(ctl.ans.u.query.body, p);
 uint32_t size = item_bytes ? (uint32_t)p->count * item_bytes : p->count;
 return p->item_bytes == item_bytes && p->count <= max_items && ctl.ans.u.query.body_len == 12u + size ? 0 : -1;
}
/* a server's DUMP text into text (NUL-terminated): 0, or -1 with *why. The answer to cursor
 * 0, asked by ctl or restarted by the library after E_CHANGED (restarted), is a first page:
 * the text starts again there. Any other page continues the cursor asked, in the walk's
 * revision, and advances by its nonzero count. */
static int dump_server(const char *service, uint32_t role, char *text, const char **why) {
 uint32_t cursor = 0, rev = 0, len = 0;
 int rc = -1;
 if (connect_to(service, role)) { *why = ctl.refused ? "refused" : "unavailable"; return -1; }
 for (;;) {
  struct ub_bus_page p;
  if (ask(UB_BUS_OP_DUMP, cursor, rev)) { *why = "unavailable"; break; }
  if (ctl.ans.u.query.result == UB_BUS_E_CHANGED) { *why = "changed"; break; }
  if (page_of(&p, 0, UB_BUS_PAGE_ITEMS_MAX) || !p.count) { *why = "refused"; break; }
  if (ctl.ans.u.query.restarted) { cursor = 0; len = 0; }
  else if (cursor && p.rev != rev) { *why = "refused"; break; }   /* a continuation of another revision */
  if (p.next_cursor && (p.next_cursor - cursor != p.count || p.next_cursor < p.count)) { *why = "refused"; break; }
  if (len + p.count >= CTL_TEXT_MAX) { *why = "too large"; break; }
  memcpy(text + len, ctl.ans.u.query.body + 12, p.count); len += p.count;
  rev = p.rev;
  if (!p.next_cursor) { text[len] = 0; rc = 0; break; }
  cursor = p.next_cursor;
 }
 ub_bus_client_close(&ctl.client);
 return rc;
}
static void error_section(struct ub_bus_json *j, const char *key, const char *why) {
 ub_bus_json_begin(j, key); ub_bus_json_str(j, "error", why); ub_bus_json_end(j);
}
/* the key lease, read once through a read-only channel (bounded readers) */
struct keys_view { int open, r0, r1; uint32_t now; struct ub_key_cl0 a; struct ub_key_cl1 b; };
static void keys_read(struct keys_view *k) {
 struct ub_key_channel ch;
 memset(k, 0, sizeof *k);
 k->now = (uint32_t)ub_bus_mono_ms();
 if (ub_key_channel_open(&ch, UB_KEY_MODE_RO)) return;
 k->open = 1;
 k->r0 = ub_key_cl0_read(&ch, &k->a); k->r1 = ub_key_cl1_read(&ch, &k->b);
 ub_key_channel_close(&ch);
}
static int keys_section(struct ub_bus_json *j, const struct keys_view *k) {
 const struct ub_key_cl0 a = k->a; const struct ub_key_cl1 b = k->b;
 int r0 = k->r0, r1 = k->r1; uint32_t now = k->now;
 if (!k->open) { error_section(j, "keys", "unavailable"); return -1; }
 ub_bus_json_begin(j, "keys");
 ub_bus_json_u32(j, "version", 1);
 ub_bus_json_begin(j, "cl0");
 ub_bus_json_bool(j, "stable", r0 == 0);
 if (r0 != -1) {
  ub_bus_json_u32(j, "writer_pid", a.writer_pid); ub_bus_json_u32(j, "writer_birth", a.writer_birth);
  ub_bus_json_u32(j, "lease_gen", a.lease_gen);
  ub_bus_json_bool(j, "modal", (a.state & UB_KEY_MODAL) != 0); ub_bus_json_bool(j, "page", (a.state & UB_KEY_PAGE) != 0);
  ub_bus_json_bool(j, "tail", (a.state & UB_KEY_TAIL) != 0);
  ub_bus_json_u32(j, "modal_kind", a.modal_kind); ub_bus_json_u32(j, "button_policy", a.button_policy);
  ub_bus_json_bool(j, "overlay_live", (a.state & UB_KEY_MODAL) && ub_key_live(a.overlay_until_ms, now));
  ub_bus_json_bool(j, "page_live", (a.state & UB_KEY_PAGE) && ub_key_live(a.page_until_ms, now));
  ub_bus_json_bool(j, "tail_live", (a.state & UB_KEY_TAIL) && ub_key_live(a.tail_until_ms, now));
 }
 ub_bus_json_end(j);
 ub_bus_json_begin(j, "cl1");
 ub_bus_json_bool(j, "stable", r1 == 0);
 if (r1 != -1) {
  ub_bus_json_u32(j, "mgr_pid", b.mgr_pid); ub_bus_json_u32(j, "abort_count", b.abort_count);
  ub_bus_json_u32(j, "target_pid", b.target_pid); ub_bus_json_u32(j, "target_lease_gen", b.target_lease_gen);
 }
 ub_bus_json_end(j);
 ub_bus_json_bool(j, "build_mismatch", r0 == -2 || r1 == -2);
 ub_bus_json_end(j);
 return r0 == -1 && r1 == -1 ? -1 : 0;
}
/* the whole object: rendered once per output window, written in windows */
struct dump_req { int engage, bdplay, keys; const char *why_e, *why_b; int ok_e, ok_b; struct keys_view k; };
static int dump_render(struct ub_bus_json *j, const struct dump_req *r) {
 char id[12]; int ok_k = 0;
 id[0] = '0'; id[1] = 'x'; ub_bus_hex32(id + 2, ub_bus_build_id(), 8);
 ub_bus_json_begin(j, 0);
 ub_bus_json_str(j, "format", "ub820-ctl"); ub_bus_json_u32(j, "version", 1);
 ub_bus_json_str(j, "command", "dump"); ub_bus_json_str(j, "build_id", id);
 if (r->engage) { if (r->ok_e) ub_bus_json_value(j, "engage", text_engage); else error_section(j, "engage", r->why_e); }
 if (r->bdplay) { if (r->ok_b) ub_bus_json_value(j, "bdplay", text_bdplay); else error_section(j, "bdplay", r->why_b); }
 if (r->keys) ok_k = !keys_section(j, &r->k);
 ub_bus_json_end(j);
 ub_bus_json_raw(j, "\n");
 return ok_k;
}
static int cmd_dump(const char *what) {
 struct dump_req r; struct ub_bus_json j; uint8_t win[4096]; int ok_k;
 memset(&r, 0, sizeof r);
 r.engage = !strcmp(what, "all") || !strcmp(what, "engage");
 r.bdplay = !strcmp(what, "all") || !strcmp(what, "bdplay");
 r.keys = !strcmp(what, "all") || !strcmp(what, "keys");
 if (!r.engage && !r.bdplay && !r.keys) return 2;
 if (r.engage) r.ok_e = !dump_server(UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_ENGAGE, text_engage, &r.why_e);
 if (r.bdplay) r.ok_b = !dump_server(UB_BUS_SVC_BDPLAY, UB_BUS_ROLE_BDPLAY, text_bdplay, &r.why_b);
 if (r.keys) keys_read(&r.k);
 for (uint32_t start = 0;; start += sizeof win) {
  ub_bus_json_init(&j, win, start, sizeof win);
  ok_k = dump_render(&j, &r);
  if (j.pos <= start) break;
  out((const char *)win, j.pos - start < sizeof win ? j.pos - start : sizeof win);
 }
 return (r.engage ? r.ok_e : r.bdplay ? r.ok_b : ok_k) ? 0 : 1;
}

static const char *kind_name(uint8_t k) {
 static const char *const n[] = {"none", "hello", "hello_ack", "mutate", "mutate_answer", "query", "query_answer", "event", "report"};
 return k <= UB_BUS_K_REPORT ? n[k] : "none";
}
static const char *disp_name(uint8_t d) {
 static const char *const n[] = {0, "done", "deferred", "busy", "refused"};
 return d && d <= UB_BUS_D_REFUSED ? n[d] : 0;
}
static void trace_line(const char *server, const struct ub_bus_trace *t, uint32_t dropped) {
 uint8_t buf[512]; struct ub_bus_json j; char op[8];
 ub_bus_json_init(&j, buf, 0, sizeof buf);
 ub_bus_json_begin(&j, 0);
 ub_bus_json_str(&j, "format", "ub820-ctl-trace"); ub_bus_json_u32(&j, "version", 1);
 ub_bus_json_str(&j, "server", server);
 if (dropped) ub_bus_json_u32(&j, "dropped", dropped);
 ub_bus_json_u32(&j, "t_ms", t->t_ms);
 ub_bus_json_str(&j, "dir", t->dir ? "out" : "in");
 ub_bus_json_str(&j, "role", ub_bus_role_name(t->role));
 ub_bus_json_u32(&j, "session", t->session);
 ub_bus_json_str(&j, "kind", kind_name(t->kind));
 op[0] = '0'; op[1] = 'x'; ub_bus_hex32(op + 2, t->op, 4);
 ub_bus_json_str(&j, "op", op);
 ub_bus_json_u32(&j, "seq", t->seq);
 ub_bus_json_str(&j, "disp", disp_name(t->disp));
 ub_bus_json_i32(&j, "result", t->result);
 ub_bus_json_u32(&j, "aux", t->aux);
 ub_bus_json_end(&j);
 ub_bus_json_raw(&j, "\n");
 out((const char *)buf, j.pos < sizeof buf ? j.pos : sizeof buf);
}
/* TRACE: a stream of absolute record numbers within one server incarnation. The end probe
 * (cursor 0xffffffff) answers no record and the next number. A data page starts at the record
 * asked for, or later when older ones were overwritten (the gap is printed as "dropped"), and
 * names the record after its last. A replacement server restarts the walk at its oldest
 * record, with no "dropped" (its numbers are not the old one's). */
static int trace_walk(const char *server, int count) {
 struct ub_bus_page p; uint32_t cursor; long printed = 0; int fresh = 0;
 if (ask(UB_BUS_OP_TRACE, 0xffffffffu, 0) || page_of(&p, 24, UB_BUS_TRACE_PER_PAGE) || p.count) return 1;
 cursor = count < 0 ? p.next_cursor : p.next_cursor > (uint32_t)count ? p.next_cursor - (uint32_t)count : 0;
 ctl.new_incarnation = 0;
 for (;;) {
  if (ask(UB_BUS_OP_TRACE, cursor, 0)) return 1;
  if (ctl.new_incarnation) { ctl.new_incarnation = 0; cursor = 0; fresh = 1; continue; }   /* the answer is the new ring's: ask again */
  if (page_of(&p, 24, UB_BUS_TRACE_PER_PAGE) || p.next_cursor < p.count) return 1;
  uint32_t first = p.next_cursor - p.count;
  if (p.count ? first < cursor : p.next_cursor < cursor) return 1;   /* records before the one asked for */
  for (uint32_t i = 0; i < p.count && (count < 0 || printed < count); i++, printed++) {
   struct ub_bus_trace t;
   ub_bus_trace_get(ctl.ans.u.query.body + 12u + 24u * i, &t);
   trace_line(server, &t, i == 0 && !fresh && first > cursor ? first - cursor : 0);
  }
  if (p.count) fresh = 0;
  cursor = p.next_cursor;
  if (count >= 0 && (printed >= count || !p.count)) return 0;
  if (!p.count) { int never = 0; wait_for(&never, ub_bus_mono_ms() + CTL_POLL_MS); }
 }
}
static int cmd_trace(const char *server, int count) {
 uint32_t role = !strcmp(server, "bdplay") ? UB_BUS_ROLE_BDPLAY : UB_BUS_ROLE_ENGAGE;
 if (connect_to(role == UB_BUS_ROLE_BDPLAY ? UB_BUS_SVC_BDPLAY : UB_BUS_SVC_ENGAGE, role)) {
  static const char msg[] = "{\"format\":\"ub820-ctl-trace\",\"version\":1,\"error\":\"unavailable\"}\n";
  out(msg, sizeof msg - 1);
  return 1;
 }
 int rc = trace_walk(server, count);
 ub_bus_client_close(&ctl.client);   /* the one close after a connection */
 return rc;
}

#ifdef UB_CTL_MUTATIONS
/* SYS_DIAG_NATIVE_EV: one mutation, its final state printed. "done" only on DONE; "refused"
 * with the server's result (E_OP: a server without the op, E_ROLE: a public one; a R_* code
 * from its owner); "abandoned" never admitted (no effect); "lost" outcome unknowable;
 * "unknown" queued but nothing final within the time (it may still take effect: ask the
 * dump); "unavailable" engage not reached or the request never queued (no effect). */
static int cmd_diag_native_ev(int on) {
 uint8_t b[UB_SYS_DIAG_NATIVE_EV_BYTES] = {(uint8_t)on}, buf[256];
 const char *state = "unavailable"; int32_t result = 0; struct ub_bus_json j;
 if (!connect_to(UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_ENGAGE)) {
  ctl.settled = 0;
  if (!ub_bus_mutate(&ctl.client, UB_SYS_DIAG_NATIVE_EV, b, sizeof b, 0, CTL_TIMEOUT_MS, &ctl.mticket)) {
   state = "unknown";
   if (wait_for(&ctl.settled, ub_bus_mono_ms() + CTL_TIMEOUT_MS)) {
    uint8_t s = ctl.mut.state;
    state = s == UB_BUS_M_DONE ? "done" : s == UB_BUS_M_REFUSED ? "refused" : s == UB_BUS_M_ABANDONED || s == UB_BUS_M_COALESCED ? "abandoned" : "lost";
    result = ctl.mut.result;
   }
  }
  ub_bus_client_close(&ctl.client);
 }
 ub_bus_json_init(&j, buf, 0, sizeof buf);
 ub_bus_json_begin(&j, 0);
 ub_bus_json_str(&j, "format", "ub820-ctl-diag"); ub_bus_json_u32(&j, "version", 1);
 ub_bus_json_str(&j, "native_ev", on ? "on" : "off");
 ub_bus_json_str(&j, "state", state);
 ub_bus_json_i32(&j, "result", result);
 ub_bus_json_end(&j);
 ub_bus_json_raw(&j, "\n");
 out((const char *)buf, j.pos < sizeof buf ? j.pos : sizeof buf);
 return strcmp(state, "done") ? 1 : 0;
}
#endif

int ub_bus_ctl_main(int argc, char **argv) {
 if (argc < 2 || strcmp(argv[1], "ctl")) return -1;
 if (argc >= 3 && !strcmp(argv[2], "dump")) return argc <= 4 ? cmd_dump(argc == 4 ? argv[3] : "all") : 2;
 if (argc >= 3 && !strcmp(argv[2], "trace")) {
  const char *server = "engage"; int count = -1, i = 3;
  if (i < argc && argv[i][0] != '-') server = argv[i++];
  if (i + 1 < argc && !strcmp(argv[i], "--count")) {
   const char *p = argv[i + 1]; count = 0;
   while (*p >= '0' && *p <= '9' && count < 1000000) count = count * 10 + (*p++ - '0');
   if (*p) return 2;
   i += 2;
  }
  if (i != argc || (strcmp(server, "engage") && strcmp(server, "bdplay"))) return 2;
  return cmd_trace(server, count);
 }
 #ifdef UB_CTL_MUTATIONS
 if (argc == 5 && !strcmp(argv[2], "diag") && !strcmp(argv[3], "native-ev") && (!strcmp(argv[4], "on") || !strcmp(argv[4], "off")))
  return cmd_diag_native_ev(!strcmp(argv[4], "on"));
 static const char usage[] = "usage: ctl dump [engage|bdplay|keys|all] | ctl trace [engage|bdplay] [--count N] | ctl diag native-ev on|off\n";
#else
 static const char usage[] = "usage: ctl dump [engage|bdplay|keys|all] | ctl trace [engage|bdplay] [--count N]\n";
#endif
 out(usage, sizeof usage - 1);
 return 2;
}
