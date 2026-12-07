/* The SUBTITLE family's bodies on bdplay.sock: one
 * codec per body, little-endian, byte by byte (any alignment), pure, no division. A get checks the wire grammar
 * (lengths, NUL padding, ranges, reserved zero); what a path may name stays the consumer's (the controller's USB
 * path rules). Fields are only appended: a longer topic body is accepted, a shorter one is E_LENGTH.
 *
 * Mutation bodies (every one starts with the playback generation it targets, STATUS play_gen):
 *   ON, OFF, RELOAD   4 B   +0 u32 play_gen
 *   SET_TEXT_LEVEL    8 B   +0 u32 play_gen  +4 u32 level (0..255)
 *   SELECT         5..254   +0 u32 play_gen  +4 path bytes (1..250, no NUL)
 *   EDIT_*           16 B   +0 u32 play_gen  +4 u32 edit (!= 0, the client's id)  +8 u16 param (UB_LIVE_*)
 *                           +10 u16 reserved (0)  +12 i32 value (PREVIEW, COMMIT: the value; LINE: -1 or +1;
 *                           BEGIN, CANCEL: 0)
 *   SET_ENCODING     52 B   +0 u32 play_gen  +4 u32 text_session  +8 u32 record_seq  +12 u32 enc  +16 u32 flags
 *                           +20 u8 key[32]                      (the ENC_OFFER record the answer is for)
 * Queries:
 *   LIST, LIST_FLAT 8..248  +0 u32 cursor  +4 u32 rev  +8 path bytes (0..240, no NUL; only with cursor 0, rev 0)
 *     with a path: a listing of that folder starts (LIST_FLAT: every file of the stick, the path its fallback
 *       folder); the answer is result UB_SUB_R_LISTING with a 4-byte body {u32 listing id}; CATALOGUE follows.
 *     without: a page of the current catalogue: the bus's 12-byte page prefix (rev, next_cursor, count,
 *       item_bytes), then count items {u8 kind (1 file, 2 folder, 3 the parent folder), u8 len, path[len]}; a rev
 *       other than the current one answers E_CHANGED. The cursor is an item index.
 *   HINT (CTL)          0 B   the start-up hint the controller holds (bdplay_wire.h's 592 bytes), or NO_ENGINE.
 * Topics:
 *   STATUS     332 B   below (UB_SUB_ST_O_*)
 *   CATALOGUE  408 B   +0 u32 rev  +4 u32 list_id (the listing it answers; 0 the start-up listing)
 *                      +8 u32 pending_id (the listing in flight, 0 none)  +12 i32 result  +16 u32 count (<= 64)
 *                      +20 char dir[256]  +276 char message[128]  +404 u32 kind (ub_sub_list_kind, appended)
 *   ENC_OFFER 2248 B   +0 u32 play_gen  +4 u32 seq  +8 u32 session (0: no offer)  +12 u8 key[32]  +44 char path[256]
 *                      +300 u32 detected, confidence, chosen, flags, count (<= 16), asked (<= 3), sample_line
 *                      +328 cand[16] {u32 enc, u32 score, char sample[112]}
 *   ROOM_ENGINE  12 B  +0 u8 profile (ub_sub_room_profile)  +1 u8 subtitles (ub_sub_room_subs)  +2 u8 canvas (a
 *                      boolean, 0 or 1: 1 TEXT draws the room's previews)  +3 u8 reserved  +4 u32 style_epoch  +8 u32 style_generation (the STYLE
 *                      pair TEXT installed, 0 0 none)
 *   ROOM_SHOWN   12 B  +0 u32 session (the bdplay.sock session whose preview was drawn)  +4 u32 seq  +8 u32 render_us;
 *                      all zero: none (no picture of the live request); else session and seq both nonzero
 *                      (a topic body longer than its size is a newer minor's, fields appended: its first bytes read)
 * The room's mutations (not playback-scoped: no play_gen):
 *   ROOM_PREVIEW 56 B  +0 u32 seq (!= 0, never repeated by the session)  +4 blob ref look (40; all zero: no look,
 *                      Classic; else the room's subtitle_style.cfg, read before the answer)  +44 u8 profile (1..3)
 *                      +45 u8 plate (< 11)  +46 u8 frame (< 4)  +47 u8 sample (< 5)  +48 i16 font_percent (0 none,
 *                      else 90..150)  +50 i16 position (-32..32, or 1000 none)  +52 u32 reserved (0)
 *   ROOM_STOP     4 B  +0 u32 seq (the last preview of the session)
 * Text fields are NUL-terminated and NUL-padded. */
#ifndef UB_SUBTITLE_WIRE_H
#define UB_SUBTITLE_WIRE_H
#include <stddef.h>
#include <stdint.h>
#include "platform/bus/wire.h"
#include "features/subtitles/model/subtitle_ops.h"
#include "features/subtitles/model/sync_offset.h"

