/* platform/store/store.c through its pull API, with a scripted ufs (store_fake_ufs.c), a fake bus, a
 * fake clock and test domains. The cases: S1-S8, M1-M6, M8, D1, D2, D4, D7, D8b, D10, C1 with the
 * gate closed, G1; the ruling's R-1 (engage never blocks on the disk), R-2 (pull lifetime, re-entry,
 * disjoint RAM paths), R-3 (no queue overrun on T6), R-4 (stale attachment evidence), R-5 (the record
 * state machine), R-7 (MM_RAW fallback, T2 refresh priority, immediate fence) and R-8's pure-hook trap.
 * The raw gate: S1 the raw gate off (no probe, no mode v, reads at once, writes W_GATE), S2 the raw
 * and write lists apart (write => raw), S3 the one lock inode (created at open, a pre-created one kept,
 * never unlinked), O2 owned destinations at submit and at domain registration.
 * Not here: M7 beyond R-7, D3, D5, D6, D8, D9, D11-D14, C2, C3, G2, G3, L1 (domain code and engage
 * wiring are the build's). engage's side never opens /dev/sdX: the world's /dev/sdX is a FIFO,
 * so an open would hang the test. Runs in a private /tmp (bwrap). */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "platform/store/store.h"
/* O1: the destinations (hostkey.h's macros come from the compiler's macro dump of that header,
 * store_jobs.py: the header compiles only inside the SSH module; the others are each owner's own
 * spelling of its file: the log module's two names, the domains' targets) */
#include "features/subtitles/helper/subtitle_memory.h"
#include "features/subtitles/helper/encoding_memory.h"
#ifndef STICK_HOSTKEY
#error "store_jobs.py passes hostkey.h's STICK_HOSTKEY macros (-include)"
#endif

extern const char *ub_store_root;
static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL store_core_test:%d: %s\n", __LINE__, #c); failures++; } } while (0)
/* cases: UB820_TEST_CASE runs only the named ones (the mutation runner), each under a watchdog */
#define UB_CASE_TEST "store_core_test"
#include "tests/ub_test_case.h"
#define W "/tmp/w"
#define RAM UB_UFS_RAM_PREFIX

/* ---- clock ---------------------------------------------------------------------------------- */
static uint64_t skew;
static int manual;                              /* the store's clock moves only when the test moves it */
static uint64_t manual_ms;
static uint64_t real_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u; }
static uint64_t fake_now(void *ctx) { (void)ctx; return manual ? manual_ms : real_ms() + skew; }

/* ---- the fake bus ------------------------------------------------------------------------------ */
struct ub_bus_call { struct ub_bus_op op; uint32_t session, seq; const uint8_t *body; uint16_t len; int answered, kind; int32_t result; uint32_t aux; uint8_t ans[UB_STORE_ANSWER_HDR + UB_STORE_VALUE_MAX]; uint16_t ans_len; struct ub_bus_ref ref; int busy_turn, done_rc; };
static struct ub_bus_server fake_server;
static int publishes, reaps;
static struct { struct ub_bus_ref ref; uint8_t outcome; int32_t result, detail, value; } settles[64];
static int nsettles;
void ub_bus_publish(struct ub_bus_server *s, uint16_t topic) { (void)s; (void)topic; publishes++; }
const struct ub_bus_op *ub_bus_call_op(const struct ub_bus_call *c) { return &c->op; }
const struct ub_bus_peer *ub_bus_call_peer(const struct ub_bus_call *c) { (void)c; return 0; }
uint32_t ub_bus_call_session(const struct ub_bus_call *c) { return c->session; }
uint32_t ub_bus_call_seq(const struct ub_bus_call *c) { return c->seq; }
const uint8_t *ub_bus_call_body(const struct ub_bus_call *c, uint16_t *len) { *len = c->len; return c->body; }
struct ub_bus_ref ub_bus_call_pending(const struct ub_bus_call *c) { struct ub_bus_ref r = {0, 0, 0, 0, 0}; (void)c; return r; }
int ub_bus_done(struct ub_bus_call *c, int32_t result, const void *body, uint16_t len) {
 if (c->done_rc) return c->done_rc;                      /* K7: -1 already answered (nothing sent) */
 if (c->busy_turn) { c->answered = 'B'; return 1; }
 c->answered = 'D'; c->result = result; if (len) memcpy(c->ans, body, len); c->ans_len = len; return 0;
}
static uint32_t next_ref = 1;
int ub_bus_defer(struct ub_bus_call *c, uint32_t deadline_ms, struct ub_bus_ref *ref) {
 if (c->busy_turn) { c->answered = 'B'; return 1; }
 c->answered = 'F'; c->aux = deadline_ms; ref->session = c->session; ref->gen = next_ref++; ref->seq = c->seq; ref->family = 1; ref->reserved = 0;
 c->ref = *ref;
 return 0;
}
int ub_bus_busy(struct ub_bus_call *c, uint32_t retry_ms) { c->answered = 'B'; c->aux = retry_ms; return 0; }
int ub_bus_refuse(struct ub_bus_call *c, int32_t result) { c->answered = 'R'; c->result = result; return 0; }
int ub_bus_answer(struct ub_bus_call *c, int32_t result, uint32_t aux, const void *body, uint16_t len) {
 c->answered = 'A'; c->result = result; c->aux = aux; if (len) memcpy(c->ans, body, len); c->ans_len = len; return 0;
}
int ub_bus_settle(struct ub_bus_server *s, const struct ub_bus_ref *ref, uint8_t outcome, int32_t result, int32_t detail, int32_t value) {
 (void)s;
 if (nsettles < 64) { settles[nsettles].ref = *ref; settles[nsettles].outcome = outcome; settles[nsettles].result = result; settles[nsettles].detail = detail; settles[nsettles].value = value; }
 nsettles++;
 return 1;
}
void ub_bus_blob_reap(void) { reaps++; }
/* the store's dump renders through the real platform/bus/json.c (linked): the ring is asserted on it */
static int settled_with(uint32_t gen_id, int32_t *result, int32_t *detail) {
 for (int i = 0; i < nsettles && i < 64; i++) if (settles[i].ref.gen == gen_id) { if (result) *result = settles[i].result; if (detail) *detail = settles[i].detail; return 1; }
 return 0;
}

/* ---- a test domain: "k=v" lines, overlay entries with freeze marks ------------------------------------ */
static struct ub_store S;
struct kv {
 struct ub_store_domain d;
 struct { char k[16], v[32], fv[32]; uint32_t mark, fmark; int used; } ov[16];   /* fv: the value a freeze copied (M2) */
 uint32_t marks;
 int viewed_calls, viewed_current, viewed_verified, viewed_source, settled_calls, last_saved, last_reason, stale_calls;
 uint32_t last_mark, viewed_gen;
 char view[512], staged_k[4][16], staged_v[4][32];
 int nstaged, check_calls, apply_calls, covered_calls, covered_ret, covered_reenter, covered_close, cover_override;
 unsigned cover_n, covered_last_n;
 uint32_t rev[16];                      /* a revision per unit (slot), bumped by every stage */
 int compose_calls, compose_source, reenter, reenter_rc;
 void (*compose_cb)(void);              /* B17: runs inside compose */
 uint32_t settled_gen, cur_gens[16];    /* the last settlement's media_gen; the gens of current views */
 int ncur;
 struct { uint32_t mark, gen; int saved, reason; } sets[16];   /* every settlement, in order */
 int nsets;
};
static struct kv *doms[UB_STORE_D_MAX];
static uint32_t kv_freeze(void *u) {
 struct kv *k = u;
 k->marks++;
 for (int i = 0; i < 16; i++) if (k->ov[i].used && !k->ov[i].mark) { k->ov[i].mark = k->ov[i].fmark = k->marks; memcpy(k->ov[i].fv, k->ov[i].v, sizeof k->ov[i].fv); }
 return k->marks;
}
static int kv_set(struct kv *k, const char *key, const char *v) {
 int slot = -1;
 for (int i = 0; i < 16; i++) if (k->ov[i].used && !strcmp(k->ov[i].k, key)) slot = i;
 if (slot < 0) for (int i = 0; i < 16 && slot < 0; i++) if (!k->ov[i].used) slot = i;
 if (!k->ov[slot].used) k->ov[slot].fmark = 0;            /* a new entry has no frozen copy */
 snprintf(k->ov[slot].k, 16, "%s", key); snprintf(k->ov[slot].v, 32, "%s", v); k->ov[slot].mark = 0; k->ov[slot].used = 1;
 k->rev[slot]++;
 return slot;
}
static int kv_compose(void *u, uint32_t mark, const uint8_t *base, uint32_t n, int source, uint8_t *out, uint32_t cap, uint32_t *used) {
 struct kv *k = u;
 char text[1024] = {0}, res[1024] = {0};
 k->compose_calls++; k->compose_source = source;
 if (k->compose_cb) k->compose_cb();
 if (k->reenter) {                                       /* R-8: a hook that calls back into the store */
  struct ub_store_job_spec sp; memset(&sp, 0, sizeof sp);
  sp.run_count = 1; sp.op_count = 1; sp.ops[0] = (struct ub_store_op){UB_UFS_OP_PROBE, 0, 0, 0, 0, 0};
  k->reenter_rc = ub_store_submit(&S, &sp, 0);
 }
 memcpy(text, base, n < sizeof text - 1 ? n : sizeof text - 1);
 for (char *l = strtok(text, "\n"); l; l = strtok(0, "\n")) {
  int over = 0;
  for (int i = 0; i < 16; i++) if (k->ov[i].used && k->ov[i].fmark && k->ov[i].fmark <= mark && !strncmp(l, k->ov[i].k, strlen(k->ov[i].k)) && l[strlen(k->ov[i].k)] == '=') over = 1;
  if (!over) { strcat(res, l); strcat(res, "\n"); }
 }
 for (int i = 0; i < 16; i++) if (k->ov[i].used && k->ov[i].fmark && k->ov[i].fmark <= mark) { strcat(res, k->ov[i].k); strcat(res, "="); strcat(res, k->ov[i].fv); strcat(res, "\n"); }
 *used = (uint32_t)strlen(res);
 if (*used > cap) return -1;
 memcpy(out, res, *used);
 if (k->d.kind == UB_STORE_K_DOCUMENT && n && (n != *used || memcmp(base, res, n))) return 2;
 return n == *used && !memcmp(base, res, n) ? 1 : 0;
}
static int kv_lookup(void *u, const uint8_t *key, uint16_t len, int current, uint8_t *out, uint16_t cap) {
 struct kv *k = u;
 (void)key; (void)len;
 snprintf((char *)out, cap, "%s", current ? k->view : "defaults");
 return (int)strlen((char *)out);
}
/* a delta is "k=v" or up to four of them joined by ';' */
static int kv_admit_check(void *u, const uint8_t *delta, uint16_t len, const struct ub_bus_media_ref *o) {
 struct kv *k = u;
 const char *p = (const char *)delta, *end = p + len;
 (void)o;
 k->check_calls++;
 if (len > 80) return UB_STORE_R_DELTA;
 k->nstaged = 0;
 while (p < end) {
  const char *semi = memchr(p, ';', (size_t)(end - p)), *stop = semi ? semi : end, *eq = memchr(p, '=', (size_t)(stop - p));
  if (!eq || k->nstaged == 4) return UB_STORE_R_DELTA;
  snprintf(k->staged_k[k->nstaged], 16, "%.*s", (int)(eq - p), p);
  snprintf(k->staged_v[k->nstaged], 32, "%.*s", (int)(stop - eq - 1), eq + 1);
  k->nstaged++;
  p = semi ? semi + 1 : end;
 }
 return k->nstaged ? 0 : UB_STORE_R_DELTA;
}
static unsigned kv_admit_apply(void *u, struct ub_store_cover cover[UB_STORE_COVER_MAX]) {
 struct kv *k = u;
 k->apply_calls++;
 for (int i = 0; i < k->nstaged; i++) {
  int slot = kv_set(k, k->staged_k[i], k->staged_v[i]);
  cover[i].unit = (uint32_t)slot; cover[i].revision = k->rev[slot];
 }
 return k->cover_override ? k->cover_n : (unsigned)k->nstaged;
}
static int kv_covered(void *u, const struct ub_store_cover *cover, unsigned n) {
 struct kv *k = u;
 k->covered_calls++; k->covered_last_n = n;
 if (k->covered_reenter) ub_store_changed(&S, k->d.id, UB_STORE_NOW);   /* K16: a hook calling back into the store */
 if (k->covered_close) ub_store_close(&S);                               /* K16: ... or closing it */
 if (k->covered_ret) return k->covered_ret;
 for (unsigned i = 0; i < n; i++) if (cover[i].unit >= 16 || k->rev[cover[i].unit] != cover[i].revision) return 0;
 return 1;
}
static void kv_init(struct kv *k, uint8_t id, const char *target, const char *legacy, const char *before) {
 memset(k, 0, sizeof *k);
 k->d.id = id; k->d.kind = before ? UB_STORE_K_DOCUMENT : UB_STORE_K_OVERLAY;
 k->d.target = target; k->d.legacy = legacy; k->d.before = before;
 k->d.max_bytes = 4096; k->d.debounce_ms = 5000; k->d.user = k;
 k->d.freeze = kv_freeze; k->d.compose = kv_compose;
 k->d.lookup = kv_lookup; k->d.admit_check = kv_admit_check; k->d.admit_apply = kv_admit_apply; k->d.covered = kv_covered;
}
static void dom_add(struct kv *k) { CHECK(ub_store_domain_add(&S, &k->d) == 0); doms[k->d.id] = k; }

/* ---- explicit jobs and their events ---------------------------------------------------------------------- */
struct tj {                     /* a test job: its owner's state */
 int done, between_calls, decision;           /* decision for JOB_BETWEEN: -1 none (leave it unanswered) */
 struct ub_store_result res, run1;
 uint32_t id;
 char saw[64];
 const char *peek;              /* a RAM file to read inside JOB_DONE */
 struct ub_store_op ops2[UB_UFS_OPS_MAX]; uint8_t n2;
 void (*on_done)(struct tj *j);
 void (*on_between)(struct tj *j);  /* B15: runs in the JOB_BETWEEN handler before the answer */
};
static int total_done;
static uint32_t done_order[32]; static int ndone_order;
static int stale_events, viewed_events;
static uint8_t settled_order[16]; static int nsettled_order;
static void handle(const struct ub_store_event *ev) {
 if (ev->kind == UB_STORE_EV_DOMAIN_VIEWED) {
  struct kv *k = doms[ev->domain];
  viewed_events++;
  if (!k) return;
  k->viewed_calls++; k->viewed_current = ev->u.view.media_gen != 0; k->viewed_gen = ev->u.view.media_gen;
  if (!ev->u.view.media_gen) { k->stale_calls++; stale_events++; return; }
  k->viewed_verified = ev->verified; k->viewed_source = ev->source;
  if (k->ncur < 16) k->cur_gens[k->ncur++] = ev->u.view.media_gen;
  memset(k->view, 0, sizeof k->view);
  if (ev->u.view.bytes && ev->u.view.n) memcpy(k->view, ev->u.view.bytes, ev->u.view.n < sizeof k->view - 1 ? ev->u.view.n : sizeof k->view - 1);
 } else if (ev->kind == UB_STORE_EV_DOMAIN_SETTLED) {
  struct kv *k = doms[ev->domain];
  if (!k) return;
  k->settled_calls++; k->last_saved = ev->u.settled.saved; k->last_reason = ev->u.settled.reason; k->last_mark = ev->u.settled.mark;
  k->settled_gen = ev->u.settled.media_gen;
  if (k->nsets < 16) { k->sets[k->nsets].mark = ev->u.settled.mark; k->sets[k->nsets].gen = ev->u.settled.media_gen;
                       k->sets[k->nsets].saved = ev->u.settled.saved; k->sets[k->nsets].reason = ev->u.settled.reason; k->nsets++; }
  if (nsettled_order < 16) settled_order[nsettled_order++] = ev->domain;
  if (ev->u.settled.saved == UB_STORE_SAVED)
   for (int i = 0; i < 16; i++) if (k->ov[i].used && k->ov[i].mark && k->ov[i].mark <= ev->u.settled.mark) k->ov[i].used = 0;
 } else if (ev->kind == UB_STORE_EV_JOB_BETWEEN) {
  struct tj *j = ev->u.job.user;
  j->between_calls++; j->run1 = ev->u.job.res;
  if (j->on_between) j->on_between(j);
  if (j->decision >= 0) ub_store_continue(&S, ev->u.job.job_id, j->decision, j->ops2, j->n2);
 } else if (ev->kind == UB_STORE_EV_JOB_DONE) {
  struct tj *j = ev->u.job.user;
  j->done++; j->res = ev->u.job.res; total_done++;
  if (ndone_order < 32) done_order[ndone_order++] = ev->u.job.job_id;
  if (j->peek) {
   FILE *f = fopen(j->peek, "r");
   j->saw[0] = 0;
   if (f) { if (!fgets(j->saw, sizeof j->saw, f)) j->saw[0] = 0; fclose(f); }
  }
  if (j->on_done) j->on_done(j);
 }
}
/* engage's drain of the store's events. A drain that never empties is a store that spins: stop at once. */
#define DRAIN_MAX 100000u
static void drive(void) {
 struct ub_store_event ev;
 unsigned n = 0;
 while (ub_store_next(&S, &ev)) {
  if (++n > DRAIN_MAX) {
   printf("FAIL store_core_test: watchdog: case %s: more than %u events in one drain (the store spins)\n",
          ub_case_now ? ub_case_now : "?", DRAIN_MAX);
   _exit(70);
  }
  handle(&ev);
 }
}

/* ---- the world: sysfs under /tmp/w (its /dev/sdX a FIFO: engage must never open it); the fake stick ---- */
static int sh(const char *fmt, ...) { char c[800]; va_list ap; va_start(ap, fmt); vsnprintf(c, sizeof c, fmt, ap); va_end(ap); return system(c); }
static void disk(char letter, unsigned host) {
 char p[128];
 sh("mkdir -p " W "/sys/block/sd%c " W "/dev", letter);
 snprintf(p, sizeof p, W "/sys/block/sd%c/device", letter); unlink(p);
 { char l[64]; snprintf(l, sizeof l, "../../../%u:0:0:0", host); if (symlink(l, p)) perror("symlink"); }
 sh("echo 75000 > " W "/sys/block/sd%c/size", letter);
 snprintf(p, sizeof p, W "/dev/sd%c", letter); unlink(p);
 if (mkfifo(p, 0600)) perror("mkfifo");                 /* engage opening it would block: R-1 */
}
static void undisk(char letter) { sh("rm -rf " W "/sys/block/sd%c " W "/dev/sd%c", letter, letter); }
static void plan(const char *lines) { FILE *f = fopen("/tmp/fake/plan", "w"); fputs(lines, f); fclose(f); unlink("/tmp/fake/count"); }
static int log_has(const char *needle) {
 char line[1500]; int hit = 0; FILE *f = fopen("/tmp/fake/log", "r");
 while (f && fgets(line, sizeof line, f)) if (strstr(line, needle)) hit++;
 if (f) fclose(f);
 return hit;
}
/* The index (0-based line) of the first log line holding all of a and b after line `from`, or -1. */
static int log_line(int from, const char *a, const char *b) {
 char line[1500]; int i = 0, at = -1; FILE *f = fopen("/tmp/fake/log", "r");
 while (f && fgets(line, sizeof line, f)) { if (i > from && strstr(line, a) && (!b || strstr(line, b))) { at = i; break; } i++; }
 if (f) fclose(f);
 return at;
}
static void stick(const char *rel, const char *text) {
 char p[300]; FILE *f;
 snprintf(p, sizeof p, "/tmp/fake/stick/%s", rel);
 sh("mkdir -p \"$(dirname '%s')\"", p);
 f = fopen(p, "w"); fputs(text, f); fclose(f);
}
static int stick_is(const char *rel, const char *text) {
 char p[300], b[1024] = {0}; FILE *f;
 snprintf(p, sizeof p, "/tmp/fake/stick/%s", rel);
 f = fopen(p, "r"); if (!f) return 0;
 if (fread(b, 1, sizeof b - 1, f)) {} fclose(f);
 return !strcmp(b, text);
}
static void ram(const char *name, const char *text) { sh("printf '%%s' '%s' > " RAM "%s", text, name); }

static uint8_t *tool; static uint32_t tool_size;
static const uint32_t gate_open[] = {7};
static int raw_list = 1;                       /* the raw gate (E1 passed) for firmware 7; the raw-gate tests clear it */
static void open_store(int write_gate) {
 struct ub_store_cfg cfg;
 memset(&cfg, 0, sizeof cfg);
 cfg.firmware = 7; cfg.write_firmwares = gate_open; cfg.write_firmware_count = write_gate ? 1 : 0;
 cfg.raw_firmwares = gate_open; cfg.raw_firmware_count = raw_list ? 1 : 0;
 cfg.tool = tool; cfg.tool_size = tool_size; cfg.bus = &fake_server; cfg.now = fake_now;
 CHECK(ub_store_open(&S, &cfg) == 0);
}
static int store_opened;
static struct ub_store_state_hdr state(void);
static void reset(int write_gate) {
 /* the previous world drains first: no child of an earlier test may outlive it (it would log into, and
  * take a plan line of, the next world). The old store is closed, never run again (its domains and jobs may
  * live in a finished test's stack frame); a child still running holds usb_owner.lock, so the world is
  * drained exactly when a fresh description can take that lock. */
 manual = 0;
 ub_store_close(&S);
 if (store_opened) {
  sh("touch /tmp/fake/release");                         /* the old world's holds end */
  for (int i = 0; i < 500; i++) {
   int fd = open(UB_STORE_LOCK, O_RDWR | O_CLOEXEC), free_now = fd < 0;
   if (fd >= 0) { free_now = !flock(fd, LOCK_EX | LOCK_NB); close(fd); }
   if (free_now) break;
   usleep(10000);
  }
 }
 store_opened = 1;
 sh("rm -rf " W " /tmp/fake /tmp/.ub820 && mkdir -p /tmp/fake/stick/sub /tmp/.ub820 && chmod 700 /tmp/.ub820");
 disk('a', 0);
 plan("");
 memset(doms, 0, sizeof doms);
 nsettles = 0; skew = 0; total_done = 0; ndone_order = 0; stale_events = 0; viewed_events = 0; nsettled_order = 0;
 manual = 0;
 open_store(write_gate);
}
/* engage's loop for up to ms of real time or until *until is set. */
static void pump(int ms, volatile int *until) {
 uint64_t end = real_ms() + (uint64_t)ms;
 drive();
 while (real_ms() < end && !(until && *until)) {
  struct ub_bus_watch w[2];
  struct pollfd p[2];
  unsigned n = ub_store_watch(&S, w, 2);
  for (unsigned i = 0; i < n; i++) { p[i].fd = w[i].fd; p[i].events = w[i].events; p[i].revents = 0; }
  if (n) poll(p, n, 10); else usleep(5000);
  for (unsigned i = 0; i < n; i++) if (p[i].revents) ub_store_dispatch(&S, p[i].fd, p[i].revents);
  ub_store_tick(&S);
  drive();
 }
}
static struct ub_store_state_hdr state(void) { struct ub_store_state_hdr h; ub_store_status(&S, &h); return h; }
static int wait_state(uint8_t want, int ms) { for (int i = 0; i < ms / 20; i++) { pump(20, 0); if (state().media_state == want) return 1; } return state().media_state == want; }

