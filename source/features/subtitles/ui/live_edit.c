/* apl_dispsrv's one live-edit owner (live_edit.h), with Helper's modules, and the Synchronization window's core
 * behind links.h (ub_sync_link_core). GTK main thread only.
 *
 * The record and its derived phases (nothing else is stored):
 *   IDLE        no record
 *   BEGIN_OUT   out op BEGIN: not admitted yet
 *   OWNED       admitted, nothing out, not closing
 *   OP_OUT      out op PREVIEW or LINE
 *   COMMIT_OUT  out op COMMIT (admitted: DEFERRED until the save's receipt)
 *   OWED        closing, nothing out (the link not ready, or the send refused locally): the CANCEL goes at a pump
 *   CANCEL_OUT  closing, out op CANCEL
 * Every final outcome of the out op is reduced by le_reduce (by op, ticket state and result): the record ends only on
 * evidence that bdplay holds no edit of ours under this id (or holds a COMMIT that ends by itself), or on the stated
 * CANCEL exception (live_edit.h). An end while closing reduces as usual; if ownership did not end, the CANCEL goes.
 *
 * bdplay's answers this relies on (hosts/bdplay/controller.c, the edit ops; same build at both ends):
 *   any op REFUSED(UB_SUB_E_PLAYBACK) or REFUSED(UB_STALE): the edit is not ours any more (another playback, another
 *     edit, a new source); a PREVIEW of ours that the life's end left is reverted by the controller's next settle
 *   BEGIN DONE carries the admitted value (4 bytes: D, or the base level's percent); BUSY past the give-up is
 *     ABANDONED (another edit runs); REFUSED(UB_NO_ENGINE) no subtitle or no brightness
 *   COMMIT REFUSED(UB_SUB_E_LAG) value not the previewed one, REFUSED(UB_NO_ENGINE) brightness not ready,
 *     REFUSED(UB_IO_ERROR) no engage link: the PREVIEW stays; COMMIT's only receipt outcome is APPLIED
 *   LINE's receipts never end the edit (the 2 s timeout ends the question; ABORTED may leave the edit as it was)
 *   CANCEL DONE ends it; a GREEN CANCEL fails only with UB_NO_ENGINE, which ends it
 * The bus (platform/bus/client.c): a QUEUED op given up, and a BUSY one past its give-up, is ABANDONED (not admitted);
 * an answer that cannot be known is LOST; a new server incarnation LOSTs every open ticket. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "features/subtitles/ui/live_edit.h"
#include "features/subtitles/ui/sub_link.h"
#include "features/subtitles/ui/links.h"   /* sub_link.h brings the bus's ticket states (platform/bus/bus.h) */
#include "platform/log/log.h"

#define LE_GIVE_UP_LONG_MS 5000u   /* BEGIN and COMMIT: BUSY while another edit or a LINE holds the slot */
#define LE_GIVE_UP_MS 2000u        /* PREVIEW, LINE, CANCEL */
#define LE_CANCEL_REFUSALS 2u      /* unexpected CANCEL refusals of one edit before it ends (as bdplay's own cap) */
#define LE_SYNC_LIMIT_MS 300000    /* D's range (sync_offset.h) */
enum { LE_OPEN = 0, LE_END = 1, LE_BEGIN_LOST = 2 };   /* closing */

