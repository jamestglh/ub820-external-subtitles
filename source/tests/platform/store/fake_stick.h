/* Test helper: the raw side of a fake stick, built from the fake libufs mount (a directory tree), so
 * the tool's two views agree unless a test says otherwise (presence = raw walk | Stat,
 * W1b's raw read-back). The image is a FAT32 volume at sector 2048 in an MBR (fat32_image.h), the
 * same boot sector every time (the identity does not change), files in name order, a long name for
 * every name that is not an upper-case 8.3 name, and an 8.3 alias NAME~N.EXT unique per folder.
 *
 * Overrides make the raw view differ from the mount on purpose (relative paths below the mount):
 *   FS_HIDE      the name is not on the raw volume
 *   FS_EXTRA     a raw-only file of that name (2 bytes "x\n"); with n11 its 8.3 name, and with len a long
 *                name data[] (NUL-terminated) that is not the name
 *   FS_CONTENT   the raw file holds data[0..len) instead
 *   FS_FLIP      the raw file's first byte differs
 *   FS_FAT2_LAST the file's last cluster: FAT1 end-of-chain 0x0FFFFFFF, FAT2 0x0FFFFFF8 (not mirrored)
 *   FS_DIR       the raw entry is an empty folder
 *   FS_ALIAS83   the raw entry has no long name: its 8.3 name is n11 (11 characters, space padded)
 * Header-only; include it once after fat32_image.h. */
#ifndef UB_TEST_FAKE_STICK_H
#define UB_TEST_FAKE_STICK_H
#include <dirent.h>
#include <sys/stat.h>
#include "tests/platform/store/fat32_image.h"

enum { FS_HIDE = 1, FS_EXTRA, FS_CONTENT, FS_FLIP, FS_FAT2_LAST, FS_DIR, FS_ALIAS83 };
struct fs_ov { uint8_t kind; char rel[96]; char n11[12]; uint32_t len; uint8_t data[64]; };
struct fs_ovs { int n; struct fs_ov o[8]; };
#define FS_VOL_SECTORS 70000u
#define FS_DATA_MAX (256u * 1024u)    /* bigger files get their cluster chain but no data sectors */
#define FS_DISK_SECTORS (FS_VOL_SECTORS + 4096u)

