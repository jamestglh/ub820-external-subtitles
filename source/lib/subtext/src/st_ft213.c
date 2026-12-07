/* Glyph backend "ft213": the FreeType 2.13.3 compiled into libubsubtext. Built with lib/subtext/ftcfg (no bytecode interpreter, outline
 * fonts only, nothing compressed, no environment); all of FreeType's symbols stay
 * inside the library (version script, -Bsymbolic), so it never binds to the player's
 * FreeType 2.3.11 and the player never binds to it.
 *
 * Hardening:
 * - FreeType allocates only through an FT_Memory on the engine heap with its own cap
 *   (a font cannot take the whole engine heap);
 * - FreeType never opens a file: ftsystem.c is not compiled, FT_Stream_Open below
 *   refuses every path, faces come from memory the engine read with a size cap;
 * - a face must be scalable, have a Unicode cmap, a sane units_per_EM and glyph count;
 * - every rendered bitmap is checked (8-bit gray, pitch, at most 1024 x 1024). */
#include "st_internal.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H
#include FT_TRUETYPE_TABLES_H
#include FT_MULTIPLE_MASTERS_H
#include FT_FONT_FORMATS_H
#include FT_SYNTHESIS_H
#include <stdio.h>
#include <string.h>

/* ---- ftsystem.c, replaced: no file access and no malloc inside FreeType ---- */
FT_Error FT_Stream_Open(FT_Stream stream, const char *filepathname);
FT_Memory FT_New_Memory(void);
void FT_Done_Memory(FT_Memory memory);
FT_Error FT_Stream_Open(FT_Stream stream, const char *filepathname) {
 (void)filepathname;
 if (stream) memset(stream, 0, sizeof *stream);
 return FT_Err_Cannot_Open_Resource;
}
FT_Memory FT_New_Memory(void) { return 0; }          /* FT_Init_FreeType is never used */
void FT_Done_Memory(FT_Memory memory) { (void)memory; }

#define FT_HDR ST_HEAP_HDR
struct st_ft {
 struct FT_MemoryRec_ mem;      /* first: FreeType's memory.user points back here */
 struct st_heap *heap;
 uint32_t used, peak, cap;
 FT_Library lib;
};
struct st_ftface {
 struct st_ft *ft;
 FT_Face face;
 uint8_t *data;
 uint32_t bytes, ppem;
 int borrowed;                  /* data is the caller's (UB_ST_FONT_BORROW): never freed here */
};

static void *ftm_alloc(FT_Memory m, long n) {
 struct st_ft *ft = m->user;
 void *p;
 /* charged as the heap charges it: the block and its header (FT_HDR) */
 if (n <= 0 || (uint64_t)ft->used + (uint64_t)n + FT_HDR > ft->cap) return 0;
 if (!(p = st_alloc(ft->heap, (size_t)n))) return 0;
 ft->used += (uint32_t)n + FT_HDR;
 if (ft->used > ft->peak) ft->peak = ft->used;
 return p;
}
static void ftm_free(FT_Memory m, void *p) {
 struct st_ft *ft = m->user;
 if (!p) return;
 ft->used -= (uint32_t)st_block_size(p) + FT_HDR;
 st_free(ft->heap, p);
}
static void *ftm_realloc(FT_Memory m, long cur, long n, void *p) {
 struct st_ft *ft = m->user;
 size_t old;
 void *q;
 (void)cur;
 if (!p) return ftm_alloc(m, n);
 if (n <= 0) return 0;
 old = st_block_size(p);
 if ((size_t)n <= old) return p;                     /* st_realloc keeps the block */
 if ((uint64_t)ft->used - old + (uint64_t)n > ft->cap) return 0;
 if (!(q = st_realloc(ft->heap, p, (size_t)n))) return 0;
 ft->used += (uint32_t)((size_t)n - old);
 if (ft->used > ft->peak) ft->peak = ft->used;
 return q;
}

int st_ft_open(struct st_heap *h, uint32_t cap, struct st_ft **out) {
 struct st_ft *ft;
 if (!out) return UB_ST_EINVAL;
 *out = 0;
 if (!h || cap < (16u << 10)) return UB_ST_EINVAL;
 if (!(ft = st_alloc(h, sizeof *ft))) return UB_ST_ENOMEM;
 ft->heap = h; ft->cap = cap;
 ft->mem.user = ft; ft->mem.alloc = ftm_alloc; ft->mem.free = ftm_free; ft->mem.realloc = ftm_realloc;
 if (FT_New_Library(&ft->mem, &ft->lib)) { st_free(h, ft); return UB_ST_ENOMEM; }
 FT_Add_Default_Modules(ft->lib);                     /* the list of ftcfg/subtext_ftmodule.h */
 *out = ft;
 return 0;
}

