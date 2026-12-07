/* Raw volume locator and the one file-system interface; see volume.h. */
#include "platform/store/volume.h"

static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return get16(p) | (get16(p + 2) << 16); }
static uint64_t get64(const uint8_t *p) { return (uint64_t)get32(p) | ((uint64_t)get32(p + 4) << 32); }
static char fold(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

uint32_t ub_vol_crc32(const uint8_t *p, size_t n, uint32_t crc) {
 crc = ~crc;
 for (size_t i = 0; i < n; i++) {
  crc ^= p[i];
  for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
 }
 return ~crc;
}

/* ---- FAT32 (the one implementation) -------------------------------------- */
static int log2_exact(uint32_t v, uint32_t *shift) {
 uint32_t s = 0;
 if (!v || (v & (v - 1u))) return -1;
 while ((1u << s) != v) s++;
 *shift = s;
 return 0;
}
/* A FAT32 boot sector by the BPB rules of the FAT specification (512-byte sectors only). Two FATs must be
 * mirrored (BPB_ExtFlags bit 7 clear: every write goes to both, so both can be compared); one FAT must be
 * the active one (ExtFlags bits 0-3 zero). Anything else is "not FAT32 here". */
static int fat32_geometry(const uint8_t *bs, uint32_t *spc_shift, uint32_t *fat_lba, uint32_t *data_lba,
                          uint32_t *root, uint32_t *clusters, uint32_t *total, uint8_t *nfat_out, uint32_t *fat_sz) {
 uint32_t bps = get16(bs + 11), spc = bs[13], rsv = get16(bs + 14), nfat = bs[16], rootent = get16(bs + 17);
 uint32_t tot16 = get16(bs + 19), fat16 = get16(bs + 22), tot32 = get32(bs + 32), fat32 = get32(bs + 36);
 uint32_t ext = get16(bs + 40), rootc = get32(bs + 44), shift, count;
 uint64_t data;
 if (bs[510] != 0x55 || bs[511] != 0xAA || (bs[0] != 0xEB && bs[0] != 0xE9)) return -1;
 if (bps != 512 || log2_exact(spc, &shift) || shift > 7 || !rsv || !nfat || nfat > 2) return -1;
 if (nfat == 2 ? (ext & 0x80u) : (ext & 0x0Fu)) return -1;                /* not mirrored: unverifiable */
 if (rootent || tot16 || fat16 || !fat32 || !tot32 || rootc < 2) return -1;
 data = (uint64_t)rsv + (uint64_t)nfat * fat32;                            /* wide: no wrap */
 if (data >= tot32) return -1;
 count = (uint32_t)((tot32 - data) >> shift);
 if (count < 65525u || count > 0x0FFFFFF5u || rootc >= count + 2u) return -1;
 if ((uint64_t)(count + 2u) * 4u > (uint64_t)fat32 * 512u) return -1;   /* the FAT must hold every cluster */
 *spc_shift = shift; *fat_lba = rsv; *data_lba = (uint32_t)data; *root = rootc; *clusters = count; *total = tot32;
 *nfat_out = (uint8_t)nfat; *fat_sz = fat32;
 return 0;
}
static int fat32_probe(const uint8_t bs[UB_VOL_SECTOR], uint64_t *sectors) {
 uint32_t a, b, c, d, e, total, f;
 uint8_t n;
 if (fat32_geometry(bs, &a, &b, &c, &d, &e, &total, &n, &f)) return 0;
 *sectors = total;
 return 1;
}
static int fat32_open(struct ub_vol *v, const uint8_t bs[UB_VOL_SECTOR]) {
 uint32_t total;
 if (fat32_geometry(bs, &v->spc_shift, &v->fat_lba, &v->data_lba, &v->root, &v->clusters, &total, &v->nfat, &v->fat_sz))
  return -1;
 v->fat_lba_cached[0] = v->fat_lba_cached[1] = ~0ull;
 return v->lba + total > v->dev->sectors ? -1 : 0;                          /* the volume fits the disk */
}
static int fat32_root(struct ub_vol *v, struct ub_vol_entry *out) {
 out->first = v->root; out->size = 0; out->dir = 1; out->reserved[0] = out->reserved[1] = out->reserved[2] = 0;
 return 0;
}
/* Records why an operation failed (the first reason counts) and fails. */
static int fail(struct ub_vol *v, uint8_t why) { if (!v->err) v->err = why; return -1; }
static int rd(struct ub_vol *v, uint64_t rel) {
 return v->dev->read(v->dev->ctx, v->lba + rel, 1, v->sector) ? fail(v, UB_VOL_E_IO) : 0;
}
/* One FAT sector of copy k (0 FAT1, 1 FAT2) through the per-walk cache. */
static int fat_rd(struct ub_vol *v, unsigned k, uint64_t rel) {
 if (v->fat_lba_cached[k] == rel) return 0;
 v->fat_lba_cached[k] = ~0ull;
 if (v->dev->read(v->dev->ctx, v->lba + rel, 1, v->fat_sector[k])) return fail(v, UB_VOL_E_IO);
 v->fat_lba_cached[k] = rel;
 return 0;
}
/* The FAT entry of c, from FAT1 and (two FATs) FAT2, which must agree: 0 next cluster in *next (0 = end
 * of chain), -1 error (out of range, a free or bad link, the copies differ, a read error). */
static int fat32_next(struct ub_vol *v, uint32_t c, uint32_t *next) {
 uint32_t e;
 if (c < 2 || c >= v->clusters + 2u) return fail(v, UB_VOL_E_STRUCT);
 if (fat_rd(v, 0, (uint64_t)v->fat_lba + (c >> 7))) return -1;
 e = get32(v->fat_sector[0] + ((c & 127u) << 2)) & 0x0FFFFFFFu;
 if (v->nfat == 2) {
  if (fat_rd(v, 1, (uint64_t)v->fat_lba + v->fat_sz + (c >> 7))) return -1;
  if ((get32(v->fat_sector[1] + ((c & 127u) << 2)) & 0x0FFFFFFFu) != e) return fail(v, UB_VOL_E_MIRROR);
 }
 if (e >= 0x0FFFFFF8u) { *next = 0; return 0; }
 if (e < 2 || e >= v->clusters + 2u) return fail(v, UB_VOL_E_STRUCT);
 *next = e;
 return 0;
}
static uint64_t cluster_lba(const struct ub_vol *v, uint32_t c) {
 return (uint64_t)v->data_lba + ((uint64_t)(c - 2u) << v->spc_shift);
}
static int cluster_ok(const struct ub_vol *v, uint32_t c) { return c >= 2 && c < v->clusters + 2u; }
/* A chain walk: every cluster in range and none twice among those the walk consumed, decided before
 * the cluster is read (an exact visited set, so a loop is refused at its first repeat, never after
 * bytes or entries came from it). The walks are bounded: a read (<= 1 MiB) and a directory scan
 * (<= 65536 entries) consume at most WALK_MAX clusters; one more is an error. 0 ok, -1 not. */
#define WALK_MAX 4096u
#define WALK_SLOTS 8192u                                  /* open addressing, load <= 1/2 */
struct walk { uint32_t n, slot[WALK_SLOTS]; };
static struct walk walk_set;                              /* one walk at a time (the tool is single-threaded) */
/* Every lookup, read and walk starts here: an empty visited set, an empty FAT cache, no failure. */
static struct walk *walk_init(struct ub_vol *v) {
 walk_set.n = 0;
 for (unsigned i = 0; i < WALK_SLOTS; i++) walk_set.slot[i] = 0;    /* 0 is never a valid cluster */
 v->fat_lba_cached[0] = v->fat_lba_cached[1] = ~0ull;
 v->err = UB_VOL_E_NONE;
 return &walk_set;
}
static int walk_step(struct ub_vol *v, struct walk *w, uint32_t c) {
 uint32_t i;
 if (!cluster_ok(v, c)) return fail(v, UB_VOL_E_STRUCT);
 if (++w->n > WALK_MAX) return fail(v, UB_VOL_E_CAP);
 for (i = (c * 2654435761u) & (WALK_SLOTS - 1u); w->slot[i]; i = (i + 1u) & (WALK_SLOTS - 1u))
  if (w->slot[i] == c) return fail(v, UB_VOL_E_STRUCT);   /* consumed before: a loop */
 w->slot[i] = c;
 return 0;
}
/* The 8.3 name "NAME.EXT" of a directory entry, folded to upper case. */
static size_t short_name(const uint8_t *e, char out[13]) {
 size_t n = 0, i, k;
 for (k = 8; k && e[k - 1] == ' '; k--) {}
 for (i = 0; i < k; i++) out[n++] = fold((char)(i == 0 && e[0] == 0x05 ? 0xE5 : e[i]));
 for (k = 11; k > 8 && e[k - 1] == ' '; k--) {}
 if (k > 8) { out[n++] = '.'; for (i = 8; i < k; i++) out[n++] = fold((char)e[i]); }
 out[n] = 0;
 return n;
}
static uint8_t lfn_sum(const uint8_t *e) {
 uint8_t s = 0;
 for (int i = 0; i < 11; i++) s = (uint8_t)(((s & 1u) << 7) + (s >> 1) + e[i]);
 return s;
}
static int same_folded(const char *a, size_t na, const char *b, size_t nb) {
 if (na != nb) return 0;
 for (size_t i = 0; i < na; i++) if (fold(a[i]) != fold(b[i])) return 0;
 return 1;
}
/* One directory entry as a scan reports it: the raw 32 bytes, the valid long name (lfn_len 0 if none)
 * and the 8.3 name. Returns 0 to go on, 1 to stop (found), -1 an error. */
typedef int (*dir_visit)(struct ub_vol *v, void *ctx, const uint8_t *e, const char *lfn, size_t lfn_len,
                         const char *sfn, size_t sfn_len);
/* The one FAT32 directory scan (lookup and walk): every cluster's FAT entry is read (both copies)
 * before its sectors are scanned; entries up to the 0x00 mark; after the mark, or at a match, the
 * scan stops reading entries, and after the mark the rest of the chain is still followed and checked
 * (a match returns at once, as DFAT stops there too). 1 stopped by visit, 0 complete, -1 error. */
static int fat32_scan(struct ub_vol *v, const struct ub_vol_entry *dir, dir_visit visit, void *ctx) {
 static const uint8_t lfn_at[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
 char lfn[256], sn[13];
 uint32_t c = dir->first, next = 0, entries = 0;
 int lfn_ok = 0, rc;
 uint8_t lfn_ck = 0;
 unsigned lfn_next = 0;                                       /* the ordinal the next long-name part must carry */
 size_t lfn_len = 0;
 struct walk *w = walk_init(v);
 if (!dir->dir) return fail(v, UB_VOL_E_STRUCT);
 while (c) {
  if (walk_step(v, w, c)) return -1;                         /* out of range, or a loop in the chain */
  if (fat32_next(v, c, &next)) return -1;                    /* the link, mirrored, before the sectors */
  for (uint32_t s = 0; s < (1u << v->spc_shift); s++) {
   if (rd(v, cluster_lba(v, c) + s)) return -1;
   for (uint32_t i = 0; i < UB_VOL_SECTOR; i += 32) {
    const uint8_t *e = v->sector + i;
    if (++entries > 65536u) return fail(v, UB_VOL_E_CAP);
    if (e[0] == 0x00) goto end;                               /* end of directory */
    if (e[0] == 0xE5) { lfn_ok = 0; continue; }
    if ((e[11] & 0x3F) == 0x0F) {                              /* a long-name part */
     unsigned ord = e[0] & 0x1Fu;
     if (!ord || ord > 20 || (e[0] & 0x20)) { lfn_ok = 0; continue; }
     if (e[0] & 0x40) { lfn_ok = 1; lfn_ck = e[13]; lfn_len = 0; lfn_next = ord; for (size_t z = 0; z < sizeof lfn; z++) lfn[z] = 0; }
     if (!lfn_ok || e[13] != lfn_ck || ord != lfn_next) { lfn_ok = 0; continue; }   /* N, N-1, ..., 1 in order */
     lfn_next--;
     for (unsigned k = 0; k < 13; k++) {
      uint32_t ch = get16(e + lfn_at[k]), at = (ord - 1u) * 13u + k;
      if (ch == 0x0000 || ch == 0xFFFF) continue;
      if (at >= 255) { lfn_ok = 0; break; }
      lfn[at] = ch < 0x80 ? (char)ch : (char)0x01;           /* non-ASCII never matches an ASCII name */
      if (at + 1u > lfn_len) lfn_len = at + 1u;
     }
     continue;
    }
    if (e[11] & 0x08) { lfn_ok = 0; continue; }               /* volume label */
    {
     size_t n = short_name(e, sn);
     int valid = lfn_ok && !lfn_next && lfn_ck == lfn_sum(e);
     lfn_ok = 0;
     rc = visit(v, ctx, e, lfn, valid ? lfn_len : 0, sn, n);
     if (rc) return rc;
    }
   }
  }
  c = next;
 }
 return 0;
end:
 while (next) {                                               /* the rest of the chain, still checked */
  if (walk_step(v, w, next)) return -1;
  c = next;
  if (fat32_next(v, c, &next)) return -1;
 }
 return 0;
}
/* An entry's cluster, size and kind; a folder with cluster 0 is the root only as "..". 0 / -1. */
static int entry_of(struct ub_vol *v, const uint8_t *e, struct ub_vol_entry *out) {
 out->first = (get16(e + 20) << 16) | get16(e + 26);
 out->size = get32(e + 28);
 out->dir = (e[11] & 0x10) ? 1 : 0;
 out->reserved[0] = out->reserved[1] = out->reserved[2] = 0;
 if (out->dir && out->first < 2) {                            /* only ".." of a top folder names the root so */
  if (e[0] != '.' || e[1] != '.' || e[2] != ' ') return fail(v, UB_VOL_E_STRUCT);
  out->first = v->root;
 }
 return 0;
}
struct lookup_ctx { const char *name; size_t len; struct ub_vol_entry *out; };
static int lookup_visit(struct ub_vol *v, void *ctx, const uint8_t *e, const char *lfn, size_t lfn_len,
                        const char *sfn, size_t sfn_len) {
 struct lookup_ctx *l = ctx;
 if (!same_folded(sfn, sfn_len, l->name, l->len) && !(lfn_len && same_folded(lfn, lfn_len, l->name, l->len))) return 0;
 if (entry_of(v, e, l->out)) return -1;
 if ((l->out->dir || l->out->size) && !cluster_ok(v, l->out->first)) return fail(v, UB_VOL_E_STRUCT);   /* before any read */
 return 1;
}
static int fat32_lookup(struct ub_vol *v, const struct ub_vol_entry *dir, const char *name, size_t len,
                        struct ub_vol_entry *out) {
 struct lookup_ctx l = {name, len, out};
 int rc;
 v->err = UB_VOL_E_NONE;
 if (!dir->dir || len == 0 || len > 255) return fail(v, UB_VOL_E_STRUCT);
 rc = fat32_scan(v, dir, lookup_visit, &l);
 return rc < 0 ? -1 : rc == 1 ? 0 : 1;
}
struct walk_ctx { ub_vol_walk_cb cb; void *ctx; };
static int walk_visit(struct ub_vol *v, void *ctx, const uint8_t *e, const char *lfn, size_t lfn_len,
                      const char *sfn, size_t sfn_len) {
 struct walk_ctx *w = ctx;
 struct ub_vol_entry en;
 size_t k;
 (void)v;
 if (sfn_len <= 2 && sfn[0] == '.' && (sfn_len == 1 || sfn[1] == '.')) return 0;   /* "." and ".." */
 for (k = 0; k < lfn_len && lfn[k]; k++) {}                   /* as a listing shows it: up to a NUL */
 en.first = (get16(e + 20) << 16) | get16(e + 26);
 en.size = get32(e + 28);
 en.dir = (e[11] & 0x10) ? 1 : 0;
 en.reserved[0] = en.reserved[1] = en.reserved[2] = 0;
 return w->cb(w->ctx, k ? lfn : "", k, sfn, sfn_len, &en) ? fail(v, UB_VOL_E_STRUCT) : 0;
}
static int fat32_walk(struct ub_vol *v, const struct ub_vol_entry *dir, ub_vol_walk_cb cb, void *ctx) {
 struct walk_ctx w = {cb, ctx};
 v->err = UB_VOL_E_NONE;
 return fat32_scan(v, dir, walk_visit, &w) ? -1 : 0;
}
/* Reads a file from its start: N = the clusters its size needs; the i-th consumed cluster's FAT entry
 * (both copies) must be a valid link for i < N and end-of-chain for i == N, also when only a prefix is
 * wanted (a prefix ending inside the last cluster still checks its end-of-chain). Size 0: no cluster,
 * or one whose entry is end-of-chain. */
static int fat32_read(struct ub_vol *v, const struct ub_vol_entry *f, uint8_t *buf, uint32_t cap, uint32_t *got) {
 uint32_t c = f->first, next = 0, want = f->size < cap ? f->size : cap, shift = 9u + v->spc_shift;
 uint64_t need = ((uint64_t)f->size + (1ull << shift) - 1u) >> shift, i = 0;
 struct walk *w = walk_init(v);
 *got = 0;
 if (f->dir) return fail(v, UB_VOL_E_STRUCT);
 if (!f->size) {
  if (!c) return 0;
  if (fat32_next(v, c, &next)) return -1;
  return next ? fail(v, UB_VOL_E_STRUCT) : 0;                  /* an empty file owns one cluster at most */
 }
 while (*got < want) {
  if (walk_step(v, w, c)) return -1;                         /* out of range (0 included), or a loop */
  i++;
  for (uint32_t s = 0; s < (1u << v->spc_shift) && *got < want; s++) {
   uint32_t take = want - *got < UB_VOL_SECTOR ? want - *got : UB_VOL_SECTOR;
   if (rd(v, cluster_lba(v, c) + s)) return -1;
   for (uint32_t k = 0; k < take; k++) buf[*got + k] = v->sector[k];
   *got += take;
  }
  if (fat32_next(v, c, &next)) return -1;                    /* every consumed cluster's link, the last one too */
  if (i < need ? !next : next != 0) return fail(v, UB_VOL_E_STRUCT);   /* shorter, or longer, than the size */
  c = next;
 }
 return 0;
}
static const struct ub_vol_fs fat32 = {UB_UFS_FS_FAT32, fat32_probe, fat32_open, fat32_root, fat32_lookup, fat32_read, fat32_walk};
const struct ub_vol_fs *const ub_vol_fs_table[] = {&fat32};
const unsigned ub_vol_fs_count = sizeof ub_vol_fs_table / sizeof ub_vol_fs_table[0];

/* ---- the locator ------------------------------------------------------------ */
/* A candidate volume at lba inside a partition of `extent` sectors (an empty partition holds none;
 * one starting at or above 2^32 is "not a volume here"; one reaching past the disk's
 * end is malformed evidence). */
static void consider(const struct ub_vol_dev *d, uint64_t lba, uint64_t extent, struct ub_vol_found *f, uint8_t *buf) {
 if (!extent || lba >= 0x100000000ull) return;
 if (lba >= d->sectors || extent > d->sectors - lba) { f->incomplete = 1; return; }   /* subtraction: no wrap */
 if (d->read(d->ctx, lba, 1, buf)) { f->io_error = 1; return; }          /* unknown, not absent */
 for (unsigned i = 0; i < ub_vol_fs_count; i++) {
  uint64_t size = 0;
  if (!ub_vol_fs_table[i]->probe(buf, &size)) continue;
  if (size > extent) continue;                                           /* larger than its partition or the disk */
  if (f->candidates < 255) f->candidates++;
  f->fs = ub_vol_fs_table[i]->id;
  f->lba = (uint32_t)lba;
  f->vbr_digest = ub_ufs_fnv1a(buf, UB_VOL_SECTOR);
  if (!f->vbr_digest) f->vbr_digest = 1;
  break;
 }
}
static int extended(unsigned t) { return t == 0x05 || t == 0x0F || t == 0x85; }
/* The GPT behind a protective MBR: a defect (signature, size, CRC) leaves the structure unread
 * (incomplete), a read error is io_error; neither is ever cleared by a later success. */
static uint8_t gpt_entries[128u * 128u];                   /* read once: the CRC covers the bytes parsed */
static void gpt(const struct ub_vol_dev *d, struct ub_vol_found *f, uint8_t *buf) {
 uint32_t hsize, hcrc, count, esize, ecrc, secs;
 uint64_t elba;
 uint8_t h[92];
 if (d->sectors < 2) { f->incomplete = 1; return; }
 if (d->read(d->ctx, 1, 1, buf)) { f->io_error = 1; return; }
 hsize = get32(buf + 12);
 if (buf[0] != 'E' || buf[1] != 'F' || buf[2] != 'I' || buf[3] != ' ' || buf[4] != 'P' || buf[5] != 'A' ||
     buf[6] != 'R' || buf[7] != 'T' || hsize < 92 || hsize > UB_VOL_SECTOR) { f->incomplete = 1; return; }
 hcrc = get32(buf + 16);
 buf[16] = buf[17] = buf[18] = buf[19] = 0;
 if (ub_vol_crc32(buf, hsize, 0) != hcrc) { f->incomplete = 1; return; }
 for (int i = 0; i < 92; i++) h[i] = buf[i];
 elba = get64(h + 72); count = get32(h + 80); esize = get32(h + 84); ecrc = get32(h + 88);
 if (esize != 128 || !count || count > 128) { f->incomplete = 1; return; }
 secs = (count * 128u + 511u) >> 9;
 if (elba < 2 || elba > d->sectors || secs > d->sectors - elba) { f->incomplete = 1; return; }  /* subtraction: no wrap */
 for (uint32_t s = 0; s < secs; s++) if (d->read(d->ctx, elba + s, 1, gpt_entries + s * 512u)) { f->io_error = 1; return; }
 if (ub_vol_crc32(gpt_entries, count * 128u, 0) != ecrc) { f->incomplete = 1; return; }
 for (uint32_t k = 0; k < count; k++) {
  const uint8_t *e = gpt_entries + k * 128u;
  uint64_t start, last;
  int used = 0;
  for (int z = 0; z < 16; z++) used |= e[z];
  if (!used) continue;
  start = get64(e + 32); last = get64(e + 40);
  if (last >= start) consider(d, start, last - start + 1u, f, buf);    /* a reversed entry holds nothing */
 }
}
int ub_vol_locate(const struct ub_vol_dev *d, struct ub_vol_found *f, uint8_t buf[UB_VOL_SECTOR]) {
 uint8_t mbr[64];
 f->fs = UB_UFS_FS_NONE; f->candidates = 0; f->incomplete = 0; f->io_error = 0; f->lba = 0; f->vbr_digest = 0;
 if (!d->sectors || d->read(d->ctx, 0, 1, buf)) return -1;
 for (unsigned i = 0; i < ub_vol_fs_count; i++) {
  uint64_t size;
  if (ub_vol_fs_table[i]->probe(buf, &size)) { consider(d, 0, d->sectors, f, buf); goto done; }   /* partitionless */
 }
 if (buf[510] != 0x55 || buf[511] != 0xAA) goto done;
 for (int i = 0; i < 64; i++) mbr[i] = buf[446 + i];
 for (int p = 0; p < 4; p++) {
  const uint8_t *e = mbr + p * 16;
  unsigned type = e[4];
  uint32_t start = get32(e + 8), count = get32(e + 12);
  if (!type || !start) continue;
  if (type == 0xEE) { gpt(d, f, buf); continue; }
  if (extended(type)) {
   /* the EBR chain, every EBR and logical volume inside the extended partition [start, end) */
   uint64_t at = start, end = (uint64_t)start + count;
   int hop;
   if (!count || start >= d->sectors || count > d->sectors - start) { f->incomplete = 1; continue; }   /* within the disk */
   for (hop = 0; hop < 16; hop++) {
    uint8_t ebr[32];
    uint64_t lstart, lcount;
    if (at >= end || at >= d->sectors) { f->incomplete = 1; break; }
    if (d->read(d->ctx, at, 1, buf)) { f->io_error = 1; break; }
    if (buf[510] != 0x55 || buf[511] != 0xAA) { f->incomplete = 1; break; }
    for (int i = 0; i < 32; i++) ebr[i] = buf[446 + i];
    lstart = at + get32(ebr + 8); lcount = get32(ebr + 12);
    if (ebr[4] && !extended(ebr[4]) && get32(ebr + 8)) {
     if (lstart >= end || lcount > end - lstart) { f->incomplete = 1; break; }   /* escapes its container */
     consider(d, lstart, lcount, f, buf);
    }
    if (!extended(ebr[16 + 4]) || !get32(ebr + 16 + 8)) break;          /* the chain's end */
    at = (uint64_t)start + get32(ebr + 16 + 8);
   }
   if (hop == 16) f->incomplete = 1;                                     /* more links than followed */
   continue;
  }
  consider(d, start, count, f, buf);
 }
done:
 if (f->candidates != 1 || f->incomplete || f->io_error) { f->fs = UB_UFS_FS_NONE; f->lba = 0; f->vbr_digest = 0; }
 return f->io_error ? -1 : 0;
}

int ub_vol_open(struct ub_vol *v, const struct ub_vol_dev *d, const struct ub_vol_found *f) {
 v->dev = d; v->fs = 0; v->lba = f->lba; v->err = UB_VOL_E_NONE;
 v->fat_lba_cached[0] = v->fat_lba_cached[1] = ~0ull;
 if (f->fs == UB_UFS_FS_NONE) return fail(v, UB_VOL_E_STRUCT);
 for (unsigned i = 0; i < ub_vol_fs_count; i++) if (ub_vol_fs_table[i]->id == f->fs) v->fs = ub_vol_fs_table[i];
 if (!v->fs) return fail(v, UB_VOL_E_STRUCT);
 if (d->read(d->ctx, f->lba, 1, v->sector)) return fail(v, UB_VOL_E_IO);
 {
  uint8_t bs[UB_VOL_SECTOR];
  for (unsigned i = 0; i < UB_VOL_SECTOR; i++) bs[i] = v->sector[i];
  return v->fs->open(v, bs) ? fail(v, UB_VOL_E_STRUCT) : 0;
 }
}
int ub_vol_lookup_path(struct ub_vol *v, const char *path, struct ub_vol_entry *out) {
 struct ub_vol_entry at;
 v->err = UB_VOL_E_NONE;
 if (v->fs->root(v, &at)) return fail(v, UB_VOL_E_STRUCT);
 while (*path) {
  size_t n = 0;
  int rc;
  while (path[n] && path[n] != '/') n++;
  if (!at.dir) return 1;
  rc = v->fs->lookup(v, &at, path, n, &at);
  if (rc) return rc;
  path += n;
  if (*path == '/') path++;
 }
 *out = at;
 return 0;
}
int ub_vol_walk_path(struct ub_vol *v, const char *dir_rel, ub_vol_walk_cb cb, void *ctx) {
 struct ub_vol_entry d;
 int rc = ub_vol_lookup_path(v, dir_rel, &d);
 if (rc < 0) return -1;
 if (rc == 1) return 0;                                       /* no such folder: no names, complete */
 if (!d.dir) return -2;
 return v->fs->walk(v, &d, cb, ctx) ? -1 : 0;
}
