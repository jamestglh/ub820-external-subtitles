/* platform/os/seqlock.h, Helper's one sequence lock (test S1):
 *  S1a  nothing published: the reader says so (-1), never a copy of zeros
 *  S1b  a write publishes its words under the next even sequence
 *  S1c  a writer stopped between its halves: the reader is busy (-2) after UB_SEQ_TRIES tries, never a
 *       success with a partial copy; the end of the write makes the copy readable
 *  S1d  a writer that died mid-update (odd sequence left behind): the next write repairs it
 *  S1e  the wrap: a write at 0xfffffffe or 0xffffffff publishes 2, never 0, and the reader returns the copy
 *       (before the move 0xffffffff + 1 was 0, read as never published)
 *  S1f  the test hook between the reader's copy and its second load (UB_SEQ_READ_MID, the shape keys.c's
 *       key_read_mid uses): a sequence moving on every try -> busy after exactly UB_SEQ_TRIES copies; moving
 *       once -> the second try's copy
 *  S1g  one writer thread and one reader thread (run by run_tests.py also under ThreadSanitizer and as ARMv7
 *       under qemu-arm): every successful copy is one whole write (its words agree), sequences never go
 *       backwards between two copies, and after the writer stops the reader gets the last write.
 * The barriers themselves are checked on the ARM code by seqlock_gate_test (build.py's one check). */
#ifndef UB_HOST_TEST
#define UB_HOST_TEST 1
#endif
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static uint32_t mid_calls, mid_moves, mid_step;   /* S1f: hook runs; how many more times it moves seq, by mid_step */
static uint32_t *mid_seq;
static void read_mid(void) {
 mid_calls++;
 if (mid_seq && mid_moves) { mid_moves--; __atomic_add_fetch(mid_seq, mid_step, __ATOMIC_RELAXED); }
}
#define UB_SEQ_READ_MID() read_mid()
#include "platform/os/seqlock.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("seqlock_test FAILED: %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define N 6u
static uint32_t seq, words[N];

static void fill(uint32_t *w, uint32_t v) { for (unsigned i = 0; i < N; i++) w[i] = v + i; }
static int whole(const uint32_t *w) { for (unsigned i = 1; i < N; i++) if (w[i] != w[0] + i) return 0; return 1; }

static void units(void) {
 uint32_t src[N], out[N], s = 0;
 /* S1a */
 seq = 0; memset(words, 0, sizeof words);
 CHECK(ub_seq_read(&seq, words, out, N, &s) == -1);
 /* S1b */
 fill(src, 10); ub_seq_write(&seq, words, src, N);
 CHECK(seq == 2);
 CHECK(ub_seq_read(&seq, words, out, N, &s) == 0 && s == 2 && out[0] == 10 && whole(out));
 fill(src, 20); ub_seq_write(&seq, words, src, N);
 CHECK(seq == 4 && ub_seq_read(&seq, words, out, N, &s) == 0 && s == 4 && out[0] == 20);
 /* S1c: begin, half the words, stop */
 ub_seq_write_begin(&seq);
 words[0] = 30; words[1] = 31;
 CHECK(seq == 5);
 fill(out, 99);
 CHECK(ub_seq_read(&seq, words, out, N, &s) == -2);
 for (unsigned i = 2; i < N; i++) words[i] = 30 + i;
 ub_seq_write_end(&seq);
 CHECK(seq == 6 && ub_seq_read(&seq, words, out, N, &s) == 0 && s == 6 && out[0] == 30 && whole(out));
 /* S1d */
 seq = 7; fill(src, 40); ub_seq_write(&seq, words, src, N);
 CHECK(seq == 8 && ub_seq_read(&seq, words, out, N, &s) == 0 && out[0] == 40);
 /* S1e */
 seq = 0xfffffffeu; fill(src, 50); ub_seq_write(&seq, words, src, N);
 CHECK(seq == 2);
 CHECK(ub_seq_read(&seq, words, out, N, &s) == 0 && s == 2 && out[0] == 50 && whole(out));
 seq = 0xffffffffu; fill(src, 60); ub_seq_write(&seq, words, src, N);
 CHECK(seq == 2 && ub_seq_read(&seq, words, out, N, &s) == 0 && out[0] == 60);
 seq = 0xfffffffcu; fill(src, 70); ub_seq_write(&seq, words, src, N);
 CHECK(seq == 0xfffffffeu && ub_seq_read(&seq, words, out, N, &s) == 0 && s == 0xfffffffeu && out[0] == 70);
 ub_seq_write_begin(&seq); CHECK(seq == 0xffffffffu); ub_seq_write_end(&seq); CHECK(seq == 2);
 /* S1f */
 fill(src, 80); seq = 2; ub_seq_write(&seq, words, src, N); mid_seq = &seq; mid_step = 2;
 mid_calls = 0; mid_moves = UB_SEQ_TRIES;          /* a write lands inside every try */
 CHECK(ub_seq_read(&seq, words, out, N, &s) == -2 && mid_calls == UB_SEQ_TRIES);
 seq = 4; mid_calls = 0; mid_moves = 1;              /* one write inside the first try: the second copies */
 CHECK(ub_seq_read(&seq, words, out, N, &s) == 0 && mid_calls == 2 && s == 6 && out[0] == 80);
 seq = 4; mid_calls = 0; mid_moves = 1; mid_step = 1;   /* a write begins inside the first try and stays open */
 CHECK(ub_seq_read(&seq, words, out, N, &s) == -2 && mid_calls == 1);
 mid_seq = 0; mid_moves = 0;
}

/* S1g */
static uint32_t stop;
#define WRITES 20000u
static void *writer(void *unused) {
 uint32_t src[N];
 (void)unused;
 for (uint32_t v = 1; v <= WRITES; v++) { fill(src, v * 16u); ub_seq_write(&seq, words, src, N); }
 __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
 return 0;
}
static void threads(void) {
 pthread_t t; uint32_t out[N], s, last = 0, got = 0, busy = 0, torn = 0, back = 0;
 seq = 0; memset(words, 0, sizeof words);
 if (pthread_create(&t, 0, writer, 0)) { CHECK(!"pthread_create"); return; }
 while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) {
  int rc = ub_seq_read(&seq, words, out, N, &s);
  if (rc == -2) { busy++; continue; }
  if (rc) continue;
  got++;
  if (!whole(out) || out[0] % 16u) torn++;
  if (out[0] < last) back++;
  last = out[0];
 }
 pthread_join(t, 0);
 CHECK(torn == 0 && back == 0);
 CHECK(ub_seq_read(&seq, words, out, N, &s) == 0 && out[0] == WRITES * 16u && whole(out) && s == 2u * WRITES);
 printf("seqlock_test S1g: %u copies, %u busy, 0 torn\n", got, busy);
}

int main(void) {
 units();
 threads();
 if (fails) return 1;
 printf("seqlock_test passed: S1a-S1g (never published, publish, stopped writer busy, dead writer repaired, wrap to 2 "
        "never 0, read-mid hook, writer and reader threads)\n");
 return 0;
}
