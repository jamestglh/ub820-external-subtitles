/* SYS_BDPLAY_HINT (0x0120, platform/bus/ops.h): bdplay's start-up hint on engage.sock.
 * A QUERY of role BDPLAY (CTL for diagnostics), answered by engage's subtitles module from RAM.
 *
 * Request, 6 bytes (below the client's 8-byte paged-walk threshold):
 *   +0 u16 version_flags   bits 0-3 version (1); bit 15 Open evidence: the request is the claim of the natural
 *                          Open of life_gen; else a refresh. Other bits 0.
 *   +2 u32 life_gen        the controller's playback generation (0: none adopted yet)
 * Answer, 592 bytes (v1; fields are only appended):
 *   +0   u32 known         bit0 disc identified, bit1 SUBMEM view current, bit2 CONFIG view current,
 *                          bit3 brightness_percent valid; unknown bits ignored
 *   +4   u32 disc_flags    UB_HINT_D_START_DIR | AUTOLOAD | MEMORY
 *   +8   char disc_id[32]  32 lowercase hex digits, no NUL (ub_disc_id's text); all zero bytes = unknown
 *   +40  i32 sync_ms       the disc memory's D for autoload (sync_offset.h range)
 *   +44  i32 start_on      -1 unknown, 0 Off, 1 On: the playback's initial intent (play_dat b5)
 *   +48  i32 start_code, +52 start_sync, +56 start_position, +60 start_size   (play_dat b4, b3, b0, b2)
 *   +64  u32 precision_on  1 the clock lane allowed (module option precision), 0 whole seconds only
 *   +68  u32 life_gen      the request's, echoed
 *   +72  u32 brightness_percent   0..100, valid with known bit3
 *   +76  u32 reserved      0
 *   +80  char start_dir[256], +336 char autoload[256]   NUL-terminated, NUL-padded, at most 250 bytes used
 * Little-endian, byte by byte (any alignment), pure, no division. The wire grammar is checked here (lengths,
 * NUL, the id's digits, ranges); what a path may name is the consumer's (the controller's USB path rules). The
 * disc id text has one grammar for the wire and the stick's sub/ub820_subtitles.cfg: ub_disc_id_text_ok.
 */
#ifndef UB_BDPLAY_WIRE_H
#define UB_BDPLAY_WIRE_H
#include <stddef.h>
#include <stdint.h>
#include "platform/bus/wire.h"
#include "features/subtitles/model/sync_offset.h"

#define UB_BDPLAY_HINT_VERSION     1u
#define UB_BDPLAY_HINT_REQ_BYTES   6u
#define UB_BDPLAY_HINT_BYTES       592u
#define UB_BDPLAY_HINT_F_OPEN      0x8000u   /* version_flags bit 15: Open evidence */
#define UB_BDPLAY_HINT_VERSION_MASK 0x000fu
#define UB_HINT_K_DISC        1u   /* known: disc identified */
#define UB_HINT_K_SUBMEM      2u   /* known: the SUBMEM view is the stick that is in */
#define UB_HINT_K_CONFIG      4u   /* known: the CONFIG view is current */
#define UB_HINT_K_BRIGHTNESS  8u   /* known: brightness_percent valid */
#define UB_HINT_D_START_DIR   1u   /* disc_flags: start_dir is the browser's first folder */
#define UB_HINT_D_AUTOLOAD    2u   /* disc_flags: autoload is the disc's remembered file, sync_ms its D */
#define UB_HINT_D_MEMORY      4u   /* disc_flags: the disc memory follows this playback (an id, memory=on) */
#define UB_HINT_PATH_BYTES    256u
#define UB_HINT_PATH_LIMIT    250u

