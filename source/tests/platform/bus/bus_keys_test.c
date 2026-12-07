/* The key channel (platform/bus/keys.c, key_check.h): tests K1-K16 and K18-K21 of the bus
 * test plan, on the host (ASan, UBSan, alignment) and static for ARM under qemu-arm (job
 * bus_keys_arm). K17 (the barriers in the linked payload code) is the job bus_payload_arm's;
 * K-T (two threads) is bus_keys_tsan_test.c. Real processes where the subject is a process:
 * K13 (a sender that is not apl_mgr), K18 (writer exclusivity), K21 (dispsrv restart under a
 * live apl_mgr mapping). */
#include "tests/platform/bus/bus_test.h"
#include "platform/bus/keys.h"
#include "platform/bus/key_check.h"
#include <sys/mman.h>

static void wipe_lease(void) { unlink(UB_KEY_LEASE_FILE); unlink(UB_KEY_SOCK); }
static struct ub_key_lease *raw_map(void) {
 int fd = open(UB_KEY_LEASE_FILE, O_RDWR);
 void *m = fd < 0 ? MAP_FAILED : mmap(0, 128, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
 if (fd >= 0) close(fd);
 return m == MAP_FAILED ? 0 : m;
}
static uint64_t self_birth(void) { uint64_t b = 0; ub_bus_proc_birth((uint32_t)getpid(), &b); return b; }

static void k1_k7(void) {
 struct ub_key_channel d; struct ub_key_cl0 s, r; struct ub_key_lease *raw;
 wipe_lease();
 CASE("K1 fresh restart");
 CHECK(ub_key_channel_open(&d, UB_KEY_MODE_DISPSRV) == 0);
 CHECK(d.lock_fd >= 0 && d.lease_fd >= 0 && d.sock_fd >= 0 && d.lease);
 CHECK(ub_key_cl0_restart(&d) == 0);
 CHECK(d.lease->cl0.seq == 2 && d.lease->cl0.state == 0 && d.lease->cl0.button_policy == 0);
 CHECK(d.lease->cl0.overlay_until_ms == 0 && d.lease->cl0.page_until_ms == 0 && d.lease->cl0.tail_until_ms == 0);
 CHECK(d.lease->cl0.writer_pid == (uint32_t)getpid() && d.lease->cl0.writer_birth == (uint32_t)self_birth());
 CHECK(d.lease->cl0.build_id == ub_bus_build_id() && d.lease->cl0.magic == UB_KEY_CL0_MAGIC && d.lease->cl0.version == 1);
 CASE("K3 publish twice");
 memset(&s, 0, sizeof s); s.lease_gen = 19; s.state = UB_KEY_PAGE; s.button_policy = 9; s.page_until_ms = 777;
 CHECK(ub_key_cl0_publish(&d, &s) == 0 && d.lease->cl0.seq == 4);
 s.lease_gen = 20;
 CHECK(ub_key_cl0_publish(&d, &s) == 0 && d.lease->cl0.seq == 6);
 CASE("K4 read after publish");
 CHECK(ub_key_cl0_read(&d, &r) == 0 && r.lease_gen == 20 && r.state == UB_KEY_PAGE && r.button_policy == 9 &&
       r.page_until_ms == 777 && r.seq == 6 && r.writer_pid == (uint32_t)getpid());
 CASE("K2 odd sequence repaired by restart");
 raw = raw_map();
 CHECK(raw != 0);
 if (raw) {
  raw->cl0.seq = 7; raw->cl0.lease_gen = 55; raw->cl0.writer_pid = 1; raw->cl0.state = 7;
  CHECK(ub_key_cl0_restart(&d) == 0);
  CHECK(raw->cl0.seq == 8 && raw->cl0.lease_gen == 0 && raw->cl0.state == 0 && raw->cl0.writer_pid == (uint32_t)getpid());
  CASE("K5 held odd -> INACTIVE");
  raw->cl0.seq = 9;
  CHECK(ub_key_cl0_read(&d, &r) == -1);
  CASE("K7 sequence wrap: 0 stays never published (platform/os/seqlock.h)");
  raw->cl0.seq = 0xfffffffeu;
  s.lease_gen = 31;
  CHECK(ub_key_cl0_publish(&d, &s) == 0 && raw->cl0.seq == 2);
  CHECK(ub_key_cl0_read(&d, &r) == 0 && r.lease_gen == 31 && r.seq == 2);
  raw->cl0.seq = 0xffffffffu;                 /* a writer that died mid-update at the top */
  s.lease_gen = 32;
  CHECK(ub_key_cl0_publish(&d, &s) == 0 && raw->cl0.seq == 2);
  CHECK(ub_key_cl0_read(&d, &r) == 0 && r.lease_gen == 32 && r.seq == 2);
  CASE("K7b never published -> INACTIVE");
  raw->cl0.seq = 0;
  CHECK(ub_key_cl0_read(&d, &r) == -1);
  CHECK(ub_key_cl0_publish(&d, &s) == 0 && raw->cl0.seq == 2 && ub_key_cl0_read(&d, &r) == 0);
  munmap(raw, 128);
 }
 ub_key_channel_close(&d);
}

static struct ub_key_lease *k6_lease;
static void k6_bump(void) { __atomic_add_fetch(&k6_lease->cl0.seq, 2u, __ATOMIC_RELAXED); }
static void k6(void) {
 struct ub_key_channel d; struct ub_key_cl0 r;
 CASE("K6 moving sequence -> INACTIVE after 3 tries");
 CHECK(ub_key_channel_open(&d, UB_KEY_MODE_DISPSRV) == 0 && ub_key_cl0_restart(&d) == 0);
 k6_lease = d.lease;
 unsigned calls = 0;
 ub_bus_test.key_read_mid = k6_bump;
 uint32_t before = d.lease->cl0.seq;
 CHECK(ub_key_cl0_read(&d, &r) == -1);
 calls = (d.lease->cl0.seq - before) >> 1;
 CHECK(calls == UB_KEY_READ_TRIES);
 ub_bus_test.key_read_mid = 0;
 CHECK(ub_key_cl0_read(&d, &r) == 0);
 ub_key_channel_close(&d);
}

static void k8_k12(void) {
 struct ub_key_channel d, m; struct ub_key_cl0 s0; struct ub_key_cl1 s1; struct ub_key_abort_seen seen;
 struct ub_key_event e, got; struct ub_bus_peer from;
 wipe_lease();
 CHECK(ub_key_channel_open(&d, UB_KEY_MODE_DISPSRV) == 0 && ub_key_cl0_restart(&d) == 0);
 CHECK(ub_key_channel_open(&m, UB_KEY_MODE_MGR) == 0 && ub_key_cl1_restart(&m) == 0);
 memset(&s0, 0, sizeof s0); s0.lease_gen = 18; s0.state = UB_KEY_MODAL;
 CHECK(ub_key_cl0_publish(&d, &s0) == 0);
 uint32_t me = (uint32_t)getpid(), birth = (uint32_t)self_birth();
 memset(&seen, 0, sizeof seen);
 CASE("K8 abort honoured once");
 CHECK(ub_key_abort_take(&d, 18, &seen) == 0);           /* the empty snapshot: nothing */
 memset(&s1, 0, sizeof s1); s1.abort_count = 1; s1.target_pid = me; s1.target_birth = birth; s1.target_lease_gen = 18;
 CHECK(ub_key_cl1_publish(&m, &s1) == 0);
 CHECK(ub_key_abort_take(&d, 18, &seen) == 1);
 CHECK(ub_key_abort_take(&d, 18, &seen) == 0);           /* same count again */
 CASE("K9 another incarnation");
 s1.abort_count = 2; s1.target_pid = me + 1;
 CHECK(ub_key_cl1_publish(&m, &s1) == 0 && ub_key_abort_take(&d, 18, &seen) == 0);
 s1.target_pid = me; s1.target_birth = birth + 1;
 CHECK(ub_key_cl1_publish(&m, &s1) == 0 && ub_key_abort_take(&d, 18, &seen) == 0);
 CASE("K10 older lease_gen");
 s1.target_birth = birth; s1.target_lease_gen = 17;
 CHECK(ub_key_cl1_publish(&m, &s1) == 0 && ub_key_abort_take(&d, 18, &seen) == 0);
 CASE("K11 datagram first, then the timer");
 s1.abort_count = 3; s1.target_lease_gen = 18;
 CHECK(ub_key_cl1_publish(&m, &s1) == 0);
 memset(&e, 0, sizeof e); e.flags = UB_KEY_F_SYSTEM_ABORT; e.lease_gen = 18; e.target_pid = me; e.target_birth = birth;
 CHECK(ub_key_send(&m, &e) == 0);
 CHECK(ub_key_recv(&d, &got, &from) == 1 && (got.flags & UB_KEY_F_SYSTEM_ABORT) && from.role == UB_BUS_ROLE_MGR && from.pid == me);
 CHECK(ub_key_abort_take(&d, 18, &seen) == 1);           /* the wake-up runs the consume path */
 CHECK(ub_key_abort_take(&d, 18, &seen) == 0);           /* the timer finds it honoured */
 CASE("K11 timer first, then the datagram");
 s1.abort_count = 4;
 CHECK(ub_key_cl1_publish(&m, &s1) == 0);
 CHECK(ub_key_abort_take(&d, 18, &seen) == 1);
 CHECK(ub_key_send(&m, &e) == 0 && ub_key_recv(&d, &got, &from) == 1);
 CHECK(ub_key_abort_take(&d, 18, &seen) == 0);
 CASE("K11 a datagram without a CL1 change");
 CHECK(ub_key_send(&m, &e) == 0 && ub_key_recv(&d, &got, &from) == 1 && ub_key_abort_take(&d, 18, &seen) == 0);
 CASE("K11 a new apl_mgr incarnation starts from its empty snapshot");
 seen.mgr_birth ^= 1;  /* as if CL1 had been written by another incarnation */
 CHECK(ub_key_abort_take(&d, 18, &seen) == 1);           /* count 4 differs from that incarnation's 0 */
 CASE("K12 key event with a stale lease_gen or another incarnation");
 memset(&e, 0, sizeof e); e.flags = UB_KEY_F_PRESS | UB_KEY_F_PAGE; e.key = 0x141; e.lease_gen = 18; e.target_pid = me; e.target_birth = birth;
 CHECK(ub_key_send(&m, &e) == 0 && ub_key_recv(&d, &got, &from) == 1);
 CHECK(got.key == 0x141 && got.flags == (UB_KEY_F_PRESS | UB_KEY_F_PAGE) && ub_key_event_mine(&d, &got, 18) == 1);
 CHECK(ub_key_event_mine(&d, &got, 19) == 0);
 got.target_pid = me + 1; CHECK(ub_key_event_mine(&d, &got, 18) == 0);
 got.target_pid = me; got.target_birth = birth ^ 1; CHECK(ub_key_event_mine(&d, &got, 18) == 0);
 CHECK(ub_key_recv(&d, &got, &from) == 0);               /* nothing left */
 CASE("K20 publish of the wrong snapshot is refused");
 CHECK(ub_key_cl1_publish(&d, &s1) == -1 && ub_key_cl0_publish(&m, &s0) == -1);
 CHECK(ub_key_send(&d, &e) == -1);
 ub_key_channel_close(&m);
 ub_key_channel_close(&d);
}

/* K13: a sender whose executable is not apl_mgr (a child, after the stock name moved) */
static int k13_child(void *arg) {
 (void)arg;
 int fd = socket(AF_UNIX, SOCK_DGRAM, 0); struct sockaddr_un a = {.sun_family = AF_UNIX};
 uint8_t rec[24] = {0};
 strcpy(a.sun_path, UB_KEY_SOCK);
 ub_bus_put32(rec, UB_KEY_EVENT_MAGIC);
 return sendto(fd, rec, 24, 0, (struct sockaddr *)&a, sizeof a) == 24 ? 0 : 1;
}
static int send_rights(int fd_to_pass, size_t len) {
 int s = socket(AF_UNIX, SOCK_DGRAM, 0); struct sockaddr_un a = {.sun_family = AF_UNIX};
 uint8_t rec[25] = {0};
 union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } u;
 struct iovec io = {rec, len}; struct msghdr m = {0};
 strcpy(a.sun_path, UB_KEY_SOCK);
 ub_bus_put32(rec, UB_KEY_EVENT_MAGIC);
 m.msg_name = &a; m.msg_namelen = sizeof a; m.msg_iov = &io; m.msg_iovlen = 1;
 if (fd_to_pass >= 0) {
  memset(&u, 0, sizeof u); m.msg_control = u.b; m.msg_controllen = sizeof u.b;
  struct cmsghdr *c = CMSG_FIRSTHDR(&m);
  c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = CMSG_LEN(sizeof(int));
  memcpy(CMSG_DATA(c), &fd_to_pass, sizeof(int));
 }
 ssize_t n = sendmsg(s, &m, 0);
 close(s);
 return n == (ssize_t)len ? 0 : -1;
}
static void k13_k14(void) {
 struct ub_key_channel d; struct ub_key_event got; struct ub_bus_peer from;
 wipe_lease();
 CHECK(ub_key_channel_open(&d, UB_KEY_MODE_DISPSRV) == 0 && ub_key_cl0_restart(&d) == 0);
 CASE("K13 sender not apl_mgr");
 bus_stock_link("apl_mgr", "/proc/self/cwd");             /* any file that is not this binary */
 CHECK(bus_wait(bus_fork(k13_child, 0)) == 0);
 CHECK(ub_key_recv(&d, &got, &from) == -1);
 bus_stock_link("apl_mgr", 0);
 CASE("K14 SCM_RIGHTS and a 25-byte datagram");
 int pipefd[2]; CHECK(pipe(pipefd) == 0);
 int before = bus_fd_count();
 CHECK(send_rights(pipefd[0], 24) == 0);
 CHECK(ub_key_recv(&d, &got, &from) == -1);
 CHECK(bus_fd_count() == before);                         /* the passed descriptor was not installed */
 CHECK(send_rights(-1, 25) == 0);
 CHECK(ub_key_recv(&d, &got, &from) == -1);
 CHECK(ub_key_recv(&d, &got, &from) == 0);
 close(pipefd[0]); close(pipefd[1]);
 ub_key_channel_close(&d);
}

