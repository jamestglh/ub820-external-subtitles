/* SYSTEM family (0x01xx) bodies on engage.sock.
 *
 * Every SYSTEM mutation is family 0: engage validates, applies in RAM and answers in the
 * handler (DONE, BUSY or REFUSED). What happens later (the USB save, a native effect, an
 * action's end) is level-triggered state in the SYSTEM topic, matched by change counters:
 * the UI keeps the chg its DONE carried and compares it by equality.
 *
 * Byte layouts are little-endian, read and written byte by byte with wire.h's helpers, so a
 * body may sit at any address; the structs are the decoded forms. Pure: no state, no libc
 * beyond memset/memcpy, no division (payload code includes it). Numbers are never reused.
 * The op, topic and topic-table numbers are registered in platform/bus/ops.h.
 */
#ifndef UB_SYSTEM_WIRE_H
#define UB_SYSTEM_WIRE_H
#include <stddef.h>
#include <stdint.h>
#include "platform/bus/wire.h"

/* ---- options (struct ub_option's bus id, platform/supervisor/ub.h: the module option tables are
 * the one registry; each id below is named by exactly one option of one module) ----------------- */
enum ub_sys_option {
 UB_SYS_O_NONE           = 0,
 UB_SYS_O_BD_REGION      = 1,  /* region.bd_region */
 UB_SYS_O_DVD_REGION     = 2,  /* region.dvd_region */
 UB_SYS_O_NETFLIX_KEY    = 3,  /* remote.netflix_key */
 UB_SYS_O_INTERNET_KEY   = 4,  /* remote.internet_key, read-only */
 UB_SYS_O_PICKER_VIEW    = 5,  /* external_subtitles.picker_view */
 UB_SYS_O_PICKER_FOLDERS = 6,  /* external_subtitles.picker_folders */
 UB_SYS_O_AUTO_OFF       = 7,  /* power.auto_off, EFFECT */
 UB_SYS_O_CPU_OPTIMIZE   = 8,  /* cpu.optimize, EFFECT */
 UB_SYS_O_DVD_PAL        = 9,  /* dvd_pal.play_pal (appended) */
 UB_SYS_O_UOP            = 10, /* uop.unlock (appended) */
 UB_SYS_O_LAST           = 10
};
enum ub_sys_class { UB_SYS_C_NONE = 0, UB_SYS_C_RAM = 1, UB_SYS_C_EFFECT = 2, UB_SYS_C_READONLY = 3 };

/* The values of each option: one table, the CONFIG words in value order (value = index). The
 * modules' struct ub_option name tables are built from these (one definition of the numbering). */
#define UB_SYS_VALUES_BD_REGION(X)      X("auto") X("stock") X("A") X("B") X("C") X("ABC")
#define UB_SYS_VALUES_DVD_REGION(X)     X("stock") X("1") X("2") X("3") X("4") X("5") X("6") X("7") X("8") X("auto") X("free")
#define UB_SYS_VALUES_NETFLIX_KEY(X)    X("netflix") X("nothing") X("helper")
#define UB_SYS_VALUES_INTERNET_KEY(X)   X("internet") X("subtitles")
#define UB_SYS_VALUES_PICKER_VIEW(X)    X("folders") X("all")
#define UB_SYS_VALUES_PICKER_FOLDERS(X) X("first") X("last")
#define UB_SYS_VALUES_AUTO_OFF(X)       X("off") X("on")
#define UB_SYS_VALUES_CPU_OPTIMIZE(X)   X("off") X("on")
#define UB_SYS_VALUES_DVD_PAL(X)        X("off") X("on")
#define UB_SYS_VALUES_UOP(X)            X("off") X("on")
#define UB_SYS_VALUE_NAME(s) s,
#define UB_SYS_VALUE_ONE(s) +1
/* named values the handlers and the UI use */
enum { UB_SYS_BD_AUTO = 0, UB_SYS_BD_STOCK = 1, UB_SYS_BD_A = 2, UB_SYS_BD_B = 3, UB_SYS_BD_C = 4, UB_SYS_BD_ABC = 5 };
enum { UB_SYS_DVD_STOCK = 0, UB_SYS_DVD_R1 = 1, UB_SYS_DVD_R8 = 8, UB_SYS_DVD_AUTO = 9, UB_SYS_DVD_FREE = 10 };
enum { UB_SYS_NETFLIX_STOCK = 0, UB_SYS_NETFLIX_NOTHING = 1, UB_SYS_NETFLIX_HELPER = 2 };
enum { UB_SYS_INTERNET_STOCK = 0, UB_SYS_INTERNET_SUBTITLES = 1 };
enum { UB_SYS_OFF = 0, UB_SYS_ON = 1 };

