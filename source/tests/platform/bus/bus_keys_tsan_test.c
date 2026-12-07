/* K-T of the bus test plan: the key lease seqlock with a writer thread and a reader thread on
 * one mapping, under ThreadSanitizer. The writer publishes snapshots whose fields all equal
 * their index; every stable copy the reader gets must be internally consistent. The bus's
 * endpoints are single-thread objects; only the lease is shared between threads, so only the
 * lease is tested here. */
#include "tests/platform/bus/bus_test.h"
#include "platform/bus/keys.h"
#include <pthread.h>

#ifndef KT_COUNT
#define KT_COUNT 1000000u
#endif
static struct ub_key_channel ch;
static volatile int done;
static volatile int sampled;
static void *writer(void *arg) {
 (void)arg;
 struct ub_key_cl0 s; memset(&s, 0, sizeof s);
 for (uint32_t i = 1; i <= KT_COUNT; i++) {
  s.lease_gen = s.state = s.modal_kind = s.button_policy = i;
  s.overlay_until_ms = s.page_until_ms = s.tail_until_ms = i;
  ub_key_cl0_publish(&ch, &s);
  /* the controlled interleaving: after its first snapshot the writer waits until the reader
   * has taken a stable copy of it (generation 1, not the restart's 0), so at least one read of
   * the writer's own publications runs while the writer lives */
  if (i == 1) while (!__atomic_load_n(&sampled, __ATOMIC_ACQUIRE)) {}
 }
 __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
 return 0;
}
int main(void) {
 pthread_t t; struct ub_key_cl0 r; unsigned stable = 0, torn = 0, inactive = 0; uint32_t last = 0, backwards = 0;
 bus_test_setup();
 CASE("K-T");
 CHECK(ub_key_channel_open(&ch, UB_KEY_MODE_DISPSRV) == 0 && ub_key_cl0_restart(&ch) == 0);
 CHECK(pthread_create(&t, 0, writer, 0) == 0);
 unsigned during = 0;
 while (!__atomic_load_n(&done, __ATOMIC_ACQUIRE)) {
  int rc = ub_key_cl0_read(&ch, &r);
  if (rc) { inactive++; continue; }
  stable++;
  if (r.lease_gen >= 1u) { during++; __atomic_store_n(&sampled, 1, __ATOMIC_RELEASE); }
  uint32_t i = r.lease_gen;
  if (r.state != i || r.modal_kind != i || r.button_policy != i || r.overlay_until_ms != i || r.page_until_ms != i || r.tail_until_ms != i) torn++;
  if (i < last) backwards++;
  last = i;
 }
 pthread_join(t, 0);
 CHECK(ub_key_cl0_read(&ch, &r) == 0 && r.lease_gen == KT_COUNT);
 CHECK(torn == 0 && backwards == 0 && during >= 1);   /* how many reads interleave is the scheduler's; the last one is stable above */
 ub_key_channel_close(&ch);
 char what[160];
 snprintf(what, sizeof what, "%u publications; %u stable reads, none torn or older than the one before; %u bounded reads gave INACTIVE",
          KT_COUNT, stable, inactive);
 return bus_test_end("bus_keys_tsan_test", what);
}
