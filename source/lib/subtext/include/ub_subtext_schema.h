/* The keys of subtitle_style.cfg: one schema for libubsubtext (src/st_style.c,
 * its key ids in src/st_internal.h) and for the Subtitle Configurator's model
 * (features/subtitles/model/room_model.h). Data only, as an X-macro list, like
 * ub_subtext_looks.h: no storage in this header. Each consumer expands the list
 * into its own table; the room adds its labels and groups in a table indexed
 * by UB_ST_K_*, so an entry can never drift out of order.
 *
 * X(ID, "name", TYPE, min, max, "enums" or 0, Classic value)
 *   TYPE is a suffix of enum ub_st_type. Values: enum index, int, px in 1/64
 *   (UB_ST_PX), percent, 0xRRGGBB, bool, brightness (-1 = the player's own,
 *   else percent), len (UB_ST_LEN_PX: px in 1/64 times 2; UB_ST_LEN_PM: permille
 *   times 2 plus 1). Classic is the player's own ESL look.
 * Keys are file names: never renamed or reordered, only appended (a key this
 * version lacks stays in the file as it is).
 */
#ifndef UB_SUBTEXT_SCHEMA_H
#define UB_SUBTEXT_SCHEMA_H

enum ub_st_type { UB_ST_T_ENUM, UB_ST_T_INT, UB_ST_T_PX, UB_ST_T_PCT, UB_ST_T_COLOR, UB_ST_T_BOOL,
                  UB_ST_T_FAMILY, UB_ST_T_BRIGHT, UB_ST_T_LEN };
#define UB_ST_PX(v)      ((v) * 64)
#define UB_ST_LEN_PX(q6) ((q6) * 2)
#define UB_ST_LEN_PM(pm) ((pm) * 2 + 1)
#define UB_ST_CLASSIC_MAX_LINES 16
#define UB_ST_CLASSIC_FAMILY "rom:F015T"