static struct {
 uint32_t ids;   /* the last edit id this process named (never 0) */
 struct {
  uint32_t id, param, epoch, server;   /* the edit; the playback (STATUS play_gen) and engine incarnation it was begun in */
  int admitted;                        /* BEGIN answered DONE, or LOST (admitted or not: its CANCEL decides) */
  uint16_t out_op; uint32_t out_ticket; int32_t out_value;   /* the one op without its final outcome */
  int32_t value; int conf;             /* the value as the owner knows it; bdplay is known to hold exactly it */
  int set_early;                       /* a value set while BEGIN was out wins over the admitted one */
  int want_preview, want_line, want_commit, line_dir;
  int closing;                         /* LE_END, LE_BEGIN_LOST: a CANCEL goes once nothing is out */
  unsigned cancel_refusals;            /* unexpected CANCEL refusals of this id */
  int refused; int32_t refused_result; /* the last OK did not save; the edit stays (OK may save again) */
 } r;
 struct { uint32_t id; int end; int32_t value, result, detail; } last[UB_LIVE_END];   /* per param: the edit that ended last */
 uint32_t sync_id;   /* the Synchronization window's edit (ub_sync_link_core); 0 none */
 int pumping;        /* live_edit_pump runs: a pump that would run inside it (nothing does today) is skipped */
} le;

static const char *le_param(uint32_t p) {
 switch ((enum ub_sub_live_param)p) {
 case UB_LIVE_BRIGHTNESS: return "brightness";
 case UB_LIVE_SYNC: return "sync";
 case UB_LIVE_END: break;
 }
 return "?";
}
static const char *le_opname(uint16_t op) {
 return op == UB_SUB_EDIT_BEGIN ? "BEGIN" : op == UB_SUB_EDIT_PREVIEW ? "PREVIEW" : op == UB_SUB_EDIT_LINE ? "LINE" :
        op == UB_SUB_EDIT_COMMIT ? "COMMIT" : "CANCEL";
}
static const char *le_endname(int end) {
 static const char *const n[] = {"", "saved", "not saved", "unconfirmed", "cancelled", "begin again", "lost", "closed"};
 return end >= 0 && end <= UB_EDIT_END_CLOSED ? n[end] : "?";
}
/* a ticket's state that may still change (bus.h: QUEUED, SENT; DEFERRED and UNKNOWN until the receipt or LOST) */
static int le_open(uint8_t s) { return s == UB_BUS_M_QUEUED || s == UB_BUS_M_SENT || s == UB_BUS_M_DEFERRED || s == UB_BUS_M_UNKNOWN; }
/* the edit is not ours any more (subtitle_ops.h: on an edit op, STALE and PLAYBACK always mean that) */
static int le_not_ours(const struct sub_ticket *t) {
 return t->state == UB_BUS_M_REFUSED && (t->result == UB_STALE || t->result == UB_SUB_E_PLAYBACK);
}
/* refused for its bytes: the controller's decoder or checks (UB_BAD_PATH) or the bus server (a negative result);
 * the same request cannot succeed again */
static int le_defect(const struct sub_ticket *t) { return t->state == UB_BUS_M_REFUSED && (t->result == UB_BAD_PATH || t->result < 0); }

/* The record ends: the edit's end kept for its window (last[param]), the out ticket released. An end after the window
 * ended the edit (closing) is CLOSED unless a COMMIT applied it, a CANCEL was answered DONE (CANCELLED) or it is logged
 * (a defect: bdplay may still hold it); a window told its BEGIN was lost keeps LOST. */