static void k15_k16(void) {
 struct ub_key_channel c; int fd;
 CASE("K15 missing lease");
 wipe_lease();
 CHECK(ub_key_channel_open(&c, UB_KEY_MODE_MGR) == -1 && c.lock_fd == -1 && !c.lease);
 CHECK(ub_key_channel_open(&c, UB_KEY_MODE_RO) == -1);
 CASE("K15 mode 0644");
 fd = open(UB_KEY_LEASE_FILE, O_CREAT | O_RDWR, 0644); CHECK(fd >= 0 && fchmod(fd, 0644) == 0 && ftruncate(fd, 128) == 0); close(fd);
 CHECK(ub_key_channel_open(&c, UB_KEY_MODE_MGR) == -1);
 CHECK(ub_key_channel_open(&c, UB_KEY_MODE_DISPSRV) == -1);
 CASE("K15 127 bytes");
 chmod(UB_KEY_LEASE_FILE, 0600); fd = open(UB_KEY_LEASE_FILE, O_RDWR); CHECK(fd >= 0 && ftruncate(fd, 127) == 0); close(fd);
 CHECK(ub_key_channel_open(&c, UB_KEY_MODE_MGR) == -1);
 CHECK(ub_key_channel_open(&c, UB_KEY_MODE_DISPSRV) == -1);
 CHECK(ub_key_channel_open(&c, UB_KEY_MODE_RO) == -1);
 CASE("K15 a symbolic link at the lease name");
 unlink(UB_KEY_LEASE_FILE); CHECK(symlink("/dev/null", UB_KEY_LEASE_FILE) == 0);
 CHECK(ub_key_channel_open(&c, UB_KEY_MODE_DISPSRV) == -1 && ub_key_channel_open(&c, UB_KEY_MODE_MGR) == -1);
 unlink(UB_KEY_LEASE_FILE);
 CASE("K15 a run directory that is not 0700");
 chmod(UB_BUS_RUN_DIR, 0755);
 CHECK(ub_key_channel_open(&c, UB_KEY_MODE_DISPSRV) == -1);
 chmod(UB_BUS_RUN_DIR, 0700);
 CASE("K16 wrap-safe deadlines");
 CHECK(ub_key_live(10, 0xfffffff0u) == 1);                /* 26 ms ahead across the wrap */
 CHECK(ub_key_live(0xfffffff0u, 10) == 0);                /* 26 ms behind across the wrap */
 CHECK(ub_key_live(3000, 0) == 1 && ub_key_live(3001, 0) == 0 && ub_key_live(0, 0) == 0);
 CHECK(ub_key_live(0x00000bb7u, 0xffffffffu) == 1 && ub_key_live(0x00000bb8u, 0xffffffffu) == 0);
}

