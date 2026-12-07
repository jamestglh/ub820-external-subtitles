/* platform/store/volume.c: the raw locator and the FAT32 implementation (tests U1, U3's
 * raw half; V1 mirroring in the boot sector, V2 file reads by the per-cluster end-of-chain
 * rule with mirrored FATs, V3 directory walks and lookups over the whole mirrored chain, V4 the per-walk
 * FAT cache). Images are built by fat32_image.h. */
#include "tests/platform/store/fat32_image.h"
#include <assert.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL store_volume_test:%d: %s\n", __LINE__, #c); failures++; } } while (0)
#define VOL_SECTORS 70000u          /* > 65525 clusters at one sector per cluster, plus FATs */

static struct ub_vol_found locate(struct img *m) {
 struct ub_vol_dev d = img_dev(m);
 struct ub_vol_found f;
 uint8_t buf[512];
 CHECK(ub_vol_locate(&d, &f, buf) == 0);
 return f;
}
static void one_volume_layouts(void) {
 struct img m;
 struct fat f;
 struct ub_vol_found r;
 /* partitionless */
 img_init(&m, VOL_SECTORS + 10); fat_mkfs(&f, &m, 0, VOL_SECTORS, 1, "HELPER     ");
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_FAT32 && r.lba == 0 && r.candidates == 1 && r.vbr_digest); img_free(&m);
 /* every MBR slot */
 for (int slot = 0; slot < 4; slot++) {
  img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, slot, 0x0C, 2048, VOL_SECTORS); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
  r = locate(&m); CHECK(r.fs == UB_UFS_FS_FAT32 && r.lba == 2048); img_free(&m);
 }
 /* an extended partition with the volume in its second logical drive */
 img_init(&m, 2 * VOL_SECTORS + 8192); img_mbr(&m, 1, 0x0F, 1000, 2 * VOL_SECTORS + 4000);
 img_ebr(&m, 1000, 0x83, 63, 100, 300); img_ebr(&m, 1300, 0x0C, 63, VOL_SECTORS, 0);
 fat_mkfs(&f, &m, 1363, VOL_SECTORS, 1, "HELPER     ");
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_FAT32 && r.lba == 1363); img_free(&m);
 /* GPT, good and bad CRC; a start at or above 2^32 is not looked at */
 {
  uint64_t starts[2] = {4096, 0x100000000ull};
  img_init(&m, VOL_SECTORS + 8192); img_gpt(&m, 2, starts, 0); fat_mkfs(&f, &m, 4096, VOL_SECTORS, 1, "HELPER     ");
  r = locate(&m); CHECK(r.fs == UB_UFS_FS_FAT32 && r.lba == 4096); img_free(&m);
  img_init(&m, VOL_SECTORS + 8192); img_gpt(&m, 1, starts, 1); fat_mkfs(&f, &m, 4096, VOL_SECTORS, 1, "HELPER     ");
  r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && r.candidates == 0); img_free(&m);
 }
}
static void not_verifiable(void) {
 struct img m;
 struct fat f, g;
 struct ub_vol_found r;
 /* two FAT32 volumes: not exactly one */
 img_init(&m, 2 * VOL_SECTORS + 8192);
 img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS); img_mbr(&m, 1, 0x0C, 2048 + VOL_SECTORS, VOL_SECTORS);
 fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "A          "); fat_mkfs(&g, &m, 2048 + VOL_SECTORS, VOL_SECTORS, 1, "B          ");
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && r.candidates == 2 && !r.vbr_digest); img_free(&m);
 /* a FAT16-sized volume (too few clusters), an unformatted partition, no table at all */
 img_init(&m, 40000); img_mbr(&m, 0, 0x06, 2048, 30000); fat_mkfs(&f, &m, 2048, 30000, 1, "SMALL      ");
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && !r.candidates); img_free(&m);
 img_init(&m, 40000); img_mbr(&m, 0, 0x0C, 2048, 30000); r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE); img_free(&m);
 img_init(&m, 40000); r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE); img_free(&m);
 /* sector 0 unreadable: an I/O error, not "none" */
 {
  struct ub_vol_dev d;
  uint8_t buf[512];
  img_init(&m, 40000); m.fail_lba_set = 1; m.fail_lba = 0; d = img_dev(&m);
  CHECK(ub_vol_locate(&d, &r, buf) == -1); img_free(&m);
 }
}
static void walk_and_read(void) {
 struct img m;
 struct fat f;
 struct ub_vol v;
 struct ub_vol_entry e;
 struct ub_vol_dev d;
 struct ub_vol_found r;
 static uint8_t big[5000], out[8192];
 uint32_t sub, got = 0;
 for (unsigned i = 0; i < sizeof big; i++) big[i] = (uint8_t)(i * 7 + 3);
 img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
 sub = fat_mkdir(&f, f.root, "SUB        ", "sub");
 fat_file(&f, sub, "UB820_~1CFG", "ub820_menu.cfg", (const uint8_t *)"[ui]\nx=1\n", 9, 0);
 fat_file(&f, sub, "ENGINE     ", 0, big, sizeof big, 1);                     /* 8.3 only, fragmented */
 fat_file(&f, sub, "UB820_~2CFG", "ub820_subtitles.cfg", big, 1300, 1);
 r = locate(&m); d = img_dev(&m);
 CHECK(ub_vol_open(&v, &d, &r) == 0);
 CHECK(ub_vol_lookup_path(&v, "sub/ub820_menu.cfg", &e) == 0 && e.size == 9 && !e.dir);
 CHECK(v.fs->read(&v, &e, out, sizeof out, &got) == 0 && got == 9 && !memcmp(out, "[ui]\nx=1\n", 9));
 CHECK(ub_vol_lookup_path(&v, "SUB/UB820_MENU.CFG", &e) == 0);                 /* case folded */
 CHECK(ub_vol_lookup_path(&v, "sub/engine", &e) == 0 && e.size == sizeof big);  /* 8.3 name */
 CHECK(v.fs->read(&v, &e, out, sizeof out, &got) == 0 && got == sizeof big && !memcmp(out, big, sizeof big));
 CHECK(v.fs->read(&v, &e, out, 100, &got) == 0 && got == 100 && !memcmp(out, big, 100));   /* a prefix */
 CHECK(ub_vol_lookup_path(&v, "sub/ub820_subtitles.cfg", &e) == 0 && e.size == 1300);
 CHECK(ub_vol_lookup_path(&v, "sub/absent.cfg", &e) == 1);
 CHECK(ub_vol_lookup_path(&v, "nosuch/x", &e) == 1);
 CHECK(ub_vol_lookup_path(&v, "sub/ub820_menu.cfg/x", &e) == 1);                /* a file is no folder */
 /* a chain shorter than the size is malformed, a loop is an error */
 {
  uint32_t c = f.next;
  fat_file(&f, sub, "SHORT      ", 0, big, 2000, 0);
  fat_set(&f, c + 1, 0x0FFFFFFF);                                                /* cut after 2 of 4 clusters */
  CHECK(ub_vol_lookup_path(&v, "sub/short", &e) == 0 && v.fs->read(&v, &e, out, sizeof out, &got) == -1);
  fat_set(&f, c + 1, c + 1);            /* a self-loop within what is read: an error, not repeated bytes */
  CHECK(v.fs->read(&v, &e, out, sizeof out, &got) == -1);
  fat_set(&f, c, c);                    /* a self-loop at the first cluster */
  CHECK(v.fs->read(&v, &e, out, sizeof out, &got) == -1);
 }
 img_free(&m);
}
/* Long names whose parts are out of order or repeated never match; a first cluster outside the
 * volume is an error before any read of it. */
