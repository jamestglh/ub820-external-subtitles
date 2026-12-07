/* The Synchronization and encoding windows' one link each to the Helper core (with Helper's modules), named once for
 * every file of the menu payload: timing.c and encoding.c call them. The Synchronization core is live_edit.c's (the
 * process's one live-edit owner, live_edit.h), the encoding core sub_link.c's; both are clients of the process's one
 * bdplay.sock link (sub_link.h: the SUBTITLE EDIT_* and SET_ENCODING ops, the STATUS and ENC_OFFER topics).
 * A host test may bring its own core by defining UB_SYNC_LINK_CORE or UB_ENC_LINK_CORE before this header; the file
 * that owns it then defines none for that link.
 *
 *   int ub_sync_link(unsigned int op, int value, struct ub_sync_state *out)
 *     op     UB_SYNC_QUERY (value unused), UB_SYNC_BEGIN, UB_SYNC_PREVIEW (value: D in ms), UB_SYNC_COMMIT,
 *            UB_SYNC_CANCEL, UB_SYNC_LINE (value: -1 last, +1 next line now)
 *     out    what the core applies now (after the op): ms, its generation, caps, pending (1 while an op of the edit
 *            has no outcome yet, or an older window's edit is still closing: the window shows "..."), refused (the
 *            last Save did not save and the edit is still the window's: OK may save again), and once the edit is over:
 *            not_saved (applied, not on the stick), unconfirmed (applied, the save's outcome unknown), lost (1: the
 *            edit is gone: another engine or playback, the controller ended it, BEGIN never admitted; never for an
 *            applied Save), retry (1: BEGIN found another edit running: it may be asked again)
 *     return 0 answered (from the window's edit whatever STATUS is; without one, from STATUS); UB_SYNC_UNLINKED this
 *            build has no core; UB_SYNC_UNAVAILABLE no edit and no STATUS, BEGIN held, or the op refused (out
 *            untouched: the caller keeps the last answer it adopted)
 *   A Cancel is recorded before anything else is looked at; the edit's owner sends it once nothing of the edit is out
 *   (a Save out is answered first: an applied Save leaves nothing to cancel). The owner's pump runs from the menu's
 *   timer (live_edit_pump), also after the window closed.
 *
 *   int ub_enc_link(unsigned int op, uint32_t enc, uint32_t flags, const struct ub_enc_choice *offer,
 *                   struct ub_enc_state *out)
 *     op     UB_ENC_QUERY; UB_ENC_SET: the encoding enc (0 Auto) for the offer the caller shows (it must still be
 *            the current ENC_OFFER: session, seq and key), flags UB_ENC_SET_ASKED for the question's answer
 *     out    have (the offer is the current file's, of this engine and playback), rec, server (the engine's
 *            incarnation the offer is of), pending (this UI's SET without an outcome), outcome (the last SET's end:
 *            UB_ENC_OUT_APPLIED, UB_ENC_OUT_REFUSED; UB_ENC_OUT_STALE for any other: overtaken, lost, given up), seq (+1 at
 *            every outcome)
 *     return 0; UB_ENC_UNLINKED; UB_ENC_UNAVAILABLE (a SET while one is pending, the link not up): out untouched */
#ifndef UB_SUBTITLES_UI_LINKS_H
#define UB_SUBTITLES_UI_LINKS_H
#include <stdint.h>
#include "features/subtitles/model/subtitle_ops.h"
enum { UB_SYNC_QUERY, UB_SYNC_BEGIN, UB_SYNC_PREVIEW, UB_SYNC_COMMIT, UB_SYNC_CANCEL, UB_SYNC_LINE };
#define UB_SYNC_CAP_EDIT 1u    /* the core applies and saves D: the window edits */
#define UB_SYNC_CAP_LINES 2u   /* a cue index: Last / Next line now */
#define UB_SYNC_UNLINKED (-1)
#define UB_SYNC_UNAVAILABLE (-2)
struct ub_sync_state { int ms; unsigned int gen,caps; int pending,refused,not_saved,unconfirmed,lost,retry; };
enum { UB_ENC_QUERY, UB_ENC_SET };
#define UB_ENC_UNLINKED (-1)
#define UB_ENC_UNAVAILABLE (-2)
struct ub_enc_state { int have; struct ub_enc_choice rec; uint32_t server; int pending; uint32_t outcome,seq; };
enum { UB_ENC_OUT_APPLIED=1, UB_ENC_OUT_REFUSED=2, UB_ENC_OUT_STALE=3 };   /* outcome: the bus's APPLIED, REFUSED, STALE */
#ifndef UB_SYNC_LINK_CORE
#define UB_SYNC_LINK_CORE ub_sync_link_core
#define UB_SUBTITLE_SYNC_CORE 1   /* live_edit.c defines it */
#endif
#ifndef UB_ENC_LINK_CORE
#define UB_ENC_LINK_CORE ub_enc_link_core
#define UB_SUBTITLE_ENC_CORE 1    /* sub_link.c defines it */
#endif
#pragma GCC visibility push(hidden)
int UB_SYNC_LINK_CORE(unsigned int op,int value,struct ub_sync_state *out);
int UB_ENC_LINK_CORE(unsigned int op,uint32_t enc,uint32_t flags,const struct ub_enc_choice *offer,struct ub_enc_state *out);
#pragma GCC visibility pop
static inline int ub_sync_link(unsigned int op,int value,struct ub_sync_state *out){return UB_SYNC_LINK_CORE(op,value,out);}
static inline int ub_enc_link(unsigned int op,uint32_t enc,uint32_t flags,const struct ub_enc_choice *offer,struct ub_enc_state *out){
 return UB_ENC_LINK_CORE(op,enc,flags,offer,out);
}
#endif