/* offsets */
#define UB_HINT_O_KNOWN      0u
#define UB_HINT_O_FLAGS      4u
#define UB_HINT_O_DISC_ID    8u
#define UB_HINT_O_SYNC_MS    40u
#define UB_HINT_O_START_ON   44u
#define UB_HINT_O_CODE       48u
#define UB_HINT_O_SYNC       52u
#define UB_HINT_O_POSITION   56u
#define UB_HINT_O_SIZE       60u
#define UB_HINT_O_PRECISION  64u
#define UB_HINT_O_LIFE_GEN   68u
#define UB_HINT_O_BRIGHTNESS 72u
#define UB_HINT_O_RESERVED   76u
#define UB_HINT_O_START_DIR  80u
#define UB_HINT_O_AUTOLOAD   336u
_Static_assert(UB_HINT_O_START_DIR + 2u * UB_HINT_PATH_BYTES == UB_BDPLAY_HINT_BYTES, "hint answer: 592 bytes");
_Static_assert(UB_HINT_O_AUTOLOAD == UB_HINT_O_START_DIR + UB_HINT_PATH_BYTES, "hint answer: autoload after start_dir");
_Static_assert(UB_HINT_O_DISC_ID + 32u == UB_HINT_O_SYNC_MS && UB_HINT_O_RESERVED + 4u == UB_HINT_O_START_DIR, "hint answer layout");
_Static_assert(UB_BDPLAY_HINT_REQ_BYTES < 8u && UB_BDPLAY_HINT_REQ_BYTES <= UB_BUS_QUERY_BODY_MAX, "hint request: never a paged walk");
_Static_assert(UB_BDPLAY_HINT_BYTES <= UB_BUS_FRAME_MAX - UB_BUS_HDR_BYTES, "hint answer: one frame");

struct ub_bdplay_hint_req { uint16_t flags; uint32_t life_gen; };   /* flags: version_flags without the version */
struct ub_bdplay_hint {
 uint32_t known, disc_flags;
 char disc_id[33];          /* the text and a NUL; "" unknown */
 int32_t sync_ms, start_on, start_code, start_sync, start_position, start_size;
 uint32_t precision_on, life_gen, brightness_percent;
 char start_dir[UB_HINT_PATH_BYTES], autoload[UB_HINT_PATH_BYTES];
};

/* The disc id text: 32 lowercase hex digits (s holds at least 32 bytes; no terminator is looked at). */
static inline int ub_disc_id_text_ok(const char *s) {
 for (unsigned i = 0; i < 32u; i++) if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
 return 1;
}

static inline void ub_bdplay_hint_req_put(uint8_t o[UB_BDPLAY_HINT_REQ_BYTES], const struct ub_bdplay_hint_req *r) {
 ub_bus_put16(o, (uint16_t)((r->flags & UB_BDPLAY_HINT_F_OPEN) | UB_BDPLAY_HINT_VERSION));
 ub_bus_put32(o + 2, r->life_gen);
}
/* 0; UB_BUS_E_LENGTH a length other than 6; UB_BUS_E_VERSION another version; -1 a reserved bit set */
static inline int ub_bdplay_hint_req_get(const uint8_t *b, uint16_t len, struct ub_bdplay_hint_req *r) {
 uint16_t v;
 if (len != UB_BDPLAY_HINT_REQ_BYTES || !b) return UB_BUS_E_LENGTH;
 v = ub_bus_get16(b);
 if ((v & UB_BDPLAY_HINT_VERSION_MASK) != UB_BDPLAY_HINT_VERSION) return UB_BUS_E_VERSION;
 if (v & (uint16_t)~(UB_BDPLAY_HINT_VERSION_MASK | UB_BDPLAY_HINT_F_OPEN)) return -1;
 r->flags = (uint16_t)(v & UB_BDPLAY_HINT_F_OPEN);
 r->life_gen = ub_bus_get32(b + 2);
 return 0;
}