/* Number of values of an option (0 for an unknown id) and its class. */
static inline uint32_t ub_sys_option_values(uint32_t id) {
 switch (id) {
 case UB_SYS_O_BD_REGION:      return 0 UB_SYS_VALUES_BD_REGION(UB_SYS_VALUE_ONE);
 case UB_SYS_O_DVD_REGION:     return 0 UB_SYS_VALUES_DVD_REGION(UB_SYS_VALUE_ONE);
 case UB_SYS_O_NETFLIX_KEY:    return 0 UB_SYS_VALUES_NETFLIX_KEY(UB_SYS_VALUE_ONE);
 case UB_SYS_O_INTERNET_KEY:   return 0 UB_SYS_VALUES_INTERNET_KEY(UB_SYS_VALUE_ONE);
 case UB_SYS_O_PICKER_VIEW:    return 0 UB_SYS_VALUES_PICKER_VIEW(UB_SYS_VALUE_ONE);
 case UB_SYS_O_PICKER_FOLDERS: return 0 UB_SYS_VALUES_PICKER_FOLDERS(UB_SYS_VALUE_ONE);
 case UB_SYS_O_AUTO_OFF:       return 0 UB_SYS_VALUES_AUTO_OFF(UB_SYS_VALUE_ONE);
 case UB_SYS_O_CPU_OPTIMIZE:   return 0 UB_SYS_VALUES_CPU_OPTIMIZE(UB_SYS_VALUE_ONE);
 case UB_SYS_O_DVD_PAL:        return 0 UB_SYS_VALUES_DVD_PAL(UB_SYS_VALUE_ONE);
 case UB_SYS_O_UOP:            return 0 UB_SYS_VALUES_UOP(UB_SYS_VALUE_ONE);
 default:                      return 0;
 }
}
static inline uint32_t ub_sys_option_class(uint32_t id) {
 switch (id) {
 case UB_SYS_O_INTERNET_KEY: return UB_SYS_C_READONLY;
 case UB_SYS_O_AUTO_OFF: case UB_SYS_O_CPU_OPTIMIZE: return UB_SYS_C_EFFECT;
 default: return ub_sys_option_values(id) ? UB_SYS_C_RAM : UB_SYS_C_NONE;
 }
}

/* ---- refusals (REFUSED result, before any effect; shared with the STYLE family) ------------ */
enum ub_sys_refuse {
 UB_SYS_R_OPTION      = 1,   /* unknown option, or reserved != 0 */
 UB_SYS_R_ACTION      = 2,   /* unknown action, or reserved != 0 */
 UB_SYS_R_VALUE       = 3,   /* outside the option's values */
 UB_SYS_R_READONLY    = 4,   /* the option has no setter */
 UB_SYS_R_UNAVAILABLE = 5,   /* module disabled or not ready, or the action does not apply now */
 UB_SYS_R_GATE        = 6,   /* LOG_SAVE while writes are not enabled on this firmware */
 UB_SYS_R_BLOB        = 7,   /* STYLE_SAVE: a blob unreadable or invalid */
 UB_SYS_R_RANGE       = 8,   /* STYLE_SAVE: Classic out of range */
 UB_SYS_R_WHAT        = 9,   /* STYLE_SAVE: bad what, or a field what does not name is not zero */
 UB_SYS_R_STALE       = 10   /* STYLE_SAVE: base_epoch from an earlier engage */
};

/* ---- SET_OPTION (8 bytes) and its answer (4 bytes) ------------------------------------------
 *   +0 u16 option (bus_id, != 0)  +2 u16 reserved (0)  +4 i32 value (absolute)
 * DONE body: +0 u32 chg (never 0). coalesce_key of the mutation = option. */