static void le_finish(int end, int32_t result, int32_t detail, int logged) {
 uint32_t p = le.r.param < UB_LIVE_END ? le.r.param : 0u;   /* always: BEGIN takes only a known param */
 int applied = end == UB_EDIT_END_SAVED || end == UB_EDIT_END_NOT_SAVED || end == UB_EDIT_END_UNCONFIRMED;
 if (le.r.out_op) sub_link_release(le.r.out_ticket);
 if (le.r.closing == LE_END && !applied && !logged && end != UB_EDIT_END_CANCELLED) end = UB_EDIT_END_CLOSED;
 if (le.r.closing == LE_BEGIN_LOST && !applied) end = UB_EDIT_END_LOST;
 le.last[p].id = le.r.id; le.last[p].end = end; le.last[p].value = le.r.value; le.last[p].result = result; le.last[p].detail = detail;
 (void)ub_log_line("ui", "live edit %u %s: ended %s (result %d, detail %d)", (unsigned)le.r.id, le_param(le.r.param),
                   le_endname(end), (int)result, (int)detail);
 memset(&le.r, 0, sizeof le.r);
}
/* a COMMIT's APPLIED receipt: its detail (sync UB_SYNC_SAVE_*, GREEN UB_SUB_BRIGHT_*) says whether the stick has it */
static int le_save_end(uint32_t param, int32_t d) {
 if (param == UB_LIVE_SYNC) {
  switch ((enum ub_sync_save)d) {
  case UB_SYNC_SAVE_SAVED: case UB_SYNC_SAVE_LATER: return UB_EDIT_END_SAVED;
  case UB_SYNC_SAVE_UNKNOWN: return UB_EDIT_END_UNCONFIRMED;
  case UB_SYNC_SAVE_NONE: case UB_SYNC_SAVE_SAVING: case UB_SYNC_SAVE_NOT_SAVED: case UB_SYNC_SAVE_NO_MEMORY:
  case UB_SYNC_SAVE_STALE: case UB_SYNC_SAVE_END: break;
  }
  return UB_EDIT_END_NOT_SAVED;
 }
 switch ((enum ub_sub_bright)d) {
 case UB_SUB_BRIGHT_SAVED: return UB_EDIT_END_SAVED;
 case UB_SUB_BRIGHT_UNKNOWN: return UB_EDIT_END_UNCONFIRMED;
 case UB_SUB_BRIGHT_ERROR: case UB_SUB_BRIGHT_STALE: case UB_SUB_BRIGHT_END: break;
 }
 return UB_EDIT_END_NOT_SAVED;   /* anything else, an unknown result included: not saved (no positive proof) */
}
/* a refusal only a malformed request gets (le_defect): logged; kept says whether the edit stays */
static void le_refusal_log(uint16_t op, const struct sub_ticket *t, int kept) {
 (void)ub_log_line("ui", "live edit %u %s: %s refused %d%s", (unsigned)le.r.id, le_param(le.r.param), le_opname(op), (int)t->result,
                   kept ? " (edit kept)" : "");
}
/* an OK that did not save: the edit stays the window's, the OK is answered (the window says it, OK may save again) */
static void le_ok_refused(const struct sub_ticket *t) {
 le.r.want_commit = 0; le.r.refused = 1; le.r.refused_result = t->state == UB_BUS_M_REFUSED ? t->result : 0;
}

