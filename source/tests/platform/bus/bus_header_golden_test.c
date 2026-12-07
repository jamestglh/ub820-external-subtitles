/* The frozen bus headers (platform/bus/{wire,bus,keys,blob}.h): the golden bytes of a MUTATE frame
 * header (test W1), encode/decode round trip and the length check. The case is the
 * contract's own check (bus-header-proposal/check/golden_header.c); only the result line is the
 * suite's. Built by tests/run_tests.py on the host (sanitizers) and for ARM under qemu-arm. */
#include "platform/bus/wire.h"
#include "platform/bus/bus.h"
#include "platform/bus/keys.h"
#include "platform/bus/blob.h"
#include <string.h>
#include <stdio.h>
int main(void) {
 /* golden: a MUTATE frame header, op 0x0401, seq 41, 4-byte body */
 static const uint8_t want[24] = {0x55,0x42,0x55,0x53, 1,0,3,0, 0x01,0x04, 4,0, 41,0,0,0, 0,0,0,0, 0,0,0,0};
 struct ub_bus_hdr h = {UB_BUS_MAGIC, 1, 0, UB_BUS_K_MUTATE, 0, 0x0401, 4, 41, 0, 0}, g;
 uint8_t b[24];
 char hex[49];
 ub_bus_hdr_put(b, &h);
 ub_bus_hdr_get(b, &g);
 for (int i = 0; i < 24; i++) snprintf(hex + 2 * i, 3, "%02x", b[i]);
 int bad = memcmp(&h, &g, sizeof h) != 0 || memcmp(b, want, 24) != 0 || ub_bus_frame_check(&g, 28) != 0 ||
           ub_bus_frame_check(&g, 27) != UB_BUS_E_PROTO;
 printf("bus_header_golden_test %s: %s\n", bad ? "FAILED" : "passed", hex);
 return bad;
}