#define UB_SYS_SET_OPTION_BYTES 8u
#define UB_SYS_DONE_BYTES       4u
struct ub_sys_set_option { uint16_t option, reserved; int32_t value; };
_Static_assert(sizeof(struct ub_sys_set_option) == UB_SYS_SET_OPTION_BYTES, "set option 8 B");
static inline void ub_sys_set_option_put(uint8_t out[UB_SYS_SET_OPTION_BYTES], const struct ub_sys_set_option *s) {
 ub_bus_put16(out, s->option); ub_bus_put16(out + 2, s->reserved); ub_bus_put32(out + 4, (uint32_t)s->value);
}
/* Every decoder sets its whole output, also when it refuses. */
/* 0 valid; else the ub_sys_refuse code (the length is the op table's body_min/max: E_LENGTH
 * before any handler; a wrong length here is R_OPTION). The value is checked against the
 * option's values here; READONLY and UNAVAILABLE are the handler's. */
static inline int ub_sys_set_option_get(const uint8_t *body, uint16_t len, struct ub_sys_set_option *s) {
 s->option = s->reserved = 0; s->value = 0;
 if (len != UB_SYS_SET_OPTION_BYTES) return UB_SYS_R_OPTION;
 s->option = ub_bus_get16(body); s->reserved = ub_bus_get16(body + 2); s->value = (int32_t)ub_bus_get32(body + 4);
 if (s->reserved || !ub_sys_option_values(s->option)) return UB_SYS_R_OPTION;
 if (s->value < 0 || (uint32_t)s->value >= ub_sys_option_values(s->option)) return UB_SYS_R_VALUE;
 return 0;
}
static inline void ub_sys_done_put(uint8_t out[UB_SYS_DONE_BYTES], uint32_t chg) { ub_bus_put32(out, chg); }
/* 0 and *chg (nonzero), or -1 malformed. */
static inline int ub_sys_done_get(const uint8_t *body, uint16_t len, uint32_t *chg) {
 *chg = 0;
 if (len != UB_SYS_DONE_BYTES) return -1;
 *chg = ub_bus_get32(body);
 return *chg ? 0 : -1;
}

/* ---- ACTION (4 bytes): +0 u16 action  +2 u16 reserved (0); DONE body: u32 act_chg ------------ */
#define UB_SYS_ACTION_BYTES 4u
enum ub_sys_action {
 UB_SYS_A_NONE = 0, UB_SYS_A_LOG_SAVE = 1, UB_SYS_A_SSH_START = 2, UB_SYS_A_SSH_STOP = 3, UB_SYS_A_CPU_REFRESH = 4,
 UB_SYS_A_LAST = 4
};
static inline void ub_sys_action_put(uint8_t out[UB_SYS_ACTION_BYTES], uint16_t action) {
 ub_bus_put16(out, action); ub_bus_put16(out + 2, 0);
}
/* 0 valid and *action set; else UB_SYS_R_ACTION. */
static inline int ub_sys_action_get(const uint8_t *body, uint16_t len, uint16_t *action) {
 *action = 0;
 if (len != UB_SYS_ACTION_BYTES) return UB_SYS_R_ACTION;
 *action = ub_bus_get16(body);
 return ub_bus_get16(body + 2) || !*action || *action > UB_SYS_A_LAST ? UB_SYS_R_ACTION : 0;
}

/* ---- the SYSTEM topic ---------------------------------------------------------------------------
 * header (16)  options (count x 32)  actions (count x 24)  facts (16)  notes
 * notes: one per option record, then one per action record, in record order, each u8 len + UTF-8
 * (len <= 95, no terminator). v1 is pinned: the three record sizes are exactly 32/24/16 (a change
 * of stride is a new topic number), every reserved field is 0, an option id appears once. */
#define UB_SYS_TOPIC_HDR      16u
#define UB_SYS_OPTION_REC     32u
#define UB_SYS_ACTION_REC     24u
#define UB_SYS_FACTS_BYTES    16u
#define UB_SYS_NOTE_MAX       95u
#define UB_SYS_TOPIC_OPTIONS  UB_SYS_O_LAST
#define UB_SYS_TOPIC_ACTIONS  UB_SYS_A_LAST
#define UB_SYS_TOPIC_MAX (UB_SYS_TOPIC_HDR + UB_SYS_TOPIC_OPTIONS * UB_SYS_OPTION_REC + UB_SYS_TOPIC_ACTIONS * UB_SYS_ACTION_REC + \
                          UB_SYS_FACTS_BYTES + (UB_SYS_TOPIC_OPTIONS + UB_SYS_TOPIC_ACTIONS) * (1u + UB_SYS_NOTE_MAX))
