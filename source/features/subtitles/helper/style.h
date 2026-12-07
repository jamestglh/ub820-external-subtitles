/* The player's subtitle settings Helper starts a playback with (position and size: the start-up hint's
 * start_position and start_size, which bdplay's controller writes to play_dat at the natural Open) and the
 * Classic look's options (font_percent, bottom_align: TEXT's handoff). Included after engage_core.h and ub.h.
 * No firmware-file writes.
 */
#ifndef UB_DISC_STYLE_H
#define UB_DISC_STYLE_H
/* Values come from the module options (sub/modules.cfg [external_subtitles],
 * or the older sub/disc_style.cfg keys). */
/* size: play_dat byte 2 (0 Normal, 1 Small, 2 Large). */
struct ub_disc_style { int font_percent, position, bottom_align, size; };
static struct ub_disc_style disc_style = {122,-8,1,0};

#endif
