/* Fakes for module tests that include a module's source as one translation unit: engage's loop
 * (platform/supervisor/engage_bus.h: kicks, the store's explicit jobs and domains), the SYSTEM
 * owner's calls (platform/supervisor/system.h) and the CONFIG stage (ub.h). Every call is recorded
 * in fx so a test asserts what the module did; the store's events are delivered by the test
 * (fx_job_done, fx_between) exactly as engage's loop hands them over. Include before the module. */
#ifndef UB_TEST_ENGAGE_FAKES_H
#define UB_TEST_ENGAGE_FAKES_H
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "platform/supervisor/engage_bus.h"

#define FX_JOBS 32u
#define FX_STAGES 64u
struct fx_job {
 struct ub_store_job_spec spec; struct ub_engage_job *job; uint32_t id; int done;
 char stick[UB_UFS_OPS_MAX][UB_UFS_PATH_MAX + 1], ram[UB_UFS_OPS_MAX][UB_UFS_PATH_MAX + 1];
 struct ub_store_op ops2[UB_UFS_OPS_MAX]; uint8_t ops2_count; int answer;   /* JOB_BETWEEN's answer (-1 none) */
 char stick2[UB_UFS_OPS_MAX][UB_UFS_PATH_MAX + 1], ram2[UB_UFS_OPS_MAX][UB_UFS_PATH_MAX + 1];
};
static struct {
 /* SYSTEM */
 struct { uint32_t chg; uint8_t effect; int32_t value; uint16_t code; unsigned calls; } eff[UB_SYS_O_LAST + 1];
 int avail[UB_SYS_O_LAST + 1];
 char opt_note[UB_SYS_O_LAST + 1][UB_SYS_NOTE_MAX + 1], act_note[UB_SYS_A_LAST + 1][UB_SYS_NOTE_MAX + 1];
 struct { uint32_t act; uint8_t outcome, saved, reason; uint16_t code; uint32_t gen; unsigned ends; } act[UB_SYS_A_LAST + 1];
 uint32_t act_chg[UB_SYS_A_LAST + 1], opt_chg[UB_SYS_O_LAST + 1];
 int32_t requested[UB_SYS_O_LAST + 1];
 uint32_t flags; uint8_t log_mode, disc_region, player_region, ssh_running, cpu_effective; int32_t ssh_code;
 unsigned changed;
 /* CONFIG */
 struct { const struct ub_option *o; int value; unsigned urgency; uint32_t chg; int cas, expect; } stage[FX_STAGES];
 unsigned stages;
 const struct ub_option *unstaged[FX_STAGES]; unsigned unstages;
 struct { const struct ub_option *o; struct ub_config_settled s, first; } settled[FX_STAGES];
 unsigned settled_count;
 int menu_known;
 /* engage */
 unsigned kicks; struct ub_module *kicked;
 int write_enabled, submit_rc, no_store, in_store_event;
 struct ub_store_state_hdr status;
 struct fx_job jobs[FX_JOBS]; unsigned job_count; uint32_t next_id;
 const struct ub_store_domain *dom[UB_STORE_D_MAX]; void (*dom_event[UB_STORE_D_MAX])(void *, const struct ub_store_event *);
 unsigned changed_dom[UB_STORE_D_MAX]; unsigned changed_urgency[UB_STORE_D_MAX];
 unsigned publishes;
 /* the module ops' terminal receipts (ub_engage_settle): the last one, and how many */
 struct { struct ub_bus_ref ref; uint8_t outcome; int32_t result, detail, value; } settle_last; unsigned settles; int settle_stale;
 void (*idle)(unsigned ms);   /* engage's wait: the test hands over the store's events here (optional) */
} fx;
static void fx_reset(void) { memset(&fx, 0, sizeof fx); fx.cpu_effective = 0xffu; fx.menu_known = 1; }

