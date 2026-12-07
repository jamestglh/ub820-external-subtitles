/* engage's SYSTEM owner (system.h). */
#include "platform/supervisor/system.h"
#include "platform/supervisor/ub.h"
#include "platform/supervisor/engage_bus.h"
#include "platform/bus/bus.h"
#include "platform/bus/ops.h"
#include "platform/store/store_wire.h"
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const uint16_t action_ids[UB_SYS_TOPIC_ACTIONS] = {UB_SYS_A_LOG_SAVE, UB_SYS_A_SSH_START, UB_SYS_A_SSH_STOP, UB_SYS_A_CPU_REFRESH};
static struct {
 uint8_t avail, effect;
 int32_t requested, effective;
 uint32_t chg, effect_chg;
 uint16_t effect_code;
 struct ub_sys_note note;
} opt[UB_SYS_O_LAST + 1];
static struct ub_sys_action_rec act[UB_SYS_A_LAST + 1];
static struct ub_sys_note act_note[UB_SYS_A_LAST + 1];
static struct ub_sys_facts facts = {0, 0, 0, 0xffu, 0, {0, 0}};
static uint32_t epoch, flags;
static uint8_t log_mode;
static int dirty;

/* ---- the registry: the module option with this bus id, and the module listing an action ------- */
static const struct ub_option *find_option(uint16_t id, struct ub_module **owner) {
 for (struct ub_module *const *mm = ub_modules; *mm; mm++)
  for (const struct ub_option *o = (*mm)->options; o && o->key; o++)
   if (o->bus && o->bus == id) { *owner = *mm; return o; }
 *owner = 0;
 return 0;
}
static struct ub_module *action_owner(uint16_t id) {
 for (struct ub_module *const *mm = ub_modules; *mm; mm++) {
  const struct ub_module_bus *b = (*mm)->bus;
  if (!b || !b->action) continue;
  for (unsigned i = 0; i < b->action_count; i++) if (b->actions[i] == id) return *mm;
 }
 return 0;
}
static int option_id_ok(uint16_t id) { return id && id <= UB_SYS_O_LAST; }
static int action_id_ok(uint16_t id) { return id && id <= UB_SYS_A_LAST; }

