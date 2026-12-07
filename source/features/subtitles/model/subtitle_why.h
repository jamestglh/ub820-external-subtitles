/* The words of a SELECT's refusal reason (enum ub_subtitle_why, subtitle_ops.h; a REFUSED receipt's detail), one
 * source for bdplay's controller (the receipt's line, the dump) and dispsrv's picker (its notice), with Helper's
 * modules ("one vocabulary per wire value"). The enumerators stay written out in subtitle_ops.h:
 * log readers read them by name. Not a bus body header: words change no wire byte.
 * A switch on the enum's type listing its end, no default: a reason added without words does not build; the
 * retired 4, NONE, a negative value or one past the end take the fail-closed words after it. */
#ifndef UB_SUBTITLE_WHY_H
#define UB_SUBTITLE_WHY_H
#include <stdint.h>
#include "features/subtitles/model/subtitle_ops.h"

static inline const char *ub_subtitle_why_text(int32_t why) {
 switch ((enum ub_subtitle_why)why) {
 case UB_SUBTITLE_WHY_TOO_LARGE: return "Subtitle file is too large";
 case UB_SUBTITLE_WHY_NOT_SUBTITLES: return "Not a subtitle file";
 case UB_SUBTITLE_WHY_DISPLAY: return "Subtitle display unavailable";
 case UB_SUBTITLE_WHY_TEXT_UNAVAILABLE: return "Text subtitles unavailable; .sup files can still be shown";
 case UB_SUBTITLE_WHY_MEMORY: return "Not enough memory for this subtitle file";
 case UB_SUBTITLE_WHY_TIMEOUT: return "Subtitle file took too long to load";
 case UB_SUBTITLE_WHY_START: return "Subtitle renderer could not start";
 case UB_SUBTITLE_WHY_UNREADABLE: case UB_SUBTITLE_WHY_NONE: case UB_SUBTITLE_WHY_COUNT: break;
 }
 return "Subtitle file could not be read";
}
/* The words for what of a loaded file will not show as written (an APPLIED receipt's lost bits,
 * UB_SUB_LOADED_LOST), the most important first: subtitles that cannot show (SKIPPED, CUT), then characters
 * (REPLACED, NOFONT), then right-to-left text drawn left to right (RTL); 0 for none. */
static inline const char *ub_subtitle_loss_text(uint32_t lost) {
 if (lost & (UB_SUB_LOST_SKIPPED | UB_SUB_LOST_CUT)) return "Some subtitles in this file cannot be shown";
 if (lost & (UB_SUB_LOST_REPLACED | UB_SUB_LOST_NOFONT)) return "Some characters cannot be shown";
 if (lost & UB_SUB_LOST_RTL) return "Right-to-left text is shown left to right";
 return 0;
}
#endif