static uint32_t submit_read(struct tj *j, const char *stickp, const char *ramname, int startup) {
 struct ub_store_job_spec sp;
 char r[200];
 uint32_t id = 0;
 memset(&sp, 0, sizeof sp);
 snprintf(r, sizeof r, RAM "%s", ramname);
 sp.kind = UB_STORE_J_READ; sp.startup = (uint8_t)startup; sp.run_count = 1; sp.op_count = 1; sp.user = j;
 sp.ops[0] = (struct ub_store_op){UB_UFS_OP_LOAD, 0, 0, 0, stickp, r};
 if (ub_store_submit(&S, &sp, &id)) return 0;
 j->id = id;
 return id;
}
static int submit_write(struct tj *j, const char *ramname, const char *stickp) {
 struct ub_store_job_spec sp;
 char r[200];
 memset(&sp, 0, sizeof sp);
 snprintf(r, sizeof r, RAM "%s", ramname);
 sp.kind = UB_STORE_J_COMPOSED; sp.run_count = 1; sp.op_count = 1; sp.user = j;
 sp.ops[0] = (struct ub_store_op){UB_UFS_OP_WRITE, 0, 0, 0, stickp, r};
 return ub_store_submit(&S, &sp, &j->id);
}
#define MENU "/mnt/usb/sub/ub820_menu.cfg"
static void tj_init(struct tj *j) { memset(j, 0, sizeof *j); j->decision = -1; }

/* ---- S, C, G: the slot and classification ------------------------------------------------------------------ */
static void s_slot_and_classification(void) {
 struct tj j;
 /* M5/M1: start below VERIFIED; the first probe discovers and verifies */
 reset(1);
 CHECK(state().media_state == UB_STORE_M_READABLE && state().media_gen == 1);
 CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 CHECK(log_has("plan=ok") && log_has(" v3 v ") && log_has("probe"));
 /* S4: what the tool inherits */
 CHECK(log_has("fd3pipe=1 fd4=/tmp/.ub820/store/usb_owner.lock extra=0"));
 /* S1: an explicit read job */
 stick("sub/ub820_menu.cfg", "a=1\n");
 tj_init(&j); j.peek = RAM "menu";
 CHECK(submit_read(&j, MENU, "menu", 0));
 pump(3000, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE && j.res.op_class[0][0] == UB_UFS_DONE && j.res.media_gen == 1 && !strcmp(j.saw, "a=1\n"));
 /* S5: exit 127 rewrites the tool once and repeats; twice -> FAILED (W_NO_TOOL) */
 plan("exit 127\nok\n"); tj_init(&j); submit_read(&j, MENU, "menu", 0); pump(3000, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE);
 plan("exit 127\nexit 127\n"); tj_init(&j); submit_read(&j, MENU, "menu", 0); pump(3000, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_FAILED && j.res.reason == UB_STORE_W_NO_TOOL);
 /* S5: lost tail and signal death, with and without the intent; exit 0 without P_PROBE; a gap */
 {
  static const struct { const char *p; uint8_t cls; } cases[] = {
   {"die_before_intent\n", UB_STORE_C_FAILED}, {"die_after_intent\n", UB_STORE_C_UNKNOWN},
   {"noprobe\n", UB_STORE_C_UNKNOWN}, {"gap\n", UB_STORE_C_UNKNOWN}, {"unknown\n", UB_STORE_C_UNKNOWN},
   {"failed\n", UB_STORE_C_FAILED}, {"restored\n", UB_STORE_C_RESTORED},
   {"nobegin\n", UB_STORE_C_UNKNOWN}, {"noreplaced\n", UB_STORE_C_UNKNOWN}, {"badrc\n", UB_STORE_C_UNKNOWN},
   {"exit 3\n", UB_STORE_C_FAILED}, {"ok\n", UB_STORE_C_DURABLE}};
  for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
   if (state().media_state != UB_STORE_M_VERIFIED) wait_state(UB_STORE_M_VERIFIED, 3000);
   ram("x", "payload\n");
   plan(cases[i].p); tj_init(&j);
   CHECK(submit_write(&j, "x", "/mnt/usb/sub/ub820_x.cfg") == 0);
   pump(3000, &j.done);
   if (!(j.done == 1 && j.res.cls == cases[i].cls)) printf("  S5 case %s -> cls %d (want %d)\n", cases[i].p, j.res.cls, cases[i].cls);
   CHECK(j.done == 1 && j.res.cls == cases[i].cls);
  }
 }
 /* two writes: a gap at op 1's P_BEGIN keeps op 0's proven DONE; so does exit 0 after op 0 alone */
 {
  struct ub_store_job_spec sp;
  memset(&sp, 0, sizeof sp);
  sp.run_count = 1; sp.op_count = 2; sp.user = &j;
  sp.ops[0] = (struct ub_store_op){UB_UFS_OP_WRITE, 0, 0, 0, "/mnt/usb/sub/ub820_x.cfg", RAM "x"};
  sp.ops[1] = (struct ub_store_op){UB_UFS_OP_WRITE, 0, 0, 0, "/mnt/usb/sub/ub820_y.cfg", RAM "y"};
  ram("x", "x\n"); ram("y", "y\n");
  plan("gap2\n"); tj_init(&j); CHECK(ub_store_submit(&S, &sp, 0) == 0); pump(3000, &j.done);
  CHECK(j.done == 1 && j.res.op_class[0][0] == UB_UFS_DONE && j.res.op_class[0][1] == UB_UFS_UNKNOWN && j.res.cls == UB_STORE_C_UNKNOWN);
  ram("x", "x\n"); ram("y", "y\n");
  plan("skiplast\n"); tj_init(&j); CHECK(ub_store_submit(&S, &sp, 0) == 0); pump(3000, &j.done);
  /* exit 0 the records do not account for: op 0's END stays proof, op 1 may have run unrecorded */
  CHECK(j.done == 1 && j.res.op_class[0][0] == UB_UFS_DONE && j.res.op_class[0][1] == UB_UFS_UNKNOWN);
 }
}
static void s_overdue_and_lock(void) {
 struct tj j, k;
 int lock;
 /* S2: a child past its deadline keeps the slot; its late result is the truth */
 reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);
 stick("sub/ub820_menu.cfg", "a=1\n");
 plan("hold\n"); unlink("/tmp/fake/release");
 tj_init(&j); submit_read(&j, MENU, "menu", 0);
 pump(200, 0);
 skew += 11000; pump(100, 0);
 CHECK(state().slot_state == UB_STORE_S_OVERDUE && !j.done);
 tj_init(&k);
 CHECK(submit_read(&k, MENU, "menu2", 0));                 /* queued, not started: one slot */
 pump(100, 0);
 CHECK(log_has("run ") == 2);                               /* the probe and the held run only */
 sh("touch /tmp/fake/release");
 pump(3000, &k.done);
 CHECK(j.done == 1 && j.res.reason == UB_STORE_W_LATE && j.res.late == 1 && j.res.cls == UB_STORE_C_DURABLE && k.done == 1);
 /* S6: a foreign holder of usb_owner.lock: LOCKED_OUT, no fork; released: runs */
 reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);
 lock = open(UB_STORE_LOCK, O_RDWR); flock(lock, LOCK_EX);
 {
  int before = log_has("run ");
  tj_init(&j); submit_read(&j, MENU, "menu", 0); pump(300, 0);
  CHECK(state().slot_state == UB_STORE_S_LOCKED_OUT && log_has("run ") == before && !j.done);
  close(lock); pump(3000, &j.done);
  CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE);
 }
 /* S8: the loop never blocks while a run lasts. Deterministic, not timed: the child holds until the test
  * releases it, so a store that waited for its child could never return from a pull; every turn returns with
  * the run still going (the job not done, the slot RUNNING), and only the release ends it. */
 {
  int turns = 0;
  unlink("/tmp/fake/release");
  plan("hold\n"); tj_init(&j); submit_read(&j, MENU, "menu", 0);
  for (int i = 0; i < 100 && !log_has("plan=hold"); i++) { ub_store_tick(&S); drive(); usleep(10000); }
  for (int i = 0; i < 20; i++) {
   ub_store_tick(&S); drive();
   if (!j.done && state().slot_state == UB_STORE_S_RUNNING) turns++;
  }
  CHECK(log_has("plan=hold") == 1 && turns == 20 && !j.done);
  sh("touch /tmp/fake/release");
  pump(3000, &j.done);
  CHECK(j.done == 1);
 }
}
static void s3_engage_killed(void) {
 /* S3: a stand-in engage starts a held run and is SIGKILLed; the new one is LOCKED_OUT until the child exits */
 pid_t e;
 int st;
 reset(1);
 sh("rm -f /tmp/fake/release");
 e = fork();
 if (!e) {
  struct tj j;
  wait_state(UB_STORE_M_VERIFIED, 3000);
  plan("hold\n");
  stick("sub/ub820_menu.cfg", "a=1\n");
  tj_init(&j); submit_read(&j, MENU, "menu", 0);
  pump(300, 0);
  for (;;) pause();
 }
 for (int i = 0; i < 300 && log_has("plan=hold") == 0; i++) usleep(10000);
 kill(e, SIGKILL); waitpid(e, &st, 0);
 {
  struct tj j;
  ub_store_close(&S);                                         /* the new incarnation */
  open_store(1);
  tj_init(&j); submit_read(&j, MENU, "menu", 0);
  pump(400, 0);
  CHECK(state().slot_state == UB_STORE_S_LOCKED_OUT && !j.done);
  sh("touch /tmp/fake/release");
  pump(4000, &j.done);
  CHECK(j.done == 1);
 }
}
static void m_media_machine(void) {
 struct kv k;
 /* M2: the first probe fails MM_VENDOR (the mount not finished): retries on the backoff, then passes */
 reset(1);
 plan("probefail 3\nprobefail 3\nok\n");
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 pump(150, 0);
 CHECK(state().media_state == UB_STORE_M_READABLE);
 CHECK(log_has("run ") == 1);
 CHECK(!log_has("load"));                                     /* M6: the hold rule: no mode-r read meanwhile */
 skew += 300; pump(100, 0); skew += 600; pump(200, 0);
 CHECK(wait_state(UB_STORE_M_VERIFIED, 2000));
 pump(1500, 0);
 CHECK(log_has(" v3 v ") >= 3 && log_has("load") >= 1 && !log_has(" v3 r "));   /* the read ran verified */
 CHECK(k.viewed_current && k.viewed_verified);
 /* M1: a new plug (host number) -> new epoch, views not current, probe first */
 disk('a', 5);
 pump(200, 0);
 CHECK(state().media_gen == 2 && k.stale_calls >= 1);
 /* M4: VERIFIED, a job's first check fails MM_ANCHOR (identity unchanged) -> READABLE, probe re-armed */
 wait_state(UB_STORE_M_VERIFIED, 3000);
 pump(1000, 0);
 {
  struct tj j; tj_init(&j);
  plan("probefail 5\nok\n"); submit_read(&j, MENU, "menu", 0); pump(2000, &j.done);
  CHECK(j.done == 1 && j.res.cls == UB_STORE_C_FAILED);
  CHECK(state().media_state == UB_STORE_M_READABLE && k.viewed_current);      /* demoted; views stay current */
  { int runs = log_has("run "); skew += 40000; pump(300, 0); CHECK(log_has("run ") == runs); }   /* nothing wanted: no probe */
  kv_set(&k, "m", "4"); ub_store_changed(&S, 1, UB_STORE_LATER);              /* a write is wanted: probe re-armed */
  skew += 1000; pump(300, 0);
  CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 }
 /* M1: two disks -> AMBIGUOUS; none -> NONE */
 disk('b', 6); CHECK(wait_state(UB_STORE_M_AMBIGUOUS, 500));
 undisk('a'); undisk('b'); CHECK(wait_state(UB_STORE_M_NONE, 500) && state().media_gen == 0);
 /* M3: not FAT32 (the probe says MM_UNVERIFIABLE) -> READABLE, the generic state: mode-r reads run, no retry */
 {
  struct kv k2;
  reset(1);
  plan("probefail 6\n");
  kv_init(&k2, 2, MENU, 0, 0); dom_add(&k2);
  stick("sub/ub820_menu.cfg", "z=1\n");
  pump(1000, 0);
  CHECK(state().media_state == UB_STORE_M_READABLE && state().media_reason == UB_STORE_W_UNVERIFIABLE);
  CHECK(log_has("probe") == 1 && log_has(" v3 r ") && k2.viewed_current && !k2.viewed_verified);
 }
}
static void m8_boot_old(void) {
 struct tj j;
 /* M8: only ub820_menu.cfg.old on a verifiable stick: the probe first, then the start-up read in mode v recovers .old */
 reset(1);
 stick("sub/ub820_menu.cfg.old", "old=1\n");
 tj_init(&j); j.peek = RAM "menu"; submit_read(&j, MENU, "menu", 1);
 pump(3000, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE && j.res.op_class[0][0] == UB_UFS_DONE && j.res.op_phase[0][0] == UB_UFS_P_END);
 CHECK(log_has("probe") && log_has(" v3 v ") >= 2 && !strcmp(j.saw, "old=1\n"));
 /* on a non-verifiable stick the start-up read runs in mode r: .old is "unknown" (14), never absent */
 reset(1);
 plan("probefail 6\n");
 stick("sub/ub820_menu.cfg.old", "old=1\n");
 tj_init(&j); submit_read(&j, MENU, "menu", 1);
 pump(3000, &j.done);
 CHECK(j.done == 1 && j.res.op_class[0][0] == UB_UFS_FAILED && log_has(" v3 r "));
}
static void d_domains(void) {
 struct kv k;
 int32_t res, det;
 /* D1: a flush reads, composes, writes; equal on the target -> no run 2 */
 reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 stick("sub/ub820_menu.cfg", "a=1\n");
 pump(1500, 0);
 kv_set(&k, "b", "2"); ub_store_changed(&S, 1, UB_STORE_NOW);
 pump(2000, 0);
 CHECK(stick_is("sub/ub820_menu.cfg", "a=1\nb=2\n") && k.last_saved == UB_STORE_SAVED);
 {
  int writes = log_has("write");
  kv_set(&k, "b", "2"); ub_store_changed(&S, 1, UB_STORE_NOW); pump(2000, 0);
  CHECK(log_has("write") == writes && k.last_saved == UB_STORE_SAVED);          /* already on the target */
 }
 /* D4: source OLD equal to the composition still writes the target */
 sh("mv /tmp/fake/stick/sub/ub820_menu.cfg /tmp/fake/stick/sub/ub820_menu.cfg.old");
 kv_set(&k, "b", "2"); ub_store_changed(&S, 1, UB_STORE_NOW); pump(2000, 0);
 CHECK(k.compose_source == UB_STORE_SRC_OLD && stick_is("sub/ub820_menu.cfg", "a=1\nb=2\n"));
 /* D7: commit admission over the fake bus; BUSY changes nothing */
 {
  struct ub_bus_call c; uint8_t body[64]; struct ub_store_commit_hdr h = {{UB_STORE_D_SUBMEM, 1}, {0, 0, 0, 0}, UB_STORE_NOW, 3, 0};
  struct kv sm; kv_init(&sm, UB_STORE_D_SUBMEM, "/mnt/usb/sub/ub820_subtitles.cfg", 0, 0); dom_add(&sm);
  pump(1500, 0);
  ub_store_commit_hdr_put(body, &h); memcpy(body + 32, "x=9", 3);
  memset(&c, 0, sizeof c); c.op.op = UB_STORE_OP_COMMIT_SUBMEM; c.op.kind = UB_BUS_K_MUTATE; c.session = 4; c.seq = 1; c.body = body; c.len = 35; c.busy_turn = 1;
  ub_store_on_request(&S, &c);
  CHECK(c.answered == 'B' && !sm.ov[0].used);                                  /* BUSY: nothing applied */
  c.busy_turn = 0; ub_store_on_request(&S, &c);
  CHECK(c.answered == 'F' && sm.ov[0].used);                                   /* DEFERRED, applied */
  pump(2500, 0);
  CHECK(settled_with(c.ref.gen, &res, &det) && res == UB_STORE_SAVED && stick_is("sub/ub820_subtitles.cfg", "x=9\n"));
  /* D10: the same durable seq again: R_SEQ; seq 0: R_SEQ */
  ub_store_on_request(&S, &c); CHECK(c.answered == 'R' && c.result == UB_STORE_R_SEQ);
  h.id.seq = 0; ub_store_commit_hdr_put(body, &h); ub_store_on_request(&S, &c); CHECK(c.answered == 'R' && c.result == UB_STORE_R_SEQ);
  /* D8b: media pulled while SUBMEM's flush runs (held): its commit stays pending; CONFIG's unfrozen change settles NOT_SAVED */
  h.id.seq = 2; ub_store_commit_hdr_put(body, &h); memcpy(body + 32, "y=1", 3);
  plan("hold\n"); unlink("/tmp/fake/release");
  c.seq = 2; ub_store_on_request(&S, &c); CHECK(c.answered == 'F');
  pump(300, 0);                                                                 /* the SUBMEM flush is in flight */
  kv_set(&k, "c", "3"); ub_store_changed(&S, 1, UB_STORE_LATER);
  undisk('a'); pump(300, 0);
  CHECK(!settled_with(c.ref.gen, 0, 0));                                       /* frozen in the running job: pending */
  CHECK(k.settled_calls && k.last_mark == 0 && k.last_saved == UB_STORE_NOT_SAVED);   /* CONFIG: at once */
  sh("touch /tmp/fake/release"); pump(2000, 0);
  CHECK(settled_with(c.ref.gen, &res, 0));                                     /* the child's own class */
 }
}
static void d_gate_and_ssh(void) {
 struct kv k;
 struct tj j;
 struct ub_store_job_spec sp;
 /* G1: the gate closed: a write job is refused at submit; a domain change answers APPLIED_ONLY */
 reset(0); wait_state(UB_STORE_M_VERIFIED, 3000);
 tj_init(&j); ram("x", "x");
 CHECK(submit_write(&j, "x", "/mnt/usb/sub/ub820_x") == -2);
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 kv_set(&k, "a", "1"); ub_store_changed(&S, 1, UB_STORE_NOW); pump(1500, 0);
 CHECK(k.last_saved == UB_STORE_APPLIED_ONLY && k.last_reason == UB_STORE_W_GATE && !log_has("write"));
 /* C1: SSH with the gate closed: run 1 reads the key; a run 2 with a write is refused at BETWEEN */
 stick("sub/ssh_hostkey", "damaged");
 memset(&sp, 0, sizeof sp);
 sp.kind = UB_STORE_J_COMPOSED; sp.run_count = 2; sp.op_count = 1; sp.user = &j;
 sp.ops[0] = (struct ub_store_op){UB_UFS_OP_LOAD, 0, 0, 0, "/mnt/usb/sub/ssh_hostkey", RAM "stickkey"};
 tj_init(&j); j.decision = UB_STORE_CONT_RUN; j.n2 = 1; j.peek = RAM "stickkey";
 j.ops2[0] = (struct ub_store_op){UB_UFS_OP_WRITE, 2, 0, 0, "/mnt/usb/sub/ssh_hostkey", RAM "key"};
 CHECK(ub_store_submit(&S, &sp, 0) == 0);
 pump(3000, &j.done);
 CHECK(j.done == 1 && j.between_calls == 1 && j.res.cls == UB_STORE_C_NOT_RUN && j.res.reason == UB_STORE_W_GATE && !log_has("write"));
 CHECK(!strcmp(j.saw, "damaged"));                                           /* run 1's output, intact at JOB_DONE */
 /* a valid key: nothing to write -> DURABLE */
 tj_init(&j); j.decision = UB_STORE_CONT_DONE; CHECK(ub_store_submit(&S, &sp, 0) == 0); pump(3000, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE);
 /* a run 2 over the op limit is refused by continue; unanswered, the job ends FAILED (W_COMPOSE) */
 tj_init(&j); j.decision = UB_STORE_CONT_RUN; j.n2 = 9;
 CHECK(ub_store_submit(&S, &sp, 0) == 0); pump(3000, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_FAILED && j.res.reason == UB_STORE_W_COMPOSE && j.res.runs == 1);
}
static void s7_between_swap(void) {
 /* S7 + D2: the identity changes while run 1 of a flush is held: FAILED (continuity), run 2 never forked */
 struct kv k;
 reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 stick("sub/ub820_menu.cfg", "a=1\n"); pump(1500, 0);
 plan("hold\nprobefail 3\n"); unlink("/tmp/fake/release");     /* B's first probe misses the mount */
 kv_set(&k, "b", "2"); ub_store_changed(&S, 1, UB_STORE_NOW);
 pump(100, 0);
 CHECK(log_has("plan=hold") == 1);
 disk('a', 9);
 pump(100, 0);
 sh("touch /tmp/fake/release");
 pump(150, 0);
 CHECK(k.last_saved == UB_STORE_NOT_SAVED && stick_is("sub/ub820_menu.cfg", "a=1\n") && log_has("write") == 0);
 /* the next stick's own fresh read gets the change, without A's backoff (T1 resets it) */
 stick("sub/ub820_menu.cfg", "z=0\n");
 skew += 300; pump(2000, 0);
 CHECK(stick_is("sub/ub820_menu.cfg", "z=0\nb=2\n"));
}

