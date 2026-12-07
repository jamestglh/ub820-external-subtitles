/* The step-4 contract's headers and the UI model as payload code (tests/run_tests.py, job
 * system_headers): every SYSTEM and STYLE codec and platform/ui/helper_model.c in one freestanding
 * PIC object; nothing beyond memcpy/memset/memmove may be imported and no division helper used. */
#include "platform/ui/helper_model.c"
#include "features/subtitles/model/style_wire.h"
#include "features/subtitles/model/bdplay_wire.h"
int ub_check(const unsigned char *b, unsigned n, unsigned char *o, struct helper_model *m, struct hm_row *r);
int ub_check(const unsigned char *b, unsigned n, unsigned char *o, struct helper_model *m, struct hm_row *r) {
 struct ub_sys_set_option s; struct ub_style_save v; struct ub_style_topic t; struct ub_bdplay_hint_req q = {0, 0}; struct ub_bdplay_hint h = {0};
 uint16_t a; uint32_t chg; uint8_t reason;
 int k = 0;
 k += ub_sys_set_option_get(b, (uint16_t)n, &s); ub_sys_set_option_put(o, &s);
 k += ub_sys_action_get(b, (uint16_t)n, &a); ub_sys_action_put(o, a);
 k += ub_sys_done_get(b, (uint16_t)n, &chg); ub_sys_done_put(o, chg);
 k += ub_style_save_get(b, (uint16_t)n, &v); ub_style_save_put(o, &v);
 k += ub_bdplay_hint_req_get(b, (uint16_t)n, &q); ub_bdplay_hint_req_put(o, &q);
 k += ub_bdplay_hint_get(b, (uint16_t)n, &h); ub_bdplay_hint_put(o, &h);
 k += ub_style_topic_get(b, n, &t); ub_style_topic_put(o, &t);
 k += (int)ub_style_save_view(&t, b[0], n, &reason);
 k += (int)ub_sys_option_class(n) + (int)ub_store_reason_name(n)[0];
 k += helper_model_system(m, b, n) + helper_model_store_state(m, b, n);
 helper_model_sent(m, b[0], b[1], n); helper_model_answer(m, n, b[2], n);
 k += helper_model_row(m, b[3], r) + helper_model_action_row(m, b[4], r) + (int)helper_model_banner(m) + helper_model_log_save_offered(m);
 helper_model_link(m, b[5]);
 k += (int)ub_sys_topic_put(o, n, &m->sys, b[6], b[7]);
 return k + hm_text(b[8])[0] + hm_reason_text(b[9])[0];
}