/* 1536 B with the first eight options; 1792 B with DVD_PAL and UOP appended (ids are appended,
 * the header carries the count) */
_Static_assert(UB_SYS_TOPIC_MAX == 1792u && UB_SYS_TOPIC_MAX <= UB_BUS_BODY_MAX, "SYSTEM topic fits a frame");

enum ub_sys_flag {
 UB_SYS_F_EXTSUB      = 1u << 0,  /* external subtitles enabled */
 UB_SYS_F_REMOTE_KEYS = 1u << 1,  /* the remote payload runs: Netflix row offered, colour keys in OPTIONS */
 UB_SYS_F_POWER_READY = 1u << 2,
 UB_SYS_F_CPU_ENABLED = 1u << 3,
 UB_SYS_F_SSH_ENABLED = 1u << 4,
 UB_SYS_F_MENU_KNOWN  = 1u << 5,  /* the CONFIG view was current (or verified absent) at module start */
 UB_SYS_F_ALL         = (1u << 6) - 1u
};
enum ub_sys_log_mode { UB_SYS_LOG_OFF = 0, UB_SYS_LOG_MENU = 1, UB_SYS_LOG_ALWAYS = 2 };
/* the effect of an option's newest admitted change (RAM options are OK at once) */
enum ub_sys_effect { UB_SYS_E_IDLE = 0, UB_SYS_E_PENDING = 1, UB_SYS_E_APPLYING = 2, UB_SYS_E_OK = 3,
                     UB_SYS_E_FAILED = 4, UB_SYS_E_UNKNOWN = 5 };
/* effect_code: below 0x100 the producer's own result, opaque to the UI (the note explains it);
 * from 0x100 these local codes */
enum ub_sys_effect_code { UB_SYS_EC_REPLACED = 0x100, UB_SYS_EC_DEADLINE = 0x101, UB_SYS_EC_NOT_STARTED = 0x102 };
#define UB_SYS_SAVED_NONE 0xffu   /* saved: no settlement yet (else enum ub_store_saved) */
#define UB_SYS_SAVED_LAST 3u      /* UB_STORE_APPLIED_ONLY */
#define UB_SYS_REASON_LAST 13u    /* UB_STORE_W_UNVERIFIABLE */
enum ub_sys_action_state { UB_SYS_AS_IDLE = 0, UB_SYS_AS_RUNNING = 1 };
enum ub_sys_outcome { UB_SYS_OC_NONE = 0, UB_SYS_OC_OK = 1, UB_SYS_OC_FAILED = 2, UB_SYS_OC_UNKNOWN = 3,
                      UB_SYS_OC_SUPERSEDED = 4 };

struct ub_sys_topic_hdr {
 uint32_t epoch;                  /* random, nonzero, per engage incarnation */
 uint32_t flags;                  /* enum ub_sys_flag */
 uint8_t log_mode, option_count, option_size, action_count, action_size, facts_size;
 uint16_t reserved;
};
struct ub_sys_option_rec {
 uint16_t id;
 uint8_t avail, effect;           /* avail 1 offered; effect enum ub_sys_effect */
 int32_t value, requested;        /* effective value (-1 unknown); last admitted value */
 uint32_t chg, effect_chg, saved_chg;
 uint8_t saved, reason;           /* of saved_chg's newest settlement; UB_SYS_SAVED_NONE before one */
 uint16_t effect_code;
 uint32_t media_gen;              /* SAVED: the attachment; else 0 */
};
struct ub_sys_action_rec {
 uint16_t id;
 uint8_t state, outcome;          /* enum ub_sys_action_state, enum ub_sys_outcome */
 uint32_t act_chg, done_chg;      /* last admitted; the one the outcome belongs to */
 uint8_t saved, reason;
 uint16_t code;
 uint32_t media_gen, reserved;
};
struct ub_sys_facts {
 uint8_t disc_region, player_region;  /* PSR20 values 1, 2, 4, 7; 0 unknown */
 uint8_t ssh_running, cpu_effective;  /* cpu_effective 0 off, 1 on, 0xff unknown */
 int32_t ssh_code;
 uint32_t reserved[2];
};
struct ub_sys_note { uint8_t len; char text[UB_SYS_NOTE_MAX]; };
_Static_assert(sizeof(struct ub_sys_topic_hdr) == UB_SYS_TOPIC_HDR && offsetof(struct ub_sys_topic_hdr, log_mode) == 8, "topic header");
_Static_assert(sizeof(struct ub_sys_option_rec) == UB_SYS_OPTION_REC && offsetof(struct ub_sys_option_rec, chg) == 12 &&
               offsetof(struct ub_sys_option_rec, saved) == 24 && offsetof(struct ub_sys_option_rec, media_gen) == 28, "option record");
