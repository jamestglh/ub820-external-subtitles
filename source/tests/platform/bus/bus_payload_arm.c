/* W10 of the bus test plan: the bus compiled as payload code and linked dynamically against the
 * player's glibc 2.20, run under qemu-arm with the firmware's own ld-2.20 and libc-2.20 (job
 * bus_payload_arm, both firmware extracts). The driver itself is compiled with the cross
 * headers too, so it binds the calls those headers rename (sendmsg) by their 2.20 names, as
 * the bus does.
 *
 * Sequenced service: a server (ENGAGE) and a client (DISPSRV) in this process complete HELLO,
 * one MUTATE and one EVENT over a real socket, with the peers authenticated by SO_PEERCRED.
 * Key channel: DISPSRV and MGR channels in this process; a credential-bearing datagram is
 * received with the sender's identity; a 25-byte datagram (MSG_TRUNC) and one carrying
 * SCM_RIGHTS (MSG_CTRUNC) are dropped and the passed descriptor is never installed. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "platform/bus/keys.h"
#include "platform/bus/sys.h"

extern ssize_t drv_sendmsg(int, const struct msghdr *, int) __asm__("sendmsg");

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static char stock[256], lock[256], self_exe[64];
static int fd_count(void) {
 DIR *d = opendir("/proc/self/fd"); int n = 0;
 if (!d) return -1;
 while (readdir(d)) n++;
 closedir(d);
 return n;
}
static void link_stock(const char *name) {
 char p[400]; snprintf(p, sizeof p, "%s/%s", stock, name); unlink(p);
 if (symlink(self_exe, p)) printf("FAIL symlink %s\n", p);
}
static int send_raw(int pass_fd, size_t len) {
 int s = socket(AF_UNIX, SOCK_DGRAM, 0); struct sockaddr_un a; uint8_t rec[25];
 union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } u;
 struct iovec io = {rec, len}; struct msghdr m;
 memset(&a, 0, sizeof a); a.sun_family = AF_UNIX; strcpy(a.sun_path, UB_KEY_SOCK);
 memset(rec, 0, sizeof rec); ub_bus_put32(rec, UB_KEY_EVENT_MAGIC);
 memset(&m, 0, sizeof m); m.msg_name = &a; m.msg_namelen = sizeof a; m.msg_iov = &io; m.msg_iovlen = 1;
 if (pass_fd >= 0) {
  memset(&u, 0, sizeof u); m.msg_control = u.b; m.msg_controllen = sizeof u.b;
  struct cmsghdr *c = CMSG_FIRSTHDR(&m);
  c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = CMSG_LEN(sizeof(int));
  memcpy(CMSG_DATA(c), &pass_fd, sizeof(int));
 }
 ssize_t n = drv_sendmsg(s, &m, 0);
 close(s);
 return n == (ssize_t)len ? 0 : -1;
}

static struct ub_bus_server srv;
static struct ub_bus_client cli;
static int link_state, done_seen, events;
static uint16_t render(void *u, uint16_t topic, uint32_t *rev, uint8_t *b, uint16_t cap) { (void)u; (void)topic; (void)cap; *rev = 7; b[0] = 1; return 1; }
/* both endpoints pulled as an owner pulls them */
static void drain(void) {
 struct ub_bus_server_event se; struct ub_bus_client_event ce;
 while (ub_bus_server_next(&srv, &se)) if (se.kind == UB_BUS_SEV_REQUEST) ub_bus_done(se.call, 3, "ok", 2);
 while (ub_bus_client_next(&cli, &ce)) {
  if (ce.kind == UB_BUS_CEV_LINK) link_state = ce.u.link.state;
  else if (ce.kind == UB_BUS_CEV_MUTATION && ce.u.mut.state == UB_BUS_M_DONE && ce.u.mut.result == 3 && ce.u.mut.body_len == 2) done_seen = 1;
  else if (ce.kind == UB_BUS_CEV_EVENT && ce.u.event.topic == 0x0101 && ce.u.event.rev == 7 && ce.u.event.body_len == 1 && ce.u.event.body[0] == 1) events++;
 }
}
static void spin(void) {
 for (int i = 0; i < 64; i++) {
  struct ub_bus_watch w[UB_BUS_WATCH_MAX + 2]; struct pollfd p[UB_BUS_WATCH_MAX + 2];
  drain();
  unsigned n = ub_bus_server_watch(&srv, w, UB_BUS_WATCH_MAX), m = ub_bus_client_watch(&cli, w + n, 2);
  for (unsigned k = 0; k < n + m; k++) { p[k].fd = w[k].fd; p[k].events = w[k].events; p[k].revents = 0; }
  if (poll(p, n + m, 0) <= 0) return;
  for (unsigned k = 0; k < n + m; k++) if (p[k].revents) {
   if (k < n) ub_bus_server_dispatch(&srv, p[k].fd, p[k].revents); else ub_bus_client_dispatch(&cli, p[k].fd, p[k].revents);
  }
 }
}
static void service(void) {
 static const struct ub_bus_op ops[] = {{0x0101, UB_BUS_K_MUTATE, 0, 0, 16, 1u << UB_BUS_ROLE_DISPSRV, 0}};
 static const struct ub_bus_topic topics[] = {{UB_BUS_TOPIC_RECEIPT, 0, 0xffffffffu, 0}, {0x0101, 0, 0xffffffffu, render}};
 struct ub_bus_server_cfg sc; struct ub_bus_client_cfg cc; uint32_t t;
 memset(&sc, 0, sizeof sc); memset(&cc, 0, sizeof cc);
 sc.service = UB_BUS_SVC_ENGAGE; sc.role = UB_BUS_ROLE_ENGAGE; sc.sessions_max = 16; sc.ops = ops; sc.op_count = 1;
 sc.topics = topics; sc.topic_count = 2;
 cc.service = UB_BUS_SVC_ENGAGE; cc.role = UB_BUS_ROLE_DISPSRV; cc.server_role = UB_BUS_ROLE_ENGAGE; cc.topics = 2;
 CHECK(ub_bus_server_open(&srv, &sc) == 0);
 CHECK(ub_bus_client_open(&cli, &cc) == 0);
 spin();
 CHECK(link_state == UB_BUS_LINK_READY && events == 1);
 CHECK(ub_bus_mutate(&cli, 0x0101, "x", 1, 0, 0, &t) == 0);
 spin();
 CHECK(done_seen == 1);
 ub_bus_publish(&srv, 0x0101);
 spin();
 CHECK(events == 2);
 ub_bus_client_close(&cli); ub_bus_server_close(&srv);
}

