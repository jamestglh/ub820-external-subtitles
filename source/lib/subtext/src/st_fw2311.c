/* Glyph backend "fw2311": the player's own FreeType 2.3.11.
 *
 * No FreeType header is included: the few structure fields used are read at the
 * offsets of FreeType 2.3.11 on ARM32 (identical to 2.13 on ARM32; verified by
 * offsetof under arm-linux-gnueabihf and by libtiwin's own accesses):
 *   FT_FaceRec.glyph 0x54; FT_GlyphSlotRec.advance.x 0x40, format 0x48,
 *   bitmap 0x4c {rows, width, pitch, buffer, num_grays, pixel_mode}, bitmap_left 0x64,
 *   bitmap_top 0x68.
 * The backend refuses to run unless FT_Library_Version reports exactly 2.3.11 and the
 * target is 32-bit ARM. FreeType allocates through FT_New_Library with an FT_Memory
 * that charges the engine heap.
 * Native libtiwin loads with FT_LOAD_NO_BITMAP (8, hinting on) and renders in normal
 * (8-bit gray) mode; this path matches it bit for bit. */
#include "st_internal.h"
#include <string.h>

#if defined(__arm__) && !defined(__aarch64__)
#define FW_FACE_GLYPH 0x54u
#define FW_SLOT_ADVANCE_X 0x40u
#define FW_SLOT_FORMAT 0x48u
#define FW_SLOT_BITMAP 0x4cu
#define FW_SLOT_LEFT 0x64u
#define FW_SLOT_TOP 0x68u
#define FW_LOAD_NO_BITMAP 8
#define FW_RENDER_NORMAL 0
#define FW_PIXEL_GRAY 2
#define FW_FORMAT_BITMAP 0x62697473u   /* FT_GLYPH_FORMAT_BITMAP, 'bits' */

struct fw_memory { void *user; void *(*alloc)(struct fw_memory *, long); void (*free)(struct fw_memory *, void *);
                   void *(*realloc)(struct fw_memory *, long, long, void *); };
struct st_fw {
 struct st_heap *heap;
 struct fw_memory mem;
 void *lib, *face;
 uint32_t ppem;                 /* current pixel size, 0 = not set yet */
 int (*New_Library)(struct fw_memory *, void **);
 void (*Add_Default_Modules)(void *);
 int (*Done_Library)(void *);
 void (*Library_Version)(void *, int *, int *, int *);
 int (*New_Face)(void *, const char *, long, void **);
 int (*Done_Face)(void *);
 int (*Set_Pixel_Sizes)(void *, unsigned, unsigned);
 unsigned (*Get_Char_Index)(void *, unsigned long);
 int (*Load_Glyph)(void *, unsigned, int);
 int (*Render_Glyph)(void *, int);
};

static void *fw_alloc(struct fw_memory *m, long n) { return n > 0 ? st_alloc(m->user, (size_t)n) : 0; }
static void fw_free(struct fw_memory *m, void *p) { st_free(m->user, p); }
static void *fw_realloc(struct fw_memory *m, long cur, long n, void *p) { (void)cur; return n > 0 ? st_realloc(m->user, p, (size_t)n) : 0; }

static uint32_t rd32(const void *base, uint32_t off) { uint32_t v; memcpy(&v, (const uint8_t *)base + off, 4); return v; }

int st_fw_open(struct st_heap *h, st_resolver resolve, void *ctx, const char *font_path, struct st_fw **out) {
 struct st_fw *fw;
 int a = 0, b = 0, c = 0;
 _Static_assert(sizeof(void *) == 4 && sizeof(long) == 4, "fw2311 needs the ARM32 ABI");
 *out = 0;
 fw = st_alloc(h, sizeof *fw);
 if (!fw) return UB_ST_ENOMEM;
 fw->heap = h;
/* copied through memcpy: storing via a void * lvalue into a function pointer is
  * undefined (strict aliasing), and C99 has no direct object->function conversion */
#define R(field, name) do { void *sym_ = resolve(ctx, name); if (!sym_) goto bad; memcpy(&fw->field, &sym_, sizeof fw->field); } while (0)
 R(New_Library, "FT_New_Library"); R(Add_Default_Modules, "FT_Add_Default_Modules"); R(Done_Library, "FT_Done_Library");
 R(Library_Version, "FT_Library_Version"); R(New_Face, "FT_New_Face"); R(Done_Face, "FT_Done_Face");
 R(Set_Pixel_Sizes, "FT_Set_Pixel_Sizes"); R(Get_Char_Index, "FT_Get_Char_Index");
 R(Load_Glyph, "FT_Load_Glyph"); R(Render_Glyph, "FT_Render_Glyph");
#undef R
 fw->mem.user = h; fw->mem.alloc = fw_alloc; fw->mem.free = fw_free; fw->mem.realloc = fw_realloc;
 if (fw->New_Library(&fw->mem, &fw->lib)) goto bad;
 fw->Library_Version(fw->lib, &a, &b, &c);
 if (a != 2 || b != 3 || c != 11) { fw->Done_Library(fw->lib); fw->lib = 0; goto bad; }
 fw->Add_Default_Modules(fw->lib);
 if (fw->New_Face(fw->lib, font_path, 0, &fw->face)) { fw->Done_Library(fw->lib); fw->lib = 0; st_free(h, fw); return UB_ST_ENOFONT; }
 *out = fw;
 return 0;
bad:
 st_free(h, fw);
 return UB_ST_EBACKEND;
}

