/* Renders the Subtitle Configurator's look thumbnails with libubsubtext itself (host build,
 * FreeType 2.13.3 with the player's ROM fonts; Classic through the same library's
 * classic-approx path, the player's FreeType is not on the host). Used by
 * tools/ui/make_room_assets.py, which composes the room's images (generated/ui/room_png.h).
 *
 *   room_thumbs <romfs/local/fonts> <out-dir>
 * writes <out-dir>/look<i>.argb: the 1920x1080 screen, 0xAARRGGBB little endian, the
 * subtitle "See you." of look i (ub_subtext_looks.h order) on a transparent canvas. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lib/subtext/include/ub_subtext.h"
#include "lib/subtext/include/ub_subtext_looks.h"

#define W 1920
#define H 1080
#define FONT_ENTRY(family, file, name) {family, file},
static const struct { const char *family, *file; } fonts[UB_ST_ROM_FONTS] = { UB_ST_ROM_FONT_LIST(FONT_ENTRY) };
#define LOOK_ENTRY(id, name, keys) id,
static const char *const looks[UB_ST_LOOKS] = { UB_ST_LOOK_LIST(LOOK_ENTRY) };

int main(int argc, char **argv) {
 const struct ub_subtext_api *A = ub_subtext_get_api(UB_SUBTEXT_ABI);
 struct ub_st_engine *e = 0;
 struct ub_st_limits lim = {sizeof lim, 32u << 20, 4u << 20, 0, 0, 0, 0};
 /* Classic's place: Normal size, Helper's defaults (position -8, 122 %, bottom align) */
 const struct ub_st_native_attrs na = {sizeof na, 0, -8, 122, 1, 255, 0};
 uint32_t ids[UB_ST_ROM_FONTS], i;
 static uint8_t px[W * H * 4];
 if (argc != 3 || !A) { fprintf(stderr, "usage: room_thumbs <fonts-dir> <out-dir>\n"); return 2; }
 if (A->engine_create(0, &lim, &e)) { fprintf(stderr, "engine_create failed\n"); return 1; }
 for (i = 0; i < UB_ST_ROM_FONTS; i++) {
  char path[512];
  const char *base = strrchr(fonts[i].file, '/');
  struct ub_st_font_opts o = {sizeof o, i ? UB_ST_BACKEND_FT213 : UB_ST_BACKEND_AUTO_CLASSIC, 0, 0, fonts[i].family};
  snprintf(path, sizeof path, "%s/%s", argv[1], base + 1);
  if (A->font_add_path(e, path, &o, &ids[i])) { fprintf(stderr, "cannot add %s\n", path); return 1; }
 }
 A->font_set_fallbacks(e, ids, 1);
 for (i = 0; i < UB_ST_LOOKS; i++) {
  char cfg[96], out[512];
  struct ub_st_style_doc *d = 0; struct ub_st_style *s = 0; struct ub_st_layout *l = 0;
  struct ub_st_surface surf = {sizeof surf, px, W * 4, W, H, UB_ST_FORMAT_ARGB32};
  struct ub_st_render_opts ro = {sizeof ro, 0, 0, UB_ST_RENDER_CLEAR};
  struct ub_st_rect r[8]; uint32_t n = 0;
  FILE *f;
  snprintf(cfg, sizeof cfg, "[subtitle_style]\npreset = %s\n", looks[i]);
  memset(px, 0, sizeof px);
  if (A->style_doc_parse(e, cfg, (uint32_t)strlen(cfg), &d, 0) || A->style_resolve(e, d, UB_ST_PROFILE_SDR, &na, &s) ||
      A->text_layout(e, s, "See you.", &l) || A->frame_render(e, l, &surf, &ro, r, 8, &n)) {
   fprintf(stderr, "look %s: render failed\n", looks[i]); return 1;
  }
  snprintf(out, sizeof out, "%s/look%u.argb", argv[2], (unsigned)i);
  if (!(f = fopen(out, "wb")) || fwrite(px, 1, sizeof px, f) != sizeof px || fclose(f)) { fprintf(stderr, "cannot write %s\n", out); return 1; }
  A->layout_free(l); A->style_free(s); A->style_doc_free(d);
 }
 {
  struct ub_st_stats st = {sizeof st};
  A->engine_stats(e, &st);
  printf("room_thumbs: %u looks, classic backend %u, styled %u, fallbacks %u\n", UB_ST_LOOKS, st.backend_classic, st.styled_layouts, st.styled_fallbacks);
 }
 A->engine_destroy(e);
 return 0;
}