#define UB_SUB_GEN_BYTES      4u
#define UB_SUB_LEVEL_BYTES    8u
#define UB_SUB_SELECT_MIN     5u
#define UB_SUB_SELECT_MAX     (4u + UB_PATH_LIMIT)
#define UB_SUB_EDIT_BYTES     16u
#define UB_SUB_ENC_BYTES      52u
#define UB_SUB_LIST_MIN       8u
#define UB_SUB_LIST_PATH_MAX  240u
#define UB_SUB_LIST_MAX       (8u + UB_SUB_LIST_PATH_MAX)
#define UB_SUB_LISTING_BYTES  4u
#define UB_SUB_PAGE_HDR       12u
#define UB_SUB_STATUS_BYTES   332u
#define UB_SUB_CAT_BYTES      408u
#define UB_SUB_OFFER_BYTES    2248u
#define UB_SUB_MESSAGE_BYTES  128u
#define UB_SUB_CURRENT_LIMIT  255u      /* the playing file's path (the firmware's Open may name one past 250) */
#define UB_SUB_ITEM_PARENT    3u        /* a page item's kind: the synthetic ".." row */

/* STATUS (play_gen first: the generation every mutation names) */
#define UB_SUB_ST_O_GEN        0u
#define UB_SUB_ST_O_FLAGS      4u
#define UB_SUB_ST_O_STATE      8u    /* u8 subtitle_state, u8 display_intent, u8 edit_param, u8 edit_phase */
#define UB_SUB_ST_O_EDIT       12u   /* u32 edit_id, u32 edit_owner (the editing peer's pid) */
#define UB_SUB_ST_O_LEVEL      20u   /* u32 text_level, u32 brightness_percent */
#define UB_SUB_ST_O_SYNC       28u   /* i32 sync_ms, u32 sync_gen */
#define UB_SUB_ST_O_RECOVER    36u   /* u32 recover_engine, u32 recover_session */
#define UB_SUB_ST_O_TEXT       44u   /* u32 text_session, u32 text_encoding */
#define UB_SUB_ST_O_SAVED      52u   /* sync_saved: u32 edit_id, u8 file_key[8], i32 value_ms, u8 saved, u8 reason,
                                      * u16 reserved, u32 media_gen (24 B) */
#define UB_SUB_ST_O_CURRENT    76u
#define UB_SUB_F_ACTIVE        1u    /* an engine runs */
#define UB_SUB_F_ENABLED       2u    /* and shows */
#define UB_SUB_F_BRIGHT_KNOWN  4u
#define UB_SUB_F_BRIGHT_AVAIL  8u    /* a brightness edit can begin */
#define UB_SUB_F_SYNC_WINDOW   16u   /* a live edit of D is open */
#define UB_SUB_F_SYNC_LINES    32u   /* a cue index: Last / Next line now can work */
_Static_assert(UB_SUB_ST_O_CURRENT + UB_PATH_BYTES == UB_SUB_STATUS_BYTES, "STATUS: 332 bytes");
_Static_assert(UB_SUB_ST_O_SAVED + 24u == UB_SUB_ST_O_CURRENT, "STATUS: sync_saved is 24 bytes");
#define UB_SUB_CAT_O_DIR       20u
#define UB_SUB_CAT_O_MESSAGE   276u
#define UB_SUB_CAT_O_KIND      404u
_Static_assert(UB_SUB_CAT_O_MESSAGE + UB_SUB_MESSAGE_BYTES == UB_SUB_CAT_O_KIND && UB_SUB_CAT_O_KIND + 4u == UB_SUB_CAT_BYTES && UB_SUB_CAT_O_DIR + UB_PATH_BYTES == UB_SUB_CAT_O_MESSAGE, "CATALOGUE: 408 bytes");
#define UB_SUB_OF_O_KEY        12u
#define UB_SUB_OF_O_PATH       44u
#define UB_SUB_OF_O_FIELDS     300u
#define UB_SUB_OF_O_CANDS      328u
#define UB_SUB_OF_CAND_BYTES   (8u + UB_ENC_SAMPLE)
_Static_assert(UB_SUB_OF_O_CANDS + UB_ENC_CANDS * UB_SUB_OF_CAND_BYTES == UB_SUB_OFFER_BYTES, "ENC_OFFER: 2248 bytes");
_Static_assert(UB_SUB_OF_O_PATH + UB_PATH_BYTES == UB_SUB_OF_O_FIELDS && UB_SUB_OF_O_FIELDS + 28u == UB_SUB_OF_O_CANDS, "ENC_OFFER layout");
_Static_assert(UB_SUB_OFFER_BYTES <= UB_BUS_FRAME_MAX - UB_BUS_HDR_BYTES && UB_SUB_STATUS_BYTES <= UB_BUS_FRAME_MAX - UB_BUS_HDR_BYTES, "one frame");
_Static_assert(UB_SUB_LIST_MAX <= UB_BUS_QUERY_BODY_MAX && UB_SUB_SELECT_MAX <= UB_BUS_MUTATE_BODY_MAX, "request bounds");

