/* The key channel (platform/bus/keys.h): the lease file's two seqlock snapshots and keys.sock.
 *
 * Writers. CL0 has one writer, apl_dispsrv's GTK thread; CL1 one, apl_mgr's main EV thread.
 * Each mode's flock is taken once per process and held for its life, so a second incarnation
 * that overlaps the first can never write. Both snapshots are Helper's one sequence lock
 * (platform/os/seqlock.h): seq at +0, then 15 u32 words. A writer stamps
 * its image in RAM and publishes it with ub_seq_write (odd seq, which also repairs an odd seq
 * left by a writer that died mid-update; the words; the next even seq, never 0 across a wrap);
 * a reader copies with ub_seq_read (bounded: UB_KEY_READ_TRIES tries, then INACTIVE). The
 * barriers are checked once, on ub_seq_write/ub_seq_read in every linked payload (build.py).
 *
 * The lease file is created once (by DISPSRV) and never unlinked, renamed over or recreated:
 * the inode apl_mgr has mapped stays the lease across dispsrv restarts.
 */
#include "platform/bus/keys.h"
#include "platform/bus/key_check.h"
#include "platform/bus/sys.h"
#ifdef UB_HOST_TEST
/* the bus tests move the writer between the reader's copy and its second load (bus_keys_test.c K6) */
#define UB_SEQ_READ_MID() do { if (ub_bus_test.key_read_mid) ub_bus_test.key_read_mid(); } while (0)
#endif
#include "platform/os/seqlock.h"

#define RLX __ATOMIC_RELAXED
#define LD(p) __atomic_load_n((p), RLX)

static void channel_reset(struct ub_key_channel *ch, uint32_t mode) {
 ch->lease = 0; ch->lock_fd = ch->lease_fd = ch->sock_fd = -1; ch->mode = mode;
}
void ub_key_channel_close(struct ub_key_channel *ch) {
 if (ch->lease) munmap(ch->lease, UB_KEY_LEASE_BYTES);
 if (ch->sock_fd >= 0) close(ch->sock_fd);
 if (ch->lease_fd >= 0) close(ch->lease_fd);
 if (ch->lock_fd >= 0) close(ch->lock_fd);   /* last: releases the mode's lock */
 channel_reset(ch, ch->mode);
}
static int take_lock(const char *path) {
 int fd = open(path, O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
 if (fd < 0) return -1;
 if (flock(fd, LOCK_EX | LOCK_NB)) { close(fd); return -1; }
 return fd;
}
static int open_lease(struct ub_key_channel *ch) {
 struct ub_kstat64 k;
 int rw = ch->mode != UB_KEY_MODE_RO;
 /* O_NONBLOCK: a FIFO squatting the name cannot block the open before the type check */
 int flags = (rw ? O_RDWR : O_RDONLY) | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK | (ch->mode == UB_KEY_MODE_DISPSRV ? O_CREAT : 0);
 void *map;
 ch->lease_fd = open(UB_KEY_LEASE_FILE, flags, 0600);
 if (ch->lease_fd < 0 || !ub_bus_file_ok(ch->lease_fd, -1) || ub_k_fstat(ch->lease_fd, &k)) return -1;
 if (k.size == 0 && ch->mode == UB_KEY_MODE_DISPSRV) {
  if (ftruncate(ch->lease_fd, UB_KEY_LEASE_BYTES)) return -1;
 } else if (k.size != UB_KEY_LEASE_BYTES) return -1;
 map = mmap(0, UB_KEY_LEASE_BYTES, rw ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED, ch->lease_fd, 0);
 if (map == MAP_FAILED) return -1;
 ch->lease = map;
 return 0;
}
static int bind_receiver(struct ub_key_channel *ch) {
 struct sockaddr_un a; int one = 1;
 memset(&a, 0, sizeof a); a.sun_family = AF_UNIX;
 if (sizeof UB_KEY_SOCK > sizeof a.sun_path) return -1;
 memcpy(a.sun_path, UB_KEY_SOCK, sizeof UB_KEY_SOCK);
 ch->sock_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
 if (ch->sock_fd < 0) return -1;
 if (ub_bus_setsockopt(ch->sock_fd, SOL_SOCKET, SO_PASSCRED, &one, sizeof one)) return -1;
 if (unlink(UB_KEY_SOCK) && errno != ENOENT) return -1;   /* a stale name, only under the lock */
 return bind(ch->sock_fd, (const struct sockaddr *)&a, sizeof a) ? -1 : 0;
}
int ub_key_channel_open(struct ub_key_channel *ch, uint32_t mode) {
 int ok;
 channel_reset(ch, mode);
 if (mode > UB_KEY_MODE_MGR || !ub_bus_dir_ok(UB_BUS_ROOT) || !ub_bus_dir_ok(UB_BUS_RUN_DIR)) return -1;
 switch (mode) {
 case UB_KEY_MODE_DISPSRV:
  ok = (ch->lock_fd = take_lock(UB_KEY_CL0_LOCK)) >= 0 && !open_lease(ch) && !bind_receiver(ch);
  break;
 case UB_KEY_MODE_MGR:
  ok = (ch->lock_fd = take_lock(UB_KEY_CL1_LOCK)) >= 0 && !open_lease(ch) &&
       (ch->sock_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)) >= 0;
  break;
 default:
  ok = !open_lease(ch);
 }
 if (ok) return 0;
 ub_key_channel_close(ch);
 return -1;
}

