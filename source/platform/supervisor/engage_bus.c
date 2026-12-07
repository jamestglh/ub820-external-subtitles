/* engage's loop: engage.sock and the one stick store in one poll() (engage_bus.h). */
#include "platform/supervisor/engage_bus.h"
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "platform/bus/bus.h"
#include "platform/bus/frame.h"
#include "platform/bus/ops.h"
#include "platform/store/store.h"
#include "platform/log/log.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "platform/store/storage_set.h"
#include "platform/store/engage_cfg.h"

#define OPS_MAX 24u
#define MODULES_MAX 32u

static struct ub_bus_server server;
static struct ub_store store;
static int serving, failed_once, store_state;   /* store_state: 0 not opened, 1 open, -1 unavailable */
static uint64_t retry_at;                        /* a failed open is tried again once a second */
static struct ub_bus_op ops[OPS_MAX];
static struct ub_module *owner[OPS_MAX];         /* 0: engage's own op */
static unsigned op_count;
static struct ub_bus_topic topics[UB_ENGAGE_TOPIC_COUNT];
static struct ub_module *style_owner;            /* the module rendering the STYLE topic */
static struct { void (*on_event)(void *, const struct ub_store_event *); const struct ub_store_domain *d; } domains[UB_STORE_D_MAX];
static struct ub_module *kicked[MODULES_MAX];
static unsigned kicked_count;
static int in_store_event;
/* The store could not open (store_state -1): the domains are still kept, and every change is settled
 * NOT_SAVED by a fence of engage's own (mark 0, W_NO_TOOL) in the next drain, as the store's fence
 * would: outside every handler, after the stage. */
static uint32_t unavailable_fence;

static uint64_t clock_ms(void *ctx) { (void)ctx; return (uint64_t)ub_now_ms(); }

/* ---- the store's evidence lines: one place writes them ------------------------------------------- */
#define RING_MAX 64u
struct ring_entry { unsigned long long seq, t, since; unsigned src, from, to, mm, gen; };
static unsigned long long ring_cursor;
static uint32_t ring_hash;
static int ring_hashed;
static const char *media_name(unsigned m) {
 static const char *const n[] = {"none", "ambiguous", "unreadable", "readable", "verified"};
 return m <= UB_STORE_M_VERIFIED ? n[m] : "?";
}
static const char *src_name(unsigned s) { return s == 1 ? "child" : s == 2 ? "probe" : "owner"; }
/* Logs the ring entries of one rendering of the store's dump (text, NUL-terminated) not logged before,
 * each once and in order; entries that fell out of the ring unseen are counted. */
static void ring_emit(const char *text) {
 static const char key[] = "\"ring\":[";
 struct ring_entry e[RING_MAX];
 unsigned n = 0;
 const char *p = strstr(text, key);
 if (!p) return;
 p += sizeof key - 1;
 while (n < RING_MAX) {
  int used = 0;
  if (n && *p == ',') p++;
  if (sscanf(p, "{\"seq\":%llu,\"t\":%llu,\"since\":%llu,\"src\":%u,\"from\":%u,\"to\":%u,\"mm\":%u,\"gen\":%u}%n",
             &e[n].seq, &e[n].t, &e[n].since, &e[n].src, &e[n].from, &e[n].to, &e[n].mm, &e[n].gen, &used) != 8 || !used) break;
  p += used; n++;
 }
 if (n && e[0].seq > ring_cursor)
  ub_log("storage", UB_ALWAYS, "store ring: %llu entries not logged", e[0].seq - ring_cursor);
 for (unsigned i = 0; i < n; i++) {
  if (e[i].seq < ring_cursor) continue;
  ub_log("storage", UB_ALWAYS, "store ring: seq=%llu src=%s t=%llu since=%llu gen=%u %s -> %s mm=%u", e[i].seq, src_name(e[i].src),
         e[i].t, e[i].since, e[i].gen, media_name(e[i].from), media_name(e[i].to), e[i].mm);
  ring_cursor = e[i].seq + 1;
 }
}
#ifdef UB_HOST_TEST
void ub_engage_test_ring(const char *text);
void ub_engage_test_ring(const char *text) { ring_emit(text); }
#endif
static void ring_log(void) {
 static char text[12288];
 struct ub_bus_json j;
 if (store_state <= 0) return;
 ub_bus_json_init(&j, (uint8_t *)text, 0, sizeof text - 1);
 ub_store_dump(&store, &j);
 if (ring_hashed && j.hash == ring_hash) return;
 ring_hash = j.hash; ring_hashed = 1;
 text[j.pos < sizeof text - 1 ? j.pos : sizeof text - 1] = 0;
 ring_emit(text);
}