/* ---- R-1: engage never blocks on the disk; a discovery that outlives its epoch is discarded ----------------- */
static void r1_never_blocks(void) {
 struct kv k;
 struct ub_bus_call c;
 uint8_t q[16];

 int reaps0;
 reset(1);
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 plan("hold\nprobefail 3\nprobefail 3\nprobefail 3\n"); unlink("/tmp/fake/release");   /* the discovery probe is stuck in the disk */
 pump(200, 0);
 CHECK(log_has("plan=hold") == 1 && state().media_state == UB_STORE_M_READABLE);
 reaps0 = reaps;
 for (int i = 0; i < 12; i++) { skew += 1000; pump(20, 0); }    /* 12 s of ticks */
 CHECK(reaps >= reaps0 + 10);                                   /* blob reaping goes on */
 CHECK(state().slot_state == UB_STORE_S_OVERDUE);
 memset(q, 0, sizeof q); q[0] = UB_STORE_D_CONFIG; q[4] = 4; memcpy(q + UB_STORE_GET_HDR, "keyx", 4);   /* GET: domain, key_len 4 */
 memset(&c, 0, sizeof c); c.op.op = UB_STORE_OP_GET; c.op.kind = UB_BUS_K_QUERY; c.body = q; c.len = UB_STORE_GET_HDR + 4;
 ub_store_on_request(&S, &c);
 CHECK(c.answered == 'A' && c.result == UB_STORE_V_NOT_CURRENT);  /* STORE_GET served meanwhile */
 disk('a', 3); pump(100, 0);                                    /* sysfs changes mid-stall: T1 */
 CHECK(state().media_gen == 2);
 sh("touch /tmp/fake/release"); pump(300, 0);                   /* the stale probe passes with its P_VOLUME */
 CHECK(state().media_gen == 2 && state().media_state == UB_STORE_M_READABLE);   /* discarded: epoch 1's evidence */
}
/* ---- R-2: pull lifetime, re-entry from JOB_DONE, disjoint RAM paths, an unanswered BETWEEN ------------------- */
static struct tj r2_follow;
static int r2_output_intact, r2_follow_rc;
static void r2_on_done(struct tj *j) {
 (void)j;
 tj_init(&r2_follow);
 r2_follow.peek = RAM "follow";
 r2_follow_rc = submit_read(&r2_follow, "/mnt/usb/sub/other.cfg", "follow", 0) ? 0 : -1;   /* before the next ub_store_next */
 r2_output_intact = !access(RAM "first", F_OK);
}
static void r2_pull_lifetime(void) {
 struct tj j, k;
 struct ub_store_event ev;
 reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);
 stick("sub/ub820_menu.cfg", "a=1\n"); stick("sub/other.cfg", "o=2\n");
 {
  struct ub_store_job_spec sp;                                  /* on the stack, wiped at once */
  char sticks[64], rams[64];
  memset(&sp, 0, sizeof sp);
  snprintf(sticks, sizeof sticks, "%s", MENU); snprintf(rams, sizeof rams, RAM "first");
  tj_init(&j); j.peek = RAM "first"; j.on_done = r2_on_done;
  sp.run_count = 1; sp.op_count = 1; sp.user = &j;
  sp.ops[0] = (struct ub_store_op){UB_UFS_OP_LOAD, 0, 0, 0, sticks, rams};
  CHECK(ub_store_submit(&S, &sp, &j.id) == 0);
  memset(&sp, 0xA5, sizeof sp); memset(sticks, 'x', sizeof sticks); memset(rams, 'y', sizeof rams);
 }
 /* drive by hand: stop right after JOB_DONE */
 for (int i = 0; i < 300 && !j.done; i++) {
  struct ub_bus_watch w; struct pollfd p;
  unsigned n = ub_store_watch(&S, &w, 1);
  if (n) { p.fd = w.fd; p.events = w.events; p.revents = 0; poll(&p, 1, 10); if (p.revents) ub_store_dispatch(&S, p.fd, p.revents); }
  else usleep(5000);
  ub_store_tick(&S);
  while (!j.done && ub_store_next(&S, &ev)) handle(&ev);
 }
 CHECK(j.done == 1 && !strcmp(j.saw, "a=1\n") && j.res.cls == UB_STORE_C_DURABLE);
 CHECK(r2_follow_rc == 0 && r2_output_intact);                 /* submit from JOB_DONE queued; output still there */
 CHECK(!access(RAM "first", F_OK));                            /* intact until the next ub_store_next */
 pump(3000, &r2_follow.done);
 CHECK(access(RAM "first", F_OK) != 0);                        /* retired by that next call */
 CHECK(r2_follow.done == 1 && r2_follow.res.cls == UB_STORE_C_DURABLE && !strcmp(r2_follow.saw, "o=2\n"));
 /* (b) two accepted jobs never name the same RAM path; the store's own names are refused */
 plan("hold\n"); unlink("/tmp/fake/release");
 tj_init(&j); tj_init(&k);
 CHECK(submit_read(&j, MENU, "shared", 0));
 CHECK(!submit_read(&k, MENU, "shared", 0));
 CHECK(!submit_read(&k, MENU, "d1.base", 0));
 sh("touch /tmp/fake/release"); pump(2000, &j.done);
 CHECK(submit_read(&k, MENU, "shared", 0));                    /* free again once its JOB_DONE was taken */
 pump(2000, &k.done);
 /* (c) JOB_BETWEEN left unanswered across the next ub_store_next: FAILED (W_COMPOSE) */
 {
  struct ub_store_job_spec sp;
  memset(&sp, 0, sizeof sp);
  sp.run_count = 2; sp.op_count = 1; sp.user = &j;
  sp.ops[0] = (struct ub_store_op){UB_UFS_OP_LOAD, 0, 0, 0, MENU, RAM "b1"};
  tj_init(&j);                                                  /* decision -1: no answer */
  CHECK(ub_store_submit(&S, &sp, 0) == 0);
  pump(3000, &j.done);
  CHECK(j.between_calls == 1 && j.done == 1 && j.res.cls == UB_STORE_C_FAILED && j.res.reason == UB_STORE_W_COMPOSE);
 }
}
/* ---- R-3: a T6 retry never overruns the pool ---------------------------------------------------------------- */
static void r3_queue(void) {
 struct tj j[10];
 char name[16];
 int ok = 1;
 reset(1);
 plan("probefail 6\nholdprobefail 3\n");                       /* T4 (reads in mode r); the active read then MM_VENDOR */
 unlink("/tmp/fake/release");
 stick("sub/ub820_menu.cfg", "a=1\n");
 pump(300, 0);
 CHECK(state().media_reason == UB_STORE_W_UNVERIFIABLE);
 tj_init(&j[0]); CHECK(submit_read(&j[0], MENU, "q0", 0));
 pump(200, 0);
 CHECK(log_has("plan=holdprobefail") == 1);                    /* the active one is held */
 for (int i = 1; i <= 8; i++) { tj_init(&j[i]); snprintf(name, sizeof name, "q%d", i); if (!submit_read(&j[i], MENU, name, 0)) ok = 0; }
 CHECK(ok);                                                     /* 8 waiting */
 tj_init(&j[9]); CHECK(!submit_read(&j[9], MENU, "q9", 0));    /* the 9th waiting one: refused */
 sh("touch /tmp/fake/release");
 pump(200, 0);                                                  /* MM_VENDOR: T6, the job waits in its own slot */
 CHECK(!j[0].done);
 CHECK(!submit_read(&j[9], MENU, "q9", 0));
 for (int i = 0; i < 40; i++) { skew += 400; pump(60, 0); }
 for (int i = 0; i <= 8; i++) CHECK(j[i].done == 1 && j[i].res.cls == UB_STORE_C_DURABLE);
 CHECK(ndone_order == 9);
 for (int i = 0; i < ndone_order; i++) CHECK(done_order[i] == j[i].id);   /* in order, the waiting one first */
}
/* ---- R-4: evidence of a removed attachment is never applied --------------------------------------------------- */
static void r4_stale(void) {
 struct kv k;
 struct tj j;
 struct ub_bus_call c;
 uint8_t q[16];

 int views, pubs;
 reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);
 stick("sub/ub820_menu.cfg", "a=1\n");
 plan("holdexit\n"); unlink("/tmp/fake/release");
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 pump(300, 0);                                                  /* its READ delivered every record, holds before exit */
 CHECK(log_has("plan=holdexit") == 1 && !k.viewed_current);
 views = k.viewed_calls;
 undisk('a'); pump(100, 0);                                     /* T1 -> NONE: the epoch advances */
 CHECK(state().media_state == UB_STORE_M_NONE);
 sh("touch /tmp/fake/release"); pump(500, 0);
 CHECK(!k.viewed_current && k.viewed_calls - views <= 1 && k.viewed_gen == 0);   /* at most the stale event */
 memset(q, 0, sizeof q); q[0] = UB_STORE_D_CONFIG; q[4] = 4; memcpy(q + UB_STORE_GET_HDR, "keyx", 4);   /* GET: domain, key_len 4 */
 memset(&c, 0, sizeof c); c.op.op = UB_STORE_OP_GET; c.op.kind = UB_BUS_K_QUERY; c.body = q; c.len = UB_STORE_GET_HDR + 4;
 ub_store_on_request(&S, &c);
 CHECK(c.answered == 'A' && c.result == UB_STORE_V_NOT_CURRENT);
 /* a job never started: media_gen 0 */
 tj_init(&j); submit_read(&j, MENU, "nr", 0); pump(300, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_NOT_RUN && j.res.media_gen == 0);
 /* READABLE(A) -> READABLE(B): STATE published, a ring entry, a new media_gen */
 disk('a', 1); pump(300, 0);
 {
  uint32_t gen = state().media_gen;
  pubs = publishes;
  disk('a', 2); pump(100, 0);
  CHECK(state().media_gen != gen && publishes > pubs);
 }
}
/* ---- R-5: the record state machine rejects every contradiction ------------------------------------------------ */
static struct tj r5_job;
static struct kv r5_dom;                                      /* registered with the store: outlives its block */
static uint8_t r5_run(const char *raw, int write, int verified_first) {
 char p[1200];
 if (verified_first && state().media_state != UB_STORE_M_VERIFIED) wait_state(UB_STORE_M_VERIFIED, 3000);
 snprintf(p, sizeof p, "raw %s\n", raw);
 plan(p);
 tj_init(&r5_job);
 if (write) { ram("w5", "payload\n"); submit_write(&r5_job, "w5", "/mnt/usb/sub/ub820_x.cfg"); }
 else submit_read(&r5_job, MENU, "r5", 0);
 pump(2000, &r5_job.done);
 return r5_job.done == 1 ? r5_job.res.cls : 0xee;
}
static void r5_grammar(void) {
 /* records: phase.op.call.rc.aux; BEGIN 1, PROBE 2, CHECK_FAIL 3, CALL_FAIL 4, STAGED 5, INTENT 6, REPLACED 7, FROM_OLD 8, END 9, VOLUME 10 */
 reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);
 stick("sub/ub820_menu.cfg", "a=1\n");
 /* a well-formed write passes (the control) */
 CHECK(r5_run("0 1.0.0.0.4 2.0.13.1.1 5.0.18.0.8 6.0.23.0.0 7.0.24.0.0 9.0.0.0.0", 1, 1) == UB_STORE_C_DURABLE);
 /* (a) REPLACED before STAGED and INTENT: never DONE */
 CHECK(r5_run("0 1.0.0.0.4 2.0.13.1.1 7.0.24.0.0 6.0.23.0.0 5.0.18.0.8 9.0.0.0.0", 1, 1) == UB_STORE_C_UNKNOWN);
 /* (b) BEGIN with another opcode than the op's */
 CHECK(r5_run("0 1.0.0.0.4 2.0.9.1.1 9.0.0.0.0", 0, 1) == UB_STORE_C_FAILED);
 /* (c) mode-v P_PROBE with aux 0 */
 CHECK(r5_run("0 1.0.0.0.3 2.0.9.1.0 9.0.0.0.0", 0, 1) == UB_STORE_C_FAILED);
 /* (d) CLEANUP_UNVERIFIED on a read, and on a write before REPLACED */
 CHECK(r5_run("0 1.0.0.0.3 2.0.9.1.1 9.0.0.0.1", 0, 1) == UB_STORE_C_FAILED);
 CHECK(r5_run("0 1.0.0.0.4 2.0.13.1.1 5.0.18.0.8 6.0.23.0.0 9.0.0.0.1", 1, 1) == UB_STORE_C_UNKNOWN);
 /* 13 or 14 after the intent */
 CHECK(r5_run("13 1.0.0.0.4 2.0.13.1.1 5.0.18.0.8 6.0.23.0.0 9.0.0.13.0", 1, 1) == UB_STORE_C_UNKNOWN);
 /* (f) exit 3 with no record: FAILED_BEFORE_REPLACE, no gap; the op is NO_LAYER (J22) */
 CHECK(r5_run("3", 1, 1) == UB_STORE_C_FAILED && r5_job.res.op_class[0][0] == UB_UFS_NO_LAYER);
 /* (c) a probe run without P_VOLUME, and (e) a probe whose tail is cut after P_PROBE: no T2 */
 reset(1);
 plan("raw 0 1.0.0.0.1 2.0.2.1.1 9.0.0.0.0\nraw 0 1.0.0.0.1 10.0.0.2048.0xabcd 2.0.2.1.1\n");
 {
  kv_init(&r5_dom, 1, MENU, 0, 0); dom_add(&r5_dom);        /* something waits: probe retries run */
  pump(150, 0);
  CHECK(log_has("run ") == 1 && state().media_state == UB_STORE_M_READABLE);
  skew += 300; pump(200, 0);
  CHECK(log_has("run ") == 2 && state().media_state == UB_STORE_M_READABLE);   /* never promoted */
  skew += 600; pump(300, 0);                                   /* a well-formed probe now (no plan line: ok) */
  CHECK(state().media_state == UB_STORE_M_VERIFIED);
 }
 /* P_VOLUME naming another volume than the pinned one */
 {
  struct tj j; tj_init(&j);
  plan("probefail 5\nraw 0 1.0.0.0.1 10.0.0.4096.0x1 2.0.2.1.1 9.0.0.0.0\nprobefail 3\nprobefail 3\nprobefail 3\n");
  submit_read(&j, MENU, "pv", 0); pump(1000, &j.done);        /* demoted (T5), the pinned volume kept */
  CHECK(state().media_state == UB_STORE_M_READABLE);
  skew += 600; pump(300, 0);
  CHECK(state().media_state == UB_STORE_M_READABLE);           /* the mismatching probe does not verify */
 }
}
/* ---- R-7: MM_RAW fallback; T2's verified refresh before a flush; the fence at once ---------------------------- */
static void r7_raw_and_fence(void) {
 struct kv k;
 int probe2, vread, flush_load, write_at;
 reset(1);
 plan("probefail 7\nok\nok\nok\nok\nok\nok\n");
 stick("sub/ub820_menu.cfg", "a=1\n");
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 pump(500, 0);
 CHECK(state().media_state == UB_STORE_M_READABLE && log_has(" v3 r ") && k.viewed_current && !k.viewed_verified);   /* reads, sysfs-checked */
 kv_set(&k, "b", "2"); ub_store_changed(&S, 1, UB_STORE_NOW);  /* a write is wanted */
 skew += 300; pump(1500, 0);
 CHECK(state().media_state == UB_STORE_M_VERIFIED);
 probe2 = log_line(0, "probe", 0);
 vread = log_line(probe2, " v3 v ", "load");
 flush_load = log_line(vread, " v3 v ", "load");
 write_at = log_line(0, "write", 0);
 CHECK(probe2 > 0 && vread > probe2 && flush_load > vread && write_at > flush_load);   /* refresh, then the flush */
 CHECK(stick_is("sub/ub820_menu.cfg", "a=1\nb=2\n"));
 /* (b) demotion with an unfrozen dirty domain and a domain whose flush is OVERDUE */
 {
  struct ub_bus_call c; uint8_t body[64]; struct ub_store_commit_hdr h = {{UB_STORE_D_SUBMEM, 1}, {0, 0, 0, 0}, UB_STORE_NOW, 3, 0};
  struct kv sm; int32_t res;
  kv_init(&sm, UB_STORE_D_SUBMEM, "/mnt/usb/sub/ub820_subtitles.cfg", 0, 0); dom_add(&sm);
  pump(1500, 0);
  plan("hold\n"); unlink("/tmp/fake/release");
  ub_store_commit_hdr_put(body, &h); memcpy(body + 32, "x=9", 3);
  memset(&c, 0, sizeof c); c.op.op = UB_STORE_OP_COMMIT_SUBMEM; c.op.kind = UB_BUS_K_MUTATE; c.session = 4; c.seq = 1; c.body = body; c.len = 35;
  ub_store_on_request(&S, &c); CHECK(c.answered == 'F');
  pump(300, 0);
  skew += 11000; pump(100, 0);
  CHECK(state().slot_state == UB_STORE_S_OVERDUE);
  kv_set(&k, "c", "3"); ub_store_changed(&S, 1, UB_STORE_LATER);
  disk('a', 4);                                                  /* VERIFIED -> READABLE (another attachment) */
  ub_store_tick(&S); drive();                                    /* the next tick */
  CHECK(k.last_mark == 0 && k.last_saved == UB_STORE_NOT_SAVED);  /* the unfrozen change: at once */
  CHECK(!settled_with(c.ref.gen, 0, 0));                         /* the frozen one: pending */
  sh("touch /tmp/fake/release"); pump(1000, 0);
  CHECK(settled_with(c.ref.gen, &res, 0));                       /* with the child's own class */
 }
}
/* ---- R-8 (store side): a pure hook that calls back is refused and counted ----------------------------------- */
static void r8_hook_trap(void) {
 struct kv k;
 reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 stick("sub/ub820_menu.cfg", "a=1\n"); pump(1500, 0);
 k.reenter = 1;
 kv_set(&k, "b", "2"); ub_store_changed(&S, 1, UB_STORE_NOW); pump(2000, 0);
 CHECK(k.compose_calls >= 1 && k.reenter_rc == -1 && stick_is("sub/ub820_menu.cfg", "a=1\nb=2\n"));
}

/* ---- older scenarios kept: early EOF, T4-T6, UNKNOWN in flight --------------------------------------------- */
static void s_early_eof(void) {
 struct tj j;
 reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);
 stick("sub/ub820_menu.cfg", "a=1\n");
 plan("closehold\n"); unlink("/tmp/fake/release");
 tj_init(&j); submit_read(&j, MENU, "menu", 0);
 pump(300, 0);
 CHECK(state().slot_state == UB_STORE_S_RUNNING && !j.done);
 skew += 11000; pump(100, 0);
 CHECK(state().slot_state == UB_STORE_S_OVERDUE && !j.done);
 CHECK(ub_store_deadline(&S) <= fake_now(0) + 25);                          /* reap retries keep waking the loop */
 sh("touch /tmp/fake/release"); pump(2000, &j.done);
 CHECK(j.done == 1 && j.res.late == 1 && j.res.reason == UB_STORE_W_LATE && j.res.cls == UB_STORE_C_DURABLE);
}
static void m_review(void) {
 struct kv k;
 struct tj j;
 reset(1);
 plan("probefail 3\nok\n");
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 pump(100, 0);
 CHECK(log_has("run ") == 1);
 skew += 260; pump(150, 0);
 CHECK(log_has("probe") == 2 && state().media_state == UB_STORE_M_VERIFIED);   /* the retry came at 0.25 s */
 reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);
 stick("sub/ub820_menu.cfg", "a=1\n");
 plan("latefail 3\nprobefail 3\nprobefail 3\n");
 tj_init(&j); submit_read(&j, MENU, "menu", 0); pump(1000, &j.done);
 CHECK(j.done == 1 && state().media_state == UB_STORE_M_READABLE);          /* T5 from a later check */
 reset(1);
 plan("probefail 6\nprobefail 3\nok\n");                                      /* T4, then a mode-r read finds no mount */
 stick("sub/ub820_menu.cfg", "a=1\n");
 pump(200, 0);
 tj_init(&j); submit_read(&j, MENU, "menu", 0); pump(150, 0);
 CHECK(!j.done && log_has("run ") == 2);
 skew += 300; pump(500, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE && log_has("run ") == 3);   /* T6: retried, in its slot */
}
static void d_review(void) {
 struct kv k;
 reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 stick("sub/ub820_menu.cfg", "a=1\n"); pump(1500, 0);
 plan("ok\nholdunknown\n"); unlink("/tmp/fake/release");
 kv_set(&k, "b", "2"); ub_store_changed(&S, 1, UB_STORE_NOW);
 pump(300, 0);
 CHECK(log_has("plan=holdunknown") == 1);
 kv_set(&k, "c", "3"); ub_store_changed(&S, 1, UB_STORE_LATER);
 sh("touch /tmp/fake/release"); pump(1500, 0);
 /* run 2 ended UNKNOWN; the change made meanwhile is a trigger: a whole new flush (fresh read) at once */
 CHECK(log_has("write") == 2 && log_has("load") >= 3 && stick_is("sub/ub820_menu.cfg", "a=1\nb=2\nc=3\n") && k.last_saved == UB_STORE_SAVED);
}

