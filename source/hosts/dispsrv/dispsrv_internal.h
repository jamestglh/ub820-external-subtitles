/* The menu payload's files in apl_dispsrv (with Helper's modules), as they reach each other:
 *   hooks.c         the hook entry points, the loader's bindings, the timer, the slot's owner
 *   options_page.c  the Helper pages' window and its dispatch, the OPTIONS root and its tiles
 *   helper_page.c   the UB820 Helper page: its rows, value lists and the log view
 * with the subtitle views of features/subtitles/ui/ (views.h), the overlay manager
 * (overlay_mgr.c) and the loop adapter (platform/ui/ui_loop.c). Everything runs on apl_dispsrv's
 * UI thread. */
#ifndef UB_DISPSRV_INTERNAL_H
#define UB_DISPSRV_INTERNAL_H
#include <stdint.h>
#include "hosts/dispsrv/overlay_mgr.h"
#include "platform/ui/ctk.h"
#include "platform/ui/page.h"
#include "platform/ui/slot.h"
#include "platform/log/log.h"
#include "platform/bus/ops.h"
#include "features/subtitles/ui/views.h"

/* Loader fills these before any branch is installed (ui_hooks.json). ARM function addresses
 * include Thumb bit where appropriate; no fixed-address function calls here. */
extern unsigned int (*ub_original_root_builder)(int);
extern void (*ub_original_refresh)(void);
extern int (*ub_original_key_router)(void);
extern void *(*ub_get_ctx)(int);
extern Widget (*ub_lookup)(Widget,const char *);
extern unsigned int (*ub_get_key)(void *);
extern void *ub_event;
extern void (*ub_original_input)(void *,int,int);
/* The hook entry points (ui_hooks.json). */
unsigned int ub_hook_root_builder(int update);
void ub_hook_refresh(void);
int ub_hook_key_router(void);
void ub_hook_input(void *data,int source,int condition);

/* The OPTIONS context (ub_get_ctx(0x27)), the same code and offsets in 1.82 and 1.85. */
#define PAGE_OFF 0x490u
#define SELECT_OFF 0x494u
#define COUNT_OFF 0x6d4u
#define ENABLED_OFF 0x644u
#define ROOT_WINDOW_OFF 0x400u
#define ROW_OFF 0x764u
/* Panel n's flags at +4n: bit 0 is set by the native show (0x188dec) and
 * cleared by its hide (0x188e1c), also when 0x189384 hides every panel
 * without destroying them. Same code and offsets in 1.82 and 1.85. */
#define SHOWN_OFF 0x5b4u
struct descriptor { uint32_t id,type,label,state; int32_t child; };
static inline uint32_t *field(void *p,unsigned int off){return (uint32_t *)((char *)p+off);}
static inline Widget root_window(void *p){return (Widget)(uintptr_t)*field(p,ROOT_WINDOW_OFF);}
/* Helper log: the tail of the one RAM log (platform/log/log.h), read when the row is opened;
 * Subtitle Settings' notes. */
#define LOG_FILE UB_LOG_FILE
/* The Helper page's rows. */
enum { H_REGION, H_DVD, H_NETFLIX, H_SSH, H_LOG, H_SAVE, H_POWER, H_CPU, H_ROOM, H_PAL, H_UOP };
#define HELPER_ROWS 11u   /* every row id at once: helper_rows() lists each at most once */
_Static_assert(HELPER_ROWS == H_UOP + 1u, "a slot for every Helper row id");

#pragma GCC visibility push(hidden)
/* hooks.c */
void ensure_timer(void);                 /* the slot, the loop and the link to engage, once per process */
uint32_t ub_button_policy(const struct helper_model *md);   /* CL0 from the SYSTEM snapshot */
/* options_page.c */
extern const struct ub_ov_modal ov_picker,ov_helper;   /* the two pages as overlays of the slot */
int owner_alive(void);                   /* the OPTIONS page's root is the one it was opened on */
void open_child(unsigned int kind);
void sync_preview(void);
void present_root(void);
int page_key(unsigned int key);          /* PK_*: a key for the open page (OPTIONS or overlay) */
unsigned int total_rows(void);
/* helper_page.c */
void helper_load(void);
unsigned int helper_rows(unsigned int *ids);
unsigned int helper_selected_id(void);
void render_helper(void);
void render_log(void);
int create_helper_widgets(int y0);
void choose_helper(void);
void take_drop(void);
void helper_drop_check(void);
#pragma GCC visibility pop
#endif
