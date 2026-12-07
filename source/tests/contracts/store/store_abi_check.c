/* The store contract's frozen headers (platform/store/{store.h,store_wire.h,ufs_abi.h}): layouts and golden bytes;
 * write_gate.h: the lists' rules, keyed on the generated storage_sets.h.
 * Run by tests/run_tests.py: host unit store_abi_check (sanitizers), static for ARM under qemu (job store_headers). */
#include "platform/store/store.h"
#include "platform/store/write_gate.h"
#include "platform/store/storage_sets.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void record_golden(void) {
 /* token 0x11223344, n 2, op 1, P_REPLACE_INTENT before R1, rc -1, aux 0x00010000 */
 static const uint8_t want[16] = {0x44,0x33,0x22,0x11, 2,1,6,23, 0xff,0xff,0xff,0xff, 0,0,1,0};
 struct ub_ufs_record r = {0x11223344u, 2, 1, UB_UFS_P_REPLACE_INTENT, UB_UFS_C_RENAME_R1, -1, 0x10000u}, g;
 uint8_t b[17];
 b[0] = 0xAA;   /* decode from an odd address too */
 ub_ufs_record_put(b + 1, &r);
 CHECK(!memcmp(b + 1, want, 16));
 CHECK(ub_ufs_record_get(b + 1, 0x11223344u, &g) == 0 && !memcmp(&g, &r, sizeof r));
 CHECK(ub_ufs_record_get(b + 1, 0x11223345u, &g) == -1);         /* another run's token */
 b[1 + 6] = 0; CHECK(ub_ufs_record_get(b + 1, 0x11223344u, &g) == -1);   /* phase 0 */
 b[1 + 6] = 6; b[1 + 7] = UB_UFS_C_COUNT; CHECK(ub_ufs_record_get(b + 1, 0x11223344u, &g) == -1);
}

static void media_golden(void) {
 struct ub_ufs_media m = {3u, 0u, UB_UFS_ID_HOST | UB_UFS_ID_VOLUME, 7u, 2048u, 0x01020304u, 120176640ull,
                          UB_UFS_FS_FAT32, {0, 0, 0}, 0u}, g;
 uint8_t b[33], back[32];
 char hex[65];
 ub_ufs_media_put(b + 1, &m);
 ub_ufs_hex_put(hex, b + 1);
 hex[64] = 0;
 CHECK(!strcmp(hex, "03000003" "07000000" "00080000" "04030201" "00c0290700000000" "01000000" "00000000"));
 CHECK(ub_ufs_hex_get(back, hex) == 0 && !memcmp(back, b + 1, 32));
 ub_ufs_media_get(back, &g);
 CHECK(!memcmp(&g, &m, sizeof m));
 hex[5] = 'G'; CHECK(ub_ufs_hex_get(back, hex) == -1);
 CHECK(ub_ufs_media_readable(&m) && ub_ufs_media_verifiable(&m) && ub_ufs_media_same(&m, &m));
 g = m; g.host_no = 8;  CHECK(!ub_ufs_media_same(&m, &g));                   /* re-plugged, even the same stick */
 g = m; g.vbr_digest ^= 1; CHECK(!ub_ufs_media_same(&m, &g));               /* another volume */
 g = m; g.flags = UB_UFS_ID_HOST; g.vbr_digest = 0; g.vol_lba = 0; g.fs = UB_UFS_FS_NONE; /* no supported volume */
 CHECK(ub_ufs_media_readable(&g) && !ub_ufs_media_verifiable(&g));          /* readable, never verified */
 CHECK(UB_STORE_M_NONE == 0 && UB_STORE_M_AMBIGUOUS == 1 && UB_STORE_M_UNREADABLE == 2 &&
       UB_STORE_M_READABLE == 3 && UB_STORE_M_VERIFIED == 4);
 g = m; g.flags = UB_UFS_ID_VOLUME; g.host_no = 0; CHECK(ub_ufs_media_readable(&g)); /* host link unparsable: still readable */
 g = m; g.fs = UB_UFS_FS_NONE; CHECK(!ub_ufs_media_readable(&g));           /* flag and fs must agree */
 g = m; g.fs = 2; CHECK(ub_ufs_media_verifiable(&g) && !ub_ufs_media_same(&m, &g)); /* a future fs value: additive */
 g = m; g.disk = 5; CHECK(!ub_ufs_media_readable(&g));
 g = m; g.reserved32 = 1; CHECK(!ub_ufs_media_readable(&g));
 g = m; g.reserved8[1] = 1; CHECK(!ub_ufs_media_readable(&g));
 CHECK(ub_ufs_op_writes(UB_UFS_OP_WRITE) && ub_ufs_op_writes(UB_UFS_OP_MKDIR) && !ub_ufs_op_writes(UB_UFS_OP_LOAD) &&
       !ub_ufs_op_writes(UB_UFS_OP_READ) && !ub_ufs_op_writes(UB_UFS_OP_PROBE));
}