/* ---- T6 waiters, RAM aliasing, lock wakeups, BETWEEN, sequences ---------------------------------------------- */
static void sol_r3_store(void) {
 struct tj j, k;
 /* #1 (a), as J4 has it: an explicit read waits for the mount (T6, mode r) and the
  * stick is replaced, A -> B, still readable: the waiter never runs on B; it ends with its attempt's
  * result (op 13), FAILED W_CONTINUITY, media_gen A, one run */
 reset(1);
 plan("probefail 6\nprobefail 3\nprobefail 6\n");              /* T4 on A; the read finds nothing mounted; T4 on B */
 stick("sub/ub820_menu.cfg", "a=1\n");
 pump(300, 0);
 CHECK(state().media_reason == UB_STORE_W_UNVERIFIABLE);
 tj_init(&j); CHECK(submit_read(&j, MENU, "t6a", 0));
 pump(80, 0);                                                  /* the read ran; its T6 wait is 250 ms */
 CHECK(log_has("plan=probefail") == 2 && !j.done);
 disk('a', 5);                                                 /* B, readable: T1 (B stays unverifiable: no T2) */
 pump(3000, &j.done);
 CHECK(j.done == 1);                                           /* ended at the T1 itself, not after B's probe */
 pump(1000, 0);
 CHECK(log_has("plan=probefail") == 3 && log_has(" load ") == 1 && state().media_state == UB_STORE_M_READABLE);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_FAILED && j.res.reason == UB_STORE_W_CONTINUITY && j.res.runs == 1 &&
       j.res.op_class[0][0] == UB_UFS_CONTINUITY && j.res.media_gen == 1);
 /* #1 (b): the probe's retry passes before the T6 deadline (T2): the waiter runs */
 reset(1);
 plan("probefail 7\nprobefail 3\n");                           /* MM_RAW: reads in mode r, probe retry in 250 ms */
 stick("sub/ub820_menu.cfg", "a=1\n");
 pump(60, 0);
 tj_init(&j); CHECK(submit_read(&j, MENU, "t6b", 0));
 pump(3000, &j.done);
 CHECK(log_has("plan=probefail") == 2 && state().media_state == UB_STORE_M_VERIFIED);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE);
 /* #2: the tool's ".ufs" temporaries are reserved; one read destination per job (no failed read can
  * delete an earlier read's bytes); a read's output may be a later write's input */
 reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);
 stick("sub/ub820_menu.cfg", "a=1\n");
 plan("hold\n"); unlink("/tmp/fake/release");
 tj_init(&j); tj_init(&k);
 CHECK(submit_read(&j, MENU, "cache", 0));
 CHECK(!submit_read(&k, MENU, "cache.ufs", 0));
 {
  struct ub_store_job_spec sp;
  memset(&sp, 0, sizeof sp);
  sp.kind = UB_STORE_J_COMPOSED; sp.run_count = 1; sp.op_count = 2; sp.user = &k;
  sp.ops[0] = (struct ub_store_op){UB_UFS_OP_LOAD, 0, 0, 0, MENU, RAM "dup"};
  sp.ops[1] = (struct ub_store_op){UB_UFS_OP_READ, 0, 0, 0, "/mnt/usb/sub/other.cfg", RAM "dup"};
  CHECK(ub_store_submit(&S, &sp, 0) != 0);
  sp.ops[1] = (struct ub_store_op){UB_UFS_OP_WRITE, 0, 0, 0, "/mnt/usb/sub/ub820_copy.cfg", RAM "dup"};
  CHECK(ub_store_submit(&S, &sp, 0) == 0);
 }
 sh("touch /tmp/fake/release"); pump(3000, &j.done); pump(3000, &k.done);
 CHECK(j.done == 1 && k.done == 1 && k.res.cls == UB_STORE_C_DURABLE && stick_is("sub/ub820_copy.cfg", "a=1\n"));
 /* #9: JOB_BETWEEN carries run 1's attachment */
 {
  struct ub_store_job_spec sp;
  memset(&sp, 0, sizeof sp);
  sp.kind = UB_STORE_J_COMPOSED; sp.run_count = 2; sp.op_count = 1; sp.user = &j;
  sp.ops[0] = (struct ub_store_op){UB_UFS_OP_LOAD, 0, 0, 0, MENU, RAM "b9"};
  tj_init(&j); j.decision = UB_STORE_CONT_DONE;
  CHECK(ub_store_submit(&S, &sp, 0) == 0); pump(3000, &j.done);
  CHECK(j.between_calls == 1 && j.run1.media_gen == state().media_gen && j.run1.media_gen != 0 && j.done == 1);
 }
 /* idle after runs: the closed record pipe leaves no readiness behind, the next wakeup is not "now" */
 pump(50, 0);
 CHECK(state().slot_state == UB_STORE_S_IDLE && ub_store_deadline(&S) > fake_now(0));
 /* #8: a lock held elsewhere while work is due (an explicit read, and a new domain's READ whose time is
  * already past): LOCKED_OUT, and the next wakeup is the next attempt, not the past due time */
 {
  static struct kv lk;                                         /* registered: outlives the block */
  int lock = open(UB_STORE_LOCK, O_RDWR);
  flock(lock, LOCK_EX);
  kv_init(&lk, 1, MENU, 0, 0); dom_add(&lk);
  tj_init(&j); submit_read(&j, MENU, "lk", 0); pump(100, 0);
  CHECK(state().slot_state == UB_STORE_S_LOCKED_OUT && !j.done);
  { uint64_t dl = ub_store_deadline(&S), nw = fake_now(0); if (dl <= nw) printf("  lock wakeup: deadline %llu now %llu\n", (unsigned long long)dl, (unsigned long long)nw); CHECK(dl > nw); }
  close(lock); pump(3000, &j.done); pump(500, 0);
  CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE && lk.viewed_current);
 }
 /* #9: A's failed domain READ set a 5 s backoff; the stick is replaced: B's first READ does not inherit it */
 {
  static struct kv bk;                                         /* registered: outlives the block */
  reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);
  stick("sub/ub820_menu.cfg", "a=1\n");
  plan("exit 14\n");                                           /* A's READ fails: backoff */
  kv_init(&bk, 1, MENU, 0, 0); dom_add(&bk);
  pump(500, 0);
  CHECK(log_has("plan=exit") == 1 && !bk.viewed_current);
  disk('a', 9);                                                /* B: T1, its probe, T2, its READ at once */
  pump(1500, 0);
  CHECK(bk.viewed_current && !strcmp(bk.view, "a=1\n"));
 }
 /* round-1 #14: a DONE the bus could not send (BUSY) claims no sequence; a GONE session frees its slots */
 reset(0); wait_state(UB_STORE_M_VERIFIED, 3000);
 {
  struct ub_bus_call c; uint8_t body[64]; struct ub_store_commit_hdr h = {{UB_STORE_D_SUBMEM, 1}, {0, 0, 0, 0}, UB_STORE_NOW, 3, 0};
  struct kv sm; kv_init(&sm, UB_STORE_D_SUBMEM, "/mnt/usb/sub/ub820_subtitles.cfg", 0, 0); dom_add(&sm);
  ub_store_commit_hdr_put(body, &h); memcpy(body + 32, "x=9", 3);
  memset(&c, 0, sizeof c); c.op.op = UB_STORE_OP_COMMIT_SUBMEM; c.op.kind = UB_BUS_K_MUTATE; c.session = 6; c.seq = 1; c.body = body; c.len = 35;
  c.busy_turn = 1; ub_store_on_request(&S, &c);
  CHECK(c.answered == 'B' && !sm.ov[0].used);                  /* DONE-BUSY: nothing applied, seq 1 unclaimed */
  c.busy_turn = 0; ub_store_on_request(&S, &c);
  CHECK(c.answered == 'D' && c.result == UB_STORE_APPLIED_ONLY);
  ub_store_on_request(&S, &c); CHECK(c.answered == 'R' && c.result == UB_STORE_R_SEQ);   /* claimed now */
  ub_store_on_session(&S, 6, 0, UB_BUS_END_GONE);              /* the client died: its slots are free */
  ub_store_on_request(&S, &c); CHECK(c.answered == 'D');       /* a new incarnation starts again at 1 */
 }
}
/* ---- exit 127 with records, the lock file not openable ------------------------------------------------ */
static void sol_r4_store(void) {
 struct tj j;
 int runs;
 /* #3: 127 with no record at all is an exec failure: one retry, then FAILED (W_NO_TOOL) */
 reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);
 stick("sub/ub820_menu.cfg", "a=1\n");
 runs = log_has("plan=ok");
 plan("exit 127\n"); tj_init(&j); submit_read(&j, MENU, "e1", 0); pump(2000, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE && log_has("plan=exit") == 1 && log_has("plan=ok") == runs + 1);
 plan("exit 127\nexit 127\n"); tj_init(&j); submit_read(&j, MENU, "e2", 0); pump(2000, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_FAILED && j.res.reason == UB_STORE_W_NO_TOOL);
 /* #3: 127 after the intent, and after DONE: the records decide (UNKNOWN; DONE kept), never a second run */
 runs = log_has("run ");
 CHECK(r5_run("127 1.0.0.0.4 2.0.13.1.1 5.0.18.0.8 6.0.23.0.0", 1, 1) == UB_STORE_C_UNKNOWN);
 CHECK(log_has("run ") == runs + 1);
 runs = log_has("run ");
 CHECK(r5_run("127 1.0.0.0.4 2.0.13.1.1 5.0.18.0.8 6.0.23.0.0 7.0.24.0.0 9.0.0.0.0", 1, 1) == UB_STORE_C_DURABLE);
 CHECK(log_has("run ") == runs + 1);
 /* #7: the lock file cannot be opened (a folder in its place) while the discovery probe is due: no
  * fork, and the next wakeup is the next attempt, not the past due time */
 reset(1);
 sh("rm -f " UB_STORE_LOCK " && mkdir " UB_STORE_LOCK);
 pump(100, 0);
 CHECK(log_has("run ") == 0 && state().media_state == UB_STORE_M_READABLE);
 CHECK(ub_store_deadline(&S) > fake_now(0));
 sh("rmdir " UB_STORE_LOCK);
 CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
}
/* ---- the raw gate, the one lock inode, owned destinations ---------------------------------- */
/* S1 (D8): raw off: no probe at start, after T1, for explicit or domain reads; reads run at once in mode
 * r; nothing forks in mode v; writes are refused (W_GATE) and commits answer APPLIED_ONLY */
static void a2_s1_raw_off(void) {
 struct kv k;
 struct tj j;
 raw_list = 0;
 reset(1);
 stick("sub/ub820_menu.cfg", "a=1\n");
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 pump(600, 0);
 CHECK(state().media_state == UB_STORE_M_READABLE && !state().write_gate && !ub_store_write_enabled(&S));
 CHECK(k.viewed_current && !k.viewed_verified && log_has(" v3 r ") >= 1 && !log_has(" v3 v ") && !log_has("probe"));
 tj_init(&j); CHECK(submit_read(&j, "/mnt/usb/sub/other.cfg", "o", 0)); pump(1500, &j.done);   /* at once, mode r */
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE);
 ram("x", "x\n"); tj_init(&j); CHECK(submit_write(&j, "x", "/mnt/usb/sub/ub820_x.cfg") == -2);
 undisk('a'); CHECK(wait_state(UB_STORE_M_NONE, 1000));          /* T1: pull, re-plug, another disk */
 disk('a', 3); CHECK(wait_state(UB_STORE_M_READABLE, 1000)); pump(600, 0);
 CHECK(k.viewed_current && state().media_gen == 3);
 undisk('a'); disk('b', 4); pump(800, 0);
 CHECK(state().media_state == UB_STORE_M_READABLE && k.viewed_current && state().media_gen == 4);
 skew += 60000; pump(300, 0);                                     /* time passing schedules no probe either */
 CHECK(!log_has(" v3 v ") && !log_has("probe"));
 {                                                                /* a change: settled at once, not saved */
  kv_set(&k, "m", "1"); ub_store_changed(&S, 1, UB_STORE_NOW); pump(300, 0);
  CHECK(k.settled_calls >= 1 && k.last_saved == UB_STORE_APPLIED_ONLY && k.last_reason == UB_STORE_W_GATE && !log_has(" v3 v "));
 }
 raw_list = 1;
}
/* S2 (D8): raw on and write off: probes and T2 as before, writes W_GATE; write on and raw off: the write
 * entry is ignored with one log line */
static void a2_s2_lists(void) {
 struct tj j;
 char line[256] = {0};
 int saved, fd;
 reset(0);                                                        /* raw on, write off */
 CHECK(wait_state(UB_STORE_M_VERIFIED, 3000) && log_has(" v3 v ") && log_has("probe"));
 ram("x", "x\n"); tj_init(&j); CHECK(submit_write(&j, "x", "/mnt/usb/sub/ub820_x.cfg") == -2);
 raw_list = 0;                                                    /* write on, raw off */
 ub_store_close(&S);
 sh("rm -rf /tmp/fake/log /tmp/s2.err");
 fflush(stderr); saved = dup(2); fd = open("/tmp/s2.err", O_WRONLY | O_CREAT | O_TRUNC, 0600); dup2(fd, 2); close(fd);
 open_store(1);
 fflush(stderr); dup2(saved, 2); close(saved);
 {
  FILE *f = fopen("/tmp/s2.err", "r"); int lines = 0;
  while (f && fgets(line, sizeof line, f)) lines++;
  if (f) fclose(f);
  CHECK(lines == 1 && strstr(line, "write list but not in the raw list"));
 }
 CHECK(!ub_store_write_enabled(&S) && !state().write_gate);
 pump(600, 0);
 CHECK(!log_has(" v3 v ") && state().media_state == UB_STORE_M_READABLE);
 ram("x", "x\n"); tj_init(&j); CHECK(submit_write(&j, "x", "/mnt/usb/sub/ub820_x.cfg") == -2);
 raw_list = 1;
}
/* S3 (D9): ub_store_open creates the one lock file; a file a device tool made first keeps its inode; nothing in the
 * store unlinks or replaces it (jobs, sweeps, close) */
static void a2_s3_lock_inode(void) {
 struct stat a, b;
 struct tj j;
 reset(1);
 CHECK(!lstat(UB_STORE_LOCK, &a) && S_ISREG(a.st_mode) && (a.st_mode & 0777) == 0600);
 ub_store_close(&S);
 sh("rm -rf /tmp/.ub820 && mkdir -p /tmp/.ub820/store && chmod 700 /tmp/.ub820 /tmp/.ub820/store && touch " UB_STORE_LOCK " && chmod 600 " UB_STORE_LOCK);
 CHECK(!lstat(UB_STORE_LOCK, &a));
 open_store(1);
 CHECK(!lstat(UB_STORE_LOCK, &b) && a.st_ino == b.st_ino && a.st_dev == b.st_dev);
 CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 tj_init(&j); submit_read(&j, MENU, "menu", 0); pump(2000, &j.done);
 ram("x", "x\n"); tj_init(&j); submit_write(&j, "x", "/mnt/usb/sub/ub820_x.cfg"); pump(2000, &j.done);
 ub_store_close(&S);
 CHECK(!lstat(UB_STORE_LOCK, &b) && a.st_ino == b.st_ino);
 open_store(1);
 CHECK(!lstat(UB_STORE_LOCK, &b) && a.st_ino == b.st_ino);
}
/* O2 (D11): a WRITE or MKDIR to a destination that is not owned is refused at submit, and so is a domain
 * whose target or "before" is not owned; reads and a legacy path stay free */
static void a2_o2_owned(void) {
 struct ub_store_job_spec sp;
 struct kv k;
 struct tj j;
 uint32_t id;
 reset(1);
 ram("x", "x\n");
 tj_init(&j);
 CHECK(submit_write(&j, "x", "/mnt/usb/sub/sub.srt") == -1);
 CHECK(submit_write(&j, "x", "/mnt/usb/sub/ub820_x.cfg.old") == -1);
 CHECK(submit_write(&j, "x", "/mnt/usb/LOADER.MKV") == -1);
 CHECK(submit_write(&j, "x", "/mnt/usb/sub/foo/ub820_x") == -1);
 CHECK(submit_write(&j, "x", "/mnt/usb/sub/ub820_x.cfg") == 0);
 memset(&sp, 0, sizeof sp);
 sp.kind = UB_STORE_J_COMPOSED; sp.run_count = 1; sp.op_count = 1; sp.user = &j;
 sp.ops[0] = (struct ub_store_op){UB_UFS_OP_MKDIR, 0, 0, 0, "/mnt/usb/fonts", 0};
 CHECK(ub_store_submit(&S, &sp, &id) == -1);
 sp.ops[0].stick = "/mnt/usb/ub820/fonts";
 CHECK(ub_store_submit(&S, &sp, &id) == 0);
 tj_init(&j); CHECK(submit_read(&j, "/mnt/usb/sub/sub.srt", "srt", 0));   /* reads are free */
 kv_init(&k, 2, "/mnt/usb/sub/other.cfg", 0, 0); CHECK(ub_store_domain_add(&S, &k.d) == -1);
 kv_init(&k, 2, "/mnt/usb/sub/subtitle_style.cfg", 0, "/mnt/usb/sub/style.bak"); CHECK(ub_store_domain_add(&S, &k.d) == -1);
 kv_init(&k, 2, "/mnt/usb/ub820/state/subtitle_style.cfg", "/mnt/usb/sub/subtitle_style.cfg", "/mnt/usb/ub820/state/subtitle_style.before.cfg");
 CHECK(ub_store_domain_add(&S, &k.d) == 0);
 pump(1500, 0);
}
/* O1 (D11): every production destination is owned and passes the store's path grammar (the tool's,
 * store.c path_ok); the per-run log name is shortened
 *) and fits the tool's 64-character component limit */
static void a2_o1_destinations(void) {
 static const char *const anchors[] = {
#define UB_A(p) "/mnt/usb/" p,
  UB_UFS_ANCHOR_LIST(UB_A)
#undef UB_A
 };
 const char *dest[] = {"/mnt/usb/sub/ub820_submenu.log", "/mnt/usb/sub/ub820_submenu.prev.log", "/mnt/usb/sub/" UB_SUB_MEMORY_NAME,
                       "/mnt/usb/sub/" UB_ENC_MEMORY_NAME, "/mnt/usb/sub/subtitle_style.cfg", "/mnt/usb/sub/subtitle_style.yours.cfg",
                       "/mnt/usb/sub/subtitle_style.before.cfg", "/mnt/usb/sub/subtitle_style.yours.before.cfg",
                       STICK_HOSTKEY, STICK_HOSTKEY_BAD, anchors[0]};
 char fallback[300];
 struct tj j;
 int bad = 0;
 reset(1);
 CHECK(!strcmp(anchors[0], "/mnt/usb/sub/ub820_menu.cfg"));
 for (unsigned i = 0; i < sizeof dest / sizeof dest[0]; i++) {
  char name[32];
  snprintf(name, sizeof name, "o1_%u", i);
  ram(name, "x\n");
  tj_init(&j);
  if (!ub_ufs_owned(dest[i]) || submit_write(&j, name, dest[i]) != 0) { printf("  O1: %s refused\n", dest[i]); bad++; continue; }
  pump(2000, &j.done);
 }
 CHECK(bad == 0);
 /* features/log/module.c's per-run fallback as the store spells it, every field at its widest (the boot id
  * cut to 8 characters, a pid of 7 digits, 20 digits of milliseconds) */
 snprintf(fallback, sizeof fallback, "/mnt/usb/sub/ub820_submenu.%.8s.%ld.%llu.log", "ffffffff-ffff-ffff-ffff-ffffffffffff",
          4194304L, 18446744073709551615ull);
 ram("o1_log", "x\n"); tj_init(&j);
 CHECK(ub_ufs_owned(fallback) && strlen(strrchr(fallback, '/') + 1) <= 64u);
 CHECK(submit_write(&j, "o1_log", fallback) == 0);
 pump(2000, &j.done);
 printf("O1: the per-run log name is %u characters long, within the tool's 64\n", (unsigned)strlen(strrchr(fallback, '/') + 1));
}
/* ---- the job generation: B1-B23 ------------------------
 * One generation per job. Each test is a deterministic barrier: a manual clock (the store's time moves only
 * when the test moves it), a driver that never calls ub_store_tick (step: the store samples only at a launch,
 * a reap or a handover), the fake tool's acknowledgment after its last record (endack), and hooks inside the
 * store at the handover (before its sample) and in launch() (after its sample, before its checks). */
#include "platform/store/ident.h"
#include "platform/bus/frame.h"
extern void (*ub_store_test_pre_handover)(void);
extern void (*ub_store_test_pre_fork)(void);
uint8_t ub_store_test_reduce(const struct ub_store_result *r, const uint8_t *ops1, unsigned n1, const uint8_t *ops2, unsigned n2, int inc, uint8_t inc_cls);

static void go_manual(void) { manual_ms = real_ms() + skew; manual = 1; }
static pid_t store_child(void);
/* A pidfd of the store's child (readable once it exited, still unreaped), -1 without a child. */
static int child_exit_fd(void) {
 pid_t pid = store_child();
 int fd = pid > 0 ? (int)syscall(SYS_pidfd_open, pid, 0) : -1;
 if (pid > 0 && fd < 0) { printf("FAIL store_core_test: pidfd_open(%d): %s\n", (int)pid, strerror(errno)); _exit(71); }
 return fd;
}
/* engage's loop without ub_store_tick for up to ms of real time or until *until; adv: manual ms per turn.
 * adv 0, a frozen clock: the store's pipe is handed over only once its child exited, the pipe and the exit
 * together. The child closes its records pipe (EOF) before the kernel makes it waitable; a store that reads
 * that EOF first finds the child alive and retries the reap 20 ms later on its own clock
 * (REAPING), and a frozen clock never gets there (the flakes this test once had).
 * A moving clock serves that retry, so the other drivers hand the pipe over as engage does. */