void st_ft_close(struct st_ft *ft) {
 if (!ft) return;
 if (ft->lib) FT_Done_Library(ft->lib);
 st_free(ft->heap, ft);
}

int st_ft_version(struct st_ft *ft, int *major, int *minor, int *patch) {
 FT_Int a = 0, b = 0, c = 0;
 if (!ft) return UB_ST_EINVAL;
 FT_Library_Version(ft->lib, &a, &b, &c);           /* resolved inside the library (isolation test) */
 *major = a; *minor = b; *patch = c;
 return 0;
}
uint32_t st_ft_memory_used(const struct st_ft *ft) { return ft ? ft->used : 0; }

/* own: data is the heap's (adopted, freed on every failure and at close); else borrowed */
static int face_make(struct st_ft *ft, uint8_t *data, uint32_t n, uint32_t face_index, int own, struct st_ftface **out) {
 struct st_ftface *f;
 FT_Face face = 0;
 FT_Error err;
#define FACE_DROP(d) do { if (own && ft) st_free(ft->heap, (d)); } while (0)
 if (!out) { FACE_DROP(data); return UB_ST_EINVAL; }
 *out = 0;
 if (!ft || !data || n < 12 || n > 0x7FFFFFFFu || face_index > 0xFFFF) { FACE_DROP(data); return UB_ST_EINVAL; }
 if (!(f = st_alloc(ft->heap, sizeof *f))) { FACE_DROP(data); return UB_ST_ENOMEM; }
 f->data = data; f->ft = ft; f->bytes = n; f->borrowed = !own;
 if ((err = FT_New_Memory_Face(ft->lib, f->data, (FT_Long)n, (FT_Long)face_index, &face))) {
  face = 0;
  if (err == FT_Err_Out_Of_Memory) { FACE_DROP(f->data); st_free(ft->heap, f); return UB_ST_ENOMEM; }
  goto bad;
 }
 if (!FT_IS_SCALABLE(face) || face->num_glyphs <= 0 || face->num_glyphs > 65535 || face->units_per_EM < 16 ||
     face->units_per_EM > 16384 || FT_Select_Charmap(face, FT_ENCODING_UNICODE))
  goto bad;
 f->face = face;
 *out = f;
 return 0;
bad:
 if (face) FT_Done_Face(face);
 FACE_DROP(f->data); st_free(ft->heap, f);
 return UB_ST_ENOFONT;
#undef FACE_DROP
}
int st_ft_face_adopt(struct st_ft *ft, uint8_t *data, uint32_t n, uint32_t face_index, struct st_ftface **out) {
 return face_make(ft, data, n, face_index, 1, out);
}
int st_ft_face_borrow(struct st_ft *ft, const void *data, uint32_t n, uint32_t face_index, struct st_ftface **out) {
 uint8_t *d;
 memcpy(&d, &data, sizeof d);                         /* FreeType takes a const FT_Byte * and never writes it */
 return face_make(ft, d, n, face_index, 0, out);
}

int st_ft_face_open(struct st_ft *ft, const void *data, uint32_t n, uint32_t face_index, struct st_ftface **out) {
 uint8_t *copy;
 if (out) *out = 0;
 if (!ft || !data || !out) return UB_ST_EINVAL;
 if (!(copy = st_alloc(ft->heap, n))) return UB_ST_ENOMEM;
 memcpy(copy, data, n);                               /* the caller's buffer may go away */
 return st_ft_face_adopt(ft, copy, n, face_index, out);
}

void st_ft_face_close(struct st_ftface *f) {
 struct st_heap *h;
 if (!f) return;
 h = f->ft->heap;
 if (f->face) FT_Done_Face(f->face);
 if (!f->borrowed) st_free(h, f->data);
 st_free(h, f);
}

