/* The bus wire format, version 1.0 (frozen with this contract).
 *
 * Every frame is one AF_UNIX SOCK_SEQPACKET record: a 24-byte header and a
 * body of exactly body_len bytes. All integers are little-endian and are read
 * and written byte by byte (ub_bus_get32/ub_bus_put32), never by casting a
 * pointer into the receive buffer, so alignment and host byte order never
 * matter. The structs below document the layouts and give the decoded form;
 * their offsets are asserted, but no struct is ever overlaid on received bytes.
 *
 * Pure: no syscalls, no allocation, no division. Used by engage, the payloads
 * (-nostdlib PIC), the host tests and the ARM parser test alike.
 */
#ifndef UB_BUS_WIRE_H
#define UB_BUS_WIRE_H
#include <stddef.h>
#include <stdint.h>

/* ---- frame --------------------------------------------------------------- */
#define UB_BUS_MAGIC          0x53554255u  /* bytes on the wire: 55 42 55 53 "UBUS" */
#define UB_BUS_MAJOR          1u
#define UB_BUS_MINOR          0u
#define UB_BUS_FRAME_MAX      4096u
#define UB_BUS_HDR_BYTES      24u
#define UB_BUS_BODY_MAX       (UB_BUS_FRAME_MAX - UB_BUS_HDR_BYTES)   /* 4072 */
/* Per-kind body limits (refused before dispatch when exceeded). */
#define UB_BUS_MUTATE_BODY_MAX   1024u     /* a mutation request */
#define UB_BUS_MUTATE_ANSWER_MAX 128u      /* a mutation answer: kept for replay */
#define UB_BUS_QUERY_BODY_MAX    256u      /* a query request */
#define UB_BUS_REPORT_BODY_MAX   256u      /* a one-shot report */

enum ub_bus_kind {
 UB_BUS_K_HELLO         = 1,  /* client -> server, first frame of a connection */
 UB_BUS_K_HELLO_ACK     = 2,  /* server -> client */
 UB_BUS_K_MUTATE        = 3,  /* client -> server, seq = session mutation number */
 UB_BUS_K_MUTATE_ANSWER = 4,  /* server -> client, seq echoed, disp = admission */
 UB_BUS_K_QUERY         = 5,  /* client -> server, seq = query id (own space) */
 UB_BUS_K_QUERY_ANSWER  = 6,  /* server -> client, seq echoed */
 UB_BUS_K_EVENT         = 7,  /* server -> client, op = topic, aux = revision */
 UB_BUS_K_REPORT        = 8   /* one-shot client -> server, no answer, no session */
};
/* Disposition, in answers only (0 in every other kind). */
enum ub_bus_disp {
 UB_BUS_D_NONE     = 0,
 UB_BUS_D_DONE     = 1,  /* admitted and complete (mutation) / answered (query, hello) */
 UB_BUS_D_DEFERRED = 2,  /* admitted, completes later: one terminal receipt; aux = deadline ms */
 UB_BUS_D_BUSY     = 3,  /* not admitted, no effect, seq not consumed; aux = retry hint ms.
                          * From the op owner, or from the bus when the op's family still
                          * has a pending op or no free receipt entry */
 UB_BUS_D_REFUSED  = 4   /* evaluated and refused before any effect; seq consumed */
};
/* result: >= 0 is defined by the op's owner (0 = OK); < 0 is the bus's own. */
enum ub_bus_err {
 UB_BUS_OK          = 0,
 UB_BUS_E_PROTO     = -1,   /* malformed frame; the connection is closed */
 UB_BUS_E_VERSION   = -2,   /* major mismatch / minor above the session's */
 UB_BUS_E_BUILD     = -3,   /* the peer comes from another Helper build */
 UB_BUS_E_ROLE      = -4,   /* identity, claimed role, op or topic not permitted */
 UB_BUS_E_OP        = -5,   /* unknown op for this server */
 UB_BUS_E_LENGTH    = -6,   /* body length outside the op's bounds */
 UB_BUS_E_SEQ       = -7,   /* mutation seq is not hw+1 nor a byte-identical retry of hw; aux = hw */
 UB_BUS_E_CAPACITY  = -8,   /* session table / outstanding-query limit full */
 UB_BUS_E_BUSY      = -9,   /* with UB_BUS_D_BUSY */
 UB_BUS_E_PENDING   = -10,  /* RECEIPT_GET: the op still runs; aux = remaining ms */
 UB_BUS_E_UNKNOWN   = -11,  /* RECEIPT_GET: no such op here; MUTATE_ANSWER DONE: admitted, outcome unknown */
 UB_BUS_E_CHANGED   = -12   /* paged query: the state revision moved; restart at 0 */
};

