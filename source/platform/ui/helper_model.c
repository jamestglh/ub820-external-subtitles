/* The Helper settings model of a UI process (helper_model.h). Payload code: no libc calls beyond
 * what the compiler emits for struct copies (memcpy, memset), no division, no static mutable state. */
#include "platform/ui/helper_model.h"

/* ---- the one table of user texts -------------------------------------------------------------- */
static const char *const texts[HM_T_COUNT] = {
 [HM_T_NONE]                = "",
 [HM_T_WAITING]             = "\xe2\x80\xa6",
 [HM_T_NOT_RESPONDING]      = "Helper not responding",
 [HM_T_APPLYING]            = "Applying\xe2\x80\xa6",
 [HM_T_SAVING]              = "Saving\xe2\x80\xa6",
 [HM_T_SAVED]               = "Saved",
 [HM_T_APPLIED_ONLY]        = "Applied for now (not saved)",
 [HM_T_NOT_SAVED]           = "Not saved",
 [HM_T_SAVE_UNKNOWN]        = "USB save may not have completed",
 [HM_T_EFFECT_FAILED]       = "Could not be applied",
 [HM_T_EFFECT_UNKNOWN]      = "Result unknown",
 [HM_T_WORKING]             = "Working\xe2\x80\xa6",
 [HM_T_DONE]                = "Done",
 [HM_T_FAILED]              = "Failed",
 [HM_T_SUPERSEDED]          = "Replaced by a newer choice",
 [HM_T_REFUSED_UNAVAILABLE] = "Not available",
 [HM_T_REFUSED_GATE]        = "Not available: saving to USB is not enabled for this firmware",
 [HM_T_REFUSED_OTHER]       = "Not accepted",
 [HM_T_BANNER_GATE]         = "Saving to USB is not enabled for this firmware: changes last until power off or a Helper restart.",
 [HM_T_BANNER_NO_MEDIA]     = "No USB stick: changes are not saved.",
 [HM_T_BANNER_AMBIGUOUS]    = "More than one USB disk: changes are not saved.",
 [HM_T_BANNER_UNREADABLE]   = "The USB stick cannot be read: changes are not saved.",
 [HM_T_BANNER_UNVERIFIED]   = "The USB stick cannot be checked: changes are not saved.",
 [HM_T_BANNER_OVERDUE]      = "The USB stick is slow to respond; the result will follow.",
 [HM_T_BANNER_LOCKED_OUT]   = "The USB stick is in use by another program; saving waits.",
};
static const char *const reasons[UB_SYS_REASON_LAST + 1] = {
 [UB_STORE_W_NONE]         = "",
 [UB_STORE_W_NO_MEDIA]     = "no USB stick",
 [UB_STORE_W_AMBIGUOUS]    = "more than one USB disk",
 [UB_STORE_W_UNREADABLE]   = "the USB stick cannot be read",
 [UB_STORE_W_CONTINUITY]   = "the USB stick changed while saving",
 [UB_STORE_W_IO]           = "USB read or write error",
 [UB_STORE_W_NO_TOOL]      = "the storage tool could not run",
 [UB_STORE_W_UNREAD]       = "the file on the USB stick cannot be read",
 [UB_STORE_W_COMPOSE]      = "the file is too large",
 [UB_STORE_W_GATE]         = "saving to USB is not enabled for this firmware",
 [UB_STORE_W_LOCK]         = "the USB stick is in use by another program",
 [UB_STORE_W_LATE]         = "the USB stick answered late",
 [UB_STORE_W_RESTORED]     = "the old file was kept",
 [UB_STORE_W_UNVERIFIABLE] = "the USB stick cannot be checked",
};
const char *hm_text(unsigned id) { return id < HM_T_COUNT && texts[id] ? texts[id] : ""; }
const char *hm_reason_text(unsigned reason) { return reason <= UB_SYS_REASON_LAST ? reasons[reason] : "unknown reason"; }

/* ---- feeding ----------------------------------------------------------------------------------- */
static void zero(void *p, uint32_t n) { for (uint8_t *b = p; n; n--) *b++ = 0; }
static void forget_mine(struct helper_model *m) { zero(m->opt, sizeof m->opt); zero(m->act, sizeof m->act); }

void helper_model_init(struct helper_model *m) { zero(m, sizeof *m); }

void helper_model_link(struct helper_model *m, int up) {
 m->link_up = up ? 1 : 0;
 m->fresh = 0;                   /* both directions: a new connection must deliver its own topics */
 if (!up) forget_mine(m);
}

int helper_model_system(struct helper_model *m, const uint8_t *body, uint32_t len) {
 struct ub_sys_snapshot s;
 if (ub_sys_topic_get(body, len, &s)) return -1;
 if (!m->have_sys || s.hdr.epoch != m->sys.hdr.epoch) forget_mine(m);
 m->sys = s;
 m->have_sys = 1;
 if (m->link_up) m->fresh |= HM_FRESH_SYS;
 return 0;
}