/* ---- the server's tables ---------------------------------------------------------------------- */
static uint16_t render(void *user, uint16_t topic, uint32_t *rev, uint8_t *body, uint16_t cap) {
 (void)user; (void)rev;
 if (topic == UB_SYS_TOPIC) return ub_sys_render(body, cap);
 if (topic == UB_STORE_TOPIC_STATE) return store_state > 0 ? ub_store_render_state(&store, topic, rev, body, cap) : 0;
 if (style_owner && topic == style_owner->bus->topic) return style_owner->bus->render(style_owner, body, cap);
 return 0;
}
/* engage ctl dump engage: SYSTEM, the store, then the modules' sections (pure). */
static void dump(void *user, struct ub_bus_json *j) {
 (void)user;
 ub_bus_json_begin(j, "system"); ub_sys_dump(j); ub_bus_json_end(j);
 if (store_state > 0) { ub_bus_json_begin(j, "store"); ub_store_dump(&store, j); ub_bus_json_end(j); }
 ub_bus_json_begin(j, "features");
 for (struct ub_module *const *mm = ub_modules; *mm; mm++) {
  struct ub_module *m = *mm;
  if (!m->bus || !m->bus->dump) continue;
  ub_bus_json_begin(j, m->id);
  m->bus->dump(m, j);
  ub_bus_json_end(j);
 }
 ub_bus_json_end(j);
}
static void add_op(const struct ub_bus_op *o, struct ub_module *m) {
 unsigned k = 0;
 while (k < op_count && ops[k].op != o->op) k++;
 if (k < op_count || op_count == OPS_MAX || (m && !m->bus->request)) {   /* a build defect: never served twice */
  if (!failed_once) ub_log("core", UB_ALWAYS, "engage.sock: op 0x%04x of %s is not served (%s)", (unsigned)o->op, m ? m->id : "engage",
         k < op_count ? "another owner has it" : op_count == OPS_MAX ? "op table full" : "no handler");
  return;
 }
 ops[op_count] = *o; owner[op_count] = m; op_count++;
}
static void tables(void) {
 static const struct ub_bus_op own[] = {
  {UB_SYS_SET_OPTION, UB_BUS_K_MUTATE, 0, UB_SYS_SET_OPTION_BYTES, UB_SYS_SET_OPTION_BYTES,
   UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_SETTING), 0},
  {UB_SYS_ACTION, UB_BUS_K_MUTATE, 0, UB_SYS_ACTION_BYTES, UB_SYS_ACTION_BYTES,
   UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_SETTING), 0},
  {UB_STORE_OP_GET, UB_BUS_K_QUERY, 0, UB_STORE_GET_HDR, UB_BUS_QUERY_BODY_MAX,
   UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_SETTING) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL), 0},
  /* bdplay's producer of SUBMEM and ENCODINGS: the user's sync save deferred in
   * its own family S1, the learned facts and the encoding choice family 0 */
  {UB_STORE_OP_COMMIT_SUBMEM, UB_BUS_K_MUTATE, UB_STORE_FAMILY_S1, UB_STORE_COMMIT_HDR, UB_BUS_MUTATE_BODY_MAX,
   UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY), UB_STORE_COMMIT_DEFER_MAX_MS},
  {UB_STORE_OP_STAGE_SUBMEM, UB_BUS_K_MUTATE, 0, UB_STORE_COMMIT_HDR, UB_BUS_MUTATE_BODY_MAX, UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY), 0},
  {UB_STORE_OP_STAGE_ENC, UB_BUS_K_MUTATE, 0, UB_STORE_COMMIT_HDR, UB_BUS_MUTATE_BODY_MAX, UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY), 0},
 };
 op_count = 0; style_owner = 0;
 for (unsigned i = 0; i < sizeof own / sizeof *own; i++) add_op(&own[i], 0);
 for (struct ub_module *const *mm = ub_modules; *mm; mm++) {
  struct ub_module *m = *mm;
  if (!m->bus) continue;
  for (unsigned i = 0; i < m->bus->op_count; i++) add_op(&m->bus->ops[i], m);
  if (m->bus->topic == UB_STYLE_TOPIC && m->bus->render && !style_owner) style_owner = m;
 }
 memset(topics, 0, sizeof topics);
 topics[UB_ENGAGE_TOPIC_RECEIPT].topic = UB_BUS_TOPIC_RECEIPT;
 topics[UB_ENGAGE_TOPIC_SYSTEM].topic = UB_SYS_TOPIC;
 topics[UB_ENGAGE_TOPIC_SYSTEM].roles = UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_SETTING) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL);
 topics[UB_ENGAGE_TOPIC_SYSTEM].render = render;
 topics[UB_ENGAGE_TOPIC_STORE_STATE].topic = UB_STORE_TOPIC_STATE;
 topics[UB_ENGAGE_TOPIC_STORE_STATE].roles = UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_SETTING) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL);
 topics[UB_ENGAGE_TOPIC_STORE_STATE].render = render;
 topics[UB_ENGAGE_TOPIC_STYLE].topic = UB_STYLE_TOPIC;
 /* bdplay's controller reads the saved look for TEXT here */
 topics[UB_ENGAGE_TOPIC_STYLE].roles = UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL);
 topics[UB_ENGAGE_TOPIC_STYLE].render = render;
}

