/* STORE family (0x02xx) bodies on engage.sock.
 *
 * Byte layouts are little-endian and read/written byte by byte with wire.h's
 * ub_bus_get/put helpers; the structs are the decoded forms and their offsets
 * are asserted. Domain delta and lookup payloads are declared by the domain's
 * feature (features/subtitles/model/ for SUBMEM and ENCODINGS), never here.
 * The op and topic numbers below are registered in platform/bus/ops.h;
 * families come from the registry.
 */
#ifndef UB_STORE_WIRE_H
#define UB_STORE_WIRE_H
#include <stddef.h>
#include <stdint.h>
#include "platform/bus/wire.h"

/* ---- store domains (also the durable-id domain numbers) ------------------ */
enum ub_store_domain_id {
 UB_STORE_D_NONE        = 0,
 UB_STORE_D_CONFIG      = 1,  /* ub820_menu.cfg: absolute value per (section, key); producer engage */
 UB_STORE_D_SUBMEM      = 2,  /* ub820_subtitles.cfg: per (disc, field) and last folder; producer bdplay */
 UB_STORE_D_ENCODINGS   = 3,  /* ub820_encodings.cfg: absolute choice per file key; producer bdplay */
 UB_STORE_D_STYLE_LOOK  = 4,  /* subtitle_style.cfg: whole document; producer engage (style owner) */
 UB_STORE_D_STYLE_YOURS = 5,  /* subtitle_style.yours.cfg: whole document; producer engage */
 UB_STORE_D_MAX         = 8   /* table size; ids 6, 7 unassigned */
};

/* ---- ops and topic (registered in ops.h) -------------------------------- */
#define UB_STORE_OP_COMMIT_SUBMEM 0x0201u  /* MUTATE, deferred (own family S1), role BDPLAY: the user's save */
/* 0x0202 reserved: STORE_COMMIT_ENC is not built; the store refuses it E_OP */
#define UB_STORE_OP_STAGE_SUBMEM  0x0203u  /* MUTATE, family 0, role BDPLAY: learned facts; DONE(UB_BUS_OK), then staged; no ref */
#define UB_STORE_OP_STAGE_ENC     0x0204u  /* MUTATE, family 0, role BDPLAY: the encoding choice; same */
#define UB_STORE_OP_GET           0x0210u  /* QUERY, roles BDPLAY | DISPSRV | SETTING | CTL */
#define UB_STORE_TOPIC_STATE      0x0201u  /* EVENT, roles BDPLAY | DISPSRV | SETTING | CTL */
#define UB_STORE_COMMIT_DEFER_MAX_MS 120000u  /* defer_max_ms of COMMIT_SUBMEM */

/* ---- durability vocabulary (shared with SYSTEM / STYLE receipts) ---------
 * Every change the store accepts is applied in RAM at admission; what a
 * receipt reports is its durability. The receipt outcome is UB_BUS_O_APPLIED
 * and result is one of these; detail is enum ub_store_reason; value is the
 * media_gen the change was written to (SAVED) or 0, carried as the u32 bit pattern of the
 * signed receipt field. */
/* A COMMIT answered at admission (gate closed, or no verified attachment): DONE with result
 * UB_STORE_APPLIED_ONLY / UB_STORE_NOT_SAVED and a 4-byte body: u32 reason (enum ub_store_reason).
 * An admitted STAGE is answered DONE with result UB_BUS_OK and no body: it never has a receipt; the value
 * lives in RAM and goes with a later flush. */