/* Decoded header. Wire layout (all LE):
 *   +0  u32 magic   +4 u8 major  +5 u8 minor  +6 u8 kind  +7 u8 disp
 *   +8  u16 op      +10 u16 body_len
 *   +12 u32 seq     +16 i32 result            +20 u32 aux                    */
struct ub_bus_hdr {
 uint32_t magic;
 uint8_t  major, minor, kind, disp;
 uint16_t op, body_len;
 uint32_t seq;
 int32_t  result;
 uint32_t aux;
};
_Static_assert(sizeof(struct ub_bus_hdr) == UB_BUS_HDR_BYTES, "bus header 24 B");
_Static_assert(offsetof(struct ub_bus_hdr, major) == 4 && offsetof(struct ub_bus_hdr, kind) == 6, "bus header");
_Static_assert(offsetof(struct ub_bus_hdr, op) == 8 && offsetof(struct ub_bus_hdr, body_len) == 10, "bus header");
_Static_assert(offsetof(struct ub_bus_hdr, seq) == 12 && offsetof(struct ub_bus_hdr, result) == 16, "bus header");
_Static_assert(offsetof(struct ub_bus_hdr, aux) == 20, "bus header");

/* ---- op and topic numbers -------------------------------------------------
 * u16, high byte = family of the owning contract. Values inside a family are
 * assigned when that contract freezes; this header reserves the ranges only. */
#define UB_BUS_OPS_CORE      0x0000u  /* the bus itself */
#define UB_BUS_OPS_SYSTEM    0x0100u  /* engage: settings, region, remote, power, cpu, log, ssh */
#define UB_BUS_OPS_STORE     0x0200u  /* engage: durable commits and store queries */
#define UB_BUS_OPS_STYLE     0x0300u  /* engage: style look, Your style, Classic pair, fonts */
#define UB_BUS_OPS_SUBTITLE  0x0400u  /* bdplay controller: picker, display, live edit, encoding, preview */
/* 0x05xx (external audio) and 0x06xx (the apl_bdv subtitle plane) are reserved and refused in v1. */
#define UB_BUS_OP_RECEIPT_GET 0x0001u /* QUERY  body: u32 seq; answer DONE: receipt | E_PENDING(aux) | E_UNKNOWN */
#define UB_BUS_OP_DUMP        0x0002u /* QUERY  paged JSON text of this server (engage ctl dump) */
#define UB_BUS_OP_TRACE       0x0003u /* QUERY  paged ub_bus_trace records (engage ctl trace) */
#define UB_BUS_TOPIC_RECEIPT  0x0001u /* EVENT  body: ub_bus_receipt; one pending per (session, family) */

/* ---- core bodies --------------------------------------------------------- */
/* HELLO (16 B): +0 u32 role  +4 u32 build_id  +8 u16 minor_max  +10 u16 flags(0)  +12 u32 topics */
struct ub_bus_hello { uint32_t role, build_id; uint16_t minor_max, flags; uint32_t topics; };
_Static_assert(sizeof(struct ub_bus_hello) == 16 && offsetof(struct ub_bus_hello, topics) == 12, "hello");
/* HELLO_ACK (16 B): +0 u32 build_id  +4 u16 session_minor  +6 u16 session_state
 *                   +8 u32 last_seq (hw: last admitted mutation)  +12 u32 topics granted */
enum { UB_BUS_SESSION_NEW = 1, UB_BUS_SESSION_RESUMED = 2 };
struct ub_bus_hello_ack { uint32_t build_id; uint16_t session_minor, session_state; uint32_t last_seq, topics; };
_Static_assert(sizeof(struct ub_bus_hello_ack) == 16 && offsetof(struct ub_bus_hello_ack, last_seq) == 8, "hello ack");

/* Terminal receipt of a deferred mutation (20 B):
 *   +0 u32 seq  +4 u8 family  +5 u8 outcome  +6 u16 reserved(0)
 *   +8 i32 result  +12 i32 detail  +16 i32 value          (result/detail/value: the op owner's) */