static void turn(unsigned adv) {             /* one turn of that loop: wait (at most 10 ms), dispatch, drive */
 struct ub_bus_watch w[2];
 struct pollfd p[2];
 unsigned n = ub_store_watch(&S, w, 2);
 int exitfd = n && !adv ? child_exit_fd() : -1;
 for (unsigned i = 0; i < n; i++) { p[i].fd = w[i].fd; p[i].events = w[i].events; p[i].revents = 0; }
 if (exitfd >= 0) {
  struct pollfd e = {exitfd, POLLIN, 0};
  int r;
  while ((r = poll(&e, 1, 10)) < 0 && errno == EINTR) {}
  if (r == 1 && (e.revents & POLLIN)) for (unsigned i = 0; i < n; i++) p[i].revents = POLLIN | POLLHUP;
  close(exitfd);
 } else if (n) { while (poll(p, n, 10) < 0 && errno == EINTR) {} }
 else usleep(5000);
 for (unsigned i = 0; i < n; i++) if (p[i].revents) ub_store_dispatch(&S, p[i].fd, p[i].revents);
 if (manual) manual_ms += adv;
 drive();
}
static void step_adv(int ms, volatile int *until, unsigned adv) {
 uint64_t end = real_ms() + (uint64_t)ms;
 drive();
 while (real_ms() < end && !(until && *until)) turn(adv);
}
static void step(int ms, volatile int *until) { step_adv(ms, until, 5); }
static void step_frozen(int ms, volatile int *until) { step_adv(ms, until, 0); }
static int exists(const char *p) { return !access(p, F_OK); }
static void pump_until_file(const char *p, int ms) { for (int i = 0; i < ms / 10 && !exists(p); i++) pump(10, 0); }
static int foreign_lock(void) { int fd = open(UB_STORE_LOCK, O_RDWR); if (fd >= 0 && flock(fd, LOCK_EX)) { close(fd); fd = -1; } return fd; }
static int lock_held_elsewhere(void) { int fd = open(UB_STORE_LOCK, O_RDWR), held; if (fd < 0) return 0; held = flock(fd, LOCK_EX | LOCK_NB) != 0; close(fd); return held; }
static void swap_b(void) { disk('a', 8); }               /* the same letter and size, another host number: another identity */
static void release(void) { sh("touch /tmp/fake/release"); }
static void fresh_barriers(void) { unlink("/tmp/fake/release"); unlink("/tmp/fake/endack"); unlink("/tmp/fake/exitgo"); }
static void dump_into(char *text, size_t cap) {
 struct ub_bus_json j;
 ub_bus_json_init(&j, (uint8_t *)text, 0, (uint32_t)cap - 1);
 ub_store_dump(&S, &j);
 text[j.pos < cap - 1 ? j.pos : cap - 1] = 0;
}
static const char *dump_text(void) { static char text[16384]; dump_into(text, sizeof text); return text; }
/* The store's child as its dump names it ("pid"; 0: none, every child it forked was reaped). */
static pid_t store_child(void) {
 static char text[16384];
 const char *p;
 dump_into(text, sizeof text);
 p = strstr(text, "\"pid\":");
 if (!p) { printf("FAIL store_core_test: the store's dump names no \"pid\"\n"); fflush(stdout); _exit(71); }
 return (pid_t)atoi(p + 6);
}
/* Frozen-clock waits, ended by what they wait for, never by a slice of real time: a child is a real process,
 * so its end is awaited however long a loaded machine takes (the case watchdog ends a store that never
 * comes back). settle(): everything due at the current manual time has run, every child it forked reaped
 * (for a negative check: a probe launched at this time is in the log once settle() returns). A store that
 * no longer reads its child's pipe while the child has exited unreaped waits for its own clock (the reap
 * retry): on a frozen one that never comes, so it ends the test here with a named failure (the case cannot
 * go on: the store still owns that child and the stick lock). */
static int child_exited(void) {
 int fd = child_exit_fd(), r = 0;
 if (fd >= 0) { struct pollfd e = {fd, POLLIN, 0}; r = poll(&e, 1, 0) == 1; close(fd); }
 return r;
}
static int reap_stalled(const char *who, int line) {
 struct ub_bus_watch w[1];
 if (!(store_child() && !ub_store_watch(&S, w, 1) && child_exited())) return 0;
 printf("FAIL store_core_test:%d: case %s: %s: the store holds an exited child it reaps only when its clock moves\n",
        line, ub_case_now ? ub_case_now : "?", who);
 fflush(stdout);
 _exit(72);
}
static void settle(void) {
 do step_frozen(10, 0); while (!reap_stalled("settle", __LINE__) && store_child());
}
static void frozen_until(volatile int *until) {
 do step_frozen(10, until); while (!*until && !reap_stalled("frozen_until", __LINE__));
}
static int submit_job(struct tj *j, unsigned run_count, const struct ub_store_op *ops, unsigned n) {
 struct ub_store_job_spec sp;
 memset(&sp, 0, sizeof sp);
 sp.kind = UB_STORE_J_COMPOSED; sp.run_count = (uint8_t)run_count; sp.op_count = (uint8_t)n; sp.user = j;
 for (unsigned i = 0; i < n; i++) sp.ops[i] = ops[i];
 return ub_store_submit(&S, &sp, &j->id);
}
static int log_count_runs_with(const char *needle) { return log_has(needle); }
/* hooks: swap once, at the first call (or once the fake child acknowledged its last record) */
static int hook_armed;
static void hook_swap(void) { if (hook_armed) { hook_armed = 0; swap_b(); } }
static void hook_swap_after_ack(void) { if (hook_armed && exists("/tmp/fake/endack")) { hook_armed = 0; swap_b(); } }
static void between_swap(struct tj *j) { (void)j; swap_b(); }
static uint64_t fork_hook_to;
static void hook_clock(void) { if (fork_hook_to) { manual_ms = fork_hook_to; fork_hook_to = 0; } }
static int gen_in(const struct kv *k, uint32_t gen) { for (int i = 0; i < k->ncur; i++) if (k->cur_gens[i] == gen) return 1; return 0; }

/* B1 (J1): admitted with no attachment: NOT_RUN with the reason captured at admission, even when the stick
 * arrives (and the store observes it) before retire() runs */
static void b1_no_attachment(void) {
 struct tj j;
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 undisk('a'); CHECK(wait_state(UB_STORE_M_NONE, 1500));
 tj_init(&j); CHECK(submit_read(&j, MENU, "b1", 0));
 disk('a', 0); ub_store_tick(&S);                       /* observed at the next pass, before retire() */
 drive();
 CHECK(state().media_state == UB_STORE_M_READABLE);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_NOT_RUN && j.res.reason == UB_STORE_W_NO_MEDIA && j.res.media_gen == 0 &&
       j.res.runs == 0 && !log_has(" load "));
}
/* B2 (J6): the control: admitted to gen 1, runs, its receipt names gen 1 */
static void b2_control(void) {
 struct tj j;
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 tj_init(&j); j.peek = RAM "b2"; CHECK(submit_read(&j, MENU, "b2", 0));
 pump(2000, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE && j.res.media_gen == 1 && j.res.runs == 1 && !strcmp(j.saw, "a=1\n"));
}
/* B3 (J7): the raw gate off (no probe can mask it); a foreign lock holds the job; the stick changes; the lock
 * goes; with no tick in between only launch()'s own sample under the lock can see the change: no fork */
static void b3_stale_at_launch(void) {
 struct tj j;
 int lk;
 raw_list = 0; reset(1); raw_list = 1;
 stick("sub/ub820_menu.cfg", "a=1\n");
 pump(100, 0);
 lk = foreign_lock();
 tj_init(&j); CHECK(submit_read(&j, MENU, "b3", 0));
 pump(100, 0);
 CHECK(state().slot_state == UB_STORE_S_LOCKED_OUT && !j.done);
 go_manual();
 swap_b();
 close(lk);
 manual_ms += 300;                                     /* past the lock retry; no tick from here */
 step(500, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_NOT_RUN && j.res.reason == UB_STORE_W_CONTINUITY && j.res.media_gen == 0);
 CHECK(!log_has(" load "));
}
/* B4 (J3, the step-4 path; store-wire r1 #4): a queued write on VERIFIED A; B arrives; the foreign lock goes
 * before B's probe can pass: no write fork, B's target unchanged even after B verifies */
static void b4_queued_write(void) {
 struct tj j;
 int lk;
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 ram("b4", "a=9\n");
 lk = foreign_lock();
 tj_init(&j); CHECK(submit_write(&j, "b4", MENU) == 0);
 pump(100, 0);
 CHECK(state().slot_state == UB_STORE_S_LOCKED_OUT && !j.done);
 go_manual();
 swap_b();
 close(lk);
 manual_ms += 300;
 step(500, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_NOT_RUN && j.res.reason == UB_STORE_W_CONTINUITY && !log_has(" write "));
 manual = 0;
 CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));          /* B's probe passed */
 pump(300, 0);
 CHECK(!log_has(" write ") && stick_is("sub/ub820_menu.cfg", "a=1\n"));
}
/* B5 (J3, flap): both samples taken (removed, then the same tuple back) while a foreign lock holds the job:
 * it ends at the first T1, the lock still held elsewhere */
static void b5_flap(void) {
 struct tj j;
 int lk;
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 lk = foreign_lock();
 tj_init(&j); CHECK(submit_read(&j, MENU, "b5", 0));
 pump(100, 0);
 CHECK(state().slot_state == UB_STORE_S_LOCKED_OUT && !j.done);
 undisk('a'); ub_store_tick(&S); drive();               /* sample 1: removed */
 CHECK(state().media_state == UB_STORE_M_NONE);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_NOT_RUN && j.res.reason == UB_STORE_W_CONTINUITY);
 disk('a', 0); ub_store_tick(&S); drive();              /* sample 2: the same tuple, another generation */
 CHECK(state().media_state == UB_STORE_M_READABLE && state().media_gen == 3);
 close(lk);
 pump(200, 0);
 CHECK(!log_has(" load "));
}
/* B7 (J4, J5, R6): a T6 job retires from the queue (T1, or its deadline) while the probe holds the runner:
 * the probe keeps the slot and the lock */
static void b7_t6_retire_while_active(int by_expiry) {
 struct tj x;
 reset(1);
 plan("probefail 7\nprobefail 3\nhold\n");             /* MM_RAW: reads in mode r; the read finds no mount (T6); the probe retry holds */
 fresh_barriers();
 stick("sub/ub820_menu.cfg", "a=1\n");
 pump(60, 0);
 tj_init(&x); CHECK(submit_read(&x, MENU, "b7", 0));
 pump(100, 0);
 CHECK(log_has("plan=probefail") == 2 && !x.done);
 skew += 300; pump(150, 0);                             /* the probe retry (0.25 s) runs and holds; the read waits */
 CHECK(log_has("plan=hold") == 1 && state().slot_state == UB_STORE_S_RUNNING && !x.done);
 if (by_expiry) skew += 10000; else swap_b();
 pump(150, &x.done);
 CHECK(x.done == 1 && x.res.cls == UB_STORE_C_FAILED && x.res.reason == (by_expiry ? UB_STORE_W_LATE : UB_STORE_W_CONTINUITY) &&
       x.res.runs == 1 && x.res.op_class[0][0] == UB_UFS_CONTINUITY && x.res.media_gen == 1 && !x.res.late);
 CHECK(state().slot_state == UB_STORE_S_RUNNING || state().slot_state == UB_STORE_S_OVERDUE);   /* the probe keeps the runner */
 CHECK(lock_held_elsewhere());                                                                    /* and its lock */
 release(); pump(800, 0);
 CHECK(state().slot_state == UB_STORE_S_IDLE || state().slot_state == UB_STORE_S_LOCKED_OUT);
}
/* B8 (R8): the child reports MM_BRACKET; the sysfs identity never changes: T1 all the same; the queued job
 * retires; the next probe is armed after its backoff, not at once */
static void b8_child_bracket(void) {
 struct tj x, y;
 uint32_t gen;
 int probes;
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 plan("holdlatefail 4\n");                              /* MM_BRACKET at the op's next check site */
 fresh_barriers();
 tj_init(&x); tj_init(&y);
 CHECK(submit_read(&x, MENU, "b8x", 0));
 pump(200, 0);
 CHECK(log_has("plan=holdlatefail") == 1);
 CHECK(submit_read(&y, MENU, "b8y", 0));
 gen = state().media_gen;
 go_manual();
 release();
 frozen_until(&x.done); frozen_until(&y.done);
 CHECK(x.done == 1 && x.res.cls == UB_STORE_C_FAILED && x.res.reason == UB_STORE_W_CONTINUITY && x.res.op_class[0][0] == UB_UFS_CONTINUITY);
 CHECK(y.done == 1 && y.res.cls == UB_STORE_C_NOT_RUN && y.res.reason == UB_STORE_W_CONTINUITY);
 CHECK(state().media_gen == gen + 1 && state().media_state == UB_STORE_M_READABLE);
 CHECK(strstr(dump_text(), "\"src\":1,\"from\":4,\"to\":3") != 0);   /* the ring: a child-seen T1 */
 probes = log_has("probe");
 settle();
 CHECK(log_has("probe") == probes);                     /* not at once: the probe waits for its backoff */
 manual_ms += 260; settle();
 CHECK(log_has("probe") == probes + 1);                 /* and then runs */
}
/* B9 (R8, cleanup): a verified replacement whose cleanup check reports MM_BRACKET: the write stays DONE (the
 * replacement was verified), T1 is forced */
static void b9_cleanup_bracket(void) {
 struct tj j;
 uint32_t gen;
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 ram("b9", "a=9\n");
 plan("raw 0 1.0.0.0.4 2.0.13.1.1 5.0.18.0.8 6.0.23.0.0 7.0.24.0.0 3.0.26.0.4 9.0.0.0.1\n");
 gen = state().media_gen;
 tj_init(&j); CHECK(submit_write(&j, "b9", MENU) == 0);
 pump(1500, &j.done);
 CHECK(j.done == 1 && j.res.op_class[0][0] == UB_UFS_DONE && j.res.cls == UB_STORE_C_DURABLE && j.res.media_gen == gen);
 CHECK(state().media_gen == gen + 1);
}
/* B10/B11 (J13, J20): every record (END included) delivered on A, then B, then the reap and the handover
 * with no tick: neither the bytes nor the absence are handed over, the RAM output is gone */
static void b10_read_after_end(int present) {
 struct tj j;
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 if (present) stick("sub/ub820_menu.cfg", "a=1\n");
 plan("holdexit\n"); fresh_barriers();
 tj_init(&j); j.peek = RAM "b10"; CHECK(submit_read(&j, MENU, "b10", 0));
 pump_until_file("/tmp/fake/endack", 3000);
 CHECK(exists("/tmp/fake/endack"));
 go_manual(); swap_b(); release();
 step(2000, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_FAILED && j.res.reason == UB_STORE_W_CONTINUITY &&
       j.res.op_class[0][0] == UB_UFS_CONTINUITY && j.res.media_gen == 1 && !j.saw[0]);
 CHECK(!exists(RAM "b10"));
}
/* B12 (J13 write control): a write that ended DONE on A keeps its true outcome after B: DURABLE, gen A */
static void b12_write_after_end(void) {
 struct tj j;
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n"); ram("b12", "a=9\n");
 plan("holdexit\n"); fresh_barriers();
 tj_init(&j); CHECK(submit_write(&j, "b12", MENU) == 0);
 pump_until_file("/tmp/fake/endack", 3000);
 go_manual(); swap_b(); release();
 step(2000, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE && j.res.op_class[0][0] == UB_UFS_DONE && j.res.media_gen == 1);
 CHECK(stick_is("sub/ub820_menu.cfg", "a=9\n"));
}
/* B13 (J13, the reap check alone: a probe has no handover): a probe whose records all came on A, B before
 * its reap: no VERIFIED for A in the ring */
static void b13_probe_after_end(void) {
 reset(1);
 plan("holdexit\n"); fresh_barriers();
 pump_until_file("/tmp/fake/endack", 3000);
 CHECK(exists("/tmp/fake/endack") && state().media_state == UB_STORE_M_READABLE);
 go_manual(); swap_b(); release();
 step(1500, 0);
 CHECK(state().media_gen >= 2);
 CHECK(strstr(dump_text(), "\"to\":4,\"mm\":0,\"gen\":1}") == 0);   /* never verified under gen 1 */
}
/* B14 (J20, R7): the handover check alone: the hook changes the stick after the event was prepared and
 * before the handover sample; the reap's check had passed */
static void b14_handover(void) {
 struct tj j;
 static struct kv k;
 /* (a) JOB_DONE of a read */
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 tj_init(&j); j.peek = RAM "b14a";
 ub_store_test_pre_handover = hook_swap; hook_armed = 1;
 CHECK(submit_read(&j, MENU, "b14a", 0));
 pump(2000, &j.done);
 CHECK(!hook_armed && j.done == 1 && j.res.cls == UB_STORE_C_FAILED && j.res.reason == UB_STORE_W_CONTINUITY &&
       j.res.op_class[0][0] == UB_UFS_CONTINUITY && !j.saw[0]);
 /* (b) JOB_BETWEEN: no BETWEEN after the change; the job ends with run 1's read withheld */
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 {
  struct ub_store_op ops[1] = {{UB_UFS_OP_LOAD, 0, 0, 0, MENU, RAM "b14b"}};
  tj_init(&j); j.decision = UB_STORE_CONT_DONE;
  hook_armed = 1;
  CHECK(submit_job(&j, 2, ops, 1) == 0);
  pump(2000, &j.done);
 }
 CHECK(!hook_armed && j.between_calls == 0 && j.done == 1 && j.res.cls == UB_STORE_C_FAILED &&
       j.res.reason == UB_STORE_W_CONTINUITY && j.res.op_class[0][0] == UB_UFS_CONTINUITY);
 /* (c) DOMAIN_VIEWED with bytes, (d) with 0 bytes (ABSENT): the stale notification, never a gen-1 view */
 for (int absent = 0; absent < 2; absent++) {
  reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
  if (!absent) stick("sub/ub820_menu.cfg", "a=1\n");
  hook_armed = 1;
  kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
  for (int i = 0; i < 100 && hook_armed; i++) pump(20, 0);
  CHECK(!hook_armed && k.stale_calls >= 1 && !gen_in(&k, 1));
 }
 /* (e) the view a flush derives after its run 2: withheld; its SAVED settlement keeps A */
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 pump(1500, 0);
 CHECK(k.viewed_current);
 plan("ok\nholdexit\n"); fresh_barriers();
 k.ncur = 0; k.nsets = 0;
 ub_store_test_pre_handover = hook_swap_after_ack; hook_armed = 1;
 kv_set(&k, "b", "2"); ub_store_changed(&S, 1, UB_STORE_NOW);
 pump_until_file("/tmp/fake/endack", 3000);
 release();
 for (int i = 0; i < 100 && !k.nsets; i++) pump(20, 0);
 CHECK(!hook_armed && k.nsets >= 1 && k.sets[0].saved == UB_STORE_SAVED && k.sets[0].gen == 1 && k.sets[0].mark != 0);
 CHECK(!gen_in(&k, 1) || k.ncur == 1);                  /* run 1's view only (before the change), none after run 2 */
 ub_store_test_pre_handover = 0; hook_armed = 0;
}
/* B15 (model 5.2 rules 3 and 5): 2-run jobs whose run 2 does not complete */
static uint8_t b15_case(int run1_write, int how, int ops2_write, uint8_t *reason) {
 static struct tj j;
 struct ub_store_op w1[2] = {{UB_UFS_OP_WRITE, 0, 0, 0, "/mnt/usb/sub/ub820_b15.cfg", RAM "b15w"}, {UB_UFS_OP_LOAD, 0, 0, 0, MENU, RAM "b15l"}};
 struct ub_store_op r1[1] = {{UB_UFS_OP_LOAD, 0, 0, 0, MENU, RAM "b15l"}};
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n"); ram("b15w", "w=1\n");
 tj_init(&j);
 j.ops2[0] = ops2_write ? (struct ub_store_op){UB_UFS_OP_WRITE, 0, 0, 0, "/mnt/usb/sub/ub820_b15b.cfg", RAM "b15l"}
                        : (struct ub_store_op){UB_UFS_OP_READ, 0, 0, 0, "/mnt/usb/sub/ub820_other.cfg", RAM "b15r"};
 j.n2 = 1;
 switch (how) {
 case 0: j.decision = UB_STORE_CONT_DONE; break;                               /* J17 */
 case 1: j.decision = UB_STORE_CONT_ABORT; break;                              /* J18 */
 case 2: j.decision = -1; break;                                               /* J18, unanswered */
 case 3: j.decision = UB_STORE_CONT_RUN; j.on_between = between_swap; break;  /* J16: the change after BETWEEN */
 case 4: plan("holdexit\n"); fresh_barriers(); j.decision = UB_STORE_CONT_DONE; break;   /* J14 */
 case 5: j.decision = UB_STORE_CONT_DONE; ub_store_test_pre_handover = hook_swap; hook_armed = 1; break;   /* J15 */
 }
 CHECK(submit_job(&j, 2, run1_write ? w1 : r1, run1_write ? 2 : 1) == 0);
 if (how == 4) {
  pump_until_file("/tmp/fake/endack", 3000);
  go_manual(); swap_b(); release();
  step(2000, &j.done);
 } else pump(2500, &j.done);
 ub_store_test_pre_handover = 0; hook_armed = 0;
 CHECK(j.done == 1);
 *reason = j.res.reason;
 return j.res.cls;
}
static void b15_incomplete_run2(void) {
 uint8_t why;
 CHECK(b15_case(1, 0, 0, &why) == UB_STORE_C_DURABLE);
 CHECK(b15_case(1, 1, 0, &why) == UB_STORE_C_UNKNOWN && why == UB_STORE_W_COMPOSE);
 CHECK(b15_case(1, 2, 0, &why) == UB_STORE_C_UNKNOWN && why == UB_STORE_W_COMPOSE);
 CHECK(b15_case(1, 3, 0, &why) == UB_STORE_C_UNKNOWN && why == UB_STORE_W_CONTINUITY);
 CHECK(b15_case(1, 3, 1, &why) == UB_STORE_C_UNKNOWN && why == UB_STORE_W_CONTINUITY);
 CHECK(b15_case(1, 4, 0, &why) == UB_STORE_C_UNKNOWN && why == UB_STORE_W_CONTINUITY);
 CHECK(b15_case(1, 5, 0, &why) == UB_STORE_C_UNKNOWN && why == UB_STORE_W_CONTINUITY);
 CHECK(b15_case(0, 5, 0, &why) == UB_STORE_C_FAILED && why == UB_STORE_W_CONTINUITY);
 CHECK(b15_case(0, 3, 0, &why) == UB_STORE_C_NOT_RUN && why == UB_STORE_W_CONTINUITY);
 CHECK(b15_case(0, 1, 0, &why) == UB_STORE_C_FAILED && why == UB_STORE_W_COMPOSE);
}
/* B16 (model 6.1): a verified replacement whose cleanup check fails MM_VENDOR (T5, the same epoch) in run 1;
 * run 2 is a mode-r read: the hold stops it */