struct ub_sub_sync_saved { uint32_t edit_id; uint8_t file_key[8]; int32_t value_ms; uint8_t saved, reason; uint32_t media_gen; };
struct ub_sub_status {
 uint32_t play_gen, flags;
 uint8_t subtitle_state, display_intent, edit_param, edit_phase;
 uint32_t edit_id, edit_owner, text_level, brightness_percent;
 int32_t sync_ms; uint32_t sync_gen;
 uint32_t recover_engine, recover_session, text_session, text_encoding;
 struct ub_sub_sync_saved saved;
 char current[UB_PATH_BYTES];
};
struct ub_sub_cat { uint32_t rev, list_id, pending_id; int32_t result; uint32_t count; char dir[UB_PATH_BYTES], message[UB_SUB_MESSAGE_BYTES]; uint32_t kind; };
struct ub_sub_edit { uint32_t play_gen, edit, param; int32_t value; };
struct ub_sub_enc { uint32_t play_gen, text_session, record_seq, enc, flags; unsigned char key[32]; };
struct ub_sub_list { uint32_t cursor, rev; char path[UB_SUB_LIST_PATH_MAX + 1u]; };   /* path "" none */

/* ---- text fields: the text up to its NUL, at most limit bytes, the rest of cap zero ---- */
static inline void ub_sub_text_put(uint8_t *o, const char *s, unsigned cap, unsigned limit) {
 unsigned n = 0;
 while (n < limit && s[n]) { o[n] = (uint8_t)s[n]; n++; }
 while (n < cap) o[n++] = 0;
}
/* 0 into s (cap bytes, NUL-terminated); -1 no NUL within limit bytes or not NUL-padded */
static inline int ub_sub_text_get(const uint8_t *b, char *s, unsigned cap, unsigned limit) {
 unsigned n = 0;
 while (n < cap && b[n]) n++;
 if (n > limit || n >= cap) return -1;
 for (unsigned i = n; i < cap; i++) if (b[i]) return -1;
 for (unsigned i = 0; i < n; i++) s[i] = (char)b[i];
 for (unsigned i = n; i < cap; i++) s[i] = 0;
 return 0;
}
/* bytes without a NUL (a path on the wire: SELECT, a LIST's folder, a page item) */
static inline int ub_sub_bytes_ok(const uint8_t *b, unsigned n) {
 for (unsigned i = 0; i < n; i++) if (!b[i]) return 0;
 return 1;
}