static void malformed_entries(void) {
 struct img m;
 struct fat f;
 struct ub_vol v;
 struct ub_vol_entry e;
 struct ub_vol_dev d;
 struct ub_vol_found r;
 uint32_t sub;
 uint8_t *s;
 img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
 sub = fat_mkdir(&f, f.root, "SUB        ", "sub");
 fat_file(&f, sub, "UB820_~2CFG", "ub820_subtitles.cfg", (const uint8_t *)"s=1\n", 4, 0);   /* 2 long-name parts */
 r = locate(&m); d = img_dev(&m);
 CHECK(ub_vol_open(&v, &d, &r) == 0);
 CHECK(ub_vol_lookup_path(&v, "sub/ub820_subtitles.cfg", &e) == 0);
 s = img_sec(&m, fat_clba(&f, sub));                       /* ".", "..", part 2 (0x42), part 1 (0x01), short */
 CHECK(s[2 * 32] == 0x42 && s[3 * 32] == 0x01);
 s[3 * 32] = 0x02;                                         /* part 2 twice */
 CHECK(ub_vol_lookup_path(&v, "sub/ub820_subtitles.cfg", &e) == 1);
 CHECK(ub_vol_lookup_path(&v, "sub/UB820_~2.CFG", &e) == 0);                 /* the 8.3 name still does */
 s[3 * 32] = 0x01; s[2 * 32] = 0x41;                       /* last part says 1, then part 1 again */
 CHECK(ub_vol_lookup_path(&v, "sub/ub820_subtitles.cfg", &e) == 1);
 s[2 * 32] = 0x42;
 CHECK(ub_vol_lookup_path(&v, "sub/ub820_subtitles.cfg", &e) == 0);
 s[4 * 32 + 20] = 0xFF; s[4 * 32 + 21] = 0x0F;            /* first cluster high word: far outside the volume */
 CHECK(ub_vol_lookup_path(&v, "sub/ub820_subtitles.cfg", &e) == -1);
 img_free(&m);
}
/* Uniqueness needs the whole structure: a broken EBR chain, an unreadable candidate or GPT entries,
 * a volume larger than its partition. */