static void b16_run2_hold(void) {
 struct tj j;
 struct ub_store_op w1[1] = {{UB_UFS_OP_WRITE, 0, 0, 0, MENU, RAM "b16w"}};
 uint32_t gen;
 int runs;
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n"); ram("b16w", "a=9\n");
 plan("raw 0 1.0.0.0.4 2.0.13.1.1 5.0.18.0.8 6.0.23.0.0 7.0.24.0.0 3.0.26.0.3 9.0.0.0.1\n");
 gen = state().media_gen;
 tj_init(&j); j.decision = UB_STORE_CONT_RUN;
 j.ops2[0] = (struct ub_store_op){UB_UFS_OP_LOAD, 0, 0, 0, "/mnt/usb/sub/ub820_other.cfg", RAM "b16r"}; j.n2 = 1;
 runs = log_has("run ");
 CHECK(submit_job(&j, 2, w1, 1) == 0);
 pump(1500, &j.done);
 CHECK(j.between_calls == 1 && j.done == 1 && log_has("run ") == runs + 1);   /* run 2 never forked */
 CHECK(j.res.cls == UB_STORE_C_UNKNOWN && j.res.op_class[0][0] == UB_UFS_DONE && state().media_gen == gen &&
       state().media_state == UB_STORE_M_READABLE);
}
/* B17: compose changes the stick (the test domain's hook): run 2 is not launched (the sample comes after
 * compose and staging); the settlement covers the mark */
static void b17_compose_swap(void) {
 static struct kv k;
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 pump(1500, 0);
 CHECK(k.viewed_current);
 k.compose_cb = swap_b; k.nsets = 0;
 kv_set(&k, "b", "2"); ub_store_changed(&S, 1, UB_STORE_NOW);
 for (int i = 0; i < 100 && !k.nsets; i++) pump(20, 0);
 k.compose_cb = 0;
 CHECK(k.compose_calls == 1 && !log_has(" write ") && k.nsets >= 1 && k.sets[0].saved == UB_STORE_NOT_SAVED && k.sets[0].mark != 0 &&
       k.sets[0].reason == UB_STORE_W_CONTINUITY);
}
/* B18 (J10): exit 127 with nothing written; the stick changes after the fork and before the owner processes
 * the exit: no second fork. The control relaunches. Run 2: run 1's receipt kept; its staged input survives */
static void b18_exec_retry(void) {
 struct tj j;
 /* (a) stale */
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 plan("hold127\nok\n"); fresh_barriers();
 tj_init(&j); CHECK(submit_read(&j, MENU, "b18a", 0));
 pump_until_file("/tmp/fake/endack", 3000);
 go_manual(); swap_b(); release();
 step(1500, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_FAILED && j.res.reason == UB_STORE_W_CONTINUITY && j.res.runs == 1 &&
       j.res.media_gen == 1 && j.res.op_class[0][0] == UB_UFS_FAILED && log_has(" load ") == 1);
 /* (b) the control: the same generation relaunches once */
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 plan("exit 127\nok\n");
 tj_init(&j); CHECK(submit_read(&j, MENU, "b18b", 0));
 pump(2000, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE && log_has(" load ") == 2);
 /* (c) run 2: its input (run 1's output) survives the relaunch (no sweep on a held lock) */
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 plan("ok\nexit 127\nok\n");
 {
  struct ub_store_op r1[1] = {{UB_UFS_OP_LOAD, 0, 0, 0, MENU, RAM "b18in"}};
  tj_init(&j); j.decision = UB_STORE_CONT_RUN;
  j.ops2[0] = (struct ub_store_op){UB_UFS_OP_WRITE, 0, 0, 0, "/mnt/usb/sub/ub820_b18.cfg", RAM "b18in"}; j.n2 = 1;
  CHECK(submit_job(&j, 2, r1, 1) == 0);
  pump(3000, &j.done);
 }
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE && j.res.runs == 2 && stick_is("sub/ub820_b18.cfg", "a=1\n"));
 /* (d) run 2 stale: run 1's receipt kept */
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 plan("ok\nhold127\nok\n"); fresh_barriers();
 {
  struct ub_store_op r1[1] = {{UB_UFS_OP_LOAD, 0, 0, 0, MENU, RAM "b18d"}};
  tj_init(&j); j.decision = UB_STORE_CONT_RUN;
  j.ops2[0] = (struct ub_store_op){UB_UFS_OP_READ, 0, 0, 0, "/mnt/usb/sub/ub820_other.cfg", RAM "b18e"}; j.n2 = 1;
  CHECK(submit_job(&j, 2, r1, 1) == 0);
  pump_until_file("/tmp/fake/endack", 3000);
  go_manual(); swap_b(); release();
  step(1500, &j.done);
 }
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_FAILED && j.res.reason == UB_STORE_W_CONTINUITY && j.res.runs == 2 &&
       j.res.op_class[0][0] == UB_UFS_DONE && j.res.op_class[1][0] == UB_UFS_FAILED && log_has(" read ") == 1);
}
/* B19 (J22): a complete exit 3 marks the first unbegun op NO_LAYER; a contradictory status keeps the grammar */
static void b19_no_layer(void) {
 struct tj j;
 struct ub_store_op w2[2] = {{UB_UFS_OP_WRITE, 0, 0, 0, "/mnt/usb/sub/ub820_b19a.cfg", RAM "b19a"},
                             {UB_UFS_OP_WRITE, 0, 0, 0, "/mnt/usb/sub/ub820_b19b.cfg", RAM "b19b"}};
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 ram("b19a", "x"); ram("b19b", "y");
 plan("raw 3 1.0.0.0.4 9.0.0.9.0\n");                   /* op 0 W1a 9, then UFS_Init failed before op 1 */
 tj_init(&j); CHECK(submit_job(&j, 1, w2, 2) == 0);
 pump(1500, &j.done);
 CHECK(j.done == 1 && j.res.op_class[0][0] == UB_UFS_TOO_LARGE && j.res.op_class[0][1] == UB_UFS_NO_LAYER && j.res.cls == UB_STORE_C_FAILED);
 plan("raw 3 1.0.0.0.4\n");                             /* exit 3 after op 0 began: not complete, no NO_LAYER */
 tj_init(&j); ram("b19a", "x"); ram("b19b", "y"); CHECK(submit_job(&j, 1, w2, 2) == 0);
 pump(1500, &j.done);
 CHECK(j.done == 1 && j.res.op_class[0][0] != UB_UFS_NO_LAYER && j.res.op_class[0][1] != UB_UFS_NO_LAYER);
}
/* B20 (J5, J23, model 8): the admission deadline and T4 writes */
static void b20_admission(void) {
 struct tj j, x;
 int lk;
 uint64_t t0;
 /* J23: a write on a permanent T4 stick, submitted after T4 and queued before the probe that ends T4 */
 reset(1);
 plan("probefail 6\n"); pump(300, 0);
 CHECK(state().media_reason == UB_STORE_W_UNVERIFIABLE);
 ram("b20", "a=9\n");
 go_manual();
 tj_init(&j); CHECK(submit_write(&j, "b20", MENU) == 0);
 frozen_until(&j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_NOT_RUN && j.res.reason == UB_STORE_W_UNVERIFIABLE && !log_has(" write "));
 reset(1);
 plan("holdprobefail 6\n"); fresh_barriers(); pump(100, 0);
 ram("b20", "a=9\n");
 tj_init(&j); CHECK(submit_write(&j, "b20", MENU) == 0);
 release(); pump(500, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_NOT_RUN && j.res.reason == UB_STORE_W_UNVERIFIABLE);
 /* the exact cutoff (>=), under a foreign lock, with its own wakeup */
 raw_list = 0; reset(1); raw_list = 1;
 stick("sub/ub820_menu.cfg", "a=1\n"); pump(100, 0);
 lk = foreign_lock();
 go_manual(); t0 = manual_ms;
 tj_init(&j); CHECK(submit_read(&j, MENU, "b20a", 0));
 settle();
 CHECK(!j.done && ub_store_deadline(&S) <= t0 + UB_STORE_ADMIT_MS);
 manual_ms = t0 + UB_STORE_ADMIT_MS - 1; settle();
 CHECK(!j.done && ub_store_deadline(&S) == t0 + UB_STORE_ADMIT_MS);   /* its own wakeup, before the next lock attempt */
 manual_ms = t0 + UB_STORE_ADMIT_MS; frozen_until(&j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_NOT_RUN && j.res.reason == UB_STORE_W_LATE && !j.res.late && !log_has(" load "));
 close(lk);
 /* a launch crossing it: the clock passes the deadline between retire() and the fork decision */
 raw_list = 0; reset(1); raw_list = 1;
 stick("sub/ub820_menu.cfg", "a=1\n"); pump(100, 0);
 lk = foreign_lock();
 go_manual(); t0 = manual_ms;
 tj_init(&j); CHECK(submit_read(&j, MENU, "b20b", 0));
 settle();
 manual_ms = t0 + UB_STORE_ADMIT_MS - 10;
 close(lk);
 fork_hook_to = t0 + UB_STORE_ADMIT_MS; ub_store_test_pre_fork = hook_clock;
 frozen_until(&j.done);
 ub_store_test_pre_fork = 0;
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_NOT_RUN && j.res.reason == UB_STORE_W_LATE && !log_has(" load "));
 /* the runner busy: a queued job still retires at its deadline */
 raw_list = 0; reset(1); raw_list = 1;
 stick("sub/ub820_menu.cfg", "a=1\n"); pump(100, 0);
 plan("hold\n"); fresh_barriers();
 tj_init(&x); CHECK(submit_read(&x, MENU, "b20x", 0));
 pump(200, 0);
 CHECK(state().slot_state == UB_STORE_S_RUNNING);
 go_manual(); t0 = manual_ms;
 tj_init(&j); CHECK(submit_read(&j, MENU, "b20c", 0));
 manual_ms = t0 + UB_STORE_ADMIT_MS; frozen_until(&j.done);           /* x's child holds: no settle() */
 CHECK(j.done == 1 && j.res.reason == UB_STORE_W_LATE && state().slot_state == UB_STORE_S_RUNNING);
 manual = 0; release(); pump(1000, &x.done);
 /* a hot mount just before and just after the deadline (T6 attempts, raw off) */
 for (int after = 0; after < 2; after++) {
  raw_list = 0; reset(1); raw_list = 1;
  stick("sub/ub820_menu.cfg", "a=1\n"); pump(100, 0);
  plan("probefail 3\nok\n");
  go_manual(); t0 = manual_ms;
  tj_init(&j); CHECK(submit_read(&j, MENU, "b20d", 0));
  settle();
  CHECK(!j.done && log_has("plan=probefail") == 1);
  manual_ms = t0 + UB_STORE_ADMIT_MS - (after ? 0 : 10);
  frozen_until(&j.done);
  if (after) CHECK(j.done == 1 && j.res.cls == UB_STORE_C_FAILED && j.res.reason == UB_STORE_W_LATE && j.res.op_class[0][0] == UB_UFS_CONTINUITY && log_has(" load ") == 1);
  else CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE && log_has(" load ") == 2);
 }
 /* an admission during the slow probe backoff brings one probe forward, at most once per UB_STORE_ADMIT_MS */
 {
  static struct kv k;
  int probes;
  reset(1);
  plan("probefail 5\nprobefail 5\nprobefail 5\nprobefail 5\nprobefail 5\nprobefail 5\nprobefail 5\nprobefail 5\n");
  kv_init(&k, 1, MENU, 0, 0); dom_add(&k);           /* something waits: probes retry */
  go_manual();
  /* each probe runs to its reap at its own manual time (settle), however long real time it takes */
  for (int n = 1; n <= 6; n++) { settle(); if (n < 6) manual_ms += 6000; }
  probes = log_has("plan=probefail");
  CHECK(probes == 6);                                  /* the first and five fast retries: now the 30 s backoff */
  manual_ms += 1000; settle();
  CHECK(log_has("plan=probefail") == probes);
  tj_init(&j); CHECK(submit_read(&j, MENU, "b20e", 0));
  settle();
  CHECK(log_has("plan=probefail") == probes + 1);      /* brought forward */
  manual_ms += 1000;
  tj_init(&x); CHECK(submit_read(&x, MENU, "b20f", 0));
  settle();
  CHECK(log_has("plan=probefail") == probes + 1);      /* not twice within UB_STORE_ADMIT_MS */
 }
}
/* B21 (model 5.2): the reducer's ordered rules, then one end to end */
static uint8_t red(const uint8_t *ops1, const uint8_t *cls1, unsigned n1, const uint8_t *ops2, const uint8_t *cls2, unsigned n2, uint8_t runs, int inc, uint8_t inc_cls) {
 struct ub_store_result r;
 memset(&r, 0, sizeof r); memset(r.op_class, 0xff, sizeof r.op_class);
 r.runs = runs;
 for (unsigned i = 0; i < n1; i++) r.op_class[0][i] = cls1[i];
 for (unsigned i = 0; i < n2; i++) r.op_class[1][i] = cls2[i];
 return ub_store_test_reduce(&r, ops1, n1, ops2, n2, inc, inc_cls);
}
static void b21_reducer(void) {
 const uint8_t OW = UB_UFS_OP_WRITE, OL = UB_UFS_OP_LOAD;
 const uint8_t ww[2] = {OW, OW}, lw[2] = {OL, OW}, w1[1] = {OW}, l1[1] = {OL};
 { const uint8_t c[1] = {0xff}; CHECK(red(w1, c, 1, 0, 0, 0, 0, 0, 0) == UB_STORE_C_NOT_RUN); }                         /* 1 */
 { const uint8_t c[2] = {UB_UFS_DONE, UB_UFS_UNKNOWN}; CHECK(red(ww, c, 2, 0, 0, 0, 1, 0, 0) == UB_STORE_C_UNKNOWN); }      /* 2 */
 { const uint8_t c[2] = {UB_UFS_DONE, UB_UFS_FAILED}; CHECK(red(ww, c, 2, 0, 0, 0, 1, 0, 0) == UB_STORE_C_UNKNOWN); }       /* 3: .bad DONE, key FAILED */
 { const uint8_t c[2] = {UB_UFS_DONE, UB_UFS_RESTORED}; CHECK(red(ww, c, 2, 0, 0, 0, 1, 0, 0) == UB_STORE_C_UNKNOWN); }     /* 3 before 4 */
 { const uint8_t c[2] = {UB_UFS_RESTORED, UB_UFS_FAILED}; CHECK(red(ww, c, 2, 0, 0, 0, 1, 0, 0) == UB_STORE_C_RESTORED); }  /* 4: not shadowed */
 { const uint8_t c[1] = {UB_UFS_DONE}; CHECK(red(w1, c, 1, 0, 0, 0, 1, 1, UB_STORE_C_FAILED) == UB_STORE_C_UNKNOWN); }       /* 3: incomplete run 2 */
 { const uint8_t c[1] = {UB_UFS_DONE}; CHECK(red(l1, c, 1, 0, 0, 0, 1, 1, UB_STORE_C_NOT_RUN) == UB_STORE_C_NOT_RUN); }      /* 5: J16 */
 { const uint8_t c[1] = {UB_UFS_DONE}; CHECK(red(l1, c, 1, 0, 0, 0, 1, 1, UB_STORE_C_FAILED) == UB_STORE_C_FAILED); }        /* 5: J14/J15/J18 */
 { const uint8_t c[2] = {UB_UFS_CONTINUITY, UB_UFS_DONE}; CHECK(red(lw, c, 2, 0, 0, 0, 1, 0, 0) == UB_STORE_C_DURABLE); }   /* 6: a read withheld */
 { const uint8_t c[2] = {UB_UFS_ABSENT, 0xff}; CHECK(red(lw, c, 2, 0, 0, 0, 1, 0, 0) == UB_STORE_C_DURABLE); }              /* 7: skipped after "!" */
 { const uint8_t c[1] = {UB_UFS_DONE}, c2[1] = {0xff}; CHECK(red(w1, c, 1, w1, c2, 1, 1, 1, UB_STORE_C_NOT_RUN) == UB_STORE_C_UNKNOWN); }   /* run 2 unreached */
 { const uint8_t c[1] = {UB_UFS_FAILED}; CHECK(red(l1, c, 1, 0, 0, 0, 1, 0, 0) == UB_STORE_C_FAILED); }                      /* 8 */
 { const uint8_t c[2] = {UB_UFS_FAILED, UB_UFS_FAILED}; CHECK(red(ww, c, 2, 0, 0, 0, 1, 0, 0) == UB_STORE_C_FAILED); }       /* 8: no rename */
 /* end to end: load; write, both DONE on A; the stick changes at the handover: DURABLE W_CONTINUITY, load 13 */
 {
  struct tj j;
  struct ub_store_op ops[2] = {{UB_UFS_OP_LOAD, 0, 0, 0, MENU, RAM "b21l"}, {UB_UFS_OP_WRITE, 0, 0, 0, "/mnt/usb/sub/ub820_b21.cfg", RAM "b21w"}};
  reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
  stick("sub/ub820_menu.cfg", "a=1\n"); ram("b21w", "w=1\n");
  tj_init(&j); ub_store_test_pre_handover = hook_swap; hook_armed = 1;
  CHECK(submit_job(&j, 1, ops, 2) == 0);
  pump(2000, &j.done);
  ub_store_test_pre_handover = 0; hook_armed = 0;
  CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE && j.res.reason == UB_STORE_W_CONTINUITY &&
        j.res.op_class[0][0] == UB_UFS_CONTINUITY && j.res.op_class[0][1] == UB_UFS_DONE && stick_is("sub/ub820_b21.cfg", "w=1\n"));
 }
}
/* B22 (R9): the fence on every pass: a mark-0 settlement in the same pull, also with the runner busy and
 * LOCKED_OUT before the lock retry; two domains in order; a T1 at reap before B's probe */
static void b22_fence(void) {
 static struct kv k, k2;
 struct tj j;
 int lk, before;
 reset(0); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));          /* the write gate closed */
 stick("sub/ub820_menu.cfg", "a=1\n");
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 kv_init(&k2, 2, "/mnt/usb/sub/ub820_subtitles.cfg", 0, 0); dom_add(&k2);
 pump(1500, 0);
 /* (a) idle: the first pull */
 before = k.settled_calls;
 kv_set(&k, "b", "2"); ub_store_changed(&S, 1, UB_STORE_LATER);
 drive();
 CHECK(k.settled_calls == before + 1 && k.last_mark == 0 && k.last_saved == UB_STORE_APPLIED_ONLY);
 /* (b) another job RUNNING */
 plan("hold\n"); fresh_barriers();
 tj_init(&j); CHECK(submit_read(&j, MENU, "b22", 0));
 pump(200, 0);
 CHECK(state().slot_state == UB_STORE_S_RUNNING);
 before = k.settled_calls;
 kv_set(&k, "c", "3"); ub_store_changed(&S, 1, UB_STORE_LATER);
 drive();
 CHECK(k.settled_calls == before + 1 && k.last_mark == 0);
 release(); pump(1000, &j.done);
 /* (c) LOCKED_OUT, before the lock retry */
 lk = foreign_lock();
 tj_init(&j); CHECK(submit_read(&j, MENU, "b22b", 0));
 pump(60, 0);
 CHECK(state().slot_state == UB_STORE_S_LOCKED_OUT);
 before = k.settled_calls;
 kv_set(&k, "d", "4"); ub_store_changed(&S, 1, UB_STORE_LATER);
 drive();
 CHECK(k.settled_calls == before + 1 && k.last_mark == 0);
 /* (d) two domains in the same pull, in order */
 nsettled_order = 0;
 kv_set(&k2, "x", "1"); ub_store_changed(&S, 2, UB_STORE_LATER);
 kv_set(&k, "e", "5"); ub_store_changed(&S, 1, UB_STORE_LATER);
 drive();
 CHECK(nsettled_order >= 2 && settled_order[0] == 1 && settled_order[1] == 2);
 close(lk); pump(1000, &j.done);
 /* (e) the gate open: a deferred commit on VERIFIED A; T1 found at a reap (no tick) before B's probe:
  * NOT_SAVED before any flush on B */
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 pump(1500, 0);
 CHECK(k.viewed_current);
 plan("holdexit\n"); fresh_barriers();
 tj_init(&j); CHECK(submit_read(&j, MENU, "b22c", 0));
 pump_until_file("/tmp/fake/endack", 3000);
 kv_set(&k, "f", "6"); ub_store_changed(&S, 1, UB_STORE_LATER);    /* deferred: the debounce has not passed */
 before = k.settled_calls;
 go_manual(); swap_b(); release();
 step(1500, &j.done);
 CHECK(k.settled_calls == before + 1 && k.last_mark == 0 && k.last_saved == UB_STORE_NOT_SAVED && !log_has(" write "));
 /* (f) an expired T6 hold under another hold: the next wakeup is not in the past */
 raw_list = 0; reset(1); raw_list = 1;
 stick("sub/ub820_menu.cfg", "a=1\n"); pump(100, 0);
 plan("probefail 3\n");
 go_manual();
 tj_init(&j); CHECK(submit_read(&j, MENU, "b22d", 0));
 settle();
 CHECK(!j.done && log_has("plan=probefail") == 1);
 lk = foreign_lock();
 manual_ms += 300; settle();
 CHECK(ub_store_deadline(&S) > manual_ms);
 close(lk);
}
/* B23 (model 10): a readlink failure other than ENOENT is UNREADABLE (fail-closed); ENOENT is no candidate */
static void b23_ident(void) {
 struct ub_ufs_media m;
 reset(1);
 CHECK(ub_ident_sysfs(W, &m) == UB_IDENT_READABLE);                /* sda only; sdb..sde: ENOENT */
 sh("mkdir -p " W "/sys/block/sdb && echo x > " W "/sys/block/sdb/device");   /* readlink of a plain file: EINVAL */
 CHECK(ub_ident_sysfs(W, &m) == UB_IDENT_UNREADABLE);
 sh("rm -rf " W "/sys/block/sdb");
 CHECK(ub_ident_sysfs(W, &m) == UB_IDENT_READABLE);
}
static void amendment3(void) {
 UB_CASE("amendment3", b1_no_attachment);
 UB_CASE("amendment3", b2_control);
 UB_CASE("amendment3", b3_stale_at_launch);
 UB_CASE("amendment3", b4_queued_write);
 UB_CASE("amendment3", b5_flap);
 UB_CASE_ARG("amendment3", b7_t6_retire_while_active, 0);
 UB_CASE_ARG("amendment3", b7_t6_retire_while_active, 1);
 UB_CASE("amendment3", b8_child_bracket);
 UB_CASE("amendment3", b9_cleanup_bracket);
 UB_CASE_ARG("amendment3", b10_read_after_end, 1);
 UB_CASE_ARG("amendment3", b10_read_after_end, 0);
 UB_CASE("amendment3", b12_write_after_end);
 UB_CASE("amendment3", b13_probe_after_end);
 UB_CASE("amendment3", b14_handover);
 UB_CASE("amendment3", b15_incomplete_run2);
 UB_CASE("amendment3", b16_run2_hold);
 UB_CASE("amendment3", b17_compose_swap);
 UB_CASE("amendment3", b18_exec_retry);
 UB_CASE("amendment3", b19_no_layer);
 UB_CASE("amendment3", b20_admission);
 UB_CASE("amendment3", b21_reducer);
 UB_CASE("amendment3", b22_fence);
 UB_CASE("amendment3", b23_ident);
 manual = 0;
}