_Static_assert(sizeof(struct ub_sys_action_rec) == UB_SYS_ACTION_REC && offsetof(struct ub_sys_action_rec, saved) == 12 &&
               offsetof(struct ub_sys_action_rec, media_gen) == 16, "action record");
_Static_assert(sizeof(struct ub_sys_facts) == UB_SYS_FACTS_BYTES && offsetof(struct ub_sys_facts, ssh_code) == 4, "facts");

/* A whole snapshot in decoded form (the render's input, the decoder's output). */
struct ub_sys_snapshot {
 struct ub_sys_topic_hdr hdr;
 struct ub_sys_option_rec opt[UB_SYS_TOPIC_OPTIONS];
 struct ub_sys_action_rec act[UB_SYS_TOPIC_ACTIONS];
 struct ub_sys_facts facts;
 struct ub_sys_note opt_note[UB_SYS_TOPIC_OPTIONS], act_note[UB_SYS_TOPIC_ACTIONS];
};

static inline void ub_sys_option_rec_put(uint8_t *o, const struct ub_sys_option_rec *r) {
 ub_bus_put16(o, r->id); o[2] = r->avail; o[3] = r->effect;
 ub_bus_put32(o + 4, (uint32_t)r->value); ub_bus_put32(o + 8, (uint32_t)r->requested);
 ub_bus_put32(o + 12, r->chg); ub_bus_put32(o + 16, r->effect_chg); ub_bus_put32(o + 20, r->saved_chg);
 o[24] = r->saved; o[25] = r->reason; ub_bus_put16(o + 26, r->effect_code); ub_bus_put32(o + 28, r->media_gen);
}
static inline void ub_sys_option_rec_get(const uint8_t *b, struct ub_sys_option_rec *r) {
 r->id = ub_bus_get16(b); r->avail = b[2]; r->effect = b[3];
 r->value = (int32_t)ub_bus_get32(b + 4); r->requested = (int32_t)ub_bus_get32(b + 8);
 r->chg = ub_bus_get32(b + 12); r->effect_chg = ub_bus_get32(b + 16); r->saved_chg = ub_bus_get32(b + 20);
 r->saved = b[24]; r->reason = b[25]; r->effect_code = ub_bus_get16(b + 26); r->media_gen = ub_bus_get32(b + 28);
}
static inline void ub_sys_action_rec_put(uint8_t *o, const struct ub_sys_action_rec *r) {
 ub_bus_put16(o, r->id); o[2] = r->state; o[3] = r->outcome;
 ub_bus_put32(o + 4, r->act_chg); ub_bus_put32(o + 8, r->done_chg);
 o[12] = r->saved; o[13] = r->reason; ub_bus_put16(o + 14, r->code);
 ub_bus_put32(o + 16, r->media_gen); ub_bus_put32(o + 20, r->reserved);
}
static inline void ub_sys_action_rec_get(const uint8_t *b, struct ub_sys_action_rec *r) {
 r->id = ub_bus_get16(b); r->state = b[2]; r->outcome = b[3];
 r->act_chg = ub_bus_get32(b + 4); r->done_chg = ub_bus_get32(b + 8);
 r->saved = b[12]; r->reason = b[13]; r->code = ub_bus_get16(b + 14);
 r->media_gen = ub_bus_get32(b + 16); r->reserved = ub_bus_get32(b + 20);
}
/* A settlement: saved in range or none, reason in range, an attachment named only by SAVED. */
static inline int ub_sys_settled_ok(uint8_t saved, uint8_t reason, uint32_t media_gen) {
 return (saved <= UB_SYS_SAVED_LAST || saved == UB_SYS_SAVED_NONE) && reason <= UB_SYS_REASON_LAST && (!media_gen || !saved);
}
static inline int ub_sys_saved_ok(uint8_t saved, uint8_t reason) { return ub_sys_settled_ok(saved, reason, 0); }
/* PSR20 region values: 0 unknown, 1 A, 2 B, 4 C, 7 all */
static inline int ub_sys_psr20_ok(uint8_t v) { return v == 0 || v == 1 || v == 2 || v == 4 || v == 7; }
/* An option value: -1 (unknown) or one of a known option's values; any for an id this build does not
 * know (a later build's option, ignored by the UI). */
