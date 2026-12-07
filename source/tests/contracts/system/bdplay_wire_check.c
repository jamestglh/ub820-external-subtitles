/* SYS_BDPLAY_HINT's wire (features/subtitles/model/bdplay_wire.h): the 6-byte request and
 * the 592-byte answer against golden bytes written from the contract's offsets, the round trip at every
 * alignment, and the refusals (short, version, reserved bits, the disc id's digits, unterminated or unpadded
 * paths, ranges, flags without their field). Run by tests/run_tests.py: host unit bdplay_wire_check (sanitizers),
 * static for ARM under qemu (job system_headers). */
#include "features/subtitles/model/bdplay_wire.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void put32(uint8_t *b, unsigned o, uint32_t v) { b[o] = (uint8_t)v; b[o + 1] = (uint8_t)(v >> 8); b[o + 2] = (uint8_t)(v >> 16); b[o + 3] = (uint8_t)(v >> 24); }
/* the contract's layout, written by hand: known bit0|bit1, START_DIR|AUTOLOAD|MEMORY, id, D -5250, On, code 0,
 * sync -5, position -8, size 2, precision 1, life_gen 0x01020304, brightness 0, reserved 0, two paths */
static const char ID[] = "0123456789abcdef0123456789abcdef";
static void golden(uint8_t g[UB_BDPLAY_HINT_BYTES]) {
 memset(g, 0, UB_BDPLAY_HINT_BYTES);
 put32(g, 0, 3); put32(g, 4, 7); memcpy(g + 8, ID, 32); put32(g, 40, (uint32_t)-5250); put32(g, 44, 1); put32(g, 48, 0);
 put32(g, 52, (uint32_t)-5); put32(g, 56, (uint32_t)-8); put32(g, 60, 2); put32(g, 64, 1); put32(g, 68, 0x01020304u);
 memcpy(g + 80, "/mnt/usb/Filmy", 14); memcpy(g + 336, "/mnt/usb/Filmy/a.srt", 20);
}
static struct ub_bdplay_hint sample(void) {
 struct ub_bdplay_hint h;
 memset(&h, 0, sizeof h);
 h.known = UB_HINT_K_DISC | UB_HINT_K_SUBMEM; h.disc_flags = UB_HINT_D_START_DIR | UB_HINT_D_AUTOLOAD | UB_HINT_D_MEMORY;
 memcpy(h.disc_id, ID, 33); h.sync_ms = -5250; h.start_on = 1; h.start_sync = -5; h.start_position = -8; h.start_size = 2;
 h.precision_on = 1; h.life_gen = 0x01020304u;
 strcpy(h.start_dir, "/mnt/usb/Filmy"); strcpy(h.autoload, "/mnt/usb/Filmy/a.srt");
 return h;
}
static void request(void) {
 static const uint8_t claim[6] = {0x01, 0x80, 0x07, 0x00, 0x00, 0x00}, refresh[6] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00};
 uint8_t b[8]; struct ub_bdplay_hint_req r = {UB_BDPLAY_HINT_F_OPEN, 7}, g;
 for (unsigned a = 0; a < 2; a++) {   /* unaligned too */
  ub_bdplay_hint_req_put(b + a, &r); CHECK(!memcmp(b + a, claim, 6));
  CHECK(!ub_bdplay_hint_req_get(b + a, 6, &g) && g.flags == UB_BDPLAY_HINT_F_OPEN && g.life_gen == 7);
 }
 r.flags = 0; r.life_gen = 0; ub_bdplay_hint_req_put(b, &r); CHECK(!memcmp(b, refresh, 6));
 CHECK(!ub_bdplay_hint_req_get(b, 6, &g) && !g.flags && !g.life_gen);
 r.flags = 0x4000u; ub_bdplay_hint_req_put(b, &r); CHECK(!memcmp(b, refresh, 6));   /* only bit 15 is sent */
 CHECK(ub_bdplay_hint_req_get(b, 5, &g) == UB_BUS_E_LENGTH && ub_bdplay_hint_req_get(b, 8, &g) == UB_BUS_E_LENGTH);   /* never a walk */
 memcpy(b, claim, 6); b[0] = 2; CHECK(ub_bdplay_hint_req_get(b, 6, &g) == UB_BUS_E_VERSION);
 memcpy(b, claim, 6); b[1] = 0xc0; CHECK(ub_bdplay_hint_req_get(b, 6, &g) == -1);   /* a reserved bit */
 memcpy(b, claim, 6); b[0] = 0x11; CHECK(ub_bdplay_hint_req_get(b, 6, &g) == -1);
}
static int same(const struct ub_bdplay_hint *a, const struct ub_bdplay_hint *b) {
 return a->known == b->known && a->disc_flags == b->disc_flags && !strcmp(a->disc_id, b->disc_id) && a->sync_ms == b->sync_ms &&
  a->start_on == b->start_on && a->start_code == b->start_code && a->start_sync == b->start_sync && a->start_position == b->start_position &&
  a->start_size == b->start_size && a->precision_on == b->precision_on && a->life_gen == b->life_gen &&
  a->brightness_percent == b->brightness_percent && !strcmp(a->start_dir, b->start_dir) && !strcmp(a->autoload, b->autoload);
}
static void answer(void) {
 uint8_t g[UB_BDPLAY_HINT_BYTES], b[UB_BDPLAY_HINT_BYTES + 4], c[UB_BDPLAY_HINT_BYTES];
 struct ub_bdplay_hint h = sample(), d;
 golden(g);
 for (unsigned a = 0; a < 4; a++) {
  memset(b, 0x5a, sizeof b); ub_bdplay_hint_put(b + a, &h);
  CHECK(!memcmp(b + a, g, sizeof g));
  CHECK(!ub_bdplay_hint_get(b + a, UB_BDPLAY_HINT_BYTES, &d) && same(&d, &h));
 }
 CHECK(!ub_bdplay_hint_get(g, UB_BDPLAY_HINT_BYTES + 16u, &d));   /* a later minor's appended fields: accepted */
 CHECK(ub_bdplay_hint_get(g, UB_BDPLAY_HINT_BYTES - 1u, &d) == UB_BUS_E_LENGTH && ub_bdplay_hint_get(0, 0, &d) == UB_BUS_E_LENGTH);
 /* unknown id: all zero bytes, known bit0 clear, no MEMORY */
 memset(&h, 0, sizeof h); h.start_on = -1; ub_bdplay_hint_put(c, &h);
 for (unsigned i = 8; i < 40; i++) CHECK(!c[i]);
 CHECK(!ub_bdplay_hint_get(c, sizeof c, &d) && !d.disc_id[0] && d.start_on == -1);
 /* an id the composer was given that is not 32 lowercase digits goes as unknown */
 h = sample(); h.disc_id[3] = 'A'; h.known = 0; h.disc_flags = 0; ub_bdplay_hint_put(c, &h);
 CHECK(!ub_bdplay_hint_get(c, sizeof c, &d) && !d.disc_id[0]);
#define BAD(edit) do { memcpy(c, g, sizeof c); edit; CHECK(ub_bdplay_hint_get(c, sizeof c, &d) == -1); } while (0)
 BAD(c[8] = 'A');                                        /* uppercase digit */
 BAD(c[39] = 'g');                                       /* not hex */
 BAD(c[20] = 0);                                         /* a NUL inside the id */
 BAD(memset(c + 80, 'a', 251));                          /* start_dir: no NUL within 250 bytes */
 BAD(c[336 + 30] = 'x');                                 /* autoload: not NUL-padded after its end */
 BAD(memset(c + 336, 0, 256));                           /* AUTOLOAD with no path */
 BAD(memset(c + 80, 0, 256));                            /* START_DIR with no path */
 BAD(memset(c + 8, 0, 32));                              /* MEMORY and known bit0 with no id */
 BAD(put32(c, 40, 300001));                              /* D beyond +-5 min */
 BAD(put32(c, 44, 2));                                   /* start_on */
 BAD(put32(c, 48, 2));                                   /* charcode */
 BAD(put32(c, 52, 31));                                  /* sync seconds */
 BAD(put32(c, 60, 3));                                   /* size */
 BAD(put32(c, 64, 2));                                   /* precision_on */
 BAD(put32(c, 76, 1));                                   /* v1's reserved word */
 BAD(put32(c, 0, 3 | UB_HINT_K_BRIGHTNESS); put32(c, 72, 101));   /* brightness beyond 100 */
 /* unknown known bits are ignored; a path of exactly 250 bytes is the limit */
 memcpy(c, g, sizeof c); put32(c, 0, 3u | 0x100u); CHECK(!ub_bdplay_hint_get(c, sizeof c, &d) && d.known == (3u | 0x100u));
 memcpy(c, g, sizeof c); memcpy(c + 80, "/mnt/usb/", 9); memset(c + 89, 'a', 241); CHECK(!ub_bdplay_hint_get(c, sizeof c, &d) && strlen(d.start_dir) == 250);
 h = sample(); memset(h.autoload, 'b', 255); h.autoload[255] = 0; ub_bdplay_hint_put(c, &h);   /* the composer cuts at 250 */
 CHECK(c[336 + 249] == 'b' && !c[336 + 250] && !ub_bdplay_hint_get(c, sizeof c, &d) && strlen(d.autoload) == 250);
 /* the disc id's one grammar */
 CHECK(ub_disc_id_text_ok(ID) && !ub_disc_id_text_ok("0123456789abcdef0123456789abcdeF") && !ub_disc_id_text_ok("0123456789abcdef 123456789abcdef"));
}
/* the SUBMEM delta (556 B) and the ENC delta (44 B): golden bytes from the contract's offsets, every
 * alignment, the refusals (length, id, no or unknown bits, a disc bit without an id, a field without its bit, ranges,
 * paths) */