/* ---- mutations ---- */
static inline void ub_sub_gen_put(uint8_t o[UB_SUB_GEN_BYTES], uint32_t play_gen) { ub_bus_put32(o, play_gen); }
/* 0; UB_BUS_E_LENGTH */
static inline int ub_sub_gen_get(const uint8_t *b, uint16_t len, uint32_t *play_gen) {
 if (len != UB_SUB_GEN_BYTES || !b) return UB_BUS_E_LENGTH;
 *play_gen = ub_bus_get32(b);
 return 0;
}
static inline void ub_sub_level_put(uint8_t o[UB_SUB_LEVEL_BYTES], uint32_t play_gen, uint32_t level) { ub_bus_put32(o, play_gen); ub_bus_put32(o + 4, level); }
/* 0; UB_BUS_E_LENGTH; -1 a level past 255 */
static inline int ub_sub_level_get(const uint8_t *b, uint16_t len, uint32_t *play_gen, uint32_t *level) {
 if (len != UB_SUB_LEVEL_BYTES || !b) return UB_BUS_E_LENGTH;
 *play_gen = ub_bus_get32(b); *level = ub_bus_get32(b + 4);
 return *level > 255u ? -1 : 0;
}
/* the body's length (0: a path that is empty or past 250 bytes) */
static inline uint16_t ub_sub_select_put(uint8_t o[UB_SUB_SELECT_MAX], uint32_t play_gen, const char *path) {
 unsigned n = 0;
 while (n <= UB_PATH_LIMIT && path[n]) n++;
 if (!n || n > UB_PATH_LIMIT) return 0;
 ub_bus_put32(o, play_gen);
 for (unsigned i = 0; i < n; i++) o[4 + i] = (uint8_t)path[i];
 return (uint16_t)(4u + n);
}
/* 0 (path NUL-terminated in UB_PATH_BYTES); UB_BUS_E_LENGTH; -1 a NUL inside the path */
static inline int ub_sub_select_get(const uint8_t *b, uint16_t len, uint32_t *play_gen, char path[UB_PATH_BYTES]) {
 unsigned n;
 if (len < UB_SUB_SELECT_MIN || len > UB_SUB_SELECT_MAX || !b) return UB_BUS_E_LENGTH;
 n = len - 4u;
 if (!ub_sub_bytes_ok(b + 4, n)) return -1;
 *play_gen = ub_bus_get32(b);
 for (unsigned i = 0; i < n; i++) path[i] = (char)b[4 + i];
 for (unsigned i = n; i < UB_PATH_BYTES; i++) path[i] = 0;
 return 0;
}
static inline void ub_sub_edit_put(uint8_t o[UB_SUB_EDIT_BYTES], const struct ub_sub_edit *e) {
 ub_bus_put32(o, e->play_gen); ub_bus_put32(o + 4, e->edit); ub_bus_put16(o + 8, (uint16_t)e->param); ub_bus_put16(o + 10, 0);
 ub_bus_put32(o + 12, (uint32_t)e->value);
}
/* 0; UB_BUS_E_LENGTH; -1 edit 0, an unknown param or a reserved bit set */
static inline int ub_sub_edit_get(const uint8_t *b, uint16_t len, struct ub_sub_edit *e) {
 if (len != UB_SUB_EDIT_BYTES || !b) return UB_BUS_E_LENGTH;
 e->play_gen = ub_bus_get32(b); e->edit = ub_bus_get32(b + 4); e->param = ub_bus_get16(b + 8);
 e->value = (int32_t)ub_bus_get32(b + 12);
 return !e->edit || e->param >= UB_LIVE_END || ub_bus_get16(b + 10) ? -1 : 0;
}
/* the coalescing key of an edit's PREVIEW (edit id and parameter; never 0): one bit holds the parameter */
_Static_assert(UB_LIVE_END <= 2, "the PREVIEW coalescing key holds the edit parameter in one bit");
static inline uint32_t ub_sub_edit_key(uint32_t edit, uint32_t param) { return (edit << 1) | (param & 1u) | 0x80000000u; }
static inline void ub_sub_enc_put(uint8_t o[UB_SUB_ENC_BYTES], const struct ub_sub_enc *e) {
 ub_bus_put32(o, e->play_gen); ub_bus_put32(o + 4, e->text_session); ub_bus_put32(o + 8, e->record_seq);
 ub_bus_put32(o + 12, e->enc); ub_bus_put32(o + 16, e->flags);
 for (unsigned i = 0; i < 32u; i++) o[20 + i] = e->key[i];
}
/* 0; UB_BUS_E_LENGTH; -1 an unknown flag or no session */
static inline int ub_sub_enc_get(const uint8_t *b, uint16_t len, struct ub_sub_enc *e) {
 if (len != UB_SUB_ENC_BYTES || !b) return UB_BUS_E_LENGTH;
 e->play_gen = ub_bus_get32(b); e->text_session = ub_bus_get32(b + 4); e->record_seq = ub_bus_get32(b + 8);
 e->enc = ub_bus_get32(b + 12); e->flags = ub_bus_get32(b + 16);
 for (unsigned i = 0; i < 32u; i++) e->key[i] = b[20 + i];
 return (e->flags & ~UB_ENC_SET_ASKED) || !e->text_session ? -1 : 0;
}

/* ---- LIST, LIST_FLAT ---- */
/* the request's length (0: a path past 240 bytes, or a path with a page position) */
static inline uint16_t ub_sub_list_put(uint8_t o[UB_SUB_LIST_MAX], const struct ub_sub_list *q) {
 unsigned n = 0;
 while (n <= UB_SUB_LIST_PATH_MAX && q->path[n]) n++;
 if (n > UB_SUB_LIST_PATH_MAX || (n && (q->cursor || q->rev))) return 0;
 ub_bus_put32(o, q->cursor); ub_bus_put32(o + 4, q->rev);
 for (unsigned i = 0; i < n; i++) o[8 + i] = (uint8_t)q->path[i];
 return (uint16_t)(8u + n);
}
/* 0; UB_BUS_E_LENGTH; -1 a NUL in the path, or a path with a page position */
static inline int ub_sub_list_get(const uint8_t *b, uint16_t len, struct ub_sub_list *q) {
 unsigned n;
 if (len < UB_SUB_LIST_MIN || len > UB_SUB_LIST_MAX || !b) return UB_BUS_E_LENGTH;
 n = len - 8u;
 q->cursor = ub_bus_get32(b); q->rev = ub_bus_get32(b + 4);
 if (!ub_sub_bytes_ok(b + 8, n) || (n && (q->cursor || q->rev))) return -1;
 for (unsigned i = 0; i < n; i++) q->path[i] = (char)b[8 + i];
 for (unsigned i = n; i <= UB_SUB_LIST_PATH_MAX; i++) q->path[i] = 0;
 return 0;
}
/* one page item; the bytes written (0: it does not fit in room, or a path that is empty or past 250 bytes) */
static inline unsigned ub_sub_item_put(uint8_t *o, unsigned room, const struct ub_item *it) {
 unsigned n = 0;
 uint8_t kind = it->kind == UB_KIND_DIR ? (it->name[0] == '.' && it->name[1] == '.' && !it->name[2] ? UB_SUB_ITEM_PARENT : UB_KIND_DIR) : UB_KIND_FILE;
 while (n <= UB_PATH_LIMIT && it->path[n]) n++;
 if (!n || n > UB_PATH_LIMIT || room < 2u + n) return 0;
 o[0] = kind; o[1] = (uint8_t)n;
 for (unsigned i = 0; i < n; i++) o[2 + i] = (uint8_t)it->path[i];
 return 2u + n;
}
/* one page item from b (room bytes left); the bytes read, 0 malformed (a kind or length out of range, a NUL) */
static inline unsigned ub_sub_item_get(const uint8_t *b, unsigned room, struct ub_item *it) {
 unsigned n, s;
 if (room < 2u) return 0;
 n = b[1];
 if (!b[0] || b[0] > UB_SUB_ITEM_PARENT || !n || n > UB_PATH_LIMIT || room < 2u + n || !ub_sub_bytes_ok(b + 2, n)) return 0;
 it->kind = b[0] == UB_KIND_FILE ? UB_KIND_FILE : UB_KIND_DIR;
 for (unsigned i = 0; i < n; i++) it->path[i] = (char)b[2 + i];
 for (unsigned i = n; i < UB_PATH_BYTES; i++) it->path[i] = 0;
 for (unsigned i = 0; i < UB_NAME_BYTES; i++) it->name[i] = 0;
 if (b[0] == UB_SUB_ITEM_PARENT) { it->name[0] = '.'; it->name[1] = '.'; return 2u + n; }
 s = n;
 while (s && it->path[s - 1u] != '/') s--;
 for (unsigned i = 0; s + i < n && i + 1u < UB_NAME_BYTES; i++) it->name[i] = it->path[s + i];
 return 2u + n;
}

