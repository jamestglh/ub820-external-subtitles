/* The Subtitle Configurator's looks (subtitle_style.cfg "preset = <id>") and the player's
 * ROM fonts they use. Data only, as X-macro lists (no storage in a header): one source of
 * truth for libubsubtext (st_style.c: the preset values) and the room (features/subtitles/ui/room.c:
 * the Looks tiles, Adjust's baselines).
 *
 * A look is Classic's values (st_style.c's table) plus the keys listed here, written as in
 * subtitle_style.cfg and separated by ';'. Classic is the player's own look, pixel for
 * pixel; every other look uses only the player's ROM fonts, so it works without the fonts
 * Helper may bring. The order is the remote's digit order (1..7) on the Looks tab. Ids are
 * file names: never renamed, only appended (an id this version lacks reads as Classic and
 * stays in the file). */
#ifndef UB_SUBTEXT_LOOKS_H
#define UB_SUBTEXT_LOOKS_H

/* X(id, name shown, keys over Classic) */
#define UB_ST_LOOK_LIST(X) \
 X("classic", "Classic", "") \
 X("soft-grey", "Soft Grey", \
   "text.color=#C9C2B4;outline.mode=edt;outline.width=1.5px;outline.softness=0.5px;outline.opacity=85%;" \
   "render.aa=full;render.alpha=straight;render.backend=ft213") \
 X("clean", "Clean", \
   "font.family=rom:NimbusSans;font.size_mode=fixed;font.size=58px;outline.enabled=off;shadow.enabled=on;" \
   "shadow.opacity=85%;shadow.dx=0px;shadow.dy=3px;shadow.blur=6px;layout.geometry=canvas;layout.margin_v=160px;" \
   "layout.wrap=balanced;render.aa=full;render.alpha=straight;render.backend=ft213") \
 X("bold-edge", "Bold Edge", \
   "font.family=rom:F015T-Bold;font.weight=700;outline.mode=edt;outline.width=3.5px;outline.softness=0.5px;" \
   "render.aa=full;render.alpha=straight;render.backend=ft213") \
 X("cinema-box", "Cinema Box", \
   "font.family=rom:NimbusSans;font.size_mode=fixed;font.size=54px;outline.enabled=off;box.enabled=on;" \
   "box.opacity=65%;box.padding_x=16px;box.padding_y=6px;box.radius=6px;layout.geometry=canvas;" \
   "layout.margin_v=160px;layout.wrap=balanced;render.aa=full;render.alpha=straight;render.backend=ft213") \
 X("yellow", "Yellow", \
   "text.color=#FFE14D;outline.mode=edt;outline.width=2.5px;render.aa=full;render.alpha=straight;render.backend=ft213") \
 X("large-clear", "Large & Clear", \
   "font.family=rom:F015T-Bold;font.weight=700;font.size_mode=fixed;font.size=80px;outline.enabled=off;" \
   "box.enabled=on;box.mode=block;box.opacity=88%;box.padding_x=24px;box.padding_y=10px;box.radius=8px;" \
   "layout.geometry=canvas;layout.margin_v=160px;layout.line_spacing=105%;render.aa=full;render.alpha=straight;" \
   "render.backend=ft213")
#define UB_ST_LOOKS 7

/* The player's ROM fonts a style may name (both firmware 1.82 and 1.85, used in place,
 * never copied): X(family, file in the player, name shown: Classic's face is "Player font",
 * the others keep their family names). The engine's host registers
 * them under these families (font_opts.family); Classic's own is the first. */
#define UB_ST_ROM_FONT_LIST(X) \
 X("rom:F015T", "/usr/local/fonts/f015003t.ttf", "Player font") \
 X("rom:F015T-Bold", "/usr/local/fonts/f015006t.ttf", "Player font Bold") \
 X("rom:NimbusSans", "/usr/local/fonts/n019th3g.ttf", "Nimbus Sans") \
 X("rom:LetterGothic", "/usr/local/fonts/l021014m.ttf", "Letter Gothic")
#define UB_ST_ROM_FONTS 4
/* The fallback for what those fonts lack: the ROM's ZYXiHei GB18030 (CJK
 * Unified 20,902 and Ext. A, kana, and the F015T Latin, Greek and Cyrillic sets; no
 * Hangul), identical in 1.82 and 1.85, used in place like the others. Not a family a
 * style names: the host puts it in the fallback chain, so every look (Classic too) takes
 * a character its font lacks from it, glyph by glyph. */
#define UB_ST_ROM_FALLBACK_FAMILY "rom:ZYXiHei"
#define UB_ST_ROM_FALLBACK_FILE "/usr/local/fonts/ZYXiHei_GB18030_c.ttf"

/* The fonts that come with UB820 Helper, pinned: X(family, file,
 * name shown, SHA-256). Upstream files unchanged, SIL Open Font License 1.1, TrueType glyf
 * outlines, every Polish letter present; sources, versions and licences in
 * source/third_party/fonts/sources.json (vendor_fonts.py --check keeps this list equal to it).
 * On the stick they are UB_ST_BUNDLED_FONT_DIR/<file> with their licences; the helper copies a font
 * whose SHA-256 matches to UB_ST_BUNDLED_FONT_PREFIX <file>, where the engine registers it
 * under its family and the room offers it. */
#define UB_ST_BUNDLED_FONT_LIST(X) \
 X("bundled:NotoSans", "NotoSans-Regular.ttf", "Noto Sans", "f3961a9cde016d41a4879aecda1474d3a36d6bf54fa0e4643de029cc2248b0e8") \
 X("bundled:LiberationSans", "LiberationSans-Regular.ttf", "Liberation Sans", "76d04c18ea243f426b7de1f3ad208e927008f961dc5945e5aad352d0dfde8ee8") \
 X("bundled:AtkinsonHyperlegible", "AtkinsonHyperlegible-Regular.ttf", "Atkinson Hyperlegible", "7fb917c89019896d0b52ee84b7cbb3304c18cb90b19a62f5e32712bd23e97669")
#define UB_ST_BUNDLED_FONTS 3
/* Their folder on the stick, from its root: Helper's own, never a folder of subtitles. The one name for the
 * helper's reads, the room's words, bdplay's picker listings (they neither show nor walk it, any case) and
 * vendor_fonts.py (which places the files there). */
#define UB_ST_BUNDLED_FONT_DIR "sub/helper-fonts"
#ifndef UB_ST_BUNDLED_FONT_PREFIX
#define UB_ST_BUNDLED_FONT_PREFIX "/tmp/ub820_font_"
#endif

#endif