static void incomplete_structures(void) {
 struct img m;
 struct fat f;
 struct ub_vol_found r;
 /* EBR chain: the volume is in the first logical drive, the second EBR is not one */
 img_init(&m, 2 * VOL_SECTORS + 8192); img_mbr(&m, 1, 0x0F, 1000, 2 * VOL_SECTORS + 4000);
 img_ebr(&m, 1000, 0x0C, 63, VOL_SECTORS, VOL_SECTORS + 500);
 fat_mkfs(&f, &m, 1063, VOL_SECTORS, 1, "HELPER     ");
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && r.incomplete && r.candidates == 1); img_free(&m);
 /* a candidate's boot sector unreadable */
 img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS); img_mbr(&m, 1, 0x0C, 1024, 500);
 fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
 m.fail_lba_set = 1; m.fail_lba = 1024;
 { struct ub_vol_dev d = img_dev(&m); uint8_t buf[512]; CHECK(ub_vol_locate(&d, &r, buf) == -1 && r.fs == UB_UFS_FS_NONE && r.io_error); }   /* a device error, not "no volume" */
 img_free(&m);
 /* GPT entries unreadable */
 {
  uint64_t starts[1] = {4096};
  img_init(&m, VOL_SECTORS + 8192); img_gpt(&m, 1, starts, 0); fat_mkfs(&f, &m, 4096, VOL_SECTORS, 1, "HELPER     ");
  m.fail_lba_set = 1; m.fail_lba = 2;
  { struct ub_vol_dev d = img_dev(&m); uint8_t buf[512]; CHECK(ub_vol_locate(&d, &r, buf) == -1 && r.fs == UB_UFS_FS_NONE && r.io_error); }
  img_free(&m);
 }
 /* the boot sector claims more sectors than its partition holds */
 img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS - 100); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && !r.candidates); img_free(&m);
 /* a real FAT16 boot sector (root entries, 16-bit FAT size) is not FAT32 */
 {
  uint8_t *bs;
  img_init(&m, 40000); img_mbr(&m, 0, 0x06, 2048, 30000);
  bs = img_sec(&m, 2048);
  bs[0] = 0xEB; bs[1] = 0x3C; bs[2] = 0x90; put16(bs + 11, 512); bs[13] = 4; put16(bs + 14, 4); bs[16] = 2;
  put16(bs + 17, 512); put16(bs + 19, 30000); bs[21] = 0xF8; put16(bs + 22, 30); bs[510] = 0x55; bs[511] = 0xAA;
  r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && !r.candidates && !r.incomplete); img_free(&m);
 }
}
/* ---- R-8: the locator's and walker's remaining evidence rules ---------------------- */
struct counting { struct img *m; unsigned reads, second; int tamper; uint8_t alt[512]; };
static int counting_read(void *ctx, uint64_t lba, uint32_t count, uint8_t *buf) {
 struct counting *c = ctx;
 for (uint32_t k = 0; k < count; k++) {
  c->reads++;
  if (c->tamper && lba + k == 2 && c->second++) { memcpy(buf + k * 512u, c->alt, 512); continue; }   /* a reread differs */
  if (img_read(c->m, lba + k, 1, buf + k * 512u)) return -1;
 }
 return 0;
}
static void r8_volume(void) {
 struct img m;
 struct fat f, g;
 struct ub_vol_found r;
 struct ub_vol v;
 struct ub_vol_entry e;
 struct ub_vol_dev d;
 uint8_t buf[512];
 /* a zero-length MBR partition holds no volume (not "up to the disk's end") */
 img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, 0); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && !r.candidates); img_free(&m);
 /* a logical volume escaping its extended partition */
 img_init(&m, VOL_SECTORS + 8192); img_mbr(&m, 1, 0x0F, 1000, 5000);
 img_ebr(&m, 1000, 0x0C, 63, VOL_SECTORS, 0); fat_mkfs(&f, &m, 1063, VOL_SECTORS, 1, "HELPER     ");
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && r.incomplete); img_free(&m);
 /* GPT entries are parsed from the bytes their CRC covered: a reread that differs is never used */
 {
  uint64_t starts[1] = {4096};
  struct counting c;
  img_init(&m, 2 * VOL_SECTORS + 16384); img_gpt(&m, 1, starts, 0);
  fat_mkfs(&f, &m, 4096, VOL_SECTORS, 1, "HELPER     "); fat_mkfs(&g, &m, 8192 + VOL_SECTORS, VOL_SECTORS, 1, "OTHER      ");
  memset(&c, 0, sizeof c); c.m = &m; c.tamper = 1;
  memcpy(c.alt, img_sec(&m, 2), 512); put64(c.alt + 32, 8192 + VOL_SECTORS);
  d.read = counting_read; d.ctx = &c; d.sectors = m.sectors;
  CHECK(ub_vol_locate(&d, &r, buf) == 0 && r.fs == UB_UFS_FS_FAT32 && r.lba == 4096);
  img_free(&m);
 }
 /* a directory chain of 300 clusters looping back: caught early (Brent), not after 65536 entries */
 {
  struct counting c;
  uint32_t sub, prev, first10 = 0;
  img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
  sub = fat_mkdir(&f, f.root, "SUB        ", "sub");
  prev = sub;
  for (int i = 1; i < 300; i++) { uint32_t cl = fat_alloc(&f); fat_set(&f, prev, cl); prev = cl; if (i == 10) first10 = cl; }
  fat_set(&f, prev, first10);                                    /* the loop */
  for (uint32_t cl = sub; cl < sub + 300; cl++) {                /* every entry used: no end-of-directory mark */
   uint8_t *s = img_sec(&m, fat_clba(&f, cl));
   for (int i = 0; i < 16; i++) if (!s[i * 32]) { memcpy(s + i * 32, "FILLER  TXT", 11); s[i * 32 + 11] = 0x20; }
  }
  memset(&c, 0, sizeof c); c.m = &m;
  d.read = counting_read; d.ctx = &c; d.sectors = m.sectors;
  r = locate(&m);
  CHECK(ub_vol_open(&v, &d, &r) == 0);
  c.reads = 0;
  CHECK(ub_vol_lookup_path(&v, "sub/nothere", &e) == -1 && c.reads < 2000);
  img_free(&m);
 }
 /* a folder entry with cluster 0 names the root only as "..": any other is malformed */
 {
  uint8_t eng[3] = {'e', 'l', 'f'};
  img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
  fat_file(&f, f.root, "ENGAGE     ", "engage", eng, 3, 0);
  fat_entry(&f, f.root, "SUB2       ", 0, 0x10, 0, 0);
  r = locate(&m); d = img_dev(&m);
  CHECK(ub_vol_open(&v, &d, &r) == 0);
  CHECK(ub_vol_lookup_path(&v, "sub2/engage", &e) == -1);
  CHECK(ub_vol_lookup_path(&v, "engage", &e) == 0);
  img_free(&m);
 }
}
/* ---- evidence errors stay sticky, extents are never clipped, a consumed chain is unique ---- */
static void r3_volume(void) {
 struct img m;
 struct fat f;
 struct ub_vol_found r;
 struct ub_vol v;
 struct ub_vol_entry e;
 struct ub_vol_dev d;
 static uint8_t big[3000], out[4096];
 uint32_t got = 0;
 /* a broken EBR before a good GPT: the GPT's success never clears the EBR's incompleteness */
 {
  uint64_t starts[1] = {4096};
  img_init(&m, 2 * VOL_SECTORS + 16384); img_gpt(&m, 1, starts, 0);
  img_mbr(&m, 1, 0xEE, 1, 0xFFFFFFFFu);                       /* the protective entry in slot 1 */
  img_mbr(&m, 0, 0x0F, VOL_SECTORS + 8192, 4000);             /* slot 0, walked first: its EBR has no signature */
  fat_mkfs(&f, &m, 4096, VOL_SECTORS, 1, "HELPER     ");
  r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && r.incomplete && r.candidates == 1);
  img_free(&m);
 }
 /* a primary partition running past the disk's end: incomplete, never clipped to the disk */
 img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS + 4096); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && r.incomplete && !r.candidates); img_free(&m);
 /* an extended container running past the disk's end, its one logical FAT32 volume in bounds */
 img_init(&m, VOL_SECTORS + 8192); img_mbr(&m, 1, 0x0F, 1000, VOL_SECTORS + 8192);
 img_ebr(&m, 1000, 0x0C, 63, VOL_SECTORS, 0); fat_mkfs(&f, &m, 1063, VOL_SECTORS, 1, "HELPER     ");
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && r.incomplete && !r.candidates); img_free(&m);
 img_init(&m, VOL_SECTORS + 8192); img_mbr(&m, 1, 0x0F, 1000, VOL_SECTORS + 4000);   /* the control: within the disk */
 img_ebr(&m, 1000, 0x0C, 63, VOL_SECTORS, 0); fat_mkfs(&f, &m, 1063, VOL_SECTORS, 1, "HELPER     ");
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_FAT32 && !r.incomplete && r.lba == 1063); img_free(&m);
 /* a file chain A -> B -> C -> D -> C (the repeat at no power-of-two step, where a checkpoint detector
  * looks): the prefix that consumes C twice is an error, a shorter one is not */
 for (unsigned i = 0; i < sizeof big; i++) big[i] = (uint8_t)(i * 5 + 1);
 img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
 {
  uint32_t c = f.next;
  fat_file(&f, f.root, "LOOPED  BIN", 0, big, sizeof big, 0);   /* 6 clusters c..c+5 */
  fat_set(&f, c + 3, c + 2);                                   /* D -> C */
  r = locate(&m); d = img_dev(&m);
  CHECK(ub_vol_open(&v, &d, &r) == 0 && ub_vol_lookup_path(&v, "looped.bin", &e) == 0);
  CHECK(v.fs->read(&v, &e, out, sizeof out, &got) == -1);     /* the whole file */
  CHECK(v.fs->read(&v, &e, out, 2100, &got) == -1);           /* a prefix reaching C the second time */
  CHECK(v.fs->read(&v, &e, out, 2048, &got) == 0 && got == 2048 && !memcmp(out, big, 2048));   /* A, B, C, D */
 }
 img_free(&m);
}

