/* The OPTIONS subtitle picker's own choices (ui module, picker.c): which view opens
 * (picker_view: folders, all) and where folders are listed in the Folders view
 * (picker_folders: first, last). They are options of the external_subtitles module and SYSTEM
 * options of class RAM (PICKER_VIEW, PICKER_FOLDERS): the picker sets each
 * one with SYS_SET_OPTION and reads both from the SYSTEM topic; they are saved with the other menu
 * choices (the CONFIG domain). Included by module.c (helper process). */
#ifndef UB_PICKER_PREFS_H
#define UB_PICKER_PREFS_H
#include "platform/supervisor/system_wire.h"
static int picker_view=0,picker_folders=0;
static const char *const picker_view_names[]={UB_SYS_VALUES_PICKER_VIEW(UB_SYS_VALUE_NAME) 0};
static const char *const picker_folders_names[]={UB_SYS_VALUES_PICKER_FOLDERS(UB_SYS_VALUE_NAME) 0};
#endif