/* ---- the modules' side ------------------------------------------------------------------------- */
void ub_sys_changed(void) { dirty = 1; }
void ub_sys_avail(uint16_t id, int avail) {
 if (!option_id_ok(id) || opt[id].avail == (avail != 0)) return;
 opt[id].avail = avail != 0; dirty = 1;
}
void ub_sys_effect(uint16_t id, uint32_t chg, uint8_t effect, int32_t value, uint16_t code) {
 if (!option_id_ok(id)) return;
 opt[id].effect_chg = chg; opt[id].effect = effect; opt[id].effective = value; opt[id].effect_code = code;
 dirty = 1;
}
void ub_sys_effect_value(uint16_t id, int32_t value) {
 if (!option_id_ok(id) || opt[id].effective == value) return;
 opt[id].effective = value; dirty = 1;
}
uint32_t ub_sys_option_chg(uint16_t id) { return option_id_ok(id) ? opt[id].chg : 0; }
int32_t ub_sys_option_requested(uint16_t id) { return option_id_ok(id) ? opt[id].requested : -1; }
static void note_v(struct ub_sys_note *n, const char *fmt, va_list ap) {
 char text[UB_SYS_NOTE_MAX + 1];
 int k = vsnprintf(text, sizeof text, fmt, ap);
 if (k < 0) k = 0;
 if (k > (int)UB_SYS_NOTE_MAX) k = UB_SYS_NOTE_MAX;
 if (n->len == (uint8_t)k && !memcmp(n->text, text, (size_t)k)) return;
 n->len = (uint8_t)k; memcpy(n->text, text, (size_t)k);
 dirty = 1;
}
void ub_sys_option_note(uint16_t id, const char *fmt, ...) {
 va_list ap;
 if (!option_id_ok(id)) return;
 va_start(ap, fmt); note_v(&opt[id].note, fmt, ap); va_end(ap);
}
void ub_sys_action_note(uint16_t id, const char *fmt, ...) {
 va_list ap;
 if (!action_id_ok(id)) return;
 va_start(ap, fmt); note_v(&act_note[id], fmt, ap); va_end(ap);
}
void ub_sys_action_end(uint16_t id, uint32_t act_chg, uint8_t outcome, uint8_t saved, uint8_t reason, uint16_t code, uint32_t gen) {
 struct ub_sys_action_rec *a;
 if (!action_id_ok(id) || !act_chg || act[id].act_chg != act_chg) return;
 a = &act[id];
 a->state = UB_SYS_AS_IDLE; a->outcome = outcome; a->done_chg = act_chg;
 a->saved = saved; a->reason = reason <= UB_SYS_REASON_LAST ? reason : UB_STORE_W_NONE; a->code = code;
 a->media_gen = saved == UB_STORE_SAVED ? gen : 0;
 dirty = 1;
}
uint32_t ub_sys_action_chg(uint16_t id) { return action_id_ok(id) ? act[id].act_chg : 0; }
int ub_sys_action_running(uint16_t id) { return action_id_ok(id) && act[id].state == UB_SYS_AS_RUNNING; }
void ub_sys_flag(uint32_t flag, int on) {
 uint32_t f = on ? flags | flag : flags & ~flag;
 if (f != flags) { flags = f & UB_SYS_F_ALL; dirty = 1; }
}
void ub_sys_log_mode(uint8_t mode) { if (mode <= UB_SYS_LOG_ALWAYS && mode != log_mode) { log_mode = mode; dirty = 1; } }
static uint8_t psr20(uint8_t v) { return v == 1 || v == 2 || v == 4 || v == 7 ? v : 0; }
void ub_sys_facts_region(uint8_t disc, uint8_t player) {
 disc = psr20(disc); player = psr20(player);
 if (facts.disc_region != disc || facts.player_region != player) { facts.disc_region = disc; facts.player_region = player; dirty = 1; }
}
void ub_sys_facts_ssh(uint8_t running, int32_t code) {
 running = running ? 1 : 0;
 if (facts.ssh_running != running || facts.ssh_code != code) { facts.ssh_running = running; facts.ssh_code = code; dirty = 1; }
}
void ub_sys_facts_cpu(uint8_t effective) {
 if (effective > 1) effective = 0xffu;
 if (facts.cpu_effective != effective) { facts.cpu_effective = effective; dirty = 1; }
}

/* ---- requests ------------------------------------------------------------------------------------ */
void ub_sys_init(void) {
 int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
 if (fd >= 0) { if (read(fd, &epoch, sizeof epoch) != (ssize_t)sizeof epoch) epoch = 0; close(fd); }
 if (!epoch) epoch = (uint32_t)getpid() * 2654435761u ^ (uint32_t)ub_now_ms();
 if (!epoch) epoch = 1;
 for (unsigned i = 1; i <= UB_SYS_A_LAST; i++) { act[i].id = (uint16_t)i; act[i].saved = UB_SYS_SAVED_NONE; }
 dirty = 1;
}
static void busy(struct ub_bus_call *c, uint32_t retry) { ub_bus_busy(c, retry ? retry : 250u); }