static void commit_header(void) {
 struct ub_store_commit_hdr h = {{UB_STORE_D_SUBMEM, 41u}, {0x01020304u, 0x05060708u, 9u, 0u}, UB_STORE_NOW, 8u, 0u}, g;
 static const uint8_t want[32] = {2,0,0,0, 41,0,0,0, 4,3,2,1, 8,7,6,5, 9,0,0,0, 0,0,0,0, 1,0, 8,0, 0,0,0,0};
 uint8_t b[1 + 40];
 ub_store_commit_hdr_put(b + 1, &h);
 CHECK(!memcmp(b + 1, want, 32));
 CHECK(ub_store_commit_hdr_get(b + 1, 40, UB_STORE_D_SUBMEM, &g) == 0 && !memcmp(&g, &h, sizeof h));
 CHECK(ub_store_commit_hdr_get(b + 1, 39, UB_STORE_D_SUBMEM, &g) == UB_STORE_R_HEADER);   /* delta_len */
 CHECK(ub_store_commit_hdr_get(b + 1, 40, UB_STORE_D_ENCODINGS, &g) == UB_STORE_R_DOMAIN); /* wrong op */
 CHECK(ub_store_commit_hdr_get(b + 1, 31, UB_STORE_D_SUBMEM, &g) == UB_STORE_R_HEADER);
 b[1 + 16] = 0; CHECK(ub_store_commit_hdr_get(b + 1, 40, UB_STORE_D_SUBMEM, &g) == UB_STORE_R_MEDIA); /* half none */
 memset(b + 1 + 8, 0, 16); CHECK(ub_store_commit_hdr_get(b + 1, 40, UB_STORE_D_SUBMEM, &g) == 0);     /* none ok */
 b[1 + 4] = 0; CHECK(ub_store_commit_hdr_get(b + 1, 40, UB_STORE_D_SUBMEM, &g) == UB_STORE_R_SEQ);    /* seq 0 */
 b[1 + 4] = 41; b[1 + 24] = 2; CHECK(ub_store_commit_hdr_get(b + 1, 40, UB_STORE_D_SUBMEM, &g) == UB_STORE_R_HEADER);
 b[1 + 24] = 1; b[1 + 31] = 1; CHECK(ub_store_commit_hdr_get(b + 1, 40, UB_STORE_D_SUBMEM, &g) == UB_STORE_R_HEADER);
}

static void state_golden(void) {
 struct ub_store_state_hdr h = {0x0a0b0c0du, 0x01u, 3u, UB_STORE_M_VERIFIED, 1, UB_STORE_S_OVERDUE, 1, 77u, 1500u, 0u, 0u}, gh;
 struct ub_store_state_dom gd[UB_STORE_D_MAX];
 struct ub_store_state_dom d = {UB_STORE_D_CONFIG, UB_STORE_F_DIRTY | UB_STORE_F_CURRENT, 0, 12u};
 static const uint8_t want[40] = {0x0d,0x0c,0x0b,0x0a, 1,0,0,0, 3,0,0,0, 4,1,3,1, 77,0,0,0, 0xdc,5,0,0, 0,0,0,0, 0,0,0,0,
                                  1,3,0,0, 12,0,0,0};
 uint8_t b[40];
 ub_store_state_hdr_put(b, &h);
 ub_store_state_dom_put(b + 32, &d);
 CHECK(!memcmp(b, want, 40));
 CHECK(ub_store_state_get(b, 40, &gh, gd) == 0 && gh.job_id == 77u && gd[0].view_rev == 12u);
 CHECK(ub_store_state_get(b, 48, &gh, gd) == -1);                /* count says one entry */
 b[12] = 5; CHECK(ub_store_state_get(b, 40, &gh, gd) == -1);     /* media state out of range */
 b[12] = 4; b[32] = 0; CHECK(ub_store_state_get(b, 40, &gh, gd) == -1);   /* domain id 0 */
 b[32] = 1; memset(b, 0, 8); CHECK(ub_store_state_get(b, 40, &gh, gd) == -1); /* boot id none */
}