enum ub_bus_receipt_outcome {
 UB_BUS_O_NONE      = 0,
 UB_BUS_O_APPLIED   = 1,  /* done as asked */
 UB_BUS_O_REFUSED   = 2,  /* not done; nothing changed (result says why) */
 UB_BUS_O_STALE     = 3,  /* cancelled by the owner before any effect, in favour of a newer op */
 UB_BUS_O_PREEMPTED = 4,  /* settled by another op through the owner's explicit pre-emption table */
 UB_BUS_O_EXPIRED   = 5,  /* the server's own deadline for it passed */
 UB_BUS_O_ABORTED   = 6   /* ended by the server's lifecycle (session end, Close, SessionEnd) */
};
struct ub_bus_receipt { uint32_t seq; uint8_t family, outcome; uint16_t reserved; int32_t result, detail, value; };
_Static_assert(sizeof(struct ub_bus_receipt) == 20 && offsetof(struct ub_bus_receipt, result) == 8, "receipt");

/* Paged queries. Request prefix (8 B): +0 u32 cursor (0 = first page)  +4 u32 rev (0 on the first page)
 * Answer prefix (12 B): +0 u32 rev  +4 u32 next_cursor (0 = last page)  +8 u16 count  +10 u16 item_bytes
 * (item_bytes 0 = text bytes). A page asked with rev != the current revision is E_CHANGED. */
struct ub_bus_page_req { uint32_t cursor, rev; };
struct ub_bus_page { uint32_t rev, next_cursor; uint16_t count, item_bytes; };
_Static_assert(sizeof(struct ub_bus_page_req) == 8 && sizeof(struct ub_bus_page) == 12, "page");

/* One bus trace record (24 B), the items of UB_BUS_OP_TRACE pages:
 *   +0 u32 t_ms (CLOCK_MONOTONIC, low 32 bits)  +4 u16 op  +6 u8 kind  +7 u8 disp
 *   +8 u32 seq  +12 i32 result  +16 u32 aux  +20 u8 role  +21 u8 dir (0 in, 1 out)  +22 u16 session */
struct ub_bus_trace { uint32_t t_ms; uint16_t op; uint8_t kind, disp; uint32_t seq; int32_t result;
 uint32_t aux; uint8_t role, dir; uint16_t session; };
_Static_assert(sizeof(struct ub_bus_trace) == 24 && offsetof(struct ub_bus_trace, role) == 20, "trace");

/* ---- shared atoms for op bodies (owners embed them at 4-byte offsets) ---- */
/* Durable commit id (8 B): +0 u32 domain  +4 u32 seq. The producer is never on the
 * wire: it is the authenticated incarnation of the session that carries the id, so a
 * forwarded id cannot be expressed. None = {0, 0}; otherwise both are nonzero. */
struct ub_bus_durable_id { uint32_t domain, seq; };
_Static_assert(sizeof(struct ub_bus_durable_id) == 8, "durable id");
/* Stick attachment the sender saw (16 B): +0 u32 store_boot_lo  +4 u32 store_boot_hi
 * +8 u32 media_gen  +12 u32 reserved(0). None = all zero; otherwise boot != 0 and gen != 0. */
struct ub_bus_media_ref { uint32_t store_boot_lo, store_boot_hi, media_gen, reserved; };
_Static_assert(sizeof(struct ub_bus_media_ref) == 16, "media ref");
/* Immutable content-addressed document in UB_BUS_BLOB_DIR (40 B):
 * +0 u8 sha256[32]  +32 u32 size  +36 u32 reserved(0). None = size 0 and sha all zero. */
struct ub_bus_blob_ref { uint8_t sha256[32]; uint32_t size, reserved; };
_Static_assert(sizeof(struct ub_bus_blob_ref) == 40 && offsetof(struct ub_bus_blob_ref, size) == 32, "blob ref");