#define UB_STORE_DONE_BODY 4u
enum ub_store_saved {
 UB_STORE_SAVED        = 0,  /* the covering job ended DURABLE on value = media_gen */
 UB_STORE_NOT_SAVED    = 1,  /* not on the stick; kept in RAM, a later flush carries it */
 UB_STORE_UNKNOWN      = 2,  /* the covering job ended UNKNOWN; kept; never replayed blind */
 UB_STORE_APPLIED_ONLY = 3   /* writes are not enabled on this firmware (write gate) */
};
enum ub_store_reason {
 UB_STORE_W_NONE        = 0,
 UB_STORE_W_NO_MEDIA    = 1,   /* no USB disk */
 UB_STORE_W_AMBIGUOUS   = 2,   /* more than one USB disk */
 UB_STORE_W_UNREADABLE  = 3,   /* one disk whose identity cannot be read */
 UB_STORE_W_CONTINUITY  = 4,   /* the attachment changed during the job */
 UB_STORE_W_IO          = 5,   /* provider error on a verified attachment */
 UB_STORE_W_NO_TOOL     = 6,   /* the tool could not run */
 UB_STORE_W_UNREAD      = 7,   /* the stick's file could not be read: nothing written blind */
 UB_STORE_W_COMPOSE     = 8,   /* the domain could not compose (e.g. over its size limit) */
 UB_STORE_W_GATE        = 9,   /* write gate closed on this firmware */
 UB_STORE_W_LOCK        = 10,  /* usb_owner.lock held by another owner (the tool of an earlier engage, an external tool) */
 UB_STORE_W_LATE        = 11,  /* the job passed its deadline; this is its late, true result */
 UB_STORE_W_RESTORED    = 12,  /* a replacement began and was rolled back, verified: target unchanged */
 UB_STORE_W_UNVERIFIABLE = 13, /* no safe save on this stick: not exactly one FAT32 volume, or no Helper
                                * anchor file: READABLE only */
 UB_STORE_W_SUPERSEDED  = 14   /* replaced by a newer value before it was saved (a COMMIT's receipt only,
                                * never in a job result, STATE or a fence) */
};
/* Owner refusal codes (REFUSED result, before any effect). */
enum ub_store_refuse {
 UB_STORE_R_DOMAIN   = 1,  /* durable domain does not match the op */
 UB_STORE_R_SEQ      = 2,  /* durable seq not above the last admitted STAGE or COMMIT of this session and domain */
 UB_STORE_R_MEDIA    = 3,  /* media ref neither none nor valid, or reserved != 0 */
 UB_STORE_R_DELTA    = 4,  /* the domain refused the delta (format, range, size) */
 UB_STORE_R_HEADER   = 5   /* urgency out of range, delta_len != body_len - 32, reserved != 0 */
};
enum ub_store_urgency { UB_STORE_LATER = 0, UB_STORE_NOW = 1 };

/* One name per reason for logs and the engage dump (one table for every stick error). The UI's
 * user texts are the UI model's own (platform/ui/helper_model.c). */
static inline const char *ub_store_reason_name(uint32_t reason) {
 switch (reason) {
 case UB_STORE_W_NONE:         return "none";
 case UB_STORE_W_NO_MEDIA:     return "no USB disk";
 case UB_STORE_W_AMBIGUOUS:    return "more than one USB disk";
 case UB_STORE_W_UNREADABLE:   return "USB disk identity unreadable";
 case UB_STORE_W_CONTINUITY:   return "USB stick continuity lost (changed, or not proven unchanged)";
 case UB_STORE_W_IO:           return "USB read or write error";
 case UB_STORE_W_NO_TOOL:      return "storage tool could not run";
 case UB_STORE_W_UNREAD:       return "file on the stick unreadable";
 case UB_STORE_W_COMPOSE:      return "file could not be composed";
 case UB_STORE_W_GATE:         return "writes not enabled on this firmware";
 case UB_STORE_W_LOCK:         return "USB lock held by another owner";
 case UB_STORE_W_LATE:         return "deadline passed (late result, or not started in time)";
 case UB_STORE_W_RESTORED:     return "replacement rolled back";
 case UB_STORE_W_UNVERIFIABLE: return "USB stick cannot be checked";
 case UB_STORE_W_SUPERSEDED:   return "replaced by a newer value before it was saved";
 default:                      return "unknown reason";
 }
}

/* COMMIT and STAGE body: 32-byte header + delta (domain format), at most UB_BUS_MUTATE_BODY_MAX.
 *   +0  durable id (8)  {domain, seq}; seq strictly increasing per (session, domain)
 *   +8  media ref (16)  the attachment the producer last saw (STATE topic), or none
 *   +24 u16 urgency     enum ub_store_urgency
 *   +26 u16 delta_len   = body_len - 32
 *   +28 u32 reserved    0 */
