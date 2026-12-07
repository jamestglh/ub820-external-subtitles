/* The sequenced services' common socket steps: the run directory names, the peer of a
 * connected socket, and one frame in or out. Used by the server, the client and the one-shot
 * report; the key channel and the blob lane do not need it. */
#include "platform/bus/sys.h"

uint32_t ub_bus_peer_roles(int fd, struct ub_bus_peer *peer) {
 struct ub_bus_ucred cred; socklen_t len = sizeof cred;
 memset(peer, 0, sizeof *peer);
 if (ub_bus_getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) || len != sizeof cred || cred.pid <= 0) return 0;
 peer->pid = (uint32_t)cred.pid;
 return ub_bus_pid_roles(peer->pid, cred.uid, &peer->birth);
}
int ub_bus_run_path(char out[108], const char *service, const char *suffix) {
 char *o = ub_bus_cat(out, out + 108, UB_BUS_RUN_DIR "/");
 o = ub_bus_cat(o, out + 108, service);
 o = ub_bus_cat(o, out + 108, suffix);
 return o < out + 107 ? 0 : -1;
}

ssize_t ub_bus_send_frame(int fd, const uint8_t *frame, size_t n) {
 ssize_t r;
#ifdef UB_HOST_TEST
 if (ub_bus_test.send) {
  r = ub_bus_test.send(fd, frame, n);
  if (r != -2) return r == (ssize_t)n ? r : r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
 }
#endif
 do r = send(fd, frame, n, MSG_DONTWAIT | MSG_NOSIGNAL); while (r < 0 && errno == EINTR);
 if (r == (ssize_t)n) return r;
 if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
 return -1;   /* a short send of a record cannot happen on SOCK_SEQPACKET: treat it as an error */
}
ssize_t ub_bus_recv_frame(int fd, uint8_t *buf) {
 ssize_t r;
 do r = recv(fd, buf, UB_BUS_FRAME_MAX, MSG_DONTWAIT | MSG_TRUNC); while (r < 0 && errno == EINTR);
 if (r < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? -1 : -2;
 return r;
}
