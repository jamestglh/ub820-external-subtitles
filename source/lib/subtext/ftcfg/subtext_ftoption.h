/* FreeType 2.13.3 build options of libubsubtext (FT_CONFIG_OPTIONS_H; replaces the
 * vendored include/freetype/config/ftoption.h, which stays untouched).
 *
 * Written out in full rather than patched over the stock file, so every option the
 * library is built with is visible here. Principle: only what subtitle rendering of
 * TrueType and OpenType (CFF) outline fonts needs; every parser that is not needed is
 * left out, because fonts from the user's stick are untrusted input.
 *
 * Deliberately off:
 * - TrueType bytecode interpreter (decision of the design round: the largest attack
 *   surface in FreeType; hinting comes from the autofitter, or none). Classic does not
 *   depend on it: it renders through the player's own FreeType 2.3.11 (fw2311);
 * - zlib, LZW, bzip2, Brotli (compressed fonts, WOFF/WOFF2), PNG, SVG, COLR, embedded
 *   bitmaps: subtitles use outlines only (FT_LOAD_NO_BITMAP);
 * - Mac resource forks, incremental loading, BDF in SFNT, AFM, Indic autofit;
 * - FREETYPE_PROPERTIES from the environment: the player's environment must not change
 *   rendering;
 * - debug, tracing and logging.
 * On: CFF (OpenType outlines), variable fonts (gvar/fvar), PostScript and SFNT names
 * (family names for the room), cmap formats 0/2/4/6/12/13/14, CJK autofit. */
#ifndef SUBTEXT_FTOPTION_H_
#define SUBTEXT_FTOPTION_H_

#include <ft2build.h>

FT_BEGIN_HEADER

#define FT_CONFIG_OPTION_INLINE_MULFIX
#define FT_CONFIG_OPTION_POSTSCRIPT_NAMES
#define FT_RENDER_POOL_SIZE  16384L
#define FT_MAX_MODULES  16

#define TT_CONFIG_OPTION_POSTSCRIPT_NAMES
#define TT_CONFIG_OPTION_SFNT_NAMES
#define TT_CONFIG_CMAP_FORMAT_0
#define TT_CONFIG_CMAP_FORMAT_2
#define TT_CONFIG_CMAP_FORMAT_4
#define TT_CONFIG_CMAP_FORMAT_6
#define TT_CONFIG_CMAP_FORMAT_12
#define TT_CONFIG_CMAP_FORMAT_13
#define TT_CONFIG_CMAP_FORMAT_14
#undef TT_CONFIG_OPTION_COMPONENT_OFFSET_SCALED
#define TT_CONFIG_OPTION_GX_VAR_SUPPORT

#define T1_MAX_DICT_DEPTH  5
#define T1_MAX_SUBRS_CALLS  16
#define T1_MAX_CHARSTRINGS_OPERANDS  256
#define T1_CONFIG_OPTION_NO_AFM

#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_X1   500
#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_Y1   400
#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_X2  1000
#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_Y2   275
#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_X3  1667
#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_Y3   275
#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_X4  2333
#define CFF_CONFIG_OPTION_DARKENING_PARAMETER_Y4     0

#define AF_CONFIG_OPTION_CJK

/* Guard: none of the options above may be switched on by a stray definition. */
#if defined(TT_CONFIG_OPTION_BYTECODE_INTERPRETER) || defined(FT_CONFIG_OPTION_USE_ZLIB) || \
    defined(FT_CONFIG_OPTION_USE_PNG) || defined(FT_CONFIG_OPTION_USE_BROTLI) || defined(FT_CONFIG_OPTION_USE_BZIP2) || \
    defined(FT_CONFIG_OPTION_ENVIRONMENT_PROPERTIES) || defined(FT_CONFIG_OPTION_SVG) || \
    defined(TT_CONFIG_OPTION_EMBEDDED_BITMAPS) || defined(FT_CONFIG_OPTION_MAC_FONTS) || \
    defined(FT_CONFIG_OPTION_INCREMENTAL) || defined(FT_DEBUG_LEVEL_ERROR) || defined(FT_DEBUG_LEVEL_TRACE)
#error "libubsubtext: a FreeType option that must stay off is on"
#endif

FT_END_HEADER

#endif
