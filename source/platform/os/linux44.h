#ifndef UB_LINUX44_H
#define UB_LINUX44_H
/* The player's kernel ABI, one place for the helper and the payloads.
 *
 * The UB820 runs Linux 4.4.8 (arm64) with 32-bit ARM user space. Its AArch32 syscall
 * table has 390 entries, 0..389 (el0_svc_compat loads sc_nr = 0x186 in the 1.82 and 1.85
 * kernels). A higher number, other than the ARM private 0xf0000 range, returns ENOSYS
 * and do_ni_syscall prints "<comm>[pid]: syscall N" with a register dump to the serial
 * console and dmesg, every time. The cross toolchain's glibc 2.39 tries newer calls
 * first: statx (397) in every stat/fstat/fstatat (and so in fopen's first read, opendir,
 * tzset), rseq (398) once at start-up, clock_gettime64 (403) and the other time64 calls.
 *
 * - The helper (static glibc 2.39): platform/os/linux44.c replaces glibc's fstatat and
 *   clock_gettime with the 4.4 calls and turns rseq registration off, so its code
 *   uses plain stat, fstat, opendir, fopen and clock_gettime.
 * - Payloads run in stock processes on the player's glibc 2.20, which has neither the
 *   time64 nor the stat symbols the 2.39 headers name (stat and fstat are __xstat64 and
 *   __fxstat64 there). They make the 4.4 calls below through 2.20's syscall().
 * - build.py checks every linked artifact (linux44_check.py): a call site of a number
 *   from 390 up fails the build, and run_tests.py's sys_check traces the helper's code
 *   under qemu-arm.
 * The SSH tools are static musl programs with their own shim (tools/ssh/linux44_compat.c). */
#include <stddef.h>
#include <stdint.h>

#define UB_LINUX44_FIRST_UNKNOWN 390u   /* linux44_check.py FIRST_UNKNOWN */
#define UB_NR_NANOSLEEP 162
#define UB_NR_STAT64 195
#define UB_NR_LSTAT64 196
#define UB_NR_FSTAT64 197
#define UB_NR_GETDENTS64 217
#define UB_NR_FCNTL64 221
#define UB_NR_CLOCK_GETTIME 263
#define UB_NR_FSTATAT64 327

/* struct stat64 of the ARM EABI kernel (arch/arm/include/uapi/asm/stat.h), 104 bytes;
 * times are 32-bit seconds. The same layout on the x86-64 test host (no implicit padding). */
struct ub_kstat64 {
 uint64_t dev;
 uint32_t pad0,ino32,mode,nlink,uid,gid;
 uint64_t rdev;
 uint32_t pad1,pad2;
 int64_t size;
 uint32_t blksize,pad3;
 uint64_t blocks;
 uint32_t atime,atime_nsec,mtime,mtime_nsec,ctime,ctime_nsec;
 uint64_t ino;
};
_Static_assert(sizeof(struct ub_kstat64)==104,"ARM EABI struct stat64");
_Static_assert(offsetof(struct ub_kstat64,mode)==16&&offsetof(struct ub_kstat64,uid)==24&&offsetof(struct ub_kstat64,size)==48,"ARM EABI struct stat64");
_Static_assert(offsetof(struct ub_kstat64,blocks)==64&&offsetof(struct ub_kstat64,mtime)==80&&offsetof(struct ub_kstat64,ino)==96,"ARM EABI struct stat64");
/* struct timespec of the 32-bit time calls (clock_gettime 263, nanosleep 162). */
struct ub_ktime32 { int32_t sec,nsec; };

/* 0 or -1 with errno, as the libc calls. Every ARM build makes the kernel calls (the
 * tests' ARM builds too, under qemu-arm), so they cannot reach linux44.c's definitions. */