/* The one evidence reducer: the final outcome t of op (sent with value sent). */
static void le_reduce(uint16_t op, int32_t sent, const struct sub_ticket *t) {
 int done = t->state == UB_BUS_M_DONE;
 switch (op) {
 case UB_SUB_EDIT_BEGIN:
  if (done) {   /* admitted at the value its answer names; GREEN's base level may be one no percent names: not known */
   le.r.admitted = 1;
   if (!le.r.set_early) { le.r.value = t->value; le.r.conf = le.r.param == UB_LIVE_SYNC; }
   return;
  }
  if (t->state == UB_BUS_M_LOST) {   /* admitted or not: unknown; the window is told lost, a CANCEL decides */
   le.r.admitted = 1; le.r.conf = 0;
   if (!le.r.closing) le.r.closing = LE_BEGIN_LOST;
   return;
  }
  if (le_defect(t)) le_refusal_log(op, t, 0);
  /* refused, given up: never admitted (BUSY past the give-up: another edit ran, the window may ask again) */
  le_finish(t->state == UB_BUS_M_ABANDONED ? UB_EDIT_END_RETRY : UB_EDIT_END_LOST, t->state == UB_BUS_M_REFUSED ? t->result : 0, 0, 0);
  return;
 case UB_SUB_EDIT_PREVIEW:
  if (done) { le.r.conf = sent == le.r.value; return; }
  if (le_not_ours(t)) { le_finish(UB_EDIT_END_LOST, t->result, 0, 0); return; }
  /* NO_ENGINE, an unexpected refusal, given up, coalesced, lost: the edit stays, the value is not known to be held */
  if (le_defect(t)) le_refusal_log(op, t, 1);
  le.r.conf = 0;
  if (le.r.want_commit) le_ok_refused(t);
  return;
 case UB_SUB_EDIT_LINE:
  if (le_not_ours(t)) { le_finish(UB_EDIT_END_LOST, t->result, 0, 0); return; }
  if (t->state == UB_BUS_M_TERMINAL && t->outcome == UB_BUS_O_APPLIED) {   /* D is the line's, the edit still ours */
   if (le.r.want_preview) le.r.conf = 0;   /* a newer value was set meanwhile: it goes */
   else { le.r.value = t->value; le.r.conf = 1; }
   return;
  }
  /* no line there, the 2 s timeout, replaced, ABORTED, NO_ENGINE, given up, lost: the edit stays */
  if (le_defect(t)) le_refusal_log(op, t, 1);
  le.r.conf = 0;
  return;
 case UB_SUB_EDIT_COMMIT:
  if (t->state == UB_BUS_M_TERMINAL && t->outcome == UB_BUS_O_APPLIED) { le_finish(le_save_end(le.r.param, t->detail), 0, t->detail, 0); return; }
  if (le_not_ours(t)) { le_finish(UB_EDIT_END_LOST, t->result, 0, 0); return; }
  if (t->state == UB_BUS_M_TERMINAL)   /* no other receipt outcome exists: a defect, the edit kept */
   (void)ub_log_line("ui", "live edit %u %s: COMMIT receipt outcome %u (edit kept)", (unsigned)le.r.id, le_param(le.r.param), (unsigned)t->outcome);
  else if (le_defect(t)) le_refusal_log(op, t, 1);
  /* LAG, NO_ENGINE, IO_ERROR, BUSY past the give-up, lost: not saved, the PREVIEW stays (or the COMMIT runs on and
   * ends by itself; the next op says which) */
  le.r.conf = 0;
  le_ok_refused(t);
  return;
 default:   /* CANCEL */
  if (done) { le_finish(UB_EDIT_END_CANCELLED, 0, 0, 0); return; }   /* the value before the edit is back */
  /* not ours any more, or no engine (a GREEN restore that failed, the edit ended): over, nothing says it went back */
  if (le_not_ours(t) || (t->state == UB_BUS_M_REFUSED && t->result == UB_NO_ENGINE)) { le_finish(UB_EDIT_END_LOST, t->result, 0, 0); return; }
  if (le_defect(t)) {
   (void)ub_log_line("ui", "live edit %u %s: CANCEL refused %d, ended (bdplay may keep the edit until the playback ends)",
                     (unsigned)le.r.id, le_param(le.r.param), (int)t->result);
   le_finish(UB_EDIT_END_LOST, t->result, 0, 1); return;
  }
  if (t->state == UB_BUS_M_REFUSED && ++le.r.cancel_refusals >= LE_CANCEL_REFUSALS) {
   (void)ub_log_line("ui", "live edit %u %s: CANCEL refused %u times (last %d), ended (bdplay may keep the edit until the playback ends)",
                     (unsigned)le.r.id, le_param(le.r.param), le.r.cancel_refusals, (int)t->result);
   le_finish(UB_EDIT_END_LOST, t->result, 0, 1); return;
  }
  return;   /* given up, lost, the first unexpected refusal: owed again (a CANCEL is idempotent: STALE once ended) */
 }
}

/* the link's own state, read at every pump: another engine incarnation holds nothing of ours; a link refused for good
 * ends the record (the refusing server is not the one that admitted the edit: that one exited, or saw our connection
 * end, which reverts the edit). A link that is down for a moment keeps everything: the same bdplay may keep the edit. */