/* ---- STATUS ---- */
static inline void ub_sub_status_put(uint8_t o[UB_SUB_STATUS_BYTES], const struct ub_sub_status *s) {
 ub_bus_put32(o + UB_SUB_ST_O_GEN, s->play_gen); ub_bus_put32(o + UB_SUB_ST_O_FLAGS, s->flags);
 o[UB_SUB_ST_O_STATE] = s->subtitle_state; o[UB_SUB_ST_O_STATE + 1] = s->display_intent;
 o[UB_SUB_ST_O_STATE + 2] = s->edit_param; o[UB_SUB_ST_O_STATE + 3] = s->edit_phase;
 ub_bus_put32(o + UB_SUB_ST_O_EDIT, s->edit_id); ub_bus_put32(o + UB_SUB_ST_O_EDIT + 4, s->edit_owner);
 ub_bus_put32(o + UB_SUB_ST_O_LEVEL, s->text_level); ub_bus_put32(o + UB_SUB_ST_O_LEVEL + 4, s->brightness_percent);
 ub_bus_put32(o + UB_SUB_ST_O_SYNC, (uint32_t)s->sync_ms); ub_bus_put32(o + UB_SUB_ST_O_SYNC + 4, s->sync_gen);
 ub_bus_put32(o + UB_SUB_ST_O_RECOVER, s->recover_engine); ub_bus_put32(o + UB_SUB_ST_O_RECOVER + 4, s->recover_session);
 ub_bus_put32(o + UB_SUB_ST_O_TEXT, s->text_session); ub_bus_put32(o + UB_SUB_ST_O_TEXT + 4, s->text_encoding);
 ub_bus_put32(o + UB_SUB_ST_O_SAVED, s->saved.edit_id);
 for (unsigned i = 0; i < 8u; i++) o[UB_SUB_ST_O_SAVED + 4 + i] = s->saved.file_key[i];
 ub_bus_put32(o + UB_SUB_ST_O_SAVED + 12, (uint32_t)s->saved.value_ms);
 o[UB_SUB_ST_O_SAVED + 16] = s->saved.saved; o[UB_SUB_ST_O_SAVED + 17] = s->saved.reason;
 ub_bus_put16(o + UB_SUB_ST_O_SAVED + 18, 0); ub_bus_put32(o + UB_SUB_ST_O_SAVED + 20, s->saved.media_gen);
 ub_sub_text_put(o + UB_SUB_ST_O_CURRENT, s->current, UB_PATH_BYTES, UB_SUB_CURRENT_LIMIT);
}
/* 0; UB_BUS_E_LENGTH shorter than v1; -1 malformed (a value out of its range, a reserved word, the path).
 * Unknown flag bits are ignored. */