/* a path field: its text up to the NUL, at most 250 bytes, the rest of the 256 zero */
static inline void ub_hint_path_put(uint8_t *o, const char *s) {
 unsigned n = 0;
 while (n < UB_HINT_PATH_LIMIT && s[n]) { o[n] = (uint8_t)s[n]; n++; }
 while (n < UB_HINT_PATH_BYTES) o[n++] = 0;
}
static inline int ub_hint_path_get(const uint8_t *b, char *s) {
 unsigned n = 0;
 while (n < UB_HINT_PATH_BYTES && b[n]) n++;
 if (n > UB_HINT_PATH_LIMIT) return -1;   /* no NUL within 250 bytes */
 for (unsigned i = n; i < UB_HINT_PATH_BYTES; i++) if (b[i]) return -1;   /* NUL-padded */
 for (unsigned i = 0; i < n; i++) s[i] = (char)b[i];
 for (unsigned i = n; i < UB_HINT_PATH_BYTES; i++) s[i] = 0;
 return 0;
}
/* The answer from h (paths cut at 250 bytes; an id that is not 32 lowercase hex digits goes as unknown). */
static inline void ub_bdplay_hint_put(uint8_t o[UB_BDPLAY_HINT_BYTES], const struct ub_bdplay_hint *h) {
 int id = ub_disc_id_text_ok(h->disc_id);
 ub_bus_put32(o + UB_HINT_O_KNOWN, h->known);
 ub_bus_put32(o + UB_HINT_O_FLAGS, h->disc_flags);
 for (unsigned i = 0; i < 32u; i++) o[UB_HINT_O_DISC_ID + i] = id ? (uint8_t)h->disc_id[i] : 0;
 ub_bus_put32(o + UB_HINT_O_SYNC_MS, (uint32_t)h->sync_ms);
 ub_bus_put32(o + UB_HINT_O_START_ON, (uint32_t)h->start_on);
 ub_bus_put32(o + UB_HINT_O_CODE, (uint32_t)h->start_code);
 ub_bus_put32(o + UB_HINT_O_SYNC, (uint32_t)h->start_sync);
 ub_bus_put32(o + UB_HINT_O_POSITION, (uint32_t)h->start_position);
 ub_bus_put32(o + UB_HINT_O_SIZE, (uint32_t)h->start_size);
 ub_bus_put32(o + UB_HINT_O_PRECISION, h->precision_on);
 ub_bus_put32(o + UB_HINT_O_LIFE_GEN, h->life_gen);
 ub_bus_put32(o + UB_HINT_O_BRIGHTNESS, h->brightness_percent);
 ub_bus_put32(o + UB_HINT_O_RESERVED, 0);
 ub_hint_path_put(o + UB_HINT_O_START_DIR, h->start_dir);
 ub_hint_path_put(o + UB_HINT_O_AUTOLOAD, h->autoload);
}
/* 0; UB_BUS_E_LENGTH shorter than v1 (treated as "no hint"); -1 malformed (an id neither 32
 * lowercase hex digits nor all zero, a nonzero reserved word, an unterminated or unpadded path, a value outside its range, a flag that
 * needs a field the answer does not carry). Longer answers (a later minor's appended fields) are accepted. */
static inline int ub_bdplay_hint_get(const uint8_t *b, uint16_t len, struct ub_bdplay_hint *h) {
 int zero = 1;
 if (len < UB_BDPLAY_HINT_BYTES || !b) return UB_BUS_E_LENGTH;
 h->known = ub_bus_get32(b + UB_HINT_O_KNOWN);
 h->disc_flags = ub_bus_get32(b + UB_HINT_O_FLAGS);
 for (unsigned i = 0; i < 32u; i++) { h->disc_id[i] = (char)b[UB_HINT_O_DISC_ID + i]; if (b[UB_HINT_O_DISC_ID + i]) zero = 0; }
 h->disc_id[32] = 0;
 if (zero) h->disc_id[0] = 0;
 else if (!ub_disc_id_text_ok(h->disc_id)) return -1;
 h->sync_ms = (int32_t)ub_bus_get32(b + UB_HINT_O_SYNC_MS);
 h->start_on = (int32_t)ub_bus_get32(b + UB_HINT_O_START_ON);
 h->start_code = (int32_t)ub_bus_get32(b + UB_HINT_O_CODE);
 h->start_sync = (int32_t)ub_bus_get32(b + UB_HINT_O_SYNC);
 h->start_position = (int32_t)ub_bus_get32(b + UB_HINT_O_POSITION);
 h->start_size = (int32_t)ub_bus_get32(b + UB_HINT_O_SIZE);
 h->precision_on = ub_bus_get32(b + UB_HINT_O_PRECISION);
 h->life_gen = ub_bus_get32(b + UB_HINT_O_LIFE_GEN);
 h->brightness_percent = ub_bus_get32(b + UB_HINT_O_BRIGHTNESS);
 if (ub_bus_get32(b + UB_HINT_O_RESERVED)) return -1;   /* v1's reserved word */
 if (ub_hint_path_get(b + UB_HINT_O_START_DIR, h->start_dir) || ub_hint_path_get(b + UB_HINT_O_AUTOLOAD, h->autoload)) return -1;
 if (!ub_sync_valid(h->sync_ms) || h->start_on < -1 || h->start_on > 1 || h->start_code < 0 || h->start_code > 1 ||
     h->start_sync < -UB_SYNC_LEGACY_MAX_S || h->start_sync > UB_SYNC_LEGACY_MAX_S || h->start_position < -128 || h->start_position > 127 ||
     h->start_size < 0 || h->start_size > 2 || h->precision_on > 1u) return -1;
 if (((h->known & UB_HINT_K_BRIGHTNESS) && h->brightness_percent > 100u) ||
     ((h->disc_flags & UB_HINT_D_START_DIR) && !h->start_dir[0]) || ((h->disc_flags & UB_HINT_D_AUTOLOAD) && !h->autoload[0]) ||
     ((h->disc_flags & UB_HINT_D_MEMORY) && !h->disc_id[0]) || ((h->known & UB_HINT_K_DISC) && !h->disc_id[0])) return -1;
 return 0;
}