/* ---- opening ------------------------------------------------------------------------------------ */
static int store_open(const struct ub_store_cfg *given) {
 struct ub_store_cfg c = *given;
 struct ub_store_state_hdr st;
 int raw = 0;
 if (store_state) return store_state > 0 ? 0 : -1;
 c.bus = &server;                 /* the STATE topic; publishing before engage.sock serves reaches nobody */
 if (!c.now) c.now = clock_ms;
 for (unsigned i = 0; i < c.raw_firmware_count; i++) if (c.raw_firmwares[i] == c.firmware) raw = 1;
 if (ub_store_open(&store, &c)) {
  store_state = -1;
  ub_log("storage", UB_ALWAYS, "the USB stick store is unavailable (%s not ours with mode 0700): the stick is neither read nor written", UB_STORE_DIR);
  return -1;
 }
 store_state = 1;
 ub_log("storage", UB_ALWAYS, "USB stick store open: storage set %u, raw reads %s, writes %s", (unsigned)c.firmware, raw ? "on" : "off (mode r)",
        ub_store_write_enabled(&store) ? "on" : "off on this firmware (applied, not saved to USB)");
 ub_store_status(&store, &st);
 ub_log("storage", UB_ALWAYS, "store start: media %s, media_gen %u", media_name(st.media_state), (unsigned)st.media_gen);
 ring_log();
 return 0;
}
/* engage's own open: the player's storage set and the gates write_gate.h keys on it. The
 * player's one path; a host test reaches it with its own tool (ub_engage_test_open_running). */
static int store_open_running(const uint8_t *tool, uint32_t tool_size) {
 struct ub_store_cfg cfg;
 ub_store_engage_cfg(&cfg, ub_storage_set_running());
 if (tool) { cfg.tool = tool; cfg.tool_size = tool_size; }
 return store_open(&cfg);
}
static int server_open(void) {
 struct ub_bus_server_cfg cfg;
 if (serving) return 0;
 retry_at = clock_ms(0) + 1000u;
 tables();
 memset(&cfg, 0, sizeof cfg);
 cfg.service = UB_BUS_SVC_ENGAGE; cfg.role = UB_BUS_ROLE_ENGAGE; cfg.sessions_max = 16;
 cfg.ops = ops; cfg.op_count = op_count;
 cfg.topics = topics; cfg.topic_count = UB_ENGAGE_TOPIC_COUNT;
 cfg.dump = dump; cfg.now = clock_ms;
 if (ub_bus_server_open(&server, &cfg)) {
  if (!failed_once) ub_log("core", UB_ALWAYS, "engage.sock is not served yet (bus directory or bind lock): tried again every second; Helper's menus wait");
  failed_once = 1;
  return -1;
 }
 serving = 1;
 ub_log("core", UB_ALWAYS, "engage.sock served (%u ops, %u topics)", op_count, (unsigned)UB_ENGAGE_TOPIC_COUNT);
 return 0;
}
/* The server first: the store publishes its STATE topic on it from ub_store_open on, and a server
 * is the owner thread's object from its first open, served or not (a failed open is tried again
 * from the wait; what is published before it serves reaches nobody). */