int st_fw_version(struct st_fw *fw, int *a, int *b, int *c) { fw->Library_Version(fw->lib, a, b, c); return 0; }

int st_fw_set_ppem(struct st_fw *fw, uint32_t ppem) {
 if (!fw || ppem < 4 || ppem > 512) return UB_ST_EINVAL;
 if (fw->ppem == ppem) return 0;
 fw->ppem = 0;
 if (fw->Set_Pixel_Sizes(fw->face, ppem, ppem)) return UB_ST_EBACKEND;
 fw->ppem = ppem;
 return 0;
}

int st_fw_glyph(struct st_fw *fw, uint32_t cp, struct st_raster *g) {
 void *slot;
 const uint8_t *bm;
 unsigned gi = fw->Get_Char_Index(fw->face, cp);
 memset(g, 0, sizeof *g);
 if (fw->Load_Glyph(fw->face, gi, FW_LOAD_NO_BITMAP)) return UB_ST_EBACKEND;
 memcpy(&slot, (const uint8_t *)fw->face + FW_FACE_GLYPH, sizeof slot);
 if (!slot) return UB_ST_EBACKEND;
 if (fw->Render_Glyph(slot, FW_RENDER_NORMAL)) return UB_ST_EBACKEND;
 if (rd32(slot, FW_SLOT_FORMAT) != FW_FORMAT_BITMAP) return UB_ST_EBACKEND;   /* 'bits', as libtiwin checks */
 bm = (const uint8_t *)slot + FW_SLOT_BITMAP;
 g->rows = (int32_t)rd32(bm, 0); g->width = (int32_t)rd32(bm, 4); g->pitch = (int32_t)rd32(bm, 8);
 memcpy(&g->buffer, bm + 12, sizeof g->buffer);
 if (bm[18] != FW_PIXEL_GRAY && g->rows && g->width) return UB_ST_EBACKEND;   /* pixel_mode after num_grays */
 if (g->rows < 0 || g->width < 0 || g->rows > 1024 || g->width > 1024 || g->pitch < 0 || g->pitch > 4096 ||
     (g->rows && g->width && (!g->buffer || g->pitch < g->width)))
  return UB_ST_EBACKEND;
 g->left = (int32_t)rd32(slot, FW_SLOT_LEFT); g->top = (int32_t)rd32(slot, FW_SLOT_TOP);
 {
  int32_t ax = (int32_t)rd32(slot, FW_SLOT_ADVANCE_X);   /* 26.6, signed */
  if (ax < -(1 << 16) || ax > (1 << 17)) return UB_ST_EBACKEND;   /* -1024..2048 px */
  g->advance = st_round26_6(ax); g->advance26_6 = ax;
 }
 return 0;
}

static int fw_raster(void *face, uint32_t cp, uint32_t ppem, uint32_t flags, struct st_raster *out) {
 int rc;
 if ((flags & ST_GLYPH_HINT_MASK) != ST_GLYPH_HINT_NATIVE) return UB_ST_EINVAL;   /* only the libtiwin path */
 if ((rc = st_fw_set_ppem(face, ppem))) return rc;
 return st_fw_glyph(face, cp, out);
}
static uint32_t fw_has_glyph(void *face, uint32_t cp) { struct st_fw *fw = face; return fw->Get_Char_Index(fw->face, cp); }
const struct st_face_ops st_fw_ops = {fw_raster, fw_has_glyph, 0, 0};

struct st_heap *st_fw_heap(struct st_fw *fw) { return fw->heap; }

void st_fw_close(struct st_fw *fw) {
 if (!fw) return;
 if (fw->face) fw->Done_Face(fw->face);
 if (fw->lib) fw->Done_Library(fw->lib);
 st_free(fw->heap, fw);
}

#else   /* not 32-bit ARM: the firmware structure offsets do not apply (host, emulator) */
struct st_fw { struct st_heap *heap; };
int st_fw_open(struct st_heap *h, st_resolver resolve, void *ctx, const char *font_path, struct st_fw **out) {
 (void)h; (void)resolve; (void)ctx; (void)font_path; *out = 0;
 return UB_ST_EBACKEND;
}
int st_fw_version(struct st_fw *fw, int *a, int *b, int *c) { (void)fw; *a = *b = *c = 0; return UB_ST_EBACKEND; }
int st_fw_set_ppem(struct st_fw *fw, uint32_t ppem) { (void)fw; (void)ppem; return UB_ST_EBACKEND; }
int st_fw_glyph(struct st_fw *fw, uint32_t cp, struct st_raster *g) { (void)fw; (void)cp; memset(g, 0, sizeof *g); return UB_ST_EBACKEND; }
static int fw_raster(void *face, uint32_t cp, uint32_t ppem, uint32_t flags, struct st_raster *out) {
 (void)face; (void)cp; (void)ppem; (void)flags; memset(out, 0, sizeof *out); return UB_ST_EBACKEND;
}
static uint32_t fw_has_glyph(void *face, uint32_t cp) { (void)face; (void)cp; return 0; }
const struct st_face_ops st_fw_ops = {fw_raster, fw_has_glyph, 0, 0};
struct st_heap *st_fw_heap(struct st_fw *fw) { return fw ? fw->heap : 0; }
void st_fw_close(struct st_fw *fw) { (void)fw; }
#endif
