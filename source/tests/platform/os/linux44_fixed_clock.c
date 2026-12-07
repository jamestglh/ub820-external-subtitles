/* platform/os/linux44.c's clock_gettime and time() on a fixed realtime clock: the 4.4 kernel's
 * clock_gettime (263) fills a 32-bit record, which linux44.c widens to glibc's 64-bit time. Linked
 * with -Wl,--wrap=syscall, so the kernel call for CLOCK_REALTIME returns fixed values and every
 * other system call goes through unchanged; each case must come out exactly. Static ARM, run under
 * qemu-arm by tests/run_tests.py (job linux44_guard). */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include "platform/os/linux44.h"

long __real_syscall(long n, ...);
/* volatile: the compiler may not assume that clock_gettime (outside this file) leaves them alone */
static volatile struct ub_ktime32 fixed;
static volatile int fixed_on, asked;

long __wrap_syscall(long n, ...) {
    va_list ap;
    long a[6];
    va_start(ap, n);
    for (int i = 0; i < 6; i++) a[i] = va_arg(ap, long);
    va_end(ap);
    /* time() asks glibc's clock_gettime for CLOCK_REALTIME_COARSE */
    if (fixed_on && n == UB_NR_CLOCK_GETTIME && (a[0] == CLOCK_REALTIME || a[0] == CLOCK_REALTIME_COARSE)) {
        ((struct ub_ktime32 *)a[1])->sec = fixed.sec;
        ((struct ub_ktime32 *)a[1])->nsec = fixed.nsec;
        asked++;
        return 0;
    }
    return __real_syscall(n, a[0], a[1], a[2], a[3], a[4], a[5]);
}

int main(void) {
    static const struct ub_ktime32 cases[] = {{0, 0}, {1700000000, 123456789}, {INT32_MAX, 999999999}};
    int failures = 0;
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        struct timespec ts;
        time_t t1, t2;
        fixed.sec = cases[i].sec;
        fixed.nsec = cases[i].nsec;
        fixed_on = 1;
        asked = 0;
        int rc = clock_gettime(CLOCK_REALTIME, &ts);
        t1 = time(&t2);
        fixed_on = 0;
        if (rc || ts.tv_sec != (time_t)cases[i].sec || ts.tv_nsec != cases[i].nsec || t1 != (time_t)cases[i].sec || t2 != t1 || asked != 2) {
            printf("FAIL case %u: rc %d, %lld.%09ld, time %lld/%lld, kernel calls %d\n", i, rc, (long long)ts.tv_sec, (long)ts.tv_nsec,
                   (long long)t1, (long long)t2, asked);
            failures++;
        }
    }
    printf("%s (%d failures)\n", failures ? "linux44_fixed_clock FAILED" : "linux44_fixed_clock passed", failures);
    return failures != 0;
}