static inline int ub_sub_status_get(const uint8_t *b, uint16_t len, struct ub_sub_status *s) {
 if (len < UB_SUB_STATUS_BYTES || !b) return UB_BUS_E_LENGTH;
 s->play_gen = ub_bus_get32(b + UB_SUB_ST_O_GEN); s->flags = ub_bus_get32(b + UB_SUB_ST_O_FLAGS);
 s->subtitle_state = b[UB_SUB_ST_O_STATE]; s->display_intent = b[UB_SUB_ST_O_STATE + 1];
 s->edit_param = b[UB_SUB_ST_O_STATE + 2]; s->edit_phase = b[UB_SUB_ST_O_STATE + 3];
 s->edit_id = ub_bus_get32(b + UB_SUB_ST_O_EDIT); s->edit_owner = ub_bus_get32(b + UB_SUB_ST_O_EDIT + 4);
 s->text_level = ub_bus_get32(b + UB_SUB_ST_O_LEVEL); s->brightness_percent = ub_bus_get32(b + UB_SUB_ST_O_LEVEL + 4);
 s->sync_ms = (int32_t)ub_bus_get32(b + UB_SUB_ST_O_SYNC); s->sync_gen = ub_bus_get32(b + UB_SUB_ST_O_SYNC + 4);
 s->recover_engine = ub_bus_get32(b + UB_SUB_ST_O_RECOVER); s->recover_session = ub_bus_get32(b + UB_SUB_ST_O_RECOVER + 4);
 s->text_session = ub_bus_get32(b + UB_SUB_ST_O_TEXT); s->text_encoding = ub_bus_get32(b + UB_SUB_ST_O_TEXT + 4);
 s->saved.edit_id = ub_bus_get32(b + UB_SUB_ST_O_SAVED);
 for (unsigned i = 0; i < 8u; i++) s->saved.file_key[i] = b[UB_SUB_ST_O_SAVED + 4 + i];
 s->saved.value_ms = (int32_t)ub_bus_get32(b + UB_SUB_ST_O_SAVED + 12);
 s->saved.saved = b[UB_SUB_ST_O_SAVED + 16]; s->saved.reason = b[UB_SUB_ST_O_SAVED + 17];
 s->saved.media_gen = ub_bus_get32(b + UB_SUB_ST_O_SAVED + 20);
 if (ub_bus_get16(b + UB_SUB_ST_O_SAVED + 18)) return -1;
 if (s->subtitle_state >= UB_SUBTITLE_STATE_END || s->display_intent >= UB_DISPLAY_INTENT_END || s->edit_param >= UB_LIVE_END ||
     s->edit_phase >= UB_SUB_PHASE_END || s->text_level > 255u || s->brightness_percent > 100u || !ub_sync_valid(s->sync_ms) ||
     s->recover_engine >= UB_RECOVER_END || (s->edit_phase && !s->edit_id) || s->saved.saved > UB_SYNC_SAVE_MAX) return -1;
 return ub_sub_text_get(b + UB_SUB_ST_O_CURRENT, s->current, UB_PATH_BYTES, UB_SUB_CURRENT_LIMIT);
}

/* ---- CATALOGUE ---- */
static inline void ub_sub_cat_put(uint8_t o[UB_SUB_CAT_BYTES], const struct ub_sub_cat *c) {
 ub_bus_put32(o, c->rev); ub_bus_put32(o + 4, c->list_id); ub_bus_put32(o + 8, c->pending_id);
 ub_bus_put32(o + 12, (uint32_t)c->result); ub_bus_put32(o + 16, c->count);
 ub_sub_text_put(o + UB_SUB_CAT_O_DIR, c->dir, UB_PATH_BYTES, UB_PATH_LIMIT);
 ub_sub_text_put(o + UB_SUB_CAT_O_MESSAGE, c->message, UB_SUB_MESSAGE_BYTES, UB_SUB_MESSAGE_BYTES - 1u);
 ub_bus_put32(o + UB_SUB_CAT_O_KIND, c->kind);
}
/* 0; UB_BUS_E_LENGTH; -1 malformed (a count past 64, a negative result, a kind past its end, a text field) */
static inline int ub_sub_cat_get(const uint8_t *b, uint16_t len, struct ub_sub_cat *c) {
 if (len < UB_SUB_CAT_BYTES || !b) return UB_BUS_E_LENGTH;
 c->rev = ub_bus_get32(b); c->list_id = ub_bus_get32(b + 4); c->pending_id = ub_bus_get32(b + 8);
 c->result = (int32_t)ub_bus_get32(b + 12); c->count = ub_bus_get32(b + 16); c->kind = ub_bus_get32(b + UB_SUB_CAT_O_KIND);
 if (c->count > UB_MAX_ITEMS || c->result < 0 || c->kind >= UB_LIST_KIND_END) return -1;
 if (ub_sub_text_get(b + UB_SUB_CAT_O_DIR, c->dir, UB_PATH_BYTES, UB_PATH_LIMIT)) return -1;
 return ub_sub_text_get(b + UB_SUB_CAT_O_MESSAGE, c->message, UB_SUB_MESSAGE_BYTES, UB_SUB_MESSAGE_BYTES - 1u);
}