/* ---- the job generation rules: one regression each -- */
extern void (*ub_store_test_at_fork)(void);
extern int ub_store_test_fork_fail;
static void arm_fork_fail(struct tj *j) { (void)j; ub_store_test_fork_fail = 1; }
static int toggle_host;
static void hook_toggle(void) { disk('a', (toggle_host ^= 1) ? 9 : 10); }
/* #1: a completed flush leaves no run 2 behind for the next explicit job */
static void sr1_flush_then_explicit(void) {
 static struct kv k;
 struct tj j;
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 pump(1500, 0);
 k.nsets = 0;
 kv_set(&k, "b", "2"); ub_store_changed(&S, 1, UB_STORE_NOW);
 for (int i = 0; i < 100 && !k.nsets; i++) pump(20, 0);
 CHECK(k.nsets >= 1 && k.sets[0].saved == UB_STORE_SAVED);
 tj_init(&j); CHECK(submit_read(&j, MENU, "sr1r", 0)); pump(2000, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE && j.res.op_class[0][0] == UB_UFS_DONE);
 ram("sr1w", "a=7\n");
 tj_init(&j); CHECK(submit_write(&j, "sr1w", "/mnt/usb/sub/ub820_sr1.cfg") == 0); pump(2000, &j.done);
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_DURABLE && stick_is("sub/ub820_sr1.cfg", "a=7\n"));
}
/* #2: the deadline passes between launch()'s early check and the fork (after the sweep and the pipe): no fork */
static void sr2_cutoff_at_fork(void) {
 struct tj j;
 int lk;
 uint64_t t0;
 raw_list = 0; reset(1); raw_list = 1;
 stick("sub/ub820_menu.cfg", "a=1\n"); pump(100, 0);
 lk = foreign_lock();
 go_manual(); t0 = manual_ms;
 tj_init(&j); CHECK(submit_read(&j, MENU, "sr2", 0));
 settle();
 manual_ms = t0 + UB_STORE_ADMIT_MS - 10;
 close(lk);
 fork_hook_to = t0 + UB_STORE_ADMIT_MS; ub_store_test_at_fork = hook_clock;
 frozen_until(&j.done);
 ub_store_test_at_fork = 0;
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_NOT_RUN && j.res.reason == UB_STORE_W_LATE && !j.res.late && !log_has(" load "));
 CHECK(state().slot_state == UB_STORE_S_IDLE && !lock_held_elsewhere());
}
/* #3: a T6 job whose next fork fails keeps its last attempt (runs 1, op 13, its generation); the lock goes */
static void sr3_t6_then_fork_error(void) {
 struct tj j;
 raw_list = 0; reset(1); raw_list = 1;
 stick("sub/ub820_menu.cfg", "a=1\n"); pump(100, 0);
 plan("probefail 3\n");
 go_manual();
 tj_init(&j); CHECK(submit_read(&j, MENU, "sr3", 0));
 settle();
 CHECK(!j.done && log_has("plan=probefail") == 1);
 ub_store_test_fork_fail = 1;
 manual_ms += 300;                                      /* past the T6 hold: the relaunch, whose fork fails */
 frozen_until(&j.done);
 ub_store_test_fork_fail = 0;
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_FAILED && j.res.runs == 1 && j.res.op_class[0][0] == UB_UFS_CONTINUITY && j.res.media_gen == 1);
 CHECK(state().slot_state == UB_STORE_S_IDLE && !lock_held_elsewhere());
}
/* #4: an attempt whose child was late, then admission expiry: W_LATE with late 0; two empty 127s from a
 * late child: the run-level late kept (W_LATE, late 1) */
static void sr4_late_bits(void) {
 struct tj j;
 raw_list = 0; reset(1); raw_list = 1;
 stick("sub/ub820_menu.cfg", "a=1\n"); pump(100, 0);
 plan("holdprobefail 3\n"); fresh_barriers();
 tj_init(&j); CHECK(submit_read(&j, MENU, "sr4", 0));
 for (int i = 0; i < 100 && !log_has("plan=holdprobefail"); i++) pump(10, 0);
 skew += 11000; pump(100, 0);                           /* the child is OVERDUE; the admission deadline passed */
 CHECK(state().slot_state == UB_STORE_S_OVERDUE);
 release(); pump(1000, &j.done);
 CHECK(j.done == 1 && j.res.reason == UB_STORE_W_LATE && !j.res.late && j.res.cls == UB_STORE_C_FAILED && j.res.runs == 1);
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 plan("hold127\nexit 127\n"); fresh_barriers();
 tj_init(&j); CHECK(submit_read(&j, MENU, "sr4b", 0));
 pump_until_file("/tmp/fake/endack", 3000);
 skew += 11000; pump(100, 0);
 release(); pump(1500, &j.done);
 CHECK(j.done == 1 && j.res.reason == UB_STORE_W_LATE && j.res.late == 1 && j.res.cls == UB_STORE_C_FAILED);
}
/* #5: continue RUN whose run 2 cannot fork: J16, NOT_RUN W_NO_TOOL, run 1 kept */
static void sr5_run2_fork_error(void) {
 struct tj j;
 struct ub_store_op r1[1] = {{UB_UFS_OP_LOAD, 0, 0, 0, MENU, RAM "sr5"}};
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 tj_init(&j); j.decision = UB_STORE_CONT_RUN; j.on_between = arm_fork_fail;
 j.ops2[0] = (struct ub_store_op){UB_UFS_OP_READ, 0, 0, 0, "/mnt/usb/sub/ub820_other.cfg", RAM "sr5b"}; j.n2 = 1;
 CHECK(submit_job(&j, 2, r1, 1) == 0);
 pump(2000, &j.done);
 ub_store_test_fork_fail = 0;
 CHECK(j.done == 1 && j.res.cls == UB_STORE_C_NOT_RUN && j.res.reason == UB_STORE_W_NO_TOOL && j.res.runs == 1 &&
       j.res.op_class[0][0] == UB_UFS_DONE);
}
/* #7: a receipt without evidence is never held behind handover samples: with an identity that changes on
 * every sample, a retired queued job's JOB_DONE still arrives within a few pulls */
static void sr7_no_starvation(void) {
 static struct kv k;
 struct tj x;
 struct ub_store_event ev;
 int lk;
 reset(1); CHECK(wait_state(UB_STORE_M_VERIFIED, 3000));
 stick("sub/ub820_menu.cfg", "a=1\n");
 kv_init(&k, 1, MENU, 0, 0); dom_add(&k);
 pump(1500, 0);
 lk = foreign_lock();
 tj_init(&x); CHECK(submit_read(&x, MENU, "sr7", 0));
 pump(60, 0);
 CHECK(state().slot_state == UB_STORE_S_LOCKED_OUT && !x.done);
 swap_b(); ub_store_tick(&S);                           /* the next pass: T1, the job retires */
 ub_store_test_pre_handover = hook_toggle;              /* every handover sample now sees another identity */
 for (int i = 0; i < 30 && !x.done; i++) if (ub_store_next(&S, &ev)) handle(&ev);
 ub_store_test_pre_handover = 0;
 CHECK(x.done == 1 && x.res.cls == UB_STORE_C_NOT_RUN && x.res.reason == UB_STORE_W_CONTINUITY);
 close(lk);
}
static void sol_a3_impl(void) {
 UB_CASE("sol_a3_impl", sr1_flush_then_explicit);
 UB_CASE("sol_a3_impl", sr2_cutoff_at_fork);
 UB_CASE("sol_a3_impl", sr3_t6_then_fork_error);
 UB_CASE("sol_a3_impl", sr4_late_bits);
 UB_CASE("sol_a3_impl", sr5_run2_fork_error);
 UB_CASE("sol_a3_impl", sr7_no_starvation);
 manual = 0;
}

/* ---- as on the player (fw 1.82, with Helper): the mount arrives after sysfs -------------- */
/* The manual clock walks to `to` in 50 ms steps, the store settled at each (settle(): a probe in flight is a
 * child on the machine's clock, so it is waited out however long the machine takes; the per-case watchdog
 * ends a store that never comes back). The walk ends on the manual clock or on `done`, never on a count of
 * real-time slices: a count let a loaded machine end it early, with fewer probes scheduled than the manual
 * clock owes. */
static void walk_idle(uint64_t to, int (*done)(void)) {
 for (settle(); manual_ms < to && !(done && done()); settle()) manual_ms += 50;
}
static int verified_now(void) { return state().media_state == UB_STORE_M_VERIFIED; }
/* The store's first probe of a generation meets a stick the vendor has not mounted yet (MM_VENDOR). With
 * nothing queued and no domain, the fast retries (T3) still run: the mount comes 1 s after sysfs and the
 * store is VERIFIED within the fast schedule. A stick the vendor never mounts is not probed after it. */
static void lv1_mount_after_sysfs(void) {
 uint64_t t0;
 int probes;
 reset(1);
 plan("probefail 3\nprobefail 3\nprobefail 3\nok\n");  /* runs at +0, +0.25, +0.75 s find no mount; +1.75 s does */
 go_manual(); t0 = manual_ms;
 settle();                                             /* the first probe, at t0, ran: no mount */
 CHECK(log_has("plan=") == 1);
 ub_store_tick(&S); drive();                           /* the periodic tick is now t0 + 1000, later than the retry */
 CHECK(state().media_state == UB_STORE_M_READABLE && ub_store_deadline(&S) == t0 + 250);   /* the wakeup B1 sleeps until */
 walk_idle(t0 + 8750, verified_now);                    /* time moves only between probes */
 CHECK(state().media_state == UB_STORE_M_VERIFIED && manual_ms == t0 + 1750);
 CHECK(strstr(dump_text(), "\"src\":2,\"from\":3,\"to\":4") != 0);
 /* a stick the vendor never mounts: the fast schedule, then no more probes while nothing waits */
 reset(1);
 plan("probefail 3\nprobefail 3\nprobefail 3\nprobefail 3\nprobefail 3\nprobefail 3\nprobefail 3\nprobefail 3\n");
 go_manual(); t0 = manual_ms;
 walk_idle(t0 + 10000, 0);
 probes = log_has("plan=probefail");
 CHECK(probes == 6 && state().media_state == UB_STORE_M_READABLE);   /* +0 and the fast retries at 0.25, 0.75, 1.75, 3.75, 8.75 s */
 manual_ms += 60000; settle();
 CHECK(log_has("plan=probefail") == probes);           /* idle: no 30 s retries */
 /* a probe that ends without a recorded mismatch (UFS_Init failed: exit 3, no record): T3, but no idle burst */
 reset(1);
 plan("exit 3\nexit 3\nexit 3\n");
 go_manual(); t0 = manual_ms;
 walk_idle(t0 + 10000, 0);
 CHECK(log_has("plan=exit") == 1 && state().media_state == UB_STORE_M_READABLE);
 manual = 0;
}

/* ---- the frozen driver (store-flake): a child's EOF before its exit ---------------------------- */
/* A child closes its records pipe (EOF) before the kernel makes it waitable. The store that reads that EOF
 * first finds the child alive and retries the reap 20 ms later on its own clock (REAPING): on
 * a frozen clock, never. The fake holds that window open (lateprobefail: EOF out, the exit only at exitgo):
 * the frozen driver hands the pipe over only with the exit, so the probe is reaped at the manual time it
 * ran, its retry anchored there, whatever the machine's load. */
static void fz1_eof_before_exit(void) {
 uint64_t t0;
 reset(1);
 plan("lateprobefail 3\n"); fresh_barriers();
 go_manual(); t0 = manual_ms;
 while (!exists("/tmp/fake/endack")) step_frozen(10, 0);   /* the child's records and EOF are out; it lives on */
 turn(0);                                               /* one more turn: the pipe's hangup is pending now */
 {
  struct ub_bus_watch w[1];
  CHECK(ub_store_watch(&S, w, 1) == 1 && state().slot_state == UB_STORE_S_RUNNING && store_child() != 0);   /* not told */
 }
 sh("touch /tmp/fake/exitgo");
 settle();                                              /* the exit: pipe and status at once, reaped at t0 */
 CHECK(manual_ms == t0 && state().slot_state == UB_STORE_S_IDLE && state().media_state == UB_STORE_M_READABLE);
 ub_store_tick(&S); drive();                           /* the periodic tick is now t0 + 1000, later than the retry */
 CHECK(log_has("plan=lateprobefail") == 1 && ub_store_deadline(&S) == t0 + 250);   /* T3 anchored at t0 */
 manual = 0;
}

/* ---- STAGE ops, one seq space, coverage per ref, W_SUPERSEDED (K1-K19; K14 on the
 * real bus in submem_cover_test.c; K20 is with the real SUBMEM owner) -------------------------------- */
