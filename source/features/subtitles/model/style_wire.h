/* STYLE family (0x03xx) bodies on engage.sock.
 *
 * STYLE_SAVE is family 0: engage reads the named blobs and prepares the final documents
 * before it answers (prepare, then a commit that cannot fail); the save's durability is
 * level-triggered state in the STYLE topic, one record per component (look, Your style,
 * Classic), so a later Classic-only save never hides a pending look and a save split across two
 * USB attachments stays visible. Little-endian, byte by byte (any alignment); pure, no division.
 * Refusal codes are the SYSTEM family's (platform/supervisor/system_wire.h).
 */
#ifndef UB_STYLE_WIRE_H
#define UB_STYLE_WIRE_H
#include <stddef.h>
#include <stdint.h>
#include "platform/bus/wire.h"
#include "platform/supervisor/system_wire.h"

enum ub_style_what { UB_STYLE_W_LOOK = 1u, UB_STYLE_W_YOURS = 2u, UB_STYLE_W_CLASSIC = 4u, UB_STYLE_W_ALL = 7u };
#define UB_STYLE_FONT_MIN  90
#define UB_STYLE_FONT_MAX  150
#define UB_STYLE_POS_MIN   (-32)
#define UB_STYLE_POS_MAX   32
#define UB_STYLE_DOC_MAX   65536u   /* a style document (= UB_BUS_BLOB_MAX) */
#define UB_STORE_SAVED_V   0u       /* ub_store_saved SAVED: the only settlement that names an attachment */
/* Generations and component versions count up from 1 per engage incarnation (the epoch); 0 is "never
 * changed". A version is never above the topic's generation and they never wrap in one incarnation,
 * so they compare as plain unsigned numbers. */

static inline int ub_style_ref_zero(const struct ub_bus_blob_ref *r) {
 uint8_t any = 0;
 for (unsigned i = 0; i < 32u; i++) any |= r->sha256[i];
 return !any && !r->size && !r->reserved;
}
static inline int ub_style_ref_valid(const struct ub_bus_blob_ref *r) {
 return r->size && r->size <= UB_STYLE_DOC_MAX && !r->reserved;
}
static inline void ub_style_ref_put(uint8_t *o, const struct ub_bus_blob_ref *r) {
 for (unsigned i = 0; i < 32u; i++) o[i] = r->sha256[i];
 ub_bus_put32(o + 32, r->size); ub_bus_put32(o + 36, r->reserved);
}
static inline void ub_style_ref_get(const uint8_t *b, struct ub_bus_blob_ref *r) {
 for (unsigned i = 0; i < 32u; i++) r->sha256[i] = b[i];
 r->size = ub_bus_get32(b + 32); r->reserved = ub_bus_get32(b + 36);
}

/* ---- STYLE_SAVE (96 bytes); DONE body: u32 generation (system_wire.h's done codec) ------------
 *   +0  u32 base_epoch       the STYLE topic epoch the draft started from (another: R_STALE)
 *   +4  u32 base_generation  the STYLE topic generation the draft started from
 *   +8  u8  what             enum ub_style_what, nonzero
 *   +9  u8  reserved[3]      0
 *   +12 i16 font_percent     90..150 with CLASSIC, else 0
 *   +14 i16 position         -32..32 with CLASSIC, else 0
 *   +16 blob ref look  (40)  valid with LOOK, else all zero
 *   +56 blob ref yours (40)  valid with YOURS, else all zero */
#define UB_STYLE_SAVE_BYTES 96u
struct ub_style_save {
 uint32_t base_epoch, base_generation;
 uint8_t what, reserved[3];
 int16_t font_percent, position;
 struct ub_bus_blob_ref look, yours;
};
_Static_assert(sizeof(struct ub_style_save) == UB_STYLE_SAVE_BYTES && offsetof(struct ub_style_save, look) == 16 &&
               offsetof(struct ub_style_save, yours) == 56, "style save 96 B");
static inline void ub_style_save_put(uint8_t out[UB_STYLE_SAVE_BYTES], const struct ub_style_save *s) {
 ub_bus_put32(out, s->base_epoch); ub_bus_put32(out + 4, s->base_generation);
 out[8] = s->what; out[9] = s->reserved[0]; out[10] = s->reserved[1]; out[11] = s->reserved[2];
 ub_bus_put16(out + 12, (uint16_t)s->font_percent); ub_bus_put16(out + 14, (uint16_t)s->position);
 ub_style_ref_put(out + 16, &s->look); ub_style_ref_put(out + 56, &s->yours);
}
/* 0 valid; else the refusal (UB_SYS_R_WHAT, R_RANGE, R_BLOB). base_epoch is the handler's
 * (R_STALE needs the current epoch). */