int ub_engage_bus_open(void) {
 static int sys_ready;
 int rc;
 if (!sys_ready) { ub_sys_init(); sys_ready = 1; }
 rc = server_open();
#ifndef UB_HOST_TEST
 if (!store_state) store_open_running(0, 0);
#endif
 return rc;
}
#ifdef UB_HOST_TEST
int ub_engage_test_open(const struct ub_store_cfg *cfg) {
 static int sys_ready;
 int rc;
 if (!sys_ready) { ub_sys_init(); sys_ready = 1; }
 rc = server_open();
 if (cfg) store_open(cfg);
 return rc;
}
int ub_engage_test_open_running(const uint8_t *tool, uint32_t tool_size) {
 int rc = ub_engage_test_open(0);
 if (!store_state) store_open_running(tool, tool_size);
 return rc;
}
void ub_engage_bus_close(void) {
 if (serving) ub_bus_server_close(&server);
 if (store_state > 0) ub_store_close(&store);
 serving = 0; failed_once = 0; op_count = 0; store_state = 0; kicked_count = 0; unavailable_fence = 0;
 memset(domains, 0, sizeof domains);
 ring_cursor = 0; ring_hash = 0; ring_hashed = 0;
}
#endif

/* ---- the store, for engage's owners -------------------------------------------------------------- */
struct ub_store *ub_engage_store(void) { return store_state > 0 ? &store : 0; }
int ub_engage_submit(struct ub_store_job_spec *spec, struct ub_engage_job *job, uint32_t *id) {
 uint32_t local;
 if (store_state <= 0) return -1;
 spec->user = job;
 return ub_store_submit(&store, spec, id ? id : &local);
}
int ub_engage_domain(const struct ub_store_domain *d, void (*on_event)(void *, const struct ub_store_event *)) {
 if (!d || d->id >= UB_STORE_D_MAX || domains[d->id].d) return -1;
 if (store_state < 0) { domains[d->id].d = d; domains[d->id].on_event = on_event; return 0; }   /* settled by the fence below */
 if (store_state <= 0) return -1;
 if (ub_store_domain_add(&store, d)) return -1;
 domains[d->id].d = d; domains[d->id].on_event = on_event;
 return 0;
}
void ub_engage_changed(uint8_t domain, unsigned urgency) {
 if (store_state > 0) ub_store_changed(&store, domain, urgency);
 else if (store_state < 0 && domain < UB_STORE_D_MAX && domains[domain].d) unavailable_fence |= 1u << domain;
}
int ub_engage_write_enabled(void) { return store_state > 0 && ub_store_write_enabled(&store); }
void ub_engage_status(struct ub_store_state_hdr *out) {
 if (store_state > 0) ub_store_status(&store, out); else memset(out, 0, sizeof *out);
}
int ub_engage_in_store_event(void) { return in_store_event; }
void ub_engage_vitals(struct ub_engage_vitals *out) {
 struct ub_store_state_hdr st;
 struct ub_bus_watch w[UB_BUS_WATCH_MAX];
 unsigned n = serving ? ub_bus_server_watch(&server, w, UB_BUS_WATCH_MAX) : 0;
 ub_engage_status(&st);
 out->media = store_state > 0 ? media_name(st.media_state) : "unavailable";
 out->media_gen = st.media_gen;
 out->sessions = n ? n - 1 : 0;                  /* the listening socket is the first entry */
}
#ifndef UB_KERNEL_NOTES
#define UB_KERNEL_NOTES "/sys/kernel/notes"
#endif
/* The kernel's GNU build id (type 3, name "GNU") as lowercase hex from its notes, as storage_set.c
 * reads it for the storage set; out "" when the blob is not exactly that. */
