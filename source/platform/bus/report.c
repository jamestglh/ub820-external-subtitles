/* The one-shot report (bus.h): apl_mgr's power report to engage. Connect, authenticate the
 * server, send one REPORT whose header aux carries this build's id, close. It never waits:
 * a full backlog or socket (EAGAIN) means "not delivered", and the sender's owner relies on
 * its producer's replay; there is no answer and no session. */
#include "platform/bus/sys.h"
#include "platform/bus/frame.h"

int ub_bus_report(const char *service, uint32_t role, uint32_t server_role, uint16_t op, const void *body, uint16_t len) {
 struct sockaddr_un a; struct ub_bus_peer peer;
 uint8_t frame[UB_BUS_HDR_BYTES + UB_BUS_REPORT_BODY_MAX];
 int fd, ok;
 (void)role;   /* the server derives the sender's role from its executable */
 if (!service || !op || len > UB_BUS_REPORT_BODY_MAX || !server_role || server_role > UB_BUS_ROLE_CTL) return -1;
 memset(&a, 0, sizeof a); a.sun_family = AF_UNIX;
 if (ub_bus_run_path(a.sun_path, service, ".sock")) return -1;
 fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
 if (fd < 0) return -1;
 ok = !connect(fd, (const struct sockaddr *)&a, sizeof a) &&
      (ub_bus_peer_roles(fd, &peer) & UB_BUS_ROLE_BIT(server_role)) &&
      ub_bus_send_frame(fd, frame, ub_bus_frame_put(frame, UB_BUS_K_REPORT, 0, op, 0, 0, ub_bus_build_id(), body, len)) > 0;
 close(fd);
 return ok ? 0 : -1;
}