/* ---- the learned facts and the user's sync save (STORE_STAGE_SUBMEM, STORE_COMMIT_SUBMEM)
 * and the encoding choice (STORE_STAGE_ENC, STORE_GET(ENCODINGS)) ----------------------------------------
 * The delta after the store's 32-byte commit header (platform/store/store_wire.h). It carries the EVENT: the
 * domain owner in engage applies its learning rules (subtitle_memory.h) to its own record; every event is absolute
 * and idempotent, so a delta applied twice gives the same record.
 * SUBMEM, 556 bytes:
 *   +0   char disc_id[32]   32 lowercase hex digits, no NUL; all zero = none (LAST_DIR only)
 *   +32  u32 set_mask       UB_SUBMEM_SEL | DISPLAY | SYNC | LAST_DIR, at least one, no other bit
 *   +36  u8  kind           SEL: UB_SUB_KIND_* (DEFAULT, CHOSEN, REMEMBERED), else 0
 *   +37  i8  display        DISPLAY: 0 Off, 1 On, else 0
 *   +38  u16 reserved       0
 *   +40  i32 sync_ms        SYNC: D for file (sync_offset.h range), else 0
 *   +44  char file[256]     SEL and SYNC: the file (ub_sub_path_ok), else empty
 *   +300 char last_dir[256] LAST_DIR: the browser's folder (ub_sub_path_ok), else empty
 * The owner applies SEL, then SYNC, then DISPLAY, then LAST_DIR. SEL, SYNC and DISPLAY need a disc id.
 * ENCODINGS, 44 bytes: +0 key[32] (SHA-256 of the file's bytes) +32 u32 encoding (UB_ST_ENC_*, 0 auto) +36 u32 flags
 * (UB_ENC_SET_ASKED) +40 u32 reserved 0. STORE_GET(ENCODINGS): the key is the 32-byte file key; the value is 4 bytes
 * (u32 encoding) when the view or this run's overlay holds the key, none when not. */
#define UB_SUB_PATH_BYTES 256u
#define UB_SUB_PATH_LIMIT 250u
#define UB_SUB_KIND_DEFAULT 1u      /* the player's own /mnt/usb/sub/sub.srt */
#define UB_SUB_KIND_CHOSEN 2u       /* chosen in the file browser */
#define UB_SUB_KIND_REMEMBERED 3u   /* the disc memory's file, opened instead of sub.srt */
#define UB_DEFAULT_SRT "/mnt/usb/sub/sub.srt"   /* the only file the player's own autostart opens (thread 0x18a48) */
#define UB_SUBMEM_SEL       1u
#define UB_SUBMEM_DISPLAY   2u
#define UB_SUBMEM_SYNC      4u
#define UB_SUBMEM_LAST_DIR  8u
#define UB_SUBMEM_ALL       15u
#define UB_SUBMEM_DISC_BITS (UB_SUBMEM_SEL | UB_SUBMEM_DISPLAY | UB_SUBMEM_SYNC)
#define UB_SUBMEM_DELTA_BYTES 556u
#define UB_SUBMEM_O_DISC    0u
#define UB_SUBMEM_O_SET     32u
#define UB_SUBMEM_O_KIND    36u
#define UB_SUBMEM_O_DISPLAY 37u
#define UB_SUBMEM_O_RES     38u
#define UB_SUBMEM_O_SYNC    40u
#define UB_SUBMEM_O_FILE    44u
#define UB_SUBMEM_O_DIR     300u
_Static_assert(UB_SUBMEM_O_DIR + UB_SUB_PATH_BYTES == UB_SUBMEM_DELTA_BYTES && UB_SUBMEM_O_FILE + UB_SUB_PATH_BYTES == UB_SUBMEM_O_DIR,
               "SUBMEM delta: 556 bytes");
