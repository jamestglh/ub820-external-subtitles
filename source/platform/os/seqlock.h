/* The one single-writer sequence lock of Helper, for snapshots made of u32
 * words. Users: apl_meda_bdplay's clock thread and Draw box (hosts/bdplay/media_clock.h) and its output-profile
 * observer (hosts/bdplay/output_observer.h); the key lease's two snapshots CL0 and CL1 (platform/bus/keys.c,
 * the key channel). The shape:
 *     writer   seq = seq | 1          (odd while the words change; an odd seq found here was left by a writer
 *              fence(release)          that died mid-update, and this write repairs it) -> dmb ish
 *              every word, relaxed
 *              fence(release)                                                            -> dmb ish
 *              seq = (seq | 1) + 1     (even; 0 is skipped: a wrap publishes 2, never 0)
 *     reader   s1 = load_acquire(seq)  (0: never published; odd: try again)
 *              every word, relaxed
 *              fence(acquire)                                                            -> dmb ish
 *              s2 = seq; s1 == s2 -> a stable copy
 * Every shared word is a naturally aligned uint32_t accessed atomically: nothing can tear. 0 means "never
 * published" and stays that after 2^32 writes too: a wrap publishes 2, so a live snapshot (a key lease) never
 * reads as never published.
 *
 * One writer per lock (the caller guarantees it); any number of readers on any thread. Nothing here blocks,
 * takes a lock or calls the platform. The reader is bounded: after UB_SEQ_TRIES tries that met a write it
 * returns busy, never a partial copy as a success; the fallback (the previous copy, INACTIVE) is the caller's.
 *
 * ub_seq_write and ub_seq_read are functions in every linked payload (noinline, noclone): build.py checks their
 * barriers there (BARRIERS, seqlock_shape), one check for every user; a copy inlined into a caller would fail
 * that check loudly instead of passing it blindly.
 *
 * Test hook (UB_HOST_TEST only): a unit may define UB_SEQ_READ_MID() before including this header; the
 * reader runs it after its copy and fence, before its second load of seq, so a test can move the writer
 * deterministically between the two (keys.c wires it to ub_bus_test.key_read_mid). Production builds always
 * get the empty hook. */
#ifndef UB_OS_SEQLOCK_H
#define UB_OS_SEQLOCK_H
#include <stdint.h>

#define UB_SEQ_TRIES 3u

#if !defined(UB_HOST_TEST) || !defined(UB_SEQ_READ_MID)
#undef UB_SEQ_READ_MID
#define UB_SEQ_READ_MID() ((void)0)
#endif

/* The write in two halves, so a test can stop the writer between them. */
static inline void ub_seq_write_begin(uint32_t *seq) {
 __atomic_store_n(seq, __atomic_load_n(seq, __ATOMIC_RELAXED) | 1u, __ATOMIC_RELAXED);
 __atomic_thread_fence(__ATOMIC_RELEASE);
}
static inline void ub_seq_write_end(uint32_t *seq) {
 uint32_t next;
 __atomic_thread_fence(__ATOMIC_RELEASE);
 next = (__atomic_load_n(seq, __ATOMIC_RELAXED) | 1u) + 1u;
 __atomic_store_n(seq, next ? next : 2u, __ATOMIC_RELAXED);
}
static __attribute__((noinline, noclone, unused)) void ub_seq_write(uint32_t *seq, uint32_t *words, const uint32_t *src, unsigned n) {
 unsigned i;
 ub_seq_write_begin(seq);
 for (i = 0; i < n; i++) __atomic_store_n(&words[i], src[i], __ATOMIC_RELAXED);
 ub_seq_write_end(seq);
}
/* 0: a stable copy in out (and *seq_out, if given, the sequence it was published under); -1: nothing
 * published yet; -2: busy, UB_SEQ_TRIES tries met a write in progress (out may be partly written: the caller
 * keeps its own previous copy). */
static __attribute__((noinline, noclone, unused)) int ub_seq_read(const uint32_t *seq, const uint32_t *words, uint32_t *out, unsigned n, uint32_t *seq_out) {
 unsigned t, i;
 for (t = 0; t < UB_SEQ_TRIES; t++) {
  uint32_t s1 = __atomic_load_n(seq, __ATOMIC_ACQUIRE), s2;
  if (!s1) return -1;
  if (s1 & 1u) continue;
  for (i = 0; i < n; i++) out[i] = __atomic_load_n(&words[i], __ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  UB_SEQ_READ_MID();
  s2 = __atomic_load_n(seq, __ATOMIC_RELAXED);
  if (s1 == s2) { if (seq_out) *seq_out = s1; return 0; }
 }
 return -2;
}
#endif