/* This process's incarnation as the writer of a snapshot: the pid and starttime it stamped
 * at its restart; computed again when the snapshot still names another writer. */
static int self_birth32(uint32_t stamped_pid, uint32_t stamped_birth, uint32_t *birth) {
 uint64_t b;
 if (stamped_pid == (uint32_t)getpid() && stamped_birth) { *birth = stamped_birth; return 0; }
 if (ub_bus_proc_birth((uint32_t)getpid(), &b)) return -1;
 *birth = (uint32_t)b;
 return 0;
}

/* A snapshot as the sequence lock sees it: its seq word, then UB_KEY_WORDS u32 words (keys.h: every field a
 * uint32_t, 64 bytes per lane, seq first; CL0 at word 0 of the lease, CL1 at word 16). The lease is the
 * mmap'd 128 bytes (allocated storage, no declared type), so the lock indexes words of the mapping itself;
 * a typed record goes to and from a local word array by memcpy. */
#define UB_KEY_WORDS 15u
#define UB_KEY_LANE_WORDS 16u
_Static_assert(offsetof(struct ub_key_cl0, seq) == 0 && sizeof(struct ub_key_cl0) == 4u * UB_KEY_LANE_WORDS, "cl0 words");
_Static_assert(offsetof(struct ub_key_cl1, seq) == 0 && sizeof(struct ub_key_cl1) == 4u * UB_KEY_LANE_WORDS, "cl1 words");
_Static_assert(offsetof(struct ub_key_lease, cl1) == 4u * UB_KEY_LANE_WORDS, "cl1 lane");
_Static_assert(UB_KEY_READ_TRIES == UB_SEQ_TRIES, "the key lease reader is the sequence lock's bounded reader");
static uint32_t *lane_words(const struct ub_key_channel *ch, unsigned lane) {
 return (uint32_t *)(void *)ch->lease + UB_KEY_LANE_WORDS * lane;
}
/* one lane's publication: the record's fields after seq, as words */
static void lane_publish(const struct ub_key_channel *ch, unsigned lane, const void *record) {
 uint32_t w[UB_KEY_WORDS], *l = lane_words(ch, lane);
 memcpy(w, (const unsigned char *)record + 4, sizeof w);
 ub_seq_write(&l[0], &l[1], w, UB_KEY_WORDS);
}
/* one lane's stable copy into the record (its seq included); -1 busy or never published, the record untouched */
static int lane_read(const struct ub_key_channel *ch, unsigned lane, void *record) {
 uint32_t w[UB_KEY_WORDS], seq, *l = lane_words(ch, lane);
 if (ub_seq_read(&l[0], &l[1], w, UB_KEY_WORDS, &seq)) return -1;
 memcpy((unsigned char *)record + 4, w, sizeof w);
 memcpy(record, &seq, sizeof seq);
 return 0;
}
static void cl0_write(struct ub_key_channel *ch, const struct ub_key_cl0 *s, uint32_t birth) {
 struct ub_key_cl0 img;
 memset(&img, 0, sizeof img);
 img.magic = UB_KEY_CL0_MAGIC; img.version = UB_KEY_VERSION;
 img.writer_pid = (uint32_t)getpid(); img.writer_birth = birth;
 img.lease_gen = s->lease_gen; img.state = s->state; img.modal_kind = s->modal_kind;
 img.button_policy = s->button_policy; img.overlay_until_ms = s->overlay_until_ms;
 img.page_until_ms = s->page_until_ms; img.tail_until_ms = s->tail_until_ms;
 img.build_id = ub_bus_build_id();
 lane_publish(ch, 0, &img);
}
static void cl1_write(struct ub_key_channel *ch, const struct ub_key_cl1 *s, uint32_t birth) {
 struct ub_key_cl1 img;
 memset(&img, 0, sizeof img);
 img.magic = UB_KEY_CL1_MAGIC; img.version = UB_KEY_VERSION;
 img.mgr_pid = (uint32_t)getpid(); img.mgr_birth = birth;
 img.abort_count = s->abort_count; img.target_pid = s->target_pid;
 img.target_birth = s->target_birth; img.target_lease_gen = s->target_lease_gen;
 img.build_id = ub_bus_build_id();
 lane_publish(ch, 1, &img);
}

