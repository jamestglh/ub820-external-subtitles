/* What the Helper rows of both UI processes show (apl_dispsrv's Helper page, apl_setting's tile):
 * the value lists in display order with their labels, and the words for a row's value and for what
 * became of the last change, from the process's Helper model (helper_model.h). One definition for
 * both menus. Payload code: snprintf only, no division. */
#ifndef UB_HELPER_CHOICES_H
#define UB_HELPER_CHOICES_H
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "platform/ui/helper_model.h"

struct hm_choice { int32_t value; const char *label; };
enum { HM_LIST_REGION, HM_LIST_DVD, HM_LIST_NETFLIX, HM_LIST_ONOFF };
/* A value list in display order (the SYSTEM values of system_wire.h). Blu-ray Auto is listed last;
 * without [region] bd_auto=1 engage refuses it. */
static inline const struct hm_choice *hm_choices(unsigned list, unsigned *n) {
 static const struct hm_choice region[] = {{UB_SYS_BD_STOCK, "Player default"}, {UB_SYS_BD_A, "A"}, {UB_SYS_BD_B, "B"}, {UB_SYS_BD_C, "C"},
                                           {UB_SYS_BD_ABC, "A+B+C"}, {UB_SYS_BD_AUTO, "Auto"}};
 static const struct hm_choice dvd[] = {{UB_SYS_DVD_STOCK, "Player default"}, {UB_SYS_DVD_AUTO, "Auto"}, {UB_SYS_DVD_FREE, "No region check"},
                                        {1, "1"}, {2, "2"}, {3, "3"}, {4, "4"}, {5, "5"}, {6, "6"}, {7, "7"}, {8, "8"}};
 static const struct hm_choice netflix[] = {{UB_SYS_NETFLIX_STOCK, "Netflix"}, {UB_SYS_NETFLIX_NOTHING, "Does nothing"}, {UB_SYS_NETFLIX_HELPER, "UB820 Helper"}};
 static const struct hm_choice onoff[] = {{UB_SYS_ON, "On"}, {UB_SYS_OFF, "Off"}};
 switch (list) {
 case HM_LIST_DVD: *n = sizeof dvd / sizeof *dvd; return dvd;
 case HM_LIST_NETFLIX: *n = sizeof netflix / sizeof *netflix; return netflix;
 case HM_LIST_ONOFF: *n = sizeof onoff / sizeof *onoff; return onoff;
 default: *n = sizeof region / sizeof *region; return region;
 }
}
static inline const char *hm_choice_label(unsigned list, int32_t value) {
 unsigned n; const struct hm_choice *c = hm_choices(list, &n);
 for (unsigned i = 0; i < n; i++) if (c[i].value == value) return c[i].label;
 return "-";
}
/* The index of value in a list (0 when it is not listed). */
static inline unsigned hm_choice_index(unsigned list, int32_t value) {
 unsigned n; const struct hm_choice *c = hm_choices(list, &n);
 for (unsigned i = 0; i < n; i++) if (c[i].value == value) return i;
 return 0;
}
static inline int hm_row_known(const struct helper_model *m, uint16_t option, struct hm_row *r) { return !helper_model_row(m, option, r) && r->known; }
static inline const char *hm_disc_letters(unsigned v) { return v == 1 ? "A" : v == 2 ? "B" : v == 4 ? "C" : v == 7 ? "A+B+C" : ""; }
/* The Blu-ray region in words about what the player does (the disc's own regions are not known):
 * "Auto (player's own: B)", "Auto (set to A for this disc)", "A (this disc still: B)" until the
 * next disc. */
static inline const char *hm_region_value(const struct helper_model *m, char *buf, size_t cap) {
 struct hm_row r; const char *label, *now, *own;
 if (!hm_row_known(m, UB_SYS_O_BD_REGION, &r) || !r.avail) return "not available";
 if (r.value < 0) return "-";
 label = hm_choice_label(HM_LIST_REGION, r.value);
 now = hm_disc_letters(m->sys.facts.disc_region); own = hm_disc_letters(m->sys.facts.player_region);
 if (!now[0]) snprintf(buf, cap, "%s", label);
 else if (r.value == UB_SYS_BD_AUTO && m->sys.facts.disc_region == m->sys.facts.player_region) snprintf(buf, cap, "Auto (player's own: %s)", now);
 else if (r.value == UB_SYS_BD_AUTO) snprintf(buf, cap, "Auto (set to %s for this disc)", now);
 else if (r.value == UB_SYS_BD_STOCK && m->sys.facts.disc_region == m->sys.facts.player_region) snprintf(buf, cap, "%s (%s)", label, own[0] ? own : now);
 else if (strcmp(now, label)) snprintf(buf, cap, "%s (this disc still: %s)", label, now);
 else snprintf(buf, cap, "%s", label);
 return buf;
}
static inline const char *hm_list_value(const struct helper_model *m, uint16_t option, unsigned list) {
 struct hm_row r;
 return hm_row_known(m, option, &r) && r.value >= 0 ? hm_choice_label(list, r.value) : "-";
}
static inline const char *hm_onoff_value(const struct helper_model *m, uint16_t option, const char *off_word, const char *unknown_word) {
 struct hm_row r;
 if (!hm_row_known(m, option, &r) || !r.avail) return off_word;
 return r.value < 0 ? unknown_word : r.value ? "On" : "Off";
}
/* The line about the last change of the menu (an option, else an action, else nothing: the banner). */
static inline void hm_said(const struct helper_model *m, uint16_t option, uint16_t action, char *out, size_t cap) {
 struct hm_row r;
 const char *what = option == UB_SYS_O_BD_REGION ? "Blu-ray region" : option == UB_SYS_O_DVD_REGION ? "DVD region" :
                    option == UB_SYS_O_NETFLIX_KEY ? "Netflix button" : option == UB_SYS_O_AUTO_OFF ? "Auto power-off" :
                    option == UB_SYS_O_CPU_OPTIMIZE ? "CPU optimization" : option == UB_SYS_O_DVD_PAL ? "PAL DVD" : option == UB_SYS_O_UOP ? "Disc controls" : action == UB_SYS_A_LOG_SAVE ? "Save log" : action ? "SSH" : "";
 int have = option ? !helper_model_row(m, option, &r) : action ? !helper_model_action_row(m, action, &r) : 0;
 out[0] = 0;
 if (!have) { unsigned b = helper_model_banner(m); if (b) snprintf(out, cap, "%s", hm_text(b)); return; }
 if (r.status == HM_T_NOT_SAVED && r.detail) snprintf(out, cap, "%s: %s: %s%s%s", what, hm_text(r.status), r.detail, r.note[0] ? ". " : "", r.note);
 else if (r.status) snprintf(out, cap, "%s: %s%s%s", what, hm_text(r.status), r.note[0] ? ". " : "", r.note);
 else if (r.note[0]) snprintf(out, cap, "%s: %s", what, r.note);
}
#endif
