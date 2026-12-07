/* The menu payload's own sources as one translation unit, for the menu tests: they reach the
 * files' private state and functions, and replace paths, the clock, open/unlink and the link
 * cores with #define before this include, as the payload's files see them. The payload itself
 * builds each file on its own (platform/ui/module.json, payload "menu"); the remaining sources
 * of that list (the overlay manager, the loop adapter and the key channel) are linked to every
 * menu test as their own objects (run_tests.py UI_SLOT). The job menu_payload_sources checks
 * that the two lists together are the payload's, in its order. */
#ifndef UB_TEST_MENU_PAYLOAD_H
#define UB_TEST_MENU_PAYLOAD_H
#include "hosts/dispsrv/hooks.c"
#include "hosts/dispsrv/options_page.c"
#include "hosts/dispsrv/helper_page.c"
#include "features/subtitles/ui/picker.c"
#include "features/subtitles/ui/sub_link.c"
#include "features/subtitles/ui/live_edit.c"
#include "features/subtitles/ui/room.c"
#include "features/subtitles/ui/timing.c"
#include "features/subtitles/ui/encoding.c"
#include "platform/ui/ctk.c"
#endif