static void le_link_check(void) {
 if (!le.r.id) return;
 if (sub_link_refused()) {
  (void)ub_log_line("ui", "live edit %u %s: the link was refused for good, ended", (unsigned)le.r.id, le_param(le.r.param));
  le_finish(UB_EDIT_END_LOST, 0, 0, 1);
 } else if (sub_link_incarnation() != le.r.server) le_finish(UB_EDIT_END_LOST, 0, 0, 0);
}
/* the out op's final outcome, if it has one */
static void le_settle(void) {
 struct sub_ticket t;
 uint16_t op = le.r.out_op; int32_t sent = le.r.out_value;
 if (!op) return;
 if (!sub_link_ticket(le.r.out_ticket, &t)) { memset(&t, 0, sizeof t); t.state = UB_BUS_M_LOST; }   /* no record of it: unknown */
 else if (le_open(t.state)) return;
 sub_link_release(le.r.out_ticket);
 le.r.out_op = 0; le.r.out_ticket = 0;
 le_reduce(op, sent, &t);
}
/* one op of the edit: 0 out, -1 not sent (the link not ready, no free ticket, the bus's queue full: the want stays) */
static int le_send(uint16_t op, int32_t value) {
 struct ub_sub_edit e; uint8_t b[UB_SUB_EDIT_BYTES]; uint32_t t = 0;
 e.play_gen = le.r.epoch; e.edit = le.r.id; e.param = le.r.param; e.value = value;
 ub_sub_edit_put(b, &e);
 if (sub_link_send(op, b, sizeof b, op == UB_SUB_EDIT_PREVIEW ? ub_sub_edit_key(le.r.id, le.r.param) : 0,
                   op == UB_SUB_EDIT_BEGIN || op == UB_SUB_EDIT_COMMIT ? LE_GIVE_UP_LONG_MS : LE_GIVE_UP_MS, &t)) return -1;
 le.r.out_op = op; le.r.out_ticket = t; le.r.out_value = value;
 return 0;
}
/* the next op, one at a time: the CANCEL a closed window owes; the newest value; a line step; a save of the value
 * bdplay is known to hold, else that value previewed first */
static void le_next(void) {
 if (!le.r.id || le.r.out_op || !le.r.admitted || !sub_link_ready() || sub_link_refused()) return;
 if (le.r.closing) { (void)le_send(UB_SUB_EDIT_CANCEL, 0); return; }
 /* a want is taken before its send and put back if the send is refused: one set again meanwhile stays */
 if (le.r.want_preview) { le.r.want_preview = 0; if (le_send(UB_SUB_EDIT_PREVIEW, le.r.value)) le.r.want_preview = 1; return; }
 if (le.r.want_line) { le.r.want_line = 0; if (le_send(UB_SUB_EDIT_LINE, le.r.line_dir)) le.r.want_line = 1; return; }
 if (!le.r.want_commit) return;
 if (!le.r.conf) { (void)le_send(UB_SUB_EDIT_PREVIEW, le.r.value); return; }
 le.r.want_commit = 0; if (le_send(UB_SUB_EDIT_COMMIT, le.r.value)) le.r.want_commit = 1;
}
/* Never nested: sub_link_send drains the bus's events and syncs the GTK loop adapter on this stack; should either ever
 * run owner code (the adapter's deferred tick runs only outside a running adapter, so it does not today), that pump
 * returns at once and the outer one finishes its step; the next tick goes on. */
void live_edit_pump(void) {
 if (le.pumping) return;
 le.pumping = 1;
 le_link_check();
 le_settle();
 le_link_check();
 le_next();
 le.pumping = 0;
}

