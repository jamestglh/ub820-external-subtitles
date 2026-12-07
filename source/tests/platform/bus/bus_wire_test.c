/* The bus wire format (wire.h, frame.h): tests W1-W7, W9, W11 and CL1 of the bus test plan,
 * on the host (ASan, UBSan, alignment) and static for ARM under qemu-arm (job bus_wire_arm),
 * from the same golden bytes. W8 (the key event record) is in bus_keys_test.c, where the
 * record is sent; W10 is bus_payload_arm. */
#include "tests/platform/bus/bus_test.h"
#include "platform/bus/frame.h"
#include "platform/bus/blob.h"
#include "platform/bus/keys.h"
#include "platform/bus/clock/precision_clock.h"

static int hex_eq(const uint8_t *got, size_t n, const char *want) {
 char buf[400]; size_t k = 0;
 for (const char *p = want; *p && k + 2 < sizeof buf; p++) if (*p != ' ') buf[k++] = *p;
 buf[k] = 0;
 if (k != 2 * n) { printf("  length %zu, want %zu\n", n, k / 2); return 0; }
 for (size_t i = 0; i < n; i++) {
  char two[3]; snprintf(two, sizeof two, "%02x", got[i]);
  if (two[0] != buf[2 * i] || two[1] != buf[2 * i + 1]) { printf("  byte %zu: %s, want %c%c\n", i, two, buf[2 * i], buf[2 * i + 1]); return 0; }
 }
 return 1;
}
static void golden(void) {
 uint8_t f[UB_BUS_FRAME_MAX], b[20]; uint16_t n;
 CASE("W1 MUTATE header");
 n = ub_bus_frame_put(f, UB_BUS_K_MUTATE, 0, 0x0401, 41, 0, 0, "abcd", 4);
 CHECK(n == 28 && hex_eq(f, 24, "55425553 01000300 01040400 29000000 00000000 00000000"));
 CASE("W2 HELLO");
 struct ub_bus_hello h = {3, 0x1a2b3c4du, 0, 0, 3};
 ub_bus_hello_put(b, &h);
 n = ub_bus_frame_put(f, UB_BUS_K_HELLO, 0, 0, 0, 0, 0, b, 16);
 CHECK(hex_eq(f, n, "55425553 01000100 00001000 00000000 00000000 00000000 03000000 4d3c2b1a 00000000 03000000"));
 CASE("W3 HELLO_ACK");
 struct ub_bus_hello_ack a = {0x1a2b3c4du, 0, UB_BUS_SESSION_RESUMED, 41, 3};
 ub_bus_hello_ack_put(b, &a);
 n = ub_bus_frame_put(f, UB_BUS_K_HELLO_ACK, UB_BUS_D_DONE, 0, 0, 0, 0, b, 16);
 CHECK(hex_eq(f, n, "55425553 01000201 00001000 00000000 00000000 00000000 4d3c2b1a 00000200 29000000 03000000"));
 CASE("W4 DEFERRED");
 n = ub_bus_frame_put(f, UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DEFERRED, 0x0401, 41, 0, 10000, 0, 0);
 CHECK(hex_eq(f, n, "55425553 01000402 01040000 29000000 00000000 10270000"));
 CASE("W5 BUSY");
 n = ub_bus_frame_put(f, UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_BUSY, 0x0401, 41, UB_BUS_E_BUSY, 100, 0, 0);
 CHECK(hex_eq(f, n, "55425553 01000403 01040000 29000000 f7ffffff 64000000"));
 CASE("W6 EVENT RECEIPT");
 struct ub_bus_receipt r = {41, 1, UB_BUS_O_APPLIED, 0, 0, 0, 0}, back;
 ub_bus_receipt_put(b, &r);
 n = ub_bus_frame_put(f, UB_BUS_K_EVENT, 0, UB_BUS_TOPIC_RECEIPT, 0, 0, 7, b, 20);
 CHECK(hex_eq(f, n, "55425553 01000700 01001400 00000000 00000000 07000000 29000000 01010000 00000000 00000000 00000000"));
 CHECK(ub_bus_receipt_get(b, &back) == 0 && back.seq == 41 && back.family == 1 && back.outcome == 1);
 CASE("W8 magics");
 uint8_t m[4];
 ub_bus_put32(m, UB_KEY_CL0_MAGIC); CHECK(!memcmp(m, "UBK0", 4));
 ub_bus_put32(m, UB_KEY_CL1_MAGIC); CHECK(!memcmp(m, "UBK1", 4));
 ub_bus_put32(m, UB_KEY_EVENT_MAGIC); CHECK(!memcmp(m, "UBKE", 4));
 ub_bus_put32(m, UB_BUS_MAGIC); CHECK(!memcmp(m, "UBUS", 4));
 CASE("page and trace bodies");
 struct ub_bus_page p = {7, 4060, 4060, 0}, pb;
 ub_bus_page_put(b, &p); ub_bus_page_get(b, &pb);
 CHECK(hex_eq(b, 12, "07000000 dc0f0000 dc0f 0000") && !memcmp(&p, &pb, sizeof p));
 struct ub_bus_trace t = {81234, 0x0103, UB_BUS_K_MUTATE, 0, 58, -7, 9, UB_BUS_ROLE_DISPSRV, 0, 1}, tb;
 uint8_t tr[24]; ub_bus_trace_put(tr, &t); ub_bus_trace_get(tr, &tb);
 CHECK(hex_eq(tr, 24, "523d0100 0301 03 00 3a000000 f9ffffff 09000000 03 00 0100") && !memcmp(&t, &tb, sizeof t));
}