_Static_assert(UB_SUBMEM_DELTA_BYTES + 32u <= UB_BUS_MUTATE_BODY_MAX, "SUBMEM delta: one STAGE or COMMIT body");
#define UB_ENC_DELTA_BYTES 44u
#define UB_ENC_GET_VALUE_BYTES 4u
#define UB_ENC_DELTA_ASKED 1u   /* = UB_ENC_SET_ASKED (subtitle_ops.h) */
struct ub_submem_delta {
 char disc_id[33];            /* the text and a NUL; "" none */
 uint32_t set;
 uint8_t kind; int8_t display;
 int32_t sync_ms;
 char file[UB_SUB_PATH_BYTES], last_dir[UB_SUB_PATH_BYTES];
};
struct ub_enc_delta { unsigned char key[32]; uint32_t enc, flags; };

/* A USB path in the form the payload's own browser produces: "/mnt/usb" or below it, no empty, "." or ".."
 * components, no control characters or backslash, no trailing slash, NUL within the field, at most 250 bytes. */
static inline int ub_sub_path_ok(const char *s, size_t cap) {
 static const char root[] = "/mnt/usb";
 size_t n = 0, begin = 1;
 while (n < cap && s[n]) n++;
 if (n == cap) return 0;
 if (n < 8 || n > UB_SUB_PATH_LIMIT) return 0;
 for (unsigned i = 0; i < 8u; i++) if (s[i] != root[i]) return 0;
 if (n > 8 && (s[8] != '/' || s[n - 1] == '/')) return 0;
 for (size_t i = 0; i <= n; i++) {
  unsigned char c = (unsigned char)s[i];
  if (i < n && (c < 32 || c == 127 || c == '\\')) return 0;
  if (i > 0 && (c == '/' || c == 0)) {
   size_t size = i - begin;
   if (!size || (size == 1 && s[begin] == '.') || (size == 2 && s[begin] == '.' && s[begin + 1] == '.')) return 0;
   begin = i + 1;
  }
 }
 return 1;
}
/* A file the disc memory keeps (SEL, SYNC): a path of that grammar naming a .srt or .sup, never an older Helper's hidden
 * conversion file. The one predicate of the stick's parser, engage's owner and bdplay's producer. */
static inline int ub_sub_file_kept(const char *s, size_t cap) {
 size_t n = 0;
 if (!ub_sub_path_ok(s, cap)) return 0;
 while (s[n]) n++;
 if (n <= 4 || s[n - 4] != '.' || (s[n - 3] | 32) != 's') return 0;
 if (!(((s[n - 2] | 32) == 'r' && (s[n - 1] | 32) == 't') || ((s[n - 2] | 32) == 'u' && (s[n - 1] | 32) == 'p'))) return 0;
 {
  static const char hidden[] = "/mnt/usb/sub/.ub820_fallback";
  size_t i = 0;
  while (i < sizeof hidden - 1 && s[i] == hidden[i]) i++;
  return i < sizeof hidden - 1;
 }
}
static inline void ub_submem_delta_put(uint8_t o[UB_SUBMEM_DELTA_BYTES], const struct ub_submem_delta *d) {
 int id = d->disc_id[0] && ub_disc_id_text_ok(d->disc_id);
 for (unsigned i = 0; i < 32u; i++) o[UB_SUBMEM_O_DISC + i] = id ? (uint8_t)d->disc_id[i] : 0;
 ub_bus_put32(o + UB_SUBMEM_O_SET, d->set);
 o[UB_SUBMEM_O_KIND] = d->kind; o[UB_SUBMEM_O_DISPLAY] = (uint8_t)d->display;
 ub_bus_put16(o + UB_SUBMEM_O_RES, 0);
 ub_bus_put32(o + UB_SUBMEM_O_SYNC, (uint32_t)d->sync_ms);
 ub_hint_path_put(o + UB_SUBMEM_O_FILE, d->file);
 ub_hint_path_put(o + UB_SUBMEM_O_DIR, d->last_dir);
}
/* 0 valid; -1 malformed: a length other than 556, an id neither 32 lowercase hex digits nor all zero, no or an unknown
 * set bit, a disc bit without an id, a field outside its range or set without its bit, a reserved word, an
 * unterminated or unpadded path, a path the browser would not produce. */