static void kernel_build_id(char out[UB_STORAGE_SET_ID_MAX]) {
 unsigned char notes[1024];
 size_t n = 0, off = 0, id = 0, id_len = 0;
 unsigned ids = 0;
 ssize_t got = 0;
 int fd = open(UB_KERNEL_NOTES, O_RDONLY | O_CLOEXEC | O_NOCTTY);
 out[0] = 0;
 if (fd < 0) return;
 while (n < sizeof notes && ((got = read(fd, notes + n, sizeof notes - n)) > 0 || (got < 0 && errno == EINTR))) if (got > 0) n += (size_t)got;
 close(fd);
 if (got < 0 || n == sizeof notes) return;
 while (off < n) {
  uint32_t namesz, descsz, type;
  size_t name, desc, next;
  if (n - off < 12) return;
  memcpy(&namesz, notes + off, 4); memcpy(&descsz, notes + off + 4, 4); memcpy(&type, notes + off + 8, 4);   /* little-endian on both */
  if (namesz > n || descsz > n) return;
  name = off + 12; desc = name + ((namesz + 3u) & ~3u); next = desc + ((descsz + 3u) & ~3u);
  if (next > n) return;
  if (type == 3 && namesz == 4 && !memcmp(notes + name, "GNU", 4)) { ids++; id = desc; id_len = descsz; }
  off = next;
 }
 if (ids != 1 || !id_len || id_len * 2 >= UB_STORAGE_SET_ID_MAX) return;
 for (size_t i = 0; i < id_len; i++) snprintf(out + 2 * i, 3, "%02x", notes[id + i]);
}
const char *ub_engage_firmware(void) {
 static const char *label;
 char id[UB_STORAGE_SET_ID_MAX];
 if (label) return label;
 label = "unknown";
 kernel_build_id(id);
 for (unsigned i = 0; id[0] && i < ub_storage_set_row_count; i++)
  if (!strcmp(ub_storage_set_rows[i].build_id, id)) { label = ub_storage_set_rows[i].label; break; }
 return label;
}
int ub_engage_gen_current(uint32_t gen) {
 struct ub_store_state_hdr st;
 if (!gen) return 0;
 ub_engage_status(&st);
 return st.media_gen == gen;
}

/* ---- handlers ----------------------------------------------------------------------------------- */
void ub_engage_kick(struct ub_module *m) {
 if (!m || !m->bus || !m->bus->pass) return;
 for (unsigned i = 0; i < kicked_count; i++) if (kicked[i] == m) return;
 if (kicked_count < MODULES_MAX) kicked[kicked_count++] = m;
}
void ub_engage_publish(uint16_t topic) { if (serving) ub_bus_publish(&server, topic); }
int ub_engage_settle(const struct ub_bus_ref *ref, uint8_t outcome, int32_t result, int32_t detail, int32_t value) {
 return serving ? ub_bus_settle(&server, ref, outcome, result, detail, value) : 0;
}

static void bus_event(const struct ub_bus_server_event *ev) {
 const struct ub_bus_op *op;
 if (ev->kind == UB_BUS_SEV_SESSION) {   /* SYSTEM and STYLE keep nothing per session (family 0) */
  if (store_state > 0) ub_store_on_session(&store, ev->session, &ev->peer, ev->end);
  return;
 }
 if (ev->kind != UB_BUS_SEV_REQUEST) return;
 op = ub_bus_call_op(ev->call);
 for (unsigned k = 0; k < op_count; k++) {
  if (ops[k].op != op->op) continue;
  if (owner[k]) owner[k]->bus->request(owner[k], ev->call);
  else if (UB_BUS_FAMILY(op->op) == UB_BUS_FAMILY_STORE) {   /* GET, the COMMIT and the STAGEs: the store's */
   if (store_state > 0) ub_store_on_request(&store, ev->call);
   else if (op->kind == UB_BUS_K_QUERY) ub_bus_busy(ev->call, 1000);
   else ub_bus_refuse(ev->call, UB_STORE_R_DOMAIN);   /* no store in this engage: never admitted, never applied */
  } else ub_sys_on_request(ev->call);
  return;
 }
}
static void store_event(const struct ub_store_event *ev) {
 in_store_event = 1;
 if (ev->kind == UB_STORE_EV_JOB_BETWEEN || ev->kind == UB_STORE_EV_JOB_DONE) {
  struct ub_engage_job *j = ev->u.job.user;
  if (j && j->on_event) j->on_event(j, ev);
  else if (ev->kind == UB_STORE_EV_JOB_BETWEEN) ub_store_continue(&store, ev->u.job.job_id, UB_STORE_CONT_DONE, 0, 0);
 } else if (ev->domain < UB_STORE_D_MAX && domains[ev->domain].on_event) domains[ev->domain].on_event(0, ev);
 in_store_event = 0;
}
/* Drain to quiescence: the store to zero, then the bus to zero, then the module passes a handler
 * asked for, again until a whole pass yields nothing. The SYSTEM topic is
 * published once per pass when it changed. */
