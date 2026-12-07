/* OPTIONS menus inside apl_dispsrv (menu.c, a payload): the "External
 * Subtitles" file browser, shown while that module is enabled, and the
 * "UB820 Helper" menu (Blu-ray region, SSH, helper log). The same UB820
 * Helper is a tile in Player Settings > System (settings.c, a payload in
 * apl_setting, which runs only while Player Settings is open and gets it
 * before main from its launch plan, never by ptrace; that part is not
 * guarded, since apl_setting ends normally every time). Both talk to engage on
 * engage.sock (the SYSTEM, STORE STATE and STYLE topics, SYS_SET_OPTION,
 * SYS_ACTION, STYLE_SAVE; platform/ui/helper_link.h), and apl_dispsrv to the
 * subtitle engine on bdplay.sock, so each module keeps working
 * without them and the menus keep working with any module switched off. */
#include "platform/supervisor/ub.h"
#include "generated/payloads.h"

#define ID "ui"

static struct ub_part parts[]={
 {"menu","apl_dispsrv",UB_SHA256_APL_DISPSRV,&ub_payload_ui_menu,1,0,0,{0},0,0,0},
 {"settings","apl_setting",UB_SHA256_APL_SETTING,&ub_payload_ui_settings,0,0,0,{0},0,0,0},
};
struct ub_module ub_module_ui={
 ID,"Menus: OPTIONS (External Subtitles, UB820 Helper) and Player Settings > System > UB820 Helper",
 1,0,0,parts,sizeof parts/sizeof *parts,0,0,0,0,0
};
