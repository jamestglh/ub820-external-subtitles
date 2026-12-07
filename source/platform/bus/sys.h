/* The bus's view of the C library and the kernel (internal to platform/bus/).
 *
 * One source, three builds:
 *  - payloads: -nostdlib PIC code whose imports resolve against the player's glibc 2.20 at
 *    injection. The cross headers (glibc 2.39, 64-bit time and file offsets by default)
 *    rename getsockopt, setsockopt and recvmsg to __*64 wrappers 2.20 lacks; they are bound
 *    here by their 2.20 names. fstat, stat and fcntl are renamed too and are never called:
 *    stat goes through platform/os/linux44.h's kernel calls, descriptors get their flags at
 *    creation (SOCK_NONBLOCK, SOCK_CLOEXEC, O_CLOEXEC).
 *  - engage: static glibc 2.39 with platform/os/linux44.c; the 2.20 names exist there as well.
 *  - host tests: the host's libc.
 * No integer division anywhere (no ARM helper): decimal conversion multiplies by the
 * reciprocal or subtracts powers of ten. No TLS, no constructors, no allocation.
 */
#ifndef UB_BUS_SYS_H
#define UB_BUS_SYS_H
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include "platform/os/linux44.h"
#include "platform/bus/bus.h"

#if defined(__arm__)
extern int ub_bus_getsockopt(int, int, int, void *, socklen_t *) __asm__("getsockopt");
extern int ub_bus_setsockopt(int, int, int, const void *, socklen_t) __asm__("setsockopt");
extern ssize_t ub_bus_recvmsg(int, struct msghdr *, int) __asm__("recvmsg");
#else
#define ub_bus_getsockopt getsockopt
#define ub_bus_setsockopt setsockopt
#define ub_bus_recvmsg recvmsg
#endif
/* glibc declares it only under _GNU_SOURCE; the symbol is the same in 2.20 and 2.39 */
extern int accept4(int, struct sockaddr *, socklen_t *, int);
#ifndef SO_PASSCRED
#define SO_PASSCRED 16
#endif
#ifndef SO_PEERCRED
#define SO_PEERCRED 17
#endif
#ifndef SCM_CREDENTIALS
#define SCM_CREDENTIALS 2
#endif
#ifndef MSG_CMSG_CLOEXEC
#define MSG_CMSG_CLOEXEC 0x40000000
#endif
/* struct ucred without _GNU_SOURCE */
struct ub_bus_ucred { int32_t pid; uint32_t uid, gid; };

/* ---- the places a test may move ------------------------------------------- */
#if defined(UB_HOST_TEST) || defined(UB_BUS_TEST_PATHS)
/* Tests stand their own executables in for the stock ones and write the engage lock. */
extern const char *ub_bus_stock_dir;     /* default "/usr/dtvrec/bin" */
extern const char *ub_bus_engage_lock;   /* default UB_BUS_ENGAGE_LOCK */
#define UB_BUS_STOCK_DIR ub_bus_stock_dir
#define UB_BUS_ENGAGE_LOCK_PATH ub_bus_engage_lock
#else
#define UB_BUS_STOCK_DIR "/usr/dtvrec/bin"
#define UB_BUS_ENGAGE_LOCK_PATH UB_BUS_ENGAGE_LOCK
#endif