static void k19_k20(void) {
 struct ub_key_channel d, d2, ro; struct ub_key_cl0 s, r; struct ub_key_cl1 r1;
 wipe_lease();
 CASE("K20 one DISPSRV channel per process");
 int before = bus_fd_count();
 CHECK(ub_key_channel_open(&d, UB_KEY_MODE_DISPSRV) == 0);
 CHECK(bus_fd_count() == before + 3);                     /* one lock, the lease, keys.sock */
 CHECK(ub_key_channel_open(&d2, UB_KEY_MODE_DISPSRV) == -1 && d2.lock_fd == -1);
 CHECK(bus_fd_count() == before + 3);                     /* the refused open left nothing open */
 CHECK(ub_key_cl0_restart(&d) == 0);
 CASE("K20 publish stamps magic, version, build id and zero reserved");
 memset(&s, 0xa5, sizeof s); s.lease_gen = 7;
 CHECK(ub_key_cl0_publish(&d, &s) == 0);
 CHECK(d.lease->cl0.magic == UB_KEY_CL0_MAGIC && d.lease->cl0.version == UB_KEY_VERSION && d.lease->cl0.build_id == ub_bus_build_id());
 CHECK(d.lease->cl0.reserved[0] == 0 && d.lease->cl0.reserved[1] == 0 && d.lease->cl0.reserved[2] == 0);
 CHECK(d.lease->cl0.writer_pid == (uint32_t)getpid() && d.lease->cl0.lease_gen == 7);
 CASE("K20 RO channel");
 CHECK(ub_key_channel_open(&ro, UB_KEY_MODE_RO) == 0 && ro.lock_fd == -1 && ro.sock_fd == -1 && ro.lease);
 CHECK(ub_key_cl0_publish(&ro, &s) == -1 && ub_key_cl0_restart(&ro) == -1 && ub_key_cl1_restart(&ro) == -1);
 CHECK(ub_key_cl0_read(&ro, &r) == 0 && r.lease_gen == 7);
 CHECK(ub_key_cl1_read(&ro, &r1) == -1);                  /* no apl_mgr yet: magic 0 */
 CASE("K19 another build id");
 ub_bus_test.build_id = ub_bus_build_id() ^ 0x5a5a5a5au;
 CHECK(ub_key_cl0_publish(&d, &s) == 0);
 ub_bus_test.build_id = 0;
 CHECK(ub_key_cl0_read(&ro, &r) == -2 && r.build_id != ub_bus_build_id() && r.lease_gen == 7);
 ub_key_channel_close(&ro);
 ub_key_channel_close(&d);
 CHECK(bus_fd_count() == before);
}

