/* The frozen bus headers compiled as payload code: -ffreestanding -nostdlib -fPIC with the payloads'
 * ARM flags (tests/run_tests.py, job bus_headers). Each function makes the compiler generate the
 * inline codec and validators, so their code, not only their declarations, meets the payload rules:
 * no import beyond memcpy/memset/memmove, no integer division helper. Never linked into anything. */
#include "platform/bus/wire.h"
#include "platform/bus/bus.h"
#include "platform/bus/keys.h"
#include "platform/bus/blob.h"

int ub_bus_pic_frame(const uint8_t *buf, size_t n, struct ub_bus_hdr *h) { return ub_bus_frame_decode(buf, n, h); }
void ub_bus_pic_put(uint8_t out[UB_BUS_HDR_BYTES], const struct ub_bus_hdr *h) { ub_bus_hdr_put(out, h); }
int ub_bus_pic_hello(const uint8_t b[16], struct ub_bus_hello *o) { return ub_bus_hello_get(b, o); }
int ub_bus_pic_hello_ack(const uint8_t b[16], struct ub_bus_hello_ack *o) { return ub_bus_hello_ack_get(b, o); }
int ub_bus_pic_atoms(const struct ub_bus_durable_id *d, const struct ub_bus_media_ref *m, const struct ub_bus_blob_ref *b) {
 return ub_bus_durable_valid(d) + ub_bus_durable_none(d) + ub_bus_media_valid(m) + ub_bus_media_none(m) + ub_bus_blob_none(b);
}
int ub_bus_pic_key_live(uint32_t until_ms, uint32_t now_ms) { return ub_key_live(until_ms, now_ms); }