static void fs_ov_add(struct fs_ovs *v, uint8_t kind, const char *rel, const char *n11) {
 struct fs_ov *o = &v->o[v->n++];
 memset(o, 0, sizeof *o);
 o->kind = kind;
 snprintf(o->rel, sizeof o->rel, "%s", rel);
 if (n11) memcpy(o->n11, n11, 11);
}
static const struct fs_ov *fs_ov_find(const struct fs_ovs *v, const char *rel, uint8_t kind) {
 for (int i = 0; v && i < v->n; i++) if (v->o[i].kind == kind && !strcmp(v->o[i].rel, rel)) return &v->o[i];
 return 0;
}
/* The 8.3 name of `name` in folder state (used aliases); *lfn 1 when a long name is needed. */
static char fs_up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }
static int fs_taken(char used[][12], int nused, const char *n11) {
 for (int u = 0; u < nused; u++) if (!memcmp(used[u], n11, 11)) return 1;
 return 0;
}
static void fs_short(const char *name, char n11[12], char used[][12], int *nused, int *lfn) {
 const char *dot = strrchr(name, '.');
 size_t stem = dot && dot != name ? (size_t)(dot - name) : strlen(name), ext = dot && dot != name ? strlen(dot + 1) : 0;
 int fits = stem >= 1 && stem <= 8 && ext <= 3 && (!dot || strchr(name, '.') == dot), lower = 0, nb = 0, nx = 0;
 for (const char *c = name; *c; c++) {
  if (*c >= 'a' && *c <= 'z') lower = 1;
  else if (!((*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_' || *c == '-' || *c == '.')) fits = 0;
 }
 memset(n11, ' ', 11); n11[11] = 0;
 for (size_t i = 0; dot && dot != name && i < ext && nx < 3; i++) n11[8 + nx++] = fs_up(dot[1 + i]);
 if (fits) {                                                  /* the name itself, upper-cased */
  for (size_t i = 0; i < stem; i++) n11[i] = fs_up(name[i]);
  *lfn = lower;
  if (!fs_taken(used, *nused, n11)) { memcpy(used[(*nused)++], n11, 12); return; }
  memset(n11, ' ', 8);
 }
 for (size_t i = 0; i < stem && nb < 6; i++) if (name[i] != '.' && name[i] != ' ') n11[nb++] = fs_up(name[i]);
 *lfn = 1;
 for (int k = 1; k < 10; k++) {                               /* NAME~N.EXT, the first one free */
  n11[nb] = '~'; n11[nb + 1] = (char)('0' + k);
  if (!fs_taken(used, *nused, n11)) break;
 }
 memcpy(used[(*nused)++], n11, 12);
}
static int fs_namecmp(const struct dirent **a, const struct dirent **b) { return strcmp((*a)->d_name, (*b)->d_name); }
static void fs_dir(struct fat *f, uint32_t dcl, const char *path, const char *rel, const struct fs_ovs *ov, int depth) {
 /* rel: at most 200 bytes (the tool's paths are shorter) */
 struct dirent **names = 0;
 char used[64][12];
 int nused = 0, n = scandir(path, &names, 0, fs_namecmp);
 for (int i = 0; i < n; i++) {
  const char *nm = names[i]->d_name;
  char p[600], r[300], n11[12];
  struct stat st;
  int lfn;
  const struct fs_ov *o;
  if (!strcmp(nm, ".") || !strcmp(nm, "..")) { free(names[i]); continue; }
  snprintf(p, sizeof p, "%s/%s", path, nm);
  snprintf(r, sizeof r, "%s%s", rel, nm);
  if (fs_ov_find(ov, r, FS_HIDE) || nused >= 60 || lstat(p, &st)) { free(names[i]); continue; }
  fs_short(nm, n11, used, &nused, &lfn);
  if ((o = fs_ov_find(ov, r, FS_ALIAS83))) { memcpy(n11, o->n11, 11); lfn = 0; }
  if (S_ISDIR(st.st_mode) || fs_ov_find(ov, r, FS_DIR)) {
   uint32_t c = fat_mkdir(f, dcl, n11, lfn ? nm : 0);
   if (S_ISDIR(st.st_mode) && depth < 3) { char rr[320]; snprintf(rr, sizeof rr, "%s/", r); fs_dir(f, c, p, rr, ov, depth + 1); }
  } else if (S_ISREG(st.st_mode)) {
   uint8_t *data = malloc((size_t)st.st_size + sizeof ((struct fs_ov *)0)->data + 1);
   uint32_t len = (uint32_t)st.st_size, first = f->next;
   int fd = open(p, O_RDONLY);
   if (fd < 0 || read(fd, data, len) != (ssize_t)len) len = 0;
   if (fd >= 0) close(fd);
   if ((o = fs_ov_find(ov, r, FS_CONTENT))) { len = o->len; memcpy(data, o->data, len); }
   if (fs_ov_find(ov, r, FS_FLIP) && len) data[0] ^= 0x20;
   if (len > FS_DATA_MAX) {                                     /* a big file: its chain, no data (never read raw) */
    uint32_t csize = f->spc * 512u, prev = 0, head = 0;
    for (uint32_t off = 0; off < len; off += csize) { uint32_t cl = fat_alloc(f); if (prev) fat_set(f, prev, cl); else head = cl; prev = cl; }
    fat_entry(f, dcl, n11, lfn ? nm : 0, 0x20, head, len);
   } else fat_file(f, dcl, n11, lfn ? nm : 0, data, len, 0);
   if (fs_ov_find(ov, r, FS_FAT2_LAST) && len) fat_set2(f, f->next - 1, 0x0FFFFFF8u);
   (void)first;
   free(data);
  }
  free(names[i]);
 }
 free(names);
 for (int i = 0; ov && i < ov->n; i++) {                       /* raw-only names of this folder */
  const struct fs_ov *o = &ov->o[i];
  size_t k = strlen(rel);
  char n11[12];
  int lfn;
  if (o->kind != FS_EXTRA || strncmp(o->rel, rel, k) || strchr(o->rel + k, '/')) continue;
  fs_short(o->rel + k, n11, used, &nused, &lfn);
  if (o->n11[0]) { memcpy(n11, o->n11, 11); lfn = 0; }
  fat_file(f, dcl, n11, o->len ? (const char *)o->data : lfn ? o->rel + k : 0, (const uint8_t *)"x\n", 2, 0);
 }
}
/* The image of the tree at mnt, in memory (m) and, with path, saved there. */
static void fs_build(struct img *m, const char *mnt, const struct fs_ovs *ov) {
 struct fat f;
 img_init(m, FS_DISK_SECTORS);
 img_mbr(m, 0, 0x0C, 2048, FS_VOL_SECTORS);
 fat_mkfs(&f, m, 2048, FS_VOL_SECTORS, 1, "HELPER     ");
 fs_dir(&f, f.root, mnt, "", ov, 1);
}
static int fs_sync(const char *mnt, const char *img_path, const struct fs_ovs *ov) {
 struct img m;
 int rc;
 fs_build(&m, mnt, ov);
 rc = img_save(&m, img_path);
 img_free(&m);
 return rc;
}
#endif
