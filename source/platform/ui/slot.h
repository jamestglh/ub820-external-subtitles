/* The modal slot as apl_dispsrv's windows reach it: the process's one overlay manager (opaque
 * here; owned by hosts/dispsrv/hooks.c, implemented by hosts/dispsrv/overlay_mgr.c) and the
 * one way a window of the slot ends. With Helper's modules, apl_dispsrv's UI thread only.
 * A feature includes this, never a host header. */
#ifndef UB_UI_SLOT_H
#define UB_UI_SLOT_H
#include <stdint.h>
#include "platform/ui/overlay.h"

#pragma GCC visibility push(hidden)
/* The process's overlay manager: every ub_ov_* call of a window names it. */
extern struct ub_ov ovm;
/* The one way a window of the slot ends: through the slot, whose closed() tears it down (never
 * a local teardown). Asked outside the manager it closes now; asked while the manager is busy
 * (from a key handler, an opened(), a host callback) it is kept as that window's request: its
 * key() hands it back as the press's action (ov_want_act), else the next tick carries it out.
 * tail: the picker's self-close (TAIL when the slot allows it, else SELF). */
void ov_end(uint32_t gen,uint32_t end,int tail);
/* In a window's key(): the close it asked for while handling the press becomes the action. */
void ov_want_act(uint32_t gen,struct ub_ov_action *act);
#pragma GCC visibility pop
#endif