#define UB_STORE_COMMIT_HDR 32u
#define UB_STORE_DELTA_MAX  (UB_BUS_MUTATE_BODY_MAX - UB_STORE_COMMIT_HDR)   /* 992 */
struct ub_store_commit_hdr {
 struct ub_bus_durable_id id;
 struct ub_bus_media_ref media;
 uint16_t urgency, delta_len;
 uint32_t reserved;
};
_Static_assert(sizeof(struct ub_store_commit_hdr) == UB_STORE_COMMIT_HDR, "commit header 32 B");
_Static_assert(offsetof(struct ub_store_commit_hdr, media) == 8 && offsetof(struct ub_store_commit_hdr, urgency) == 24,
               "commit header");

/* GET query body (<= UB_BUS_QUERY_BODY_MAX): +0 u32 domain  +4 u16 key_len  +6 u16 reserved(0)
 * +8 key (domain format, <= 248). Answer DONE: result = enum ub_store_view; body:
 * +0 media ref (16) the view reflects (none if NOT_CURRENT)  +16 u32 view_rev
 * +20 u16 value_len  +22 u16 reserved(0)  +24 value (domain format). */
#define UB_STORE_GET_HDR    8u
#define UB_STORE_KEY_MAX    (UB_BUS_QUERY_BODY_MAX - UB_STORE_GET_HDR)       /* 248 */
#define UB_STORE_ANSWER_HDR 24u
#define UB_STORE_VALUE_MAX  (UB_BUS_BODY_MAX - UB_STORE_ANSWER_HDR)          /* 4048 */
enum ub_store_view {
 UB_STORE_V_CURRENT     = 0,  /* stick file read under the current media_gen, this run's overlay on top */
 UB_STORE_V_NOT_CURRENT = 1,  /* stick view unknown (no read under the current gen): defaults + overlay;
                               * a read is scheduled and STATE's view_rev moves when it lands */
 UB_STORE_V_NO_DOMAIN   = 2   /* the domain is not served on this build */
};
struct ub_store_get_hdr { uint32_t domain; uint16_t key_len, reserved; };
struct ub_store_answer_hdr { struct ub_bus_media_ref media; uint32_t view_rev; uint16_t value_len, reserved; };
_Static_assert(sizeof(struct ub_store_get_hdr) == UB_STORE_GET_HDR, "get header 8 B");
_Static_assert(sizeof(struct ub_store_answer_hdr) == UB_STORE_ANSWER_HDR &&
               offsetof(struct ub_store_answer_hdr, view_rev) == 16, "answer header 24 B");

/* STATE topic body: 32 bytes + 8 per served domain (<= 96 bytes).
 *   +0  u32 store_boot_lo  +4 u32 store_boot_hi  (random, nonzero, per engage incarnation)
 *   +8  u32 media_gen      0 in NONE, AMBIGUOUS, UNREADABLE; nonzero in READABLE and VERIFIED
 *   +12 u8 media_state     enum ub_store_media
 *   +13 u8 write_gate      1 writes enabled on this firmware, 0 reads + RAM only
 *   +14 u8 slot_state      enum ub_store_slot
 *   +15 u8 domain_count    entries that follow
 *   +16 u32 job_id         0 = idle
 *   +20 u32 overdue_ms     ms past the running job's deadline (0 unless OVERDUE)
 *   +24 u32 media_reason   enum ub_store_reason for a state other than VERIFIED
 *   +28 u32 reserved       0
 * per domain (8): +0 u8 domain  +1 u8 flags (enum ub_store_dflag)  +2 u16 reserved(0)  +4 u32 view_rev */
/* Media states. UNREADABLE: one sd disk whose identity cannot be read. READABLE: the kernel identity is
 * readable; the mount is checked by every run (mode r reads run only where the state allows). VERIFIED:
 * additionally the last verified probe (full tie: Helper's anchor files equal through the mount and on
 * the raw volume) passed under this identity: writes may run (gate permitting). media_gen is nonzero
 * exactly in READABLE and VERIFIED, the same number in both: it changes only with the kernel identity. */
enum ub_store_media { UB_STORE_M_NONE = 0, UB_STORE_M_AMBIGUOUS = 1, UB_STORE_M_UNREADABLE = 2,
                      UB_STORE_M_READABLE = 3, UB_STORE_M_VERIFIED = 4 };
/* REAPING is published as RUNNING. Topic events are coalesced snapshots (bus 11). */
enum ub_store_slot  { UB_STORE_S_IDLE = 0, UB_STORE_S_RUNNING = 1, UB_STORE_S_BETWEEN = 2,
                      UB_STORE_S_OVERDUE = 3, UB_STORE_S_LOCKED_OUT = 4 };