static inline int ub_style_save_get(const uint8_t *body, uint16_t len, struct ub_style_save *s) {
 for (uint8_t *z = (uint8_t *)s, *e = z + sizeof *s; z < e; z++) *z = 0;
 if (len != UB_STYLE_SAVE_BYTES) return UB_SYS_R_WHAT;
 s->base_epoch = ub_bus_get32(body); s->base_generation = ub_bus_get32(body + 4);
 s->what = body[8]; s->reserved[0] = body[9]; s->reserved[1] = body[10]; s->reserved[2] = body[11];
 s->font_percent = (int16_t)ub_bus_get16(body + 12); s->position = (int16_t)ub_bus_get16(body + 14);
 ub_style_ref_get(body + 16, &s->look); ub_style_ref_get(body + 56, &s->yours);
 if (!s->what || (s->what & ~UB_STYLE_W_ALL) || s->reserved[0] || s->reserved[1] || s->reserved[2]) return UB_SYS_R_WHAT;
 if (!(s->what & UB_STYLE_W_LOOK) && !ub_style_ref_zero(&s->look)) return UB_SYS_R_WHAT;
 if (!(s->what & UB_STYLE_W_YOURS) && !ub_style_ref_zero(&s->yours)) return UB_SYS_R_WHAT;
 if (!(s->what & UB_STYLE_W_CLASSIC) && (s->font_percent || s->position)) return UB_SYS_R_WHAT;
 if ((s->what & UB_STYLE_W_CLASSIC) && (s->font_percent < UB_STYLE_FONT_MIN || s->font_percent > UB_STYLE_FONT_MAX ||
                                        s->position < UB_STYLE_POS_MIN || s->position > UB_STYLE_POS_MAX)) return UB_SYS_R_RANGE;
 if ((s->what & UB_STYLE_W_LOOK) && !ub_style_ref_valid(&s->look)) return UB_SYS_R_BLOB;
 if ((s->what & UB_STYLE_W_YOURS) && !ub_style_ref_valid(&s->yours)) return UB_SYS_R_BLOB;
 return 0;
}

/* ---- STYLE topic (144 bytes) ---------------------------------------------------------------------
 *   +0 u32 epoch  +4 u32 generation  +8 i16 font_percent  +10 i16 position
 *   +12 blob ref look (all zero: no look document; the bus refuses an empty blob)
 *   +52 blob ref yours (all zero: no Your style)
 *   +92 u32 look_hash (0 without a look document)
 *   +96 component[3] in enum ub_style_comp order, 12 bytes each:
 *       u32 version (the generation that last changed it)  u8 saved  u8 reason  u16 reserved  u32 media_gen
 *   +132 u8 known (bit0 look read, bit1 yours read)  +133 u8 reserved[3]  +136 u32 reserved[2] */
#define UB_STYLE_TOPIC_BYTES 144u
enum ub_style_comp { UB_STYLE_C_LOOK = 0, UB_STYLE_C_YOURS = 1, UB_STYLE_C_CLASSIC = 2, UB_STYLE_C_COUNT = 3 };
struct ub_style_component { uint32_t version; uint8_t saved, reason; uint16_t reserved; uint32_t media_gen; };
struct ub_style_topic {
 uint32_t epoch, generation;
 int16_t font_percent, position;
 struct ub_bus_blob_ref look, yours;
 uint32_t look_hash;
 struct ub_style_component comp[UB_STYLE_C_COUNT];
 uint8_t known, reserved8[3];
 uint32_t reserved[2];
};
_Static_assert(sizeof(struct ub_style_component) == 12u, "style component 12 B");
_Static_assert(sizeof(struct ub_style_topic) == UB_STYLE_TOPIC_BYTES && offsetof(struct ub_style_topic, look_hash) == 92 &&
               offsetof(struct ub_style_topic, comp) == 96 && offsetof(struct ub_style_topic, known) == 132, "style topic 144 B");
