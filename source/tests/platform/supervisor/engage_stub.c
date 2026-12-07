/* engage's loop without a store, for host tests that link the real modules (config_test, core_test,
 * lang_test, region_test, remote_test): the store is unavailable, so nothing is read from or written
 * to a stick, every submit and domain is refused, and the loop's wait returns at once. */
#include <string.h>
#include "platform/supervisor/engage_bus.h"
unsigned ub_engage_stub_opened;   /* core_test: engage opens its loop once, at the start */
int ub_engage_bus_open(void) { ub_engage_stub_opened++; return 0; }
void ub_engage_idle(unsigned ms) { (void)ms; }
void ub_engage_kick(struct ub_module *m) { (void)m; }
void ub_engage_publish(uint16_t topic) { (void)topic; }
struct ub_store *ub_engage_store(void) { return 0; }
int ub_engage_submit(struct ub_store_job_spec *spec, struct ub_engage_job *job, uint32_t *id) { (void)spec; (void)job; (void)id; return -1; }
int ub_engage_domain(const struct ub_store_domain *d, void (*on_event)(void *, const struct ub_store_event *)) { (void)d; (void)on_event; return -1; }
void ub_engage_changed(uint8_t domain, unsigned urgency) { (void)domain; (void)urgency; }
int ub_engage_write_enabled(void) { return 0; }
void ub_engage_status(struct ub_store_state_hdr *out) { memset(out, 0, sizeof *out); }
int ub_engage_in_store_event(void) { return 0; }
void ub_engage_vitals(struct ub_engage_vitals *out) { out->media = "unavailable"; out->media_gen = 0; out->sessions = 0; }
const char *ub_engage_firmware(void) { return "unknown"; }
int ub_engage_gen_current(uint32_t gen) { (void)gen; return 0; }
int ub_engage_settle(const struct ub_bus_ref *ref, uint8_t outcome, int32_t result, int32_t detail, int32_t value) { (void)ref; (void)outcome; (void)result; (void)detail; (void)value; return -1; }
int ub_store_continue(struct ub_store *s, uint32_t job_id, int decision, const struct ub_store_op *ops2, uint8_t n) { (void)s; (void)job_id; (void)decision; (void)ops2; (void)n; return -1; }
