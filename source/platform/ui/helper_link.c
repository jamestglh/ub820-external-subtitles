/* A UI process's one link to engage (helper_link.h). */
#include "platform/ui/helper_link.h"
#include "platform/bus/sys.h"
#include "platform/bus/ops.h"
#include "platform/store/store_wire.h"

static uint64_t link_now(void *ctx) { (void)ctx; return ub_bus_mono_ms(); }
static void changed(struct helper_link *l) { if (l->changed) l->changed(l->user); }

static void on_event(void *user, const struct ub_bus_client_event *ev) {
 struct helper_link *l = user;
 switch (ev->kind) {
 case UB_BUS_CEV_LINK:
  l->ready = ev->u.link.state == UB_BUS_LINK_READY;
  if (l->ready) l->server = ev->u.link.server;
  helper_model_link(&l->model, l->ready);
  if (l->link) l->link(l->user, l->ready);
  changed(l);
  return;
 case UB_BUS_CEV_EVENT:
  if (ev->u.event.topic == UB_SYS_TOPIC) { if (!helper_model_system(&l->model, ev->u.event.body, ev->u.event.body_len)) changed(l); }
  else if (ev->u.event.topic == UB_STORE_TOPIC_STATE) { if (!helper_model_store_state(&l->model, ev->u.event.body, ev->u.event.body_len)) changed(l); }
  else if (l->topic) { l->topic(l->user, ev->u.event.topic, ev->u.event.body, ev->u.event.body_len); changed(l); }
  return;
 case UB_BUS_CEV_MUTATION: {
  const struct ub_bus_outcome *o = &ev->u.mut;
  if (o->op == UB_SYS_SET_OPTION || o->op == UB_SYS_ACTION) {
   uint32_t chg = 0;
   if (o->state == UB_BUS_M_DONE && !ub_sys_done_get(o->body, o->body_len, &chg)) helper_model_answer(&l->model, o->ticket, HM_A_DONE, chg);
   else if (o->state == UB_BUS_M_REFUSED) helper_model_answer(&l->model, o->ticket, HM_A_REFUSED, (uint32_t)o->result);
   else if (o->state != UB_BUS_M_QUEUED && o->state != UB_BUS_M_SENT && o->state != UB_BUS_M_DEFERRED)
    helper_model_answer(&l->model, o->ticket, HM_A_GONE, 0);
  } else if (l->answer) l->answer(l->user, o->ticket, o->state, o->result, o->body, o->body_len);
  changed(l);
  return;
 }
 default: return;
 }
}

int helper_link_start(struct helper_link *l, struct ub_ui_loop *loop, uint32_t role, uint32_t topics) {
 struct ub_bus_client_cfg cfg;
 if (l->started) return 0;
 helper_model_init(&l->model);
 for (uint8_t *z = (uint8_t *)&cfg, *e = z + sizeof cfg; z < e; z++) *z = 0;
 cfg.service = UB_BUS_SVC_ENGAGE; cfg.role = role; cfg.server_role = UB_BUS_ROLE_ENGAGE; cfg.topics = topics; cfg.now = link_now;
 if (ub_bus_client_open(&l->client, &cfg)) return -1;
 if (ub_ui_bus_attach(&l->bus, &l->client, loop, on_event, l)) { ub_bus_client_close(&l->client); return -1; }
 l->started = 1;
 ub_ui_bus_sync(&l->bus);
 return 0;
}
void helper_link_stop(struct helper_link *l) {
 if (!l->started) return;
 ub_bus_client_close(&l->client);
 l->started = 0; l->ready = 0;
 helper_model_link(&l->model, 0);
}
int helper_link_mutate(struct helper_link *l, uint16_t op, const void *body, uint16_t len, uint32_t key, uint32_t *ticket) {
 int rc;
 if (!l->started) return UB_BUS_E_ROLE;
 rc = ub_bus_mutate(&l->client, op, body, len, key, HELPER_LINK_GIVE_UP_MS, ticket);
 ub_ui_bus_sync(&l->bus);
 return rc;
}
int helper_link_set(struct helper_link *l, uint16_t option, int32_t value) {
 struct ub_sys_set_option s;
 uint8_t body[UB_SYS_SET_OPTION_BYTES];
 uint32_t ticket = 0;
 int rc;
 s.option = option; s.reserved = 0; s.value = value;
 ub_sys_set_option_put(body, &s);
 rc = helper_link_mutate(l, UB_SYS_SET_OPTION, body, sizeof body, option, &ticket);
 if (!rc) { helper_model_sent(&l->model, option, 0, ticket); changed(l); }
 return rc;
}
int helper_link_action(struct helper_link *l, uint16_t action) {
 uint8_t body[UB_SYS_ACTION_BYTES];
 uint32_t ticket = 0;
 int rc;
 ub_sys_action_put(body, action);
 rc = helper_link_mutate(l, UB_SYS_ACTION, body, sizeof body, 0, &ticket);
 if (!rc) { helper_model_sent(&l->model, 0, action, ticket); changed(l); }
 return rc;
}