/* ---- the API (live_edit.h) ---- */
uint32_t ub_edit_begin(uint32_t param) {
 const struct ub_sub_status *s;
 uint32_t id;
 live_edit_pump();
 if (le.r.id || param >= UB_LIVE_END || !sub_link_ready() || sub_link_refused()) return 0;   /* depth 1: BEGIN held */
 s = sub_link_status();   /* a decoded STATUS of this engine incarnation: the playback the edit names */
 if (!s || (param == UB_LIVE_SYNC && !(s->flags & UB_SUB_F_ACTIVE))) return 0;
 if (!++le.ids) le.ids = 1;
 memset(&le.r, 0, sizeof le.r);
 id = le.r.id = le.ids; le.r.param = param; le.r.epoch = s->play_gen; le.r.server = sub_link_incarnation();
 if (le_send(UB_SUB_EDIT_BEGIN, 0)) { memset(&le.r, 0, sizeof le.r); return 0; }
 (void)ub_log_line("ui", "live edit %u %s: BEGIN (playback %u, engine %u)", (unsigned)id, le_param(param), (unsigned)le.r.epoch, (unsigned)le.r.server);
 return id;
}
static int le_mine(uint32_t id) { return id && id == le.r.id && !le.r.closing; }
int ub_edit_set(uint32_t id, int32_t value) {
 if (!le_mine(id)) return -1;
 le.r.value = value; le.r.conf = 0; le.r.want_preview = 1; le.r.refused = 0;
 if (!le.r.admitted) le.r.set_early = 1;
 live_edit_pump();
 return 0;
}
int ub_edit_line(uint32_t id, int dir) {
 if (!le_mine(id) || !le.r.admitted || le.r.param != UB_LIVE_SYNC || (dir != -1 && dir != 1)) return -1;
 le.r.want_line = 1; le.r.line_dir = dir; le.r.refused = 0;
 live_edit_pump();
 return 0;
}
int ub_edit_commit(uint32_t id) {
 if (!le_mine(id)) return -1;
 le.r.want_commit = 1; le.r.refused = 0;
 live_edit_pump();
 return 0;
}
void ub_edit_end(uint32_t param, uint32_t id) {
 if (id && id == le.r.id && param == le.r.param && !le.r.closing) {
  le.r.closing = LE_END;
  le.r.want_preview = le.r.want_line = le.r.want_commit = 0; le.r.refused = 0;
 }
 live_edit_pump();
}
int ub_edit_query(uint32_t id, struct ub_edit_q *q) {
 memset(q, 0, sizeof *q);
 if (id && id == le.r.id) {
  q->value = le.r.value;
  if (le.r.closing == LE_BEGIN_LOST) { q->state = UB_EDIT_S_ENDED; q->end = UB_EDIT_END_LOST; return 1; }
  q->state = le.r.closing ? UB_EDIT_S_CLOSING : le.r.admitted ? UB_EDIT_S_OWNED : UB_EDIT_S_BEGIN;
  q->pending = le.r.out_op || le.r.want_preview || le.r.want_line || le.r.want_commit || !le.r.admitted;
  q->commit = le.r.want_commit || le.r.out_op == UB_SUB_EDIT_COMMIT;
  q->saving = le.r.out_op == UB_SUB_EDIT_COMMIT;
  q->refused = le.r.refused; q->result = le.r.refused_result;
  q->epoch = le.r.epoch;
  return 1;
 }
 for (unsigned p = 0; p < UB_LIVE_END; p++)
  if (id && le.last[p].id == id) {
   q->state = UB_EDIT_S_ENDED; q->end = le.last[p].end; q->value = le.last[p].value;
   q->result = le.last[p].result; q->detail = le.last[p].detail;
   return 1;
  }
 q->state = UB_EDIT_S_ENDED; q->end = UB_EDIT_END_LOST;
 return 0;
}

/* ---- the Synchronization window's core (links.h ub_sync_link): the owner's edit of D ----
 * Answers from the record whenever the window has one, whatever STATUS is; STATUS only for what is shown without an
 * edit (D, LINES) and for the newer-playback check. A CANCEL is recorded before anything else is looked at. */