#define SUBMEM_FILE "/mnt/usb/sub/ub820_subtitles.cfg"
#define ENC_FILE "/mnt/usb/sub/ub820_encodings.cfg"
static uint8_t a4_bodies[64][128];
static unsigned a4_nb;
static void a4_prep(struct ub_bus_call *c, uint16_t op, uint32_t session, uint32_t domain, uint32_t seq, uint16_t urgency, const char *delta) {
 struct ub_store_commit_hdr h = {{domain, seq}, {0, 0, 0, 0}, urgency, (uint16_t)strlen(delta), 0};
 uint8_t *b = a4_bodies[a4_nb++ % 64];
 ub_store_commit_hdr_put(b, &h); memcpy(b + 32, delta, strlen(delta));
 memset(c, 0, sizeof *c); c->op.op = op; c->op.kind = UB_BUS_K_MUTATE; c->session = session; c->seq = seq; c->body = b; c->len = (uint16_t)(32 + strlen(delta));
}
static void a4_call(struct ub_bus_call *c, uint16_t op, uint32_t session, uint32_t domain, uint32_t seq, uint16_t urgency, const char *delta) {
 a4_prep(c, op, session, domain, seq, urgency, delta);
 ub_store_on_request(&S, c);
}
#define STAGE(c, sess, seq, urg, delta) a4_call(c, UB_STORE_OP_STAGE_SUBMEM, sess, UB_STORE_D_SUBMEM, seq, urg, delta)
#define COMMIT(c, sess, seq, urg, delta) a4_call(c, UB_STORE_OP_COMMIT_SUBMEM, sess, UB_STORE_D_SUBMEM, seq, urg, delta)
static int settle_count(uint32_t gen) { int n = 0; for (int i = 0; i < nsettles && i < 64; i++) n += settles[i].ref.gen == gen; return n; }
static int settle_value(uint32_t gen) { for (int i = 0; i < nsettles && i < 64; i++) if (settles[i].ref.gen == gen) return settles[i].value; return -1; }
static uint32_t dump_u32(const char *key) {
 char k[64]; const char *t = dump_text(), *at;
 snprintf(k, sizeof k, "\"%s\":", key);
 at = strstr(t, k);
 return at ? (uint32_t)strtoul(at + strlen(k), 0, 10) : 0xffffffffu;
}
static void a4_world(struct kv *sm, int write_gate) {
 reset(write_gate); wait_state(UB_STORE_M_VERIFIED, 3000);
 kv_init(sm, UB_STORE_D_SUBMEM, SUBMEM_FILE, 0, 0); dom_add(sm);
 pump(3000, &sm->viewed_calls);                         /* the domain's first read has landed */
 CHECK(sm->viewed_calls >= 1);
}
/* K1: STAGE on a verified stick, gate open: DONE(OK), no body, applied once, dirty with its urgency, no ref, seq */
static void k1_stage_verified(void) {
 struct kv sm; struct ub_bus_call c;
 int before;
 a4_world(&sm, 1);
 before = nsettles;
 STAGE(&c, 4, 1, UB_STORE_NOW, "x=1");
 CHECK(c.answered == 'D' && c.result == UB_BUS_OK && c.ans_len == 0 && sm.apply_calls == 1 && sm.ov[0].used);
 pump(2500, 0);
 CHECK(stick_is("sub/ub820_subtitles.cfg", "x=1\n") && sm.last_saved == UB_STORE_SAVED && sm.last_mark && nsettles == before);
 STAGE(&c, 4, 1, UB_STORE_NOW, "x=2");
 CHECK(c.answered == 'R' && c.result == UB_STORE_R_SEQ && sm.apply_calls == 1);
}
/* K2: the gate closed: the same DONE(OK); the fence settles the domain APPLIED_ONLY, W_GATE */
static void k2_stage_gate_closed(void) {
 struct kv sm; struct ub_bus_call c;
 a4_world(&sm, 0);
 STAGE(&c, 4, 1, UB_STORE_NOW, "x=1");
 CHECK(c.answered == 'D' && c.result == UB_BUS_OK && sm.apply_calls == 1);
 pump(1500, 0);
 CHECK(sm.last_saved == UB_STORE_APPLIED_ONLY && sm.last_reason == UB_STORE_W_GATE && sm.last_mark == 0 && !log_has("write"));
}
/* K3: no verified stick (NONE, then READABLE with the raw gate off): the same DONE(OK), fenced NOT_SAVED */
static void k3_stage_unverified(void) {
 struct kv sm; struct ub_bus_call c;
 a4_world(&sm, 1);
 undisk('a'); wait_state(UB_STORE_M_NONE, 2000);
 STAGE(&c, 4, 1, UB_STORE_NOW, "x=1");
 CHECK(c.answered == 'D' && c.result == UB_BUS_OK && sm.apply_calls == 1);
 pump(1500, 0);
 CHECK(sm.last_saved == UB_STORE_NOT_SAVED && sm.last_reason == UB_STORE_W_NO_MEDIA && sm.last_mark == 0);
 reset(1);                                                /* READABLE with both gates open: the probe unverifiable */
 plan("probefail 6\n");
 kv_init(&sm, UB_STORE_D_SUBMEM, SUBMEM_FILE, 0, 0); dom_add(&sm);
 pump(3000, &sm.viewed_calls);
 CHECK(state().media_state == UB_STORE_M_READABLE && state().media_reason == UB_STORE_W_UNVERIFIABLE);
 STAGE(&c, 4, 1, UB_STORE_NOW, "x=1");
 CHECK(c.answered == 'D' && c.result == UB_BUS_OK && sm.apply_calls == 1);
 pump(1500, 0);
 CHECK(sm.last_saved == UB_STORE_NOT_SAVED && sm.last_reason == UB_STORE_W_UNVERIFIABLE && sm.last_mark == 0);
}
/* K4: refused STAGEs change nothing */
static void k4_stage_refused(void) {
 struct kv sm, enc; struct ub_bus_call c;
 a4_world(&sm, 1);
 a4_prep(&c, UB_STORE_OP_STAGE_SUBMEM, 4, UB_STORE_D_SUBMEM, 1, UB_STORE_NOW, "x=1"); c.len = 34;   /* delta_len != len - 32 */
 ub_store_on_request(&S, &c);
 CHECK(c.answered == 'R' && c.result == UB_STORE_R_HEADER);
 a4_call(&c, UB_STORE_OP_STAGE_ENC, 4, UB_STORE_D_SUBMEM, 1, UB_STORE_NOW, "x=1");                  /* SUBMEM's domain in STAGE_ENC */
 CHECK(c.answered == 'R' && c.result == UB_STORE_R_DOMAIN);
 STAGE(&c, 4, 1, UB_STORE_NOW, "nodelimiter");
 CHECK(c.answered == 'R' && c.result == UB_STORE_R_DELTA);
 kv_init(&enc, UB_STORE_D_ENCODINGS, ENC_FILE, 0, 0);
 enc.d.admit_check = 0; enc.d.admit_apply = 0; enc.d.covered = 0; dom_add(&enc);                   /* a domain without the hooks */
 a4_call(&c, UB_STORE_OP_STAGE_ENC, 4, UB_STORE_D_ENCODINGS, 1, UB_STORE_NOW, "k=1");
 CHECK(c.answered == 'R' && c.result == UB_STORE_R_DOMAIN);
 CHECK(sm.apply_calls == 0 && !sm.ov[0].used && !enc.ov[0].used);
 pump(300, 0);
 CHECK(!sm.settled_calls);                                                                          /* never dirty */
 STAGE(&c, 4, 1, UB_STORE_NOW, "x=1");
 CHECK(c.answered == 'D' && sm.apply_calls == 1);                                                   /* seq 1 still free */
}
/* K5: STAGE and COMMIT of one (session, domain) share one seq space */
static void k5_one_seq_space(void) {
 struct kv sm, enc; struct ub_bus_call c, cm;
 int32_t res = -1;
 a4_world(&sm, 1);
 kv_init(&enc, UB_STORE_D_ENCODINGS, ENC_FILE, 0, 0); dom_add(&enc);
 COMMIT(&cm, 4, 5, UB_STORE_LATER, "a=1");
 CHECK(cm.answered == 'F');
 STAGE(&c, 4, 5, UB_STORE_LATER, "b=1"); CHECK(c.answered == 'R' && c.result == UB_STORE_R_SEQ);
 STAGE(&c, 4, 6, UB_STORE_LATER, "b=1"); CHECK(c.answered == 'D');                    /* while the COMMIT is pending */
 ub_store_changed(&S, UB_STORE_D_SUBMEM, UB_STORE_NOW); pump(2500, 0);
 CHECK(settled_with(cm.ref.gen, &res, 0) && res == UB_STORE_SAVED);
 COMMIT(&c, 4, 6, UB_STORE_LATER, "a=2"); CHECK(c.answered == 'R' && c.result == UB_STORE_R_SEQ);
 COMMIT(&c, 4, 7, UB_STORE_LATER, "a=2"); CHECK(c.answered == 'F');
 STAGE(&c, 5, 1, UB_STORE_LATER, "c=1"); CHECK(c.answered == 'D');                    /* another session */
 a4_call(&c, UB_STORE_OP_STAGE_ENC, 4, UB_STORE_D_ENCODINGS, 1, UB_STORE_LATER, "k=1");
 CHECK(c.answered == 'D' && enc.apply_calls == 1);                                     /* the other domain */
 ub_store_on_session(&S, 4, 0, UB_BUS_END_GONE);
 STAGE(&c, 4, 1, UB_STORE_LATER, "d=1"); CHECK(c.answered == 'D');                    /* a new incarnation */
}
/* K6 and K19: a STAGE never takes a ref; the ref and seq tables' BUSY unchanged */
static void k6_k19_tables(void) {
 struct kv sm; struct ub_bus_call c;
 a4_world(&sm, 1);
 STAGE(&c, 9, 1, UB_STORE_LATER, "s=1"); CHECK(c.answered == 'D');                    /* K19: first a STAGE */
 for (uint32_t i = 0; i < 16; i++) { char d[16]; snprintf(d, sizeof d, "c=%u", (unsigned)i); COMMIT(&c, 10 + i, 1, UB_STORE_LATER, d); CHECK(c.answered == 'F'); }
 COMMIT(&c, 26, 1, UB_STORE_LATER, "z=1"); CHECK(c.answered == 'B');                   /* the ref table is full */
 STAGE(&c, 27, 1, UB_STORE_LATER, "y=1"); CHECK(c.answered == 'D');                    /* K6: a STAGE still goes */
 for (uint32_t i = 0; i < 14; i++) { STAGE(&c, 28 + i, 1, UB_STORE_LATER, "w=1"); CHECK(c.answered == 'D'); }
 STAGE(&c, 42, 1, UB_STORE_LATER, "v=1"); CHECK(c.answered == 'B' && sm.apply_calls == 1 + 16 + 1 + 14);   /* seq table full */
 CHECK(sizeof(struct ub_store) == UB_STORE_STORAGE);
}
/* K7: a STAGE the bus does not admit applies nothing */
static void k7_stage_not_admitted(void) {
 struct kv sm; struct ub_bus_call c;
 a4_world(&sm, 1);
 a4_prep(&c, UB_STORE_OP_STAGE_SUBMEM, 4, UB_STORE_D_SUBMEM, 1, UB_STORE_NOW, "x=1"); c.done_rc = -1;
 ub_store_on_request(&S, &c);
 CHECK(!c.answered && sm.apply_calls == 0 && !sm.ov[0].used);
 a4_prep(&c, UB_STORE_OP_STAGE_SUBMEM, 4, UB_STORE_D_SUBMEM, 1, UB_STORE_NOW, "x=1"); c.busy_turn = 1;
 ub_store_on_request(&S, &c);
 CHECK(c.answered == 'B' && sm.apply_calls == 0);
 pump(300, 0);
 CHECK(!sm.settled_calls);
 STAGE(&c, 4, 1, UB_STORE_NOW, "x=1"); CHECK(c.answered == 'D' && sm.apply_calls == 1);   /* seq 1 unclaimed */
}
/* K8: 0x0202 is reserved: E_OP, no hook called */
static void k8_reserved_op(void) {
 struct kv sm; struct ub_bus_call c;
 a4_world(&sm, 1);
 a4_call(&c, 0x0202u, 4, UB_STORE_D_ENCODINGS, 1, UB_STORE_NOW, "k=1");
 CHECK(c.answered == 'R' && c.result == UB_BUS_E_OP && sm.check_calls == 0);
}
/* K9: a COMMIT the freeze covers settles SAVED once, with the job's media_gen */
static void k9_covered(void) {
 struct kv sm; struct ub_bus_call c;
 int32_t res = -1;
 a4_world(&sm, 1);
 COMMIT(&c, 4, 1, UB_STORE_NOW, "x=9;y=8"); CHECK(c.answered == 'F');
 pump(2500, 0);
 CHECK(settled_with(c.ref.gen, &res, 0) && res == UB_STORE_SAVED && settle_count(c.ref.gen) == 1 &&
       (uint32_t)settle_value(c.ref.gen) == sm.settled_gen && sm.settled_gen);
 CHECK(sm.covered_calls == 1 && sm.covered_last_n == 2 && stick_is("sub/ub820_subtitles.cfg", "x=9\ny=8\n"));
}
/* K10: a COMMIT of {a, b}, a restaged before the freeze: SUPERSEDED at the freeze, once, no DOMAIN_SETTLED of its own */
static void k10_superseded(void) {
 struct kv sm; struct ub_bus_call c, s2;
 int32_t res = -1, det = -1;
 a4_world(&sm, 1);
 COMMIT(&c, 4, 1, UB_STORE_LATER, "a=1;b=2"); CHECK(c.answered == 'F');
 STAGE(&s2, 4, 2, UB_STORE_LATER, "b=3"); CHECK(s2.answered == 'D');
 plan("hold\n"); unlink("/tmp/fake/release");
 ub_store_changed(&S, UB_STORE_D_SUBMEM, UB_STORE_NOW); pump(400, 0);      /* frozen, run 1 held */
 CHECK(sm.marks == 1 && settled_with(c.ref.gen, &res, &det) && res == UB_STORE_NOT_SAVED && det == UB_STORE_W_SUPERSEDED &&
       settle_value(c.ref.gen) == 0 && settle_count(c.ref.gen) == 1 && sm.nsets == 0);
 sh("touch /tmp/fake/release"); pump(2500, 0);
 CHECK(sm.covered_calls == 1 && sm.covered_last_n == 2 && stick_is("sub/ub820_subtitles.cfg", "a=1\nb=3\n"));
 CHECK(settle_count(c.ref.gen) == 1 && sm.nsets == 1 && sm.sets[0].mark && sm.sets[0].saved == UB_STORE_SAVED && dump_u32("superseded") == 1);
}
/* K11: two COMMITs of unit a from two sessions: the older superseded, the newer saved */
static void k11_two_sessions(void) {
 struct kv sm; struct ub_bus_call c1, c2;
 int32_t r1 = -1, d1 = -1, r2 = -1;
 a4_world(&sm, 1);
 COMMIT(&c1, 4, 1, UB_STORE_LATER, "a=1"); COMMIT(&c2, 5, 1, UB_STORE_LATER, "a=2");
 CHECK(c1.answered == 'F' && c2.answered == 'F');
 ub_store_changed(&S, UB_STORE_D_SUBMEM, UB_STORE_NOW); pump(2500, 0);
 CHECK(settled_with(c1.ref.gen, &r1, &d1) && r1 == UB_STORE_NOT_SAVED && d1 == UB_STORE_W_SUPERSEDED);
 CHECK(settled_with(c2.ref.gen, &r2, 0) && r2 == UB_STORE_SAVED && stick_is("sub/ub820_subtitles.cfg", "a=2\n"));
}
/* K12: a STAGE between the freeze and compose: the frozen value is written and its COMMIT saved; the newer
 * value stays dirty and the next flush writes it */
static void k12_restage_in_flight(void) {
 struct kv sm; struct ub_bus_call c, s2;
 int32_t res = -1;
 a4_world(&sm, 1);
 plan("hold\n"); unlink("/tmp/fake/release");
 COMMIT(&c, 4, 1, UB_STORE_NOW, "a=1"); CHECK(c.answered == 'F');
 pump(400, 0);                                                    /* frozen, run 1 held */
 CHECK(sm.marks == 1 && !settled_with(c.ref.gen, 0, 0));
 STAGE(&s2, 4, 2, UB_STORE_NOW, "a=2"); CHECK(s2.answered == 'D');
 sh("touch /tmp/fake/release");
 pump(3000, &sm.nsets);                                           /* until the first settlement */
 CHECK(sm.nsets == 1 && sm.sets[0].saved == UB_STORE_SAVED && stick_is("sub/ub820_subtitles.cfg", "a=1\n"));
 CHECK(settled_with(c.ref.gen, &res, 0) && res == UB_STORE_SAVED && settle_count(c.ref.gen) == 1);
 pump(3000, 0);
 CHECK(stick_is("sub/ub820_subtitles.cfg", "a=2\n") && sm.nsets == 2 && sm.sets[1].saved == UB_STORE_SAVED);
}
/* K12b: the flush outcomes after a freeze reach the marked COMMIT once */
extern int ub_store_test_fork_fail;
static void k12b_outcomes(void) {
 struct kv sm; struct ub_bus_call c;
 int32_t res = -1;
 int writes;
 a4_world(&sm, 1);                                                /* the first fork fails */
 COMMIT(&c, 4, 1, UB_STORE_NOW, "a=1"); CHECK(c.answered == 'F');
 ub_store_test_fork_fail = 1;
 pump(1500, 0);
 CHECK(settled_with(c.ref.gen, &res, 0) && res == UB_STORE_NOT_SAVED && settle_count(c.ref.gen) == 1);
 a4_world(&sm, 1);                                                /* run 2's target UNKNOWN */
 plan("ok\nunknown\n");
 COMMIT(&c, 4, 1, UB_STORE_NOW, "a=1"); pump(2500, 0);
 CHECK(settled_with(c.ref.gen, &res, 0) && res == UB_STORE_UNKNOWN && settle_count(c.ref.gen) == 1);
 a4_world(&sm, 1);                                                /* RESTORED */
 plan("ok\nrestored\n");
 COMMIT(&c, 4, 1, UB_STORE_NOW, "a=1"); pump(2500, 0);
 CHECK(settled_with(c.ref.gen, &res, 0) && res == UB_STORE_NOT_SAVED && settle_count(c.ref.gen) == 1);
 reset(1); wait_state(UB_STORE_M_VERIFIED, 3000);                 /* the target already holds it: compose 1 */
 stick("sub/ub820_subtitles.cfg", "a=1\n");
 kv_init(&sm, UB_STORE_D_SUBMEM, SUBMEM_FILE, 0, 0); dom_add(&sm); pump(1500, 0);
 writes = log_has("write");
 COMMIT(&c, 4, 1, UB_STORE_NOW, "a=1"); pump(2500, 0);
 CHECK(settled_with(c.ref.gen, &res, 0) && res == UB_STORE_SAVED && (uint32_t)settle_value(c.ref.gen) == sm.settled_gen &&
       sm.settled_gen && settle_count(c.ref.gen) == 1 && log_has("write") == writes);
}
/* K13: the fence settles an unfrozen COMMIT once, without asking covered; a later flush writes its units */
static void k13_fence(void) {
 struct kv sm; struct ub_bus_call c;
 int32_t res = -1, det = -1;
 a4_world(&sm, 1);
 COMMIT(&c, 4, 1, UB_STORE_LATER, "a=1"); CHECK(c.answered == 'F');
 undisk('a'); pump(1000, 0);
 CHECK(settled_with(c.ref.gen, &res, &det) && res == UB_STORE_NOT_SAVED && det == UB_STORE_W_NO_MEDIA && sm.covered_calls == 0);
 disk('a', 0); wait_state(UB_STORE_M_VERIFIED, 3000);
 ub_store_changed(&S, UB_STORE_D_SUBMEM, UB_STORE_NOW); pump(2500, 0);
 CHECK(stick_is("sub/ub820_subtitles.cfg", "a=1\n") && settle_count(c.ref.gen) == 1 && sm.covered_calls == 0);
}
/* K15: a coverage count of 0, above the maximum or 0xffffffff: a hook defect, settled W_COMPOSE at the freeze */
static void k15_cover_defect(void) {
 static const unsigned bad[4] = {0, UB_STORE_COVER_MAX + 1, 0xffffffffu, 0x101u};   /* 0x101: valid once narrowed to 8 bits */
 for (int i = 0; i < 4; i++) {
  struct kv sm; struct ub_bus_call c;
  int32_t res = -1, det = -1;
  uint32_t defects;
  a4_world(&sm, 1);
  defects = dump_u32("hook_defects");
  sm.cover_override = 1; sm.cover_n = bad[i];
  COMMIT(&c, 4, 1, UB_STORE_NOW, "a=1"); CHECK(c.answered == 'F' && dump_u32("hook_defects") == defects + 1);
  pump(2500, 0);
  CHECK(settled_with(c.ref.gen, &res, &det) && res == UB_STORE_NOT_SAVED && det == UB_STORE_W_COMPOSE && settle_count(c.ref.gen) == 1);
  CHECK(sm.covered_calls == 0 && dump_u32("cover_defects") == 1 && stick_is("sub/ub820_subtitles.cfg", "a=1\n"));
 }
}
/* K16: covered answers 2, or re-enters the store and answers 1: W_COMPOSE, never marked; the freeze completes */
static void k16_covered_defect(void) {
 for (int i = 0; i < 3; i++) {
  struct kv sm; struct ub_bus_call c;
  int32_t res = -1, det = -1;
  uint32_t defects;
  a4_world(&sm, 1);
  defects = dump_u32("hook_defects");
  if (i == 0) sm.covered_ret = 2;
  else if (i == 1) { sm.covered_reenter = 1; sm.covered_ret = 1; }
  else { sm.covered_close = 1; sm.covered_ret = 1; }                    /* refused: the store stays open */
  COMMIT(&c, 4, 1, UB_STORE_NOW, "a=1"); pump(2500, 0);
  CHECK(settled_with(c.ref.gen, &res, &det) && res == UB_STORE_NOT_SAVED && det == UB_STORE_W_COMPOSE && settle_count(c.ref.gen) == 1);
  CHECK(sm.covered_calls == 1 && dump_u32("hook_defects") == defects + 1);
  CHECK(stick_is("sub/ub820_subtitles.cfg", "a=1\n") && sm.nsets >= 1 && sm.sets[0].saved == UB_STORE_SAVED);
 }
}
/* K21: the domain's required verified read fails (its target over max_bytes): the unfrozen COMMIT
 * settles once NOT_SAVED W_UNREAD, the unit stays dirty; once the target is repaired the value is flushed */
static void k21_required_read_fails(void) {
 struct kv sm; struct ub_bus_call c;
 int32_t res = -1, det = -1;
 reset(1);
 stick("sub/ub820_subtitles.cfg", "much=longer than the domain's sixteen bytes\n");
 kv_init(&sm, UB_STORE_D_SUBMEM, SUBMEM_FILE, 0, 0); sm.d.max_bytes = 16; dom_add(&sm);   /* registered before T2 */
 wait_state(UB_STORE_M_VERIFIED, 3000);
 pump(1500, 0);                                                    /* the verified read fails: backoff */
 CHECK(!sm.viewed_current);
 COMMIT(&c, 4, 1, UB_STORE_NOW, "a=1"); CHECK(c.answered == 'F');
 skew += 6000; pump(1500, 0);                                      /* the retry fails too */
 CHECK(settled_with(c.ref.gen, &res, &det) && res == UB_STORE_NOT_SAVED && det == UB_STORE_W_UNREAD && settle_count(c.ref.gen) == 1);
 CHECK(sm.ov[0].used && sm.covered_calls == 0);                   /* still dirty, never frozen */
 skew += 20000; pump(1500, 0);
 CHECK(settle_count(c.ref.gen) == 1);                              /* once */
 stick("sub/ub820_subtitles.cfg", "z=1\n");                       /* repaired */
 ub_store_changed(&S, UB_STORE_D_SUBMEM, UB_STORE_NOW); skew += 70000; pump(3000, 0);
 CHECK(stick_is("sub/ub820_subtitles.cfg", "z=1\na=1\n"));
}
/* K17: reason 14 named, the last reason */
static void k17_reason(void) {
 CHECK(!strcmp(ub_store_reason_name(UB_STORE_W_SUPERSEDED), "replaced by a newer value before it was saved"));
 CHECK(UB_STORE_W_SUPERSEDED == 14 && !strcmp(ub_store_reason_name(UB_STORE_W_SUPERSEDED + 1), "unknown reason"));
 for (uint32_t i = 0; i <= UB_STORE_W_SUPERSEDED; i++) CHECK(strcmp(ub_store_reason_name(i), "unknown reason"));
}
/* K18: the three admission hooks are registered all or none */
static void k18_registration(void) {
 struct kv a, b, c3;
 reset(1);
 kv_init(&a, UB_STORE_D_SUBMEM, SUBMEM_FILE, 0, 0); a.d.covered = 0;
 CHECK(ub_store_domain_add(&S, &a.d) == -1);
 kv_init(&b, UB_STORE_D_SUBMEM, SUBMEM_FILE, 0, 0); b.d.admit_apply = 0;
 CHECK(ub_store_domain_add(&S, &b.d) == -1);
 kv_init(&c3, UB_STORE_D_SUBMEM, SUBMEM_FILE, 0, 0); c3.d.admit_check = 0; c3.d.admit_apply = 0; c3.d.covered = 0;
 CHECK(ub_store_domain_add(&S, &c3.d) == 0);
}
static void amendment4(void) {
 UB_CASE("amendment4", k1_stage_verified);
 UB_CASE("amendment4", k2_stage_gate_closed);
 UB_CASE("amendment4", k3_stage_unverified);
 UB_CASE("amendment4", k4_stage_refused);
 UB_CASE("amendment4", k5_one_seq_space);
 UB_CASE("amendment4", k6_k19_tables);
 UB_CASE("amendment4", k7_stage_not_admitted);
 UB_CASE("amendment4", k8_reserved_op);
 UB_CASE("amendment4", k9_covered);
 UB_CASE("amendment4", k10_superseded);
 UB_CASE("amendment4", k11_two_sessions);
 UB_CASE("amendment4", k12_restage_in_flight);
 UB_CASE("amendment4", k12b_outcomes);
 UB_CASE("amendment4", k13_fence);
 UB_CASE("amendment4", k15_cover_defect);
 UB_CASE("amendment4", k16_covered_defect);
 UB_CASE("amendment4", k17_reason);
 UB_CASE("amendment4", k18_registration);
 UB_CASE("amendment4", k21_required_read_fails);
}

int main(int argc, char **argv) {
 char path[512]; FILE *f; long n;
 (void)argc;
 snprintf(path, sizeof path, "%s", argv[0]);
 { char *s = strrchr(path, '/'); snprintf(s ? s + 1 : path, sizeof path - (size_t)(s ? s + 1 - path : 0), "store_fake_ufs"); }
 f = fopen(path, "rb"); if (!f) { printf("no fake tool at %s\n", path); return 1; }
 fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
 tool = malloc((size_t)n); tool_size = (uint32_t)n; if (fread(tool, 1, (size_t)n, f) != (size_t)n) return 1; fclose(f);
 ub_store_root = W;
 signal(SIGPIPE, SIG_IGN);
 UB_CASE(0, s_slot_and_classification);
 UB_CASE(0, s_overdue_and_lock);
 UB_CASE(0, s3_engage_killed);
 UB_CASE(0, m_media_machine);
 UB_CASE(0, m8_boot_old);
 UB_CASE(0, d_domains);
 UB_CASE(0, d_gate_and_ssh);
 UB_CASE(0, s7_between_swap);
 UB_CASE(0, s_early_eof);
 UB_CASE(0, m_review);
 UB_CASE(0, d_review);
 UB_CASE(0, r1_never_blocks);
 UB_CASE(0, r2_pull_lifetime);
 UB_CASE(0, r3_queue);
 UB_CASE(0, r4_stale);
 UB_CASE(0, r5_grammar);
 UB_CASE(0, r7_raw_and_fence);
 UB_CASE(0, r8_hook_trap);
 UB_CASE(0, sol_r3_store);
 UB_CASE(0, sol_r4_store);
 UB_CASE(0, a2_s1_raw_off);
 UB_CASE(0, a2_s2_lists);
 UB_CASE(0, a2_s3_lock_inode);
 UB_CASE(0, a2_o2_owned);
 UB_CASE(0, a2_o1_destinations);
 amendment3();
 sol_a3_impl();
 UB_CASE("live", lv1_mount_after_sysfs);
 UB_CASE("frozen", fz1_eof_before_exit);
 amendment4();
 ub_store_close(&S);
 failures += ub_case_finish();
 printf("store_core_test %s (%d failures): slot, classification, overdue, early EOF, lock, engage death, media machine, hold rule, T4-T6, .old at boot, domains, admission, fence, gate, SSH, swap, R-1 never blocks, R-2 pull lifetime, R-3 queue, R-4 stale evidence, R-5 grammar, R-7 raw and fence, R-8 hook trap, T6 waiters, RAM aliasing, BETWEEN, idle and lock wakeups, DONE-BUSY, GONE, exit 127 with records, lock file not openable, S1-S3, O1 and O2 (raw gate, write => raw, one lock inode, owned destinations), B1-B23 (one generation per job), its implementation review (run 2 lifetime, fork cutoff, T6 history on a fork error, late bits, run-2 fork error, no starvation), the player's order (the mount after sysfs: fast probe retries while idle), the frozen driver (an EOF before the child's exit), K1-K19 and K21 (STAGE, one seq space, coverage, supersession, a failed required read)\n",
        failures ? "FAILED" : "passed", failures);
 return failures != 0;
}