int helper_model_store_state(struct helper_model *m, const uint8_t *body, uint32_t len) {
 struct ub_store_state_hdr h;
 struct ub_store_state_dom d[UB_STORE_D_MAX];
 if (len > 0xffffu || ub_store_state_get(body, (uint16_t)len, &h, d)) return -1;
 m->store = h;
 m->have_store = 1;
 if (m->link_up) m->fresh |= HM_FRESH_STORE;
 return 0;
}

void helper_model_sent(struct helper_model *m, uint16_t option, uint16_t action, uint32_t ticket) {
 struct hm_mine *x = option && option <= UB_SYS_O_LAST && !action ? &m->opt[option]
                   : action && action <= UB_SYS_A_LAST && !option ? &m->act[action] : 0;
 if (!x || !ticket) return;
 x->ticket = ticket; x->chg = 0; x->state = HM_M_SENT; x->refusal = 0;
}

void helper_model_answer(struct helper_model *m, uint32_t ticket, unsigned answer, uint32_t chg_or_code) {
 struct hm_mine *x = 0;
 if (!ticket) return;
 for (unsigned i = 1; i <= UB_SYS_O_LAST && !x; i++) if (m->opt[i].state == HM_M_SENT && m->opt[i].ticket == ticket) x = &m->opt[i];
 for (unsigned i = 1; i <= UB_SYS_A_LAST && !x; i++) if (m->act[i].state == HM_M_SENT && m->act[i].ticket == ticket) x = &m->act[i];
 if (!x) return;
 if (answer == HM_A_DONE && chg_or_code) { x->state = HM_M_ADMITTED; x->chg = chg_or_code; }
 else if (answer == HM_A_REFUSED) { x->state = HM_M_REFUSED; x->refusal = (uint8_t)chg_or_code; }
 else zero(x, sizeof *x);
}

/* ---- reading ----------------------------------------------------------------------------------- */
static unsigned durability(uint8_t saved, uint8_t reason, const char **detail) {
 *detail = 0;
 switch (saved) {
 case UB_STORE_SAVED:        return HM_T_SAVED;
 case UB_STORE_APPLIED_ONLY: return HM_T_APPLIED_ONLY;
 case UB_STORE_UNKNOWN:      return HM_T_SAVE_UNKNOWN;
 case UB_STORE_NOT_SAVED:    *detail = hm_reason_text(reason); return HM_T_NOT_SAVED;
 default:                    return HM_T_SAVING;
 }
}
static unsigned refusal(uint8_t code) {
 return code == UB_SYS_R_GATE ? HM_T_REFUSED_GATE
      : code == UB_SYS_R_UNAVAILABLE || code == UB_SYS_R_READONLY ? HM_T_REFUSED_UNAVAILABLE : HM_T_REFUSED_OTHER;
}
static void note(char *out, const struct ub_sys_note *n) {
 unsigned k = 0;
 for (; k < n->len && k < UB_SYS_NOTE_MAX; k++) out[k] = n->text[k];
 out[k] = 0;
}
/* The status of option record r for change chg (0: the record's own newest change). */
static unsigned option_status(const struct ub_sys_option_rec *r, uint32_t chg, const char **detail) {
 *detail = 0;
 if (!chg) {
  if (!r->chg) return r->saved_chg && r->saved != UB_SYS_SAVED_NONE ? durability(r->saved, r->reason, detail) : HM_T_NONE;
  chg = r->chg;
 }
 if (r->effect_chg == chg && r->effect == UB_SYS_E_FAILED) return HM_T_EFFECT_FAILED;
 if (r->effect_chg == chg && r->effect == UB_SYS_E_UNKNOWN) return HM_T_EFFECT_UNKNOWN;
 if (r->saved_chg == chg && r->saved != UB_SYS_SAVED_NONE) return durability(r->saved, r->reason, detail);
 if (r->effect_chg != chg || r->effect != UB_SYS_E_OK) return HM_T_APPLYING;
 return HM_T_SAVING;
}

int helper_model_row(const struct helper_model *m, uint16_t option, struct hm_row *r) {
 const struct ub_sys_option_rec *rec = 0;
 const struct ub_sys_note *n = 0;
 const struct hm_mine *x;
 zero(r, sizeof *r);
 if (!option || option > UB_SYS_O_LAST) return -1;
 r->id = option; r->value = -1; r->stale = !m->link_up || !(m->fresh & HM_FRESH_SYS); r->status = HM_T_WAITING;
 for (unsigned i = 0; m->have_sys && i < m->sys.hdr.option_count; i++)
  if (m->sys.opt[i].id == option) { rec = &m->sys.opt[i]; n = &m->sys.opt_note[i]; }
 if (!rec) return 0;
 r->known = 1; r->avail = rec->avail; r->value = rec->value;
 note(r->note, n);
 x = &m->opt[option];
 if (x->state == HM_M_SENT) { r->mine = 1; r->status = HM_T_APPLYING; }
 else if (x->state == HM_M_REFUSED) { r->mine = 1; r->status = refusal(x->refusal); }
 else if (x->state == HM_M_ADMITTED && rec->chg <= x->chg) {
  /* the snapshot may still be older than my DONE: mine is then still being applied */
  r->mine = 1;
  r->status = rec->chg < x->chg ? HM_T_APPLYING : option_status(rec, x->chg, &r->detail);
 } else r->status = option_status(rec, 0, &r->detail);   /* no change of mine, or superseded */
 if (r->stale) { r->status = HM_T_NOT_RESPONDING; r->detail = 0; }
 return 0;
}