static void set_option(struct ub_bus_call *c, const uint8_t *body, uint16_t len) {
 struct ub_sys_set_option s;
 struct ub_module *m;
 const struct ub_option *o;
 uint32_t retry = 0, chg, cls;
 uint8_t done[UB_SYS_DONE_BYTES];
 int r = ub_sys_set_option_get(body, len, &s), value;
 if (r) { ub_bus_refuse(c, r); return; }
 o = find_option(s.option, &m);
 if (!o) { ub_bus_refuse(c, UB_SYS_R_OPTION); return; }
 value = o->min + s.value;
 if (value > o->max) { ub_bus_refuse(c, UB_SYS_R_VALUE); return; }
 cls = ub_sys_option_class(s.option);
 if (cls == UB_SYS_C_READONLY) { ub_bus_refuse(c, UB_SYS_R_READONLY); return; }
 if (!m->enabled || !opt[s.option].avail) { ub_bus_refuse(c, UB_SYS_R_UNAVAILABLE); return; }
 if (m->check && (r = m->check(o, value, &retry))) { if (r < 0) busy(c, retry); else ub_bus_refuse(c, r); return; }
 chg = opt[s.option].chg + 1u;
 if (!chg) chg = 1;
 ub_sys_done_put(done, chg);
 if (ub_bus_done(c, UB_BUS_OK, done, sizeof done)) return;   /* turned into BUSY, or already answered: nothing changed */
 /* committed: nothing below can fail */
 opt[s.option].chg = chg; opt[s.option].requested = s.value;
 if (cls == UB_SYS_C_RAM) {
  ub_config_stage(o, value, UB_STORE_NOW, chg);
  opt[s.option].effect = UB_SYS_E_OK; opt[s.option].effect_chg = chg; opt[s.option].effect_code = 0;
 } else { opt[s.option].effect = UB_SYS_E_PENDING; opt[s.option].effect_chg = chg; opt[s.option].effect_code = 0; }
 if (m->set) m->set(o, value, chg);
 dirty = 1;
}
static void action(struct ub_bus_call *c, const uint8_t *body, uint16_t len) {
 uint16_t id;
 struct ub_module *m;
 uint32_t retry = 0, chg;
 uint8_t done[UB_SYS_DONE_BYTES];
 int r = ub_sys_action_get(body, len, &id);
 if (r) { ub_bus_refuse(c, r); return; }
 m = action_owner(id);
 if (!m) { ub_bus_refuse(c, UB_SYS_R_ACTION); return; }
 if (!m->enabled) { ub_bus_refuse(c, UB_SYS_R_UNAVAILABLE); return; }
 if ((r = m->bus->action(m, id, 0, &retry))) { if (r < 0) busy(c, retry); else ub_bus_refuse(c, r); return; }
 chg = act[id].act_chg + 1u;
 if (!chg) chg = 1;
 ub_sys_done_put(done, chg);
 if (ub_bus_done(c, UB_BUS_OK, done, sizeof done)) return;
 act[id].act_chg = chg; act[id].state = UB_SYS_AS_RUNNING;
 m->bus->action(m, id, chg, 0);   /* may end it at once (ub_sys_action_end) */
 dirty = 1;
}
void ub_sys_on_request(struct ub_bus_call *c) {
 uint16_t len = 0;
 const uint8_t *body = ub_bus_call_body(c, &len);
 uint16_t op = ub_bus_call_op(c)->op;
 if (op == UB_SYS_SET_OPTION) set_option(c, body, len);
 else if (op == UB_SYS_ACTION) action(c, body, len);
 else ub_bus_refuse(c, UB_SYS_R_OPTION);
}

