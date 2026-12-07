/* The clock recording of apl_meda_bdplay with Helper (experiment clock_rec: diagnostic builds only,
 * UB820_EXPERIMENTS=clock_rec). Every input the clock thread consumes and every
 * clock evaluation of PGS and TEXT becomes one line "clockrec <hex>" in TEXT's log (the existing RAM log
 * lane): an 8-byte header {u16 type, u16 len, u32 arrival ms} and the payload, little-endian, as the fixtures
 * under tests/fixtures/clock/ store it.
 *
 * Stateless: the record types, and a macro that compiles to nothing in every other build. With the
 * experiment, ub_clock_rec() formats the line and writes it to TEXT's log through the engines' facade
 * (engines.h): the clock thread's unit and the engines' unit both record through it, and this header holds the
 * build's one experiment test for it. */
#ifndef UB_CLOCK_REC_H
#define UB_CLOCK_REC_H
#include <stdint.h>
#include <string.h>
#include "features/subtitles/engines/engines.h"

enum {UB_CREC_LANE = 1,          /* an accepted clock-lane sample: struct ub_pc_record rebuilt from the state, 64 B */
      UB_CREC_DRAW = 2,          /* the Draw hook's post {play_gen, seconds, mono_lo} as taken */
      UB_CREC_LANE_RESET = 3,    /* the lane's nonce reset {generation} */
      UB_CREC_PLAYBACK = 4,      /* a new playback {play_gen} */
      UB_CREC_LANE_ACTIVE = 5,   /* the lane asked or not {active, disabled} */
      UB_CREC_EVAL_PGS = 6,      /* PGS read its clock {valid, playing, ticks lo/hi, stamp lo/hi} */
      UB_CREC_EVAL_TEXT = 7};    /* TEXT read the snapshot (struct ub_clock_snap) */
#ifdef UB_EXPERIMENT_CLOCK_REC
static void ub_clock_rec(unsigned type, const void *payload, unsigned len, uint64_t arrival_ms) {
 static const char hex[] = "0123456789abcdef";
 unsigned char b[8 + 64];
 char out[2 * sizeof b + 1];
 unsigned i, n;
 if (len > 64) len = 64;
 b[0] = (unsigned char)type; b[1] = (unsigned char)(type >> 8); b[2] = (unsigned char)len; b[3] = 0;
 for (i = 0; i < 4; i++) b[4 + i] = (unsigned char)((uint32_t)arrival_ms >> (8 * i));
 memcpy(b + 8, payload, len);
 n = 8 + len;
 for (i = 0; i < n; i++) { out[2 * i] = hex[b[i] >> 4]; out[2 * i + 1] = hex[b[i] & 15]; }
 out[2 * n] = 0;
 ub_engines.text_log("clockrec %s", out);
}
#define UB_CLOCK_REC(type, payload, len, at) ub_clock_rec((type), (payload), (len), (at))
#else   /* nothing evaluated, nothing compiled */
#define UB_CLOCK_REC(type, payload, len, at) ((void)sizeof(type), (void)sizeof(payload), (void)sizeof(len), (void)sizeof(at))
#endif
#endif