#if defined(__arm__)
#include <unistd.h>   /* syscall(): glibc 2.20's in payloads, 2.39's in the helper */
static inline int ub_k_stat(const char *path,struct ub_kstat64 *k){return (int)syscall(UB_NR_STAT64,path,k);}
static inline int ub_k_lstat(const char *path,struct ub_kstat64 *k){return (int)syscall(UB_NR_LSTAT64,path,k);}
static inline int ub_k_fstat(int fd,struct ub_kstat64 *k){return (int)syscall(UB_NR_FSTAT64,fd,k);}
static inline int ub_k_fstatat(int dir,const char *path,struct ub_kstat64 *k,int flags){return (int)syscall(UB_NR_FSTATAT64,dir,path,k,flags);}
static inline int ub_k_clock_gettime(int clock,struct ub_ktime32 *t){return (int)syscall(UB_NR_CLOCK_GETTIME,clock,t);}
static inline int ub_k_nanosleep(const struct ub_ktime32 *t,struct ub_ktime32 *rest){return (int)syscall(UB_NR_NANOSLEEP,t,rest);}
static inline long ub_k_getdents64(int fd,void *buf,size_t size){return syscall(UB_NR_GETDENTS64,fd,buf,size);}
static inline int ub_k_dupfd_cloexec(int fd,int lowest){return (int)syscall(UB_NR_FCNTL64,fd,1030 /* F_DUPFD_CLOEXEC */,lowest);}
#else
/* x86-64 host tests: the host's own calls, results in the same structures. */
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
static inline int ub_k_fill(int rc,const struct stat *s,struct ub_kstat64 *k){
 if(rc)return -1;
 *k=(struct ub_kstat64){0};
 k->dev=(uint64_t)s->st_dev;k->ino=(uint64_t)s->st_ino;k->ino32=(uint32_t)s->st_ino;k->mode=(uint32_t)s->st_mode;
 k->nlink=(uint32_t)s->st_nlink;k->uid=(uint32_t)s->st_uid;k->gid=(uint32_t)s->st_gid;k->rdev=(uint64_t)s->st_rdev;
 k->size=(int64_t)s->st_size;k->blksize=(uint32_t)s->st_blksize;k->blocks=(uint64_t)s->st_blocks;
 k->atime=(uint32_t)s->st_atim.tv_sec;k->atime_nsec=(uint32_t)s->st_atim.tv_nsec;
 k->mtime=(uint32_t)s->st_mtim.tv_sec;k->mtime_nsec=(uint32_t)s->st_mtim.tv_nsec;
 k->ctime=(uint32_t)s->st_ctim.tv_sec;k->ctime_nsec=(uint32_t)s->st_ctim.tv_nsec;
 return 0;
}
static inline int ub_k_stat(const char *path,struct ub_kstat64 *k){struct stat s;return ub_k_fill(stat(path,&s),&s,k);}
static inline int ub_k_lstat(const char *path,struct ub_kstat64 *k){struct stat s;return ub_k_fill(lstat(path,&s),&s,k);}
static inline int ub_k_fstat(int fd,struct ub_kstat64 *k){struct stat s;return ub_k_fill(fstat(fd,&s),&s,k);}
static inline int ub_k_fstatat(int dir,const char *path,struct ub_kstat64 *k,int flags){struct stat s;return ub_k_fill(fstatat(dir,path,&s,flags),&s,k);}
static inline int ub_k_clock_gettime(int clock,struct ub_ktime32 *t){
 struct timespec s;if(clock_gettime((clockid_t)clock,&s))return -1;t->sec=(int32_t)s.tv_sec;t->nsec=(int32_t)s.tv_nsec;return 0;
}
static inline int ub_k_nanosleep(const struct ub_ktime32 *t,struct ub_ktime32 *rest){
 struct timespec a={t->sec,t->nsec},b={0,0};int rc=nanosleep(&a,&b);if(rest){rest->sec=(int32_t)b.tv_sec;rest->nsec=(int32_t)b.tv_nsec;}return rc;
}
static inline long ub_k_getdents64(int fd,void *buf,size_t size){return syscall(SYS_getdents64,fd,buf,size);}
static inline int ub_k_dupfd_cloexec(int fd,int lowest){return fcntl(fd,F_DUPFD_CLOEXEC,lowest);}
#endif
#endif