static inline int ub_sys_value_ok(uint16_t id, int32_t v) {
 uint32_t n = ub_sys_option_values(id);
 return !n || v == -1 || (v >= 0 && (uint32_t)v < n);
}

/* Render (engage): the snapshot into out (cap >= UB_SYS_TOPIC_MAX is always enough). The counts
 * and record sizes in s->hdr are set here. Returns the body length, 0 if a count or note is out of
 * range or cap is short. */
static inline uint32_t ub_sys_topic_put(uint8_t *out, uint32_t cap, struct ub_sys_snapshot *s,
                                        unsigned option_count, unsigned action_count) {
 uint32_t n = UB_SYS_TOPIC_HDR;
 if (option_count > UB_SYS_TOPIC_OPTIONS || action_count > UB_SYS_TOPIC_ACTIONS) return 0;
 for (unsigned i = 0; i < option_count; i++) { if (s->opt_note[i].len > UB_SYS_NOTE_MAX) return 0; }
 for (unsigned i = 0; i < action_count; i++) { if (s->act_note[i].len > UB_SYS_NOTE_MAX) return 0; }
 s->hdr.option_count = (uint8_t)option_count; s->hdr.action_count = (uint8_t)action_count;
 s->hdr.option_size = UB_SYS_OPTION_REC; s->hdr.action_size = UB_SYS_ACTION_REC; s->hdr.facts_size = UB_SYS_FACTS_BYTES;
 n += option_count * UB_SYS_OPTION_REC + action_count * UB_SYS_ACTION_REC + UB_SYS_FACTS_BYTES;
 for (unsigned i = 0; i < option_count; i++) n += 1u + s->opt_note[i].len;
 for (unsigned i = 0; i < action_count; i++) n += 1u + s->act_note[i].len;
 if (n > cap) return 0;
 ub_bus_put32(out, s->hdr.epoch); ub_bus_put32(out + 4, s->hdr.flags);
 out[8] = s->hdr.log_mode; out[9] = s->hdr.option_count; out[10] = s->hdr.option_size;
 out[11] = s->hdr.action_count; out[12] = s->hdr.action_size; out[13] = s->hdr.facts_size;
 ub_bus_put16(out + 14, s->hdr.reserved);
 {
  uint8_t *o = out + UB_SYS_TOPIC_HDR;
  for (unsigned i = 0; i < option_count; i++, o += UB_SYS_OPTION_REC) ub_sys_option_rec_put(o, &s->opt[i]);
  for (unsigned i = 0; i < action_count; i++, o += UB_SYS_ACTION_REC) ub_sys_action_rec_put(o, &s->act[i]);
  o[0] = s->facts.disc_region; o[1] = s->facts.player_region; o[2] = s->facts.ssh_running; o[3] = s->facts.cpu_effective;
  ub_bus_put32(o + 4, (uint32_t)s->facts.ssh_code); ub_bus_put32(o + 8, s->facts.reserved[0]); ub_bus_put32(o + 12, s->facts.reserved[1]);
  o += UB_SYS_FACTS_BYTES;
  for (unsigned i = 0; i < option_count + action_count; i++) {
   const struct ub_sys_note *t = i < option_count ? &s->opt_note[i] : &s->act_note[i - option_count];
   *o++ = t->len;
   for (unsigned k = 0; k < t->len; k++) *o++ = (uint8_t)t->text[k];
  }
 }
 return n;
}

/* Decode (UI): 0 valid and *s filled (records beyond the counts zeroed), or -1 malformed: short or
 * long body, record sizes other than v1's, counts above the maxima, a note past the end or above
 * 95 bytes, a duplicate or zero option id, an out-of-range enum or value (a known option's values,
 * PSR20 values), a media_gen on a settlement other than SAVED, a nonzero reserved field, epoch 0. */