/* ---- ENC_OFFER ---- */
static inline void ub_sub_offer_put(uint8_t o[UB_SUB_OFFER_BYTES], uint32_t play_gen, const struct ub_enc_choice *r) {
 unsigned count = r->count <= UB_ENC_CANDS ? r->count : UB_ENC_CANDS;
 ub_bus_put32(o, play_gen); ub_bus_put32(o + 4, r->seq); ub_bus_put32(o + 8, r->session);
 for (unsigned i = 0; i < 32u; i++) o[UB_SUB_OF_O_KEY + i] = r->key[i];
 ub_sub_text_put(o + UB_SUB_OF_O_PATH, r->path, UB_PATH_BYTES, UB_PATH_BYTES - 1u);
 ub_bus_put32(o + UB_SUB_OF_O_FIELDS, r->detected); ub_bus_put32(o + UB_SUB_OF_O_FIELDS + 4, r->confidence);
 ub_bus_put32(o + UB_SUB_OF_O_FIELDS + 8, r->chosen); ub_bus_put32(o + UB_SUB_OF_O_FIELDS + 12, r->flags);
 ub_bus_put32(o + UB_SUB_OF_O_FIELDS + 16, count); ub_bus_put32(o + UB_SUB_OF_O_FIELDS + 20, r->asked);
 ub_bus_put32(o + UB_SUB_OF_O_FIELDS + 24, r->sample_line);
 for (unsigned i = 0; i < UB_ENC_CANDS; i++) {
  uint8_t *c = o + UB_SUB_OF_O_CANDS + i * UB_SUB_OF_CAND_BYTES;
  ub_bus_put32(c, i < count ? r->cand[i].enc : 0); ub_bus_put32(c + 4, i < count ? r->cand[i].score : 0);
  ub_sub_text_put(c + 8, i < count ? r->cand[i].sample : "", UB_ENC_SAMPLE, UB_ENC_SAMPLE - 1u);
 }
}
/* 0; UB_BUS_E_LENGTH; -1 malformed (counts past their bounds, a text field) */
static inline int ub_sub_offer_get(const uint8_t *b, uint16_t len, uint32_t *play_gen, struct ub_enc_choice *r) {
 if (len < UB_SUB_OFFER_BYTES || !b) return UB_BUS_E_LENGTH;
 *play_gen = ub_bus_get32(b); r->seq = ub_bus_get32(b + 4); r->session = ub_bus_get32(b + 8);
 for (unsigned i = 0; i < 32u; i++) r->key[i] = b[UB_SUB_OF_O_KEY + i];
 if (ub_sub_text_get(b + UB_SUB_OF_O_PATH, r->path, UB_PATH_BYTES, UB_PATH_BYTES - 1u)) return -1;
 r->detected = ub_bus_get32(b + UB_SUB_OF_O_FIELDS); r->confidence = ub_bus_get32(b + UB_SUB_OF_O_FIELDS + 4);
 r->chosen = ub_bus_get32(b + UB_SUB_OF_O_FIELDS + 8); r->flags = ub_bus_get32(b + UB_SUB_OF_O_FIELDS + 12);
 r->count = ub_bus_get32(b + UB_SUB_OF_O_FIELDS + 16); r->asked = ub_bus_get32(b + UB_SUB_OF_O_FIELDS + 20);
 r->sample_line = ub_bus_get32(b + UB_SUB_OF_O_FIELDS + 24);
 if (r->count > UB_ENC_CANDS || r->asked > UB_ENC_ASKED || r->asked > r->count || r->confidence > 100u) return -1;
 for (unsigned i = 0; i < UB_ENC_CANDS; i++) {
  const uint8_t *c = b + UB_SUB_OF_O_CANDS + i * UB_SUB_OF_CAND_BYTES;
  r->cand[i].enc = ub_bus_get32(c); r->cand[i].score = ub_bus_get32(c + 4);
  if (ub_sub_text_get(c + 8, r->cand[i].sample, UB_ENC_SAMPLE, UB_ENC_SAMPLE - 1u)) return -1;
 }
 return 0;
}
/* ---- the room ---- */
#define UB_SUB_ROOM_PREVIEW_BYTES 56u
#define UB_SUB_ROOM_STOP_BYTES    4u
#define UB_SUB_ROOM_ENGINE_BYTES  12u
#define UB_SUB_ROOM_SHOWN_BYTES   12u
_Static_assert(UB_SUB_ROOM_PREVIEW_BYTES <= UB_BUS_MUTATE_BODY_MAX, "request bounds");
struct ub_sub_room_preview {
 uint32_t seq;
 struct ub_bus_blob_ref look;
 uint8_t profile, plate, frame, sample;
 int16_t font_percent, position;
};
struct ub_sub_room_engine { uint8_t profile, subtitles, canvas; uint32_t style_epoch, style_generation; };
struct ub_sub_room_shown { uint32_t session, seq, render_us; };
static inline void ub_sub_room_preview_put(uint8_t o[UB_SUB_ROOM_PREVIEW_BYTES], const struct ub_sub_room_preview *p) {
 ub_bus_put32(o, p->seq);
 for (unsigned i = 0; i < 32u; i++) o[4 + i] = p->look.sha256[i];
 ub_bus_put32(o + 36, p->look.size); ub_bus_put32(o + 40, p->look.reserved);
 o[44] = p->profile; o[45] = p->plate; o[46] = p->frame; o[47] = p->sample;
 ub_bus_put16(o + 48, (uint16_t)p->font_percent); ub_bus_put16(o + 50, (uint16_t)p->position); ub_bus_put32(o + 52, 0);
}
/* 0; UB_BUS_E_LENGTH; -1 seq 0, a fact out of its range, a look ref with reserved bits, or a reserved byte set (the
 * blob's own checks are the reader's, blob.h) */