/* ---- D6: mirrored FATs, the per-cluster end-of-chain rule, walks, the per-walk cache ---- */
static void open_vol(struct img *m, struct ub_vol *v, struct ub_vol_dev *d) {
 struct ub_vol_found r = locate(m);
 *d = img_dev(m);
 CHECK(ub_vol_open(v, d, &r) == 0);
}
/* V1: two FATs need mirroring on (ExtFlags bit 7 clear); one FAT needs ExtFlags bits 0-3 zero */
static void v1_mirroring(void) {
 struct img m;
 struct fat f;
 struct ub_vol_found r;
 img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_FAT32);
 put16(img_sec(&m, 2048) + 40, 0x0080);                          /* 2 FATs, mirroring off (FAT1 active) */
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && !r.candidates);
 put16(img_sec(&m, 2048) + 40, 0x0001);                          /* 2 FATs, mirroring on: bits 0-3 do not matter */
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_FAT32);
 img_free(&m);
 img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS); fat_mkfs_n(&f, &m, 2048, VOL_SECTORS, 1, "ONEFAT     ", 1);
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_FAT32);                 /* one FAT, ExtFlags 0 */
 {
  struct ub_vol v; struct ub_vol_dev d; struct ub_vol_entry e; uint8_t out[64]; uint32_t got;
  fat_file(&f, f.root, "ONE     TXT", 0, (const uint8_t *)"one\n", 4, 0);
  open_vol(&m, &v, &d);
  CHECK(v.nfat == 1 && ub_vol_lookup_path(&v, "one.txt", &e) == 0 && v.fs->read(&v, &e, out, sizeof out, &got) == 0 && got == 4);
 }
 put16(img_sec(&m, 2048) + 40, 0x0001);                          /* one FAT that is not FAT 0 */
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && !r.candidates);
 img_free(&m);
}
/* V2: reads. Every consumed cluster's FAT entry from both copies; N = clusters the size needs; the i-th
 * consumed cluster has a valid link for i < N and end-of-chain for i == N, also for a prefix. */