/* K18: a second writer incarnation never writes while the first holds the lock */
static int pipe_a[2], pipe_b[2];
static int k18_holder(void *arg) {
 struct ub_key_channel c; uint32_t mode = *(uint32_t *)arg;
 if (ub_key_channel_open(&c, mode)) return 1;
 if (mode == UB_KEY_MODE_DISPSRV ? ub_key_cl0_restart(&c) : ub_key_cl1_restart(&c)) return 2;
 bus_signal(pipe_a[1]);
 bus_await(pipe_b[0]);    /* killed while waiting */
 return 0;
}
static void k18(uint32_t mode) {
 struct ub_key_channel c; struct ub_key_lease *raw;
 CASE(mode == UB_KEY_MODE_DISPSRV ? "K18 two dispsrv" : "K18 two apl_mgr");
 if (mode == UB_KEY_MODE_DISPSRV) wipe_lease();
 CHECK(pipe(pipe_a) == 0 && pipe(pipe_b) == 0);
 pid_t first = bus_fork(k18_holder, &mode);
 CHECK(bus_await(pipe_a[0]) == 0);
 raw = raw_map();
 CHECK(raw != 0);
 uint32_t seq = mode == UB_KEY_MODE_DISPSRV ? raw->cl0.seq : raw->cl1.seq;
 uint32_t writer = mode == UB_KEY_MODE_DISPSRV ? raw->cl0.writer_pid : raw->cl1.mgr_pid;
 CHECK(writer == (uint32_t)first);
 CHECK(ub_key_channel_open(&c, mode) == -1);
 CHECK((mode == UB_KEY_MODE_DISPSRV ? raw->cl0.seq : raw->cl1.seq) == seq);   /* never written */
 kill(first, SIGKILL);
 CHECK(bus_wait(first) == 128 + SIGKILL);
 CHECK(ub_key_channel_open(&c, mode) == 0);
 CHECK((mode == UB_KEY_MODE_DISPSRV ? ub_key_cl0_restart(&c) : ub_key_cl1_restart(&c)) == 0);
 writer = mode == UB_KEY_MODE_DISPSRV ? raw->cl0.writer_pid : raw->cl1.mgr_pid;
 CHECK(writer == (uint32_t)getpid());
 ub_key_channel_close(&c);
 munmap(raw, 128);
 close(pipe_a[0]); close(pipe_a[1]); close(pipe_b[0]); close(pipe_b[1]);
}