static void atoms(void) {
 CASE("W7 atoms");
 struct ub_bus_durable_id d = {5, 9}, none = {0, 0}, half = {5, 0};
 uint8_t b[8]; ub_bus_put32(b, d.domain); ub_bus_put32(b + 4, d.seq);
 CHECK(hex_eq(b, 8, "05000000 09000000"));
 CHECK(ub_bus_durable_valid(&d) && !ub_bus_durable_none(&d));
 CHECK(ub_bus_durable_valid(&none) && ub_bus_durable_none(&none));
 CHECK(!ub_bus_durable_valid(&half));
 struct ub_bus_media_ref mn = {0, 0, 0, 0}, m0 = {0, 0, 3, 0}, mok = {1, 0, 3, 0}, mres = {1, 0, 3, 1};
 CHECK(ub_bus_media_valid(&mn) && ub_bus_media_none(&mn));
 CHECK(!ub_bus_media_valid(&m0));
 CHECK(ub_bus_media_valid(&mok) && !ub_bus_media_none(&mok));
 CASE("W11 reserved fields refused");
 CHECK(!ub_bus_media_valid(&mres));
 struct ub_bus_blob_ref bn, big;
 memset(&bn, 0, sizeof bn); memset(&big, 0, sizeof big); big.size = 65537;
 CHECK(ub_bus_blob_none(&bn) && !ub_bus_blob_none(&big));
 bn.reserved = 1; CHECK(!ub_bus_blob_none(&bn));
 uint8_t r[20]; struct ub_bus_receipt rec = {41, 1, 1, 0, 0, 0, 0}, out;
 ub_bus_receipt_put(r, &rec); r[6] = 1;
 CHECK(ub_bus_receipt_get(r, &out) == UB_BUS_E_PROTO);
 r[6] = 0; r[5] = 7; CHECK(ub_bus_receipt_get(r, &out) == UB_BUS_E_PROTO);
 r[5] = 1; r[4] = 8; CHECK(ub_bus_receipt_get(r, &out) == UB_BUS_E_PROTO);
}