/* ---- SYSTEM owner (define FX_REAL_SYSTEM to link platform/supervisor/system.c instead) ---- */
#ifndef FX_REAL_SYSTEM
void ub_sys_avail(uint16_t o, int a) { if (o <= UB_SYS_O_LAST) fx.avail[o] = a; }
void ub_sys_effect(uint16_t o, uint32_t chg, uint8_t e, int32_t v, uint16_t code) {
 if (o > UB_SYS_O_LAST) return;
 fx.eff[o].chg = chg; fx.eff[o].effect = e; fx.eff[o].value = v; fx.eff[o].code = code; fx.eff[o].calls++;
}
void ub_sys_effect_value(uint16_t o, int32_t v) { if (o <= UB_SYS_O_LAST) fx.eff[o].value = v; }
uint32_t ub_sys_option_chg(uint16_t o) { return o <= UB_SYS_O_LAST ? fx.opt_chg[o] : 0; }
int32_t ub_sys_option_requested(uint16_t o) { return o <= UB_SYS_O_LAST ? fx.requested[o] : -1; }
void ub_sys_option_note(uint16_t o, const char *fmt, ...) { va_list ap; if (o > UB_SYS_O_LAST) return; va_start(ap, fmt); vsnprintf(fx.opt_note[o], sizeof fx.opt_note[o], fmt, ap); va_end(ap); }
void ub_sys_action_note(uint16_t a, const char *fmt, ...) { va_list ap; if (a > UB_SYS_A_LAST) return; va_start(ap, fmt); vsnprintf(fx.act_note[a], sizeof fx.act_note[a], fmt, ap); va_end(ap); }
void ub_sys_action_end(uint16_t a, uint32_t act, uint8_t outcome, uint8_t saved, uint8_t reason, uint16_t code, uint32_t gen) {
 if (a > UB_SYS_A_LAST) return;
 fx.act[a].act = act; fx.act[a].outcome = outcome; fx.act[a].saved = saved; fx.act[a].reason = reason; fx.act[a].code = code; fx.act[a].gen = gen; fx.act[a].ends++;
}
uint32_t ub_sys_action_chg(uint16_t a) { return a <= UB_SYS_A_LAST ? fx.act_chg[a] : 0; }
int ub_sys_action_running(uint16_t a) { return a <= UB_SYS_A_LAST && fx.act_chg[a] && fx.act[a].act != fx.act_chg[a]; }
void ub_sys_flag(uint32_t f, int on) { fx.flags = on ? fx.flags | f : fx.flags & ~f; }
void ub_sys_log_mode(uint8_t m) { fx.log_mode = m; }
void ub_sys_facts_region(uint8_t d, uint8_t p) { fx.disc_region = d; fx.player_region = p; }
void ub_sys_facts_ssh(uint8_t r, int32_t c) { fx.ssh_running = r; fx.ssh_code = c; }
void ub_sys_facts_cpu(uint8_t e) { fx.cpu_effective = e; }
void ub_sys_changed(void) { fx.changed++; }
#endif