/* ---- the topic ----------------------------------------------------------------------------------- */
static void option_record(uint16_t id, const struct ub_option *o, struct ub_sys_option_rec *r) {
 struct ub_config_settled st;
 memset(r, 0, sizeof *r);
 r->id = id; r->avail = opt[id].avail; r->chg = opt[id].chg;
 if (ub_sys_option_class(id) == UB_SYS_C_EFFECT) {
  r->effect = opt[id].effect; r->value = opt[id].effective; r->effect_chg = opt[id].effect_chg; r->effect_code = opt[id].effect_code;
 } else { r->effect = UB_SYS_E_OK; r->value = *o->value - o->min; r->effect_chg = opt[id].chg; }
 r->requested = opt[id].chg ? opt[id].requested : r->value;
 if (r->value < -1 || (r->value >= 0 && (uint32_t)r->value >= ub_sys_option_values(id))) r->value = -1;
 if (r->requested < -1 || (r->requested >= 0 && (uint32_t)r->requested >= ub_sys_option_values(id))) r->requested = -1;
 ub_config_settled(o, &st);
 r->saved_chg = st.chg; r->saved = st.saved; r->reason = st.reason <= UB_SYS_REASON_LAST ? st.reason : 0;
 r->media_gen = st.saved == UB_STORE_SAVED ? st.media_gen : 0;
}
static unsigned build(struct ub_sys_snapshot *s, unsigned *actions) {
 unsigned n = 0, k = 0;
 memset(s, 0, sizeof *s);
 s->hdr.epoch = epoch; s->hdr.flags = flags; s->hdr.log_mode = log_mode;
 for (uint16_t id = 1; id <= UB_SYS_O_LAST; id++) {
  struct ub_module *m;
  const struct ub_option *o = find_option(id, &m);
  if (!o) continue;
  option_record(id, o, &s->opt[n]);
  s->opt_note[n] = opt[id].note;
  n++;
 }
 for (unsigned i = 0; i < UB_SYS_TOPIC_ACTIONS; i++) {
  uint16_t id = action_ids[i];
  if (!action_owner(id)) continue;
  s->act[k] = act[id]; s->act[k].id = id; s->act[k].reserved = 0;
  s->act_note[k] = act_note[id];
  k++;
 }
 s->facts = facts;
 *actions = k;
 return n;
}
uint16_t ub_sys_render(uint8_t *body, uint16_t cap) {
 static struct ub_sys_snapshot s;
 unsigned k, n = build(&s, &k);
 return (uint16_t)ub_sys_topic_put(body, cap, &s, n, k);
}
int ub_sys_take_dirty(void) { int d = dirty; dirty = 0; return d; }
void ub_sys_dump(struct ub_bus_json *j) {
 static struct ub_sys_snapshot s;
 unsigned k, n = build(&s, &k);
 char text[UB_SYS_NOTE_MAX + 1];
 ub_bus_json_u32(j, "epoch", s.hdr.epoch);
 ub_bus_json_u32(j, "flags", s.hdr.flags);
 ub_bus_json_u32(j, "log_mode", s.hdr.log_mode);
 ub_bus_json_array(j, "options");
 for (unsigned i = 0; i < n; i++) {
  const struct ub_sys_option_rec *r = &s.opt[i];
  ub_bus_json_begin(j, 0);
  ub_bus_json_u32(j, "id", r->id); ub_bus_json_u32(j, "avail", r->avail); ub_bus_json_u32(j, "effect", r->effect);
  ub_bus_json_i32(j, "value", r->value); ub_bus_json_i32(j, "requested", r->requested);
  ub_bus_json_u32(j, "chg", r->chg); ub_bus_json_u32(j, "effect_chg", r->effect_chg); ub_bus_json_u32(j, "saved_chg", r->saved_chg);
  ub_bus_json_u32(j, "saved", r->saved); ub_bus_json_u32(j, "reason", r->reason); ub_bus_json_u32(j, "effect_code", r->effect_code);
  ub_bus_json_u32(j, "media_gen", r->media_gen);
  memcpy(text, s.opt_note[i].text, s.opt_note[i].len); text[s.opt_note[i].len] = 0;
  ub_bus_json_str(j, "note", text);
  ub_bus_json_end(j);
 }
 ub_bus_json_end(j);
 ub_bus_json_array(j, "actions");
 for (unsigned i = 0; i < k; i++) {
  const struct ub_sys_action_rec *a = &s.act[i];
  ub_bus_json_begin(j, 0);
  ub_bus_json_u32(j, "id", a->id); ub_bus_json_u32(j, "state", a->state); ub_bus_json_u32(j, "outcome", a->outcome);
  ub_bus_json_u32(j, "act_chg", a->act_chg); ub_bus_json_u32(j, "done_chg", a->done_chg);
  ub_bus_json_u32(j, "saved", a->saved); ub_bus_json_u32(j, "reason", a->reason); ub_bus_json_u32(j, "code", a->code);
  memcpy(text, s.act_note[i].text, s.act_note[i].len); text[s.act_note[i].len] = 0;
  ub_bus_json_str(j, "note", text);
  ub_bus_json_end(j);
 }
 ub_bus_json_end(j);
 ub_bus_json_u32(j, "disc_region", s.facts.disc_region);
 ub_bus_json_u32(j, "player_region", s.facts.player_region);
 ub_bus_json_u32(j, "ssh_running", s.facts.ssh_running);
 ub_bus_json_i32(j, "ssh_code", s.facts.ssh_code);
 ub_bus_json_u32(j, "cpu_effective", s.facts.cpu_effective);
}