int ub_key_cl0_publish(struct ub_key_channel *ch, const struct ub_key_cl0 *state) {
 uint32_t birth;
 if (ch->mode != UB_KEY_MODE_DISPSRV || !ch->lease ||
     self_birth32(LD(&ch->lease->cl0.writer_pid), LD(&ch->lease->cl0.writer_birth), &birth)) return -1;
 cl0_write(ch, state, birth);
 return 0;
}
int ub_key_cl0_restart(struct ub_key_channel *ch) {
 struct ub_key_cl0 empty; uint32_t birth;
 if (ch->mode != UB_KEY_MODE_DISPSRV || !ch->lease || self_birth32(0, 0, &birth)) return -1;
 memset(&empty, 0, sizeof empty);
 cl0_write(ch, &empty, birth);
 return 0;
}
int ub_key_cl1_publish(struct ub_key_channel *ch, const struct ub_key_cl1 *state) {
 uint32_t birth;
 if (ch->mode != UB_KEY_MODE_MGR || !ch->lease ||
     self_birth32(LD(&ch->lease->cl1.mgr_pid), LD(&ch->lease->cl1.mgr_birth), &birth)) return -1;
 cl1_write(ch, state, birth);
 return 0;
}
int ub_key_cl1_restart(struct ub_key_channel *ch) {
 struct ub_key_cl1 empty; uint32_t birth;
 if (ch->mode != UB_KEY_MODE_MGR || !ch->lease || self_birth32(0, 0, &birth)) return -1;
 memset(&empty, 0, sizeof empty);
 cl1_write(ch, &empty, birth);
 return 0;
}

/* ub_seq_read: busy (-2, a write met on every try) and never published (-1, seq 0) are both INACTIVE (-1),
 * and then out is untouched. */
int ub_key_cl0_read(const struct ub_key_channel *ch, struct ub_key_cl0 *out) {
 if (!ch->lease || lane_read(ch, 0, out)) return -1;
 if (out->magic != UB_KEY_CL0_MAGIC || out->version != UB_KEY_VERSION) return -1;
 return out->build_id == ub_bus_build_id() ? 0 : -2;
}
int ub_key_cl1_read(const struct ub_key_channel *ch, struct ub_key_cl1 *out) {
 if (!ch->lease || lane_read(ch, 1, out)) return -1;
 if (out->magic != UB_KEY_CL1_MAGIC || out->version != UB_KEY_VERSION) return -1;
 return out->build_id == ub_bus_build_id() ? 0 : -2;
}

int ub_key_send(struct ub_key_channel *ch, const struct ub_key_event *e) {
 struct sockaddr_un a; uint8_t rec[24]; ssize_t n;
 if (ch->mode != UB_KEY_MODE_MGR || ch->sock_fd < 0) return -1;
 memset(&a, 0, sizeof a); a.sun_family = AF_UNIX;
 memcpy(a.sun_path, UB_KEY_SOCK, sizeof UB_KEY_SOCK);
 ub_bus_put32(rec, UB_KEY_EVENT_MAGIC); ub_bus_put32(rec + 4, e->flags); ub_bus_put32(rec + 8, e->key);
 ub_bus_put32(rec + 12, e->lease_gen); ub_bus_put32(rec + 16, e->target_pid); ub_bus_put32(rec + 20, e->target_birth);
 do n = sendto(ch->sock_fd, rec, sizeof rec, MSG_DONTWAIT | MSG_NOSIGNAL, (const struct sockaddr *)&a, sizeof a);
 while (n < 0 && errno == EINTR);
 return n == (ssize_t)sizeof rec ? 0 : -1;
}