#ifdef UB_SUBTITLE_SYNC_CORE
static int le_sync_owned(void) { struct ub_edit_q q; return le.sync_id && ub_edit_query(le.sync_id, &q) && q.state == UB_EDIT_S_OWNED; }   /* after a pump */
int ub_sync_link_core(unsigned int op, int value, struct ub_sync_state *out) {
 const struct ub_sub_status *s;
 struct ub_edit_q q;
 if (op == UB_SYNC_CANCEL) { if (le.sync_id) ub_edit_end(UB_LIVE_SYNC, le.sync_id); le.sync_id = 0; }
 live_edit_pump();   /* the answer reflects every outcome taken so far */
 switch (op) {
 case UB_SYNC_QUERY: case UB_SYNC_CANCEL: break;
 case UB_SYNC_BEGIN:
  if (le.sync_id && le.sync_id == le.r.id) break;   /* the window's edit is still open: never a second one */
  le.sync_id = ub_edit_begin(UB_LIVE_SYNC);   /* 0: held, or no subtitle or engine now: the window asks again */
  if (!le.sync_id) return UB_SYNC_UNAVAILABLE;
  break;
 case UB_SYNC_PREVIEW:
  if (value > LE_SYNC_LIMIT_MS || value < -LE_SYNC_LIMIT_MS || !le_sync_owned() || ub_edit_set(le.sync_id, value)) return UB_SYNC_UNAVAILABLE;
  break;
 case UB_SYNC_COMMIT:
  if (!le_sync_owned() || ub_edit_commit(le.sync_id)) return UB_SYNC_UNAVAILABLE;
  break;
 case UB_SYNC_LINE:
  s = sub_link_status();
  if ((value != -1 && value != 1) || !s || !(s->flags & UB_SUB_F_SYNC_LINES) || !le_sync_owned() || ub_edit_line(le.sync_id, value)) return UB_SYNC_UNAVAILABLE;
  break;
 default: return UB_SYNC_UNAVAILABLE;
 }
 s = sub_link_status();
 if (!le.sync_id && !s) return UB_SYNC_UNAVAILABLE;   /* no edit and nothing decoded to show */
 memset(out, 0, sizeof *out);
 if (s) { out->gen = s->sync_gen; if (s->flags & UB_SUB_F_SYNC_LINES) out->caps |= UB_SYNC_CAP_LINES; }
 if (!le.sync_id) {   /* no window edit: D as it applies; an older window's edit still closing is pending */
  out->ms = s->sync_ms;
  out->pending = le.r.id && le.r.param == UB_LIVE_SYNC;
  return 0;
 }
 (void)ub_edit_query(le.sync_id, &q);
 if (q.state == UB_EDIT_S_ENDED) {
  int applied = q.end == UB_EDIT_END_SAVED || q.end == UB_EDIT_END_NOT_SAVED || q.end == UB_EDIT_END_UNCONFIRMED;
  out->ms = applied || !s ? q.value : s->sync_ms;
  out->not_saved = q.end == UB_EDIT_END_NOT_SAVED; out->unconfirmed = q.end == UB_EDIT_END_UNCONFIRMED;
  out->retry = q.end == UB_EDIT_END_RETRY;
  out->lost = !applied && !out->retry;
  return 0;
 }
 out->ms = q.state == UB_EDIT_S_BEGIN && s ? s->sync_ms : q.value;
 out->pending = q.pending || q.state != UB_EDIT_S_OWNED;
 if (q.state == UB_EDIT_S_OWNED) {
  out->caps |= UB_SYNC_CAP_EDIT; out->refused = q.refused;
  /* positive evidence the edit is over: a decoded STATUS of this engine shows a newer playback (its CANCEL then
   * says PLAYBACK) */
  if (s && s->play_gen != q.epoch) { out->lost = 1; out->caps &= ~UB_SYNC_CAP_EDIT; }
 }
 return 0;
}
#endif

#ifdef UB_HOST_TEST
void live_edit_test_reset(void) { memset(&le, 0, sizeof le); }
#endif
