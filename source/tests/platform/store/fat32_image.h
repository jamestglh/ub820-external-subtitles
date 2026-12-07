/* Test helper: builds sparse disk images (MBR, EBR, GPT, partitionless) holding FAT32 volumes with
 * directories, long and 8.3 names and fragmented files, deterministically and without mkfs.
 * Header-only; host tests include it once. */
#ifndef UB_TEST_FAT32_IMAGE_H
#define UB_TEST_FAT32_IMAGE_H
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "platform/store/volume.h"

struct img { uint64_t sectors; struct img_sec { uint64_t lba; uint8_t d[512]; } *s; unsigned n, cap; int fail_lba_set; uint64_t fail_lba; };
static void img_init(struct img *m, uint64_t sectors) { memset(m, 0, sizeof *m); m->sectors = sectors; }
static void img_free(struct img *m) { free(m->s); memset(m, 0, sizeof *m); }
static uint8_t *img_get(struct img *m, uint64_t lba) {
 for (unsigned i = 0; i < m->n; i++) if (m->s[i].lba == lba) return m->s[i].d;
 return 0;
}
static uint8_t *img_sec(struct img *m, uint64_t lba) {
 uint8_t *p = img_get(m, lba);
 if (p) return p;
 if (m->n == m->cap) { m->cap = m->cap ? m->cap * 2 : 256; m->s = realloc(m->s, m->cap * sizeof *m->s); }
 m->s[m->n].lba = lba; memset(m->s[m->n].d, 0, 512);
 return m->s[m->n++].d;
}
static int img_read(void *ctx, uint64_t lba, uint32_t count, uint8_t *buf) {
 struct img *m = ctx;
 for (uint32_t k = 0; k < count; k++) {
  uint8_t *p;
  if (lba + k >= m->sectors || (m->fail_lba_set && lba + k == m->fail_lba)) return -1;
  p = img_get(m, lba + k);
  if (p) memcpy(buf + k * 512u, p, 512); else memset(buf + k * 512u, 0, 512);
 }
 return 0;
}
static struct ub_vol_dev img_dev(struct img *m) { struct ub_vol_dev d = {img_read, m, m->sectors}; return d; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
/* Writes the image as a sparse file (only stored sectors are written). 0 ok. */
static int img_save(const struct img *m, const char *path) {
 int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
 if (fd < 0 || ftruncate(fd, (off_t)(m->sectors * 512u))) return -1;
 for (unsigned i = 0; i < m->n; i++) if (pwrite(fd, m->s[i].d, 512, (off_t)(m->s[i].lba * 512u)) != 512) { close(fd); return -1; }
 return close(fd);
}

/* ---- partition tables ------------------------------------------------------------------------ */
static void img_mbr(struct img *m, int slot, uint8_t type, uint32_t start, uint32_t count) {
 uint8_t *s = img_sec(m, 0), *e = s + 446 + slot * 16;
 e[4] = type; put32(e + 8, start); put32(e + 12, count);
 s[510] = 0x55; s[511] = 0xAA;
}
/* An EBR at `at` (absolute) with one logical partition at at+rel and, if next, the next EBR at ext+next. */
static void img_ebr(struct img *m, uint64_t at, uint8_t type, uint32_t rel, uint32_t count, uint32_t next) {
 uint8_t *s = img_sec(m, at);
 s[446 + 4] = type; put32(s + 446 + 8, rel); put32(s + 446 + 12, count);
 if (next) { s[462 + 4] = 0x05; put32(s + 462 + 8, next); put32(s + 462 + 12, 1); }
 s[510] = 0x55; s[511] = 0xAA;
}
/* Protective MBR + GPT with `n` partitions starting at starts[] (entry CRC and header CRC set;
 * corrupt = 1 breaks the header CRC). */
static void img_gpt(struct img *m, unsigned n, const uint64_t *starts, int corrupt) {
 uint8_t *h, ents[128 * 4];
 memset(ents, 0, sizeof ents);
 img_mbr(m, 0, 0xEE, 1, 0xFFFFFFFFu);
 for (unsigned i = 0; i < n; i++) {
  uint8_t *e = ents + i * 128;
  for (int k = 0; k < 16; k++) e[k] = (uint8_t)(0xA0 + k);          /* a type GUID */
  put64(e + 32, starts[i]); put64(e + 40, m->sectors - 1);              /* to the disk's end */
 }
 memcpy(img_sec(m, 2), ents, 512);
 h = img_sec(m, 1);
 memcpy(h, "EFI PART", 8); put32(h + 8, 0x00010000); put32(h + 12, 92);
 put64(h + 72, 2); put32(h + 80, 4); put32(h + 84, 128); put32(h + 88, ub_vol_crc32(ents, 512, 0));
 put32(h + 16, 0); put32(h + 16, ub_vol_crc32(h, 92, 0) ^ (corrupt ? 1u : 0u));
}

/* ---- FAT32 ------------------------------------------------------------------------------------ */
struct fat { struct img *m; uint64_t lba; uint32_t spc, rsv, fatsz, data, root, clusters, next, nfat; };
static void fat_set(struct fat *f, uint32_t c, uint32_t v) {
 for (uint32_t copy = 0; copy < f->nfat; copy++) {
  uint8_t *s = img_sec(f->m, f->lba + f->rsv + copy * f->fatsz + (c >> 7));
  put32(s + ((c & 127u) << 2), v);
 }
}
static void fat_set2(struct fat *f, uint32_t c, uint32_t v) {
 uint8_t *s = img_sec(f->m, f->lba + f->rsv + f->fatsz + (c >> 7));
 put32(s + ((c & 127u) << 2), v);
}
static uint64_t fat_clba(const struct fat *f, uint32_t c) { return f->lba + f->data + (uint64_t)(c - 2) * f->spc; }
static uint32_t fat_alloc(struct fat *f) { uint32_t c = f->next++; fat_set(f, c, 0x0FFFFFFF); return c; }
static uint32_t fat_get(struct fat *f, uint32_t c) {     /* FAT1's entry of c */
 const uint8_t *s = img_get(f->m, f->lba + f->rsv + (c >> 7)), *e;
 if (!s) return 0;
 e = s + ((c & 127u) << 2);
 return ((uint32_t)e[0] | ((uint32_t)e[1] << 8) | ((uint32_t)e[2] << 16) | ((uint32_t)e[3] << 24)) & 0x0FFFFFFFu;
}
/* total sectors of the volume, sectors per cluster (1, 2, ...), 1 or 2 FATs (mirrored: ExtFlags 0). */
static void fat_mkfs_n(struct fat *f, struct img *m, uint64_t lba, uint32_t total, uint32_t spc, const char label[11], uint32_t nfat) {
 uint8_t *bs;
 memset(f, 0, sizeof *f);
 f->m = m; f->lba = lba; f->spc = spc; f->rsv = 32; f->nfat = nfat;
 f->fatsz = ((total / spc) * 4u + 511u) / 512u + 1u;
 f->data = f->rsv + nfat * f->fatsz;
 f->clusters = (total - f->data) / spc;
 f->root = 2; f->next = 2;
 bs = img_sec(m, lba);
 bs[0] = 0xEB; bs[1] = 0x58; bs[2] = 0x90; memcpy(bs + 3, "MSWIN4.1", 8);
 put16(bs + 11, 512); bs[13] = (uint8_t)spc; put16(bs + 14, f->rsv); bs[16] = (uint8_t)nfat;
 bs[21] = 0xF8; put32(bs + 32, total); put32(bs + 36, f->fatsz); put32(bs + 44, f->root);
 bs[66] = 0x29; put32(bs + 67, 0x12345678u ^ (uint32_t)lba); memcpy(bs + 71, label, 11); memcpy(bs + 82, "FAT32   ", 8);
 bs[510] = 0x55; bs[511] = 0xAA;
 fat_set(f, 0, 0x0FFFFFF8); fat_set(f, 1, 0x0FFFFFFF);
 fat_alloc(f);                                                            /* the root cluster */
}
static void fat_mkfs(struct fat *f, struct img *m, uint64_t lba, uint32_t total, uint32_t spc, const char label[11]) {
 fat_mkfs_n(f, m, lba, total, spc, label, 2);
}
static uint8_t lfn_checksum(const uint8_t *n11) { uint8_t s = 0; for (int i = 0; i < 11; i++) s = (uint8_t)(((s & 1u) << 7) + (s >> 1) + n11[i]); return s; }
/* Appends one directory entry (with LFN parts when lfn != 0) at the end of the directory starting at
 * cluster `dir` (its first 0x00 slot), across sectors and clusters as FAT does; a full directory grows
 * by one cluster. Nothing used ever follows a 0x00 slot. */
static uint8_t *fat_slot(struct fat *f, uint32_t dir, unsigned k) {   /* slot k of the directory, growing it */
 uint32_t cl = dir, per = f->spc * 16u;
 while (k >= per) {
  uint32_t next = fat_get(f, cl);
  if (next < 2 || next >= 0x0FFFFFF8u) { next = fat_alloc(f); fat_set(f, cl, next); }
  cl = next; k -= per;
 }
 return img_sec(f->m, fat_clba(f, cl) + k / 16u) + (k % 16u) * 32u;
}
static void fat_entry(struct fat *f, uint32_t dir, const char *n11, const char *lfn, uint8_t attr, uint32_t first, uint32_t size) {
 unsigned nl = lfn ? (unsigned)strlen(lfn) : 0, parts = nl ? (nl + 12) / 13 : 0, k = 0;
 uint8_t *at;
 while (fat_slot(f, dir, k)[0] && k < 65536u) k++;
 if (k >= 65536u) { fprintf(stderr, "fat_entry: directory full\n"); exit(2); }
 for (unsigned p = parts; p >= 1; p--) {                                 /* LFN parts, last first */
  static const uint8_t pos[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
  at = fat_slot(f, dir, k++);
  memset(at, 0, 32);
  at[0] = (uint8_t)(p | (p == parts ? 0x40 : 0)); at[11] = 0x0F; at[13] = lfn_checksum((const uint8_t *)n11);
  for (unsigned q = 0; q < 13; q++) {
   unsigned ci = (p - 1) * 13 + q;
   uint32_t ch = ci < nl ? (uint8_t)lfn[ci] : ci == nl ? 0 : 0xFFFF;
   put16(at + pos[q], ch);
  }
 }
 at = fat_slot(f, dir, k);
 memset(at, 0, 32);
 memcpy(at, n11, 11); at[11] = attr; put16(at + 20, first >> 16); put16(at + 26, first & 0xFFFF); put32(at + 28, size);
}
static uint32_t fat_mkdir(struct fat *f, uint32_t parent, const char *n11, const char *lfn) {
 uint32_t c = fat_alloc(f);
 fat_entry(f, parent, n11, lfn, 0x10, c, 0);
 fat_entry(f, c, ".          ", 0, 0x10, c, 0);
 fat_entry(f, c, "..         ", 0, 0x10, parent == f->root ? 0 : parent, 0);
 return c;
}
/* A file; fragment = 1 leaves a free cluster between its clusters (a chain that jumps). */
static void fat_file(struct fat *f, uint32_t dir, const char *n11, const char *lfn, const uint8_t *data, uint32_t n, int fragment) {
 uint32_t csize = f->spc * 512u, first = 0, prev = 0;
 for (uint32_t off = 0; off < n || (!n && !first && 0); off += csize) {
  uint32_t c = fat_alloc(f), take = n - off < csize ? n - off : csize;
  if (fragment) f->next++;
  if (prev) fat_set(f, prev, c); else first = c;
  prev = c;
  for (uint32_t k = 0; k < take; k += 512) memcpy(img_sec(f->m, fat_clba(f, c) + k / 512), data + off + k, take - k < 512 ? take - k : 512);
 }
 fat_entry(f, dir, n11, lfn, 0x20, first, n);
}
#endif
