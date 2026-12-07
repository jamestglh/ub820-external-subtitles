/* The frozen bus headers' validators (wire.h, tests W9/W11): frame checks of every
 * kind and answer disposition, an unaligned decode, the HELLO and HELLO_ACK body rules. The cases
 * are the contract's own (bus-header-proposal/check/validator.c); only the result line is the
 * suite's. Built by tests/run_tests.py on the host (sanitizers) and for ARM under qemu-arm. */
#include "platform/bus/wire.h"
#include "platform/bus/bus.h"
#include "platform/bus/keys.h"
#include "platform/bus/blob.h"
#include <string.h>
#include <stdio.h>
static const uint8_t w1[25] = {0, 0x55,0x42,0x55,0x53, 1,0,3,0, 0x01,0x04, 4,0, 41,0,0,0, 0,0,0,0, 0,0,0,0};
static int expect(const struct ub_bus_hdr *h, size_t n, int want, const char *what) {
 int got = ub_bus_frame_check(h, n);
 if (got != want) { printf("FAIL %s: got %d want %d\n", what, got, want); return 1; }
 return 0;
}
int main(void) {
 struct ub_bus_hdr g; uint8_t frame[29]; int bad = 0;
 /* unaligned decode: the header starts at offset 1 */
 memcpy(frame, w1, 25); memset(frame + 25, 0, 4);
 bad |= ub_bus_frame_decode(frame + 1, 28, &g) != 0 || g.seq != 41 || g.op != 0x0401;
 bad |= ub_bus_frame_decode(frame + 1, 23, &g) != UB_BUS_E_PROTO;
 struct ub_bus_hdr q = {UB_BUS_MAGIC,1,0,UB_BUS_K_QUERY_ANSWER,UB_BUS_D_BUSY,1,0,5,0,100};
 bad |= expect(&q, 24, UB_BUS_E_PROTO, "query BUSY without E_BUSY");
 q.result = UB_BUS_E_BUSY; bad |= expect(&q, 24, 0, "query BUSY");
 q.op = 0; bad |= expect(&q, 24, UB_BUS_E_PROTO, "query answer op 0");
 struct ub_bus_hdr m = {UB_BUS_MAGIC,1,0,UB_BUS_K_MUTATE_ANSWER,UB_BUS_D_REFUSED,1,0,5,UB_BUS_E_SEQ,40};
 bad |= expect(&m, 24, 0, "E_SEQ with aux hw");
 m.result = 7; bad |= expect(&m, 24, UB_BUS_E_PROTO, "aux only with E_SEQ");
 struct ub_bus_hdr u = {UB_BUS_MAGIC,1,0,UB_BUS_K_MUTATE_ANSWER,UB_BUS_D_DONE,1,0,5,UB_BUS_E_UNKNOWN,0};
 bad |= expect(&u, 24, 0, "DONE E_UNKNOWN");
 u.body_len = 4; bad |= expect(&u, 28, UB_BUS_E_PROTO, "DONE E_UNKNOWN with body");
 u.body_len = 0; u.op = 0; bad |= expect(&u, 24, UB_BUS_E_PROTO, "mutate answer op 0");
 struct ub_bus_hdr r = {UB_BUS_MAGIC,1,0,UB_BUS_K_REPORT,0,0x0180,0,0,0,0};
 bad |= expect(&r, 24, UB_BUS_E_PROTO, "REPORT without build id");
 r.aux = 0x1a2b3c4d; bad |= expect(&r, 24, 0, "REPORT");
 r.op = 0; bad |= expect(&r, 24, UB_BUS_E_PROTO, "REPORT op 0");
 struct ub_bus_hdr mq = {UB_BUS_MAGIC,1,0,UB_BUS_K_MUTATE,0,0,0,41,0,0};
 bad |= expect(&mq, 24, UB_BUS_E_PROTO, "MUTATE op 0");
 mq.kind = UB_BUS_K_QUERY; bad |= expect(&mq, 24, UB_BUS_E_PROTO, "QUERY op 0");
 mq.op = 1; bad |= expect(&mq, 24, 0, "QUERY");
 /* HELLO body: flags must be 0 */
 uint8_t hb[16] = {3,0,0,0, 0x4d,0x3c,0x2b,0x1a, 0,0, 0,0, 3,0,0,0}; struct ub_bus_hello hello;
 bad |= ub_bus_hello_get(hb, &hello) != 0 || hello.role != 3 || hello.build_id != 0x1a2b3c4du;
 hb[10] = 1; bad |= ub_bus_hello_get(hb, &hello) != UB_BUS_E_PROTO;
 uint8_t ab[16] = {0x4d,0x3c,0x2b,0x1a, 0,0, 1,0, 5,0,0,0, 3,0,0,0}; struct ub_bus_hello_ack ack;
 bad |= ub_bus_hello_ack_get(ab, &ack) != UB_BUS_E_PROTO;            /* NEW with last_seq 5 */
 ab[6] = 2; bad |= ub_bus_hello_ack_get(ab, &ack) != 0 || ack.last_seq != 5;
 printf("bus_header_validator_test %s\n", bad ? "FAILED" : "passed (frame, answer, report, hello and hello-ack rules; unaligned decode)");
 return bad;
}