/* W9: every row of the field-rule table accepted, each perturbation refused */
static int fc(uint8_t kind, uint8_t disp, uint16_t op, uint16_t len, uint32_t seq, int32_t result, uint32_t aux) {
 struct ub_bus_hdr h = {UB_BUS_MAGIC, 1, 0, kind, disp, op, len, seq, result, aux};
 return ub_bus_frame_check(&h, UB_BUS_HDR_BYTES + (size_t)len);
}
static void rules(void) {
 const int P = UB_BUS_E_PROTO;
 CASE("W9 rows");
 CHECK(fc(UB_BUS_K_HELLO, 0, 0, 16, 0, 0, 0) == 0);
 CHECK(fc(UB_BUS_K_HELLO_ACK, UB_BUS_D_DONE, 0, 16, 0, 0, 0) == 0);
 CHECK(fc(UB_BUS_K_HELLO_ACK, UB_BUS_D_REFUSED, 0, 0, 0, UB_BUS_E_BUILD, 0) == 0);
 CHECK(fc(UB_BUS_K_MUTATE, 0, 0x0401, 1024, 1, 0, 0) == 0);
 CHECK(fc(UB_BUS_K_QUERY, 0, 0x0401, 256, 1, 0, 0) == 0);
 CHECK(fc(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, 1, 128, 1, 5, 0) == 0);
 CHECK(fc(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, 1, 0, 1, UB_BUS_E_UNKNOWN, 0) == 0);
 CHECK(fc(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DEFERRED, 1, 0, 1, 0, 500) == 0);
 CHECK(fc(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_BUSY, 1, 0, 1, UB_BUS_E_BUSY, 100) == 0);
 CHECK(fc(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_REFUSED, 1, 0, 1, UB_BUS_E_SEQ, 40) == 0);
 CHECK(fc(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_REFUSED, 1, 0, 1, 7, 0) == 0);
 CHECK(fc(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, 1, 4072, 1, 0, 0) == 0);
 CHECK(fc(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, 1, 0, 1, UB_BUS_E_PENDING, 300) == 0);
 CHECK(fc(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, 1, 0, 1, UB_BUS_E_UNKNOWN, 0) == 0);
 CHECK(fc(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, 1, 0, 1, UB_BUS_E_CHANGED, 0) == 0);
 CHECK(fc(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_BUSY, 1, 0, 1, UB_BUS_E_BUSY, 20) == 0);
 CHECK(fc(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_REFUSED, 1, 0, 1, UB_BUS_E_ROLE, 0) == 0);
 CHECK(fc(UB_BUS_K_EVENT, 0, 0x0101, 4072, 0, 0, 9) == 0);
 CHECK(fc(UB_BUS_K_REPORT, 0, 0x0180, 256, 0, 0, 0x1a2b3c4du) == 0);
 CASE("W9 perturbations");
 struct ub_bus_hdr h = {UB_BUS_MAGIC ^ 1u, 1, 0, UB_BUS_K_MUTATE, 0, 1, 0, 1, 0, 0};
 CHECK(ub_bus_frame_check(&h, 24) == P);
 h.magic = UB_BUS_MAGIC; h.major = 2; CHECK(ub_bus_frame_check(&h, 24) == UB_BUS_E_VERSION);
 h.major = 1; h.kind = 0; CHECK(ub_bus_frame_check(&h, 24) == P);
 h.kind = 9; CHECK(ub_bus_frame_check(&h, 24) == P);
 CHECK(fc(UB_BUS_K_MUTATE, UB_BUS_D_DONE, 1, 0, 1, 0, 0) == P);          /* disp on a request */
 h.kind = UB_BUS_K_MUTATE; h.body_len = 4;
 CHECK(ub_bus_frame_check(&h, 27) == P && ub_bus_frame_check(&h, 29) == P && ub_bus_frame_check(&h, 28) == 0);
 CHECK(fc(UB_BUS_K_MUTATE, 0, 1, 1025, 1, 0, 0) == P);
 CHECK(fc(UB_BUS_K_QUERY, 0, 1, 257, 1, 0, 0) == P);
 CHECK(fc(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, 1, 129, 1, 0, 0) == P);
 CHECK(fc(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_BUSY, 1, 0, 1, 0, 100) == P);
 CHECK(fc(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_BUSY, 1, 0, 1, 0, 100) == P);
 CHECK(fc(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, 1, 0, 1, 0, 5) == P);   /* aux on DONE */
 CHECK(fc(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, 1, 0, 1, 0, 5) == P);
 CHECK(fc(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_REFUSED, 1, 0, 1, 7, 5) == P);   /* aux on a non-E_SEQ REFUSED */
 CHECK(fc(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, 1, 0, 1, UB_BUS_E_ROLE, 0) == P);
 CHECK(fc(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, 1, 4, 1, UB_BUS_E_UNKNOWN, 0) == P);
 CHECK(fc(UB_BUS_K_MUTATE, 0, 0, 0, 1, 0, 0) == P);
 CHECK(fc(UB_BUS_K_QUERY, 0, 0, 0, 1, 0, 0) == P);
 CHECK(fc(UB_BUS_K_REPORT, 0, 0, 0, 0, 0, 1) == P);
 CHECK(fc(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DONE, 0, 0, 1, 0, 0) == P);
 CHECK(fc(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, 0, 0, 1, 0, 0) == P);
 CHECK(fc(UB_BUS_K_REPORT, 0, 1, 0, 0, 0, 0) == P);                      /* REPORT aux 0 */
 CHECK(fc(UB_BUS_K_EVENT, 0, 0, 0, 0, 0, 1) == P);                       /* EVENT topic 0 */
 CHECK(fc(UB_BUS_K_HELLO, 0, 0, 15, 0, 0, 0) == P);
 CHECK(fc(UB_BUS_K_MUTATE_ANSWER, UB_BUS_D_DEFERRED, 1, 0, 1, 3, 500) == P);
 CHECK(fc(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_REFUSED, 1, 0, 1, 0, 0) == P);
 CHECK(fc(UB_BUS_K_QUERY_ANSWER, UB_BUS_D_DONE, 1, 4, 1, UB_BUS_E_PENDING, 0) == P);
 h.body_len = 4073; CHECK(ub_bus_frame_check(&h, 4097) == P);
 uint8_t big[4098] = {0};
 CHECK(ub_bus_frame_decode(big, 4097, &h) == P);
 CASE("W9 hello bodies");
 uint8_t hb[16] = {3,0,0,0, 0x4d,0x3c,0x2b,0x1a, 0,0, 0,0, 3,0,0,0}; struct ub_bus_hello hello;
 CHECK(ub_bus_hello_get(hb, &hello) == 0);
 hb[10] = 1; CHECK(ub_bus_hello_get(hb, &hello) == P); hb[10] = 0;
 hb[0] = 0; CHECK(ub_bus_hello_get(hb, &hello) == P); hb[0] = 3;
 memset(hb + 4, 0, 4); CHECK(ub_bus_hello_get(hb, &hello) == P);
 uint8_t ab[16] = {0x4d,0x3c,0x2b,0x1a, 0,0, 1,0, 5,0,0,0, 3,0,0,0}; struct ub_bus_hello_ack ack;
 CHECK(ub_bus_hello_ack_get(ab, &ack) == P);                              /* NEW with last_seq 5 */
 ab[8] = 0; CHECK(ub_bus_hello_ack_get(ab, &ack) == 0);
 ab[6] = 3; CHECK(ub_bus_hello_ack_get(ab, &ack) == P);
}