/* K21: dispsrv restarts while apl_mgr keeps its mapping */
static int k21_dispsrv(void *arg) {
 struct ub_key_channel c; struct ub_key_cl0 s = {0};
 s.lease_gen = *(uint32_t *)arg;
 if (ub_key_channel_open(&c, UB_KEY_MODE_DISPSRV) || ub_key_cl0_restart(&c) || ub_key_cl0_publish(&c, &s)) return 1;
 return 0;   /* exit: the kernel releases the lock; the file stays */
}
static int k21_mgr(void *arg) {
 (void)arg;
 struct ub_key_channel c; struct ub_key_cl0 r; struct stat st0, st1; char line[64]; int n;
 if (ub_key_channel_open(&c, UB_KEY_MODE_MGR) || fstat(c.lease_fd, &st0)) return 1;
 bus_signal(pipe_a[1]);
 bus_await(pipe_b[0]);       /* the parent ran the second dispsrv */
 if (ub_key_cl0_read(&c, &r) || stat(UB_KEY_LEASE_FILE, &st1)) return 2;
 n = snprintf(line, sizeof line, "%u %u %d\n", r.writer_pid, r.lease_gen, st0.st_ino == st1.st_ino);
 return write(pipe_a[1], line, (size_t)n) == n ? 0 : 3;
}
static void k21(void) {
 uint32_t gen1 = 5, gen2 = 9; char line[64] = {0}; unsigned wpid = 0, gen = 0; int same = 0;
 CASE("K21 dispsrv restart under a live mapping");
 wipe_lease();
 CHECK(pipe(pipe_a) == 0 && pipe(pipe_b) == 0);
 CHECK(bus_wait(bus_fork(k21_dispsrv, &gen1)) == 0);
 pid_t mgr = bus_fork(k21_mgr, 0);
 CHECK(bus_await(pipe_a[0]) == 0);
 pid_t d2 = bus_fork(k21_dispsrv, &gen2);
 CHECK(bus_wait(d2) == 0);
 bus_signal(pipe_b[1]);
 CHECK(bus_wait(mgr) == 0);
 CHECK(read(pipe_a[0], line, sizeof line - 1) > 0);
 CHECK(sscanf(line, "%u %u %d", &wpid, &gen, &same) == 3);
 CHECK(wpid == (unsigned)d2 && gen == 9 && same == 1);
 close(pipe_a[0]); close(pipe_a[1]); close(pipe_b[0]); close(pipe_b[1]);
}

int main(void) {
 bus_test_setup();
 k1_k7();
 k6();
 k8_k12();
 k13_k14();
 k15_k16();
 k19_k20();
 k18(UB_KEY_MODE_DISPSRV);
 k18(UB_KEY_MODE_MGR);
 k21();
 return bus_test_end("bus_keys_test", "K1-K16, K18-K21: seqlock restart and repair, bounded reader, wrap, one CL1 consume path, "
                     "sender identity, descriptors never installed, strict lease file, build mismatch, one lock per mode, real-process exclusivity and restart");
}