/* ---- CONFIG (define FX_REAL_CONFIG to link platform/supervisor/config.c instead) ---- */
#ifndef FX_REAL_CONFIG
uint32_t ub_config_stage(const struct ub_option *o, int value, unsigned urgency, uint32_t chg) {
 if (fx.stages < FX_STAGES) { fx.stage[fx.stages].o = o; fx.stage[fx.stages].value = value; fx.stage[fx.stages].urgency = urgency; fx.stage[fx.stages].chg = chg; }
 fx.stages++;
 *o->value = value;
 return fx.stages;
}
uint32_t ub_config_stage_cas(const struct ub_option *o, int value, int expect, unsigned urgency, uint32_t chg) {
 uint32_t r = ub_config_stage(o, value, urgency, chg);
 if (fx.stages <= FX_STAGES) fx.stage[fx.stages - 1].expect = expect, fx.stage[fx.stages - 1].cas = 1;
 return r;
}
void ub_config_unstage(const struct ub_option *o) { if (fx.unstages < FX_STAGES) fx.unstaged[fx.unstages] = o; fx.unstages++; }
/* The test settles a key's change (what config.c reports after a DOMAIN_SETTLED). */
static void fx_settle(const struct ub_option *o, uint32_t chg, uint8_t saved, uint8_t reason, uint32_t gen) {
 unsigned i;
 for (i = 0; i < fx.settled_count && fx.settled[i].o != o; i++) {}
 if (i == fx.settled_count && fx.settled_count < FX_STAGES) fx.settled_count++;
 if (fx.settled[i].o != o || fx.settled[i].first.chg != chg) {   /* the first settlement of a change (config.c's ledger) */
  fx.settled[i].first.chg = chg; fx.settled[i].first.saved = saved; fx.settled[i].first.reason = reason; fx.settled[i].first.media_gen = saved == UB_STORE_SAVED ? gen : 0;
 }
 fx.settled[i].o = o; fx.settled[i].s.chg = chg; fx.settled[i].s.saved = saved; fx.settled[i].s.reason = reason; fx.settled[i].s.media_gen = gen;
}
void ub_config_settled(const struct ub_option *o, struct ub_config_settled *out) {
 memset(out, 0, sizeof *out); out->saved = 0xffu;
 for (unsigned i = 0; i < fx.settled_count; i++) if (fx.settled[i].o == o) *out = fx.settled[i].s;
 out->current = out->saved == UB_STORE_SAVED && out->media_gen && out->media_gen == fx.status.media_gen;
}
void ub_config_first_settled(const struct ub_option *o, struct ub_config_settled *out) {
 memset(out, 0, sizeof *out); out->saved = 0xffu;
 for (unsigned i = 0; i < fx.settled_count; i++) if (fx.settled[i].o == o) *out = fx.settled[i].first;
 out->current = out->saved == UB_STORE_SAVED && out->media_gen && out->media_gen == fx.status.media_gen;
}
int ub_menu_known_at_start(void) { return fx.menu_known; }
/* The test's own module table when it has one (weak: a test of a module alone may not). */
extern struct ub_module *const ub_modules[] __attribute__((weak));
const struct ub_option *ub_option_find(const char *module, const char *key) {
 for (unsigned i = 0; ub_modules && ub_modules[i]; i++) {
  if (strcmp(ub_modules[i]->id, module)) continue;
  for (const struct ub_option *o = ub_modules[i]->options; o && o->key; o++) if (!strcmp(o->key, key)) return o;
 }
 return 0;
}
#endif