enum ub_store_dflag { UB_STORE_F_DIRTY = 1, UB_STORE_F_CURRENT = 2, UB_STORE_F_RETRY_WAIT = 4,
                      UB_STORE_F_UNKNOWN_HELD = 8, UB_STORE_F_COVERED = 16 };
#define UB_STORE_STATE_HDR 32u
#define UB_STORE_STATE_DOM 8u
#define UB_STORE_STATE_MAX (UB_STORE_STATE_HDR + UB_STORE_D_MAX * UB_STORE_STATE_DOM)
struct ub_store_state_hdr {
 uint32_t boot_lo, boot_hi, media_gen;
 uint8_t media_state, write_gate, slot_state, domain_count;
 uint32_t job_id, overdue_ms, media_reason, reserved;
};
struct ub_store_state_dom { uint8_t domain, flags; uint16_t reserved; uint32_t view_rev; };
_Static_assert(sizeof(struct ub_store_state_hdr) == UB_STORE_STATE_HDR &&
               offsetof(struct ub_store_state_hdr, job_id) == 16, "state header 32 B");
_Static_assert(sizeof(struct ub_store_state_dom) == UB_STORE_STATE_DOM, "state domain 8 B");
_Static_assert(UB_STORE_STATE_MAX <= UB_BUS_BODY_MAX, "state fits a frame");

/* ---- codecs ------------------------------------------------------------- */
static inline void ub_store_commit_hdr_put(uint8_t out[UB_STORE_COMMIT_HDR], const struct ub_store_commit_hdr *h) {
 ub_bus_put32(out, h->id.domain); ub_bus_put32(out + 4, h->id.seq);
 ub_bus_put32(out + 8, h->media.store_boot_lo); ub_bus_put32(out + 12, h->media.store_boot_hi);
 ub_bus_put32(out + 16, h->media.media_gen); ub_bus_put32(out + 20, h->media.reserved);
 ub_bus_put16(out + 24, h->urgency); ub_bus_put16(out + 26, h->delta_len);
 ub_bus_put32(out + 28, h->reserved);
}
/* 0 valid; else the enum ub_store_refuse code to refuse with (nothing applied).
 * domain = the durable domain the op carries (SUBMEM for COMMIT_SUBMEM and STAGE_SUBMEM, ENCODINGS for
 * STAGE_ENC). */