static inline int ub_sub_room_preview_get(const uint8_t *b, uint16_t len, struct ub_sub_room_preview *p) {
 for (uint8_t *z = (uint8_t *)p, *e = z + sizeof *p; z < e; z++) *z = 0;
 if (len != UB_SUB_ROOM_PREVIEW_BYTES || !b) return UB_BUS_E_LENGTH;
 p->seq = ub_bus_get32(b);
 for (unsigned i = 0; i < 32u; i++) p->look.sha256[i] = b[4 + i];
 p->look.size = ub_bus_get32(b + 36); p->look.reserved = ub_bus_get32(b + 40);
 p->profile = b[44]; p->plate = b[45]; p->frame = b[46]; p->sample = b[47];
 p->font_percent = (int16_t)ub_bus_get16(b + 48); p->position = (int16_t)ub_bus_get16(b + 50);
 if (!p->seq || p->look.reserved || ub_bus_get32(b + 52)) return -1;
 if (p->profile < UB_SUB_RP_SDR || p->profile >= UB_SUB_RP_END || p->plate >= UB_SUB_ROOM_PLATES || p->frame >= UB_SUB_ROOM_FRAMES ||
     p->sample >= UB_SUB_ROOM_SAMPLES) return -1;
 if (p->font_percent && (p->font_percent < 90 || p->font_percent > 150)) return -1;
 if (p->position != UB_SUB_ROOM_NO_POSITION && (p->position < -32 || p->position > 32)) return -1;
 return 0;
}
static inline void ub_sub_room_stop_put(uint8_t o[UB_SUB_ROOM_STOP_BYTES], uint32_t seq) { ub_bus_put32(o, seq); }
/* 0; UB_BUS_E_LENGTH; -1 seq 0 */
static inline int ub_sub_room_stop_get(const uint8_t *b, uint16_t len, uint32_t *seq) {
 *seq = 0;
 if (len != UB_SUB_ROOM_STOP_BYTES || !b) return UB_BUS_E_LENGTH;
 *seq = ub_bus_get32(b);
 return *seq ? 0 : -1;
}
static inline void ub_sub_room_engine_put(uint8_t o[UB_SUB_ROOM_ENGINE_BYTES], const struct ub_sub_room_engine *e) {
 o[0] = e->profile; o[1] = e->subtitles; o[2] = e->canvas; o[3] = 0;
 ub_bus_put32(o + 4, e->style_epoch); ub_bus_put32(o + 8, e->style_generation);
}
/* 0; UB_BUS_E_LENGTH (shorter; a longer body is a newer minor's: its first 12 bytes read); -1 a value out of range */
static inline int ub_sub_room_engine_get(const uint8_t *b, uint16_t len, struct ub_sub_room_engine *e) {
 for (uint8_t *z = (uint8_t *)e, *x = z + sizeof *e; z < x; z++) *z = 0;
 if (len < UB_SUB_ROOM_ENGINE_BYTES || !b) return UB_BUS_E_LENGTH;
 e->profile = b[0]; e->subtitles = b[1]; e->canvas = b[2];
 e->style_epoch = ub_bus_get32(b + 4); e->style_generation = ub_bus_get32(b + 8);
 return e->profile >= UB_SUB_RP_END || e->subtitles >= UB_SUB_RS_END || e->canvas > 1u || b[3] ? -1 : 0;
}
static inline void ub_sub_room_shown_put(uint8_t o[UB_SUB_ROOM_SHOWN_BYTES], const struct ub_sub_room_shown *s) {
 ub_bus_put32(o, s->session); ub_bus_put32(o + 4, s->seq); ub_bus_put32(o + 8, s->render_us);
}
/* 0; UB_BUS_E_LENGTH (shorter); -1 a half identity (the empty record, all zero, or both session and seq nonzero) */
static inline int ub_sub_room_shown_get(const uint8_t *b, uint16_t len, struct ub_sub_room_shown *s) {
 s->session = s->seq = s->render_us = 0;
 if (len < UB_SUB_ROOM_SHOWN_BYTES || !b) return UB_BUS_E_LENGTH;
 s->session = ub_bus_get32(b); s->seq = ub_bus_get32(b + 4); s->render_us = ub_bus_get32(b + 8);
 if (!s->session != !s->seq || (!s->session && s->render_us)) { s->session = s->seq = s->render_us = 0; return -1; }
 return 0;
}
#endif