/* ---- test hooks (host tests only; production code has none) --------------- */
#ifdef UB_HOST_TEST
struct ub_bus_test_hooks {
 /* send of a frame by a server or client: return the bytes "sent" (pretend), -1 with errno,
  * or -2 to send for real */
 ssize_t (*send)(int fd, const uint8_t *frame, size_t n);
 /* ub_bus_proc_birth: 0/1/-1 as the function, 2 to read /proc for real */
 int (*proc_birth)(uint32_t pid, uint64_t *birth);
 /* a defect the bus survives in production (a handler that does not answer, an owner-thread
  * violation): the test counts it */
 void (*defect)(const char *what);
 /* between the field copy and the second sequence load of a key lease reader */
 void (*key_read_mid)(void);
 uint32_t build_id;          /* nonzero: ub_bus_build_id() returns it */
 uint32_t client_build_id;   /* nonzero: what a client sends in HELLO */
 unsigned server_reads;      /* counts the server's receive calls (none on a refused peer) */
};
extern struct ub_bus_test_hooks ub_bus_test;
struct ub_bus_json;
void ub_bus_test_dump(struct ub_bus_server *s, struct ub_bus_json *j);
#include <pthread.h>
#define UB_BUS_OWNER_T uintptr_t
#define UB_BUS_OWNER_SELF() ((uintptr_t)pthread_self())
void ub_bus_owner_check(uintptr_t owner, const char *what);
#define UB_BUS_OWNER_CHECK(owner, what) ub_bus_owner_check((owner), (what))
#else
#define UB_BUS_OWNER_T uintptr_t
#define UB_BUS_OWNER_SELF() ((uintptr_t)0)
#define UB_BUS_OWNER_CHECK(owner, what) ((void)(owner))
#endif

/* ---- time, text, log ------------------------------------------------------ */
/* CLOCK_MONOTONIC milliseconds (the kernel call, no 64-bit time symbol). */
uint64_t ub_bus_mono_ms(void);
/* Decimal and hex without division; each writes a NUL and returns the end. */
char *ub_bus_dec32(char *out, uint32_t v);
char *ub_bus_dec64(char *out, uint64_t v);
char *ub_bus_hex32(char *out, uint32_t v, unsigned digits);
char *ub_bus_cat(char *out, char *end, const char *s);   /* bounded copy, always NUL-terminated */
/* One log line (the sink set by ub_bus_set_log; dropped without one). The pieces are
 * joined: text, then a decimal or hex value where the format string has %u, %d or %x. */
void ub_bus_log(const char *fmt, uint32_t a, uint32_t b, uint32_t c);

/* ---- files and identity --------------------------------------------------- */
/* The directory exists, is ours (euid) and has mode 0700 (opened O_NOFOLLOW). */
int ub_bus_dir_ok(const char *path);
/* A regular file of ours with mode exactly 0600 (and size `size` unless size < 0). */
int ub_bus_file_ok(int fd, int64_t size);
/* /proc/<pid>/stat text, NUL-terminated at got: 0 and *birth, 1 dead, -1 incomplete */
int ub_bus_stat_parse(const char *buf, size_t got, int eof, uint64_t *birth);
/* "/proc/<pid>/<leaf>" */
void ub_bus_proc_path(char out[40], uint32_t pid, const char *leaf);
/* Every role whose rule the process meets (bit UB_BUS_ROLE_BIT(r)); 0 when the pid is gone,
 * of another uid, a zombie, replaced between the two starttime reads, or meets no rule.
 * *birth is its starttime. */
uint32_t ub_bus_pid_roles(uint32_t pid, uint32_t uid, uint64_t *birth);
/* The kernel's peer of a connected AF_UNIX socket (SO_PEERCRED), with its roles as above. */
uint32_t ub_bus_peer_roles(int fd, struct ub_bus_peer *peer);
/* The lowest role in a role set. */
uint32_t ub_bus_role_first(uint32_t roles);
const char *ub_bus_role_name(uint32_t role);
/* "<UB_BUS_RUN_DIR>/<service><suffix>" into out (108 bytes, sun_path); 0 or -1 too long. */
int ub_bus_run_path(char out[108], const char *service, const char *suffix);
/* send() of one whole frame (MSG_DONTWAIT|MSG_NOSIGNAL, EINTR retried, test hook):
 * n sent, 0 EAGAIN, -1 any other error. */
ssize_t ub_bus_send_frame(int fd, const uint8_t *frame, size_t n);
/* one record into buf (4096): its size (above 4096 = truncated), 0 EOF, -1 EAGAIN, -2 error */
ssize_t ub_bus_recv_frame(int fd, uint8_t *buf);
#endif
