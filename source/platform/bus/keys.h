/* The key channel: the bus's narrow lane between apl_mgr's key filter and
 * apl_dispsrv's overlay manager.
 *
 *  - key_lease.shm: 128 bytes, two 64-byte single-writer snapshots, each under
 *    its own 32-bit sequence word. CL0 is written only by apl_dispsrv's GTK
 *    thread (the lease); CL1 only by apl_mgr's main EV thread (the abort).
 *    Every shared word is a naturally aligned uint32_t accessed with atomic
 *    loads and stores; no 64-bit word is shared, so no word can tear.
 *  - keys.sock: an AF_UNIX datagram socket bound by apl_dispsrv in
 *    UB_BUS_RUN_DIR; apl_mgr sends 24-byte ub_key_event records without ever
 *    waiting. The receiver takes the sender's pid from SCM_CREDENTIALS.
 *
 * Times are CLOCK_MONOTONIC milliseconds truncated to 32 bits and compared
 * wrap-safely ((int32_t)(until - now) > 0); a deadline more than
 * UB_KEY_AHEAD_MAX_MS ahead is treated as expired. Incarnations are (pid, low
 * 32 bits of /proc/<pid>/stat starttime).
 *
 * Who routes which key, and when a modal or tail exists, is the overlay
 * manager's and the key filter's contract; this header fixes only
 * the bytes and the publication protocol.
 */
#ifndef UB_BUS_KEYS_H
#define UB_BUS_KEYS_H
#include <stddef.h>
#include <stdint.h>
#include "platform/bus/bus.h"

#define UB_KEY_LEASE_FILE   UB_BUS_ROOT "/key_lease.shm"    /* 0600, 128 B, created by apl_dispsrv */
#define UB_KEY_SOCK         UB_BUS_RUN_DIR "/keys.sock"
#define UB_KEY_LEASE_BYTES  128u
#define UB_KEY_READ_TRIES   3u        /* bounded reader: then the snapshot is INACTIVE */
#define UB_KEY_AHEAD_MAX_MS 3000u     /* no lease, page or tail deadline lies further ahead */
#define UB_KEY_CL0_MAGIC    0x304B4255u  /* bytes 55 42 4B 30 "UBK0" */
#define UB_KEY_CL1_MAGIC    0x314B4255u  /* bytes 55 42 4B 31 "UBK1" */
#define UB_KEY_EVENT_MAGIC  0x454B4255u  /* bytes 55 42 4B 45 "UBKE" */
#define UB_KEY_VERSION      1u

/* CL0 state bits (which deadlines are meaningful) */
enum { UB_KEY_MODAL = 1u, UB_KEY_PAGE = 2u, UB_KEY_TAIL = 4u };
/* CL0 button policy (engage's settings, pushed to dispsrv, published here) */
enum { UB_KEY_NETFLIX_HELPER = 1u, UB_KEY_NETFLIX_OFF = 2u, UB_KEY_INTERNET_SUBS = 4u, UB_KEY_EXTSUB_ENABLED = 8u };

/* CL0, offset 0 (writer apl_dispsrv):
 *  +0 seq  +4 magic  +8 version  +12 writer_pid  +16 writer_birth  +20 lease_gen
 *  +24 state  +28 modal_kind  +32 button_policy  +36 overlay_until_ms
 *  +40 page_until_ms  +44 tail_until_ms  +48 build_id  +52..63 reserved (0)
 * The restart snapshot is empty: state 0, button_policy 0, deadlines 0. */
struct ub_key_cl0 {
 uint32_t seq, magic, version, writer_pid, writer_birth, lease_gen;
 uint32_t state, modal_kind, button_policy, overlay_until_ms, page_until_ms, tail_until_ms;
 uint32_t build_id, reserved[3];
};
/* CL1, offset 64 (writer apl_mgr):
 *  +0 seq  +4 magic  +8 version  +12 mgr_pid  +16 mgr_birth  +20 abort_count
 *  +24 target_pid  +28 target_birth  +32 target_lease_gen  +36 build_id  +40..63 reserved (0) */
struct ub_key_cl1 {
 uint32_t seq, magic, version, mgr_pid, mgr_birth, abort_count;
 uint32_t target_pid, target_birth, target_lease_gen;
 uint32_t build_id, reserved[6];
};
struct ub_key_lease { struct ub_key_cl0 cl0; struct ub_key_cl1 cl1; };
_Static_assert(sizeof(struct ub_key_cl0) == 64 && sizeof(struct ub_key_cl1) == 64, "lease cache lines");
_Static_assert(sizeof(struct ub_key_lease) == UB_KEY_LEASE_BYTES && offsetof(struct ub_key_lease, cl1) == 64, "lease");
_Static_assert(offsetof(struct ub_key_cl0, lease_gen) == 20 && offsetof(struct ub_key_cl0, tail_until_ms) == 44, "cl0");
_Static_assert(offsetof(struct ub_key_cl1, abort_count) == 20 && offsetof(struct ub_key_cl1, target_lease_gen) == 32, "cl1");
_Static_assert(offsetof(struct ub_key_cl0, build_id) == 48 && offsetof(struct ub_key_cl1, build_id) == 36, "build ids");

/* keys.sock record (24 B):
 *  +0 magic  +4 flags  +8 key  +12 lease_gen  +16 target_pid  +20 target_birth
 * lease_gen and target_* are copied from the stable CL0 snapshot that routed the
 * key; the receiver acts only when both name its current lease and incarnation. */
