/* Frame and core-body encoders shared by the server, the client and engage ctl (internal to
 * platform/bus/). Bytes only through wire.h's byte codec; nothing is ever overlaid on a buffer.
 * The dump writer's state (struct ub_bus_json) is defined here: a bounded window writer that
 * renders a whole JSON text, keeps only the bytes of one page and hashes all of them. */
#ifndef UB_BUS_FRAME_H
#define UB_BUS_FRAME_H
#include <stdint.h>
#include <string.h>
#include "platform/bus/wire.h"
#include "platform/bus/bus.h"

static inline uint16_t ub_bus_frame_put(uint8_t *out, uint8_t kind, uint8_t disp, uint16_t op, uint32_t seq,
                                        int32_t result, uint32_t aux, const void *body, uint16_t len) {
 struct ub_bus_hdr h = {UB_BUS_MAGIC, UB_BUS_MAJOR, UB_BUS_MINOR, kind, disp, op, len, seq, result, aux};
 ub_bus_hdr_put(out, &h);
 if (len && body != out + UB_BUS_HDR_BYTES) memcpy(out + UB_BUS_HDR_BYTES, body, len);
 return (uint16_t)(UB_BUS_HDR_BYTES + len);
}
static inline void ub_bus_receipt_put(uint8_t b[20], const struct ub_bus_receipt *r) {
 ub_bus_put32(b, r->seq); b[4] = r->family; b[5] = r->outcome; ub_bus_put16(b + 6, 0);
 ub_bus_put32(b + 8, (uint32_t)r->result); ub_bus_put32(b + 12, (uint32_t)r->detail); ub_bus_put32(b + 16, (uint32_t)r->value);
}
/* 0 valid (reserved 0, outcome 1..6, family 1..7, seq != 0), UB_BUS_E_PROTO otherwise */
static inline int ub_bus_receipt_get(const uint8_t b[20], struct ub_bus_receipt *r) {
 r->seq = ub_bus_get32(b); r->family = b[4]; r->outcome = b[5]; r->reserved = ub_bus_get16(b + 6);
 r->result = (int32_t)ub_bus_get32(b + 8); r->detail = (int32_t)ub_bus_get32(b + 12); r->value = (int32_t)ub_bus_get32(b + 16);
 return !r->seq || r->reserved || !r->family || r->family > 7u || !r->outcome || r->outcome > UB_BUS_O_ABORTED ? UB_BUS_E_PROTO : 0;
}
static inline void ub_bus_hello_put(uint8_t b[16], const struct ub_bus_hello *o) {
 ub_bus_put32(b, o->role); ub_bus_put32(b + 4, o->build_id); ub_bus_put16(b + 8, o->minor_max);
 ub_bus_put16(b + 10, o->flags); ub_bus_put32(b + 12, o->topics);
}
static inline void ub_bus_hello_ack_put(uint8_t b[16], const struct ub_bus_hello_ack *o) {
 ub_bus_put32(b, o->build_id); ub_bus_put16(b + 4, o->session_minor); ub_bus_put16(b + 6, o->session_state);
 ub_bus_put32(b + 8, o->last_seq); ub_bus_put32(b + 12, o->topics);
}
static inline void ub_bus_page_req_put(uint8_t b[8], uint32_t cursor, uint32_t rev) { ub_bus_put32(b, cursor); ub_bus_put32(b + 4, rev); }
static inline void ub_bus_page_put(uint8_t b[12], const struct ub_bus_page *p) {
 ub_bus_put32(b, p->rev); ub_bus_put32(b + 4, p->next_cursor); ub_bus_put16(b + 8, p->count); ub_bus_put16(b + 10, p->item_bytes);
}
static inline void ub_bus_page_get(const uint8_t b[12], struct ub_bus_page *p) {
 p->rev = ub_bus_get32(b); p->next_cursor = ub_bus_get32(b + 4); p->count = ub_bus_get16(b + 8); p->item_bytes = ub_bus_get16(b + 10);
}
static inline void ub_bus_trace_put(uint8_t b[24], const struct ub_bus_trace *t) {
 ub_bus_put32(b, t->t_ms); ub_bus_put16(b + 4, t->op); b[6] = t->kind; b[7] = t->disp; ub_bus_put32(b + 8, t->seq);
 ub_bus_put32(b + 12, (uint32_t)t->result); ub_bus_put32(b + 16, t->aux); b[20] = t->role; b[21] = t->dir; ub_bus_put16(b + 22, t->session);
}
static inline void ub_bus_trace_get(const uint8_t b[24], struct ub_bus_trace *t) {
 t->t_ms = ub_bus_get32(b); t->op = ub_bus_get16(b + 4); t->kind = b[6]; t->disp = b[7]; t->seq = ub_bus_get32(b + 8);
 t->result = (int32_t)ub_bus_get32(b + 12); t->aux = ub_bus_get32(b + 16); t->role = b[20]; t->dir = b[21]; t->session = ub_bus_get16(b + 22);
}
/* the bytes of a page of DUMP text and the records of a TRACE page */
#define UB_BUS_PAGE_ITEMS_MAX (UB_BUS_BODY_MAX - 12u)   /* 4060 */
#define UB_BUS_TRACE_PER_PAGE 169u                      /* 4060 / 24 */

/* ---- the dump writer ---------------------------------------------------- */
#define UB_BUS_JSON_DEPTH 16u
struct ub_bus_json {
 uint8_t *buf;             /* the window: bytes [start, start + cap) of the text */
 uint32_t start, cap;
 uint32_t pos;             /* bytes rendered so far (the whole text's length at the end) */
 uint32_t hash;            /* FNV-1a 32 of the whole text */
 uint8_t depth, first[UB_BUS_JSON_DEPTH], array[UB_BUS_JSON_DEPTH];
};
void ub_bus_json_init(struct ub_bus_json *j, uint8_t *buf, uint32_t start, uint32_t cap);
void ub_bus_json_raw(struct ub_bus_json *j, const char *s);
/* a member whose value is JSON text already (a server's dump section) */
void ub_bus_json_value(struct ub_bus_json *j, const char *key, const char *json);
#endif