/* decode(encode(x)) == x for random valid headers, from a fixed seed */
static uint32_t rnd_state = 0x12345678u;
static uint32_t rnd(void) { rnd_state ^= rnd_state << 13; rnd_state ^= rnd_state >> 17; rnd_state ^= rnd_state << 5; return rnd_state; }
static void roundtrip(void) {
 CASE("W9 round trip");
 static uint8_t buf[UB_BUS_FRAME_MAX + 1];
 unsigned bad = 0, n = 10000;
 for (unsigned i = 0; i < n; i++) {
  struct ub_bus_hdr h, g;
  memset(&h, 0, sizeof h);
  h.magic = UB_BUS_MAGIC; h.major = 1;
  switch (rnd() % 6u) {
  case 0: h.kind = UB_BUS_K_MUTATE; h.op = (uint16_t)(rnd() | 1u); h.seq = rnd() | 1u; h.body_len = (uint16_t)(rnd() % 1025u); break;
  case 1: h.kind = UB_BUS_K_QUERY; h.op = (uint16_t)(rnd() | 1u); h.seq = rnd() | 1u; h.body_len = (uint16_t)(rnd() % 257u); break;
  case 2: h.kind = UB_BUS_K_MUTATE_ANSWER; h.op = (uint16_t)(rnd() | 1u); h.seq = rnd() | 1u; h.disp = UB_BUS_D_DEFERRED; h.aux = rnd(); break;
  case 3: h.kind = UB_BUS_K_MUTATE_ANSWER; h.op = (uint16_t)(rnd() | 1u); h.seq = rnd() | 1u; h.disp = UB_BUS_D_DONE;
          h.result = (int32_t)(rnd() & 0x7fffffffu); h.body_len = (uint16_t)(rnd() % 129u); break;
  case 4: h.kind = UB_BUS_K_EVENT; h.op = (uint16_t)(rnd() | 1u); h.aux = rnd(); h.body_len = (uint16_t)(rnd() % 4073u); break;
  default: h.kind = UB_BUS_K_QUERY_ANSWER; h.op = (uint16_t)(rnd() | 1u); h.seq = rnd() | 1u; h.disp = UB_BUS_D_REFUSED;
           h.result = -(int32_t)(rnd() % 12u) - 1; break;
  }
  /* any alignment of the receive buffer */
  uint8_t *p = buf + (rnd() & 1u);
  ub_bus_hdr_put(p, &h);
  if (ub_bus_frame_decode(p, UB_BUS_HDR_BYTES + h.body_len, &g) || memcmp(&h, &g, sizeof h)) bad++;
 }
 CHECK(bad == 0);
}

static void clock_lane(void) {
 CASE("CL1 clock lane records");
 struct ub_pc_request q; struct ub_pc_record r;
 ub_pc_request_pack(&q, 0x1122334455667788ull, 5);
 CHECK(hex_eq((const uint8_t *)&q, sizeof q, "55505131 02000000 1c000000 88776655 44332211 05000000 01000000"));
 ub_pc_pack(&r, 640, 0x0102030405060708ull, 9, 0x1122334455667788ull, 5, 0x00000001000003e8ull, 45000, 1);
 CHECK(hex_eq((const uint8_t *)&r, sizeof r, "55504331 02000000 40000000 80020000 08070605 04030201 09000000 88776655 44332211 05000000 "
                                            "e8030000 01000000 c8af0000 00000000 01000000 00000000"));
}

int main(void) {
 golden();
 atoms();
 rules();
 roundtrip();
 clock_lane();
 return bus_test_end("bus_wire_test", "W1-W7, W9, W11, CL1: golden frames and bodies, magics, atoms and none encodings, the field-rule table "
                     "with every perturbation, 10000 random headers at any alignment, clock lane records");
}