enum { UB_KEY_F_PRESS = 1u,         /* a press (stock ctx event 1); otherwise repeat/release */
       UB_KEY_F_SYSTEM_ABORT = 2u,  /* wake-up only: CL1 already holds the abort; read it */
       UB_KEY_F_OPENER = 4u,        /* Netflix / INTERNET opener */
       UB_KEY_F_TAIL = 8u,          /* RED during the tail */
       UB_KEY_F_PAGE = 16u };       /* colour key for the focused OPTIONS page */
struct ub_key_event { uint32_t magic, flags, key, lease_gen, target_pid, target_birth; };
_Static_assert(sizeof(struct ub_key_event) == 24 && offsetof(struct ub_key_event, target_birth) == 20, "key event");

/* The channel: one caller-owned handle per process, opened once by the thread
 * that owns it, holding everything the mode needs for the process's life.
 *
 *  UB_KEY_MODE_DISPSRV  flock(UB_KEY_CL0_LOCK, LOCK_EX|LOCK_NB) once on lock_fd;
 *                       under it: open key_lease.shm in place (O_RDWR|O_CREAT|
 *                       O_NOFOLLOW|O_CLOEXEC, 0600; ftruncate to 128 only when its
 *                       size is 0; refuse any size other than 0 or 128), map
 *                       read/write, and bind keys.sock (unlinking a stale name only
 *                       while holding the same lock_fd; SO_PASSCRED, nonblocking).
 *  UB_KEY_MODE_MGR      flock(UB_KEY_CL1_LOCK, LOCK_EX|LOCK_NB) once; open the
 *                       existing lease (regular, this uid, 0600, exactly 128 B),
 *                       map read/write; one unbound nonblocking datagram sender.
 *                       Fails while dispsrv has not created the lease yet: the
 *                       caller retries lazily (at most once a second) and routes
 *                       every key the stock way meanwhile.
 *  UB_KEY_MODE_RO       (engage ctl dump keys) open the existing lease read-only
 *                       and map PROT_READ; no lock, no socket.
 *
 * One lock descriptor per mode and process, taken once: the process never opens
 * and flocks the same lock file twice, so flock's per-open-file-description
 * semantics cannot make it block itself. key_lease.shm is never unlinked, renamed
 * over or recreated by anyone: its inode outlives writer incarnations, so the
 * mapping apl_mgr holds stays valid across a dispsrv restart.
 * 0 open; -1 a live other owner holds the mode's lock, or the files are absent or
 * unsuitable (keys then take their stock way). All descriptors O_CLOEXEC. */
#define UB_KEY_CL0_LOCK UB_BUS_RUN_DIR "/keys.bind.lock"
#define UB_KEY_CL1_LOCK UB_BUS_RUN_DIR "/key_abort.lock"
enum ub_key_mode { UB_KEY_MODE_RO = 0, UB_KEY_MODE_DISPSRV = 1, UB_KEY_MODE_MGR = 2 };
struct ub_key_channel { struct ub_key_lease *lease; int lock_fd, lease_fd, sock_fd; uint32_t mode; };
int  ub_key_channel_open(struct ub_key_channel *ch, uint32_t mode);
void ub_key_channel_close(struct ub_key_channel *ch);

/* Seqlock publication, one writer per snapshot (DISPSRV writes CL0, MGR writes
 * CL1; any other combination: no effect, -1). The functions stamp magic,
 * version, the writer's incarnation, build_id and zero reserved[] themselves;
 * the caller supplies only the state fields. The first publication after the
 * channel opens goes through *_restart, which writes the empty snapshot and also
 * repairs an odd sequence left by a writer that died mid-update. */
int  ub_key_cl0_restart(struct ub_key_channel *ch);
int  ub_key_cl0_publish(struct ub_key_channel *ch, const struct ub_key_cl0 *state);
int  ub_key_cl1_restart(struct ub_key_channel *ch);
int  ub_key_cl1_publish(struct ub_key_channel *ch, const struct ub_key_cl1 *state);
/* Bounded readers (any mode): 0 and a stable copy whose magic, version and
 * build_id are checked; -2 a stable copy with valid magic and version but another
 * build_id (out filled; engage ctl reports "build_mismatch", every other reader
 * treats it as INACTIVE); -1 INACTIVE after UB_KEY_READ_TRIES attempts saw an odd
 * or moving sequence, or a wrong magic or version. */
int  ub_key_cl0_read(const struct ub_key_channel *ch, struct ub_key_cl0 *out);
int  ub_key_cl1_read(const struct ub_key_channel *ch, struct ub_key_cl1 *out);
/* 1 when the deadline is live at now_ms (wrap-safe, bounded ahead). */
static inline int ub_key_live(uint32_t until_ms, uint32_t now_ms) {
 int32_t d = (int32_t)(until_ms - now_ms);
 return d > 0 && (uint32_t)d <= UB_KEY_AHEAD_MAX_MS;
}

/* keys.sock. Receiver (DISPSRV): drops a record on MSG_TRUNC or MSG_CTRUNC, a
 * size other than 24, a wrong magic, or a sender failing the apl_mgr identity
 * rule (cached per incarnation): 1 got, 0 none, -1 dropped.
 * Sender (MGR): one nonblocking sendto per record, a press or a probe (the same
 * record without UB_KEY_F_PRESS, which the receiver drains unread); 0 sent whole, -1 not. */
int ub_key_recv(struct ub_key_channel *ch, struct ub_key_event *e, struct ub_bus_peer *from);
int ub_key_send(struct ub_key_channel *ch, const struct ub_key_event *e);
#endif