/* The last apl_mgr incarnation the receiver authenticated (the channel's thread only). */
static struct { uint32_t pid; uint64_t birth; } mgr_seen;
static int sender_is_mgr(uint32_t pid, uint32_t uid, uint64_t *birth) {
 uint64_t b;
 if (uid != (uint32_t)geteuid()) return 0;
 if (mgr_seen.pid == pid && !ub_bus_proc_birth(pid, &b) && b == mgr_seen.birth) { *birth = b; return 1; }
 if (!(ub_bus_pid_roles(pid, uid, &b) & UB_BUS_ROLE_BIT(UB_BUS_ROLE_MGR))) return 0;
 mgr_seen.pid = pid; mgr_seen.birth = b; *birth = b;
 return 1;
}
int ub_key_recv(struct ub_key_channel *ch, struct ub_key_event *e, struct ub_bus_peer *from) {
 union { struct cmsghdr align; uint8_t bytes[CMSG_SPACE(sizeof(struct ub_bus_ucred))]; } control;
 uint8_t rec[24]; struct iovec io = {rec, sizeof rec}; struct msghdr m;
 struct ub_bus_ucred cred; struct cmsghdr *c; uint64_t birth; ssize_t n;
 if (ch->mode != UB_KEY_MODE_DISPSRV || ch->sock_fd < 0) return -1;
 memset(&m, 0, sizeof m); memset(&control, 0, sizeof control);
 m.msg_iov = &io; m.msg_iovlen = 1; m.msg_control = control.bytes; m.msg_controllen = sizeof control.bytes;
 do n = ub_bus_recvmsg(ch->sock_fd, &m, MSG_DONTWAIT | MSG_TRUNC | MSG_CMSG_CLOEXEC); while (n < 0 && errno == EINTR);
 if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : -1;
 /* A record with more than credentials (a passed descriptor) does not fit the control
  * buffer: MSG_CTRUNC, and the kernel has closed the descriptor instead of installing it. */
 if ((m.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) || n != (ssize_t)sizeof rec) return -1;
 c = CMSG_FIRSTHDR(&m);
 if (!c || c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_CREDENTIALS || c->cmsg_len != CMSG_LEN(sizeof cred)) return -1;
 memcpy(&cred, CMSG_DATA(c), sizeof cred);
 if (ub_bus_get32(rec) != UB_KEY_EVENT_MAGIC || cred.pid <= 0 || !sender_is_mgr((uint32_t)cred.pid, cred.uid, &birth)) return -1;
 e->magic = UB_KEY_EVENT_MAGIC; e->flags = ub_bus_get32(rec + 4); e->key = ub_bus_get32(rec + 8);
 e->lease_gen = ub_bus_get32(rec + 12); e->target_pid = ub_bus_get32(rec + 16); e->target_birth = ub_bus_get32(rec + 20);
 if (from) { from->role = UB_BUS_ROLE_MGR; from->pid = (uint32_t)cred.pid; from->birth = birth; }
 return 1;
}

/* ---- the receiver's checks (platform/bus/key_check.h) ---------------------------------- */
static int writer_self(const struct ub_key_channel *ch, uint32_t *pid, uint32_t *birth) {
 if (ch->mode != UB_KEY_MODE_DISPSRV || !ch->lease) return -1;
 *pid = LD(&ch->lease->cl0.writer_pid); *birth = LD(&ch->lease->cl0.writer_birth);
 return *pid == (uint32_t)getpid() && *birth ? 0 : -1;
}
int ub_key_event_mine(const struct ub_key_channel *ch, const struct ub_key_event *e, uint32_t lease_gen) {
 uint32_t pid, birth;
 return !writer_self(ch, &pid, &birth) && e->target_pid == pid && e->target_birth == birth && e->lease_gen == lease_gen;
}
int ub_key_abort_take(const struct ub_key_channel *ch, uint32_t lease_gen, struct ub_key_abort_seen *seen) {
 struct ub_key_cl1 s; uint32_t pid, birth;
 if (writer_self(ch, &pid, &birth) || ub_key_cl1_read(ch, &s)) return 0;
 if (s.mgr_pid != seen->mgr_pid || s.mgr_birth != seen->mgr_birth) {
  /* another apl_mgr incarnation: its count starts again from its empty snapshot (0) */
  seen->mgr_pid = s.mgr_pid; seen->mgr_birth = s.mgr_birth; seen->count = 0;
 }
 if (s.abort_count == seen->count || s.target_pid != pid || s.target_birth != birth || s.target_lease_gen != lease_gen) return 0;
 seen->count = s.abort_count;
 return 1;
}