static int ft_raster(void *face, uint32_t cp, uint32_t ppem, uint32_t flags, struct st_raster *out) {
 struct st_ftface *f = face;
 FT_GlyphSlot slot;
 FT_Int32 load = FT_LOAD_NO_BITMAP;
 FT_Render_Mode mode = FT_RENDER_MODE_NORMAL;
 memset(out, 0, sizeof *out);
 if (!f || ppem < 4 || ppem > 512) return UB_ST_EINVAL;
 switch (flags & ST_GLYPH_HINT_MASK) {
  case ST_GLYPH_HINT_NATIVE: load |= FT_LOAD_TARGET_NORMAL; break;   /* the autofitter (no interpreter) */
  case ST_GLYPH_HINT_LIGHT: load |= FT_LOAD_TARGET_LIGHT; mode = FT_RENDER_MODE_LIGHT; break;
  default: load |= FT_LOAD_NO_HINTING; break;
 }
 if (f->ppem != ppem) {
  f->ppem = 0;
  if (FT_Set_Pixel_Sizes(f->face, 0, ppem)) return UB_ST_EBACKEND;
  f->ppem = ppem;
 }
 {   /* the capped FT_Memory running out is not a broken glyph: ENOMEM, which callers keep apart */
  FT_Error err = FT_Load_Glyph(f->face, FT_Get_Char_Index(f->face, cp), load);
  if (err) return err == FT_Err_Out_Of_Memory ? UB_ST_ENOMEM : UB_ST_EBACKEND;
 }
 slot = f->face->glyph;
 /* synthetic styles, FreeType's own (ftsynth.c): bold widens the outline and the advance by
  * about ppem / 24, oblique shears it by 0.2; both only on outlines */
 if (slot->format == FT_GLYPH_FORMAT_OUTLINE) {
  if (flags & ST_GLYPH_BOLD) FT_GlyphSlot_Embolden(slot);
  if (flags & ST_GLYPH_OBLIQUE) FT_GlyphSlot_Oblique(slot);
 }
 if (slot->format != FT_GLYPH_FORMAT_BITMAP) {
  FT_Error err = FT_Render_Glyph(slot, mode);
  if (err) return err == FT_Err_Out_Of_Memory ? UB_ST_ENOMEM : UB_ST_EBACKEND;
 }
 if (slot->format != FT_GLYPH_FORMAT_BITMAP) return UB_ST_EBACKEND;
 if (slot->bitmap.rows > ST_RASTER_MAX || slot->bitmap.width > ST_RASTER_MAX) return UB_ST_EBACKEND;
 if (slot->bitmap.rows && slot->bitmap.width &&
     (slot->bitmap.pixel_mode != FT_PIXEL_MODE_GRAY || !slot->bitmap.buffer || slot->bitmap.pitch < (int)slot->bitmap.width))
  return UB_ST_EBACKEND;
 if (slot->advance.x < -(64L * ST_RASTER_MAX) || slot->advance.x > 64L * 2 * ST_RASTER_MAX) return UB_ST_EBACKEND;
 out->buffer = slot->bitmap.buffer; out->pitch = slot->bitmap.pitch;
 out->width = (int32_t)slot->bitmap.width; out->rows = (int32_t)slot->bitmap.rows;
 out->left = slot->bitmap_left; out->top = slot->bitmap_top;
 out->advance26_6 = (int32_t)slot->advance.x; out->advance = st_round26_6(out->advance26_6);
 return 0;
}
static uint32_t ft_has_glyph(void *face, uint32_t cp) { struct st_ftface *f = face; return FT_Get_Char_Index(f->face, cp); }
static int ft_metrics_op(void *face, uint32_t ppem, int32_t *a, int32_t *d, int32_t *h) { return st_ft_metrics(face, ppem, a, d, h); }
static int32_t ft_kern_op(void *face, uint32_t l, uint32_t r, uint32_t ppem) { return st_ft_kern(face, l, r, ppem); }
const struct st_face_ops st_ft_ops = {ft_raster, ft_has_glyph, ft_metrics_op, ft_kern_op};

/* Pair kerning from the 'kern' table, 26.6 at the face's current size (0 without one).
 * GPOS PairPos (format 1/2) is not read. */
int32_t st_ft_kern(struct st_ftface *f, uint32_t left_cp, uint32_t right_cp, uint32_t ppem) {
 FT_Vector v;
 if (!f || !FT_HAS_KERNING(f->face) || ppem < 4 || ppem > 512) return 0;
 if (f->ppem != ppem) { f->ppem = 0; if (FT_Set_Pixel_Sizes(f->face, 0, ppem)) return 0; f->ppem = ppem; }
 if (FT_Get_Kerning(f->face, FT_Get_Char_Index(f->face, left_cp), FT_Get_Char_Index(f->face, right_cp), FT_KERNING_DEFAULT, &v))
  return 0;
 return v.x < -(64L << 10) || v.x > (64L << 10) ? 0 : (int32_t)v.x;
}