static void v2_reads(void) {
 struct img m;
 struct fat f;
 struct ub_vol v;
 struct ub_vol_dev d;
 struct ub_vol_entry e;
 static uint8_t data[70000], out[70000];
 uint32_t got = 0, c;
 for (unsigned i = 0; i < sizeof data; i++) data[i] = (uint8_t)(i * 11 + 5);
 img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
 c = f.next; fat_file(&f, f.root, "THREE   BIN", 0, data, 1500, 0);   /* clusters c, c+1, c+2 */
 open_vol(&m, &v, &d);
 CHECK(ub_vol_lookup_path(&v, "three.bin", &e) == 0 && v.fs->read(&v, &e, out, sizeof out, &got) == 0 && got == 1500 && !memcmp(out, data, 1500));
 fat_set2(&f, c, c + 2);                                          /* FAT2 differs at an intermediate cluster */
 CHECK(v.fs->read(&v, &e, out, sizeof out, &got) == -1 && v.err == UB_VOL_E_MIRROR);
 CHECK(v.fs->read(&v, &e, out, 100, &got) == -1);                /* even a prefix inside that cluster */
 fat_set2(&f, c, c + 1);
 fat_set2(&f, c + 2, 0x0FFFFFF8u);                                /* the last cluster: both end-of-chain, different values */
 CHECK(v.fs->read(&v, &e, out, sizeof out, &got) == -1 && v.err == UB_VOL_E_MIRROR);
 CHECK(v.fs->read(&v, &e, out, 1024, &got) == 0 && got == 1024);  /* a prefix of the first two never reads the third's entry */
 CHECK(v.fs->read(&v, &e, out, 1025, &got) == -1);                /* one byte into the last cluster: its end is checked */
 fat_set2(&f, c + 2, 0x0FFFFFFFu);
 CHECK(v.fs->read(&v, &e, out, sizeof out, &got) == 0);
 /* a trailing extra cluster after a full read */
 {
  uint32_t extra = fat_alloc(&f);
  fat_set(&f, c + 2, extra);
  CHECK(v.fs->read(&v, &e, out, sizeof out, &got) == -1 && v.err == UB_VOL_E_STRUCT);
  CHECK(v.fs->read(&v, &e, out, 1100, &got) == -1);               /* a prefix ending inside the last cluster too */
  fat_set(&f, c + 2, 0x0FFFFFFF);
 }
 /* 50 B of a 100 B file in one 512 B cluster: its entry must be end-of-chain */
 c = f.next; fat_file(&f, f.root, "SMALL   BIN", 0, data, 100, 0);
 CHECK(ub_vol_lookup_path(&v, "small.bin", &e) == 0 && v.fs->read(&v, &e, out, 50, &got) == 0 && got == 50);
 { uint32_t x = fat_alloc(&f); fat_set(&f, c, x); }
 CHECK(v.fs->read(&v, &e, out, 50, &got) == -1);
 fat_set(&f, c, 0x0FFFFFFF);
 fat_set2(&f, c, 0x0FFFFFF8u);                                    /* a single cluster whose copies differ */
 CHECK(v.fs->read(&v, &e, out, 50, &got) == -1 && v.err == UB_VOL_E_MIRROR);
 fat_set2(&f, c, 0x0FFFFFFFu);
 /* a 64 KiB prefix of a larger file needs a valid link at its last consumed cluster */
 c = f.next; fat_file(&f, f.root, "LARGE   BIN", 0, data, sizeof data, 0);
 CHECK(ub_vol_lookup_path(&v, "large.bin", &e) == 0 && v.fs->read(&v, &e, out, 65536, &got) == 0 && got == 65536 && !memcmp(out, data, 65536));
 fat_set(&f, c + 127, 0x0FFFFFFF);                               /* the file ends early, right after the prefix */
 CHECK(v.fs->read(&v, &e, out, 65536, &got) == -1);
 fat_set(&f, c + 127, c + 128);
 /* size 0: first cluster 0; a valid first cluster that ends at once; one that goes on */
 fat_entry(&f, f.root, "EMPTY0  BIN", 0, 0x20, 0, 0);
 CHECK(ub_vol_lookup_path(&v, "empty0.bin", &e) == 0 && v.fs->read(&v, &e, out, 10, &got) == 0 && got == 0);
 c = fat_alloc(&f); fat_entry(&f, f.root, "EMPTY1  BIN", 0, 0x20, c, 0);
 CHECK(ub_vol_lookup_path(&v, "empty1.bin", &e) == 0 && v.fs->read(&v, &e, out, 10, &got) == 0 && got == 0);
 { uint32_t x = fat_alloc(&f); fat_set(&f, c, x); }
 CHECK(v.fs->read(&v, &e, out, 10, &got) == -1);
 fat_entry(&f, f.root, "EMPTY2  BIN", 0, 0x20, 1, 0);             /* cluster 1 is never a valid first cluster */
 CHECK(ub_vol_lookup_path(&v, "empty2.bin", &e) == 0 && v.fs->read(&v, &e, out, 10, &got) == -1);
 img_free(&m);
}
/* V3: walks and lookups follow and check the whole chain; display names */
struct seen_names { int n; char lfn[8][64], sfn[8][16]; uint8_t dir[8]; };
static int note(void *ctx, const char *lfn, size_t lfn_len, const char *sfn, size_t sfn_len, const struct ub_vol_entry *e) {
 struct seen_names *s = ctx;
 if (s->n < 8) {
  snprintf(s->lfn[s->n], sizeof s->lfn[0], "%.*s", (int)lfn_len, lfn);
  snprintf(s->sfn[s->n], sizeof s->sfn[0], "%.*s", (int)sfn_len, sfn);
  s->dir[s->n] = e->dir;
 }
 s->n++;
 return 0;
}
static void v3_walks(void) {
 struct img m;
 struct fat f;
 struct ub_vol v;
 struct ub_vol_dev d;
 struct ub_vol_entry e;
 struct seen_names sn;
 uint32_t sub, second;
 uint8_t *s;
 img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
 sub = fat_mkdir(&f, f.root, "SUB        ", "sub");
 fat_file(&f, sub, "UB820_~1CFG", "ub820_menu.cfg", (const uint8_t *)"m\n", 2, 0);
 fat_file(&f, sub, "PLAIN   TXT", 0, (const uint8_t *)"p\n", 2, 0);
 fat_file(&f, sub, "BADSUM~1TXT", "badsum.txt", (const uint8_t *)"b\n", 2, 0);
 fat_file(&f, sub, "ORPHAN~1TXT", "orphan.txt", (const uint8_t *)"o\n", 2, 0);
 fat_file(&f, sub, "NONASC~1TXT", "nonascii.txt", (const uint8_t *)"n\n", 2, 0);
 fat_file(&f, sub, "GHOST~1 TXT", "ghost.txt", (const uint8_t *)"g\n", 2, 0);
 fat_file(&f, sub, "GHOST~1 TXT", 0, (const uint8_t *)"h\n", 2, 0);
 open_vol(&m, &v, &d);
 /* break the checksum of badsum.txt's long name; orphan the long name of orphan.txt (its short entry
  * deleted, a plain one after it); make one character of nonascii.txt's long name non-ASCII; delete
  * ghost.txt's short entry (0xE5): the live short entry after it carries the same 8.3 name, so its
  * checksum matches the orphaned long name, which the deleted entry must have reset */
 s = img_sec(&m, fat_clba(&f, sub));
 for (int i = 0, ghost = 0; i < 16; i++) {
  uint8_t *x = s + i * 32;
  if ((x[11] & 0x3F) == 0x0F && x[13] == lfn_checksum((const uint8_t *)"BADSUM~1TXT")) x[13] ^= 1;
  if (!memcmp(x, "ORPHAN~1TXT", 11)) { memcpy(x, "LATER   TXT", 11); }   /* a short name the long one does not sum to */
  if ((x[11] & 0x3F) == 0x0F && x[13] == lfn_checksum((const uint8_t *)"NONASC~1TXT") && (x[0] & 0x1F) == 1) { x[1] = 0xE9; x[2] = 0; }
  if ((x[11] & 0x3F) != 0x0F && !memcmp(x, "GHOST~1 TXT", 11) && !ghost++) x[0] = 0xE5;
 }
 memset(&sn, 0, sizeof sn);
 CHECK(ub_vol_walk_path(&v, "sub", note, &sn) == 0 && sn.n == 6);
 CHECK(!strcmp(sn.lfn[0], "ub820_menu.cfg") && !strcmp(sn.sfn[0], "UB820_~1.CFG"));      /* a valid long name */
 CHECK(!sn.lfn[1][0] && !strcmp(sn.sfn[1], "PLAIN.TXT"));                                   /* none */
 CHECK(!sn.lfn[2][0] && !strcmp(sn.sfn[2], "BADSUM~1.TXT"));                                /* bad checksum: 8.3 */
 CHECK(!sn.lfn[3][0] && !strcmp(sn.sfn[3], "LATER.TXT"));                                   /* orphan: 8.3 */
 CHECK(sn.lfn[4][0] == 0x01 && !strcmp(sn.lfn[4] + 1, "onascii.txt"));                    /* non-ASCII as 0x01 */
 CHECK(!sn.lfn[5][0] && !strcmp(sn.sfn[5], "GHOST~1.TXT"));                                 /* after a deleted entry: 8.3 */
 memset(&sn, 0, sizeof sn);
 CHECK(ub_vol_walk_path(&v, "", note, &sn) == 0 && sn.n == 1 && sn.dir[0]);                /* the root */
 memset(&sn, 0, sizeof sn);
 CHECK(ub_vol_walk_path(&v, "nosuch", note, &sn) == 0 && sn.n == 0);                       /* missing: complete, empty */
 CHECK(ub_vol_walk_path(&v, "sub/plain.txt", note, &sn) == -2);                             /* a file */
 /* a second directory cluster after the end-of-directory mark: still followed and mirrored */
 second = fat_alloc(&f); fat_set(&f, sub, second);
 CHECK(ub_vol_lookup_path(&v, "sub/absent.cfg", &e) == 1);
 memset(&sn, 0, sizeof sn);
 CHECK(ub_vol_walk_path(&v, "sub", note, &sn) == 0);
 fat_set2(&f, second, 0x0FFFFFF8u);                               /* FAT2 differs on the cluster after the mark */
 CHECK(ub_vol_lookup_path(&v, "sub/absent.cfg", &e) == -1 && v.err == UB_VOL_E_MIRROR);
 CHECK(ub_vol_walk_path(&v, "sub", note, &sn) == -1 && v.err == UB_VOL_E_MIRROR);
 CHECK(ub_vol_lookup_path(&v, "sub/plain.txt", &e) == 0);         /* a match returns at once, as DFAT stops there */
 fat_set2(&f, second, 0x0FFFFFFFu);
 fat_set(&f, second, sub);                                        /* a loop back to the first cluster */
 CHECK(ub_vol_walk_path(&v, "sub", note, &sn) == -1 && v.err == UB_VOL_E_STRUCT);
 CHECK(ub_vol_lookup_path(&v, "sub/absent.cfg", &e) == -1);
 fat_set(&f, second, 0x0FFFFFFF);
 fat_set2(&f, sub, sub);                                          /* FAT2 differs on the first cluster: before its entries */
 CHECK(ub_vol_lookup_path(&v, "sub/ub820_menu.cfg", &e) == -1 && v.err == UB_VOL_E_MIRROR);
 img_free(&m);
 /* 65,536 entries: 4096 full clusters are complete, one more is the cap */
 {
  uint32_t d0, prev;
  struct ub_vol_entry dir;
  img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
  d0 = prev = fat_alloc(&f);
  for (int i = 0; i < 4096; i++) {
   uint8_t *x;
   if (i) { uint32_t cl = fat_alloc(&f); fat_set(&f, prev, cl); prev = cl; }
   x = img_sec(&m, fat_clba(&f, prev));
   for (int k = 0; k < 16; k++) { memcpy(x + k * 32, "FILLER  TXT", 11); x[k * 32 + 11] = 0x20; }
  }
  open_vol(&m, &v, &d);
  dir.first = d0; dir.size = 0; dir.dir = 1;
  memset(&sn, 0, sizeof sn);
  CHECK(v.fs->walk(&v, &dir, note, &sn) == 0 && sn.n == 65536);
  { uint32_t cl = fat_alloc(&f); fat_set(&f, prev, cl); img_sec(&m, fat_clba(&f, cl))[0] = 'X'; }
  memset(&sn, 0, sizeof sn);
  CHECK(v.fs->walk(&v, &dir, note, &sn) == -1 && v.err == UB_VOL_E_CAP);
  CHECK(v.fs->lookup(&v, &dir, "nothere", 7, &e) == -1 && v.err == UB_VOL_E_CAP);
  img_free(&m);
 }
}
/* V4: the per-walk FAT cache never survives a walk: a FAT changed between two reads is seen */
static void v4_cache(void) {
 struct img m;
 struct fat f;
 struct ub_vol v;
 struct ub_vol_dev d;
 struct ub_vol_entry e;
 static uint8_t data[1500], out[2048];
 uint32_t got, c;
 img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
 c = f.next; fat_file(&f, f.root, "THREE   BIN", 0, data, sizeof data, 0);
 open_vol(&m, &v, &d);
 CHECK(ub_vol_lookup_path(&v, "three.bin", &e) == 0 && v.fs->read(&v, &e, out, sizeof out, &got) == 0);
 { uint32_t x = fat_alloc(&f); fat_set(&f, c + 2, x); }          /* same FAT sector, now one cluster too many */
 CHECK(v.fs->read(&v, &e, out, sizeof out, &got) == -1);
 fat_set(&f, c + 2, 0x0FFFFFFF);
 CHECK(v.fs->read(&v, &e, out, sizeof out, &got) == 0);
 fat_set(&f, c, 0x0FFFFFFF);                                      /* between a lookup and a read */
 CHECK(ub_vol_lookup_path(&v, "three.bin", &e) == 0 && v.fs->read(&v, &e, out, sizeof out, &got) == -1);
 img_free(&m);
}
int main(void) {
 one_volume_layouts();
 not_verifiable();
 walk_and_read();
 malformed_entries();
 incomplete_structures();
 r8_volume();
 r3_volume();
 v1_mirroring();
 v2_reads();
 v3_walks();
 v4_cache();
 printf("store_volume_test %s (%d failures): MBR slots, EBR, GPT good/bad/>=2^32, partitionless, two volumes, small, unformatted, FAT16, FAT32 walk and reads, chain loops, LFN order, cluster range, incomplete structures, extents, R-8 (zero extent, EBR containment, GPT single read, long cycles, cluster 0), sticky errors, clipped extent, repeated cluster, V1-V4 (mirroring, per-cluster end of chain, whole-chain walks, display names, 65536 entries, per-walk cache)\n",
        failures ? "FAILED" : "passed", failures);
 return failures != 0;
}
