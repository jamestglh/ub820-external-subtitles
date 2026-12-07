/* The STYLE wire (features/subtitles/model/style_wire.h): STYLE_SAVE golden bytes
 * and refusals, the STYLE topic, and the room's view of its own save per component (
 * mixed masks, a save split over two attachments, a later Classic-only save, superseded saves).
 * Run by tests/run_tests.py: host unit style_wire_check (sanitizers), static for ARM under qemu
 * (job system_headers). */
#include "features/subtitles/model/style_wire.h"
#include "platform/store/store_wire.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* base epoch 0xa1b2c3d4, base generation 7, LOOK|CLASSIC, font 120 %, position -3, look ref
 * sha 00..1f size 1000, no Your style (encoded independently from the contract's layout) */
static const uint8_t golden_save[96] = {
 0xd4,0xc3,0xb2,0xa1,0x07,0x00,0x00,0x00,0x05,0x00,0x00,0x00,0x78,0x00,0xfd,0xff,
 0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,
 0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f,
 0xe8,0x03,0x00,0x00,0x00,0x00,0x00,0x00};

static void save(void) {
 struct ub_style_save s, g;
 uint8_t b[97];
 memset(&s, 0, sizeof s);
 s.base_epoch = 0xa1b2c3d4u; s.base_generation = 7; s.what = UB_STYLE_W_LOOK | UB_STYLE_W_CLASSIC;
 s.font_percent = 120; s.position = -3;
 for (unsigned i = 0; i < 32; i++) s.look.sha256[i] = (uint8_t)i;
 s.look.size = 1000;
 b[0] = 0x55;
 ub_style_save_put(b + 1, &s);
 CHECK(!memcmp(b + 1, golden_save, sizeof golden_save));
 CHECK(ub_style_save_get(b + 1, 96, &g) == 0 && !memcmp(&g, &s, sizeof s));
 CHECK(ub_style_save_get(b + 1, 95, &g) == UB_SYS_R_WHAT);
 memcpy(b, golden_save, 96); b[8] = 0; CHECK(ub_style_save_get(b, 96, &g) == UB_SYS_R_WHAT);                 /* what 0 */
 memcpy(b, golden_save, 96); b[8] = 8; CHECK(ub_style_save_get(b, 96, &g) == UB_SYS_R_WHAT);                 /* unknown bit */
 memcpy(b, golden_save, 96); b[10] = 1; CHECK(ub_style_save_get(b, 96, &g) == UB_SYS_R_WHAT);                /* reserved */
 memcpy(b, golden_save, 96); b[56] = 1; CHECK(ub_style_save_get(b, 96, &g) == UB_SYS_R_WHAT);                /* yours not zero */
 memcpy(b, golden_save, 96); b[8] = UB_STYLE_W_LOOK; CHECK(ub_style_save_get(b, 96, &g) == UB_SYS_R_WHAT);   /* Classic fields without CLASSIC */
 memcpy(b, golden_save, 96); b[12] = 89; CHECK(ub_style_save_get(b, 96, &g) == UB_SYS_R_RANGE);
 memcpy(b, golden_save, 96); b[12] = 151; CHECK(ub_style_save_get(b, 96, &g) == UB_SYS_R_RANGE);
 memcpy(b, golden_save, 96); b[14] = 0xdf; CHECK(ub_style_save_get(b, 96, &g) == UB_SYS_R_RANGE);            /* -33 */
 memcpy(b, golden_save, 96); b[14] = 33; b[15] = 0; CHECK(ub_style_save_get(b, 96, &g) == UB_SYS_R_RANGE);
 memcpy(b, golden_save, 96); memset(b + 48, 0, 4); CHECK(ub_style_save_get(b, 96, &g) == UB_SYS_R_BLOB);     /* look size 0 */
 memcpy(b, golden_save, 96); b[51] = 0x01; CHECK(ub_style_save_get(b, 96, &g) == UB_SYS_R_BLOB);              /* look over 64 KiB */
 memcpy(b, golden_save, 96); b[52] = 1; CHECK(ub_style_save_get(b, 96, &g) == UB_SYS_R_BLOB);                 /* look reserved */
 memcpy(b, golden_save, 96); b[8] = UB_STYLE_W_YOURS | UB_STYLE_W_LOOK | UB_STYLE_W_CLASSIC;
 CHECK(ub_style_save_get(b, 96, &g) == UB_SYS_R_BLOB);                                                         /* yours named, zero */
}

/* epoch 3, generation 10, Classic 100/0, look ref sha 01 00.. size 500, no Your style, look hash
 * 0xdeadbeef, every component version 10 SAVED on attachment 4, look known (encoded independently) */
static const uint8_t golden_topic[144] = {
 0x03,0x00,0x00,0x00,0x0a,0x00,0x00,0x00,0x64,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
 0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
 0x00,0x00,0x00,0x00,0xf4,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
 0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
 0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xef,0xbe,0xad,0xde,0x0a,0x00,0x00,0x00,
 0x00,0x00,0x00,0x00,0x04,0x00,0x00,0x00,0x0a,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x04,0x00,0x00,0x00,
 0x0a,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x04,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
 0x00,0x00,0x00,0x00};

static void topic_fill(struct ub_style_topic *t) {
 memset(t, 0, sizeof *t);
 t->epoch = 3; t->generation = 10; t->font_percent = 100; t->position = 0;
 t->look.size = 500; t->look.sha256[0] = 1; t->look_hash = 0xdeadbeefu;
 for (unsigned i = 0; i < UB_STYLE_C_COUNT; i++) { t->comp[i].version = 10; t->comp[i].saved = UB_STORE_SAVED; t->comp[i].media_gen = 4; }
 t->known = 1;
}

static void topic(void) {
 struct ub_style_topic t, g;
 uint8_t b[UB_STYLE_TOPIC_BYTES + 1];
 topic_fill(&t);
 ub_style_topic_put(b + 1, &t);
 CHECK(!memcmp(b + 1, golden_topic, sizeof golden_topic));
 CHECK(ub_style_topic_get(b + 1, UB_STYLE_TOPIC_BYTES, &g) == 0 && !memcmp(&g, &t, sizeof t));
 CHECK(ub_style_topic_get(b + 1, UB_STYLE_TOPIC_BYTES - 1, &g) == -1);
 t.epoch = 0; ub_style_topic_put(b, &t); CHECK(ub_style_topic_get(b, UB_STYLE_TOPIC_BYTES, &g) == -1);
 topic_fill(&t); t.known = 4; ub_style_topic_put(b, &t); CHECK(ub_style_topic_get(b, UB_STYLE_TOPIC_BYTES, &g) == -1);
 topic_fill(&t); t.reserved[1] = 1; ub_style_topic_put(b, &t); CHECK(ub_style_topic_get(b, UB_STYLE_TOPIC_BYTES, &g) == -1);
 topic_fill(&t); t.comp[1].saved = 4; ub_style_topic_put(b, &t); CHECK(ub_style_topic_get(b, UB_STYLE_TOPIC_BYTES, &g) == -1);
 topic_fill(&t); t.comp[1].version = 11; ub_style_topic_put(b, &t); CHECK(ub_style_topic_get(b, UB_STYLE_TOPIC_BYTES, &g) == -1);
 topic_fill(&t); t.comp[1].version = 10u + 0x80000000u; ub_style_topic_put(b, &t); CHECK(ub_style_topic_get(b, UB_STYLE_TOPIC_BYTES, &g) == -1);
 topic_fill(&t); t.comp[2].saved = UB_STORE_NOT_SAVED; ub_style_topic_put(b, &t); CHECK(ub_style_topic_get(b, UB_STYLE_TOPIC_BYTES, &g) == -1);   /* media_gen without SAVED */
 t.comp[2].media_gen = 0; ub_style_topic_put(b, &t); CHECK(ub_style_topic_get(b, UB_STYLE_TOPIC_BYTES, &g) == 0);
 /* no look document: an all-zero ref and hash 0 (the bus refuses an empty blob) */
 topic_fill(&t); memset(&t.look, 0, sizeof t.look); t.look_hash = 0; ub_style_topic_put(b, &t);
 CHECK(ub_style_topic_get(b, UB_STYLE_TOPIC_BYTES, &g) == 0 && ub_style_ref_zero(&g.look));
 t.look_hash = 1; ub_style_topic_put(b, &t); CHECK(ub_style_topic_get(b, UB_STYLE_TOPIC_BYTES, &g) == -1);
 topic_fill(&t); t.yours.reserved = 1; ub_style_topic_put(b, &t); CHECK(ub_style_topic_get(b, UB_STYLE_TOPIC_BYTES, &g) == -1);
}

static void view(void) {
 struct ub_style_topic t;
 uint8_t reason;
 const uint8_t lc = UB_STYLE_W_LOOK | UB_STYLE_W_CLASSIC;
 topic_fill(&t);
 CHECK(ub_style_save_view(&t, lc, 10, &reason) == UB_STYLE_V_SAVED);
 t.comp[UB_STYLE_C_CLASSIC].saved = UB_SYS_SAVED_NONE;
 CHECK(ub_style_save_view(&t, lc, 10, &reason) == UB_STYLE_V_PENDING);
 CHECK(ub_style_save_view(&t, UB_STYLE_W_LOOK, 10, &reason) == UB_STYLE_V_SAVED);            /* only what was touched */
 /* a stick swap between the two completions: both SAVED, on two attachments */
 topic_fill(&t); t.comp[UB_STYLE_C_CLASSIC].media_gen = 5;
 CHECK(ub_style_save_view(&t, lc, 10, &reason) == UB_STYLE_V_SAVED_SPLIT);
 /* worst wins: UNKNOWN > NOT_SAVED > APPLIED_ONLY > SAVED, with the worst one's reason */
 topic_fill(&t); t.comp[UB_STYLE_C_LOOK].saved = UB_STORE_APPLIED_ONLY; t.comp[UB_STYLE_C_LOOK].reason = UB_STORE_W_GATE;
 CHECK(ub_style_save_view(&t, lc, 10, &reason) == UB_STYLE_V_APPLIED_ONLY && reason == UB_STORE_W_GATE);
 t.comp[UB_STYLE_C_CLASSIC].saved = UB_STORE_NOT_SAVED; t.comp[UB_STYLE_C_CLASSIC].reason = UB_STORE_W_NO_MEDIA;
 CHECK(ub_style_save_view(&t, lc, 10, &reason) == UB_STYLE_V_NOT_SAVED && reason == UB_STORE_W_NO_MEDIA);
 t.comp[UB_STYLE_C_LOOK].saved = UB_STORE_UNKNOWN; t.comp[UB_STYLE_C_LOOK].reason = UB_STORE_W_LATE;
 CHECK(ub_style_save_view(&t, lc, 10, &reason) == UB_STYLE_V_UNKNOWN && reason == UB_STORE_W_LATE);
 /* a later Classic-only save (generation 11) does not hide the pending look of generation 10 */
 topic_fill(&t); t.generation = 11; t.comp[UB_STYLE_C_CLASSIC].version = 11; t.comp[UB_STYLE_C_LOOK].saved = UB_SYS_SAVED_NONE;
 CHECK(ub_style_save_view(&t, lc, 10, &reason) == UB_STYLE_V_PENDING);
 t.comp[UB_STYLE_C_LOOK].saved = UB_STORE_SAVED;
 CHECK(ub_style_save_view(&t, lc, 10, &reason) == UB_STYLE_V_SUPERSEDED);      /* Classic belongs to 11: no claim */
 CHECK(ub_style_save_view(&t, UB_STYLE_W_LOOK, 10, &reason) == UB_STYLE_V_SAVED);   /* a look-only save still succeeds */
 t.comp[UB_STYLE_C_LOOK].saved = UB_STORE_NOT_SAVED; t.comp[UB_STYLE_C_LOOK].media_gen = 0;
 CHECK(ub_style_save_view(&t, lc, 10, &reason) == UB_STYLE_V_SUPERSEDED && reason == 0);
 CHECK(ub_style_save_view(&t, UB_STYLE_W_CLASSIC, 10, &reason) == UB_STYLE_V_SUPERSEDED);
 /* the topic still older than my DONE: pending */
 topic_fill(&t);
 CHECK(ub_style_save_view(&t, lc, 12, &reason) == UB_STYLE_V_PENDING);
 CHECK(ub_style_save_view(&t, 0, 10, &reason) == UB_STYLE_V_SUPERSEDED);
}

/* STYLE_GREEN_COMMIT's 12-byte body: 85 %, TEXT, HDR, edit 0x01020304, play_gen 0x0a0b0c0d,
 * encoded independently from the contract's layout; every refusal */
static const uint8_t golden_green[12] = {0x55,0x00,0x01,0x03,0x04,0x03,0x02,0x01,0x0d,0x0c,0x0b,0x0a};
static void green(void) {
 struct ub_style_green g, r; uint8_t b[13], x[12];
 memset(&g, 0, sizeof g); g.percent = 85; g.is_text = 1; g.scope = UB_STYLE_SCOPE_HDR; g.edit_id = 0x01020304u; g.play_gen = 0x0a0b0c0du;
 b[12] = 0x55; ub_style_green_put(b, &g);
 CHECK(!memcmp(b, golden_green, 12) && b[12] == 0x55);
 for (unsigned off = 0; off < 2; off++) {   /* unaligned too */
  uint8_t u[14]; memcpy(u + off, golden_green, 12); memset(&r, 0xee, sizeof r);
  CHECK(!ub_style_green_get(u + off, 12, &r) && r.percent == 85 && r.is_text == 1 && r.scope == UB_STYLE_SCOPE_HDR && r.edit_id == 0x01020304u && r.play_gen == 0x0a0b0c0du);
 }
 CHECK(ub_style_green_get(golden_green, 11, &r) == UB_BUS_E_LENGTH && ub_style_green_get(golden_green, 13, &r) == UB_BUS_E_LENGTH && ub_style_green_get(0, 12, &r) == UB_BUS_E_LENGTH);
 memcpy(x, golden_green, 12); x[0] = 101; CHECK(ub_style_green_get(x, 12, &r) == UB_SYS_R_VALUE);               /* over 100 % */
 memcpy(x, golden_green, 12); x[2] = 2; CHECK(ub_style_green_get(x, 12, &r) == UB_SYS_R_VALUE);                 /* is_text not 0/1 */
 memcpy(x, golden_green, 12); x[3] = 2; CHECK(ub_style_green_get(x, 12, &r) == UB_SYS_R_VALUE);                 /* SDR: no GREEN scope */
 memcpy(x, golden_green, 12); x[2] = 0; CHECK(ub_style_green_get(x, 12, &r) == UB_SYS_R_VALUE);                 /* a scope without TEXT */
 memcpy(x, golden_green, 12); x[2] = 0; x[3] = 0; CHECK(!ub_style_green_get(x, 12, &r) && !r.is_text && !r.scope);   /* PGS/Classic */
 memcpy(x, golden_green, 12); memset(x + 8, 0, 4); CHECK(ub_style_green_get(x, 12, &r) == UB_SYS_R_VALUE);      /* play_gen 0 */
}

int main(void) {
 save(); topic(); view(); green();
 printf("style_wire_check %s\n", fails ? "FAILED" : "passed: save golden and refusals, topic, the room's per-component view, GREEN's body golden and refusals");
 return fails != 0;
}
