/* The Helper pages of apl_dispsrv, as the views that draw into them reach them: one child
 * window, inside stock OPTIONS or as an overlay of the modal slot, showing either the External
 * Subtitles picker (features/subtitles/ui/picker.c) or the UB820 Helper page
 * (hosts/dispsrv/helper_page.c). The window, its state and the dispatch between the two
 * kinds belong to the host (hosts/dispsrv/options_page.c); this is what the views share.
 * With Helper's modules, apl_dispsrv's UI thread only. A feature includes this, never a host
 * header. */
#ifndef UB_UI_PAGE_H
#define UB_UI_PAGE_H
#include <stdint.h>
#include "platform/ui/ctk.h"
#include "platform/ui/helper_link.h"

/* The page window (x 153, y 37, 650x480) on the native black panel. Rows are 34 apart (the
 * stock list's pitch), 30 high: 10 on the picker, from y 44 under the header; on the Helper
 * page from y 66 under its info line. */
#define PAGE_X 153
#define PAGE_Y 37
#define PAGE_W 650
#define PAGE_H 480
#define ROW_X 16
#define ROW_W 600
#define ROW_H 30
#define ROW_STRIDE 34
#define SUBS_ROW_Y 44
#define HELPER_ROW_Y 66
#define VIEW_ROWS 10u
#define DROP_ROWS 11u
#define MAX_CUSTOM 2u      /* our root categories in OPTIONS */
#define LOG_LINES 160u     /* the Helper log view */
enum { PAGE_SUBS, PAGE_HELPER };
enum { DROP_NONE, DROP_SUBS, DROP_REGION, DROP_NETFLIX, DROP_DVD, DROP_POWER, DROP_CPU, DROP_BRIGHTNESS, DROP_PAL, DROP_UOP, DROP_KINDS };   /* DROP_KINDS: the count */
/* What a key did on the open page (OPTIONS or overlay). */
enum { PK_DONE, PK_CLOSE, PK_EXIT, PK_OTHER, PK_ROOM };

struct menu_state {
 void *ctx; Widget owner,window,fixed,title,info,footer,rows[VIEW_ROWS],list,list_fixed,drop[DROP_ROWS];
 Widget crumb,counter,scroll,tab[2],tabframe[5],check,check_label,keypix[4],keytext[4];
 Widget dirrows[VIEW_ROWS],uparrow;  /* folder rows (FOLDER_ROW_STYLE); Left-to-parent arrow */
 int tiled[MAX_CUSTOM];
 unsigned int base,count,kinds[MAX_CUSTOM],kind;  /* our root categories: base..base+count-1 */
 /* pending: a listing of the page's runs on the link (pending_op: UB_SUB_Q_LIST or UB_SUB_Q_LIST_FLAT); epoch: the
  * playback the page's state is of (STATUS play_gen); server: the engine incarnation (sub_link_server) */
 unsigned int selected,first,timer,pending,pending_op,epoch,needs_list,refresh_guard;
 uint32_t server;
 /* the picker's SELECT: its ticket until its outcome, its deadline, the engine it went to, and "Preparing" shown */
 unsigned int sel_id,sel_deadline,sel_server,sel_preparing;
 /* the viewer's On / Off: never lost. Queued (the latest wins) until sent, one out at a time; sent, kept until its
  * answer, and queued again when it was not done for a passing reason (I/O); for the engine and playback it was
  * asked under */
 unsigned int display_queued,display_sent,display_sent_op,display_tries,display_server,display_epoch;
 uint32_t recover_seen;      /* the failed session whose notice was shown */
 uint32_t media_kind,media_number,deck_mode;
 int active; char notice[128];
 int log_view; unsigned int log_first,log_count; char *log_lines[LOG_LINES];
 unsigned int drop_kind,drop_sel,drop_count;
 int overlay;               /* the open page is the overlay, not OPTIONS */
 int preview;               /* shown for the focused tile, not entered yet */
 unsigned int ticks;
 uint32_t ov_gen;           /* the overlay's generation in the modal slot */
 int hidden;                /* page hidden behind the brightness window */
 int moved;                 /* the focus was moved since the list was read */
 int flat_unsupported;      /* the engine refused LIST_FLAT (an older one) */
 int extsub;                /* External Subtitles is enabled */
 int header;                /* the focus is in the picker's header ... */
 unsigned int hsel;         /* ... on HDR_TAB_ALL, HDR_TAB_FOLDERS or HDR_CHECK */
 const char *check_png;     /* checkbox image now shown */
 Widget vbox[VIEW_ROWS],vlabel[VIEW_ROWS];  /* Helper rows' native value boxes */
 /* Picker choices (the SYSTEM options PICKER_VIEW and PICKER_FOLDERS), kept between openings
  * (m is never cleared); engage saves them on the stick. */
 unsigned int view;         /* VIEW_FOLDERS (default) or VIEW_ALL */
 int files_first;           /* Folders view: .srt files above the folders */
 uint16_t picker_said;      /* the picker option changed last on the page (its row says how it went) */
 unsigned int close_seq;    /* overlay: close when this ticket succeeds */
 unsigned int auto_epoch;   /* engine generation listed automatically */
 uint32_t auto_server;      /* and the engine incarnation (a replacement may reuse the generation) */
 unsigned int sb_total,sb_first;
 char came_from[256];            /* folder left with Left: focused in its parent (a USB path with its NUL) */
};

#pragma GCC visibility push(hidden)
/* The pages' one state (hosts/dispsrv/options_page.c) and the process's one link to engage
 * (hosts/dispsrv/hooks.c; the Helper page's rows, the picker's choices, the room's look). */
extern struct menu_state m;
extern struct helper_link hl;

/* The window (hosts/dispsrv/options_page.c). */
void render(void);                       /* the open page as it is now (nothing without a window) */
void close_list(void);                   /* the value list or the brightness window goes */
void drop_page_widgets(void);            /* the page's widgets go; the slot is never asked */
void close_options_page(int restore);    /* a page inside stock OPTIONS closes (never the overlay) */
void scroll_rows(unsigned int total);    /* the selection inside the shown rows */

/* What apl_dispsrv answers its views (hosts/dispsrv). */
int options_shown(void);                 /* stock OPTIONS is up */
int options_sync_seconds(int32_t *s);    /* the player's own Synchronization seconds; -1 no OPTIONS context */
#pragma GCC visibility pop
#endif