int st_ft_metrics(struct st_ftface *f, uint32_t ppem, int32_t *asc, int32_t *desc, int32_t *height) {
 FT_Size_Metrics *m;
 if (!f || ppem < 4 || ppem > 512 || !asc || !desc || !height) return UB_ST_EINVAL;
 if (f->ppem != ppem) { f->ppem = 0; if (FT_Set_Pixel_Sizes(f->face, 0, ppem)) return UB_ST_EBACKEND; f->ppem = ppem; }
 m = &f->face->size->metrics;
 *asc = st_round26_6((int32_t)m->ascender); *desc = -st_round26_6((int32_t)m->descender); *height = st_round26_6((int32_t)m->height);
 /* a broken face may report nothing usable: fall back to the em */
 if (*asc <= 0 || *asc > 4 * (int32_t)ppem) *asc = (int32_t)ppem * 4 / 5;
 if (*desc < 0 || *desc > 4 * (int32_t)ppem) *desc = (int32_t)ppem / 5;
 if (*height < *asc + *desc || *height > 8 * (int32_t)ppem) *height = *asc + *desc + (int32_t)ppem / 10;
 return 0;
}

static void copy_name(char *dst, size_t cap, const char *src) {
 size_t i = 0;
 if (src) for (; src[i] && i + 1 < cap; i++) dst[i] = (src[i] >= 0x20 && src[i] < 0x7F) ? src[i] : '?';
 dst[i] = 0;
}

int st_ft_face_info(struct st_ftface *f, struct ub_st_font_info *info) {
 static const uint16_t pl[18] = {0x105, 0x107, 0x119, 0x142, 0x144, 0xF3, 0x15B, 0x17A, 0x17C,
                                 0x104, 0x106, 0x118, 0x141, 0x143, 0xD3, 0x15A, 0x179, 0x17B};
 uint32_t size, i;
 const TT_OS2 *os2;
 const char *fmt;
 if (!f || !info || info->size < sizeof *info) return UB_ST_EINVAL;
 size = info->size;
 memset(info, 0, sizeof *info);
 info->size = size;
 copy_name(info->family, sizeof info->family, f->face->family_name);
 copy_name(info->style, sizeof info->style, f->face->style_name);
 os2 = FT_Get_Sfnt_Table(f->face, FT_SFNT_OS2);
 info->weight = os2 && os2->usWeightClass >= 1 && os2->usWeightClass <= 1000 ? os2->usWeightClass
                : (f->face->style_flags & FT_STYLE_FLAG_BOLD) ? 700 : 400;
 info->wght_min = info->wght_max = info->weight;
 if (f->face->style_flags & FT_STYLE_FLAG_ITALIC) info->flags |= 1;
 if (FT_HAS_MULTIPLE_MASTERS(f->face)) {
  FT_MM_Var *mm = 0;
  info->flags |= 2;
  if (!FT_Get_MM_Var(f->face, &mm)) {
   for (i = 0; i < mm->num_axis; i++)
    if (mm->axis[i].tag == FT_MAKE_TAG('w', 'g', 'h', 't')) {
     FT_Fixed lo = mm->axis[i].minimum >> 16, hi = mm->axis[i].maximum >> 16;
     if (lo >= 1 && hi <= 1000 && lo <= hi) { info->wght_min = (uint16_t)lo; info->wght_max = (uint16_t)hi; }
    }
   FT_Done_MM_Var(f->ft->lib, mm);
  }
 }
 fmt = FT_Get_Font_Format(f->face);
 if (fmt && !strcmp(fmt, "CFF")) info->flags |= 4;
 info->glyphs = (uint32_t)f->face->num_glyphs;
 for (i = 0; i < 18; i++) if (FT_Get_Char_Index(f->face, pl[i])) info->polish_mask |= 1u << i;
 info->backend = UB_ST_BACKEND_FT213;
 return 0;
}

/* A font file from a trusted path (ROM, bundled), read here with a size cap: FreeType
 * itself never touches the file system. fopen/fread/fclose only (GLIBC_2.4). */
int st_read_file(struct st_heap *h, const char *path, uint32_t max_bytes, uint8_t **data, uint32_t *n) {
 FILE *fp;
 long len;
 uint8_t *b;
 if (!data || !n) return UB_ST_EINVAL;
 *data = 0; *n = 0;
 if (!h || !path || !max_bytes) return UB_ST_EINVAL;
 if (!(fp = fopen(path, "rb"))) return UB_ST_ENOFONT;
 if (fseek(fp, 0, SEEK_END) || (len = ftell(fp)) < 0 || fseek(fp, 0, SEEK_SET)) { fclose(fp); return UB_ST_ENOFONT; }
 if (len == 0) { fclose(fp); return UB_ST_ENOFONT; }                       /* an empty file is no font */
 if ((unsigned long)len > max_bytes) { fclose(fp); return UB_ST_ELIMIT; }
 if (!(b = st_alloc(h, (size_t)len))) { fclose(fp); return UB_ST_ENOMEM; }
 if (fread(b, 1, (size_t)len, fp) != (size_t)len) { fclose(fp); st_free(h, b); return UB_ST_ENOFONT; }
 fclose(fp);
 *data = b; *n = (uint32_t)len;
 return 0;
}
