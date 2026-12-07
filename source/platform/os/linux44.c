/* The helper's C library on the player's Linux 4.4 (see linux44.h).
 *
 * engage links glibc 2.39 statically. Three of its paths make calls the 4.4 kernel
 * lacks, and each such call prints a register dump on the console and in dmesg:
 * - __fstatat64_time64, under stat, fstat, lstat, fstatat and glibc's own users of
 *   them (stdio's first read of a stream, opendir, tzset), tries statx (397) on every
 *   call before fstatat64;
 * - __clock_gettime64, under clock_gettime, time and malloc's start-up, tries
 *   clock_gettime64 (403) on every call (this kernel has no 32-bit vDSO);
 * - __tls_init_tp registers rseq (398) at start-up, and pthread_create for each thread
 *   while the main thread's registration holds.
 * The first two are defined here over the 4.4 calls. In a static link a definition here
 * wins, and glibc's member (fstatat64.o, clock_gettime.o) is then not linked; a
 * reference to one of its 32-bit-time names would link it after all, and the duplicate
 * definition fails the link. rseq is turned off with glibc's own tunable,
 * glibc.pthread.rseq=0, set at start-up before the TLS setup reads it: the link passes
 * -Wl,--wrap=__tunables_init (buildkit.LINUX44_LDFLAGS), and without it this file does
 * not link (__real___tunables_init is undefined). With rseq off, glibc's sched_getcpu
 * uses getcpu (345) and new threads inherit "not registered".
 * linux44_check.py proves on the final executable that no other site is linked. */
#if defined(__arm__)
#define _GNU_SOURCE
#include "linux44.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if !defined(_TIME_BITS) || _TIME_BITS!=64 || !defined(_FILE_OFFSET_BITS) || _FILE_OFFSET_BITS!=64
#error "linux44.c defines glibc's time64 entry points: build with -D_TIME_BITS=64 -D_FILE_OFFSET_BITS=64"
#endif
_Static_assert(sizeof(time_t)==8&&sizeof(((struct stat *)0)->st_size)==8,"64-bit time and offsets");

/* With 64-bit time the headers name this __fstatat64_time64: the one function the
 * whole stat family of glibc 2.39 calls. Flags go to the kernel unchanged, as in
 * glibc's own fstatat64 fallback (4.4 takes AT_SYMLINK_NOFOLLOW, AT_NO_AUTOMOUNT and
 * AT_EMPTY_PATH: fstat is fstatat(fd, "", AT_EMPTY_PATH)). */
int fstatat(int dir,const char *restrict path,struct stat *restrict out,int flags){
 struct ub_kstat64 k;
 if(ub_k_fstatat(dir,path,&k,flags))return -1;
 memset(out,0,sizeof *out);
 out->st_dev=k.dev;out->st_ino=k.ino;out->st_mode=k.mode;out->st_nlink=k.nlink;
 out->st_uid=k.uid;out->st_gid=k.gid;out->st_rdev=k.rdev;out->st_size=k.size;
 out->st_blksize=(blksize_t)k.blksize;out->st_blocks=(blkcnt_t)k.blocks;
 /* the kernel's times are a signed 32-bit time_t */
 out->st_atim.tv_sec=(int32_t)k.atime;out->st_atim.tv_nsec=(long)k.atime_nsec;
 out->st_mtim.tv_sec=(int32_t)k.mtime;out->st_mtim.tv_nsec=(long)k.mtime_nsec;
 out->st_ctim.tv_sec=(int32_t)k.ctime;out->st_ctim.tv_nsec=(long)k.ctime_nsec;
 return 0;
}

/* __clock_gettime64 */
int clock_gettime(clockid_t clock,struct timespec *out){
 struct ub_ktime32 t;
 if(ub_k_clock_gettime((int)clock,&t))return -1;
 memset(out,0,sizeof *out);out->tv_sec=t.sec;out->tv_nsec=t.nsec;
 return 0;
}

/* Called by __libc_start_main before IRELATIVE relocations, TLS and the stack guard
 * exist: it may call nothing but the original. The process's own GLIBC_TUNABLES are
 * read first; this setting comes last and wins (run_tests.py runs with rseq=1 asked for).
 * glibc ignores tunables in an AT_SECURE process; engage is no set-id program and the
 * player has no LSM, so the kernel does not set it. */
void __real___tunables_init(char **env);
__attribute__((no_stack_protector)) void __wrap___tunables_init(char **env){
 static char rseq_off[]="GLIBC_TUNABLES=glibc.pthread.rseq=0";
 char *mine[2]={rseq_off,0};
 __real___tunables_init(env);
 __real___tunables_init(mine);
}
#endif