static unsigned action_status(const struct ub_sys_action_rec *a, const char **detail) {
 *detail = 0;
 switch (a->outcome) {
 case UB_SYS_OC_OK:         return a->saved == UB_SYS_SAVED_NONE ? HM_T_DONE : durability(a->saved, a->reason, detail);
 case UB_SYS_OC_FAILED:     if (a->saved == UB_STORE_NOT_SAVED) { *detail = hm_reason_text(a->reason); return HM_T_NOT_SAVED; }
                            return a->saved == UB_STORE_APPLIED_ONLY ? HM_T_APPLIED_ONLY : HM_T_FAILED;
 case UB_SYS_OC_UNKNOWN:    return a->saved == UB_STORE_UNKNOWN ? HM_T_SAVE_UNKNOWN : HM_T_EFFECT_UNKNOWN;
 case UB_SYS_OC_SUPERSEDED: return HM_T_SUPERSEDED;
 default:                   return HM_T_NONE;
 }
}

int helper_model_action_row(const struct helper_model *m, uint16_t action, struct hm_row *r) {
 const struct ub_sys_action_rec *rec = 0;
 const struct ub_sys_note *n = 0;
 const struct hm_mine *x;
 zero(r, sizeof *r);
 if (!action || action > UB_SYS_A_LAST) return -1;
 r->id = action; r->value = -1; r->stale = !m->link_up || !(m->fresh & HM_FRESH_SYS); r->status = HM_T_WAITING;
 for (unsigned i = 0; m->have_sys && i < m->sys.hdr.action_count; i++)
  if (m->sys.act[i].id == action) { rec = &m->sys.act[i]; n = &m->sys.act_note[i]; }
 if (!rec) return 0;
 r->known = 1; r->avail = 1;
 if (action == UB_SYS_A_LOG_SAVE) r->avail = (uint8_t)helper_model_log_save_offered(m);
 note(r->note, n);
 x = &m->act[action];
 if (x->state == HM_M_SENT) { r->mine = 1; r->status = HM_T_WORKING; }
 else if (x->state == HM_M_REFUSED) { r->mine = 1; r->status = refusal(x->refusal); }
 else if (x->state == HM_M_ADMITTED && rec->act_chg <= x->chg) {
  r->mine = 1;
  r->status = rec->done_chg == x->chg ? action_status(rec, &r->detail) : HM_T_WORKING;
 } else r->status = rec->state == UB_SYS_AS_RUNNING ? HM_T_WORKING : rec->done_chg ? action_status(rec, &r->detail) : HM_T_NONE;
 /* a disabled idle row says why: writes not enabled here, or the log mode */
 if (!r->avail && !r->mine && rec->state != UB_SYS_AS_RUNNING)
  r->status = (m->fresh & HM_FRESH_STORE) && !m->store.write_gate ? HM_T_REFUSED_GATE : HM_T_REFUSED_UNAVAILABLE;
 if (r->stale) { r->status = HM_T_NOT_RESPONDING; r->detail = 0; }
 return 0;
}

unsigned helper_model_banner(const struct helper_model *m) {
 if (!m->link_up || !(m->fresh & HM_FRESH_STORE)) return HM_T_NONE;
 if (!m->store.write_gate) return HM_T_BANNER_GATE;
 switch (m->store.media_state) {
 case UB_STORE_M_NONE:       return HM_T_BANNER_NO_MEDIA;
 case UB_STORE_M_AMBIGUOUS:  return HM_T_BANNER_AMBIGUOUS;
 case UB_STORE_M_UNREADABLE: return HM_T_BANNER_UNREADABLE;
 case UB_STORE_M_READABLE:   return HM_T_BANNER_UNVERIFIED;
 default: break;
 }
 if (m->store.slot_state == UB_STORE_S_OVERDUE) return HM_T_BANNER_OVERDUE;
 if (m->store.slot_state == UB_STORE_S_LOCKED_OUT) return HM_T_BANNER_LOCKED_OUT;
 return HM_T_NONE;
}

int helper_model_log_save_offered(const struct helper_model *m) {
 return m->link_up && (m->fresh & (HM_FRESH_SYS | HM_FRESH_STORE)) == (HM_FRESH_SYS | HM_FRESH_STORE) &&
        m->sys.hdr.log_mode == UB_SYS_LOG_MENU && m->store.write_gate ? 1 : 0;
}