/* ---- byte codec ---------------------------------------------------------- */
static inline uint16_t ub_bus_get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t ub_bus_get32(const uint8_t *p) {
 return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void ub_bus_put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void ub_bus_put32(uint8_t *p, uint32_t v) {
 p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static inline void ub_bus_hdr_put(uint8_t out[UB_BUS_HDR_BYTES], const struct ub_bus_hdr *h) {
 ub_bus_put32(out, h->magic); out[4] = h->major; out[5] = h->minor; out[6] = h->kind; out[7] = h->disp;
 ub_bus_put16(out + 8, h->op); ub_bus_put16(out + 10, h->body_len);
 ub_bus_put32(out + 12, h->seq); ub_bus_put32(out + 16, (uint32_t)h->result); ub_bus_put32(out + 20, h->aux);
}
static inline void ub_bus_hdr_get(const uint8_t in[UB_BUS_HDR_BYTES], struct ub_bus_hdr *h) {
 h->magic = ub_bus_get32(in); h->major = in[4]; h->minor = in[5]; h->kind = in[6]; h->disp = in[7];
 h->op = ub_bus_get16(in + 8); h->body_len = ub_bus_get16(in + 10);
 h->seq = ub_bus_get32(in + 12); h->result = (int32_t)ub_bus_get32(in + 16); h->aux = ub_bus_get32(in + 20);
}
/* The structural check of a whole record of `bytes` bytes, before the body is
 * looked at (session rules: minor, op table, seq, role come after it).
 * 0 valid, UB_BUS_E_PROTO or UB_BUS_E_VERSION otherwise. Exact field rules:
 *   MUTATE, QUERY, REPORT and both answers: op != 0 (an answer echoes its request's op;
 *                           a client treats an op other than its ticket's as E_PROTO)
 *   MUTATE_ANSWER DONE      result >= 0 (owner), aux 0, body <= 128; or UB_BUS_E_UNKNOWN
 *                           (admitted, outcome unknown), aux 0, no body
 *                 DEFERRED  result 0, aux = deadline ms, no body
 *                 BUSY      result UB_BUS_E_BUSY, aux = retry hint ms, no body
 *                 REFUSED   result != 0; aux = the server's hw for UB_BUS_E_SEQ, else 0; no body
 *   QUERY_ANSWER  DONE      result >= 0 with any body; or UB_BUS_E_PENDING (aux = remaining
 *                           ms), UB_BUS_E_UNKNOWN or UB_BUS_E_CHANGED (aux 0) without body
 *                 BUSY      result UB_BUS_E_BUSY, aux = retry hint ms, no body
 *                 REFUSED   result != 0, aux 0, no body
 *   REPORT        aux = the sender's build id (nonzero); seq 0
 *   EVENT         aux = the topic revision; op = topic != 0                         */
static inline int ub_bus_frame_check(const struct ub_bus_hdr *h, size_t bytes) {
 if (bytes < UB_BUS_HDR_BYTES || bytes > UB_BUS_FRAME_MAX || h->magic != UB_BUS_MAGIC) return UB_BUS_E_PROTO;
 if (h->major != UB_BUS_MAJOR) return UB_BUS_E_VERSION;
 if (h->kind < UB_BUS_K_HELLO || h->kind > UB_BUS_K_REPORT) return UB_BUS_E_PROTO;
 if ((size_t)h->body_len != bytes - UB_BUS_HDR_BYTES) return UB_BUS_E_PROTO;
 switch (h->kind) {
 case UB_BUS_K_HELLO:
  return h->disp || h->op || h->seq || h->result || h->aux || h->body_len != 16 ? UB_BUS_E_PROTO : 0;
 case UB_BUS_K_HELLO_ACK:
  if (h->op || h->seq || h->aux) return UB_BUS_E_PROTO;
  return (h->disp == UB_BUS_D_DONE && !h->result && h->body_len == 16) ||
         (h->disp == UB_BUS_D_REFUSED && h->result < 0 && !h->body_len) ? 0 : UB_BUS_E_PROTO;
 case UB_BUS_K_MUTATE:
  return !h->op || h->disp || !h->seq || h->result || h->aux || h->body_len > UB_BUS_MUTATE_BODY_MAX ? UB_BUS_E_PROTO : 0;
 case UB_BUS_K_QUERY:
  return !h->op || h->disp || !h->seq || h->result || h->aux || h->body_len > UB_BUS_QUERY_BODY_MAX ? UB_BUS_E_PROTO : 0;
 case UB_BUS_K_REPORT:
  return !h->op || h->disp || h->seq || h->result || !h->aux || h->body_len > UB_BUS_REPORT_BODY_MAX ? UB_BUS_E_PROTO : 0;
 case UB_BUS_K_MUTATE_ANSWER:
  if (!h->op || !h->seq) return UB_BUS_E_PROTO;
  switch (h->disp) {
  case UB_BUS_D_DONE:
   if (h->result == UB_BUS_E_UNKNOWN) return !h->aux && !h->body_len ? 0 : UB_BUS_E_PROTO;
   return h->result >= 0 && !h->aux && h->body_len <= UB_BUS_MUTATE_ANSWER_MAX ? 0 : UB_BUS_E_PROTO;
  case UB_BUS_D_DEFERRED: return !h->result && !h->body_len ? 0 : UB_BUS_E_PROTO;
  case UB_BUS_D_BUSY: return h->result == UB_BUS_E_BUSY && !h->body_len ? 0 : UB_BUS_E_PROTO;
  case UB_BUS_D_REFUSED:
   return h->result && !h->body_len && (h->result == UB_BUS_E_SEQ || !h->aux) ? 0 : UB_BUS_E_PROTO;
  }
  return UB_BUS_E_PROTO;
 case UB_BUS_K_QUERY_ANSWER:
  if (!h->op || !h->seq) return UB_BUS_E_PROTO;
  switch (h->disp) {
  case UB_BUS_D_DONE:
   if (h->result >= 0) return h->aux ? UB_BUS_E_PROTO : 0;
   if (h->body_len) return UB_BUS_E_PROTO;
   if (h->result == UB_BUS_E_PENDING) return 0;
   return (h->result == UB_BUS_E_UNKNOWN || h->result == UB_BUS_E_CHANGED) && !h->aux ? 0 : UB_BUS_E_PROTO;
  case UB_BUS_D_BUSY: return h->result == UB_BUS_E_BUSY && !h->body_len ? 0 : UB_BUS_E_PROTO;
  case UB_BUS_D_REFUSED: return h->result && !h->aux && !h->body_len ? 0 : UB_BUS_E_PROTO;
  }
  return UB_BUS_E_PROTO;
 case UB_BUS_K_EVENT:
  return h->disp || h->seq || h->result || !h->op ? UB_BUS_E_PROTO : 0;
 }
 return UB_BUS_E_PROTO;
}
/* The one entry point for received bytes: bounds first, then decode, then check.
 * Works on any buffer alignment (byte-wise reads only). */
static inline int ub_bus_frame_decode(const uint8_t *buf, size_t bytes, struct ub_bus_hdr *h) {
 if (bytes < UB_BUS_HDR_BYTES || bytes > UB_BUS_FRAME_MAX) return UB_BUS_E_PROTO;
 ub_bus_hdr_get(buf, h);
 return ub_bus_frame_check(h, bytes);
}
/* HELLO / HELLO_ACK bodies, decoded and checked (flags 0; role, build id nonzero;
 * a NEW session has last_seq 0). 0 valid, UB_BUS_E_PROTO otherwise. */
static inline int ub_bus_hello_get(const uint8_t b[16], struct ub_bus_hello *o) {
 o->role = ub_bus_get32(b); o->build_id = ub_bus_get32(b + 4);
 o->minor_max = ub_bus_get16(b + 8); o->flags = ub_bus_get16(b + 10); o->topics = ub_bus_get32(b + 12);
 return o->flags || !o->role || !o->build_id ? UB_BUS_E_PROTO : 0;
}
static inline int ub_bus_hello_ack_get(const uint8_t b[16], struct ub_bus_hello_ack *o) {
 o->build_id = ub_bus_get32(b); o->session_minor = ub_bus_get16(b + 4); o->session_state = ub_bus_get16(b + 6);
 o->last_seq = ub_bus_get32(b + 8); o->topics = ub_bus_get32(b + 12);
 return !o->build_id || (o->session_state != UB_BUS_SESSION_NEW && o->session_state != UB_BUS_SESSION_RESUMED) ||
        (o->session_state == UB_BUS_SESSION_NEW && o->last_seq) ? UB_BUS_E_PROTO : 0;
}
/* None encodings. */
static inline int ub_bus_durable_valid(const struct ub_bus_durable_id *d) { return (d->domain == 0) == (d->seq == 0); }
static inline int ub_bus_durable_none(const struct ub_bus_durable_id *d) { return !d->domain && !d->seq; }
static inline int ub_bus_media_valid(const struct ub_bus_media_ref *m) {
 return !m->reserved && ((!m->store_boot_lo && !m->store_boot_hi && !m->media_gen) ||
                         ((m->store_boot_lo || m->store_boot_hi) && m->media_gen));
}
static inline int ub_bus_media_none(const struct ub_bus_media_ref *m) {
 return !m->store_boot_lo && !m->store_boot_hi && !m->media_gen && !m->reserved;
}
#endif
