/* The cases of a C test: the mutation runner's case filter and a per-case watchdog (tests/run_tests.py
 * --mutate runs a mutant's job with UB820_TEST_CASE naming the cases that must catch it).
 *
 *   UB_CASE(group, fn)          runs fn() when UB820_TEST_CASE (comma-separated names; unset or empty:
 *   UB_CASE_ARG(group, fn, a)   every case) names fn or its group (0: no group), under an alarm of
 *                               UB_CASE_LIMIT_S seconds. A case still running then (code under test that
 *                               spins, a wait that never ends) ends the test at once with one named FAIL
 *                               line, so a hang costs seconds, not the runner's deadline. A case that
 *                               failed checks adds "FAIL <test>: case <fn>: <n> failed checks".
 *   ub_case_finish()            after the last case: 1 (and a FAIL line) when a filter named no case.
 *
 * The test defines UB_CASE_TEST (its name, as its own lines start) and counts its failed checks in
 * `failures`. stdout becomes line-buffered at the first case, so every line printed before a watchdog
 * stop is kept. UB820_TEST_CASE_TIMES=1 prints each case's duration (to set a limit). Test code only:
 * alarm() and SIGALRM belong to the test, so the code under test must not use them. */
#ifndef UB_TEST_CASE_H
#define UB_TEST_CASE_H
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifndef UB_CASE_TEST
#error "define UB_CASE_TEST (the test's name) before tests/ub_test_case.h"
#endif
#ifndef UB_CASE_LIMIT_S
#define UB_CASE_LIMIT_S 60u
#endif

static const char *ub_case_now;
static unsigned ub_case_count;
static struct timespec ub_case_t0;

static void ub_case_put(const char *s) { if (write(1, s, strlen(s)) < 0) {} }
static void ub_case_alarm(int sig) {   /* async-signal-safe: write() and _exit() only */
 (void)sig;
 ub_case_put("FAIL " UB_CASE_TEST ": watchdog: case ");
 ub_case_put(ub_case_now ? ub_case_now : "?");
 ub_case_put(" still running after its limit (the code under test spins or waits forever)\n");
 _exit(70);
}
static int ub_case_wanted(const char *name, const char *group) {
 const char *want = getenv("UB820_TEST_CASE"), *p;
 if (!want || !*want) return 1;
 for (p = want; *p;) {
  size_t k = strcspn(p, ",");
  if ((k == strlen(name) && !strncmp(p, name, k)) || (group && k == strlen(group) && !strncmp(p, group, k))) return 1;
  p += k;
  if (*p) p++;
 }
 return 0;
}
static int ub_case_begin(const char *name, const char *group) {
 if (!ub_case_wanted(name, group)) return 0;
 if (!ub_case_count) setvbuf(stdout, 0, _IOLBF, 0);
 ub_case_now = name; ub_case_count++;
 clock_gettime(CLOCK_MONOTONIC, &ub_case_t0);
 signal(SIGALRM, ub_case_alarm);
 alarm(UB_CASE_LIMIT_S);
 return 1;
}
static void ub_case_end(int before, int after) {
 struct timespec t;
 alarm(0);
 clock_gettime(CLOCK_MONOTONIC, &t);
 if (after > before) printf("FAIL " UB_CASE_TEST ": case %s: %d failed checks\n", ub_case_now, after - before);
 if (getenv("UB820_TEST_CASE_TIMES"))
  printf("case %s: %ld ms\n", ub_case_now, (long)((t.tv_sec - ub_case_t0.tv_sec) * 1000 + (t.tv_nsec - ub_case_t0.tv_nsec) / 1000000));
 ub_case_now = 0;
}
static int ub_case_finish(void) {
 const char *want = getenv("UB820_TEST_CASE");
 if (!want || !*want) return 0;
 if (!ub_case_count) { printf("FAIL " UB_CASE_TEST ": UB820_TEST_CASE=%s names no case\n", want); return 1; }
 printf(UB_CASE_TEST " cases: %u run (UB820_TEST_CASE=%s)\n", ub_case_count, want);
 return 0;
}
#define UB_CASE(group, fn) do { int ub_b_ = failures; if (ub_case_begin(#fn, group)) { fn(); ub_case_end(ub_b_, failures); } } while (0)
#define UB_CASE_ARG(group, fn, a) do { int ub_b_ = failures; if (ub_case_begin(#fn, group)) { fn(a); ub_case_end(ub_b_, failures); } } while (0)
#endif