static inline int ub_sys_topic_get(const uint8_t *body, uint32_t len, struct ub_sys_snapshot *s) {
 uint32_t n;
 const uint8_t *p;
 for (uint8_t *z = (uint8_t *)s, *e = z + sizeof *s; z < e; z++) *z = 0;
 if (len < UB_SYS_TOPIC_HDR || len > UB_SYS_TOPIC_MAX) return -1;
 s->hdr.epoch = ub_bus_get32(body); s->hdr.flags = ub_bus_get32(body + 4);
 s->hdr.log_mode = body[8]; s->hdr.option_count = body[9]; s->hdr.option_size = body[10];
 s->hdr.action_count = body[11]; s->hdr.action_size = body[12]; s->hdr.facts_size = body[13];
 s->hdr.reserved = ub_bus_get16(body + 14);
 if (!s->hdr.epoch || s->hdr.reserved || (s->hdr.flags & ~(uint32_t)UB_SYS_F_ALL) || s->hdr.log_mode > UB_SYS_LOG_ALWAYS ||
     s->hdr.option_size != UB_SYS_OPTION_REC || s->hdr.action_size != UB_SYS_ACTION_REC || s->hdr.facts_size != UB_SYS_FACTS_BYTES ||
     s->hdr.option_count > UB_SYS_TOPIC_OPTIONS || s->hdr.action_count > UB_SYS_TOPIC_ACTIONS) return -1;
 n = UB_SYS_TOPIC_HDR + s->hdr.option_count * UB_SYS_OPTION_REC + s->hdr.action_count * UB_SYS_ACTION_REC + UB_SYS_FACTS_BYTES;
 if (len < n) return -1;
 p = body + UB_SYS_TOPIC_HDR;
 for (unsigned i = 0; i < s->hdr.option_count; i++, p += UB_SYS_OPTION_REC) {
  struct ub_sys_option_rec *r = &s->opt[i];
  ub_sys_option_rec_get(p, r);
  if (!r->id || r->avail > 1 || r->effect > UB_SYS_E_UNKNOWN || !ub_sys_settled_ok(r->saved, r->reason, r->media_gen) ||
      !ub_sys_value_ok(r->id, r->value) || !ub_sys_value_ok(r->id, r->requested)) return -1;
  for (unsigned k = 0; k < i; k++) if (s->opt[k].id == r->id) return -1;
 }
 for (unsigned i = 0; i < s->hdr.action_count; i++, p += UB_SYS_ACTION_REC) {
  struct ub_sys_action_rec *r = &s->act[i];
  ub_sys_action_rec_get(p, r);
  if (!r->id || r->state > UB_SYS_AS_RUNNING || r->outcome > UB_SYS_OC_SUPERSEDED || r->reserved ||
      !ub_sys_settled_ok(r->saved, r->reason, r->media_gen)) return -1;
  for (unsigned k = 0; k < i; k++) if (s->act[k].id == r->id) return -1;
 }
 s->facts.disc_region = p[0]; s->facts.player_region = p[1]; s->facts.ssh_running = p[2]; s->facts.cpu_effective = p[3];
 s->facts.ssh_code = (int32_t)ub_bus_get32(p + 4); s->facts.reserved[0] = ub_bus_get32(p + 8); s->facts.reserved[1] = ub_bus_get32(p + 12);
 if (s->facts.reserved[0] || s->facts.reserved[1] || s->facts.ssh_running > 1 ||
     (s->facts.cpu_effective > 1 && s->facts.cpu_effective != 0xffu) ||
     !ub_sys_psr20_ok(s->facts.disc_region) || !ub_sys_psr20_ok(s->facts.player_region)) return -1;
 p += UB_SYS_FACTS_BYTES;
 for (unsigned i = 0; i < (unsigned)s->hdr.option_count + s->hdr.action_count; i++) {
  struct ub_sys_note *t = i < s->hdr.option_count ? &s->opt_note[i] : &s->act_note[i - s->hdr.option_count];
  if ((uint32_t)(p - body) >= len) return -1;
  t->len = *p++;
  if (t->len > UB_SYS_NOTE_MAX || (uint32_t)(p - body) + t->len > len) return -1;
  for (unsigned k = 0; k < t->len; k++) t->text[k] = (char)p[k];
  p += t->len;
 }
 return (uint32_t)(p - body) == len ? 0 : -1;
}
#endif