static void keys(void) {
 struct ub_key_channel d, m; struct ub_key_event e, got; struct ub_bus_peer from; struct ub_key_cl0 s, r;
 CHECK(ub_key_channel_open(&d, UB_KEY_MODE_DISPSRV) == 0);
 CHECK(ub_key_channel_open(&m, UB_KEY_MODE_MGR) == 0);
 CHECK(ub_key_cl0_restart(&d) == 0 && ub_key_cl1_restart(&m) == 0);
 memset(&s, 0, sizeof s); s.lease_gen = 19; s.state = UB_KEY_PAGE;
 CHECK(ub_key_cl0_publish(&d, &s) == 0 && ub_key_cl0_read(&m, &r) == 0 && r.lease_gen == 19 && r.writer_pid == (uint32_t)getpid());
 memset(&e, 0, sizeof e); e.flags = UB_KEY_F_PRESS; e.key = 0x141; e.lease_gen = 19; e.target_pid = r.writer_pid; e.target_birth = r.writer_birth;
 CHECK(ub_key_send(&m, &e) == 0);
 CHECK(ub_key_recv(&d, &got, &from) == 1 && got.key == 0x141 && from.role == UB_BUS_ROLE_MGR && from.pid == (uint32_t)getpid());
 int p[2]; CHECK(pipe(p) == 0);
 int before = fd_count();
 CHECK(send_raw(p[0], 24) == 0 && ub_key_recv(&d, &got, &from) == -1);
 CHECK(fd_count() == before);
 CHECK(send_raw(-1, 25) == 0 && ub_key_recv(&d, &got, &from) == -1);
 CHECK(ub_key_recv(&d, &got, &from) == 0);
 close(p[0]); close(p[1]);
 ub_key_channel_close(&m); ub_key_channel_close(&d);
}

int main(int argc, char **argv) {
 if (argc < 2) { printf("usage: bus_payload_arm <work dir>\n"); return 2; }
 const char *w = argv[1];
 snprintf(self_exe, sizeof self_exe, "/proc/%d/exe", (int)getpid());
 snprintf(stock, sizeof stock, "%s/stock", w); snprintf(lock, sizeof lock, "%s/engage.lock", w);
 mkdir(stock, 0700);
 link_stock("apl_meda_bdplay"); link_stock("apl_dispsrv"); link_stock("apl_setting"); link_stock("apl_mgr");
 FILE *f = fopen(lock, "w"); if (f) { fprintf(f, "%d\n", (int)getpid()); fclose(f); }
 int lfd = open(lock, O_RDWR); if (lfd < 0 || flock(lfd, LOCK_EX)) printf("FAIL engage lock\n");   /* held, as engage holds it */
 ub_bus_stock_dir = stock; ub_bus_engage_lock = lock;
 service();
 keys();
 printf("bus_payload_arm driver %s (HELLO, MUTATE, EVENT over engage.sock; key channel under glibc 2.20: credentials, MSG_TRUNC, MSG_CTRUNC, no descriptor installed)\n",
        failures ? "FAILED" : "passed");
 return failures != 0;
}