#define UB_ST_SCHEMA(X) \
 X(FONT_FAMILY,           "font.family",            FAMILY, 0, 0, 0, 0) \
 X(FONT_SIZE_MODE,        "font.size_mode",         ENUM, 0, 1, "native|fixed", 0) \
 X(FONT_SIZE,             "font.size",              PX, UB_ST_PX(8), UB_ST_PX(400), 0, UB_ST_PX(63)) \
 X(FONT_WEIGHT,           "font.weight",            INT, 100, 900, 0, 400) \
 X(FONT_ITALIC,           "font.italic",            ENUM, 0, 2, "off|on|oblique", 0) \
 X(FONT_SYNTH_BOLD,       "font.synthetic_bold",    BOOL, 0, 1, 0, 0) \
 X(TEXT_COLOR,            "text.color",             COLOR, 0, 0xFFFFFF, 0, 0xFFFFFF) \
 X(TEXT_OPACITY,          "text.opacity",           PCT, 0, 100, 0, 100) \
 X(TEXT_BRIGHTNESS,       "text.brightness",        BRIGHT, -1, 100, 0, -1) \
 X(OUTLINE_ENABLED,       "outline.enabled",        BOOL, 0, 1, 0, 1) \
 X(OUTLINE_MODE,          "outline.mode",           ENUM, 0, 2, "classic4|edt|stroker", 0) \
 X(OUTLINE_COLOR,         "outline.color",          COLOR, 0, 0xFFFFFF, 0, 0x000000) \
 X(OUTLINE_OPACITY,       "outline.opacity",        PCT, 0, 100, 0, 100) \
 X(OUTLINE_WIDTH,         "outline.width",          PX, 0, UB_ST_PX(16), 0, UB_ST_PX(1)) \
 X(OUTLINE_SOFTNESS,      "outline.softness",       PX, 0, UB_ST_PX(16), 0, 0) \
 X(SHADOW_ENABLED,        "shadow.enabled",         BOOL, 0, 1, 0, 0) \
 X(SHADOW_COLOR,          "shadow.color",           COLOR, 0, 0xFFFFFF, 0, 0x000000) \
 X(SHADOW_OPACITY,        "shadow.opacity",         PCT, 0, 100, 0, 75) \
 X(SHADOW_DX,             "shadow.dx",              PX, -UB_ST_PX(32), UB_ST_PX(32), 0, UB_ST_PX(2)) \
 X(SHADOW_DY,             "shadow.dy",              PX, -UB_ST_PX(32), UB_ST_PX(32), 0, UB_ST_PX(2)) \
 X(SHADOW_BLUR,           "shadow.blur",            PX, 0, UB_ST_PX(32), 0, UB_ST_PX(2)) \
 X(BOX_ENABLED,           "box.enabled",            BOOL, 0, 1, 0, 0) \
 X(BOX_MODE,              "box.mode",               ENUM, 0, 1, "line|block", 0) \
 X(BOX_COLOR,             "box.color",              COLOR, 0, 0xFFFFFF, 0, 0x000000) \
 X(BOX_OPACITY,           "box.opacity",            PCT, 0, 100, 0, 60) \
 X(BOX_PADDING_X,         "box.padding_x",          PX, 0, UB_ST_PX(128), 0, UB_ST_PX(12)) \
 X(BOX_PADDING_Y,         "box.padding_y",          PX, 0, UB_ST_PX(128), 0, UB_ST_PX(6)) \
 X(BOX_RADIUS,            "box.radius",             PX, 0, UB_ST_PX(64), 0, 0) \
 X(LAYOUT_GEOMETRY,       "layout.geometry",        ENUM, 0, 1, "native-classic|canvas", 0) \
 X(LAYOUT_ANCHOR,         "layout.anchor",          INT, 1, 9, 0, 2) \
 X(LAYOUT_MARGIN_L,       "layout.margin_l",        LEN, 0, 0, 0, UB_ST_LEN_PM(50)) \
 X(LAYOUT_MARGIN_R,       "layout.margin_r",        LEN, 0, 0, 0, UB_ST_LEN_PM(50)) \
 X(LAYOUT_MARGIN_V,       "layout.margin_v",        LEN, 0, 0, 0, UB_ST_LEN_PX(UB_ST_PX(60))) \
 X(LAYOUT_ALIGN,          "layout.align",           ENUM, 0, 2, "left|center|right", 1) \
 X(LAYOUT_LINE_SPACING,   "layout.line_spacing",    PCT, 50, 300, 0, 100) \
 X(LAYOUT_LETTER_SPACING, "layout.letter_spacing",  PX, -UB_ST_PX(16), UB_ST_PX(64), 0, 0) \
 X(LAYOUT_MAX_WIDTH,      "layout.max_width",       LEN, 0, 0, 0, UB_ST_LEN_PM(780)) \
 X(LAYOUT_WRAP,           "layout.wrap",            ENUM, 0, 2, "native|balanced|greedy", 0) \
 X(LAYOUT_MAX_LINES,      "layout.max_lines",       INT, 1, UB_ST_CLASSIC_MAX_LINES, 0, UB_ST_CLASSIC_MAX_LINES) \
 X(RENDER_AA,             "render.aa",              ENUM, 0, 1, "classic16|full", 0) \
 X(RENDER_ALPHA,          "render.alpha",           ENUM, 0, 1, "classic_binary|straight", 0) \
 X(RENDER_BACKEND,        "render.backend",         ENUM, 0, 3, "auto|fw2311|ft213|auto_classic", 3) \
 X(RENDER_HINTING,        "render.hinting",         ENUM, 0, 2, "native|light|none", 0) \
 X(RULES_TAGS,            "text_rules.tags",        ENUM, 0, 2, "native|styled|strip", 0) \
 X(RULES_OVERLAP,         "text_rules.overlap",     ENUM, 0, 1, "native|stack", 0)

#define UB_ST_SCHEMA_ID(ID, name, type, min, max, enums, def) UB_ST_K_##ID,
enum ub_st_key { UB_ST_SCHEMA(UB_ST_SCHEMA_ID) UB_ST_KEYS };
#undef UB_ST_SCHEMA_ID
_Static_assert(UB_ST_KEYS == 45, "subtitle_style.cfg has 45 keys");
#endif