/* ---- engage's loop ---- */
void ub_engage_kick(struct ub_module *m) { fx.kicks++; fx.kicked = m; }
void ub_engage_idle(unsigned ms) { if (fx.idle) fx.idle(ms); }
void ub_engage_publish(uint16_t t) { (void)t; fx.publishes++; }
int ub_engage_settle(const struct ub_bus_ref *ref, uint8_t outcome, int32_t result, int32_t detail, int32_t value) {
 fx.settle_last.ref = *ref; fx.settle_last.outcome = outcome; fx.settle_last.result = result; fx.settle_last.detail = detail; fx.settle_last.value = value; fx.settles++;
 return !fx.settle_stale;
}
static uint64_t fx_store_space[UB_STORE_STORAGE / 8u];
struct ub_store *ub_engage_store(void) { return fx.no_store ? 0 : (struct ub_store *)(void *)fx_store_space; }
int ub_engage_submit(struct ub_store_job_spec *spec, struct ub_engage_job *job, uint32_t *id) {
 struct fx_job *j;
 if (fx.no_store) return -1;
 if (fx.submit_rc) return fx.submit_rc;
 for (unsigned k = 0; k < spec->op_count; k++) if (ub_ufs_op_writes(spec->ops[k].op) && !fx.write_enabled) return -2;
 if (fx.job_count == FX_JOBS) return -1;
 j = &fx.jobs[fx.job_count++];
 memset(j, 0, sizeof *j);
 j->spec = *spec; j->spec.user = job; j->job = job; j->id = ++fx.next_id; j->answer = -1;
 for (unsigned k = 0; k < spec->op_count; k++) {
  snprintf(j->stick[k], sizeof j->stick[k], "%s", spec->ops[k].stick ? spec->ops[k].stick : "");
  snprintf(j->ram[k], sizeof j->ram[k], "%s", spec->ops[k].ram ? spec->ops[k].ram : "");
 }
 if (id) *id = j->id;
 return 0;
}
int ub_engage_domain(const struct ub_store_domain *d, void (*on_event)(void *, const struct ub_store_event *)) {
 if (fx.no_store || !d || d->id >= UB_STORE_D_MAX || fx.dom[d->id]) return -1;
 fx.dom[d->id] = d; fx.dom_event[d->id] = on_event; return 0;
}
void ub_engage_changed(uint8_t domain, unsigned urgency) { if (domain < UB_STORE_D_MAX) { fx.changed_dom[domain]++; fx.changed_urgency[domain] = urgency; } }
int ub_engage_write_enabled(void) { return fx.write_enabled; }
void ub_engage_status(struct ub_store_state_hdr *out) { *out = fx.status; }
int ub_engage_gen_current(uint32_t gen) { return gen && gen == fx.status.media_gen; }
int ub_engage_in_store_event(void) { return fx.in_store_event; }
/* ub_store_continue on the fake store: records the answer of the newest job asking. */
int ub_store_continue(struct ub_store *s, uint32_t job_id, int decision, const struct ub_store_op *ops2, uint8_t n) {
 (void)s;
 for (unsigned i = 0; i < fx.job_count; i++) {
  struct fx_job *j = &fx.jobs[i];
  if (j->id != job_id) continue;
  j->answer = decision; j->ops2_count = n;
  for (unsigned k = 0; k < n && k < UB_UFS_OPS_MAX; k++) {
   j->ops2[k] = ops2[k];
   snprintf(j->stick2[k], sizeof j->stick2[k], "%s", ops2[k].stick); snprintf(j->ram2[k], sizeof j->ram2[k], "%s", ops2[k].ram);
  }
  return 0;
 }
 return -1;
}
/* The newest job, and its events as engage's loop hands them over. */
static struct fx_job *fx_last(void) { return fx.job_count ? &fx.jobs[fx.job_count - 1] : 0; }
static void fx_event(struct fx_job *j, int kind, const struct ub_store_result *res) {
 struct ub_store_event ev;
 memset(&ev, 0, sizeof ev);
 ev.kind = (uint8_t)kind; ev.u.job.job_id = j->id; ev.u.job.user = j->job; ev.u.job.res = *res;
 fx.in_store_event = 1;
 if (j->job && j->job->on_event) j->job->on_event(j->job, &ev);
 fx.in_store_event = 0;
 if (kind == UB_STORE_EV_JOB_DONE) j->done = 1;
}
/* A result whose run 1 ops ended as given (classes per op), run 2 as given. */
static struct ub_store_result fx_result(uint8_t cls, uint8_t reason, uint32_t gen, const uint8_t *run1, unsigned n1, const uint8_t *run2, unsigned n2) {
 struct ub_store_result r;
 memset(&r, 0, sizeof r); memset(r.op_class, 0xff, sizeof r.op_class);
 r.cls = cls; r.reason = reason; r.media_gen = gen; r.runs = (uint8_t)(n2 ? 2 : 1);
 for (unsigned k = 0; k < n1; k++) r.op_class[0][k] = run1[k];
 for (unsigned k = 0; k < n2; k++) r.op_class[1][k] = run2[k];
 return r;
}
static void fx_domain_event(uint8_t domain, const struct ub_store_event *ev) {
 fx.in_store_event = 1;
 if (fx.dom_event[domain]) fx.dom_event[domain](0, ev);
 fx.in_store_event = 0;
}
#endif