/* write_gate.h: sets unique in each list, every one a set storage_sets.h
 * knows (never 0: no known set), every entry names its run, write => raw, and the counts match the
 * arrays the store's configuration is built from. */
struct gate_entry { uint32_t set; const char *run; };
#define GATE_ENTRY(set, run) {(uint32_t)(set), run},
#define KNOWN_SET(set, digest) (uint32_t)(set),
static int known_set(uint32_t set) {
 static const uint32_t known[] = { UB_STORAGE_SET_DIGESTS(KNOWN_SET) 0 };
 for (unsigned i = 0; known[i]; i++) if (known[i] == set) return 1;
 return 0;
}
static void write_gate(void) {
 static const struct gate_entry raw[] = { UB_STORE_RAW_SETS(GATE_ENTRY) {0, 0} };
 static const struct gate_entry wr[] = { UB_STORE_WRITE_SETS(GATE_ENTRY) {0, 0} };
 static const uint32_t raw_ids[] = { UB_STORE_RAW_SETS(UB_STORE_GATE_ID) 0 };
 static const uint32_t wr_ids[] = { UB_STORE_WRITE_SETS(UB_STORE_GATE_ID) 0 };
 unsigned nraw = (unsigned)(sizeof raw / sizeof raw[0]) - 1u, nwr = (unsigned)(sizeof wr / sizeof wr[0]) - 1u;
 CHECK(nraw == UB_STORE_RAW_SET_COUNT && sizeof raw_ids / sizeof raw_ids[0] == nraw + 1u);
 CHECK(nwr == UB_STORE_WRITE_SET_COUNT && sizeof wr_ids / sizeof wr_ids[0] == nwr + 1u);
 CHECK(!known_set(0) && known_set(1));                 /* 1.82 and 1.85: set 1 (storage_sets.h) */
 for (unsigned i = 0; i < nraw; i++) {
  CHECK(raw[i].run && raw[i].run[0] && raw_ids[i] == raw[i].set && known_set(raw[i].set));
  for (unsigned j = 0; j < i; j++) CHECK(raw[j].set != raw[i].set);
 }
 for (unsigned i = 0; i < nwr; i++) {
  unsigned in_raw = 0;
  CHECK(wr[i].run && wr[i].run[0] && wr_ids[i] == wr[i].set && known_set(wr[i].set));
  for (unsigned j = 0; j < i; j++) CHECK(wr[j].set != wr[i].set);
  for (unsigned j = 0; j < nraw; j++) in_raw |= raw[j].set == wr[i].set;
  CHECK(in_raw);
 }
}

static void get_answer(void) {
 struct ub_store_answer_hdr a = {{0x11u, 0x22u, 3u, 0u}, 9u, 4u, 0u}, g;
 struct ub_store_get_hdr q;
 static const uint8_t qwant[12] = {2,0,0,0, 4,0, 0,0, 'k','e','y','1'};
 uint8_t b[1 + 28];
 ub_store_answer_hdr_put(b + 1, &a);
 CHECK(ub_store_answer_hdr_get(b + 1, 28, &g) == 0 && g.view_rev == 9u && g.value_len == 4u && g.media.media_gen == 3u);
 CHECK(ub_store_answer_hdr_get(b + 1, 27, &g) == -1);
 b[1 + 20] = 0xff; b[1 + 21] = 0xff; CHECK(ub_store_answer_hdr_get(b + 1, 28, &g) == -1);   /* value_len over max */
 ub_store_answer_hdr_put(b + 1, &a);
 b[1 + 8] = 0; CHECK(ub_store_answer_hdr_get(b + 1, 28, &g) == -1);   /* half-none media ref */
 CHECK(ub_store_get_hdr_get(qwant, 12, &q) == 0 && q.domain == 2u && q.key_len == 4u);
 CHECK(ub_store_get_hdr_get(qwant, 11, &q) == -1);
}

int main(void) {
 record_golden();
 media_golden();
 commit_header();
 state_golden();
 get_answer();
 write_gate();
 printf("store_abi_check %s (record 16 B, media 32 B, commit header 32 B, state %u..%u B, result %u B, store %u B;"
        " write gate: %u raw, %u write)\n",
        fails ? "FAILED" : "passed", (unsigned)UB_STORE_STATE_HDR, (unsigned)UB_STORE_STATE_MAX,
        (unsigned)sizeof(struct ub_store_result), (unsigned)sizeof(struct ub_store),
        UB_STORE_RAW_SET_COUNT, UB_STORE_WRITE_SET_COUNT);
 return fails != 0;
}