static void submem(void) {
 static uint8_t g[UB_SUBMEM_DELTA_BYTES], b[UB_SUBMEM_DELTA_BYTES + 3];
 struct ub_submem_delta d, back;
 memset(g, 0, sizeof g);
 memcpy(g, ID, 32); put32(g, 32, UB_SUBMEM_SEL | UB_SUBMEM_SYNC | UB_SUBMEM_DISPLAY | UB_SUBMEM_LAST_DIR); g[36] = UB_SUB_KIND_CHOSEN; g[37] = 1;
 put32(g, 40, (uint32_t)-2500); memcpy(g + 44, "/mnt/usb/Filmy/a.srt", 20); memcpy(g + 300, "/mnt/usb/Filmy", 14);
 memset(&d, 0, sizeof d); memcpy(d.disc_id, ID, 33); d.set = UB_SUBMEM_ALL; d.kind = UB_SUB_KIND_CHOSEN; d.display = 1; d.sync_ms = -2500;
 strcpy(d.file, "/mnt/usb/Filmy/a.srt"); strcpy(d.last_dir, "/mnt/usb/Filmy");
 for (unsigned a = 0; a < 4; a++) {
  ub_submem_delta_put(b + a, &d); CHECK(!memcmp(b + a, g, sizeof g));
  memset(&back, 0, sizeof back);   /* the struct's padding compared too */
  CHECK(!ub_submem_delta_get(b + a, UB_SUBMEM_DELTA_BYTES, &back) && !memcmp(&back, &d, sizeof d));
 }
 CHECK(ub_submem_delta_get(g, UB_SUBMEM_DELTA_BYTES - 1, &back) == -1);
 memcpy(b, g, sizeof g); b[0] = 'A'; CHECK(ub_submem_delta_get(b, UB_SUBMEM_DELTA_BYTES, &back) == -1);              /* upper-case digit */
 memcpy(b, g, sizeof g); put32(b, 32, 0); CHECK(ub_submem_delta_get(b, UB_SUBMEM_DELTA_BYTES, &back) == -1);         /* no bit */
 memcpy(b, g, sizeof g); put32(b, 32, 16 | 1); CHECK(ub_submem_delta_get(b, UB_SUBMEM_DELTA_BYTES, &back) == -1);    /* an unknown bit */
 memcpy(b, g, sizeof g); memset(b, 0, 32); CHECK(ub_submem_delta_get(b, UB_SUBMEM_DELTA_BYTES, &back) == -1);       /* disc bits, no id */
 memcpy(b, g, sizeof g); memset(b, 0, 32); put32(b, 32, UB_SUBMEM_LAST_DIR); b[36] = b[37] = 0; put32(b, 40, 0); memset(b + 44, 0, 256);
 CHECK(!ub_submem_delta_get(b, UB_SUBMEM_DELTA_BYTES, &back) && !back.disc_id[0] && back.set == UB_SUBMEM_LAST_DIR);   /* the folder alone: no id */
 memcpy(b, g, sizeof g); put32(b, 32, UB_SUBMEM_DISPLAY); CHECK(ub_submem_delta_get(b, UB_SUBMEM_DELTA_BYTES, &back) == -1);   /* fields without their bits */
 memcpy(b, g, sizeof g); b[36] = 4; CHECK(ub_submem_delta_get(b, UB_SUBMEM_DELTA_BYTES, &back) == -1);              /* kind */
 memcpy(b, g, sizeof g); b[37] = 2; CHECK(ub_submem_delta_get(b, UB_SUBMEM_DELTA_BYTES, &back) == -1);              /* display */
 memcpy(b, g, sizeof g); put32(b, 40, 300001); CHECK(ub_submem_delta_get(b, UB_SUBMEM_DELTA_BYTES, &back) == -1);    /* D */
 memcpy(b, g, sizeof g); b[38] = 1; CHECK(ub_submem_delta_get(b, UB_SUBMEM_DELTA_BYTES, &back) == -1);              /* reserved */
 memcpy(b, g, sizeof g); memcpy(b + 44, "/tmp/a.srt", 11); memset(b + 55, 0, 9); CHECK(ub_submem_delta_get(b, UB_SUBMEM_DELTA_BYTES, &back) == -1);   /* not the stick */
 memcpy(b, g, sizeof g); memset(b + 44, 'x', 256); CHECK(ub_submem_delta_get(b, UB_SUBMEM_DELTA_BYTES, &back) == -1); /* unterminated */
 memcpy(b, g, sizeof g); b[299] = 'x'; CHECK(ub_submem_delta_get(b, UB_SUBMEM_DELTA_BYTES, &back) == -1);           /* unpadded */
}
static void enc(void) {
 uint8_t g[UB_ENC_DELTA_BYTES], b[UB_ENC_DELTA_BYTES + 3];
 struct ub_enc_delta d, back;
 memset(g, 0, sizeof g); memset(g, 0xab, 32); put32(g, 32, 6); put32(g, 36, UB_ENC_DELTA_ASKED);
 memset(d.key, 0xab, 32); d.enc = 6; d.flags = UB_ENC_DELTA_ASKED;
 for (unsigned a = 0; a < 4; a++) {
  ub_enc_delta_put(b + a, &d); CHECK(!memcmp(b + a, g, sizeof g));
  CHECK(!ub_enc_delta_get(b + a, UB_ENC_DELTA_BYTES, &back) && !memcmp(&back, &d, sizeof d));
 }
 CHECK(ub_enc_delta_get(g, UB_ENC_DELTA_BYTES + 1, &back) == -1);
 memcpy(b, g, sizeof g); put32(b, 36, 2); CHECK(ub_enc_delta_get(b, UB_ENC_DELTA_BYTES, &back) == -1);
 memcpy(b, g, sizeof g); put32(b, 40, 1); CHECK(ub_enc_delta_get(b, UB_ENC_DELTA_BYTES, &back) == -1);
}
int main(void) {
 request(); answer();
 submem(); enc();
 if (fails) { printf("bdplay_wire_check FAILED (%d)\n", fails); return 1; }
 printf("bdplay_wire_check passed: the 6-byte request (claim and refresh, every refusal, never a paged walk) and the 592-byte answer against golden bytes at every alignment; refusals of the id, paths, ranges and flags; the SUBMEM (556 B) and ENC (44 B) deltas against golden bytes at every alignment, with their refusals\n");
 return 0;
}