static inline int ub_store_commit_hdr_get(const uint8_t *body, uint16_t body_len, uint32_t domain,
                                          struct ub_store_commit_hdr *h) {
 if (body_len < UB_STORE_COMMIT_HDR || body_len > UB_BUS_MUTATE_BODY_MAX) return UB_STORE_R_HEADER;
 h->id.domain = ub_bus_get32(body); h->id.seq = ub_bus_get32(body + 4);
 h->media.store_boot_lo = ub_bus_get32(body + 8); h->media.store_boot_hi = ub_bus_get32(body + 12);
 h->media.media_gen = ub_bus_get32(body + 16); h->media.reserved = ub_bus_get32(body + 20);
 h->urgency = ub_bus_get16(body + 24); h->delta_len = ub_bus_get16(body + 26);
 h->reserved = ub_bus_get32(body + 28);
 if (h->reserved || h->urgency > UB_STORE_NOW || h->delta_len != body_len - UB_STORE_COMMIT_HDR) return UB_STORE_R_HEADER;
 if (h->id.domain != domain) return UB_STORE_R_DOMAIN;
 if (!h->id.seq) return UB_STORE_R_SEQ;
 if (!ub_bus_media_none(&h->media) && !ub_bus_media_valid(&h->media)) return UB_STORE_R_MEDIA;
 return 0;
}
static inline void ub_store_state_hdr_put(uint8_t out[UB_STORE_STATE_HDR], const struct ub_store_state_hdr *h) {
 ub_bus_put32(out, h->boot_lo); ub_bus_put32(out + 4, h->boot_hi); ub_bus_put32(out + 8, h->media_gen);
 out[12] = h->media_state; out[13] = h->write_gate; out[14] = h->slot_state; out[15] = h->domain_count;
 ub_bus_put32(out + 16, h->job_id); ub_bus_put32(out + 20, h->overdue_ms);
 ub_bus_put32(out + 24, h->media_reason); ub_bus_put32(out + 28, h->reserved);
}
/* GET request header: 0 valid (key follows, key_len bytes), -1 refuse E_LENGTH. */
static inline int ub_store_get_hdr_get(const uint8_t *body, uint16_t body_len, struct ub_store_get_hdr *h) {
 if (body_len < UB_STORE_GET_HDR) return -1;
 h->domain = ub_bus_get32(body); h->key_len = ub_bus_get16(body + 4); h->reserved = ub_bus_get16(body + 6);
 return h->reserved || h->key_len > UB_STORE_KEY_MAX || h->key_len != body_len - UB_STORE_GET_HDR ? -1 : 0;
}
static inline void ub_store_answer_hdr_put(uint8_t out[UB_STORE_ANSWER_HDR], const struct ub_store_answer_hdr *a) {
 ub_bus_put32(out, a->media.store_boot_lo); ub_bus_put32(out + 4, a->media.store_boot_hi);
 ub_bus_put32(out + 8, a->media.media_gen); ub_bus_put32(out + 12, a->media.reserved);
 ub_bus_put32(out + 16, a->view_rev); ub_bus_put16(out + 20, a->value_len); ub_bus_put16(out + 22, a->reserved);
}
/* GET answer (client side): 0 valid (value follows), -1 malformed. */
static inline int ub_store_answer_hdr_get(const uint8_t *body, uint16_t body_len, struct ub_store_answer_hdr *a) {
 if (body_len < UB_STORE_ANSWER_HDR) return -1;
 a->media.store_boot_lo = ub_bus_get32(body); a->media.store_boot_hi = ub_bus_get32(body + 4);
 a->media.media_gen = ub_bus_get32(body + 8); a->media.reserved = ub_bus_get32(body + 12);
 a->view_rev = ub_bus_get32(body + 16); a->value_len = ub_bus_get16(body + 20); a->reserved = ub_bus_get16(body + 22);
 if (a->reserved || a->value_len > UB_STORE_VALUE_MAX || a->value_len != body_len - UB_STORE_ANSWER_HDR) return -1;
 return ub_bus_media_none(&a->media) || ub_bus_media_valid(&a->media) ? 0 : -1;
}
/* STATE topic (client side): 0 valid, -1 malformed. doms receives domain_count entries (<= UB_STORE_D_MAX). */
static inline int ub_store_state_get(const uint8_t *body, uint16_t body_len, struct ub_store_state_hdr *h,
                                     struct ub_store_state_dom doms[UB_STORE_D_MAX]) {
 if (body_len < UB_STORE_STATE_HDR) return -1;
 h->boot_lo = ub_bus_get32(body); h->boot_hi = ub_bus_get32(body + 4); h->media_gen = ub_bus_get32(body + 8);
 h->media_state = body[12]; h->write_gate = body[13]; h->slot_state = body[14]; h->domain_count = body[15];
 h->job_id = ub_bus_get32(body + 16); h->overdue_ms = ub_bus_get32(body + 20);
 h->media_reason = ub_bus_get32(body + 24); h->reserved = ub_bus_get32(body + 28);
 if (h->reserved || !(h->boot_lo | h->boot_hi) || h->domain_count > UB_STORE_D_MAX || h->media_state > UB_STORE_M_VERIFIED ||
     h->slot_state > UB_STORE_S_LOCKED_OUT || h->write_gate > 1u ||
     body_len != UB_STORE_STATE_HDR + (uint16_t)h->domain_count * UB_STORE_STATE_DOM) return -1;
 for (unsigned i = 0; i < h->domain_count; i++) {
  const uint8_t *d = body + UB_STORE_STATE_HDR + i * UB_STORE_STATE_DOM;
  doms[i].domain = d[0]; doms[i].flags = d[1]; doms[i].reserved = ub_bus_get16(d + 2); doms[i].view_rev = ub_bus_get32(d + 4);
  if (doms[i].reserved || doms[i].domain == UB_STORE_D_NONE || doms[i].domain >= UB_STORE_D_MAX) return -1;
 }
 return 0;
}
static inline void ub_store_state_dom_put(uint8_t out[UB_STORE_STATE_DOM], const struct ub_store_state_dom *d) {
 out[0] = d->domain; out[1] = d->flags; ub_bus_put16(out + 2, d->reserved); ub_bus_put32(out + 4, d->view_rev);
}
#endif
