/* Remote: what the remote's Netflix and INTERNET buttons do.
 *
 * apl_mgr hands every remote key to the running application after asking its
 * key filter (0x2e4f0) whether to drop it. keys.c, a payload in
 * apl_mgr, routes the Netflix key (0x168) by the button policy apl_dispsrv's
 * overlay manager publishes in the key lease (platform/bus/keys.h). The overlay
 * manager takes that policy from engage's SYSTEM topic:
 * the values of the options below and the REMOTE_KEYS and EXTSUB flags.
 *   netflix_key (SYSTEM option NETFLIX_KEY, set from Helper's menus):
 *     netflix  the button opens Netflix, as without the helper
 *     nothing  the button does nothing
 *     helper   the button opens and closes the UB820 Helper overlay, on the
 *              home screen, in menus and during playback
 *   internet_key (modules.cfg only; read-only on the bus): subtitles (default)
 *     makes the INTERNET button open and close the External Subtitles overlay
 *     while the external subtitles module is enabled; internet keeps the
 *     player's own internet portal.
 * A choice applies at once (the next snapshot carries it) and is saved with the
 * other menu choices (the CONFIG domain). */
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "generated/payloads.h"
#include <stdio.h>
#include <string.h>

#define ID "remote"
#define APL_MGR_PATH "/usr/dtvrec/bin/apl_mgr"
/* 1 when keys.c has a variant for this apl_mgr (1.82, or 1.85 with its own
 * addresses); otherwise the menus do not offer the Netflix button, since
 * nothing would act on it. */
static int keys_ok;

static const char *const netflix_names[]={UB_SYS_VALUES_NETFLIX_KEY(UB_SYS_VALUE_NAME) 0};
static int netflix_key=UB_SYS_NETFLIX_HELPER;
static const char *const internet_names[]={UB_SYS_VALUES_INTERNET_KEY(UB_SYS_VALUE_NAME) 0};
static int internet_key=UB_SYS_INTERNET_SUBTITLES;

static const struct ub_option options[]={
 {"netflix_key",UB_SYS_NETFLIX_STOCK,UB_SYS_NETFLIX_HELPER,&netflix_key,netflix_names,UB_SYS_O_NETFLIX_KEY},
 {"internet_key",UB_SYS_INTERNET_STOCK,UB_SYS_INTERNET_SUBTITLES,&internet_key,internet_names,UB_SYS_O_INTERNET_KEY},
 {0,0,0,0,0,0}
};
/* SYS_SET_OPTION(NETFLIX_KEY): applied and staged by the SYSTEM owner; the snapshot is the policy. */
static void set(const struct ub_option *o,int value,uint32_t chg){
 static const char *const said[]={"opens Netflix","does nothing","opens the UB820 Helper overlay"};
 (void)chg;
 if(o==&options[0])ub_log(ID,UB_ALWAYS,"Netflix button chosen in the menu: %s",said[value]);
}
static struct ub_part parts[]={
 {"keys","apl_mgr",UB_SHA256_APL_MGR,&ub_payload_remote_keys,1,0,0,{0},0,0,0},
};
static void start(struct ub_module *m){
 (void)m;
 {char h[65];keys_ok=!ub_hash_file(APL_MGR_PATH,h)&&ub_payload_variant(&ub_payload_remote_keys,h);}
 if(!keys_ok){ub_log(ID,UB_ALWAYS,APL_MGR_PATH " is not a supported 1.82 or 1.85 build, or is missing; the Netflix and INTERNET button options are off");netflix_key=UB_SYS_NETFLIX_STOCK;internet_key=UB_SYS_INTERNET_STOCK;}
 ub_sys_avail(UB_SYS_O_NETFLIX_KEY,keys_ok);ub_sys_avail(UB_SYS_O_INTERNET_KEY,keys_ok);
 ub_sys_flag(UB_SYS_F_REMOTE_KEYS,keys_ok);
 ub_log(ID,UB_INFO,"Netflix button: %s; INTERNET button: %s",netflix_names[netflix_key],internet_names[internet_key]);
}
struct ub_module ub_module_remote={
 ID,"Remote: what the Netflix button does (netflix_key: Netflix, nothing, or the UB820 Helper overlay) and the INTERNET button (internet_key: subtitles or internet)",
 1,options,start,parts,sizeof parts/sizeof *parts,0,0,0,0,set
};