static inline void ub_style_topic_put(uint8_t out[UB_STYLE_TOPIC_BYTES], const struct ub_style_topic *t) {
 ub_bus_put32(out, t->epoch); ub_bus_put32(out + 4, t->generation);
 ub_bus_put16(out + 8, (uint16_t)t->font_percent); ub_bus_put16(out + 10, (uint16_t)t->position);
 ub_style_ref_put(out + 12, &t->look); ub_style_ref_put(out + 52, &t->yours);
 ub_bus_put32(out + 92, t->look_hash);
 for (unsigned i = 0; i < UB_STYLE_C_COUNT; i++) {
  uint8_t *o = out + 96 + 12u * i;
  ub_bus_put32(o, t->comp[i].version); o[4] = t->comp[i].saved; o[5] = t->comp[i].reason;
  ub_bus_put16(o + 6, t->comp[i].reserved); ub_bus_put32(o + 8, t->comp[i].media_gen);
 }
 out[132] = t->known; out[133] = t->reserved8[0]; out[134] = t->reserved8[1]; out[135] = t->reserved8[2];
 ub_bus_put32(out + 136, t->reserved[0]); ub_bus_put32(out + 140, t->reserved[1]);
}
/* 0 valid, -1 malformed (length, epoch 0, a reserved field, known > 3, a ref neither zero nor
 * valid, look_hash without a look, an out-of-range saved/reason, a component newer than the
 * generation, a media_gen on a settlement other than SAVED). */
static inline int ub_style_topic_get(const uint8_t *body, uint32_t len, struct ub_style_topic *t) {
 for (uint8_t *z = (uint8_t *)t, *e = z + sizeof *t; z < e; z++) *z = 0;
 if (len != UB_STYLE_TOPIC_BYTES) return -1;
 t->epoch = ub_bus_get32(body); t->generation = ub_bus_get32(body + 4);
 t->font_percent = (int16_t)ub_bus_get16(body + 8); t->position = (int16_t)ub_bus_get16(body + 10);
 ub_style_ref_get(body + 12, &t->look); ub_style_ref_get(body + 52, &t->yours);
 t->look_hash = ub_bus_get32(body + 92);
 for (unsigned i = 0; i < UB_STYLE_C_COUNT; i++) {
  const uint8_t *b = body + 96 + 12u * i;
  t->comp[i].version = ub_bus_get32(b); t->comp[i].saved = b[4]; t->comp[i].reason = b[5];
  t->comp[i].reserved = ub_bus_get16(b + 6); t->comp[i].media_gen = ub_bus_get32(b + 8);
  if (t->comp[i].reserved || !ub_sys_saved_ok(t->comp[i].saved, t->comp[i].reason) ||
      t->comp[i].version > t->generation || (t->comp[i].saved != UB_STORE_SAVED_V && t->comp[i].media_gen)) return -1;
 }
 t->known = body[132]; t->reserved8[0] = body[133]; t->reserved8[1] = body[134]; t->reserved8[2] = body[135];
 t->reserved[0] = ub_bus_get32(body + 136); t->reserved[1] = ub_bus_get32(body + 140);
 if (!t->epoch || t->known > 3u || t->reserved8[0] || t->reserved8[1] || t->reserved8[2] || t->reserved[0] || t->reserved[1]) return -1;
 if (!ub_style_ref_zero(&t->look) && !ub_style_ref_valid(&t->look)) return -1;
 if (!ub_style_ref_zero(&t->yours) && !ub_style_ref_valid(&t->yours)) return -1;
 if (ub_style_ref_zero(&t->look) && t->look_hash) return -1;
 return 0;
}

/* The room's view of its own save: the components its what touched, at the
 * generation its DONE carried. A result is claimed only when every touched component still holds
 * that generation: while one is still unsettled the save is PENDING; once none is, a component
 * that a newer save replaced makes the whole save SUPERSEDED (its own result belongs to the newer
 * save, so "Saved" is never claimed for part of a request). */