static void drain(void) {
 for (;;) {
  struct ub_store_event sev;
  struct ub_bus_server_event bev;
  int any = 0;
  if (store_state > 0) while (ub_store_next(&store, &sev)) { any = 1; store_event(&sev); }
  while (unavailable_fence) {
   unsigned dom = 0;
   while (!(unavailable_fence & (1u << dom))) dom++;
   unavailable_fence &= ~(1u << dom);
   memset(&sev, 0, sizeof sev);
   sev.kind = UB_STORE_EV_DOMAIN_SETTLED; sev.domain = (uint8_t)dom;
   sev.u.settled.saved = UB_STORE_NOT_SAVED; sev.u.settled.reason = UB_STORE_W_NO_TOOL;
   store_event(&sev); any = 1;
  }
  if (ub_sys_take_dirty() && serving) { ub_bus_publish(&server, UB_SYS_TOPIC); any = 1; }
  if (serving) while (ub_bus_server_next(&server, &bev)) { any = 1; bus_event(&bev); }
  while (kicked_count) {   /* the module passes, outside every handler */
   struct ub_module *m = kicked[--kicked_count];
   m->bus->pass(m);
   any = 1;
  }
  if (!any) break;
 }
 ring_log();
}

void ub_engage_idle(unsigned ms) {
 uint64_t end = clock_ms(0) + ms, now;
 do {
  struct ub_bus_watch w[UB_BUS_WATCH_MAX + 1];
  struct pollfd p[UB_BUS_WATCH_MAX + 1];
  unsigned n = 0, nb = 0;
  uint64_t wait;
  now = clock_ms(0);
  if (!serving && now >= retry_at) server_open();
  wait = now < end ? end - now : 0;
  if (!serving && retry_at > now && retry_at - now < wait) wait = retry_at - now;   /* wake for the next try */
  if (serving) {
   uint64_t due = ub_bus_server_deadline(&server);
   nb = ub_bus_server_watch(&server, w, UB_BUS_WATCH_MAX);
   if (due <= now) wait = 0; else if (due - now < wait) wait = due - now;
  }
  n = nb;
  if (store_state > 0) {
   uint64_t due = ub_store_deadline(&store);
   n += ub_store_watch(&store, w + nb, 1);
   if (due <= now) wait = 0; else if (due - now < wait) wait = due - now;
  }
  for (unsigned i = 0; i < n; i++) { p[i].fd = w[i].fd; p[i].events = w[i].events; p[i].revents = 0; }
  if (n) { if (poll(p, n, (int)wait) < 0) for (unsigned i = 0; i < n; i++) p[i].revents = 0; }
  else if (wait) ub_sleep_ms((unsigned)wait);
  for (unsigned i = 0; i < n; i++) {
   if (!p[i].revents) continue;
   if (i < nb) ub_bus_server_dispatch(&server, p[i].fd, p[i].revents);
   else ub_store_dispatch(&store, p[i].fd, p[i].revents);
  }
  now = clock_ms(0);
  if (serving && ub_bus_server_deadline(&server) <= now) ub_bus_server_tick(&server);
  if (store_state > 0 && ub_store_deadline(&store) <= now) ub_store_tick(&store);
  drain();
  now = clock_ms(0);
 } while (now < end);
}