static inline int ub_submem_delta_get(const uint8_t *b, uint16_t len, struct ub_submem_delta *d) {
 int zero = 1;
 if (!b || len != UB_SUBMEM_DELTA_BYTES) return -1;
 for (unsigned i = 0; i < 32u; i++) { d->disc_id[i] = (char)b[UB_SUBMEM_O_DISC + i]; if (b[UB_SUBMEM_O_DISC + i]) zero = 0; }
 d->disc_id[32] = 0;
 if (zero) d->disc_id[0] = 0;
 else if (!ub_disc_id_text_ok(d->disc_id)) return -1;
 d->set = ub_bus_get32(b + UB_SUBMEM_O_SET);
 d->kind = b[UB_SUBMEM_O_KIND]; d->display = (int8_t)b[UB_SUBMEM_O_DISPLAY];
 d->sync_ms = (int32_t)ub_bus_get32(b + UB_SUBMEM_O_SYNC);
 if (ub_bus_get16(b + UB_SUBMEM_O_RES)) return -1;
 if (ub_hint_path_get(b + UB_SUBMEM_O_FILE, d->file) || ub_hint_path_get(b + UB_SUBMEM_O_DIR, d->last_dir)) return -1;
 if (!d->set || (d->set & ~UB_SUBMEM_ALL) || ((d->set & UB_SUBMEM_DISC_BITS) && zero)) return -1;
 if ((d->set & UB_SUBMEM_SEL) ? d->kind < UB_SUB_KIND_DEFAULT || d->kind > UB_SUB_KIND_REMEMBERED : d->kind != 0) return -1;
 if ((d->set & UB_SUBMEM_DISPLAY) ? d->display < 0 || d->display > 1 : d->display != 0) return -1;
 if ((d->set & UB_SUBMEM_SYNC) ? !ub_sync_valid(d->sync_ms) : d->sync_ms != 0) return -1;
 if ((d->set & (UB_SUBMEM_SEL | UB_SUBMEM_SYNC)) ? !ub_sub_path_ok(d->file, sizeof d->file) : d->file[0] != 0) return -1;
 if ((d->set & UB_SUBMEM_LAST_DIR) ? !ub_sub_path_ok(d->last_dir, sizeof d->last_dir) : d->last_dir[0] != 0) return -1;
 return 0;
}
static inline void ub_enc_delta_put(uint8_t o[UB_ENC_DELTA_BYTES], const struct ub_enc_delta *d) {
 for (unsigned i = 0; i < 32u; i++) o[i] = d->key[i];
 ub_bus_put32(o + 32, d->enc); ub_bus_put32(o + 36, d->flags); ub_bus_put32(o + 40, 0);
}
/* 0 valid; -1 malformed (length, an unknown flag, the reserved word). The encoding's range is the owner's. */
static inline int ub_enc_delta_get(const uint8_t *b, uint16_t len, struct ub_enc_delta *d) {
 if (!b || len != UB_ENC_DELTA_BYTES) return -1;
 for (unsigned i = 0; i < 32u; i++) d->key[i] = b[i];
 d->enc = ub_bus_get32(b + 32); d->flags = ub_bus_get32(b + 36);
 return (d->flags & ~(uint32_t)UB_ENC_DELTA_ASKED) || ub_bus_get32(b + 40) ? -1 : 0;
}
#endif