enum ub_style_view {
 UB_STYLE_V_PENDING = 0,      /* a touched component of this generation has no settlement yet */
 UB_STYLE_V_SAVED,            /* every touched component SAVED, on one attachment */
 UB_STYLE_V_SAVED_SPLIT,      /* every touched component SAVED, on different attachments */
 UB_STYLE_V_APPLIED_ONLY,     /* worst: writes not enabled on this firmware */
 UB_STYLE_V_NOT_SAVED,        /* worst: not saved (reason in *reason) */
 UB_STYLE_V_UNKNOWN,          /* worst: the save may not have completed */
 UB_STYLE_V_SUPERSEDED        /* a newer save changed a touched component: no result is claimed */
};
static inline unsigned ub_style_save_view(const struct ub_style_topic *t, uint8_t what, uint32_t generation, uint8_t *reason) {
 unsigned worst = 0, touched = 0, newer = 0, pending = 0;
 uint32_t gen = 0;
 int split = 0, have_gen = 0;
 *reason = 0;
 for (unsigned i = 0; i < UB_STYLE_C_COUNT; i++) {
  const struct ub_style_component *c = &t->comp[i];
  unsigned rank;
  if (!(what & (1u << i))) continue;
  touched++;
  if (c->version > generation) { newer++; continue; }          /* changed again since */
  if (c->version != generation || c->saved == UB_SYS_SAVED_NONE) { pending++; continue; }
  /* precedence UNKNOWN > NOT_SAVED > APPLIED_ONLY > SAVED (ub_store_saved: SAVED 0, NOT_SAVED 1,
   * UNKNOWN 2, APPLIED_ONLY 3) */
  rank = c->saved == 2u ? 3u : c->saved == 1u ? 2u : c->saved == 3u ? 1u : 0u;
  if (rank > worst || (rank == worst && rank && !*reason)) { worst = rank; *reason = c->reason; }
  if (c->saved == UB_STORE_SAVED_V) { if (have_gen && c->media_gen != gen) split = 1; gen = c->media_gen; have_gen = 1; }
 }
 if (!touched) return UB_STYLE_V_SUPERSEDED;
 if (pending) return UB_STYLE_V_PENDING;
 if (newer) { *reason = 0; return UB_STYLE_V_SUPERSEDED; }
 if (worst == 3u) return UB_STYLE_V_UNKNOWN;
 if (worst == 2u) return UB_STYLE_V_NOT_SAVED;
 if (worst == 1u) return UB_STYLE_V_APPLIED_ONLY;
 return split ? UB_STYLE_V_SAVED_SPLIT : UB_STYLE_V_SAVED;
}
/* STYLE_GREEN_COMMIT (0x0302): bdplay's brightness save (GREEN), 12 bytes:
 *   +0 u16 percent 0..100   +2 u8 is_text 0/1   +3 u8 scope: TEXT's profile section it was shown in (is_text:
 *   UB_STYLE_SCOPE_BASE, _HDR or _DV, room_model.h's RM_SCOPE_*), else 0   +4 u32 edit_id (the edit's id on bdplay.sock)
 *   +8 u32 play_gen (bdplay's playback generation, never 0). The scope travels with the save: no separate record. */
#define UB_STYLE_GREEN_BYTES 12u
#define UB_STYLE_SCOPE_BASE 1u
#define UB_STYLE_SCOPE_HDR  3u
#define UB_STYLE_SCOPE_DV   4u
struct ub_style_green { uint16_t percent; uint8_t is_text, scope; uint32_t edit_id, play_gen; };
static inline void ub_style_green_put(uint8_t o[UB_STYLE_GREEN_BYTES], const struct ub_style_green *g) {
 ub_bus_put16(o, g->percent); o[2] = g->is_text; o[3] = g->scope; ub_bus_put32(o + 4, g->edit_id); ub_bus_put32(o + 8, g->play_gen);
}
/* 0; UB_BUS_E_LENGTH another length; UB_SYS_R_VALUE a percent over 100, is_text not 0/1, a scope that does not go with
 * is_text, play_gen 0 (refused before any effect) */
static inline int ub_style_green_get(const uint8_t *b, uint16_t len, struct ub_style_green *g) {
 if (!b || len != UB_STYLE_GREEN_BYTES) return UB_BUS_E_LENGTH;
 g->percent = ub_bus_get16(b); g->is_text = b[2]; g->scope = b[3]; g->edit_id = ub_bus_get32(b + 4); g->play_gen = ub_bus_get32(b + 8);
 if (g->percent > 100u || g->is_text > 1u || !g->play_gen) return UB_SYS_R_VALUE;
 if (g->is_text ? g->scope != UB_STYLE_SCOPE_BASE && g->scope != UB_STYLE_SCOPE_HDR && g->scope != UB_STYLE_SCOPE_DV : g->scope != 0) return UB_SYS_R_VALUE;
 return 0;
}
#endif
