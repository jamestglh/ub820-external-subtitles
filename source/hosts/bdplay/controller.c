/* The subtitle controller of apl_meda_bdplay with Helper (1.82 and 1.85): the one owner of Helper's
 * subtitle state in this process. One external-subtitle engine:
 * Helper's TEXT prepares a .srt, PGS a .sup (features/subtitles/engines/engines.h), and the one presenter
 * (hosts/bdplay/present/) shows the engine's session the controller binds to it. The
 * firmware's ESL never draws: its session entries (Open, Draw, Close, session end, Set_Attr, Set_DisplayMode) are
 * hooked (lifecycle.c, hooks.c) for the playback lifecycle and the player's own settings, and the originals are
 * never called.
 *
 * Its thread (ub_ctl_main) is the only one that runs this unit's code on its state: on
 * every wake it acts on the life record first (it settles what it holds of an ended generation, ctl_settle, and claims and
 * decides the natural Open's job once), takes the hooks' posts, then serves its two bus endpoints:
 * bdplay.sock's SUBTITLE server and its engage.sock client, both pulled in its one poll() loop.
 * Other threads reach it only by posts (ub_ctl_wake) and read the two atomics it publishes
 * (ub_ctl_engine, ub_ctl_subtitle_live). No lock of its own: the gate, the settings lock and the controller lock
 * went with the hooks' direct calls. */
#define _GNU_SOURCE
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <errno.h>
#include <sys/stat.h>
#include <poll.h>
#include "hosts/bdplay/bdplay.h"
#pragma GCC visibility push(hidden)   /* the frozen header's functions: bdplay's own, no dynamic symbol */
#include "hosts/bdplay/lifecycle.h"
#pragma GCC visibility pop
#include "hosts/bdplay/io.h"
#include "hosts/bdplay/ufs_gate.h"   /* the engines' and the closing check's way into libufs */
#include "platform/os/payload_time.h"
#include "platform/os/precision_wake.h"
#include "features/subtitles/model/brightness_scale.h"   /* the percent scale */
#include "features/subtitles/model/style_wire.h"         /* STYLE_GREEN_COMMIT's body */
#include "platform/store/store_wire.h"   /* the store's commit header and vocabulary (engage's SUBMEM and ENCODINGS) */
#include "features/subtitles/model/set_attr_record.h"
#include "features/subtitles/model/sync_offset.h"
#include "features/subtitles/model/subtitle_ops.h"   /* the SUBTITLE vocabulary (both ends) */
#include "features/subtitles/model/subtitle_why.h"   /* a refusal's words, the picker's too */
#include "hosts/bdplay/present/present.h"
#include "platform/log/log.h"
#include "lib/subtext/include/ub_subtext.h"
#include "platform/bus/bus.h"   /* bdplay.sock and engage.sock: this unit alone */
#include "platform/bus/blob.h"  /* the STYLE topic's documents: read here, handed to TEXT */
#include "platform/bus/ops.h"
#include "features/subtitles/model/bdplay_wire.h"
#include "features/subtitles/model/subtitle_wire.h"
#include "hosts/bdplay/sub_state.h"
/* the subtitle text level (0..255: Classic's fill grey, PGS's colour scale) */
#define UB_TEXT_LEVEL_MAX 255u
#define UB_TEXT_LEVEL_DEFAULT 255u
_Static_assert((int)UB_ENGINE_TEXT==(int)UB_RECOVER_TEXT&&(int)UB_ENGINE_PGS==(int)UB_RECOVER_PGS,"an engine's id is STATUS's recovery engine");

#ifndef UB_HOST_TEST
/* PGS and TEXT: the firmware's own libufs, through the one gate (ufs_gate.h) */
/* the engines' platform: libufs, the observer's MOC reader and snapshot, the clock thread's snapshot of the
 * current playback, the presenter's grid */
static const struct ub_pgs_platform pgs_platform={
 ub_bd_ufs_init,ub_bd_ufs_open,ub_bd_ufs_read,ub_bd_ufs_seek,ub_bd_ufs_close,ub_hrt_moc_get,ub_hrt_obs_read,ub_clock_read,ub_hrt_next_vsync
};
/* TEXT mode's loader: libdl is in apl_meda_bdplay's DT_NEEDED;
 * called only from the TEXT producer thread. */
extern void *dlopen(const char *,int);
extern void *dlsym(void *,const char *);
extern char *dlerror(void);
static void *text_dl_open(const char *p){return dlopen(p,0x002|0x1000);} /* RTLD_NOW | RTLD_NODELETE (RTLD_LOCAL is 0) */
static void *text_dl_sym(void *h,const char *n){return dlsym(h,n);}      /* h 0 = RTLD_DEFAULT */
static const char *text_dl_error(void){return dlerror();}
/* TEXT's completion of a choice (its thread, under TEXT's control lock): the playback the request was admitted in is
 * live now (one acquire load of the life record's published word; no life_lock under TEXT's lock) */
static int text_live(uint32_t gen){return gen&&ub_life_live_gen()==gen;}
static const struct ub_text_platform text_platform={text_dl_open,text_dl_sym,text_dl_error,text_live};
#endif

#define UB_SYNC_COMMIT_WAIT_MS 25000u   /* a sync COMMIT's own UNKNOWN: before the bus's SAVE deadline */
#define UB_BRIGHT_SAVE_WAIT_MS 25000u   /* a brightness COMMIT's own UNKNOWN, before the bus's SAVE deadline (UB_SUB_DEFER_SAVE_MS) would expire it */
/* a source path as the firmware's Open gives it (up to 0x400 bytes) */
#define UB_SOURCE_BYTES 1024u
/* ---- requests and transactions (bdplay.sock) ----------------------
 * A request is one decoded SUBTITLE mutation or listing (subtitle_wire.h): its op (UB_SUB_*), its id (the bus seq of
 * its session; tests number their own), the playback generation it names and its sender (bus session, pid).
 * Every request taken ends in exactly one answer: at once (the bus's DONE / REFUSED / BUSY, from process()'s
 * result), or, for an operation that ends later (a SELECT until its file is read, a line question, a COMMIT and its
 * save, an encoding's re-read), one terminal receipt settled through the ref the bus gave at its DEFERRED admission.
 * The txn keeps that identity until then. The controller keeps its last UB_SUB_RECEIPTS answers and
 * receipts as a diagnostic ring (engage ctl dump bdplay; the tests'). */
struct txn { uint32_t id,op,session,pid; struct ub_bus_ref ref; };
/* The scope of an admitted operation: bound once, at its admission (ctl_admit, ctl_bind, a natural
 * Open's claim), copied into the record that waits, and checked by each function that makes the operation's effect
 * (ctl_check). gen: the playback it belongs to (0: none); epoch: the STATUS play_gen of then; job: a natural Open not yet
 * decided by ub_life_decide_open, its job's generation (its liveness is the job's, its due the hook's deadline); due: the
 * one absolute deadline (low 32 bits of monotonic ms, valid iff timed), never reset (a RESTORE adds UB_RESTORE_EXTRA_MS
 * once); disc: the playback's disc once known ("" none: nothing per disc is learned). A child (the hint wait, the
 * CP_ENC lookup) is its parent's scope with a nearer due; its expiry is the parent's fallback. late: born late (a child
 * bound when the clock could not be read): past its due from the start, whatever the clock says later. */
struct ctl_scope { uint32_t gen,epoch,job,due,timed,late; char disc[33]; };
#define UB_ENC_QUEUE 16u   /* the file keys whose encoding this process chose (re-staged after a LOST) */
enum { SM_CUR, SM_PREV, SM_NONE, SM_LATE };   /* whose facts a SUBMEM stage in flight carries: the current disc's, the
                                                 * previous disc's, a given-up disc's, the late sync save's own unit */

/* ---- the controller's state ----------------------------------------------------------
 * Every Helper state of apl_meda_bdplay that the controller owns lives here; the other owners keep theirs in
 * their own units (the lifecycle's, the clock thread's, the listings', the presenter's runtime, the engines'
 * control blocks). No bare static state; the tests reset it by one assignment (ub_ctl_test_reset). */
struct ub_bdplay_ctx {
 struct ub_sub_state state;
 /* The playback this controller serves: the generation it adopted from the life record (the natural Open's job
  * it claimed, or a playback ACTIVE without one) and whether all its work was settled (SessionEnd, a Close,
  * a newer Open). 0: none yet. */
 uint32_t gen,gen_done;
 /* the start: the first listing waits for a start-up hint (its start folder) up to UB_FIRST_LIST_WAIT_MS without
  * blocking the life record (first_done: the first listing ran) */
 uint32_t first_done;uint64_t started_ms;
 /* preferred_enabled: the display intent; menu_asked: a menu request came (the start folder's late re-listing
  * waits for none); cat_dirty, offer_seen: the CATALOGUE and ENC_OFFER topics to publish */
 uint32_t initialized, menu_asked, preferred_enabled, status_dirty, explicit_selection, cat_dirty, offer_seen;
 struct { uint32_t gen,session,seq; } offer_pub;   /* the ENC_OFFER identity last marked */
 /* The subtitle settings Helper keeps: the fields of the player's Set_Attr
 * records (set_attr_record.h) as the engine that held the subtitle took them,
 * in every mode, so an engine switch hands over the settings of now and not a
 * play_dat byte the player has not written yet (it writes play_dat after its
 * Set_Attr). mask: the fields known (bit = field index) since this session's
 * Open, which forgets them; the player's whole record after each Open fills
 * them. gen: bumped by every change. The hooks' Set_Attr records are applied on this thread between two
 * steps of the controller (hook_drain), so no OPTIONS change falls inside a switch. */
 struct { int32_t rec[5]; uint32_t mask, gen; } settings;
 /* The subtitle pair in play_dat (b0 position, b2 size), which the player's Subtitle Settings show and step from:
  * the file's (hpos, hsize) while playback gen has a file and the viewer's intent is On, else the player's own
  * (ppos, psize: as the start write found them, where stock left the disc's own subtitles; taken again at each On).
  * The swap runs during playback, after apl_bdv's playback-start read of play_dat (ub_playdat_pair: on the player
  * it moved the rows, not the disc's own subtitles); the end puts the player's pair back for the next disc
  * (pair_step, or that Open's start write). valid: a
  * file's start write was made for gen, or the player's pair is still to be put back after it (its end, or another
  * Open before that); held: play_dat holds the file's pair; ready: stock's post-Open read (0x1894c, the whole
  * Set_Attr record) took the file's pair to TEXT, or UB_PAIR_READ_MS passed since the write (at): the file's pair
  * leaves only then. */
 struct { uint32_t valid,gen,held,ready,at; int8_t hpos,ppos; uint8_t hsize,psize; } pair;
 /* Helper's synchronization offset D (sync_offset.h): one value in ms for every engine and
 * every engine switch, owned here; the engines get it through sync_push_own. A sequence
 * lock: the one writer (sync_store, this thread)
 * makes sync_gen odd, stores the ms, makes it even; a reader on another thread
 * takes a pair whose gen is even and the same before and after (sync_read). */
 volatile int32_t sync_ms;
 /* the Synchronization window's live edit of D is open (BEGIN to its COMMIT's
 * end or CANCEL): its owner, not the player's own row, edits D.
 * The edit's own lifetime, no file: a marker file could outlive the
 * window */
 volatile uint32_t sync_window;
 /* the source D belongs to; a successful open of another one resets D
 * (sync_follow_source) */
 char sync_source[1024u];
 /* the disc memory's entry for this playback as the helper keeps it
 * (from the hint, then this process's own selections and commits) */
 struct { char path[UB_SUB_PATH_BYTES]; int32_t ms; uint32_t active; } sync_memory;
 struct {
 unsigned seed_ok,seed_pending,fault;   /* seed: the level engage's hint gave this process (known bit3) */
 uint32_t phase,id,epoch,owner,owner_session;   /* the edit (its client's id) belongs to (owner_session, id) */
 uint32_t base_color,base_level,base_desired,cancel_failures;
 uint32_t commit_seq,commit_epoch,commit_percent,commit_level;
 /* the live edit's parameter (protocol.h UB_LIVE_*): the brightness fields
  * above, or D (sync_base: D at BEGIN; edit_source: the file it edits) */
 uint32_t param;
 int32_t sync_base;
 char edit_source[UB_SUB_PATH_BYTES];
 } brightness;
 char current_path[UB_SOURCE_BYTES];
 /* the file last read by its engine: what a failed replacement goes back to, and the only
 * source a synchronization save may name */
 char committed_path[UB_SOURCE_BYTES];
 /* the last file chosen in this process that was read (a USER candidate's READY): what the
 * next playback's Open shows instead of the disc memory and sub.srt */
 char chosen_path[UB_SOURCE_BYTES];
 /* First folder of the browser in this process (helper hint), else /mnt/usb/sub. */
 char hint_start_dir[UB_SUB_PATH_BYTES];
 /* Disc memory (helper hint): the file remembered for this disc replaces the
 * player's own sub.srt Open; its sync/charcode are already in play_dat.
 * Cleared when it fails (the rule: the notice, no subtitles, never sub.srt). */
 char hint_autoload[UB_SOURCE_BYTES]; /* holds <=UB_SUB_PATH_BYTES */
 /* listed_without_hint: the first listing ran before any start-up hint (its folder lists once more when one comes) */
 uint32_t listed_without_hint;
 /* engage.sock's link as the last LINK event said (UB_LINK_NONE: no endpoint) and the start-up hint: one
  * query in flight (ticket, the generation and flags it asked), one pending slot, the last hint taken (held, for
  * held_gen) and the generation an answer said "no hint" for (none_gen) */
 uint32_t link_state,loop_fault;
 /* STATUS bodies this process rendered that its own reader refuses (a writer/reader drift): logged once */
 uint32_t status_bad;
 struct ub_bus_peer link_server;   /* the engage incarnation of the last READY: the STYLE documents' publisher */
 struct { uint32_t ticket,flight_gen,flight_flags,pend,pend_gen,pend_flags,held,held_gen,none,none_gen; struct ub_bdplay_hint h; } hint;
 /* engage's STYLE topic: the newest snapshot (want: not handed to TEXT yet), the pair TEXT
  * has (have: its key and Classic's values), a failed read's retry time and the key it was logged for; Classic's
  * saved height as the env tick last applied it (pos_seen 0: none yet, the first is the film's own) */
 struct { struct ub_style_topic t;struct ub_bus_peer peer;uint32_t want,have,epoch,generation,retry_at,fail_epoch,fail_gen,pos_seen;int32_t fp,pos,pos_last; } style;
 /* the Subtitle Configurator's preview (ROOM_* on bdplay.sock): the room is the session (and its peer's
  * incarnation) whose latest ROOM_PREVIEW was admitted (live), seq the highest preview or Stop seq of that session
  * (kept after a Stop or its connection's end, forgotten when the process is gone), and req: this controller's number
  * for the live picture, bound at admission and never repeated (req_next); TEXT's view for the room (ROOM_ENGINE) and
  * the last picture TEXT drew of the live request (ROOM_SHOWN) as published, with the count of TEXT's record seen */
 struct { uint32_t live,session,seq,req,req_next,shown_count;struct ub_bus_peer peer;struct ub_text_room_facts engine;struct ub_sub_room_shown shown; } room;
 /* The remembered file failed to open in this process (its notice, no subtitles). Open runs before the
 * worker's first listing, whose message would hide the notice. */
 uint32_t hint_failed;
 const struct sub_engine *volatile eng;
 /* an engine runs, as the hooks answer it (0, else 3): published at the end of each of the
  * controller's steps, so a switch inside one (the old engine stopped, the new one started) is not seen */
 volatile uint32_t engine_present;
 /* ---- the presenter's binding (the controller's side) ----
 * pres_bind_seq: the bind_ids this process issues (they never repeat, so they are unique within every
 * playback, whatever the engines' own session numbers); pres_bound, pres_bound_gen: the binding of the
 * running engine's session and the playback it was attached for (0 none); pres_shown: the display intent
 * the presenter was told for it (the viewer's intent within the firmware's switch; no engine keeps a
 * display flag of its own). Every change of them, and the register writes that go with it,
 * on this thread, so the display hook's post, the controller's display command and its binding changes never
 * interleave; pres_shown is read on other threads (atomic). */
 uint32_t pres_bind_seq,pres_bound,pres_bound_gen;
 volatile uint32_t pres_shown;
 /* The display intent for the disc memory: known once the
 * Open read play_dat b5 or a control set it. Only the VIEWER's choices are kept for the disc:
 * a SELECT, RED and the Helper page (UB_SUB_ON / OFF), the OPTIONS
 * popup's External row (stock 0x18544, hooked: ub_hook_srt_toggle). Each is the
 * disc's fact when it is accepted, under its own scope's disc (fact_display; the helper keeps
 * the newest for the disc). The firmware's own switches (0x14370 from STOP / PLAY in 0x15c8c,
 * the media stop in 0x184ac, the play-info notice, the session end) change the engine's
 * display, never the intent, and are never kept. */
 volatile uint32_t display_known;
 struct ub_enc_choice enc_rec;   /* TEXT's latest encoding record (ENC_OFFER), copied when its seq moves */
 struct txn txn_now;   /* the request process() works on (id 0: the player's own Open, a retry) */
 uint32_t user_open_gen;                /* +1 when a SELECT / RELOAD's file was read (its receipt APPLIED) */
 struct { int held;uint32_t e,g,user_gen;char path[1024]; } recovery;   /* the recovery state */
 struct txn commit_txn;   /* an EDIT_COMMIT (sync or brightness): its receipt when its save ends */
 /* sync_source_gen: +1 at every change of source; a save updates the memory's mirror only while the source it was
  * made for is still current */
 uint32_t sync_source_gen;
 uint32_t sync_b3_gen;
 /* line_q: the question out, with what it was asked in: the engine (1 TEXT, 2
 * PGS) and its session, the edit, the file (sync_source_gen) and D (gen); its scope (UB_LINE_WAIT_MS) */
 struct { uint32_t seq,gen,engine,session,edit,source_gen;int dir;struct ctl_scope scope;struct txn txn; } line_q;
 uint32_t line_seq_next;
 /* the listing in flight on the io thread: its ticket (0 none), the request it answers
 * (txn, whose header is written only with the answer; none for the start-up listing), its kind, and the
 * playback it was asked in (the status epoch and life_stamp, checked at publication) */
 struct { uint32_t ticket;struct txn txn;int kind;uint32_t epoch;uint64_t stamp; } list_q;
 uint32_t io_ticket;   /* the io jobs' tickets (never 0) */
 /* GREEN's save on engage (STYLE_GREEN_COMMIT): queued (want, its body), open at engage
  * (ticket, the edit it was sent for), and the result engage gave that edit (UB_SUB_BRIGHT_*, -1 none yet); the COMMIT's
 * scope (UB_BRIGHT_SAVE_WAIT_MS: its first submission and its result in time) */
 struct { uint32_t want,ticket,edit,sent_edit,admitted;int32_t result;struct ub_style_green body;struct ctl_scope scope; } green;
 /* the reason of the last refusal of a file (UB_SUBTITLE_WHY_*, 0 none): a SELECT / RELOAD
 * refused at once carries it in its receipt */
 uint32_t refuse_why;
 /* the candidate: its phase (NONE, PROBING on the io thread, LOADING), origin, the
 * request it answers (txn) and its scope (the request's, the retry's, or a natural Open's job until its decision),
 * the previous file and its D; the natural Open's claim time (its own deadline after the decision: claim +
 * UB_LOAD_DEADLINE_MS) and the player's file it falls back to; the failed session a return or a retry came from
 * (fail_e, fail_g); t0: its start, for its log lines */
 struct {
 int phase,origin,retried,saved_on,claim_ok;unsigned kind;uint32_t why,ticket,claim,t0,fail_e,fail_g;
 int remembered;   /* the natural Open chose the disc's remembered file: its failure is the notice, never another file */
 int reprobed;   /* this path's probe was refused for a transient reason and probed once more (a new path clears it) */
 struct ctl_scope scope,hint;   /* hint: the natural Open's wait for its start-up hint, a child of the job (CP_HINT) */
 /* CP_ENC: the file's key from its probe (keyed), the lookup's id (enc_id: the probe's ticket), its bound (enc:
  * a child of the candidate), whether its STORE_GET was asked, and what it found (enc_have, enc_value: handed to TEXT
  * at the start) */
 int keyed,enc_asked,enc_have;uint32_t enc_id,enc_value;unsigned char key[32];struct ctl_scope enc;
 /* the natural Open's start bytes from its hint, written to play_dat only at its decision (open_start_write) */
 struct { int valid,on; int8_t position,sync; uint8_t size,code; } start;
 const struct sub_engine *e;uint32_t session;
 struct txn txn;
 /* the player's row edit of D for this candidate's file while it loads: recorded at its READY for the disc of the row's
  * own scope, dropped (said) if the file never opens */
 struct { int on;int32_t ms;uint32_t source_gen;struct ctl_scope s; } row;
 char path[UB_SOURCE_BYTES];
 struct { int valid;int32_t d;char path[UB_SOURCE_BYTES]; } prev;
 } cand;
 /* the bound engine's session is the committed source (set when a candidate commits, cleared when an engine
  * stops or a new one starts: J3); the firmware's display switch */
 uint32_t cur_committed,fw_allowed;
 /* the committed file's content as last seen (a later TRUNCATED or PARTIAL is a status
 * change, never the receipt's): its engine session and enum ub_content */
 struct { uint32_t session,content; } committed_content;
 /* controller tick: an engine's session that failed for good (its window,
 * its file; ub_engine_now.failed, scoped to its generation): the same file is reopened
 * silently once, keeping D and the display choice; a retry that fails too ends
 * in the recovery state (the picker's notice), never in a second retry; no
 * retry while playback ends or once the file was replaced. The recovery state
 * stays until the file is chosen again (a SELECT / RELOAD that opens), another
 * file, or the session's end. TEXT and PGS alike: one owner. The retry is a
 * candidate (CAND_RETRY, already retried): it commits when read, and its own
 * failure there ends without another retry (the retry_session check here
 * catches a failure after it was read). */
 uint32_t retry_engine,retry_session;   /* the session our own retry opened (or that failed it) */
 struct { struct txn txn;uint32_t ticket,enc,flags;struct ctl_scope scope;unsigned char key[32];const struct sub_engine *e; } enc_q;
 /* ---- this process's facts for engage's SUBMEM and ENCODINGS owners ----
  * sm (SUBMEM): disc, the disc id of generation disc_gen from that generation's hint ("" none, nothing per disc is
  * staged; read only where a scope is bound); all, every unit this process changed with its latest value (what a
  * re-stage sends); pend, the units not staged since; urgent, the next stage NOW (a playback's end); seq, the durable
  * seq of the domain (one space for STAGE and COMMIT, never reset); the stage in flight (ticket, its bits); the user's
  * sync COMMIT: want (queued, not sent: its edit, file and D), its scope (its disc and its 25 s), ticket (open at
  * engage until its terminal answer: a second COMMIT is never sent behind it, the client being stop-and-wait), and the
  * outcome it reported for its edit (save, reason, media_gen). A fact goes only to the record whose disc_id is its
  * scope's disc (fact_record).
  * em (ENCODINGS): one entry per file key this process chose (pend: not staged since), the stage in flight.
  * eget: the one STORE_GET(ENCODINGS) out (its bus ticket, the candidate it asks for: CP_ENC). */
 struct {
  char disc[33];uint32_t disc_gen;
  struct ub_submem_delta all;
  uint32_t pend,urgent,seq,stage_ticket,stage_bits,stage_src;   /* stage_src: whose bits are in flight (SM_*) */
  /* the previous disc's facts not yet staged when another disc's playback began: staged first */
  struct { struct ub_submem_delta d;uint32_t pend; } prev;
  /* late: the save not submitted by its due; its unit (scope.disc, path, ms) stays owned here, staged LATER from these
   * fields (the slots' copy is only a mirror); late_superseded: a newer fact for its disc recorded while the unit was
   * unsent (cleared when a new unit is taken): the late unit is then dropped, never sent over that fact */
  struct { uint32_t want,ticket,edit,sent_edit,reason,media_gen,admitted,late,late_superseded;int32_t ms;char path[UB_SUB_PATH_BYTES];struct ctl_scope scope; } commit;
 } sm;
 /* the ending's evidence: end_no the newest ending seen (the life view's ending number);
  * end_pending until every fact held then is admitted by engage (DONE or DEFERRED, never only sent) or never can be;
  * end_failed: a fact refused since the last report (the report says so), or the link refused or none */
 uint32_t end_no,end_pending,end_failed;
 struct { struct { unsigned char key[32];uint32_t enc,flags,pend,used; } k[UB_ENC_QUEUE];uint32_t seq,clock,stage_ticket;int stage_slot; } em;
 struct { uint32_t ticket,for_id; } eget;
 /* The first listing, one request: the helper's start folder, else sub/, else the stick's root; in
 * flight on the io thread (its busy lock retried there for up to UB_FIRST_PENDING_MS) */
 uint32_t first_pending;
 int lines_ready_seen;   /* the last readiness of line now the status carried (sync_tick: a change alone dirties the status) */
 /* the scope of the request being processed (ctl_admit): its playback, its disc and, for a timed
  * op, its one deadline from the admission's clock (read only for a timed op; a failed read refuses it before any
  * effect); copied by the handler into the record that waits; zero outside process() */
 struct ctl_scope adm;
 uint32_t adm_now;   /* the admission's clock sample (a timed op): cand_overtake decides the older candidate's due on it */
 int adm_live;       /* the admission's view: this playback live (an op admitted after E1 too: CANCEL) */
};
/* The fields whose start value is not zero, apart (so that bd, 50 KiB, stays in .bss and out of the payload's
 * image): the controller's wake (fd -1 until its thread opens it: a wake before that is kept by its generation),
 * D's sequence-lock generation (even, 2 at start), the text level, play_dat b3's window (-1: the first tick
 * mirrors b3) and the RED anchor (start90 -1 none). */
struct ub_bdplay_start {
 struct ub_precision_wake wake; /* the controller eventfd: hooks, the lifecycle */
 volatile uint32_t sync_gen;    /* D's sequence-lock generation (see sync_ms above) */
 unsigned text_level;
 int sync_b3_window;
 /* the RED anchor: the start of the line the last RED applied, for the D, the edit and the engine session
  * that RED left */
 struct { int64_t start90;uint32_t gen,edit,engine,session; } line_anchor;
};
#define UB_BDPLAY_START_INIT {{-1,0},2,UB_TEXT_LEVEL_DEFAULT,-1,{-1,0,0,0,0}}
static struct ub_bdplay_ctx bd;
static struct ub_bdplay_start bds=UB_BDPLAY_START_INIT;
/* engage.sock's client (below, "engage.sock and the start-up hint"): its own storage, outside bd */
#define UB_LINK_NONE 0xffu
static struct { struct ub_bus_client c; uint32_t open; } link_ep;
#define UB_SETTINGS_ALL 0x1eu
#ifdef UB_HOST_TEST
/* the tests' pause point inside a switch (1 select, 3 the source's D, 9 the row edit, 11 BEGIN's baseline, 12 a
 * display write between the intent and the presenter's register, 13 a start decided and not yet attached) */
static void (*ub_test_switch_seam)(int where);
#define SWITCH_SEAM(w) do{if(ub_test_switch_seam)ub_test_switch_seam(w);}while(0)
#else
#define SWITCH_SEAM(w) do{}while(0)
#endif
/* The decision's freshness (CTL_FRESH; host tests only, nothing of it is in the payload): every
 * blocking call of this unit (an engine stop or start, play_dat's flock and I/O, a send on engage.sock) passes
 * CTL_SLOW, which counts it and offers the tests a seam inside it (the clock moved, E1 placed); each decision
 * (ctl_check, ctl_admit) records the count and the life record's read count (lifecycle.c ub_life_test_reads); an effect
 * that must follow its decision with no blocking call and no second life read between asserts CTL_FRESH. Log writes
 * are not counted: they only widen the window (the model's discipline puts them after the effect). */
#ifdef UB_HOST_TEST
#include <stdlib.h>
static uint32_t ub_test_slow_seq;               /* blocking calls so far */
static void (*ub_test_slow_seam)(int where);     /* inside each blocking call (1 engine stop, 2 engine start, 3 play_dat, 4 engage send) */
static struct { uint32_t slow; unsigned reads; } ub_test_dec;   /* the marks of the last decision */
static int ub_test_fresh_soft;static unsigned ub_test_fresh_fails;   /* CTL_FRESH's own test: count instead of abort */
static void ctl_slow(int where){ub_test_slow_seq++;if(ub_test_slow_seam)ub_test_slow_seam(where);}
/* the controller's own reads only (its thread's count): another thread reading the record meanwhile is not this decision's */
static void ctl_decided(void){ub_test_dec.slow=ub_test_slow_seq;ub_test_dec.reads=ub_life_test_reads_here;}
static void ctl_fresh(int line){
 if(ub_test_dec.slow==ub_test_slow_seq&&ub_test_dec.reads==ub_life_test_reads_here)return;
 ub_test_fresh_fails++;
 if(ub_test_fresh_soft)return;
 fprintf(stderr,"controller.c:%d: an effect after a blocking call or a second life read since its decision\n",line);abort();
}
#define CTL_SLOW(w) ctl_slow(w)
#define CTL_DECIDED() ctl_decided()
#define CTL_FRESH() ctl_fresh(__LINE__)
#else
#define CTL_SLOW(w) do{}while(0)
#define CTL_DECIDED() do{}while(0)
#define CTL_FRESH() do{}while(0)
#endif
/* A record the player sent. */
static void settings_merge_locked(const int32_t *rec) {
 uint32_t f;
 if(ub_attr_merge(bd.settings.rec,rec))return;
 for(f=1;f<5;f++)if(ub_attr_carries(rec,(int)f))bd.settings.mask|=1u<<f;
 bd.settings.gen++;
}
static int32_t sync_read(uint32_t *gen){
 uint32_t g1,g2;int32_t ms;
 do{
  g1=__atomic_load_n(&bds.sync_gen,__ATOMIC_ACQUIRE);ms=__atomic_load_n(&bd.sync_ms,__ATOMIC_ACQUIRE);g2=__atomic_load_n(&bds.sync_gen,__ATOMIC_ACQUIRE);
 }while(g1!=g2||(g1&1u));
 if(gen)*gen=g1;
 return ms;
}
static int32_t sync_now(void){return sync_read(0);}
static int cand_loading(void);
static void hint_open_step(void);
static void open_start_write(int style);
static void pair_step(void);
static int open_waits_hint(void);
#define UB_REMEMBERED_MISSING "Remembered subtitle file could not be opened"
/* The playback this controller serves is current (OPENING or ACTIVE): a hint for its steps; what stock can see
 * goes through ub_life_decide_open / ub_life_set_loaded / ub_life_clear_loaded. */
static int ctl_live(void){return bd.gen&&!bd.gen_done&&ub_life_current(bd.gen);}
/* the life record's playbacks so far: a probe or a listing done meanwhile belongs to another one when it changed
 * (a newer Open: gen; SessionEnd or a Close: ended_gen) */
static uint64_t life_stamp(void){struct ub_life_view v;ub_life_view(&v);return ((uint64_t)v.gen<<32)|v.ended_gen;}
/* ---- scopes ------------------------------------------------------------------------------------
 * Every forward effect that a reply, a result, a failure or a tick authorizes is made by one function that checks the
 * scope of its own record first (ctl_check), after the caller identified the record and took any engine snapshot:
 * LIVE (the playback the scope belongs to is this controller's and OPENING or ACTIVE now; an undecided natural Open's:
 * its job CLAIMED for its generation), then TIME (the scope's due not reached). ENDED is decided before LATE: an ended
 * playback's operation is ctl_settle's (ABORTED), an undecided job's is dropped at once, a late one ends by its own terminal
 * (TIMEOUT, the parent's fallback, LINE STALE). One comparison for every deadline: at the due is late, wrap-safe in
 * 32 bits; no clock is late (fail closed). */
enum { CTL_GO=0, CTL_ENDED, CTL_LATE, CTL_REFUSED };   /* CTL_REFUSED: a checked step that could not start (no engine) */
#define CTL_N_LIVE 1u
#define CTL_N_TIME 2u
#ifdef UB_HOST_TEST
static int (*ub_test_ctl_clock)(uint64_t *ms);   /* tests: the controller's deadline clock (admission, checks, the sleep) */
#endif
static int ctl_clock(uint64_t *now){
#ifdef UB_HOST_TEST
 if(ub_test_ctl_clock)return ub_test_ctl_clock(now);
#endif
 return ub_payload_now_ms(now);
}
static int ctl_late(uint32_t due){uint64_t now;if(ctl_clock(&now))return 1;return (int32_t)((uint32_t)now-due)>=0;}
/* a scope past its due: born late, or its due reached (a child's comparison) */
static int ctl_scope_late(const struct ctl_scope *s){return s->late||ctl_late(s->due);}
static int ctl_check(const struct ctl_scope *s,unsigned needs){
 int r=CTL_GO;
 if(needs&CTL_N_LIVE){
  if(s->job){   /* the job, as ub_life_decide_open will check it: CLAIMED for its generation, OPENING */
   struct ub_life_view v;ub_life_view(&v);
   if(!(v.state==UB_LIFE_OPENING&&v.gen==s->job&&v.open_gen==s->job&&v.open_phase==UB_OPEN_CLAIMED))r=CTL_ENDED;
  }else if(!(s->gen&&s->gen==bd.gen&&!bd.gen_done&&ub_life_current(s->gen)))r=CTL_ENDED;
 }
 if(!r&&(needs&CTL_N_TIME)&&s->timed&&ctl_scope_late(s))r=CTL_LATE;
 CTL_DECIDED();   /* every verdict is a decision: a late or ended end follows it as an effect does */
 return r;
}
/* the generation this controller serves as a scope, untimed: its disc when its Open was decided with one */
static void ctl_scope_here(struct ctl_scope *s){
 zero(s,sizeof *s);s->gen=bd.gen;s->epoch=bd.state.epoch;
 if(bd.sm.disc[0]&&bd.sm.disc_gen==bd.gen)copy(s->disc,bd.sm.disc,sizeof s->disc);
}
/* an internal admission (the engine failure's retry): the generation's scope with its own budget; ENDED when the
 * playback is not live now, LATE when the clock cannot be read (nothing is started then) */
static int ctl_bind(uint32_t budget,struct ctl_scope *s){
 uint64_t now;
 ctl_scope_here(s);
 if(!(bd.gen&&!bd.gen_done&&ub_life_current(bd.gen)))return CTL_ENDED;
 if(ctl_clock(&now)){CTL_DECIDED();return CTL_LATE;}
 s->due=(uint32_t)now+budget;s->timed=1;
 bd.adm_now=(uint32_t)now;   /* an admission's clock sample, as ctl_admit's (cand_overtake decides on it) */
 CTL_DECIDED();
 return CTL_GO;
}
/* a child of parent: the same playback and job, due at now + budget but never after its parent's due; no clock: born
 * late (its fallback on the parent at once), never a due made of a failed read */
static void ctl_child(const struct ctl_scope *parent,uint32_t budget,struct ctl_scope *c){
 uint64_t now=0;
 *c=*parent;c->timed=1;
 if(ctl_clock(&now)){c->late=1;return;}
 c->due=(uint32_t)now+budget;
 if(parent->timed&&(int32_t)(c->due-parent->due)>0)c->due=parent->due;
}
/* TEXT's preflight chose between it and ESL; it goes with TEXT's ESL removal
 * (until then referenced here, so the -Werror build keeps it) */
#ifdef UB_HOST_TEST
static const struct sub_engine *ub_test_engine;   /* tests: the engine for every .srt (TEXT's place) */
#endif
/* the engine for a file: a .sup is PGS's, a .srt TEXT's, anything else none */
static const struct sub_engine *engine_for(const char *path){
#ifdef UB_HOST_TEST
 if(ub_test_engine&&text_name(path))return ub_test_engine;
#endif
 return ub_engines.sup_name(path)?&ub_engine_pgs:text_name(path)?&ub_engine_text:0;
}
static const struct sub_engine *eng_now(void){return __atomic_load_n(&bd.eng,__ATOMIC_ACQUIRE);}
static int own_active(void){return eng_now()!=0;}
/* The running engine's new session bound, shown or hidden. The presenter switches to it inside this
 * playback (window kept, cleared once) or, for a new playback, after a confirmed END of the old one. The
 * intent is written before the attach too: a binding of the same playback never shows with the previous
 * one's visibility (a new playback starts hidden until its visible). */
static void pres_bind(const struct sub_engine *e,int display){
 struct ub_engine_now n;
 atomic_write(&bd.pres_shown,display!=0);
 bd.pres_bound=bd.pres_bound_gen=0;
 if(e->src_ops){
  uint32_t g=bd.gen;
  e->now(&n);
  if(!++bd.pres_bind_seq)bd.pres_bind_seq=1;
  {struct ub_pres_source src={sizeof src,e->kind,e->src_ops,0,n.session,e->premap_ms,e->unmap_idle_ms,0};
   (void)ub_pres_visible(g,display);
   if(ub_pres_attach(g,bd.pres_bind_seq,&src)){bd.pres_bound=bd.pres_bind_seq;bd.pres_bound_gen=g;(void)ub_pres_visible(g,display);}
   else ub_engines.text_log("presenter refused binding %u (playback %u ended)",bd.pres_bind_seq,g);}
 }
}
/* The binding goes (its engine stopped): cleared, the window kept until idle. Named by the playback it was
 * attached for: an Open has already moved play_gen on when its own start fails. */
static void pres_unbind(void){
 if(bd.pres_bound)(void)ub_pres_detach(bd.pres_bound_gen,bd.pres_bound);
 bd.pres_bound=bd.pres_bound_gen=0;
}
/* The presenter could not open the window for this binding: the engine's session counts
 * as failed with a window error, so the controller's one silent retry binds it again (a new bind_id opens
 * again: no shared latch). */
static int pres_window_failed(void){
 struct ub_pres_health h;
 uint32_t b,g;
 b=bd.pres_bound;g=bd.pres_bound_gen;
 if(!b)return 0;
 ub_pres_health(&h);
 return h.bind_id==b&&h.play_gen==g&&h.attach==UB_PA_WINDOW_FAILED;
}
static int own_display_on(void){return own_active()&&atomic_read(&bd.pres_shown);}
static unsigned own_level(void){const struct sub_engine *e=eng_now();return e?e->level():bds.text_level;}
static void own_set_level(unsigned level){const struct sub_engine *e=eng_now();if(e)e->set_level(level);}
/* The display intent for the running engine's binding. A change changes subtitle_live(), so the clock
 * thread, asleep without a timeout while nothing is live, is woken too. */
static void own_display(int on){
 if(!own_active())return;
 atomic_write(&bd.pres_shown,on!=0);
 SWITCH_SEAM(12);
 if(bd.pres_bound)(void)ub_pres_visible(bd.pres_bound_gen,on);
 ub_clock_wake();
}
static void own_stop(const char *why){
 const struct sub_engine *e=eng_now();
 if(e){CTL_SLOW(1);e->stop(why);__atomic_store_n(&bd.eng,0,__ATOMIC_RELEASE);}
 bd.cur_committed=0;
 pres_unbind();
}
/* A subtitle is being shown: an engine runs with its display on. */
static int subtitle_live(void){return own_display_on();}
/* Classic's saved height (the STYLE pair's, applied in the env tick on this thread): the player's own Position
 * record, as a Set_Attr post is applied */
static void ctl_look_position(int32_t neg_position);
static void ctl_post(void);
static void initialize(void) {
 if(bd.initialized)return;
#ifndef UB_HOST_TEST
 ub_engines.bind(&pgs_platform,&text_platform);   /* the firmware's platforms (a test binds its fakes itself) */
#endif
 ub_engines.bind_host(ctl_post);   /* always, tests included: TEXT's post, bound once */
 ub_engines.text_env_start();   /* again with the platforms bound: bootstrap's call may have come before them */
 zero(&bd.state,sizeof(bd.state));
#ifdef UB_HOST_TEST
 bd.state.epoch=0x1234;
#else
 bd.state.epoch=(uint32_t)getpid() ^ (uint32_t)(uintptr_t)&bd.state;
 if(!bd.state.epoch)bd.state.epoch=1;
#endif
 bd.state.brightness_pid=(uint32_t)getpid();
 copy(bd.state.dir,"/mnt/usb/sub",sizeof(bd.state.dir));
 copy(bd.state.message,"Choose a subtitle file",sizeof(bd.state.message));
 if(!link_ep.open)bd.link_state=UB_LINK_NONE;   /* until the loop opens the client */
 bd.initialized=1;
}

/* ---- engage.sock and the start-up hint ----------------------------------------
 * The controller is the client's one owner: it opens it on its own thread (the bus records that thread and, in
 * test builds, asserts it on every call), watches its descriptor and deadline in its one poll(), and takes its
 * events between its steps (ub_bus_client_next), never inside a bus frame and with no lock held. No other unit
 * includes platform/bus/bus.h (boundaries.json "include_owner"). Role BDPLAY, subscribed to the STYLE topic only.
 * The link's state is the last LINK event's; UB_LINK_NONE: no endpoint (the client could not be opened, or
 * a host test runs none). */
#define UB_LINK_EVENTS_PER_TURN 32u   /* the bounded turn */
#ifdef UB_HOST_TEST
static void (*ub_test_bus_seam)(void);   /* tests: every bus call of this unit passes here first */
#define CTL_BUS() do{if(ub_test_bus_seam)ub_test_bus_seam();}while(0)
static int test_hint_on;static struct ub_bdplay_hint test_hint;   /* tests without an engage: an answer at once */
static int test_link_wanted;   /* a test with an engage server (ub_test_link): the loop opens the client */
#else
#define CTL_BUS() do{}while(0)
#endif
static uint64_t link_now(void *ctx){uint64_t now=0;(void)ctx;(void)ub_payload_now_ms(&now);return now;}
static void link_open(void){
 struct ub_bus_client_cfg cfg;
 if(link_ep.open)return;
#ifdef UB_HOST_TEST
 if(!test_link_wanted){bd.link_state=UB_LINK_NONE;return;}   /* host tests run no engage unless they ask for one */
#endif
 zero(&cfg,sizeof cfg);
 cfg.service=UB_BUS_SVC_ENGAGE;cfg.role=UB_BUS_ROLE_BDPLAY;cfg.server_role=UB_BUS_ROLE_ENGAGE;cfg.topics=UB_ENGAGE_SUB_STYLE;cfg.now=link_now;
 CTL_BUS();
 if(ub_bus_client_open(&link_ep.c,&cfg)){bd.link_state=UB_LINK_NONE;ub_log_line("life","link engage: no client; playbacks start without the start-up hint");return;}
 link_ep.open=1;bd.link_state=UB_BUS_LINK_DOWN;
}
static const char *link_name(uint32_t s){
 return s==UB_BUS_LINK_READY?"ready":s==UB_BUS_LINK_DOWN?"down":s==UB_BUS_LINK_REFUSED?"refused":"none";
}
/* ---- the hint: one query in flight, one pending slot ----
 * A newer request replaces the pending one and goes when the flight completes (answer, error or the link's
 * refusal). An answer is taken only for the ticket in flight and only when it echoes that query's life_gen; the
 * bus asks an unanswered query again after a reconnect, which this tolerates. held: the last hint taken and the
 * generation it answered; none: a generation answered "no hint" (the module off, an error, a malformed answer,
 * no endpoint). */
static int hint_for(uint32_t gen){return bd.hint.held&&bd.hint.held_gen==gen;}
static int hint_none_for(uint32_t gen){return bd.hint.none&&bd.hint.none_gen==gen;}
static void hint_none(uint32_t gen){bd.hint.none=1;bd.hint.none_gen=gen;}
static void worker_first_listing(void);
/* What every hint taken changes for the whole process: the clock lane's switch (the clock thread reads it at
 * every pass) and the browser's first folder (listed once more when the first listing ran without it and the menu
 * has asked for nothing yet). The Open's own fields are taken only by the Open waiting for this generation. */
static void hint_take(const struct ub_bdplay_hint *h){
 bd.hint.h=*h;bd.hint.held=1;bd.hint.held_gen=h->life_gen;
 ub_clock_precision(h->precision_on!=0);
 /* the brightness engage keeps (4.2 bit3; the seed file is gone): this process's level once, at its first hint */
 if((h->known&UB_HINT_K_BRIGHTNESS)&&h->brightness_percent<=100u&&!bd.brightness.seed_ok){
  bds.text_level=ub_brightness_level(h->brightness_percent);bd.brightness.seed_ok=1;bd.brightness.seed_pending=1;
 }
 if((h->disc_flags&UB_HINT_D_START_DIR)&&ub_sub_path_ok(h->start_dir,sizeof h->start_dir)){
  copy(bd.hint_start_dir,h->start_dir,sizeof bd.hint_start_dir);
  if(bd.first_done&&bd.listed_without_hint&&!bd.menu_asked){bd.listed_without_hint=0;worker_first_listing();bd.status_dirty=1;}
 }
}
static void hint_send(void){
 struct ub_bdplay_hint_req q;uint8_t b[UB_BDPLAY_HINT_REQ_BYTES];uint32_t ticket=0;int rc;
 if(!bd.hint.pend||bd.hint.ticket)return;
#ifdef UB_HOST_TEST
 if(!link_ep.open&&test_hint_on){
  struct ub_bdplay_hint h=test_hint;h.life_gen=bd.hint.pend_gen;bd.hint.pend=0;hint_take(&h);return;
 }
#endif
 if(!link_ep.open||bd.link_state==UB_BUS_LINK_REFUSED){hint_none(bd.hint.pend_gen);bd.hint.pend=0;return;}
 q.flags=(uint16_t)bd.hint.pend_flags;q.life_gen=bd.hint.pend_gen;ub_bdplay_hint_req_put(b,&q);
 CTL_BUS();
 rc=ub_bus_query(&link_ep.c,UB_SYS_BDPLAY_HINT,b,sizeof b,&ticket);
 if(rc==UB_BUS_E_CAPACITY)return;   /* both slots in use: stays pending, sent at a later turn */
 if(rc){hint_none(bd.hint.pend_gen);bd.hint.pend=0;return;}
 bd.hint.ticket=ticket;bd.hint.flight_gen=bd.hint.pend_gen;bd.hint.flight_flags=bd.hint.pend_flags;bd.hint.pend=0;
}
static void hint_ask(uint32_t gen,uint32_t flags){
 if(bd.hint.ticket&&bd.hint.flight_gen==gen&&bd.hint.flight_flags==flags)return;   /* this very request is in flight */
 bd.hint.pend=1;bd.hint.pend_gen=gen;bd.hint.pend_flags=flags;
 hint_send();
}
/* the answer of a query of this client (another ticket, a duplicate, an older query: dropped) */
static void hint_answer(uint32_t ticket,int32_t result,const uint8_t *body,uint16_t len){
 struct ub_bdplay_hint h;uint32_t gen=bd.hint.flight_gen;int rc=-1;
 if(!ticket||ticket!=bd.hint.ticket)return;
 bd.hint.ticket=0;
 if(result==UB_BUS_OK)rc=ub_bdplay_hint_get(body,len,&h);
 if(!rc&&h.life_gen==gen)hint_take(&h);
 else{
  hint_none(gen);
  ub_log_line("life","start-up hint for gen %u unavailable (result %d, %s)",gen,(int)result,rc==UB_BUS_E_LENGTH?"short":rc?"malformed":"another generation");
 }
 hint_send();
}
/* LINK: READY with a new engage (resumed 0) asks a refresh even when a hint is held (its life_gen tells engage's new
 * Initial On record an Open already ran), and so does any READY while no hint is held for the generation now;
 * unless a query of at least this generation is in flight or pending (the bus asks it again on READY). */
static void prod_restage(void);
static void link_changed(uint32_t state,uint32_t resumed,const struct ub_bus_peer *server){
 uint32_t was=bd.link_state;
 bd.link_state=state;
 if(state==UB_BUS_LINK_READY)bd.link_server=*server;   /* the publisher of the STYLE documents named from now on */
 if(state==UB_BUS_LINK_READY&&!resumed)bd.style.want=0;   /* another engage: its own snapshot follows; the pair TEXT has stays */
 if(was!=state)ub_log_line("life","link engage %s%s",link_name(state),state==UB_BUS_LINK_READY?(resumed?" (resumed)":" (new engage)"):"");
 if(state==UB_BUS_LINK_READY&&!resumed)prod_restage();   /* a new engage: its owners hold none of this process's facts */
 if(state==UB_BUS_LINK_READY&&(!resumed||!hint_for(bd.gen))&&
    !(bd.hint.ticket&&bd.hint.flight_gen>=bd.gen)&&!(bd.hint.pend&&bd.hint.pend_gen>=bd.gen))hint_ask(bd.gen,0);
 if(state==UB_BUS_LINK_REFUSED)hint_send();   /* a pending request ends "no hint" */
}
/* the client's events, at most UB_LINK_EVENTS_PER_TURN per call; also transmits what the API armed. The number
 * of events taken. */
static int eget_answer(uint32_t ticket,int32_t result,const uint8_t *body,uint16_t len);
static void prod_outcome(const struct ub_bus_outcome *m);
/* ---- engage's STYLE topic: the saved look for TEXT ----
 * The topic is level-triggered: the newest snapshot is what TEXT should draw with. Its look document is a blob of
 * engage's, read here on this thread (tmpfs, at most 64 KiB) into one buffer and handed to TEXT with
 * Classic's values of the same snapshot as one pair keyed by (epoch, generation); TEXT copies it. An all-zero look
 * ref is no look (Classic). A blob gone before it was read belongs to a snapshot a newer one replaced (engage keeps
 * the current snapshot's files): the pair TEXT has stays, and the snapshot is tried again once a second until a
 * newer one replaces it (each key logged once). Your style is not read: TEXT draws only the look. */
#define UB_STYLE_RETRY_MS 1000u
_Static_assert(UB_STYLE_DOC_MAX==UB_ENGINES_LOOK_MAX,"the controller hands TEXT documents of the size TEXT keeps");
static char ctl_doc[UB_STYLE_DOC_MAX];   /* the document read last (this thread only) */
static void style_event(uint16_t topic,const uint8_t *body,uint16_t len){
 struct ub_style_topic t;
 if(topic!=UB_STYLE_TOPIC)return;
 if(ub_style_topic_get(body,len,&t)){ub_log_line("life","style: a STYLE snapshot of %u bytes not understood; the look stays",(unsigned)len);return;}
 bd.style.t=t;bd.style.peer=bd.link_server;bd.style.want=1;bd.style.retry_at=0;   /* a newer snapshot of this engage: tried at once */
}
/* the snapshot's pair to TEXT (its look read whole, or none), and what TEXT has from now on */
static void style_hand(const struct ub_style_topic *t,const char *look,uint32_t n){
 struct ub_text_style s;
 s.epoch=t->epoch;s.generation=t->generation;s.font_percent=t->font_percent;s.position=t->position;s.look=look;s.look_n=look?n:0;
 ub_engines.text_style(&s);
 bd.style.have=1;bd.style.want=0;bd.style.retry_at=0;bd.style.epoch=t->epoch;bd.style.generation=t->generation;
 bd.style.fp=t->font_percent;bd.style.pos=t->position;
 ub_log_line("life","style: generation %u of engage %08x handed to TEXT (look %u bytes)",t->generation,t->epoch,(unsigned)s.look_n);
}
static void style_step(void){
 const struct ub_style_topic *t=&bd.style.t;int32_t n=0;uint64_t now=0;
 if(!bd.style.want)return;
 if(bd.style.have&&t->epoch==bd.style.epoch&&t->generation==bd.style.generation){bd.style.want=0;return;}   /* the pair TEXT has */
 /* no look read yet (a new engage before its view of the stick): not "no look"; the pair TEXT has stays */
 if(!(t->known&1u)&&ub_style_ref_zero(&t->look)){bd.style.want=0;return;}
 (void)ub_payload_now_ms(&now);
 if(bd.style.retry_at&&(int32_t)((uint32_t)now-bd.style.retry_at)<0)return;
 if(!ub_style_ref_zero(&t->look)){
  CTL_BUS();n=ub_bus_blob_get(&bd.style.peer,&t->look,ctl_doc,sizeof ctl_doc);   /* the snapshot's own publisher */
  if(n<0){
   bd.style.retry_at=(uint32_t)now+UB_STYLE_RETRY_MS;if(!bd.style.retry_at)bd.style.retry_at=1;
   if(bd.style.fail_epoch!=t->epoch||bd.style.fail_gen!=t->generation){
    bd.style.fail_epoch=t->epoch;bd.style.fail_gen=t->generation;
    ub_log_line("life","style: generation %u of engage %08x not readable (replaced meanwhile?); the look TEXT has stays",t->generation,t->epoch);
   }
   return;
  }
 }
 style_hand(t,n?ctl_doc:0,(uint32_t)n);
}
/* Classic's saved height (the Subtitle Configurator's; once a second, with TEXT's environment step): a height that
 * changed is the player's position from now on, as a Position record sets it (attrs[2] holds -position), through
 * this thread's own Position path, so the settings record keeps it for a RELOAD or another file of this playback
 * too; a later Set_Attr still wins. The first one seen is the film's own (play_dat): nothing changes then. */
static void style_position(void){
 int32_t pos=bd.style.pos;
 if(!bd.style.have||pos<UB_STYLE_POS_MIN||pos>UB_STYLE_POS_MAX)return;
 if(bd.style.pos_seen&&pos!=bd.style.pos_last)ctl_look_position(-pos);
 bd.style.pos_last=pos;bd.style.pos_seen=1;
}
static unsigned link_drain(void){
 struct ub_bus_client_event ev;unsigned n=0;
 if(!link_ep.open)return 0;
 for(;;){
  CTL_BUS();
  if(n>=UB_LINK_EVENTS_PER_TURN||!ub_bus_client_next(&link_ep.c,&ev))break;
  n++;
  if(ev.kind==UB_BUS_CEV_LINK)link_changed(ev.u.link.state,ev.u.link.resumed,&ev.u.link.server);
  else if(ev.kind==UB_BUS_CEV_EVENT)style_event(ev.u.event.topic,ev.u.event.body,ev.u.event.body_len);
  else if(ev.kind==UB_BUS_CEV_QUERY){
   if(!eget_answer(ev.u.query.ticket,ev.u.query.result,ev.u.query.body,ev.u.query.body_len))
    hint_answer(ev.u.query.ticket,ev.u.query.result,ev.u.query.body,ev.u.query.body_len);
  }else if(ev.kind==UB_BUS_CEV_MUTATION)prod_outcome(&ev.u.mut);
 }
 return n;
}
/* ---- the producer of engage's SUBMEM and ENCODINGS ------------------------------------
 * A fact is merged into sm.all / em.k (latest value per unit) and staged, one STAGE in flight per domain (family 0:
 * DONE once engage's owner applied it; no receipt). The user's sync save is one STORE_COMMIT_SUBMEM whose receipt
 * settles dispsrv's EDIT_COMMIT (two hops); the facts pending when it was made go first, those after it follow it
 * (the client is stop-and-wait: its queue keeps that order). LOST of any of them, or READY of a new engage
 * incarnation, stages every unit this process changed again (the current values, idempotent). Every send is
 * on this thread, in the pass (prod_send). */
#ifdef UB_HOST_TEST
/* Tests without an engage (ub_test_prod): the producer's sends recorded in order; a STAGE answered DONE at the next
 * send pass, a COMMIT or GREEN DEFERRED there (admitted) and its receipt only by the test (ub_test_prod_answer) */
#define UB_TEST_PROD_LOG 64u
static struct { int on; uint32_t next; unsigned n,delivered;
 struct { uint16_t op,len; uint32_t ticket; uint8_t b[UB_STORE_COMMIT_HDR+UB_SUBMEM_DELTA_BYTES]; } m[UB_TEST_PROD_LOG]; } test_prod;
static void prod_outcome(const struct ub_bus_outcome *m);
static void test_prod_deliver(void){
 while(test_prod.delivered<test_prod.n){
  unsigned i=test_prod.delivered++%UB_TEST_PROD_LOG;
  struct ub_bus_outcome o;int deferred=test_prod.m[i].op==UB_STORE_OP_COMMIT_SUBMEM||test_prod.m[i].op==UB_STYLE_GREEN_COMMIT;
  zero(&o,sizeof o);o.ticket=test_prod.m[i].ticket;o.state=deferred?UB_BUS_M_DEFERRED:UB_BUS_M_DONE;o.result=UB_BUS_OK;prod_outcome(&o);
 }
}
#endif
static int link_usable(void){
#ifdef UB_HOST_TEST
 if(test_prod.on)return 1;
#endif
 return link_ep.open&&bd.link_state!=UB_BUS_LINK_REFUSED&&bd.link_state!=UB_LINK_NONE;
}
/* the generation's disc: its hint's id when its Open was decided with one, else none (nothing per disc is
 * learned for it); another disc in this process starts a new record (its predecessor's unstaged facts said). Read
 * only where a scope is bound (ctl_scope_here, the natural Open's decision). */
static void sm_disc(uint32_t gen,const char *id){
 struct ub_submem_delta *a=&bd.sm.all;
 bd.sm.disc_gen=gen;copy(bd.sm.disc,id&&ub_disc_id_text_ok(id)?id:"",sizeof bd.sm.disc);
 if(!bd.sm.disc[0])return;
 if(a->disc_id[0]&&!equal(a->disc_id,bd.sm.disc)){
  char dir[UB_SUB_PATH_BYTES];uint32_t keep=a->set&UB_SUBMEM_LAST_DIR;
  /* its facts not staged yet go first, under their own disc; one previous disc is kept */
  if(bd.sm.pend&UB_SUBMEM_DISC_BITS){
   if(bd.sm.prev.pend)ub_log_line("life","disc memory: facts of disc %.8s not staged (two discs since)",bd.sm.prev.d.disc_id);
   bd.sm.prev.d=*a;bd.sm.prev.pend=bd.sm.pend&UB_SUBMEM_DISC_BITS;
  }else if(!bd.sm.prev.pend)bd.sm.prev.d=*a;   /* restaged after a LOST */
  if(bd.sm.stage_ticket)bd.sm.stage_src=bd.sm.stage_src==SM_CUR?SM_PREV:bd.sm.stage_src==SM_LATE?SM_LATE:SM_NONE;
  copy(dir,a->last_dir,sizeof dir);zero(a,sizeof *a);a->set=keep;copy(a->last_dir,dir,sizeof a->last_dir);bd.sm.pend&=UB_SUBMEM_LAST_DIR;
 }
 copy(a->disc_id,bd.sm.disc,sizeof a->disc_id);
}
/* "/mnt/usb/a/b.srt" -> "/mnt/usb/a" (the browser's folder); 0, or -1 when that is no folder the memory keeps */
static int sm_dirname(const char *path,char out[UB_SUB_PATH_BYTES]){
 unsigned long n=length(path,UB_SUB_PATH_BYTES),cut=0,i;
 for(i=0;i<n;i++)if(path[i]=='/')cut=i;
 if(!cut||cut>=UB_SUB_PATH_BYTES)return -1;
 copy(out,path,cut+1);
 return ub_sub_path_ok(out,UB_SUB_PATH_BYTES)?0:-1;
}
/* The SUBMEM record of a fact's scope: the one whose disc_id is the scope's disc, the current disc's
 * (all) or the previous disc's not yet staged (prev.d), with its pending bits; none for a scope without a disc (nothing
 * per disc is learned) and for a disc two discs old (dropped, said). A fact is never written into another disc's
 * record. */
static struct ub_submem_delta *fact_record(const struct ctl_scope *s,uint32_t **pend){
 if(!s->disc[0])return 0;
 if(equal(bd.sm.all.disc_id,s->disc)){*pend=&bd.sm.pend;return &bd.sm.all;}
 if(equal(bd.sm.prev.d.disc_id,s->disc)){*pend=&bd.sm.prev.pend;return &bd.sm.prev.d;}
 ub_log_line("life","disc memory: a fact of disc %.8s dropped (two discs since)",s->disc);
 return 0;
}
/* the sync save's unit is not at engage yet: its COMMIT waiting, its late unit, or the late unit's stage in flight */
static int sm_unit_unsent(void){
 return bd.sm.commit.want||bd.sm.commit.late||(bd.sm.stage_ticket&&bd.sm.stage_src==SM_LATE);
}
/* a newer fact for the disc of that unsent unit, recorded now (a row edit, a save on the occupied path, a selection that
 * moves the disc's file away from the unit's): the unit never goes over it. Marked at recording, not at sending: a stage
 * sent after the save may carry a fact recorded before it. */
static void sm_newer_fact(const struct ctl_scope *s){
 if(sm_unit_unsent()&&equal(s->disc,bd.sm.commit.scope.disc))bd.sm.commit.late_superseded=1;
}
/* A file opened in this playback and read by its engine (the owner decides what it means for the disc): a
 * CHOSEN file and its folder (the folder is no disc fact: the current record keeps it), the REMEMBERED file's recency,
 * for the disc of its scope; sub.srt (DEFAULT) is no fact. Only a change is staged. */
static void fact_select(const struct ctl_scope *s,unsigned kind,const char *path){
 struct ub_submem_delta *a=&bd.sm.all;uint32_t *pend=0;char dir[UB_SUB_PATH_BYTES];
 if(!ub_sub_path_ok(path,UB_SUB_PATH_BYTES))return;   /* a path the memory cannot keep */
 if(kind==UB_SUB_KIND_CHOSEN&&!sm_dirname(path,dir)&&(!(a->set&UB_SUBMEM_LAST_DIR)||!equal(a->last_dir,dir))){
  copy(a->last_dir,dir,sizeof a->last_dir);a->set|=UB_SUBMEM_LAST_DIR;bd.sm.pend|=UB_SUBMEM_LAST_DIR;
 }
 if((kind!=UB_SUB_KIND_CHOSEN&&kind!=UB_SUB_KIND_REMEMBERED)||!ub_sub_file_kept(path,UB_SUB_PATH_BYTES)||!(a=fact_record(s,&pend)))return;
 if((a->set&UB_SUBMEM_SEL)&&equal(a->file,path)&&(a->kind==kind||a->kind==UB_SUB_KIND_CHOSEN))return;   /* nothing new */
 if((a->set&UB_SUBMEM_SYNC)&&!equal(a->file,path)){
  if(kind==UB_SUB_KIND_REMEMBERED)return;   /* the disc's file is the one D was saved for: that entry has no other file to move up */
  a->set&=~UB_SUBMEM_SYNC;a->sync_ms=0;*pend&=~UB_SUBMEM_SYNC;   /* D belongs to its file */
 }
 if(kind==UB_SUB_KIND_CHOSEN&&!equal(path,bd.sm.commit.path))sm_newer_fact(s);   /* REMEMBERED: recency only at engage */
 a->kind=(uint8_t)kind;copy(a->file,path,sizeof a->file);a->set|=UB_SUBMEM_SEL;*pend|=UB_SUBMEM_SEL;
}
/* D for path (the disc's file from now on, with D), folded into the record of its scope's disc; staged by the caller
 * (a row edit: *pend) or carried by a COMMIT. -1: no record for it (no disc memory) or nothing the memory keeps. */
static int fact_sync(const struct ctl_scope *s,const char *path,int32_t ms,uint32_t **pend){
 struct ub_submem_delta *a;
 if(!ub_sub_file_kept(path,UB_SUB_PATH_BYTES)||!ub_sync_valid(ms)||!(a=fact_record(s,pend)))return -1;
 sm_newer_fact(s);
 if((a->set&UB_SUBMEM_SEL)&&!equal(a->file,path)){a->set&=~UB_SUBMEM_SEL;a->kind=0;**pend&=~UB_SUBMEM_SEL;}
 copy(a->file,path,sizeof a->file);a->sync_ms=ub_sync_norm(ms);a->set|=UB_SUBMEM_SYNC;
 return 0;
}
#ifdef UB_HOST_TEST
static uint32_t ub_test_display_facts;   /* tests: the viewer's display facts accepted (any thread runs the tests' pass) */
#endif
/* the viewer's On/Off, at its acceptance, for the disc of its scope: every viewer action is staged, also one equal to the
 * last (the stick in place now may not have it: a stick saved before another took its place) */
static void fact_display(const struct ctl_scope *s,int on){
 struct ub_submem_delta *a;uint32_t *pend=0;
#ifdef UB_HOST_TEST
 (void)__atomic_add_fetch(&ub_test_display_facts,1u,__ATOMIC_RELAXED);
#endif
 if(!(a=fact_record(s,&pend)))return;
 a->display=(int8_t)(on!=0);a->set|=UB_SUBMEM_DISPLAY;*pend|=UB_SUBMEM_DISPLAY;
}
/* the delta of bits from src (all, or prev): fields of other units zero (one canonical encoding) */
static void sm_delta(const struct ub_submem_delta *src,struct ub_submem_delta *d,uint32_t bits){
 *d=*src;d->set=bits;
 if(!(bits&UB_SUBMEM_SEL))d->kind=0;
 if(!(bits&UB_SUBMEM_DISPLAY))d->display=0;
 if(!(bits&UB_SUBMEM_SYNC))d->sync_ms=0;
 if(!(bits&(UB_SUBMEM_SEL|UB_SUBMEM_SYNC)))d->file[0]=0;
 if(!(bits&UB_SUBMEM_LAST_DIR))d->last_dir[0]=0;
 if(!(bits&UB_SUBMEM_DISC_BITS))d->disc_id[0]=0;
}
/* one mutation of the producer on engage.sock (recorded instead in the tests without an engage) */
static int ctl_mutate(uint16_t op,const uint8_t *b,uint16_t len,uint32_t *ticket){
 CTL_SLOW(4);
#ifdef UB_HOST_TEST
 if(test_prod.on){
  unsigned i=test_prod.n++%UB_TEST_PROD_LOG;
  test_prod.m[i].op=op;test_prod.m[i].len=len;memcpy(test_prod.m[i].b,b,len);
  if(!++test_prod.next)test_prod.next=1;
  *ticket=test_prod.m[i].ticket=test_prod.next;return 0;
 }
#endif
 CTL_BUS();
 return ub_bus_mutate(&link_ep.c,op,b,len,0,0,ticket);
}
static int prod_mutate(uint16_t op,uint32_t domain,uint32_t *seq,unsigned urgency,const uint8_t *delta,uint16_t n,uint32_t *ticket){
 uint8_t b[UB_STORE_COMMIT_HDR+UB_SUBMEM_DELTA_BYTES];struct ub_store_commit_hdr h;
 if(n>UB_SUBMEM_DELTA_BYTES)return -1;
 zero(&h,sizeof h);
 if(!++*seq)*seq=1;
 h.id.domain=domain;h.id.seq=*seq;h.urgency=(uint16_t)urgency;h.delta_len=n;
 ub_store_commit_hdr_put(b,&h);memcpy(b+UB_STORE_COMMIT_HDR,delta,n);
 return ctl_mutate(op,b,(uint16_t)(UB_STORE_COMMIT_HDR+n),ticket);
}
/* GREEN's save: sent once; a newer one may go while an older is still open at engage (the style owner ends the
 * older first), so the older's receipt is not followed any more. Its first submission is checked: one not
 * sent by its COMMIT's due is never sent (brightness_tick ends the edit UNKNOWN, its receipt already "unconfirmed"). */
static void prod_submit_green(void){
 uint8_t b[UB_STYLE_GREEN_BYTES];uint32_t t=0;
 if(!bd.green.want)return;
 if(ctl_check(&bd.green.scope,CTL_N_TIME)){bd.green.want=0;return;}
 ub_style_green_put(b,&bd.green.body);
 if(ctl_mutate(UB_STYLE_GREEN_COMMIT,b,sizeof b,&t))return;   /* the queue full: at a later pass */
 bd.green.want=0;bd.green.ticket=t;bd.green.sent_edit=bd.green.edit;bd.green.admitted=0;
}
static void sm_stage_send(unsigned src,uint32_t bits){
 struct ub_submem_delta d;uint8_t o[UB_SUBMEM_DELTA_BYTES];uint32_t t=0;
 sm_delta(src==SM_PREV?&bd.sm.prev.d:&bd.sm.all,&d,bits);ub_submem_delta_put(o,&d);
 if(prod_mutate(UB_STORE_OP_STAGE_SUBMEM,UB_STORE_D_SUBMEM,&bd.sm.seq,bd.sm.urgent?UB_STORE_NOW:UB_STORE_LATER,o,sizeof o,&t))return;   /* the
                                                         * queue full: sent at a later pass */
 bd.sm.stage_ticket=t;bd.sm.stage_bits=bits;bd.sm.stage_src=src;
 if(src==SM_PREV)bd.sm.prev.pend&=~bits;else{bd.sm.pend&=~bits;bd.sm.urgent=0;}
}
/* a stage's bits back to their disc (never admitted); none when that disc's record was given up */
static void sm_repend(uint32_t bits){
 if(bd.sm.stage_src==SM_CUR)bd.sm.pend|=bits;
 else if(bd.sm.stage_src==SM_PREV)bd.sm.prev.pend|=bits;
 else if(bd.sm.stage_src==SM_LATE)bd.sm.commit.late=1;   /* the late unit again: still the request's */
 else if(bits&UB_SUBMEM_DISC_BITS)ub_log_line("life","disc memory: a stage of an earlier disc not admitted (two discs since)");
}
static void sm_commit_restage(void);
/* the late sync save's unit, from sm.commit's own fields (the request owns it), after the previous disc's facts and
 * before the current disc's; superseded by a newer fact for its disc: dropped, said */
static void sm_late_send(void){
 struct ub_submem_delta d;uint8_t o[UB_SUBMEM_DELTA_BYTES];uint32_t t=0;
 if(bd.sm.commit.late_superseded){
  bd.sm.commit.late=0;
  ub_log_line("life","sync save of disc %.8s superseded by a newer choice; not staged",bd.sm.commit.scope.disc);return;
 }
 zero(&d,sizeof d);copy(d.disc_id,bd.sm.commit.scope.disc,sizeof d.disc_id);
 d.set=UB_SUBMEM_SYNC;d.sync_ms=bd.sm.commit.ms;copy(d.file,bd.sm.commit.path,sizeof d.file);
 ub_submem_delta_put(o,&d);
 if(prod_mutate(UB_STORE_OP_STAGE_SUBMEM,UB_STORE_D_SUBMEM,&bd.sm.seq,bd.sm.urgent?UB_STORE_NOW:UB_STORE_LATER,o,sizeof o,&t))return;   /* the
                                                         * queue full: sent at a later pass */
 bd.sm.stage_ticket=t;bd.sm.stage_bits=UB_SUBMEM_SYNC;bd.sm.stage_src=SM_LATE;bd.sm.commit.late=0;
}
/* the user's sync save to engage, once (its first submission, checked): one not sent by its due is never sent, its D
 * staged LATER for its own disc instead (the edit's due then ends it UNKNOWN) */
static void prod_submit_commit(void){
 struct ub_submem_delta d;uint8_t o[UB_SUBMEM_DELTA_BYTES];uint32_t t=0;
 int same=equal(bd.sm.commit.scope.disc,bd.sm.all.disc_id);   /* the disc the save was made for, which may not be current any more */
 if(ctl_check(&bd.sm.commit.scope,CTL_N_TIME)){sm_commit_restage();return;}
 if(bd.sm.commit.late_superseded){   /* a newer fact for its disc was recorded meanwhile: never sent over it; its due ends it */
  bd.sm.commit.want=0;ub_log_line("life","sync save of disc %.8s superseded by a newer choice; not sent",bd.sm.commit.scope.disc);return;
 }
 zero(&d,sizeof d);copy(d.disc_id,bd.sm.commit.scope.disc,sizeof d.disc_id);
 d.set=UB_SUBMEM_SYNC;d.sync_ms=bd.sm.commit.ms;copy(d.file,bd.sm.commit.path,sizeof d.file);
 if(same&&(bd.sm.pend&UB_SUBMEM_SEL)&&equal(bd.sm.all.file,bd.sm.commit.path)){d.set|=UB_SUBMEM_SEL;d.kind=bd.sm.all.kind;}   /* its file's selection: one unit */
 ub_submem_delta_put(o,&d);
 if(prod_mutate(UB_STORE_OP_COMMIT_SUBMEM,UB_STORE_D_SUBMEM,&bd.sm.seq,UB_STORE_NOW,o,sizeof o,&t))return;
 if(same)bd.sm.pend&=~d.set;
 bd.sm.commit.want=0;bd.sm.commit.ticket=t;bd.sm.commit.sent_edit=bd.sm.commit.edit;bd.sm.commit.admitted=0;
}
/* the user's sync save never sent (not submitted by its 25 s): late, its unit kept in sm.commit and staged LATER for its
 * own disc (sm_late_send), whatever the slots did meanwhile */
static void sm_commit_restage(void){
 bd.sm.commit.want=0;bd.sm.commit.late=1;
}
/* sm.commit holds a unit not at engage yet, or its COMMIT is open there: a new save then takes the occupied path (its D
 * a fact for its disc, its outcome unconfirmed), never replacing that unit */
static int sm_commit_busy(void){
 return bd.sm.commit.ticket||bd.sm.commit.late||(bd.sm.stage_ticket&&bd.sm.stage_src==SM_LATE);
}
/* room for key's choice without replacing one that still waits for engage (its own slot, a free one, or one already
 * admitted): else the SET_ENCODING request is answered BUSY before any effect */
static int em_room(const unsigned char key[32]){
 for(unsigned i=0;i<UB_ENC_QUEUE;i++){
  if(!bd.em.k[i].used||!memcmp(bd.em.k[i].key,key,32))return 1;
  if(!bd.em.k[i].pend&&!(bd.em.stage_ticket&&bd.em.stage_slot==(int)i))return 1;
 }
 return 0;
}
/* a file key's choice: its own slot, else a free one, else the oldest not waiting to be staged (one waiting or in flight is
 * never replaced); all sixteen waiting (em_room refused the request before; a re-read finishing later): the
 * oldest is replaced, said */
static void em_choice(const unsigned char key[32],uint32_t enc,uint32_t flags){
 unsigned i;int slot=-1,old=-1;
 for(i=0;i<UB_ENC_QUEUE&&slot<0;i++)if(bd.em.k[i].used&&!memcmp(bd.em.k[i].key,key,32))slot=(int)i;
 for(i=0;i<UB_ENC_QUEUE&&slot<0;i++)if(!bd.em.k[i].used)slot=(int)i;
 for(i=0;i<UB_ENC_QUEUE&&slot<0;i++){
  int busy=bd.em.k[i].pend||(bd.em.stage_ticket&&bd.em.stage_slot==(int)i);
  if(!busy&&(old<0||bd.em.k[i].used<bd.em.k[old].used))old=(int)i;
 }
 if(slot<0)slot=old;
 if(slot<0){
  slot=0;for(i=1;i<UB_ENC_QUEUE;i++)if(bd.em.k[i].used<bd.em.k[slot].used)slot=(int)i;
  ub_log_line("life","encoding memory: %u choices waiting for engage; the oldest replaced",(unsigned)UB_ENC_QUEUE);
 }
 if(bd.em.stage_ticket&&bd.em.stage_slot==slot&&memcmp(bd.em.k[slot].key,key,32))bd.em.stage_slot=-1;   /* its stage's
                                                         * failure no longer names this slot */
 if(!++bd.em.clock)bd.em.clock=1;
 memcpy(bd.em.k[slot].key,key,32);bd.em.k[slot].enc=enc;bd.em.k[slot].flags=flags;bd.em.k[slot].pend=1;bd.em.k[slot].used=bd.em.clock;
}
static void em_send(void){
 struct ub_enc_delta d;uint8_t o[UB_ENC_DELTA_BYTES];uint32_t t=0;int slot=-1;
 for(unsigned i=0;i<UB_ENC_QUEUE;i++)if(bd.em.k[i].pend&&(slot<0||bd.em.k[i].used<bd.em.k[slot].used))slot=(int)i;
 if(slot<0)return;
 memcpy(d.key,bd.em.k[slot].key,32);d.enc=bd.em.k[slot].enc;d.flags=bd.em.k[slot].flags&UB_ENC_DELTA_ASKED;
 ub_enc_delta_put(o,&d);
 if(prod_mutate(UB_STORE_OP_STAGE_ENC,UB_STORE_D_ENCODINGS,&bd.em.seq,UB_STORE_NOW,o,sizeof o,&t))return;
 bd.em.stage_ticket=t;bd.em.stage_slot=slot;bd.em.k[slot].pend=0;
}
/* every unit this process changed, staged again (a LOST, a new engage incarnation) */
static void prod_restage(void){
 bd.sm.pend|=bd.sm.all.set;
 if(bd.sm.prev.d.disc_id[0])bd.sm.prev.pend|=bd.sm.prev.d.set&UB_SUBMEM_DISC_BITS;
 for(unsigned i=0;i<UB_ENC_QUEUE;i++)if(bd.em.k[i].used)bd.em.k[i].pend=1;
}
static void eget_send(void);
/* every fact for engage admitted: none waiting, none sent and not yet admitted (5.4: DONE or DEFERRED, never SENT) */
static int facts_admitted(void){
 if(bd.sm.pend||bd.sm.prev.pend||bd.sm.stage_ticket||bd.sm.commit.want||bd.sm.commit.late||(bd.sm.commit.ticket&&!bd.sm.commit.admitted)||
    bd.em.stage_ticket||bd.green.want||(bd.green.ticket&&!bd.green.admitted))return 0;
 for(unsigned i=0;i<UB_ENC_QUEUE;i++)if(bd.em.k[i].pend)return 0;
 return 1;
}
/* The ending's evidence for its hook (lifecycle.h ub_life_admitted), once per ending seen: every fact held then admitted,
 * or never admittable (a refusal; the link refused, or no engage client at all). Engage down or busy: no report, the
 * hook's one budget ends its wait; the facts stay queued with no give-up and go when engage answers. */
static void end_check(void){
 if(!bd.end_pending)return;
 if(bd.end_failed||(!link_usable()&&!facts_admitted())){bd.end_pending=0;bd.end_failed=0;ub_life_admitted(bd.end_no,1);return;}
 if(facts_admitted()){bd.end_pending=0;ub_life_admitted(bd.end_no,0);}
}
static void prod_sends(void);
/* the pass's sends, then the ending's check */
static void prod_send(void){
#ifdef UB_HOST_TEST
 if(test_prod.on)test_prod_deliver();
#endif
 if(link_usable())prod_sends();
#ifdef UB_HOST_TEST
 if(test_prod.on)test_prod_deliver();   /* the tests' engage answers at once */
#endif
 end_check();
}
/* the facts older than a waiting COMMIT first, the COMMIT, then the rest; the previous disc's facts, then a late save's
 * unit, then the current disc's; one stage in flight per domain; a COMMIT only while none of this process is open at
 * engage */
static void prod_sends(void){
 if(!bd.sm.stage_ticket){
  int same=bd.sm.commit.want&&equal(bd.sm.commit.scope.disc,bd.sm.all.disc_id);
  uint32_t before=same?bd.sm.pend&~(UB_SUBMEM_SEL|UB_SUBMEM_SYNC):0;
  if(bd.sm.prev.pend)sm_stage_send(SM_PREV,bd.sm.prev.pend);   /* the previous disc's facts are older */
  else if(bd.sm.commit.late)sm_late_send();   /* older than the current disc's facts */
  else if(before)sm_stage_send(SM_CUR,before);
  else if(bd.sm.commit.want&&!bd.sm.commit.ticket)prod_submit_commit();
  else if((!bd.sm.commit.want||!same)&&bd.sm.pend)sm_stage_send(SM_CUR,bd.sm.pend);
 }
 if(!bd.em.stage_ticket)em_send();
 prod_submit_green();
 eget_send();
}
static void commit_adopt(uint32_t save,uint32_t reason,uint32_t media_gen);
/* GREEN: engage's result for the edit it was sent for, adopted only before its COMMIT's due (checked: a result read
 * after it is later than the edit's end, whatever turn reads it first) */
static void green_adopt(int32_t r){
 if(ctl_check(&bd.green.scope,CTL_N_TIME))return;
 bd.green.result=r;
}
/* An engage outcome of one of the producer's tickets (its event's state; a body borrowed). */
static void prod_outcome(const struct ub_bus_outcome *m){
 int terminal=m->state==UB_BUS_M_DONE||m->state==UB_BUS_M_REFUSED||m->state==UB_BUS_M_TERMINAL||m->state==UB_BUS_M_LOST||
              m->state==UB_BUS_M_ABANDONED||m->state==UB_BUS_M_COALESCED;
 if(m->ticket&&m->state==UB_BUS_M_DEFERRED){   /* admitted (5.4: the ending's evidence); its receipt later */
  if(m->ticket==bd.sm.commit.ticket)bd.sm.commit.admitted=1;
  if(m->ticket==bd.green.ticket)bd.green.admitted=1;
 }
 if(!m->ticket||!terminal)return;   /* DEFERRED, SENT, UNKNOWN: its end comes later */
 if(m->ticket==bd.sm.stage_ticket){
  bd.sm.stage_ticket=0;
  if(m->state==UB_BUS_M_REFUSED){ub_log_line("life","disc memory: a fact refused by engage (result %d)",(int)m->result);bd.end_failed=1;}
  else if(m->state==UB_BUS_M_LOST){if(bd.sm.stage_src==SM_LATE)bd.sm.commit.late=1;prod_restage();}   /* the late unit too */
  else if(m->state!=UB_BUS_M_DONE)sm_repend(bd.sm.stage_bits);   /* never admitted: again, for its own disc */
 }else if(m->ticket==bd.em.stage_ticket){
  bd.em.stage_ticket=0;
  if(m->state==UB_BUS_M_REFUSED){ub_log_line("life","encoding memory: a choice refused by engage (result %d)",(int)m->result);bd.end_failed=1;}
  else if(m->state==UB_BUS_M_LOST)prod_restage();
  else if(m->state!=UB_BUS_M_DONE&&bd.em.stage_slot>=0)bd.em.k[bd.em.stage_slot].pend=1;
 }else if(m->ticket==bd.sm.commit.ticket){
  /* the store's admission answer or receipt; anything without proof is UNKNOWN or NOT_SAVED, never SAVED */
  uint32_t save=UB_SYNC_SAVE_UNKNOWN,reason=0,gen=0;
  bd.sm.commit.ticket=0;
  if(m->state==UB_BUS_M_DONE){
   reason=m->body_len>=UB_STORE_DONE_BODY?ub_bus_get32(m->body):0;
   save=m->result==UB_STORE_APPLIED_ONLY||m->result==UB_STORE_NOT_SAVED?UB_SYNC_SAVE_NOT_SAVED:UB_SYNC_SAVE_UNKNOWN;
   if(m->result==UB_STORE_APPLIED_ONLY&&!reason)reason=UB_STORE_W_GATE;
  }else if(m->state==UB_BUS_M_TERMINAL&&m->outcome==UB_BUS_O_APPLIED){
   reason=(uint32_t)m->detail;
   if(m->result==UB_STORE_SAVED){save=UB_SYNC_SAVE_SAVED;gen=(uint32_t)m->value;}
   else if(m->result==UB_STORE_NOT_SAVED)save=UB_SYNC_SAVE_NOT_SAVED;
  }else if(m->state==UB_BUS_M_REFUSED||m->state==UB_BUS_M_ABANDONED)save=UB_SYNC_SAVE_NOT_SAVED;
  if(m->state==UB_BUS_M_LOST)prod_restage();
  if(bd.sm.commit.sent_edit)commit_adopt(save,reason,gen);
 }else if(m->ticket==bd.green.ticket){
  /* GREEN: engage's admission answer or receipt, for the edit it was sent for only */
  int32_t r=UB_SUB_BRIGHT_UNKNOWN;
  bd.green.ticket=0;
  if(m->state==UB_BUS_M_DONE)r=m->result==UB_STORE_APPLIED_ONLY||m->result==UB_STORE_NOT_SAVED?UB_SUB_BRIGHT_ERROR:UB_SUB_BRIGHT_UNKNOWN;
  else if(m->state==UB_BUS_M_TERMINAL&&m->outcome==UB_BUS_O_APPLIED)
   r=m->result==UB_STORE_SAVED?UB_SUB_BRIGHT_SAVED:m->result==UB_STORE_NOT_SAVED?UB_SUB_BRIGHT_ERROR:UB_SUB_BRIGHT_UNKNOWN;
  else if(m->state==UB_BUS_M_REFUSED||m->state==UB_BUS_M_ABANDONED)r=UB_SUB_BRIGHT_ERROR;
  if(bd.green.sent_edit&&bd.green.sent_edit==bd.green.edit&&bd.brightness.phase==UB_SUB_PHASE_COMMIT&&bd.brightness.param==UB_LIVE_BRIGHTNESS&&
     bd.brightness.id==bd.green.edit)green_adopt(r);
  bd.green.sent_edit=0;
 }
}
/* The file this process opened and how (a candidate's READY): the last folder and the disc memory learn only from what
 * really opened here. The memory's mirror of D: a file chosen keeps the D it has there only if it is the disc's file
 * already (subtitle_memory.h disc_learn_selection). The facts for the disc of the candidate's scope. */
static void selection_publish(const struct ctl_scope *s,uint32_t kind) {
 if(!valid_path(bd.current_path))return;
 fact_select(s,kind,bd.current_path);
 if(kind==UB_SUB_KIND_CHOSEN&&bd.sync_memory.active&&!equal(bd.sync_memory.path,bd.current_path)){
  copy(bd.sync_memory.path,bd.current_path,sizeof bd.sync_memory.path);bd.sync_memory.ms=0;
 }
}
static void brightness_snapshot_locked(void);
/* TEXT's file as read (a .sup: none), and the manual encoding in force (TEXT's, for every file) */
static uint32_t text_encoding_packed(void){
 uint32_t enc=0,conf=0,bom=0,forced=0;
 ub_engines.text_encoding_now(&enc,&conf,&bom,&forced);
 if(eng_now()!=&ub_engine_text)enc=conf=bom=0;
 return UB_STATUS_ENC_PACK(enc,conf,forced,bom);
}
static void snapshot(void) {
 struct ub_engine_now tn;
 /* the session of an engine with an encoding chooser (TEXT): the one its record (ENC_OFFER) must name */
 {const struct sub_engine *e=eng_now();if(e&&e->choose_encoding){e->now(&tn);bd.state.text_session=tn.session;}else bd.state.text_session=0;}
 bd.state.active=own_active();bd.state.enabled=bd.state.active&&own_display_on();
 bd.state.display_intent=atomic_read(&bd.display_known)?atomic_read(&bd.preferred_enabled)!=0:UB_DISPLAY_INTENT_UNKNOWN;
 bd.state.text_encoding=text_encoding_packed();
 brightness_snapshot_locked();
 copy(bd.state.current,bd.current_path,sizeof(bd.state.current));
}
static void recovery_publish(void);
static int lines_ready(void);
static void enc_supersede(uint32_t gone);
static void line_end(uint32_t outcome,int32_t value);
static void sv_settle(const struct ub_bus_ref *ref,uint32_t outcome,int32_t result,int32_t detail,int32_t value);
/* A request's end: a deferred one's receipt to its bus session (its ref; a session gone meanwhile discards it, the
 * bus says), and the diagnostic ring. An immediate answer is the bus handler's (sv_mutation). */
static void receipt_put(const struct txn *t,uint32_t outcome,int32_t result,int32_t detail,int32_t value){
 struct ub_sub_receipt *r;
 if(!t->id)return;
 if(t->ref.seq)sv_settle(&t->ref,outcome,result,detail,value);
 r=&bd.state.receipts[bd.state.receipt_next++&(UB_SUB_RECEIPTS-1u)];
 r->id=t->id;r->session=t->session;r->op=t->op;
 r->outcome=outcome;r->result=result;r->detail=detail;r->value=value;
 bd.status_dirty=1;
}
/* a deferred operation's end: its one receipt */
static void txn_finish(struct txn *t,uint32_t outcome,int32_t result,int32_t detail,int32_t value){
 receipt_put(t,outcome,result,detail,value);zero(t,sizeof *t);
}
static void subtitle_set(uint32_t st){
 bd.state.subtitle_state=st;bd.status_dirty=1;
}
static int finish(int result,const char *message) {
 bd.state.result=result;copy(bd.state.message,message,sizeof(bd.state.message));snapshot();return result;
}
/* an answer whose STATUS is rendered at publication (sv_publish_dirty), not here: no snapshot, so no life record read
 * beside the admission's one view (the admission's refusals, GREEN's COMMIT) */
static int answer_dirty(int result,const char *message){
 bd.state.result=result;copy(bd.state.message,message,sizeof(bd.state.message));bd.status_dirty=1;return result;
}

/* GREEN's live edit for TEXT: a preview (not exact) is the output profile's
 * text.brightness while it lasts; a cancel (exact, the old colour back) or a
 * restore outside an edit ends it. A COMMIT applies nothing here: engage's style
 * owner writes the saved percent into the look (STYLE_GREEN_COMMIT), whose new
 * generation ends the edit in the engine. */
static void text_green_follow(uint32_t value,unsigned exact){
 int green=bd.brightness.param==UB_LIVE_BRIGHTNESS;
 if(green&&bd.brightness.phase==UB_SUB_PHASE_PREVIEW&&!exact)ub_engines.text_green((int)ub_brightness_percent(value&255u));
 else if(exact||!green||bd.brightness.phase==UB_SUB_PHASE_NONE)ub_engines.text_green(-1);
}
/* The level to the running engine: PGS scales the palette's colour (not its
 * alpha) at the next presentation; TEXT restyles Classic's fill grey. */
static int text_color_apply_locked(uint32_t value,unsigned exact){
 const struct sub_engine *e=eng_now();
 if(!e)return UB_NO_ENGINE;
 own_set_level(value&255u);
 if(e==&ub_engine_text)text_green_follow(value,exact);
 return UB_OK;
}
static int text_level_apply_locked(unsigned value){return text_color_apply_locked(value,0);}
static int brightness_surface_locked(uint32_t *color){
 if(!own_active())return 0;
 *color=0xff000000u|own_level()*0x010101u;return 1;
}
static void brightness_snapshot_locked(void){
 uint32_t color=0;int live=brightness_surface_locked(&color);
 unsigned level=live?(color&255u):bds.text_level;
 bd.state.text_level=level;bd.state.brightness_percent=ub_brightness_percent(level);
 bd.state.brightness_known=live&&!bd.brightness.fault&&((color>>8)&255u)==level&&((color>>16)&255u)==level;
 bd.state.brightness_available=bd.state.brightness_known&&bd.brightness.seed_ok&&!bd.brightness.seed_pending&&
  ctl_live();
 bd.state.brightness_edit=bd.brightness.id;bd.state.brightness_edit_epoch=bd.brightness.epoch;
 bd.state.brightness_base_raw=bd.brightness.base_level;bd.state.brightness_phase=bd.brightness.phase;
 bd.state.brightness_owner_pid=bd.brightness.owner;bd.state.brightness_owner_session=bd.brightness.owner_session;
 bd.state.brightness_commit_seq=bd.brightness.commit_seq;bd.state.brightness_commit_epoch=bd.brightness.commit_epoch;
 bd.state.brightness_commit_percent=bd.brightness.commit_percent;bd.state.brightness_commit_level=bd.brightness.commit_level;
 bd.state.edit_param=bd.brightness.param;
 bd.state.sync_ms=sync_read(&bd.state.sync_gen);bd.state.sync_gen>>=1;
 bd.state.sync_caps=(atomic_read(&bd.sync_window)?UB_STATUS_SYNC_WINDOW:0)|(lines_ready()?UB_STATUS_SYNC_LINES:0);
}
/* the level kept for this process to the engine that runs (the
 * seed's, at its arrival or at an engine's start); none running: kept. */
static int text_level_restore_locked(void){
 int rc;
 bd.brightness.seed_pending=0;
 rc=text_level_apply_locked(bds.text_level);
 if(rc==UB_NO_ENGINE)rc=UB_OK;   /* the next engine starts with text_level */
 bd.brightness.fault=rc!=UB_OK;
 return rc;
}
static int text_level_restore(void){
 int rc;rc=text_level_restore_locked();return rc;
}
static int text_level_set(unsigned value){
 int rc;char message[96];
 if(value>UB_TEXT_LEVEL_MAX)return finish(UB_BAD_PATH,"Invalid subtitle text level");
 rc=text_level_apply_locked(value);   /* admitted live (ctl_admit) */
 if(!rc){bds.text_level=value;bd.brightness.fault=0;bd.brightness.seed_pending=0;}
 if(rc==UB_NO_ENGINE)return finish(rc,"No active subtitle text surface");
 snprintf(message,sizeof message,"Subtitle text level %u set",value);
 return finish(UB_OK,message);
}

static void brightness_edit_end(void){
 atomic_write(&bd.sync_window,0);
 bd.brightness.phase=UB_SUB_PHASE_NONE;bd.brightness.id=bd.brightness.epoch=bd.brightness.owner=bd.brightness.owner_session=0;
 bd.brightness.param=UB_LIVE_BRIGHTNESS;bd.status_dirty=1;
}
/* ---- the synchronization offset D: changes, the player's row, commits ------ */
/* PGS and TEXT take D in ms from its owner (sub_sync.h, #1): once started or set
 * in ms they no longer read the records' seconds */
static void sync_push_own(void){
 const struct sub_engine *e=eng_now();
 if(e)e->set_sync_ms(sync_now());
}
/* D := ms (normalized); 1 when it changed. The engine takes it at
 * once (a new epoch: nothing planned for the old D is shown). */
static int sync_store(int32_t ms){
 ms=ub_sync_norm(ms);
 if(ms==sync_now())return 0;
 __atomic_add_fetch(&bds.sync_gen,1,__ATOMIC_ACQ_REL);   /* odd: being written */
 __atomic_store_n(&bd.sync_ms,ms,__ATOMIC_RELEASE);
 if(__atomic_add_fetch(&bds.sync_gen,1,__ATOMIC_ACQ_REL)==0)__atomic_add_fetch(&bds.sync_gen,2,__ATOMIC_ACQ_REL);   /* even, never 0 */
 sync_push_own();
 ub_clock_wake();
 return 1;
}
/* D := ms from the worker (an edit, a file change). */
static int sync_set(int32_t ms){
 int changed;
 changed=sync_store(ms);
 if(changed)bd.status_dirty=1;
 return changed;
}
/* A save of D for path (the file shown): the window's COMMIT (edit != 0, the user's: STORE_COMMIT_SUBMEM, its result
 * the receipt's) or the player's own row (edit 0: a learned fact, staged, LATER). Only a file its engine has read (a
 * file still being read may never be: its D applies, unsaved: STALE), and only with a disc memory for the playback of
 * its scope (NO_MEMORY), in the record of that scope's disc. The mirror (sync_memory) follows at once, while the
 * file is still the current source. Called when the save is accepted (its scope's), never later. */
static int cand_row_park(const struct ctl_scope *s,const char *path,int32_t ms,uint32_t gen);
static void sync_commit_stage_for(const struct ctl_scope *s,uint32_t edit,uint32_t request_seq,const char *path,int32_t ms,uint32_t gen){
 uint32_t save,*pend=0;int busy=edit&&sm_commit_busy();
 if(edit&&!busy)bd.sm.commit.scope=*s;   /* the COMMIT's scope: its disc, whatever plays when it is sent, and its due */
 if(!edit&&cand_row_park(s,path,ms,gen))save=UB_SYNC_SAVE_LATER;   /* the row while its file loads: recorded at its READY */
 else if(!valid_path(path)||!equal(path,bd.committed_path)||!ub_sub_path_ok(path,UB_SUB_PATH_BYTES))save=UB_SYNC_SAVE_STALE;
 else if(fact_sync(s,path,ms,&pend))save=UB_SYNC_SAVE_NO_MEMORY;
 else{
  if(gen==bd.sync_source_gen){copy(bd.sync_memory.path,path,sizeof bd.sync_memory.path);bd.sync_memory.ms=ub_sync_norm(ms);bd.sync_memory.active=1;}
  if(edit){
   bd.sm.commit.edit=edit;bd.sm.commit.reason=bd.sm.commit.media_gen=0;
   if(busy){   /* one still open at engage or late (a stuck stick): staged instead, its outcome unconfirmed; the unit
                * sm.commit holds stays */
    *pend|=UB_SUBMEM_SYNC;save=UB_SYNC_SAVE_UNKNOWN;
    ub_log_line("life","sync save: the previous one is still open at engage or not sent yet; staged, its outcome unconfirmed");
   }else if(!link_usable())save=UB_SYNC_SAVE_NOT_SAVED;   /* no engage: applied here only */
   else{
    bd.sm.commit.want=1;bd.sm.commit.late_superseded=0;bd.sm.commit.ms=ub_sync_norm(ms);copy(bd.sm.commit.path,path,sizeof bd.sm.commit.path);
    save=UB_SYNC_SAVE_SAVING;
   }
  }else{*pend|=UB_SUBMEM_SYNC;save=UB_SYNC_SAVE_LATER;}
 }
 bd.state.sync_save=save;bd.state.sync_commit_seq=request_seq;bd.state.sync_commit_ms=ms;bd.status_dirty=1;
}
/* the player's own Synchronization row, where no window exists (1.85, or 1.82
 * without the ui module's window): D := 1000 * s', saved as an OK in the
 * window would be (a Set_Attr post, accepted with its playback's scope s): the source and D are taken together, and
 * the fact for the scope's disc is recorded in the same step (no switch and no playback change falls between). */
static void sync_row_edit(const struct ctl_scope *s,int32_t seconds){
 (void)sync_store(seconds*1000);
 sync_commit_stage_for(s,0,0,bd.sync_source,sync_now(),bd.sync_source_gen);
}
/* The D a source would get now: its own if it is the current one,
 * the disc memory's when it holds that very file, else 0. */
static int32_t sync_for_source(const char *source){
 if(equal(source,bd.sync_source))return sync_now();
 return bd.sync_memory.active&&equal(bd.sync_memory.path,source)?bd.sync_memory.ms:0;
}
/* source becomes the one D belongs to, with D d: nothing (a row edit from the player's Set_Attr post, recorded for its
 * own source when it was taken) falls between (one step). 1 when D changed. */
static int sync_install_source(const char *source,int32_t d){
 int changed;
 copy(bd.sync_source,source,sizeof bd.sync_source);
 if(!++bd.sync_source_gen)bd.sync_source_gen=1;
 SWITCH_SEAM(3);
 changed=sync_store(d);
 if(bd.brightness.param==UB_LIVE_SYNC&&bd.brightness.phase==UB_SUB_PHASE_PREVIEW)brightness_edit_end();   /* its D was for the old file */
 if(bd.state.sync_save!=UB_SYNC_SAVE_SAVING)bd.state.sync_save=UB_SYNC_SAVE_NONE;
 bd.status_dirty=1;
 return changed;
}
/* no engine lock. A subtitle source opened (any engine): D belongs
 * to it. The same source again (reload, retry, a natural re-Open) keeps D;
 * another gets sync_for_source's. */
static void sync_follow_source(const char *source){
 if(!valid_path(source)||equal(source,bd.sync_source))return;
 (void)sync_install_source(source,sync_for_source(source));
}
/* play_dat b3 follows D: 0 while the window edits it, else the nearest whole
 * seconds, so the player's own row shows and steps from what is in effect.
 * Written only when it differs. */
static void sync_playdat_mirror(void){
 uint32_t g;int w=(int)atomic_read(&bd.sync_window);
 if(open_waits_hint())return;   /* the waiting Open's play_dat is stock's until its decision */
 (void)sync_read(&g);
 if(g==bd.sync_b3_gen&&w==bds.sync_b3_window)return;
 if(!ub_playdat_set_sync((int8_t)(w?0:ub_sync_legacy(sync_now())))){bd.sync_b3_gen=g;bds.sync_b3_window=w;}
}
/* A sync COMMIT's end (its save answered, decided here, or not in time): the edit ends, the receipt carries the save's
 * outcome (APPLIED, detail UB_SYNC_SAVE_*: D was applied either way), and STATUS's sync_saved its first terminal
 * result with the store's reason and media_gen. */
static void sync_saved_end(int32_t ms){
 bd.state.sync_saved.edit_id=bd.brightness.id;bd.state.sync_saved.value_ms=ms;
 bd.state.sync_saved.saved=(uint8_t)bd.state.sync_save;bd.state.sync_saved.reason=(uint8_t)bd.sm.commit.reason;
 bd.state.sync_saved.media_gen=bd.state.sync_save==UB_SYNC_SAVE_SAVED?bd.sm.commit.media_gen:0;
 bd.sm.commit.edit=0;
 brightness_edit_end();
 txn_finish(&bd.commit_txn,UB_BUS_O_APPLIED,UB_OK,(int32_t)bd.state.sync_save,ms);
}
/* engage's outcome of the COMMIT sent for an edit: kept only while that edit's COMMIT still waits and before its due
 * (checked: a later result is not shown, 4.1, 6.4) */
static void commit_adopt(uint32_t save,uint32_t reason,uint32_t media_gen){
 int same=bd.sm.commit.sent_edit==bd.sm.commit.edit&&bd.brightness.param==UB_LIVE_SYNC&&bd.brightness.phase==UB_SUB_PHASE_COMMIT&&
          bd.brightness.id==bd.sm.commit.edit&&bd.state.sync_save==UB_SYNC_SAVE_SAVING;
 bd.sm.commit.sent_edit=0;
 if(!same||ctl_check(&bd.sm.commit.scope,CTL_N_TIME))return;
 bd.sm.commit.reason=reason;bd.sm.commit.media_gen=media_gen;bd.state.sync_save=save;bd.status_dirty=1;
}
/* every worker tick: the window's edit, the COMMIT's end, play_dat b3. */
static void sync_line_poll(void);
static void sync_tick(void){
 {uint32_t w=bd.brightness.param==UB_LIVE_SYNC&&bd.brightness.phase!=UB_SUB_PHASE_NONE;
  if(w!=atomic_read(&bd.sync_window)){atomic_write(&bd.sync_window,w);bd.status_dirty=1;}}
 if(bd.brightness.param==UB_LIVE_SYNC&&bd.brightness.phase==UB_SUB_PHASE_COMMIT){
  uint32_t r=bd.state.sync_save;
  /* no answer by its due (a stuck stick, engage gone; no clock is late): ended here, honestly unconfirmed, before
   * the bus's 30 s */
  if(r==UB_SYNC_SAVE_SAVING&&ctl_late(bd.sm.commit.scope.due)){
   r=bd.state.sync_save=UB_SYNC_SAVE_UNKNOWN;
   if(bd.sm.commit.want)sm_commit_restage();   /* never sent: its D goes as a fact instead */
  }
  if(r!=UB_SYNC_SAVE_SAVING){
   sync_saved_end(bd.state.sync_commit_ms);   /* the D it committed, not D now (another playback's may be) */
   copy(bd.state.message,r==UB_SYNC_SAVE_SAVED?"Synchronization saved":r==UB_SYNC_SAVE_NO_MEMORY?
    "Synchronization applied; this disc has no memory":r==UB_SYNC_SAVE_STALE?"Synchronization applied; not saved (file changed)":
    r==UB_SYNC_SAVE_UNKNOWN?"Synchronization applied; USB save may not have completed":"Synchronization applied; not saved to USB",sizeof bd.state.message);
   bd.status_dirty=1;
  }
 }
 sync_line_poll();
 {int r=lines_ready();if(r!=bd.lines_ready_seen){bd.lines_ready_seen=r;bd.status_dirty=1;}}   /* readiness alone changes the status (LINES) */
 sync_playdat_mirror();
 pair_step();   /* play_dat b0 and b2: the file's pair while it is shown, else the player's */
 /* TEXT read its file again (a manual encoding, detection again): published at once, not
  * with whatever publishes next */
 if(text_encoding_packed()!=bd.state.text_encoding)bd.status_dirty=1;
 {struct ub_engine_now tn;uint32_t ts=0;   /* TEXT's new session: the encoding offer's owner (ENC_OFFER) */
  if(eng_now()==&ub_engine_text){ub_engine_text.now(&tn);ts=tn.session;}
  if(ts!=bd.state.text_session)bd.status_dirty=1;}
 /* TEXT's encoding record for its file (ENC_OFFER): copied when its seq moves (TEXT keeps it in RAM); another
  * engine's session never matches it (offer_current) */
 if(eng_now()==&ub_engine_text){uint32_t q=ub_engines.text_choice_now(&bd.enc_rec,bd.enc_rec.seq);if(!q)zero(&bd.enc_rec,sizeof bd.enc_rec);}
}
/* Death/Close is a one-shot abort, never a recurring recovery
 * writer if graphics reject the restoration. The saved RAM intent is retained.
 * A synchronization preview goes back to the D it started from. */
static int brightness_cancel(unsigned terminal){
 int rc;
 if(bd.brightness.phase!=UB_SUB_PHASE_PREVIEW)return UB_STALE;
 if(bd.brightness.param==UB_LIVE_SYNC){(void)sync_set(bd.brightness.sync_base);brightness_edit_end();return UB_OK;}
 rc=text_color_apply_locked(bd.brightness.base_color,1);
 /* One transient error may be retried. A persistent error ends the preview
  * honestly, with a fault and the saved intent for the next valid Open or
  * explicit selection, rather than a recurring graphics writer. */
 if(rc)bd.brightness.cancel_failures++;
 if(!rc||terminal||rc==UB_NO_ENGINE||bd.brightness.cancel_failures>=2){
  bds.text_level=bd.brightness.base_desired;brightness_edit_end();
 }
 if(rc)bd.brightness.fault=1;else bd.brightness.fault=0;
 return rc;
}
/* UB_LIVE_SYNC: the same transaction for D. BEGIN needs a
 * subtitle source; a PREVIEW applies D at once (never saved); CANCEL goes back;
 * COMMIT asks the helper to keep D for the disc (sync_commit_stage). */
/* Line now (UB_SUB_EDIT_LINE): asked of the engine that owns the cue index (TEXT
 * own's producer, PGS's worker; sub_sync.h ub_sync_line_pick), answered on a
 * later controller tick. The RED anchor: the start of the line the last RED
 * applied, valid only while D is still the D that RED applied (its generation);
 * a repeated RED then goes to the line before it, not to the same one again. */
#define UB_LINE_K_MS 250        /* the viewer's reaction and the key's way while playing (device constant K: to be measured) */
#define UB_LINE_WAIT_MS 2000u
/* the session and D generation of an own engine now (the engine's own snapshot,
 * sub_sync.h ub_engine_now; its answer names those it was asked in) */
static void line_engine_now(uint32_t engine,uint32_t *session,uint32_t *sync_gen){
 struct ub_engine_now n;const struct sub_engine *e=eng_now();
 zero(&n,sizeof n);
 if(e&&e->id==engine)e->now(&n);
 *session=n.session;*sync_gen=n.sync_gen;
}
/* the question out ends: its receipt (the link waits for it, not for the OK) */
static void line_end(uint32_t outcome,int32_t value){
 if(!bd.line_q.seq)return;
 bd.line_q.seq=0;txn_finish(&bd.line_q.txn,outcome,outcome==UB_BUS_O_APPLIED?UB_OK:outcome==UB_BUS_O_REFUSED?UB_PARSE_ERROR:UB_STALE,0,value);
}
/* the active own engine has its cue index (TEXT own parsed, PGS indexed): line now can work */
static int lines_ready(void){   /* TEXT: cues scheduled; PGS: the index complete and in PTS order (line_ready) */
 struct ub_engine_now n;const struct sub_engine *e=eng_now();
 if(!e)return 0;
 e->now(&n);
 return n.line_ready;
}
static int sync_line_ask(const struct ub_sub_req *r,int dir){
 uint32_t g,engine,session,egen;int64_t anchor;const struct sub_engine *e=eng_now();   /* a cue index: post_line */
 line_end(UB_BUS_O_STALE,0);   /* one question at a time: a newer one replaces it */
 if(!++bd.line_seq_next)bd.line_seq_next=1;
 engine=e->id;line_engine_now(engine,&session,&egen);
 (void)sync_read(&g);
 anchor=dir<0&&bds.line_anchor.gen==g&&bds.line_anchor.edit==bd.brightness.id&&bds.line_anchor.engine==engine&&bds.line_anchor.session==session?bds.line_anchor.start90:-1;
 e->line_ask(bd.line_seq_next,dir,UB_LINE_K_MS,anchor);
 bd.line_q.seq=bd.line_seq_next;bd.line_q.gen=g;bd.line_q.dir=dir;bd.line_q.engine=engine;bd.line_q.session=session;
 bd.line_q.edit=bd.brightness.id;bd.line_q.source_gen=bd.sync_source_gen;bd.line_q.txn=bd.txn_now;(void)r;
 bd.line_q.scope=bd.adm;   /* the admission's: its playback and its UB_LINE_WAIT_MS */
 return finish(UB_OK,dir<0?"Looking for the last line":"Looking for the next line");
}
/* The answer to the question out, its identity compared and the question's one decision GO (sync_line_poll): the line
 * becomes D (or "no line there"). */
static void line_apply(const struct ub_line_ans *a,uint32_t session){
 CTL_FRESH();
 if(!a->ok||!ub_sync_valid(a->d_ms)){copy(bd.state.message,"No line there",sizeof bd.state.message);line_end(UB_BUS_O_REFUSED,0);return;}
 (void)sync_set(a->d_ms);
 if(bd.line_q.dir<0){(void)sync_read(&bds.line_anchor.gen);bds.line_anchor.start90=a->start90;bds.line_anchor.edit=bd.line_q.edit;bds.line_anchor.engine=bd.line_q.engine;bds.line_anchor.session=session;}
 else bds.line_anchor.start90=-1;   /* a BLUE starts the RED series again */
 copy(bd.state.message,bd.line_q.dir<0?"Last line now":"Next line now",sizeof bd.state.message);line_end(UB_BUS_O_APPLIED,a->d_ms);
}
/* controller tick: the question's every end decided at one moment: the evidence first (the engine's
 * answer, D's generation, the engine's session: fast reads), then one check of the question's scope: ENDED: ctl_settle ends it
 * ABORTED, nothing here; LATE: STALE "No line found"; else another engine: STALE; an answer whose edit, file, session or D
 * moved: STALE; an answer as asked: applied */
static void sync_line_poll(void){
 struct ub_line_ans a;uint32_t g=0,session=0,egen=0;int got,same,ok=0,v;const struct sub_engine *e=eng_now();
 if(!bd.line_q.seq)return;
 same=e&&e->id==bd.line_q.engine;
 got=same&&e->line_answer(bd.line_q.seq,&a);
 if(got){
  (void)sync_read(&g);line_engine_now(bd.line_q.engine,&session,&egen);
  ok=g==bd.line_q.gen&&a.session==bd.line_q.session&&session==a.session&&egen==a.sync_gen&&
     bd.brightness.param==UB_LIVE_SYNC&&bd.brightness.phase==UB_SUB_PHASE_PREVIEW&&bd.brightness.id==bd.line_q.edit&&
     bd.sync_source_gen==bd.line_q.source_gen&&equal(bd.brightness.edit_source,bd.sync_source);
 }
 v=ctl_check(&bd.line_q.scope,CTL_N_LIVE|CTL_N_TIME);
 if(v==CTL_ENDED)return;
 if(v==CTL_LATE||(!got&&!same)){copy(bd.state.message,"No line found",sizeof bd.state.message);line_end(UB_BUS_O_STALE,0);return;}
 if(!got)return;
 if(!ok){copy(bd.state.message,"Synchronization changed meanwhile",sizeof bd.state.message);line_end(UB_BUS_O_STALE,0);return;}
 line_apply(&a,session);
}
static int sync_request(const struct ub_sub_req *r){
 int32_t v=(int32_t)r->live.value;
 switch(r->op){
 case UB_SUB_EDIT_PREVIEW:   /* value and source: ctl_admit (pre_edit) */
  line_end(UB_BUS_O_STALE,0);   /* a line question out: this preview replaces its answer */
  (void)sync_set(v);
  return finish(UB_OK,"Synchronization preview");
 case UB_SUB_EDIT_CANCEL:
  if(bd.adm_live)line_end(UB_BUS_O_STALE,0);   /* a line question out: dropped with the edit (after E1: ctl_settle's) */
  (void)brightness_cancel(0);
  return finish(UB_OK,"Previous synchronization restored");
 case UB_SUB_EDIT_COMMIT:   /* admitted by ctl_admit: value, source, liveness (after E1: PLAYBACK; the settle reverts the
                              * PREVIEW), then a LINE out (BUSY) and LAG (post_commit) */
  /* the save under the admission's scope: its disc and its one deadline (UB_SYNC_COMMIT_WAIT_MS) */
  sync_commit_stage_for(&bd.adm,bd.brightness.id,r->seq,bd.sync_source,sync_now(),bd.sync_source_gen);
  bd.commit_txn=bd.txn_now;   /* its receipt when the save ends (sync_tick) */
  bd.brightness.phase=UB_SUB_PHASE_COMMIT;bd.brightness.commit_seq=r->seq;bd.brightness.commit_epoch=bd.brightness.epoch;
  return finish(UB_OK,"Synchronization applied; saving");
 case UB_SUB_EDIT_LINE:   /* direction and the cue index: ctl_admit */
  return sync_line_ask(r,v);
 }
 return finish(UB_BAD_PATH,"Unknown synchronization operation");
}
/* The live edit (EDIT_*): one at a time, named by its client's edit id and owned by the bus session
 * that began it (its DETACHED or GONE reverts it, sv_session). BEGIN needs the parameter's surface; a PREVIEW never
 * saves; CANCEL goes back; COMMIT saves: deferred until the save's answer. */
static int brightness_request(const struct ub_sub_req *r){
 uint32_t color=0;int rc;
 /* admitted by ctl_admit: the form, the slot (BEGIN), the edit's identity (the others), the value and the source, liveness,
  * then a COMMIT being saved (BUSY), a source and its reading (sync BEGIN), the surface (GREEN) */
 if(r->op==UB_SUB_EDIT_BEGIN){
  if(r->live.param==UB_LIVE_SYNC){
   /* the baseline and the row's exclusion in one step: a row edit is wholly before (in the baseline) or after
    * (refused) */
   bd.brightness.phase=UB_SUB_PHASE_PREVIEW;bd.brightness.id=r->live.edit;bd.brightness.epoch=bd.state.epoch;
   bd.brightness.owner=r->pid;bd.brightness.owner_session=r->session;bd.brightness.param=UB_LIVE_SYNC;
   bd.brightness.sync_base=sync_now();copy(bd.brightness.edit_source,bd.sync_source,sizeof bd.brightness.edit_source);
   SWITCH_SEAM(11);
   atomic_write(&bd.sync_window,1);   /* from now the row does not edit D */
   bd.brightness.commit_seq=bd.brightness.commit_epoch=bd.brightness.commit_percent=bd.brightness.commit_level=0;
   bd.status_dirty=1;return finish(UB_OK,"Synchronization preview ready");
  }
  (void)brightness_surface_locked(&color);   /* green_ready() admitted it */
  bd.brightness.phase=UB_SUB_PHASE_PREVIEW;bd.brightness.id=r->live.edit;bd.brightness.epoch=bd.state.epoch;
  bd.brightness.owner=r->pid;bd.brightness.owner_session=r->session;bd.brightness.param=UB_LIVE_BRIGHTNESS;
  bd.brightness.base_color=color;bd.brightness.base_level=color&255u;bd.brightness.base_desired=bds.text_level;
  bd.brightness.cancel_failures=0;
  bd.brightness.commit_seq=bd.brightness.commit_epoch=bd.brightness.commit_percent=bd.brightness.commit_level=0;
  return finish(UB_OK,"Brightness preview ready");
 }
 if(bd.brightness.param==UB_LIVE_SYNC)return sync_request(r);
 switch(r->op){
 case UB_SUB_EDIT_PREVIEW:
  return text_level_set(ub_brightness_level((unsigned)r->live.value));
 case UB_SUB_EDIT_CANCEL:
  rc=brightness_cancel(0);
  return finish(rc,rc?(bd.brightness.phase==UB_SUB_PHASE_NONE?
   "Brightness restore failed; saved level kept for next subtitle load":"Previous brightness could not be restored"):
   "Previous brightness restored");
 case UB_SUB_EDIT_COMMIT:
  {
   /* the level in force: post_commit admitted it equal to the request's level (green_ready's surface, LAG), so it is
    * taken from the request, with no second read of the surface or the life record */
   unsigned level=ub_brightness_level((unsigned)r->live.value);
   /* GREEN's save is one op on engage (STYLE_GREEN_COMMIT): the percent and, for a TEXT edit, the scope its
    * preview was shown in, together (no separate record, by construction); the receipt with engage's (two hops) */
   int scope;
   scope=eng_now()==&ub_engine_text?ub_engines.text_green_commit():0;
   zero(&bd.green.body,sizeof bd.green.body);
   bd.green.body.percent=(uint16_t)r->live.value;bd.green.body.is_text=scope>0;bd.green.body.scope=(uint8_t)(scope>0?scope:0);
   bd.green.body.edit_id=bd.brightness.id;bd.green.body.play_gen=bd.state.epoch;
   bd.green.want=1;bd.green.edit=bd.brightness.id;bd.green.result=-1;
   bd.brightness.phase=UB_SUB_PHASE_COMMIT;bd.brightness.commit_seq=r->seq;
   bd.brightness.commit_epoch=bd.brightness.epoch;bd.brightness.commit_percent=(uint32_t)r->live.value;
   bd.brightness.commit_level=level;bds.text_level=level;
   bd.commit_txn=bd.txn_now;   /* its receipt with engage's (brightness_tick) */
   bd.green.scope=bd.adm;   /* the admission's: its one deadline (UB_BRIGHT_SAVE_WAIT_MS) */
  }
  return answer_dirty(UB_OK,"Brightness applied; saving choice");
 }
 return finish(UB_BAD_PATH,"Unknown brightness operation");
}
/* A brightness COMMIT's end: engage's receipt for exactly this edit's STYLE_GREEN_COMMIT (prod_outcome), or none within
 * UB_BRIGHT_SAVE_WAIT_MS: the edit ends and its receipt says the save's result (APPLIED: the level is in effect either
 * way; detail UB_SUB_BRIGHT_*, UNKNOWN without an answer: never "saved" without proof). The edit's owner going away is
 * its bus session's DETACHED or GONE (sv_session), not polled. */
static void brightness_tick(void){
 if(bd.brightness.phase==UB_SUB_PHASE_COMMIT&&bd.brightness.param==UB_LIVE_BRIGHTNESS){
  int32_t result=bd.green.edit==bd.brightness.id?bd.green.result:-1,percent=(int32_t)bd.brightness.commit_percent;
  if(result<0&&ctl_late(bd.green.scope.due)){result=UB_SUB_BRIGHT_UNKNOWN;bd.green.want=0;}   /* its due (no clock is late) */
  if(result<0)return;
  bd.green.edit=0;bd.green.result=-1;
  brightness_edit_end();
  copy(bd.state.message,result==UB_SUB_BRIGHT_SAVED?"Brightness saved":result==UB_SUB_BRIGHT_UNKNOWN?"Brightness applied; USB save result is unconfirmed":"Brightness applied; not saved to USB",sizeof bd.state.message);
  txn_finish(&bd.commit_txn,UB_BUS_O_APPLIED,UB_OK,result,percent);
 }
}
/* Called before an engine starts. A preview cannot cross engine epochs;
 * an already authorized COMMIT remains immutable until its save ACK. */
static void brightness_before_open(void){
 if(bd.brightness.phase==UB_SUB_PHASE_PREVIEW&&bd.brightness.param==UB_LIVE_BRIGHTNESS){
  (void)brightness_cancel(1);
 }
}
/* One publication per request. OK and LIMIT publish the new list, errors an empty
 * one; a busy lock and a changed stick keep the previous one. A Close/Open meanwhile invalidates
 * the result without publishing a list into the new playback epoch. */
/* The catalogue's own answer (the CATALOGUE topic), and the last answer's line with it. */
static int cat_finish(int result,const char *message){
 bd.state.cat_result=result;copy(bd.state.cat_message,message,sizeof bd.state.cat_message);bd.cat_dirty=1;
 return finish(result,message);
}
static int pick_publish(int rc,const struct ub_catalogue *list,const char *msg,uint32_t epoch,uint64_t generation) {
 if(epoch!=bd.state.epoch || generation!=life_stamp())return cat_finish(UB_STALE,"Playback changed; refresh the menu");
 /* the process is exiting (SessionEnd(0) closed the libufs gate): a listing cut by a refusal says nothing */
 if(ub_bd_ufs_closing())return cat_finish(UB_STALE,"Playback changed; refresh the menu");
 if(rc==PICK_BUSY)return cat_finish(UB_STALE,"USB busy; try again");
 if(rc==PICK_CHANGED)return cat_finish(UB_STALE,"USB stick changed; try again");
 bd.state.count=list->count;bd.state.cat_kind=list->kind;copy(bd.state.dir,list->dir,sizeof(bd.state.dir));
 for(uint32_t i=0;i<UB_MAX_ITEMS;i++)bd.state.items[i]=list->items[i];
 if(!++bd.state.cat_rev)bd.state.cat_rev=1;
 if(rc==PICK_NO_LOCK)return cat_finish(UB_IO_ERROR,"USB access unavailable");
 if(rc==PICK_NO_STICK)return cat_finish(UB_IO_ERROR,"No USB stick");
 /* The tile lists on every opening: a plain successful listing must not hide
  * why sub.srt is shown. Errors and limits keep their own, newer message. */
 return cat_finish(rc,msg?msg:bd.hint_failed&&rc==UB_OK?UB_REMEMBERED_MISSING:list->message);
}
static uint32_t io_ticket_next(void){if(!++bd.io_ticket)bd.io_ticket=1;return bd.io_ticket;}
/* The listing in flight is superseded (a newer listing): cancelled on the io thread, nothing published but the
 * CATALOGUE topic's pending id (its client sees its listing gone). */
static void listing_supersede(void){
 if(!bd.list_q.ticket)return;
 ub_io_list_cancel(bd.list_q.ticket);
 receipt_put(&bd.list_q.txn,UB_BUS_O_STALE,UB_STALE,0,0);
 zero(&bd.list_q,sizeof bd.list_q);bd.first_pending=0;
 bd.state.cat_pending=0;bd.cat_dirty=1;
}
/* One listing request, posted to the io thread; its id is its ticket (the LIST query's answer names it,
 * UB_SUB_R_LISTING). Its catalogue, result and line are installed together once its result is taken
 * (listing_results), then the CATALOGUE topic names it. An invalid folder is answered at once. Only this thread
 * posts. */
static int listing_post(int kind,const char *arg){
 char directory[UB_PATH_BYTES];
 if(kind==PICK_LIST&&!valid_path(arg))return finish(UB_BAD_PATH,"Invalid USB directory");
 copy(directory,kind==PICK_FLAT&&!valid_path(arg)?"/mnt/usb":arg,sizeof(directory));
 listing_supersede();
 bd.list_q.ticket=io_ticket_next();bd.list_q.txn=kind==PICK_START?(struct txn){0}:bd.txn_now;bd.list_q.kind=kind;
 bd.list_q.epoch=bd.state.epoch;bd.list_q.stamp=life_stamp();
 if(kind==PICK_START)bd.first_pending=1;
 bd.state.cat_pending=bd.list_q.ticket;bd.cat_dirty=1;
 ub_io_list(bd.list_q.ticket,kind,directory);
 return UB_OK;
}
static int catalogue(const char *path){return listing_post(PICK_LIST,path);}
/* fallback: the folder listed when the stick holds too many files for one list (the menu's remembered one) */
static int catalogue_flat(const char *fallback){return listing_post(PICK_FLAT,fallback);}
/* The io thread's listing result, taken on every pass whatever list_q holds (a stale one is dropped and its
 * cell freed, so the cell never wedges): the current one is published, its header with it, read in place. */
static void listing_results(void){
 uint32_t t;int rc;const char *msg;const struct ub_catalogue *list;
 if(!ub_io_take_list(&t,&rc,&msg,&list))return;
 if(t==bd.list_q.ticket){
  struct txn txn=bd.list_q.txn;int start=bd.list_q.kind==PICK_START;uint32_t epoch=bd.list_q.epoch;uint64_t stamp=bd.list_q.stamp;
  bd.state.cat_list=t;bd.state.cat_pending=0;
  zero(&bd.list_q,sizeof bd.list_q);
  rc=pick_publish(rc,list,msg,epoch,stamp);
  if(txn.id)receipt_put(&txn,rc==UB_OK||rc==UB_LIMIT?UB_BUS_O_APPLIED:rc==UB_STALE?UB_BUS_O_STALE:UB_BUS_O_REFUSED,rc,0,0);
  if(start){
   bd.first_pending=0;
   /* A listing error says more; otherwise the first status says the remembered file's notice. hint_failed stays set for later
    * listings until a file is chosen or the subtitle session ends. */
   if(bd.hint_failed&&(rc==UB_OK||rc==UB_LIMIT)){copy(bd.state.message,UB_REMEMBERED_MISSING,sizeof bd.state.message);copy(bd.state.cat_message,UB_REMEMBERED_MISSING,sizeof bd.state.cat_message);}
  }
  bd.status_dirty=1;
 }
 ub_io_list_done();
}
static int listed_file(const char *path) {
 uint32_t i;for(i=0;i<bd.state.count;i++)if(bd.state.items[i].kind==UB_KIND_FILE && equal(path,bd.state.items[i].path))return 1;
 return 0;
}

/* before anything stops. The record of the engine that holds the
 * subtitle now: TEXT's own (PGS keeps none; Helper's kept settings decide). */
static void settings_base(int32_t out[5]) {
 zero(out,5*sizeof *out);
 if(eng_now()==&ub_engine_text)ub_engines.text_attrs(out);
 out[0]=0;out[UB_ATTR_SYNC]=0;   /* D is not a field of the record (sync_ms) */
}
/* The settings of now, which every engine
 * switch hands over, in either direction (one external-subtitle product):
 * Helper's own record (settings, kept by the Set_Attr hook). A field it does
 * not know yet (no record since this session's Open) comes from play_dat,
 * else (unreadable, or held this instant) from base, the record of the engine
 * that held the subtitle before the switch; either way it is known from then
 * on, so it survives an engine that keeps less (PGS: only the sync). A whole
 * record (selector 0) into out. */
static void settings_resolve(int32_t out[5],const int32_t base[5]) {
 int32_t pd[5];uint32_t display,i,mask;int got=0;
 mask=bd.settings.mask;
 if(mask!=UB_SETTINGS_ALL){CTL_SLOW(3);got=!ub_playdat_attrs(pd,&display);}
 for(i=1;i<5;i++)if(!(bd.settings.mask>>i&1u)){bd.settings.rec[i]=got?pd[i]:base[i];bd.settings.mask|=1u<<i;bd.settings.gen++;}
 for(i=0;i<5;i++)out[i]=bd.settings.rec[i];
 out[0]=0;
}
enum { CAND_USER=1, CAND_RELOAD, CAND_NATURAL, CAND_RETRY, CAND_RESTORE };
enum { CP_NONE=0, CP_PROBING, CP_LOADING, CP_HINT, CP_ENC };   /* CP_HINT: the natural Open waits for its start-up hint;
                                                                 * CP_ENC: the file's stored encoding is looked up */
static int open_waits_hint(void){return bd.cand.phase==CP_HINT;}
/* How a file comes to its engine: chosen in the browser (USER: a listed file;
 * the display turns on), reloaded or reopened by the controller (RELOAD: the
 * display stays as it is), or the firmware's own Open (NATURAL: off until its
 * Set_DisplayMode, which follows the Open). */
enum { SEL_NATURAL=0, SEL_USER=1, SEL_RELOAD=2 };
static uint32_t display_intent(void);
/* What the binding shows: the display intent within the firmware's switch (fw_allowed: set by
 * a firmware Set_DisplayMode, 1 at SELECT's admission, a menu ON and the viewer's toggle, never by RELOAD, 0 at a
 * new playback) */
static int display_visible(void){return display_intent()&&bd.fw_allowed;}
static void display_apply(void){if(own_active())own_display(display_visible());}
/* The start after a passed probe (the probe itself ran on the io thread): the
 * running engine stops (PGS restarting PGS replaces its own session), the new one starts with the settings of
 * now and D d, then the one effect stock sees, under life_lock: the natural Open's decision
 * (loaded 1 with it) or loaded 1 for any other start; refused when the playback went or the Open's hook gave
 * up: what started stops before it is attached or answered. 0 started, UB_STALE refused,
 * UB_NO_ENGINE the start failed (nothing bound then). */
#define UB_START_LATE (-100)   /* start_engine: the candidate's due passed during the engine's start (nothing bound) */
static int start_engine(const struct sub_engine *e,const char *path,int origin,int32_t d,int32_t attrs[5]){
 int rc;
 ub_clock_invalidate();
 CTL_FRESH();   /* the switch, right after cand_start's decision (the settings were prepared before it) */
 brightness_before_open();
 if(eng_now()!=e||!e->restarts_in_place)own_stop(origin==CAND_USER?"file selected":origin==CAND_NATURAL?"open":"reopened");
 if((rc=ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME)))return rc==CTL_LATE?UB_START_LATE:UB_STALE;   /* the stop blocked */
 SWITCH_SEAM(1);
 if(e->enc_preset)e->enc_preset(bd.cand.keyed?bd.cand.key:0,bd.cand.enc_have,bd.cand.enc_value);   /* this start's stored choice */
 CTL_SLOW(2);rc=e->start(path,bds.text_level,d,attrs);
 if(rc){   /* nothing bound: the old engine was stopped, or the one restarting in place with it */
  CTL_SLOW(1);e->stop("start failed");__atomic_store_n(&bd.eng,0,__ATOMIC_RELEASE);bd.cur_committed=0;pres_unbind();
  (void)ub_life_clear_loaded(bd.gen);bd.refuse_why=UB_SUBTITLE_WHY_START;
  return UB_NO_ENGINE;
 }
 if(!bd.cand.scope.job){   /* the publication's commit point: the start blocked; the publication is decided again, at once before it
                            * (an undecided Open's is ub_life_decide_open's own, with its job's due) */
  int v=ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME);
  if(v){
   CTL_SLOW(1);e->stop(v==CTL_LATE?"late":"playback changed");__atomic_store_n(&bd.eng,0,__ATOMIC_RELEASE);bd.cur_committed=0;pres_unbind();
   v=ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME);   /* the stop blocked: the end decided again (ENDED: ctl_settle's) */
   return v==CTL_ENDED?UB_STALE:UB_START_LATE;
  }
 }
 __atomic_store_n(&bd.eng,e,__ATOMIC_RELEASE);bd.cur_committed=0;
 atomic_write(&bd.engine_present,1);   /* before the decision wakes the Open: its post-Open callbacks get 0 */
 if(bd.cand.scope.job)open_start_write(1);   /* an undecided natural Open's: stock's post-Open read takes them */
 else CTL_FRESH();
 if(bd.cand.scope.job?ub_life_decide_open(bd.cand.scope.job,0):ub_life_set_loaded(bd.gen)){   /* a decided Open's
                                                         * retry sets loaded like any other start */
  own_stop("playback changed");atomic_write(&bd.engine_present,0);return UB_STALE;
 }
 SWITCH_SEAM(13);   /* decided, not yet attached */
 pres_bind(e,display_visible());
 bd.brightness.fault=0;bd.brightness.seed_pending=0;
 if(display_visible())ub_clock_wake();
 copy(bd.current_path,path,sizeof(bd.current_path));
 return UB_OK;
}
/* ---- the candidate ----------------------------
 * One candidate: the file being checked by its engine's probe on the io thread (PROBING) or read by its engine
 * (LOADING), until its engine says it was read (READY) or failed for good. A SELECT / RELOAD keeps its txn until
 * then (one receipt, deferred), through its one silent retry and the return to the previous file (RESTORE), whose
 * REFUSED says "previous subtitle back" only once that file was read; the firmware's Open and the controller's
 * retry of a committed engine have none.
 *  - J1 one candidate; the io probe slot holds its ticket exactly while it is PROBING.
 *  - J2 one deferred SELECT / RELOAD txn: a newer one settles the candidate before it is admitted (bus 9.2).
 *  - J3 the bound engine is the committed source's (cur_committed), the candidate's own, or none; a committed
 *    engine is never stopped at admission, only by a pass.
 *  - J4 prev (the last committed source and its D, or the overtaken candidate's) is never cleared; a return
 *    never returns again.
 *  - J5 one deadline, its scope's due: the request's admission + UB_LOAD_DEADLINE_MS, never reset by the
 *    retry or the return; + UB_RESTORE_EXTRA_MS once a RESTORE; the natural Open's is its job's until
 *    ub_life_decide_open, then its claim + UB_LOAD_DEADLINE_MS. At the due is late.
 *  - J6 a probe result is taken only for the current ticket; every outcome, a success or a failure, is applied by
 *    a function that checks the candidate's scope first, after any engine snapshot (cand_start, cand_refuse_result,
 *    cand_enc_begin, cand_enc_use, cand_commit, cand_fail_result, cand_retry_probe, remembered_notice, open_no_engine,
 *    open_decide): an ended playback's candidate is ctl_settle's (ABORTED), an undecided natural Open's is dropped when its job
 *    is not CLAIMED or past its due (ub_life_decide_open stays the final check), a late one ends TIMEOUT (T1).
 * The display intent is preferred_enabled: SELECT sets it On at its admission (play_dat byte 5 then), both
 * controls set it, a retry and a return start with it, READY never touches it. */
#define UB_LOAD_DEADLINE_MS 10000u
#define UB_RESTORE_EXTRA_MS 4000u   /* a return to the previous file within the menu's 16 s */
#define UB_FAIL_TIMEOUT (-1)   /* the candidate's own: no outcome by its deadline */
static uint32_t display_intent(void){return atomic_read(&bd.preferred_enabled)!=0;}
/* the reason of an engine's failure code (sub_sync.h), or the candidate's own timeout; a switch on the
 * enum's type listing its end, no default (a code added without a reason does not build) */
static uint32_t why_of(int code){
 if(code==UB_FAIL_TIMEOUT)return UB_SUBTITLE_WHY_TIMEOUT;
 switch((enum ub_engine_fail)code){
 case UB_ENGINE_FAIL_SIZE:return UB_SUBTITLE_WHY_TOO_LARGE;
 case UB_ENGINE_FAIL_PARSE:return UB_SUBTITLE_WHY_NOT_SUBTITLES;
 case UB_ENGINE_FAIL_MEMORY:return UB_SUBTITLE_WHY_MEMORY;
 case UB_ENGINE_FAIL_LIBRARY:case UB_ENGINE_FAIL_STYLE:return UB_SUBTITLE_WHY_TEXT_UNAVAILABLE;
 case UB_ENGINE_FAIL_WINDOW:return UB_SUBTITLE_WHY_DISPLAY;
 case UB_ENGINE_FAIL_NONE:case UB_ENGINE_FAIL_FILE:case UB_ENGINE_FAIL_END:break;
 }
 return UB_SUBTITLE_WHY_UNREADABLE;
}
/* Once the request's own file failed (its reason kept in cand.why: the silent retry, the
 * return), a retry or a return that does not start, or runs out of time, never replaces that reason */
static uint32_t cand_why(uint32_t otherwise){return bd.cand.why?bd.cand.why:otherwise;}
static int cand_loading(void){return bd.cand.phase!=CP_NONE;}
/* the candidate's age in ms (its log lines only: the soak's start-to-ready time) */
static uint32_t log_ms(void){uint64_t now=0;(void)ub_payload_now_ms(&now);return (uint32_t)now;}
static unsigned cand_age_ms(void){return (unsigned)(log_ms()-bd.cand.t0);}
static const char *const cand_origin_names[]={"","select","reload","open","retry","restore"};
/* the candidate's probe on the io thread (a fresh ticket; J1); -1 when the path has no engine */
static int cand_probe(const char *path){
 const struct sub_engine *e=valid_path(path)&&!hidden_file(path)?engine_for(path):0;
 if(!e)return -1;
 CTL_FRESH();
 if(!equal(path,bd.cand.path))bd.cand.reprobed=0;   /* one transient re-probe per file */
 copy(bd.cand.path,path,sizeof bd.cand.path);bd.cand.e=e;bd.cand.phase=CP_PROBING;bd.cand.ticket=io_ticket_next();
 bd.cand.keyed=bd.cand.enc_asked=bd.cand.enc_have=0;bd.cand.enc_id=0;bd.cand.enc_value=0;
 ub_io_probe(bd.cand.ticket,e,bd.cand.path);
 return 0;
}
/* the candidate goes (adopt, its engine stopped under it): its receipt ABORTED (the playback ended or was
 * replaced), its probe cleared */
/* the player's row edit of D for the file the candidate is loading (not the committed one): parked with the candidate (a
 * newer row replaces it), recorded at its READY for the disc of the row's scope s; 0: not that file */
static int cand_row_park(const struct ctl_scope *s,const char *path,int32_t ms,uint32_t gen){
 if(bd.cand.phase!=CP_LOADING||!valid_path(path)||!equal(path,bd.cand.path)||equal(path,bd.committed_path)||
    !ub_sub_path_ok(path,UB_SUB_PATH_BYTES))return 0;
 bd.cand.row.on=1;bd.cand.row.ms=ms;bd.cand.row.source_gen=gen;bd.cand.row.s=*s;
 return 1;
}
/* a parked row edit whose file did not open: dropped with its line, never lost silently */
static void cand_row_drop(const char *path){
 if(!bd.cand.row.on)return;
 bd.cand.row.on=0;
 ub_log_line("life","row edit of a file that did not open (%s, D %d ms): not saved",path,(int)bd.cand.row.ms);
}
static void cand_drop(void){
 if(bd.cand.phase==CP_PROBING)ub_io_probe_clear(bd.cand.ticket);
 if(bd.cand.phase)txn_finish(&bd.cand.txn,UB_BUS_O_ABORTED,UB_STALE,0,0);
 bd.cand.phase=CP_NONE;bd.cand.ticket=0;
 cand_row_drop(bd.cand.path);
}
static void recovery_hold(uint32_t e,uint32_t g,const char *path);
/* the request's REFUSED, its one line (value 1: the previous file is back) */
static void cand_refuse(struct txn *t,uint32_t why,int back){
 char message[sizeof bd.state.message];
 if(back)snprintf(message,sizeof message,"%s; previous subtitle back",ub_subtitle_why_text((int32_t)why));
 else copy(message,ub_subtitle_why_text((int32_t)why),sizeof message);
 bd.state.result=UB_PARSE_ERROR;copy(bd.state.message,message,sizeof bd.state.message);   /* the last answer (dump); the request's is its receipt */
 txn_finish(t,UB_BUS_O_REFUSED,UB_PARSE_ERROR,(int32_t)why,back);
}
/* a session's content in the log (enum ub_content; a switch listing the end, no default) */
static const char *content_name(uint32_t c){
 switch((enum ub_content)c){
 case UB_CONTENT_UNKNOWN:return "unknown";
 case UB_CONTENT_EMPTY:return "empty";
 case UB_CONTENT_COMPLETE:return "complete";
 case UB_CONTENT_TRUNCATED:return "truncated";
 case UB_CONTENT_PARTIAL:return "partial";
 case UB_CONTENT_END:break;
 }
 return "?";
}
/* E4: the candidate's file was read: it is the committed source. Called only once the classification is terminal
 * (cand_tick): some usable subtitle (NORMAL), or none in a file whose content is known (EMPTY, its value the
 * content: EMPTY or TRUNCATED). Its decision is the caller's: cand_commit's check of the candidate's own scope (J5, J6),
 * or cand_overtake's on the newer request's admission sample; the effects follow it at once, the log line after them. */
_Static_assert(UB_LOST_SKIPPED==UB_SUB_LOST_SKIPPED&&UB_LOST_CUT==UB_SUB_LOST_CUT&&UB_LOST_REPLACED==UB_SUB_LOST_REPLACED&&
               UB_LOST_NOFONT==UB_SUB_LOST_NOFONT&&UB_LOST_RTL==UB_SUB_LOST_RTL,"the receipt's lost bits are the engines'");
static void remembered_notice_end(void);
static void cand_commit_apply(const struct ub_engine_now *n){
 int origin=bd.cand.origin;struct txn t=bd.cand.txn;
 uint32_t st=n->usable?UB_SUBTITLE_NORMAL:UB_SUBTITLE_EMPTY;
 uint32_t lost=n->lost&UB_SUB_LOST_ALL;
 /* The value says the content and what of it will not show, from the snapshot that commits;
  * a NORMAL load with nothing lost stays 0 */
 int32_t value=st==UB_SUBTITLE_EMPTY||lost?UB_SUB_LOADED(n->content,lost):0;
 char message[sizeof bd.state.message];
 const char *ename=bd.cand.e->name;unsigned age=cand_age_ms();
 CTL_FRESH();
 bd.committed_content.session=n->session;bd.committed_content.content=n->content;
 bd.cand.phase=CP_NONE;bd.cand.txn=(struct txn){0};bd.cur_committed=1;
 copy(bd.committed_path,bd.cand.path,sizeof bd.committed_path);
 subtitle_set(st);
 if(origin==CAND_USER||origin==CAND_RELOAD){
  if(origin==CAND_USER){bd.explicit_selection=1;copy(bd.chosen_path,bd.cand.path,sizeof bd.chosen_path);remembered_notice_end();selection_publish(&bd.cand.scope,UB_SUB_KIND_CHOSEN);}
  bd.user_open_gen++;
  copy(message,st==UB_SUBTITLE_EMPTY?(n->content==UB_CONTENT_TRUNCATED?"Subtitle file is damaged; no subtitles found":
   "No subtitles found in this file"):!bd.cand.saved_on?"Subtitle selected; settings busy":
   origin==CAND_RELOAD?"Subtitle reloaded":"Subtitle selected",sizeof message);
  copy(bd.state.message,message,sizeof bd.state.message);
  txn_finish(&t,UB_BUS_O_APPLIED,UB_OK,(int32_t)st,value);
 }else if(origin==CAND_NATURAL)selection_publish(&bd.cand.scope,bd.cand.kind);
 else if(origin==CAND_RESTORE&&t.id)cand_refuse(&t,bd.cand.why,1);   /* the request that failed: its file did not, the previous one is back */
 if(bd.cand.row.on){   /* the row edit parked while this file loaded, after the file's own selection fact */
  struct ctl_scope rs=bd.cand.row.s;bd.cand.row.on=0;
  sync_commit_stage_for(&rs,0,0,bd.committed_path,bd.cand.row.ms,bd.cand.row.source_gen);
 }
 bd.status_dirty=1;
 ub_engines.text_log("subtitle file ready (%s, %s): %u ms, %u cues, %u usable, %s, %s",cand_origin_names[origin],ename,age,
             (unsigned)n->cues,(unsigned)n->usable,content_name(n->content),bd.committed_path);
}
/* READY on the candidate's own scope (cand_tick): checked, then committed; not GO: nothing happens */
static int cand_commit(const struct ub_engine_now *n){
 int v=ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME);
 if(v)return v;
 cand_commit_apply(n);
 return CTL_GO;
}
static void cand_fail(int code);
/* A verdict of a checked candidate function that is not GO, applied: an undecided natural Open (its job no longer
 * CLAIMED, or past the hook's deadline: the hook's own end) is dropped now; an ended playback's candidate is ctl_settle's (its
 * receipt ABORTED when this controller next looks at the life record, before any other step); a late one ends by T1
 * (TIMEOUT, then C1-C4). 0 for GO. */
static int cand_verdict(int v){
 if(v==CTL_GO)return 0;
 if(bd.cand.scope.job)cand_drop();
 else if(v==CTL_LATE)cand_fail(UB_FAIL_TIMEOUT);
 return 1;
}
/* the one transient retry's probe, or a RESTORE's, on the candidate's scope (checked: no USB probe for an ended or
 * expired candidate); CTL_REFUSED: the path has no engine */
static int cand_retry_probe(const char *path){
 int v=ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME);
 if(v)return v;
 return cand_probe(path)?CTL_REFUSED:CTL_GO;
}
/* C3 (the rule: a notice, no subtitles, no chain of replacements): the natural Open's remembered file is missing or
 * failed, before or after the Open's decision: its notice, and no other file (never sub.srt, no chain). Checked on
 * the candidate's liveness (its job CLAIMED, or its playback current): a late file still says it; an ended one is
 * ctl_settle's. The hint's file is cleared with it (hint_failed: the listing says the notice too). */
static int remembered_notice(void){
 int v=ctl_check(&bd.cand.scope,CTL_N_LIVE);
 if(v)return v;
 bd.cand.remembered=0;
 zero(bd.hint_autoload,sizeof(bd.hint_autoload));copy(bd.state.message,UB_REMEMBERED_MISSING,sizeof bd.state.message);bd.hint_failed=1;
 subtitle_set(UB_SUBTITLE_UNAVAILABLE);   /* no subtitles for this playback, published (also when the Open says rc 3) */
 return CTL_GO;
}
/* the remembered file's notice belongs to its playback: gone with it, or once a file is chosen (both copies: the
 * last answer and the catalogue's line) */
static void remembered_notice_end(void){
 bd.hint_failed=0;
 if(equal(bd.state.message,UB_REMEMBERED_MISSING))bd.state.message[0]=0;
 if(equal(bd.state.cat_message,UB_REMEMBERED_MISSING)){bd.state.cat_message[0]=0;bd.cat_dirty=1;}
}
/* C3's end: the Open decided "no engine" (rc 3), under its job's scope (checked; ub_life_decide_open stays the final
 * check) */
static int open_no_engine(void){
 int v=ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME);
 if(v)return v;
 open_start_write(0);(void)ub_life_decide_open(bd.cand.scope.job,3);   /* no file: the player's position and size stay */
 return CTL_GO;
}
/* The candidate's file did not come to its engine, or failed for good, or ran out of time (why): C1-C4. Reached from a
 * checked function (or T1); its own forward steps (C2's return, C3's notice and decision) are checked again. */
static void cand_end_steps(uint32_t why);
static void cand_end(uint32_t why){
 int origin=bd.cand.origin;unsigned age=cand_age_ms();char path[UB_SOURCE_BYTES];
 copy(path,bd.cand.path,sizeof path);
 cand_end_steps(why);
 cand_row_drop(path);
 ub_engines.text_log("subtitle file failed (%s, why %u): %u ms, %s",cand_origin_names[origin],(unsigned)why,age,path);
}
static void cand_end_steps(uint32_t why){
 int origin=bd.cand.origin,loaded=bd.cand.phase==CP_LOADING,v,stop;struct txn t=bd.cand.txn;
 if(bd.cand.phase==CP_PROBING)ub_io_probe_clear(bd.cand.ticket);
 bd.cand.ticket=0;
 /* C1: a request's file refused while the committed file X is still bound (it was never stopped): X plays on */
 if((origin==CAND_USER||origin==CAND_RELOAD)&&bd.cur_committed&&eng_now()){
  bd.cand.phase=CP_NONE;bd.cand.txn=(struct txn){0};
  CTL_FRESH();if(t.id)cand_refuse(&t,why,0);
  display_apply();bd.status_dirty=1;return;
 }
 /* any uncommitted engine still bound (the candidate's own, failed) goes: before C2's and C3's own checked steps, after C4's
  * receipt (a blocking stop never sits between a decision and its receipt) */
 stop=eng_now()&&!bd.cur_committed;
 if(bd.cand.scope.job){
  if(stop)own_stop("file failed");   /* C3, the Open not decided yet (its job's scope): no engine (rc 3) */
  bd.cand.phase=CP_NONE;own_stop("open");   /* nothing from before stays bound */
  if(bd.cand.remembered&&remembered_notice()==CTL_ENDED)return;   /* the remembered file: its notice (the job gone: the hook's own end) */
  (void)open_no_engine();   /* only while its job is CLAIMED and before its deadline */
  return;
 }
 /* C3 after the decision: the natural Open's remembered file passed its probe and started (the Open is rc 0),
  * then failed to be read, to start again or in time: its notice, decided after the blocking stop, then C4 (no engine,
  * no other file) */
 if(origin==CAND_NATURAL&&bd.cand.remembered){
  if(stop){own_stop("file failed");stop=0;}
  if(remembered_notice()==CTL_ENDED)return;   /* ctl_settle settles it */
 }
 /* C2: a request's file failed with nothing bound: the previous file comes back with its D and the display
  * intent, its deadline + UB_RESTORE_EXTRA_MS once (J5); the request's receipt waits for it (REFUSED, back = 1, at its
  * READY). The playback ended meanwhile: ctl_settle's (ABORTED). */
 if(origin!=CAND_RESTORE&&origin!=CAND_RETRY&&bd.cand.prev.valid){
  if(stop){own_stop("file failed");stop=0;}
  bd.cand.origin=CAND_RESTORE;bd.cand.why=why;bd.cand.retried=1;bd.cand.scope.due+=UB_RESTORE_EXTRA_MS;
  if((v=cand_retry_probe(bd.cand.prev.path))==CTL_GO||v==CTL_ENDED)return;
  why=bd.cand.why;origin=CAND_RESTORE;   /* the return did not start: the request's own reason */
 }
 /* C4: no previous file, or the return / the committed engine's retry failed too: recovery, no loop */
 bd.cand.phase=CP_NONE;bd.cand.txn=(struct txn){0};
 CTL_FRESH();
 if(origin==CAND_RESTORE||origin==CAND_RETRY){
  if(t.id)cand_refuse(&t,why,0);else copy(bd.state.message,ub_subtitle_why_text((int32_t)why),sizeof bd.state.message);
  recovery_hold(bd.cand.fail_e,bd.cand.fail_g,bd.current_path);
  if(origin==CAND_RETRY&&!loaded){bd.retry_engine=bd.cand.fail_e;bd.retry_session=bd.cand.fail_g;bd.status_dirty=1;if(stop)own_stop("file failed");return;}   /* the
                                     * committed engine's retry did not start: its failed session latched, the recovery state */
 }else if(t.id)cand_refuse(&t,why,0);
 else if(!(origin==CAND_NATURAL&&bd.hint_failed))copy(bd.state.message,ub_subtitle_why_text((int32_t)why),sizeof bd.state.message);   /* the
                                     * remembered file failed: its notice stays */
 if(stop)own_stop("file failed");
 subtitle_set(UB_SUBTITLE_UNAVAILABLE);(void)ub_life_clear_loaded(bd.gen);
 bd.status_dirty=1;
}
/* E5: the candidate's engine failed for good (LOADING), or its deadline passed (any phase, code UB_FAIL_TIMEOUT): the
 * one silent retry (the same file, D and display intent; the txn and the scope stay), else C1-C4 */
static void cand_fail(int code){
 uint32_t why;
 if(bd.cand.phase==CP_LOADING){bd.cand.fail_e=bd.cand.e->id;bd.cand.fail_g=bd.cand.session;}
 if(bd.cand.phase==CP_LOADING&&code!=UB_FAIL_TIMEOUT&&(code==UB_ENGINE_FAIL_FILE||code==UB_ENGINE_FAIL_MEMORY||code==UB_ENGINE_FAIL_WINDOW||
    code==UB_ENGINE_FAIL_LIBRARY)&&!bd.cand.retried){
  char path[UB_SOURCE_BYTES];int v;
  bd.cand.retried=1;bd.cand.why=why_of(code);copy(path,bd.cand.path,sizeof path);   /* the reason, kept over the retry */
  v=cand_retry_probe(path);
  if(v==CTL_GO){ub_engines.text_log("subtitle file failed (%s, %s, code %d): %u ms, reading %s once more",cand_origin_names[bd.cand.origin],bd.cand.e->name,code,cand_age_ms(),path);return;}
  if(v==CTL_ENDED)return;   /* the playback ended: ctl_settle settles the candidate (ABORTED) */
  if(v==CTL_LATE)code=UB_FAIL_TIMEOUT;   /* its deadline passed meanwhile: T1 */
 }
 why=bd.cand.why?bd.cand.why:why_of(code);
 cand_end(why);
}
/* the engine's failure of the candidate's session, read after its snapshot (checked): the one transient retry or
 * C1-C4 */
static int cand_fail_result(int code){
 int v=ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME);
 if(v)return v;
 cand_fail(code);
 return CTL_GO;
}
/* The probe passed: the start, then LOADING (checked on the candidate's scope: an undecided natural Open's is its
 * job's, decided by ub_life_decide_open inside start_engine, its final check). */
/* set_enc: CP_ENC's end hands its proposal (a stored value, or Auto) to this one decision */
static int cand_start_enc(int set_enc,int have,uint32_t enc){
 int v,origin=bd.cand.origin,rc;int32_t d,attrs[5],base[5];struct ub_engine_now n;
 settings_base(base);settings_resolve(attrs,base);   /* prepared before the decision: play_dat's read blocks */
 v=ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME);   /* the switch's commit point: the old engine stops next */
 if(v)return v;
 if(set_enc){   /* a stored encoding only within its lookup's due: else Auto */
  bd.cand.enc_have=have&&!(bd.cand.enc.timed&&ctl_scope_late(&bd.cand.enc));bd.cand.enc_value=bd.cand.enc_have?enc:0;
 }
 if(bd.cand.prev.valid&&eng_now()&&equal(bd.sync_source,bd.cand.prev.path))bd.cand.prev.d=sync_now();   /* J4 */
 d=origin==CAND_RESTORE?bd.cand.prev.d:bd.cand.retried||origin==CAND_RETRY?sync_now():sync_for_source(bd.cand.path);
 rc=start_engine(bd.cand.e,bd.cand.path,origin,d,attrs);
 if(rc==UB_STALE)return CTL_ENDED;   /* the lifecycle refused the start (its playback or the Open's job went): nothing
                                      * bound; an ended playback's candidate is ctl_settle's (ABORTED, once), an undecided job's is
                                      * dropped by cand_verdict */
 if(rc==UB_START_LATE)return CTL_LATE;   /* T1 (cand_verdict) */
 if(rc!=UB_OK){   /* the start failed after it blocked: decided again before the refusal */
  if((v=ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME)))return v;
  cand_end(cand_why(UB_SUBTITLE_WHY_START));return CTL_GO;
 }
 if(bd.cand.scope.job){   /* the Open decided (ub_life_decide_open succeeded): from here an ordinary candidate under its own
                           * scope, the playback's, due its claim + UB_LOAD_DEADLINE_MS, its disc kept (its retry, failure) */
  bd.cand.scope.job=0;
  if(bd.cand.claim_ok)bd.cand.scope.due=bd.cand.claim+UB_LOAD_DEADLINE_MS;   /* else the job's due stays: fail closed, both
                                                                     * about the Open's start + 10 s (UB_OPEN_WAIT_MS) */
 }
 bd.cand.e->now(&n);
 bd.cand.phase=CP_LOADING;bd.cand.session=n.session;
 if(origin==CAND_RESTORE)(void)sync_install_source(bd.cand.path,d);
 else if(!bd.cand.retried&&origin!=CAND_RETRY)sync_follow_source(bd.cand.path);
 if(origin==CAND_RETRY){bd.retry_engine=bd.cand.e->id;bd.retry_session=n.session;}   /* its session latched */
 subtitle_set(UB_SUBTITLE_PENDING);
 return CTL_GO;
}
static int cand_start(void){return cand_start_enc(0,0,0);}
/* A probe's refusal (the engines' probe(), text_mode.h ub_text_probe, pgs_mode.h ub_pgs_probe): -1 no platform (a build
 * without it), -2 libufs did not open the file, -3 TEXT: not read; PGS: not read or not a PGS stream (one code). Its
 * reason, and whether the USB stick may let it pass a moment later: -2, and -3 when it is not PGS's "not PGS". */
static uint32_t probe_why(const struct sub_engine *e,int rc){
 return e==&ub_engine_pgs&&rc==-3?UB_SUBTITLE_WHY_NOT_SUBTITLES:UB_SUBTITLE_WHY_UNREADABLE;
}
static int probe_transient(const struct sub_engine *e,int rc){
 return (rc==-2||rc==-3)&&probe_why(e,rc)==UB_SUBTITLE_WHY_UNREADABLE;
}
/* a failed probe (the probe's refusal; checked like a pass): a transient one probed once more (as a read's FILE gets
 * its silent retry; the decision above is its check, the post never blocks; J5's due unchanged), else C1-C4 */
static int cand_refuse_result(int rc){
 int v=ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME);
 if(v)return v;
 if(probe_transient(bd.cand.e,rc)&&!bd.cand.reprobed){
  char path[UB_SOURCE_BYTES];
  copy(path,bd.cand.path,sizeof path);
  if(!cand_probe(path)){
   bd.cand.reprobed=1;
   ub_engines.text_log("subtitle file probe failed (%s, %s, rc %d): %u ms, probing %s once more",cand_origin_names[bd.cand.origin],bd.cand.e->name,rc,cand_age_ms(),path);
   return CTL_GO;
  }
 }
 bd.refuse_why=probe_why(bd.cand.e,rc);
 if(bd.cand.origin==CAND_RETRY||bd.cand.retried)cand_end(cand_why(UB_SUBTITLE_WHY_START));   /* a retry or a return that did not start */
 else cand_end(bd.refuse_why);
 return CTL_GO;
}
/* The io thread's probe result for the candidate (taken on every pass, ctl_results): identified by its ticket, then
 * applied by a checked function (J6). */
static int cand_enc_begin(uint32_t id,const unsigned char key[32]);
static void probe_results(void){
 uint32_t t;int rc,keyed=0;unsigned char key[32];
 if(!ub_io_take_probe(&t,&rc,key,&keyed))return;
 if(bd.cand.phase!=CP_PROBING||t!=bd.cand.ticket)return;   /* another probe's (superseded or settled): dropped */
 bd.cand.ticket=0;
 if(rc)(void)cand_verdict(cand_refuse_result(rc));
 else if(keyed&&bd.cand.e->enc_preset)(void)cand_verdict(cand_enc_begin(t,key));   /* the stored encoding first */
 else (void)cand_verdict(cand_start());
}
/* ---- CP_ENC: the stored encoding of a TEXT file, looked up on engage before its start ----
 * One STORE_GET(ENCODINGS, key) out at a time (the client allows one query of a paged size per op): a newer
 * candidate waits for an older one's answer, dropped by its id (enc_id, the probe's ticket). The lookup is a child of
 * the candidate (at most UB_ENC_LOOKUP_MS, never past the candidate's due); no answer by then, the link not ready or an
 * answer that says nothing valid: Auto (detection), the parent's fallback. Its end is checked on the candidate. */
#define UB_ENC_LOOKUP_MS 1000u
static void eget_send(void);
/* CP_ENC's end (checked on the candidate): the stored value, or Auto, then the start */
static int cand_enc_use(int have,uint32_t enc,const char *why){
 int v=cand_start_enc(1,have,enc);   /* a proposal: the start's one decision takes it or Auto */
 if(why)ub_engines.text_log("encoding lookup: auto (%s): %s",why,bd.cand.path);
 return v;
}
/* a passed probe with a file key (checked): CP_ENC, its lookup the candidate's child */
static int cand_enc_begin(uint32_t id,const unsigned char key[32]){
 int v=ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME);
 if(v)return v;
 bd.cand.phase=CP_ENC;bd.cand.keyed=1;memcpy(bd.cand.key,key,32);bd.cand.enc_id=id;bd.cand.enc_asked=0;
 ctl_child(&bd.cand.scope,UB_ENC_LOOKUP_MS,&bd.cand.enc);
 eget_send();
 return CTL_GO;
}
static void eget_send(void){
 uint8_t b[UB_STORE_GET_HDR+32];uint32_t t=0;int rc,v;
 if(bd.cand.phase!=CP_ENC||bd.cand.enc_asked)return;
 if((v=ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME))){(void)cand_verdict(v);return;}   /* the parent first: an orphan's
                                                         * answer may call this after E1 */
 if(ctl_scope_late(&bd.cand.enc)){(void)cand_verdict(cand_enc_use(0,0,"no answer in 1000 ms"));return;}
 if(!link_ep.open||bd.link_state!=UB_BUS_LINK_READY){(void)cand_verdict(cand_enc_use(0,0,"engage link not ready"));return;}
 if(bd.eget.ticket)return;   /* an older candidate's lookup is still out: its answer frees the slot */
 ub_bus_put32(b,UB_STORE_D_ENCODINGS);ub_bus_put16(b+4,32);ub_bus_put16(b+6,0);memcpy(b+UB_STORE_GET_HDR,bd.cand.key,32);
 CTL_FRESH();CTL_SLOW(4);CTL_BUS();rc=ub_bus_query(&link_ep.c,UB_STORE_OP_GET,b,sizeof b,&t);
 if(rc==UB_BUS_E_CAPACITY)return;   /* both query slots in use: asked again at the next pass, within its due */
 if(rc){(void)cand_verdict(cand_enc_use(0,0,"lookup not sent"));return;}
 bd.eget.ticket=t;bd.eget.for_id=bd.cand.enc_id;bd.cand.enc_asked=1;
}
/* 1 when ticket is the lookup's (taken here) */
static int eget_answer(uint32_t ticket,int32_t result,const uint8_t *body,uint16_t len){
 struct ub_store_answer_hdr a;
 if(!ticket||ticket!=bd.eget.ticket)return 0;
 bd.eget.ticket=0;
 if(bd.cand.phase!=CP_ENC||bd.eget.for_id!=bd.cand.enc_id){eget_send();return 1;}   /* an orphan: dropped */
 if(ctl_scope_late(&bd.cand.enc)){(void)cand_verdict(cand_enc_use(0,0,"no answer in 1000 ms"));return 1;}   /* past its child's due */
 if((result==UB_STORE_V_CURRENT||result==UB_STORE_V_NOT_CURRENT)&&!ub_store_answer_hdr_get(body,len,&a)){
  if(!a.value_len){(void)cand_verdict(cand_enc_use(0,0,0));return 1;}   /* never chosen: detection */
  if(a.value_len==UB_ENC_GET_VALUE_BYTES){
   uint32_t enc=ub_bus_get32(body+UB_STORE_ANSWER_HDR);
   if(enc<UB_ST_ENC_COUNT){(void)cand_verdict(cand_enc_use(1,enc,0));ub_engines.text_log("encoding lookup: stored %u%s: %s",(unsigned)enc,result==UB_STORE_V_CURRENT?"":" (this run's choice)",bd.cand.path);return 1;}
  }
 }
 (void)cand_verdict(cand_enc_use(0,0,"no valid answer"));
 return 1;
}
/* the candidate before a newer SELECT / RELOAD: committed when its file was already read, else settled now (J2);
 * its own engine stopped (a committed one stays, J3). The previous file the new candidate inherits. The commit is decided on
 * the newer request's own admission (one decision per request): the older candidate is this playback's (ctl_settle drops
 * an ended one's before any request), so its liveness is the admission's, and its due is compared with the admission's
 * clock sample; no second life read. Live but late: settled. */
static void cand_overtake(int *valid,char *path,int32_t *d){
 struct ub_engine_now n;
 *valid=0;
 if(bd.cand.phase==CP_LOADING&&eng_now()==bd.cand.e){
  bd.cand.e->now(&n);
  if(n.session==bd.cand.session&&n.ready&&(n.usable||n.content!=UB_CONTENT_UNKNOWN)&&
     bd.cand.scope.gen==bd.adm.gen&&!bd.cand.scope.job&&(int32_t)(bd.adm_now-bd.cand.scope.due)<0)cand_commit_apply(&n);   /* read in time: committed */
 }
 if(bd.cand.phase){   /* still loading, or late: settled */
  if(bd.cand.prev.valid){*valid=1;copy(path,bd.cand.prev.path,UB_SOURCE_BYTES);*d=bd.cand.prev.d;}
  if(bd.cand.phase==CP_PROBING)ub_io_probe_clear(bd.cand.ticket);
  /* a RESTORE's failure happened (REFUSED, back 0); a SELECT's intent effect happened
   * (PREEMPTED); a RELOAD still probing had no effect (STALE), one that stopped the old engine did (PREEMPTED) */
  if(bd.cand.origin==CAND_RESTORE&&bd.cand.txn.id)cand_refuse(&bd.cand.txn,bd.cand.why,0);
  else if(bd.cand.origin==CAND_RELOAD&&(bd.cand.phase==CP_PROBING||bd.cand.phase==CP_ENC)&&!bd.cand.retried)txn_finish(&bd.cand.txn,UB_BUS_O_STALE,UB_STALE,0,0);   /* no effect: STALE */
  else txn_finish(&bd.cand.txn,UB_BUS_O_PREEMPTED,UB_STALE,0,0);
  bd.cand.phase=CP_NONE;bd.cand.ticket=0;
  if(eng_now()&&!bd.cur_committed)own_stop("overtaken");
  cand_row_drop(bd.cand.path);
 }
 if(!*valid&&bd.committed_path[0]&&bd.cur_committed&&eng_now()){*valid=1;copy(path,bd.committed_path,UB_SOURCE_BYTES);*d=sync_now();}   /* only a
                                                         * committed file still playing, with its own D (J4) */
}
/* A SELECT or RELOAD: admitted with no USB (path, engine, listed for a SELECT, live), its file probed on the
 * io thread under the admission's scope; its receipt waits for the file (APPLIED / REFUSED). A SELECT sets the display
 * intent On now, the viewer's fact for the scope's disc. */
static int engine_select(const char *path,int how){
 int valid;char prev[UB_SOURCE_BYTES];int32_t d=0;   /* admitted by ctl_admit: a listed file with an engine, L15, liveness */
 cand_overtake(&valid,prev,&d);
 zero(&bd.cand,sizeof bd.cand);
 bd.cand.origin=how==SEL_USER?CAND_USER:CAND_RELOAD;bd.cand.txn=bd.txn_now;bd.cand.saved_on=1;
 bd.cand.scope=bd.adm;bd.cand.t0=log_ms();   /* the admission's scope: J5's one deadline */
 bd.cand.prev.valid=valid;if(valid){copy(bd.cand.prev.path,prev,sizeof bd.cand.prev.path);bd.cand.prev.d=d;}
 if(how==SEL_USER&&!ctl_check(&bd.cand.scope,CTL_N_LIVE)){   /* after the overtake's blocking stop: liveness decided again (the
                                                         * load's own check takes the clock) */
  CTL_FRESH();
  /* E2: choosing a file is a request to see it: the one display intent On, saved now (a later Off, saved by
   * its own control, wins); the viewer's fact whether or not b5 took it */
  atomic_write(&bd.preferred_enabled,1);atomic_write(&bd.display_known,1);bd.fw_allowed=1;
  CTL_SLOW(3);bd.cand.saved_on=!ub_playdat_set_byte5(1);
  fact_display(&bd.adm,1);
 }
 /* the candidate is the playback's from here (ctl_settle settles it); its probe after the b5 write (blocking) is decided again at
  * once before the post: ENDED: ctl_settle's; LATE: T1 at the next tick (cand_tick) */
 bd.cand.phase=CP_PROBING;bd.cand.ticket=0;
 (void)cand_retry_probe(path);
 return finish(UB_OK,"Preparing the subtitle file");
}

/* every controller tick after the requests: the phase that waits, its deadline; LOADING's outcome read from the engine's
 * snapshot first, then applied by its checked function */
static void content_watch(void);
static void cand_tick(void){
 struct ub_engine_now n;
 if(!bd.cand.phase){content_watch();return;}
 if(bd.cand.phase==CP_HINT){hint_open_step();return;}   /* its wait is the job's */
 if(bd.cand.phase==CP_PROBING){(void)cand_verdict(ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME));return;}   /* T1: a probe
                                                         * blocked in the io thread; an undecided job's end */
 if(bd.cand.phase==CP_ENC){   /* the stored encoding's lookup */
  if(cand_verdict(ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME)))return;
  if(!link_ep.open||bd.link_state!=UB_BUS_LINK_READY)(void)cand_verdict(cand_enc_use(0,0,"engage link down"));
  else if(ctl_scope_late(&bd.cand.enc))(void)cand_verdict(cand_enc_use(0,0,"no answer in 1000 ms"));
  else eget_send();
  return;
 }
 if(eng_now()!=bd.cand.e){cand_drop();return;}   /* its engine stopped under it (the session's end) */
 bd.cand.e->now(&n);
 /* read with some usable subtitle, or nothing usable in a file whose content is known;
  * nothing usable yet and the content unknown (PGS still indexing) waits, within the deadline */
 if(n.session==bd.cand.session&&n.ready&&(n.usable||n.content!=UB_CONTENT_UNKNOWN))(void)cand_verdict(cand_commit(&n));
 else if(n.session==bd.cand.session&&n.failed)(void)cand_verdict(cand_fail_result(n.fail_code));
 else (void)cand_verdict(ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME));   /* no outcome yet: its deadline (T1) */
}
/* no candidate: the committed file's content as its index goes on (a status change only) */
static void content_watch(void){
 const struct sub_engine *e=eng_now();struct ub_engine_now n;
 if(!e)return;
 e->now(&n);
 if(!n.ready||n.session!=bd.committed_content.session||n.content==bd.committed_content.content)return;
 ub_engines.text_log("subtitle file content: %s (%u usable sets)",content_name(n.content),(unsigned)n.usable);
 bd.committed_content.content=n.content;
}
/* The menu's On/Off: the same play_dat byte 5 the OPTIONS toggle
 * uses, then the engine. */
static int display_set(uint32_t enabled) {
 uint32_t previous,prev_fw;int rc;struct ub_playdat h;
 /* admitted by ctl_admit: liveness, then an engine or a SELECT / RELOAD being prepared (post_display, O1) */
 CTL_SLOW(3);rc=ub_playdat_begin(&h);
 if(rc==-2)return finish(UB_BUSY,"Subtitle settings are busy; try again");
 if(rc)return finish(UB_IO_ERROR,"Cannot lock/read subtitle settings; display unchanged");
 previous=(uint32_t)own_display_on();prev_fw=bd.fw_allowed;
 if(enabled)bd.fw_allowed=1;   /* a menu ON is the viewer's */
 own_display((int)enabled);
 if(ub_playdat_write(&h,5,enabled?1:0)){
  bd.fw_allowed=prev_fw;own_display((int)previous);ub_playdat_end(&h);return finish(UB_IO_ERROR,"Cannot save subtitle toggle; display restored");
 }
 ub_playdat_end(&h);atomic_write(&bd.preferred_enabled,enabled);atomic_write(&bd.display_known,1);
 fact_display(&bd.adm,(int)enabled);   /* the viewer's, once its b5 write succeeded: the fact for the scope's disc */
 return finish(UB_OK,enabled?"Subtitles on":"Subtitles off");
}

static int process_op(const struct ub_sub_req *r);
static void engine_now_of(uint32_t *e,uint32_t *g,int *failed){
 const struct sub_engine *en=eng_now();struct ub_engine_now n;
 *e=UB_RECOVER_NONE;*g=0;*failed=0;
 if(en){en->now(&n);*e=en->id;*g=n.session;*failed=n.failed||pres_window_failed();}
}
static void recovery_publish(void){
 uint32_t re=bd.recovery.held?bd.recovery.e:UB_RECOVER_NONE,rg=bd.recovery.held?bd.recovery.g:0;
 if(bd.state.recover_engine!=re||bd.state.recover_session!=rg){
  bd.state.recover_engine=re;bd.state.recover_session=rg;bd.status_dirty=1;
  if(re)copy(bd.state.message,"Subtitles stopped; choose the file again",sizeof bd.state.message);
 }
}
static void recovery_hold(uint32_t e,uint32_t g,const char *path){
 bd.recovery.held=1;bd.recovery.e=e;bd.recovery.g=g;bd.recovery.user_gen=bd.user_open_gen;copy(bd.recovery.path,path,sizeof bd.recovery.path);
}
static void engine_failure_tick(void){
 uint32_t e,g;int failed,live=ctl_live();
 if(bd.recovery.held&&(!live||bd.recovery.user_gen!=bd.user_open_gen||!equal(bd.current_path,bd.recovery.path)))bd.recovery.held=0;   /* replaced or ended */
 engine_now_of(&e,&g,&failed);
 if(bd.cand.phase)failed=0;   /* a file being checked or read: its candidate decides (cand_tick) */
 if(failed&&!bd.recovery.held){
  if(e==bd.retry_engine&&g==bd.retry_session){   /* the retry's own session failed: no second retry */
   bd.recovery.held=1;bd.recovery.e=e;bd.recovery.g=g;bd.recovery.user_gen=bd.user_open_gen;copy(bd.recovery.path,bd.current_path,sizeof bd.recovery.path);
  }else if(live&&valid_path(bd.current_path)){
   /* the one silent retry: the same file again, probed on the io thread, not an answer to any request (its
    * result and message stay); D stays (the same source), the display choice too. Its own admission (ctl_bind:
    * live now, UB_LOAD_DEADLINE_MS from now); the playback ended meanwhile: ctl_settle's; no clock: it does not start */
   struct ctl_scope s;int v=ctl_bind(UB_LOAD_DEADLINE_MS,&s);
   if(v!=CTL_ENDED){
    zero(&bd.cand,sizeof bd.cand);bd.cand.origin=CAND_RETRY;bd.cand.retried=1;bd.cand.fail_e=e;bd.cand.fail_g=g;
    bd.cand.scope=s;bd.cand.t0=log_ms();
    if(v||cand_probe(bd.current_path))cand_end(v?UB_SUBTITLE_WHY_TIMEOUT:UB_SUBTITLE_WHY_START);
    ub_engines.text_log("subtitle engine failed for good (session %u): reopening %s once",g,bd.current_path);
   }
  }
 }
 recovery_publish();
}
/* ---- the encoding chosen for TEXT's current file -------
 * UB_SUB_SET_ENCODING (subtitle_wire.h enc body), per file: the offer's key must be the
 * current file's, else STALE; TEXT reads the file again that way: APPLIED once it did,
 * REFUSED when that reading failed (the file as it was), STALE when the file or session went
 * first. The answer to the question with Auto ("Not now", ASKED) is applied without a
 * re-read. One choice at a time: a newer one overtakes (STALE). Each applied choice goes to
 * the helper as a numbered commit (kept by the key on the stick); the next commit goes once
 * the helper answered the last. */
#define UB_ENC_WAIT_MS 9000u   /* the choice's own end (TEXT told, STALE) before the bus's ENC deadline (UB_SUB_DEFER_ENC_MS) would expire it */
/* every deferred op ends by the controller's own deadline (checked each turn, <= 200 ms apart) before the bus's */
_Static_assert(UB_LINE_WAIT_MS+200u<UB_SUB_DEFER_LINE_MS&&UB_ENC_WAIT_MS+200u<UB_SUB_DEFER_ENC_MS&&
               UB_SYNC_COMMIT_WAIT_MS+200u<UB_SUB_DEFER_SAVE_MS&&UB_BRIGHT_SAVE_WAIT_MS+200u<UB_SUB_DEFER_SAVE_MS,
               "a controller deadline at or past the bus's");
static void enc_commit_stage(const unsigned char key[32],uint32_t enc,uint32_t flags);
/* TEXT's record for its current file is the offer now (ENC_OFFER): the record is the running chooser's session's
 * (bd.state.text_session, as the last snapshot took it) */
static int offer_current(void){return bd.enc_rec.session&&bd.enc_rec.session==bd.state.text_session;}
/* The pending choice ends before a newer one is taken, by its own engine-lock steps: a
 * cancel installs nothing that was not installed already, so the outcome read after it is either its real
 * result (installed or refused first) or GONE (cancelled before any effect: STALE). */
static void enc_supersede(uint32_t gone){
 int o=UB_ENGINE_CHOICE_GONE;
 if(!bd.enc_q.txn.id)return;
 if(bd.enc_q.e&&bd.enc_q.e->choice_cancel)bd.enc_q.e->choice_cancel(bd.enc_q.ticket);
 if(bd.enc_q.e&&bd.enc_q.e->choice_outcome)o=bd.enc_q.e->choice_outcome(bd.enc_q.ticket);
 if(o>0)enc_commit_stage(bd.enc_q.key,bd.enc_q.enc,bd.enc_q.flags);
 txn_finish(&bd.enc_q.txn,o>0?UB_BUS_O_APPLIED:o==UB_ENGINE_CHOICE_REFUSED?UB_BUS_O_REFUSED:gone,
            o>0?UB_OK:o==UB_ENGINE_CHOICE_REFUSED?UB_PARSE_ERROR:UB_STALE,0,(int32_t)bd.enc_q.enc);
}
static int encoding_request(const struct ub_sub_req *r){
 uint32_t ticket=0;const struct sub_engine *e=eng_now();int rc;
 /* admitted by ctl_admit: the form, the offer's identity (pre_enc), liveness (after E1: STALE "Playback ended"), room
  * in the encoding memory (post_enc), all before any effect */
 enc_supersede(UB_BUS_O_STALE);
 rc=e->choose_encoding(r->enc.key,r->enc.enc,r->enc.flags,r->enc.text_session,bd.adm.gen,&ticket);   /* its playback: the scope's */
 if(rc)return finish(UB_STALE,"The subtitle file changed");
 /* Auto as the question's answer ("Not now"): in effect at once, no re-read: answered DONE */
 if(e->choice_outcome&&e->choice_outcome(ticket)==UB_ENGINE_CHOICE_APPLIED){
  enc_commit_stage(r->enc.key,r->enc.enc,r->enc.flags);
  return finish(UB_OK,"Encoding kept as detected");
 }
 bd.enc_q.txn=bd.txn_now;bd.enc_q.ticket=ticket;bd.enc_q.enc=r->enc.enc;bd.enc_q.flags=r->enc.flags;bd.enc_q.e=e;memcpy(bd.enc_q.key,r->enc.key,32);
 bd.enc_q.scope=bd.adm;   /* the admission's: its playback and the controller's cancellation bound (UB_ENC_WAIT_MS) */
 return finish(UB_OK,r->enc.enc?"Reading the file again":"Encoding kept as detected");
}
/* one applied choice: the file's fact for engage's ENCODINGS owner (STORE_STAGE_ENC) */
static void enc_commit_stage(const unsigned char key[32],uint32_t enc,uint32_t flags){em_choice(key,enc,flags);}
/* every controller tick: the choice's outcome, decided at one moment: its playback first (ENDED: ctl_settle's
 * enc_supersede settles it, ABORTED or the outcome TEXT completed while live), then the outcome, then the bound */
static void encoding_tick(void){
 int o;
 if(bd.enc_q.txn.id){
  o=eng_now()==bd.enc_q.e&&bd.enc_q.e->choice_outcome?bd.enc_q.e->choice_outcome(bd.enc_q.ticket):-2;
  if(!o&&ctl_check(&bd.enc_q.scope,CTL_N_TIME)){
   /* the deadline (the controller's cancellation bound; no clock is late): TEXT is told, so a re-read still running
    * installs nothing; one that finished just before the cancel keeps its outcome (read again after it, as
    * enc_supersede does) */
   if(bd.enc_q.e->choice_cancel)bd.enc_q.e->choice_cancel(bd.enc_q.ticket);
   o=bd.enc_q.e->choice_outcome(bd.enc_q.ticket);
   if(!o)o=-2;
  }
  if(ctl_check(&bd.enc_q.scope,CTL_N_LIVE)==CTL_ENDED)return;   /* after the evidence: an ended playback's is ctl_settle's */
  if(o){
   CTL_FRESH();
   if(o>0){
    enc_commit_stage(bd.enc_q.key,bd.enc_q.enc,bd.enc_q.flags);
    copy(bd.state.message,bd.enc_q.enc?"Subtitle file read again":"Encoding kept as detected",sizeof bd.state.message);
   }else if(o==-1)copy(bd.state.message,"Could not read the file this way",sizeof bd.state.message);
   txn_finish(&bd.enc_q.txn,o>0?UB_BUS_O_APPLIED:o==-1?UB_BUS_O_REFUSED:UB_BUS_O_STALE,o>0?UB_OK:o==-1?UB_PARSE_ERROR:UB_STALE,0,(int32_t)bd.enc_q.enc);
   bd.status_dirty=1;
  }
 }
}
/* The txn a request left pending (its operation ends later, with one receipt): the slot holding its identity. A
 * listing (a query on the bus) is answered at once and published with the CATALOGUE topic; its slot only keeps
 * the ring's entry for its end. */
static struct txn *txn_slot(const struct txn *t){
 struct txn *s[5]={&bd.cand.txn,&bd.line_q.txn,&bd.commit_txn,&bd.enc_q.txn,&bd.list_q.txn};
 if(!t->id)return 0;
 for(unsigned i=0;i<5u;i++)if(s[i]->id==t->id&&s[i]->session==t->session&&s[i]->op==t->op&&!s[i]->ref.seq)return s[i];
 return 0;
}
/* ---- admission ---------------------------------------------------------------------------------
 * Every request of bdplay.sock has one rule, looked up for every request event (sv_drain) and, for a playback-scoped op,
 * evaluated by ctl_admit before its op runs, in one order:
 *   1. what names another identity: the playback the request names (its play_gen against the epoch), the edit's form and
 *      identity, the value, the source, the offer (pre): a refusal there says "this is not yours";
 *   2. one view of the life record (one life_lock section): L15 (an Open waiting for its decision: BUSY), then liveness:
 *      the playback this controller serves is OPENING or ACTIVE now; else the row's ended answer;
 *   3. what keeps the client's request or edit open (post: BUSY, LAG, NO_ENGINE readiness, IO_ERROR), after liveness, so
 *      an ended playback always answers its ended code;
 *   4. the clock, only for a timed op (its one deadline's anchor; a failed read: BUSY, nothing done);
 *   5. the scope (bd.adm): the playback, its disc, the due; the handler copies it into the record that waits.
 * Liveness is the last read of the life record before the first effect: the request's linearization point against E1
 * (lifecycle.c ub_hook_session_end marks ENDING under life_lock). pre and post read only this controller's own state,
 * never the life record (no snapshot(), no ctl_live()). No handler checks liveness itself. */
enum { ADM_PROCESS=0, ADM_SESSION, ADM_PLAYBACK };
enum { ADM_LIVE=1u, ADM_L15=2u };
struct ctl_rule {
 uint16_t op; uint8_t scope, needs;
 int (*pre)(const struct ub_sub_req *); int (*post)(const struct ub_sub_req *);
 int ended_rc; const char *ended_msg; uint32_t budget_ms;
};
#ifdef UB_HOST_TEST
static int ub_test_adm_clock_fail;    /* tests: the admission's clock read fails */
static unsigned ub_test_adm_life_reads;   /* tests: life record reads of the last admission that answered GO */
#endif
static int ctl_adm_clock(uint64_t *now){
#ifdef UB_HOST_TEST
 if(ub_test_adm_clock_fail)return -1;
#endif
 return ctl_clock(now);
}
static int adm_edit_form(const struct ub_sub_req *r){
 if(r->live.param>UB_LIVE_SYNC||!r->live.edit)return answer_dirty(UB_BAD_PATH,"Invalid edit request");
 return UB_OK;
}
/* the edit an op after BEGIN names: its client's id, its bus session, its playback and parameter, and an edit open */
static int adm_edit_ident(const struct ub_sub_req *r){
 int rc=adm_edit_form(r);
 if(rc)return rc;
 if(bd.brightness.phase==UB_SUB_PHASE_NONE||r->live.edit!=bd.brightness.id||bd.brightness.epoch!=bd.state.epoch||
    r->session!=bd.brightness.owner_session||r->live.param!=bd.brightness.param)
  return answer_dirty(UB_STALE,"Brightness transaction changed");
 return UB_OK;
}
/* the value a PREVIEW or COMMIT carries, and for D the file the edit was begun on */
static int adm_edit_value(const struct ub_sub_req *r){
 int32_t v=(int32_t)r->live.value;
 if(bd.brightness.param==UB_LIVE_SYNC){
  if(!ub_sync_valid(v))return answer_dirty(UB_BAD_PATH,"Invalid synchronization");
  if(!equal(bd.brightness.edit_source,bd.sync_source))return answer_dirty(UB_STALE,"Subtitle file changed");
 }else if(v<0||v>100)return answer_dirty(UB_BAD_PATH,"Invalid brightness percentage");
 return UB_OK;
}
/* GREEN's surface, pure (no life record read; brightness_snapshot_locked keeps STATUS's brightness_available): the level the
 * running engine shows, its colour channels equal, the seed taken and applied, no fault */
static int green_ready(uint32_t *color){
 uint32_t c=0;unsigned level;
 if(!brightness_surface_locked(&c))return 0;
 level=c&255u;
 if(bd.brightness.fault||((c>>8)&255u)!=level||((c>>16)&255u)!=level||!bd.brightness.seed_ok||bd.brightness.seed_pending)return 0;
 if(color)*color=c;
 return 1;
}
static int pre_select(const struct ub_sub_req *r){
 const struct sub_engine *e=valid_path(r->path)&&!hidden_file(r->path)?engine_for(r->path):0;
 if(!e||!listed_file(r->path))return answer_dirty(UB_BAD_PATH,"Choose a listed subtitle file");
 return UB_OK;
}
static int pre_reload(const struct ub_sub_req *r){
 (void)r;
 if(!bd.current_path[0])return answer_dirty(UB_NO_ENGINE,"No selected subtitle to reload");
 if(!valid_path(bd.current_path)||hidden_file(bd.current_path)||!engine_for(bd.current_path))return answer_dirty(UB_BAD_PATH,"Choose a listed subtitle file");
 return UB_OK;
}
static int post_display(const struct ub_sub_req *r){
 (void)r;   /* O1: also with no engine while a SELECT / RELOAD is being prepared (its file then binds with this intent) */
 if(!own_active()&&!(bd.cand.phase&&(bd.cand.origin==CAND_USER||bd.cand.origin==CAND_RELOAD||bd.cand.txn.id)))return answer_dirty(UB_NO_ENGINE,"Select a subtitle first");
 return UB_OK;
}
static int pre_level(const struct ub_sub_req *r){
 if(r->text_level.value>UB_TEXT_LEVEL_MAX)return answer_dirty(UB_BAD_PATH,"Invalid subtitle text level");
 return UB_OK;
}
static int post_level(const struct ub_sub_req *r){
 (void)r;
 if(bd.brightness.phase!=UB_SUB_PHASE_NONE&&bd.brightness.param==UB_LIVE_BRIGHTNESS)return answer_dirty(UB_BUSY,"Finish the brightness transaction first");
 return UB_OK;
}
static int pre_begin(const struct ub_sub_req *r){
 int rc=adm_edit_form(r);
 if(rc)return rc;
 if(bd.brightness.phase!=UB_SUB_PHASE_NONE)return answer_dirty(UB_BUSY,bd.brightness.param==UB_LIVE_SYNC?"Synchronization edit is still running":"Brightness transaction is still running");
 return UB_OK;
}
static int post_begin(const struct ub_sub_req *r){
 if(r->live.param==UB_LIVE_SYNC){
  if(!valid_path(bd.sync_source))return answer_dirty(UB_NO_ENGINE,"No subtitle to synchronize");
  if(cand_loading())return answer_dirty(UB_BUSY,"The subtitle file is still loading");   /* its D is saved only once read */
  return UB_OK;
 }
 if(!green_ready(0))return answer_dirty(UB_NO_ENGINE,"Subtitle brightness is not ready");
 return UB_OK;
}
static int pre_preview(const struct ub_sub_req *r){
 int rc=adm_edit_ident(r);
 return rc?rc:adm_edit_value(r);
}
static int post_open_edit(const struct ub_sub_req *r){
 (void)r;
 if(bd.brightness.phase==UB_SUB_PHASE_COMMIT)return answer_dirty(UB_BUSY,"Brightness save is already authorized");
 return UB_OK;
}
static int pre_line(const struct ub_sub_req *r){
 int rc=adm_edit_ident(r);
 if(rc)return rc;
 if(bd.brightness.param==UB_LIVE_SYNC&&r->live.value!=-1&&r->live.value!=1)return answer_dirty(UB_BAD_PATH,"Invalid line request");
 return UB_OK;
}
static int post_line(const struct ub_sub_req *r){
 int rc=post_open_edit(r);
 if(rc)return rc;
 if(bd.brightness.param==UB_LIVE_SYNC&&(!eng_now()||!lines_ready()))return answer_dirty(UB_NO_ENGINE,"No cue index for this subtitle");
 return UB_OK;
}
static int pre_cancel(const struct ub_sub_req *r){
 int rc=adm_edit_ident(r);
 if(rc)return rc;
 if(r->live.value)return answer_dirty(UB_BAD_PATH,bd.brightness.param==UB_LIVE_SYNC?"Invalid synchronization cancel":"Invalid brightness cancel");
 return UB_OK;
}
static int post_commit(const struct ub_sub_req *r){
 int32_t v=(int32_t)r->live.value;uint32_t c=0,level;int rc=post_open_edit(r);
 if(rc)return rc;
 if(bd.brightness.param==UB_LIVE_SYNC){
  if(bd.line_q.seq)return answer_dirty(UB_BUSY,"Still looking for the line");   /* its answer would change D: the retry compares D after it */
  if(ub_sync_norm(v)!=sync_now())return answer_dirty(UB_SUB_E_LAG,"Confirm the latest synchronization preview first");   /* the PREVIEW stays */
  return UB_OK;
 }
 /* a brightness not available now and a value that is not the preview's keep the PREVIEW, each with its answer */
 if(!green_ready(&c))return answer_dirty(UB_NO_ENGINE,"Subtitle brightness is not ready");
 level=c&255u;
 if(level!=ub_brightness_level((unsigned)v)||ub_brightness_percent(level)!=(uint32_t)v)return answer_dirty(UB_SUB_E_LAG,"Confirm the latest brightness preview first");
 /* no engage to send it to: refused, the PREVIEW stays editable and cancellable, nothing is authorized */
 if(!link_usable())return answer_dirty(UB_IO_ERROR,"Brightness applied; save request could not be sent");
 return UB_OK;
}
/* the offer the choice answers is TEXT's record for the session that runs now (read from the engine, not STATUS's copy) */
static int pre_enc(const struct ub_sub_req *r){
 const struct sub_engine *e=eng_now();uint32_t ts=0;struct ub_engine_now tn;
 if(r->enc.enc>=UB_ST_ENC_COUNT||(r->enc.flags&~UB_ENC_SET_ASKED))return answer_dirty(UB_BAD_PATH,"Unknown encoding");
 if(e&&e->choose_encoding){e->now(&tn);ts=tn.session;}
 if(!ts||bd.enc_rec.session!=ts||r->enc.text_session!=bd.enc_rec.session||r->enc.record_seq!=bd.enc_rec.seq||
    memcmp(r->enc.key,bd.enc_rec.key,sizeof r->enc.key))return answer_dirty(UB_STALE,"The subtitle file changed");
 return UB_OK;
}
static int post_enc(const struct ub_sub_req *r){
 if(!em_room(r->enc.key))return answer_dirty(UB_BUSY,"Saving earlier encoding choices; try again");
 return UB_OK;
}
#define ADM_CLOSED "Playback subtitle session is closed"
static const struct ctl_rule ctl_rules[]={
 {UB_SUB_Q_LIST,ADM_PROCESS,0,0,0,0,0,0},
 {UB_SUB_Q_LIST_FLAT,ADM_PROCESS,0,0,0,0,0,0},
 {UB_SUB_Q_HINT,ADM_PROCESS,0,0,0,0,0,0},
 {UB_SUB_SELECT,ADM_PLAYBACK,ADM_LIVE|ADM_L15,pre_select,0,UB_NO_ENGINE,ADM_CLOSED,UB_LOAD_DEADLINE_MS},
 {UB_SUB_RELOAD,ADM_PLAYBACK,ADM_LIVE|ADM_L15,pre_reload,0,UB_NO_ENGINE,ADM_CLOSED,UB_LOAD_DEADLINE_MS},
 {UB_SUB_ON,ADM_PLAYBACK,ADM_LIVE,0,post_display,UB_NO_ENGINE,ADM_CLOSED,0},
 {UB_SUB_OFF,ADM_PLAYBACK,ADM_LIVE,0,post_display,UB_NO_ENGINE,ADM_CLOSED,0},
 {UB_SUB_SET_TEXT_LEVEL,ADM_PLAYBACK,ADM_LIVE,pre_level,post_level,UB_NO_ENGINE,ADM_CLOSED,0},
 {UB_SUB_EDIT_BEGIN,ADM_PLAYBACK,ADM_LIVE,pre_begin,post_begin,UB_NO_ENGINE,ADM_CLOSED,0},
 {UB_SUB_EDIT_PREVIEW,ADM_PLAYBACK,ADM_LIVE,pre_preview,post_open_edit,UB_SUB_E_PLAYBACK,"Playback ended",0},
 {UB_SUB_EDIT_LINE,ADM_PLAYBACK,ADM_LIVE,pre_line,post_line,UB_SUB_E_PLAYBACK,"Playback ended",UB_LINE_WAIT_MS},
 {UB_SUB_EDIT_CANCEL,ADM_PLAYBACK,0,pre_cancel,post_open_edit,0,0,0},   /* a revert: always allowed */
 {UB_SUB_EDIT_COMMIT,ADM_PLAYBACK,ADM_LIVE,pre_preview,post_commit,UB_SUB_E_PLAYBACK,"Playback ended",UB_SYNC_COMMIT_WAIT_MS},
 {UB_SUB_SET_ENCODING,ADM_PLAYBACK,ADM_LIVE,pre_enc,post_enc,UB_STALE,"Playback ended",UB_ENC_WAIT_MS},
 {UB_SUB_ROOM_PREVIEW,ADM_SESSION,0,0,0,0,0,0},   /* room_mutation: its session incarnation and seq */
 {UB_SUB_ROOM_STOP,ADM_SESSION,0,0,0,0,0,0},
};
_Static_assert(UB_SYNC_COMMIT_WAIT_MS==UB_BRIGHT_SAVE_WAIT_MS,"one COMMIT row bounds both parameters' saves");
static const struct ctl_rule *ctl_rule_for(uint32_t op){
 for(unsigned i=0;i<sizeof ctl_rules/sizeof *ctl_rules;i++)if(ctl_rules[i].op==op)return &ctl_rules[i];
 return 0;
}
static int ctl_admit(const struct ub_sub_req *r){
 const struct ctl_rule *k=ctl_rule_for(r->op);struct ub_life_view v;int rc;uint64_t now=0;
#ifdef UB_HOST_TEST
 unsigned reads=__atomic_load_n(&ub_life_test_reads,__ATOMIC_RELAXED);
#endif
 if(!k)return answer_dirty(UB_BAD_PATH,"Unknown menu request");
 if(k->scope!=ADM_PLAYBACK)return UB_OK;
 if(r->epoch!=bd.state.epoch)return answer_dirty(UB_SUB_E_PLAYBACK,"Playback changed; refresh the menu");
 if(k->pre&&(rc=k->pre(r)))return rc;
 ub_life_view(&v);   /* one life_lock section for L15 and liveness */
 if((k->needs&ADM_L15)&&v.state==UB_LIFE_OPENING)return answer_dirty(UB_BUSY,"The player is opening a subtitle; try again");
 if((k->needs&ADM_LIVE)&&!(bd.gen&&!bd.gen_done&&v.gen==bd.gen&&(v.state==UB_LIFE_OPENING||v.state==UB_LIFE_ACTIVE)))
  return answer_dirty(k->ended_rc,k->ended_msg);
 bd.adm_live=bd.gen&&!bd.gen_done&&v.gen==bd.gen&&(v.state==UB_LIFE_OPENING||v.state==UB_LIFE_ACTIVE);
 if(k->post&&(rc=k->post(r)))return rc;
 if(k->budget_ms&&ctl_adm_clock(&now))return answer_dirty(UB_BUSY,"Subtitle clock unavailable; try again");
 ctl_scope_here(&bd.adm);   /* the scope: the playback just checked, its disc, the due of a timed op */
 CTL_DECIDED();
 bd.adm.timed=k->budget_ms!=0;bd.adm.due=bd.adm.timed?(uint32_t)now+k->budget_ms:0;bd.adm_now=(uint32_t)now;
#ifdef UB_HOST_TEST
 ub_test_adm_life_reads=__atomic_load_n(&ub_life_test_reads,__ATOMIC_RELAXED)-reads;
#endif
 return UB_OK;
}
static int process_op(const struct ub_sub_req *r);
/* One request: its playback generation first (another playback's request is refused before any effect, the
 * listings aside), then its op. *pending: the slot of an operation that goes on (deferred), else 0 and the answer
 * is the result. */
static int process(const struct ub_sub_req *r,struct txn **pending){
 int rc;struct txn *slot;
 bd.refuse_why=0;
 bd.txn_now=(struct txn){r->seq,r->op,r->session,r->pid,{0,0,0,0,0}};
 rc=ctl_admit(r);
 if(rc==UB_OK)rc=process_op(r);
 slot=txn_slot(&bd.txn_now);
 if(!slot)
  receipt_put(&bd.txn_now,rc==UB_OK||rc==UB_LIMIT?UB_BUS_O_APPLIED:rc==UB_STALE?UB_BUS_O_STALE:UB_BUS_O_REFUSED,rc,
   (r->op==UB_SUB_SELECT||r->op==UB_SUB_RELOAD)&&rc!=UB_OK&&rc!=UB_STALE?(int32_t)bd.refuse_why:0,0);
 if(pending)*pending=slot;
 zero(&bd.txn_now,sizeof bd.txn_now);zero(&bd.adm,sizeof bd.adm);bd.adm_now=0;bd.adm_live=0;
 return rc;
}
static int process_op(const struct ub_sub_req *r) {
 switch(r->op) {
 case UB_SUB_Q_LIST:return catalogue(r->path[0]?r->path:bd.state.dir);
 case UB_SUB_Q_LIST_FLAT:return catalogue_flat(r->path[0]?r->path:bd.state.dir);
 case UB_SUB_SELECT:return engine_select(r->path,SEL_USER);
 case UB_SUB_RELOAD:return engine_select(bd.current_path,SEL_RELOAD);   /* the file read anew */
 case UB_SUB_OFF:return display_set(0);
 case UB_SUB_ON:return display_set(1);
 case UB_SUB_SET_TEXT_LEVEL:return text_level_set(r->text_level.value);
 case UB_SUB_SET_ENCODING:return encoding_request(r);
 case UB_SUB_EDIT_BEGIN:case UB_SUB_EDIT_PREVIEW:
 case UB_SUB_EDIT_COMMIT:case UB_SUB_EDIT_CANCEL:case UB_SUB_EDIT_LINE:return brightness_request(r);
 }
 return finish(UB_BAD_PATH,"Unknown menu request");
}
/* the first listing (once, and again when the helper's start folder arrives later): posted to the io thread */
static void worker_first_listing(void){(void)listing_post(PICK_START,bd.hint_start_dir);}

/* ---- bdplay.sock: the SUBTITLE server ------------
 * The controller serves the family from its own loop: ub_ctl_main opens it on this thread (the bus records the
 * owner and, in test builds, asserts it on every call), ctl_sleep watches its descriptors and deadline, and sv_drain
 * takes at most UB_SV_EVENTS_PER_TURN events per call between the controller's steps, never inside a bus frame and
 * with no lock held. A request is answered inside its event: decoded (subtitle_wire.h), the session's pending
 * op of its family handled first, process() (the generation checked there), the topics it changed marked (a client sees a
 * state before the answer that caused it), then DONE, REFUSED, BUSY or DEFERRED with the ref its txn
 * keeps for the receipt. A connection lost (DETACHED) or its process gone (GONE) reverts that session's open live
 * edit; a COMMIT and the other families go on to their real outcome. Topics are rendered
 * from the controller's state when sent (pure). */
#define UB_SV_EVENTS_PER_TURN 32u
static struct { struct ub_bus_server s; uint32_t open,failed; uint64_t retry_at; } sv_ep;
#ifdef UB_HOST_TEST
static int test_sv_wanted;   /* a test with a dispsrv side (ub_test_srv): the loop opens the server */
#endif
#define SV_UI UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV)
#define SV_CTL UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL)
static const struct ub_bus_op sv_ops[]={
 {UB_SUB_Q_LIST,UB_BUS_K_QUERY,0,UB_SUB_LIST_MIN,UB_SUB_LIST_MAX,SV_UI|SV_CTL,0},
 {UB_SUB_Q_LIST_FLAT,UB_BUS_K_QUERY,0,UB_SUB_LIST_MIN,UB_SUB_LIST_MAX,SV_UI|SV_CTL,0},
 {UB_SUB_Q_HINT,UB_BUS_K_QUERY,0,0,0,SV_CTL,0},
 {UB_SUB_SELECT,UB_BUS_K_MUTATE,UB_SUBF_PICK,UB_SUB_SELECT_MIN,UB_SUB_SELECT_MAX,SV_UI,UB_SUB_DEFER_PICK_MS},
 {UB_SUB_RELOAD,UB_BUS_K_MUTATE,UB_SUBF_PICK,UB_SUB_GEN_BYTES,UB_SUB_GEN_BYTES,SV_UI,UB_SUB_DEFER_PICK_MS},
 {UB_SUB_ON,UB_BUS_K_MUTATE,0,UB_SUB_GEN_BYTES,UB_SUB_GEN_BYTES,SV_UI,0},
 {UB_SUB_OFF,UB_BUS_K_MUTATE,0,UB_SUB_GEN_BYTES,UB_SUB_GEN_BYTES,SV_UI,0},
 {UB_SUB_SET_TEXT_LEVEL,UB_BUS_K_MUTATE,0,UB_SUB_LEVEL_BYTES,UB_SUB_LEVEL_BYTES,SV_UI,0},
 {UB_SUB_EDIT_BEGIN,UB_BUS_K_MUTATE,UB_SUBF_EDIT,UB_SUB_EDIT_BYTES,UB_SUB_EDIT_BYTES,SV_UI,0},
 {UB_SUB_EDIT_PREVIEW,UB_BUS_K_MUTATE,UB_SUBF_EDIT,UB_SUB_EDIT_BYTES,UB_SUB_EDIT_BYTES,SV_UI,0},
 {UB_SUB_EDIT_LINE,UB_BUS_K_MUTATE,UB_SUBF_EDIT,UB_SUB_EDIT_BYTES,UB_SUB_EDIT_BYTES,SV_UI,UB_SUB_DEFER_LINE_MS},
 {UB_SUB_EDIT_CANCEL,UB_BUS_K_MUTATE,UB_SUBF_EDIT,UB_SUB_EDIT_BYTES,UB_SUB_EDIT_BYTES,SV_UI,0},
 {UB_SUB_EDIT_COMMIT,UB_BUS_K_MUTATE,UB_SUBF_SAVE,UB_SUB_EDIT_BYTES,UB_SUB_EDIT_BYTES,SV_UI,UB_SUB_DEFER_SAVE_MS},
 {UB_SUB_SET_ENCODING,UB_BUS_K_MUTATE,UB_SUBF_ENC,UB_SUB_ENC_BYTES,UB_SUB_ENC_BYTES,SV_UI,UB_SUB_DEFER_ENC_MS},
 {UB_SUB_ROOM_PREVIEW,UB_BUS_K_MUTATE,0,UB_SUB_ROOM_PREVIEW_BYTES,UB_SUB_ROOM_PREVIEW_BYTES,SV_UI,0},
 {UB_SUB_ROOM_STOP,UB_BUS_K_MUTATE,0,UB_SUB_ROOM_STOP_BYTES,UB_SUB_ROOM_STOP_BYTES,SV_UI,0},
};
static uint16_t sv_render(void *user,uint16_t topic,uint32_t *rev,uint8_t *body,uint16_t cap);
static void sv_dump(void *user,struct ub_bus_json *j);
static const struct ub_bus_topic sv_topics[UB_BDPLAY_TOPIC_COUNT]={
 {UB_BUS_TOPIC_RECEIPT,0,0,0},
 {UB_SUB_T_STATUS,0,SV_UI|SV_CTL,sv_render},
 {UB_SUB_T_CATALOGUE,0,SV_UI|SV_CTL,sv_render},
 {UB_SUB_T_ENC_OFFER,0,SV_UI|SV_CTL,sv_render},
 {UB_SUB_T_ROOM_ENGINE,0,SV_UI|SV_CTL,sv_render},
 {UB_SUB_T_ROOM_SHOWN,0,SV_UI|SV_CTL,sv_render},
};
static void sv_open(void){
 struct ub_bus_server_cfg cfg;uint64_t now=0;
 if(sv_ep.open)return;
#ifdef UB_HOST_TEST
 if(!test_sv_wanted)return;   /* host tests serve no bdplay.sock unless they ask */
#endif
 (void)ub_payload_now_ms(&now);
 if(sv_ep.retry_at&&(int64_t)(now-sv_ep.retry_at)<0)return;
 sv_ep.retry_at=now+1000u;   /* engage makes the bus directory: tried again every second */
 zero(&cfg,sizeof cfg);
 cfg.service=UB_BUS_SVC_BDPLAY;cfg.role=UB_BUS_ROLE_BDPLAY;cfg.sessions_max=8;
 cfg.ops=sv_ops;cfg.op_count=sizeof sv_ops/sizeof *sv_ops;cfg.topics=sv_topics;cfg.topic_count=UB_BDPLAY_TOPIC_COUNT;
 cfg.dump=sv_dump;cfg.now=link_now;
 CTL_BUS();
 if(ub_bus_server_open(&sv_ep.s,&cfg)){
  if(!sv_ep.failed)ub_log_line("life","bdplay.sock not served yet (bus directory or bind lock); tried again every second");
  sv_ep.failed=1;return;
 }
 sv_ep.open=1;bd.status_dirty=1;bd.cat_dirty=1;
 ub_log_line("life","bdplay.sock served");
}
static void sv_settle(const struct ub_bus_ref *ref,uint32_t outcome,int32_t result,int32_t detail,int32_t value){
 if(!sv_ep.open)return;
 CTL_BUS();(void)ub_bus_settle(&sv_ep.s,ref,(uint8_t)outcome,result,detail,value);
}
static void sv_publish(uint16_t topic){if(sv_ep.open){CTL_BUS();ub_bus_publish(&sv_ep.s,topic);}}
/* the topics whose state changed since they were last marked; the offer by its identity (playback, session, seq) */
static void sv_publish_dirty(void){
 uint32_t g=bd.state.epoch,se=offer_current()?bd.enc_rec.session:0,sq=se?bd.enc_rec.seq:0;
 if(bd.status_dirty){snapshot();bd.status_dirty=0;sv_publish(UB_SUB_T_STATUS);}
 if(bd.cat_dirty){bd.cat_dirty=0;sv_publish(UB_SUB_T_CATALOGUE);}
 if(!bd.offer_seen||bd.offer_pub.gen!=g||bd.offer_pub.session!=se||bd.offer_pub.seq!=sq){
  bd.offer_seen=1;bd.offer_pub.gen=g;bd.offer_pub.session=se;bd.offer_pub.seq=sq;sv_publish(UB_SUB_T_ENC_OFFER);
 }
}
static void status_wire(struct ub_sub_status *w){
 const struct ub_sub_state *st=&bd.state;
 zero(w,sizeof *w);
 w->play_gen=st->epoch;
 w->flags=(st->active?UB_SUB_F_ACTIVE:0)|(st->enabled?UB_SUB_F_ENABLED:0)|(st->brightness_known?UB_SUB_F_BRIGHT_KNOWN:0)|
          (st->brightness_available?UB_SUB_F_BRIGHT_AVAIL:0)|(st->sync_caps&UB_STATUS_SYNC_WINDOW?UB_SUB_F_SYNC_WINDOW:0)|
          (st->sync_caps&UB_STATUS_SYNC_LINES?UB_SUB_F_SYNC_LINES:0);
 w->subtitle_state=(uint8_t)st->subtitle_state;w->display_intent=(uint8_t)st->display_intent;
 w->edit_param=(uint8_t)st->edit_param;w->edit_phase=(uint8_t)st->brightness_phase;
 w->edit_id=st->brightness_phase?st->brightness_edit:0;w->edit_owner=st->brightness_phase?st->brightness_owner_pid:0;
 w->text_level=st->text_level;w->brightness_percent=st->brightness_percent;
 w->sync_ms=st->sync_ms;w->sync_gen=st->sync_gen;
 w->recover_engine=st->recover_engine;w->recover_session=st->recover_session;
 w->text_session=st->text_session;w->text_encoding=st->text_encoding;
 w->saved=st->sync_saved;
 copy(w->current,st->current,sizeof w->current);
}
static uint16_t sv_render(void *user,uint16_t topic,uint32_t *rev,uint8_t *body,uint16_t cap){
 static const struct ub_enc_choice none;
 (void)user;(void)rev;
 if(topic==UB_SUB_T_STATUS&&cap>=UB_SUB_STATUS_BYTES){
  struct ub_sub_status w,chk;status_wire(&w);ub_sub_status_put(body,&w);
  /* the body dispsrv reads with this same reader; one it refuses would be dropped there (a drift of either
   * end's grammar): counted, logged once */
  if(ub_sub_status_get(body,UB_SUB_STATUS_BYTES,&chk)&&!bd.status_bad++)
   ub_log_line("life","bdplay.sock: a STATUS this process rendered does not decode (codec drift): its readers drop it");
  return UB_SUB_STATUS_BYTES;
 }
 if(topic==UB_SUB_T_CATALOGUE&&cap>=UB_SUB_CAT_BYTES){
  struct ub_sub_cat c;zero(&c,sizeof c);
  c.rev=bd.state.cat_rev;c.list_id=bd.state.cat_list;c.pending_id=bd.state.cat_pending;c.result=bd.state.cat_result;c.count=bd.state.count;c.kind=bd.state.cat_kind;
  copy(c.dir,bd.state.dir,sizeof c.dir);copy(c.message,bd.state.cat_message,sizeof c.message);
  ub_sub_cat_put(body,&c);return UB_SUB_CAT_BYTES;
 }
 if(topic==UB_SUB_T_ENC_OFFER&&cap>=UB_SUB_OFFER_BYTES){ub_sub_offer_put(body,bd.state.epoch,offer_current()?&bd.enc_rec:&none);return UB_SUB_OFFER_BYTES;}
 if(topic==UB_SUB_T_ROOM_ENGINE&&cap>=UB_SUB_ROOM_ENGINE_BYTES){
  struct ub_sub_room_engine e;const struct ub_text_room_facts *f=&bd.room.engine;
  e.profile=f->profile;e.subtitles=f->subtitles;e.canvas=f->canvas;e.style_epoch=f->style_epoch;e.style_generation=f->style_generation;
  ub_sub_room_engine_put(body,&e);return UB_SUB_ROOM_ENGINE_BYTES;
 }
 if(topic==UB_SUB_T_ROOM_SHOWN&&cap>=UB_SUB_ROOM_SHOWN_BYTES){ub_sub_room_shown_put(body,&bd.room.shown);return UB_SUB_ROOM_SHOWN_BYTES;}
 return 0;
}
/* engage ctl dump bdplay: the controller's own section (pure: its state, as the last turn left it) */
static void sv_dump(void *user,struct ub_bus_json *j){
 static const char *const outcome[]={"none","applied","refused","stale","preempted","expired","aborted"};
 static const char *const phase[]={"none","probing","loading","hint","encoding"};
 const struct sub_engine *e=eng_now();(void)user;
 ub_bus_json_begin(j,"controller");
 ub_bus_json_u32(j,"gen",bd.gen);ub_bus_json_bool(j,"settled",(int)bd.gen_done);ub_bus_json_u32(j,"play_gen",bd.state.epoch);
 ub_bus_json_bool(j,"first_listing",(int)bd.first_done);
 ub_bus_json_str(j,"engine",e?e->name:"none");ub_bus_json_bool(j,"shown",(int)bd.state.enabled);
 ub_bus_json_u32(j,"intent",bd.state.display_intent);ub_bus_json_u32(j,"subtitle_state",bd.state.subtitle_state);
 ub_bus_json_str(j,"current",bd.state.current);
 ub_bus_json_begin(j,"candidate");
 ub_bus_json_str(j,"phase",bd.cand.phase>=0&&bd.cand.phase<5?phase[bd.cand.phase]:"?");
 ub_bus_json_str(j,"origin",cand_origin_names[bd.cand.origin>=0&&bd.cand.origin<6?bd.cand.origin:0]);
 ub_bus_json_str(j,"path",bd.cand.phase?bd.cand.path:"");
 ub_bus_json_end(j);
 ub_bus_json_begin(j,"edit");
 ub_bus_json_u32(j,"id",bd.brightness.id);ub_bus_json_u32(j,"param",bd.brightness.param);ub_bus_json_u32(j,"phase",bd.brightness.phase);
 ub_bus_json_u32(j,"session",bd.brightness.owner_session);ub_bus_json_u32(j,"owner",bd.brightness.owner);
 ub_bus_json_end(j);
 ub_bus_json_i32(j,"sync_ms",bd.state.sync_ms);ub_bus_json_bool(j,"line_pending",bd.line_q.seq!=0);ub_bus_json_bool(j,"encoding_pending",bd.enc_q.txn.id!=0);
 ub_bus_json_begin(j,"catalogue");
 ub_bus_json_u32(j,"rev",bd.state.cat_rev);ub_bus_json_u32(j,"list",bd.state.cat_list);ub_bus_json_u32(j,"pending",bd.state.cat_pending);
 ub_bus_json_u32(j,"count",bd.state.count);ub_bus_json_i32(j,"result",bd.state.cat_result);ub_bus_json_str(j,"message",bd.state.cat_message);
 ub_bus_json_str(j,"dir",bd.state.dir);
 ub_bus_json_end(j);
 ub_bus_json_str(j,"link_engage",link_name(bd.link_state));ub_bus_json_u32(j,"hint_gen",bd.hint.held?bd.hint.held_gen:0);
 ub_bus_json_begin(j,"room");   /* the Configurator's preview: its session and seq, TEXT's last picture drawn */
 ub_bus_json_bool(j,"open",(int)bd.room.live);ub_bus_json_u32(j,"session",bd.room.live?bd.room.session:0);ub_bus_json_u32(j,"seq",bd.room.live?bd.room.seq:0);
 ub_bus_json_u32(j,"shown_session",bd.room.shown.session);ub_bus_json_u32(j,"shown_seq",bd.room.shown.seq);ub_bus_json_u32(j,"shown_us",bd.room.shown.render_us);
 ub_bus_json_bool(j,"canvas",bd.room.engine.canvas);
 ub_bus_json_end(j);
 ub_bus_json_begin(j,"style");   /* the pair handed to TEXT: its key, a newer snapshot not handed yet */
 ub_bus_json_u32(j,"epoch",bd.style.have?bd.style.epoch:0);ub_bus_json_u32(j,"generation",bd.style.have?bd.style.generation:0);
 ub_bus_json_bool(j,"waiting",(int)bd.style.want);
 ub_bus_json_end(j);
 ub_bus_json_begin(j,"facts");   /* the producer of engage's SUBMEM and ENCODINGS */
 ub_bus_json_bool(j,"disc",bd.sm.disc[0]&&bd.sm.disc_gen==bd.gen);ub_bus_json_u32(j,"pending",bd.sm.pend);
 ub_bus_json_bool(j,"staging",bd.sm.stage_ticket!=0);ub_bus_json_bool(j,"commit_open",bd.sm.commit.ticket!=0);
 {unsigned n=0;for(unsigned i=0;i<UB_ENC_QUEUE;i++)n+=bd.em.k[i].pend!=0;ub_bus_json_u32(j,"encodings_pending",n);}
 ub_bus_json_end(j);
 ub_bus_json_i32(j,"last_result",bd.state.result);ub_bus_json_str(j,"last_message",bd.state.message);
 ub_bus_json_array(j,"receipts");
 for(unsigned i=0;i<UB_SUB_RECEIPTS;i++){
  const struct ub_sub_receipt *r=&bd.state.receipts[(bd.state.receipt_next-1u-i)&(UB_SUB_RECEIPTS-1u)];
  if(!r->outcome)continue;
  ub_bus_json_begin(j,0);
  ub_bus_json_u32(j,"session",r->session);ub_bus_json_u32(j,"id",r->id);ub_bus_json_u32(j,"op",r->op);
  ub_bus_json_str(j,"outcome",r->outcome<=UB_BUS_O_ABORTED?outcome[r->outcome]:"?");
  ub_bus_json_i32(j,"result",r->result);ub_bus_json_i32(j,"detail",r->detail);ub_bus_json_i32(j,"value",r->value);
  ub_bus_json_end(j);
 }
 ub_bus_json_end(j);
 ub_bus_json_end(j);
}
/* A connection ended (DETACHED) or its process is gone (GONE): that session's open live edit goes back, a line
 * question of it ends ABORTED; its COMMIT, its SELECT and its encoding go on to their real outcome
 * (PICK, ENC and SAVE are untouched; the bus delivers or discards their receipts). Another session's edit stays. */
/* ---- the Subtitle Configurator's preview (ROOM_* on bdplay.sock) ----
 * The room is one session's: the latest ROOM_PREVIEW admitted names it. Its blob (the room's look, at most 64 KiB, a
 * file of the room's process: the session's authenticated peer is its publisher) is read before the answer; a
 * failed read is REFUSED and nothing changes. TEXT gets the request with this controller's number for the picture,
 * bound here and never repeated, so a reused session number or a restarted room's seq never names an older picture.
 * The room ends by its ROOM_STOP (for its latest seq or later), or when its session ends (DETACHED, GONE: the
 * connection's EOF is the stop). Not playback-scoped: the room outlives a playback; TEXT draws while a TEXT session is
 * bound. */
static void room_end(const char *why){
 if(!bd.room.live)return;
 bd.room.live=0;ub_engines.text_room(0);
 zero(&bd.room.shown,sizeof bd.room.shown);sv_publish(UB_SUB_T_ROOM_SHOWN);   /* no picture of a retired request */
 ub_log_line("life","room: preview of session %u ended (%s)",bd.room.session,why);
}
/* the room's session incarnation: the same session slot and the same peer process (a slot is reused after GONE) */
static int room_same(uint32_t session,const struct ub_bus_peer *peer){
 return bd.room.session&&bd.room.session==session&&bd.room.peer.pid==peer->pid&&bd.room.peer.birth==peer->birth;
}
static void room_mutation(struct ub_bus_call *c,uint16_t op,const uint8_t *b,uint16_t len){
 uint32_t session,seq=0;struct ub_bus_peer peer;
 CTL_BUS();session=ub_bus_call_session(c);
 CTL_BUS();peer=*ub_bus_call_peer(c);
 if(op==UB_SUB_ROOM_STOP){
  if(ub_sub_room_stop_get(b,len,&seq)){CTL_BUS();(void)ub_bus_refuse(c,UB_BAD_PATH);return;}
  if(room_same(session,&peer)&&seq>=bd.room.seq){bd.room.seq=seq;room_end("stopped");}   /* an older Stop: nothing */
  CTL_BUS();(void)ub_bus_done(c,UB_OK,0,0);return;
 }
 {
  struct ub_sub_room_preview p;struct ub_text_room_req r;int32_t n=0;
  if(ub_sub_room_preview_get(b,len,&p)){CTL_BUS();(void)ub_bus_refuse(c,UB_BAD_PATH);return;}
  /* not newer than what this session's incarnation already showed or stopped: nothing */
  if(room_same(session,&peer)&&p.seq<=bd.room.seq){CTL_BUS();(void)ub_bus_done(c,UB_OK,0,0);return;}
  if(!ub_bus_blob_none(&p.look)){
   CTL_BUS();n=ub_bus_blob_get(&peer,&p.look,ctl_doc,sizeof ctl_doc);
   if(n<0){CTL_BUS();(void)ub_bus_refuse(c,UB_IO_ERROR);return;}   /* the blob unreadable: nothing applied */
  }
  if(!bd.room.live||bd.room.session!=session)ub_log_line("life","room: preview of session %u (seq %u)",session,p.seq);
  if(!++bd.room.req_next)bd.room.req_next=1;
  bd.room.live=1;bd.room.session=session;bd.room.peer=peer;bd.room.seq=p.seq;bd.room.req=bd.room.req_next;
  zero(&r,sizeof r);
  r.req=bd.room.req;r.owner=session;r.seq=p.seq;r.profile=p.profile;r.plate=p.plate;r.frame=p.frame;r.sample=p.sample;
  r.font_percent=p.font_percent;r.position=p.position;r.look=n?ctl_doc:0;r.look_n=(uint32_t)n;
  ub_engines.text_room(&r);
  CTL_BUS();(void)ub_bus_done(c,UB_OK,0,0);
 }
}
/* What TEXT drew last and its view for the room: published when they changed (every turn; TEXT posts a picture) */
static void room_publish(void){
 struct ub_text_room_shown s;
 ub_engines.text_room_shown(&s);
 if(s.count==bd.room.shown_count)return;
 bd.room.shown_count=s.count;
 if(!bd.room.live||s.req!=bd.room.req)return;   /* drawn for a request retired since: not the room's picture */
 bd.room.shown.session=s.owner;bd.room.shown.seq=s.seq;bd.room.shown.render_us=s.render_us;
 sv_publish(UB_SUB_T_ROOM_SHOWN);
}
#ifdef UB_HOST_TEST
static int test_room_engine_on;static struct ub_text_room_facts test_room_engine;   /* the e2e's TEXT view (ROOM_ENGINE) */
#endif
static void room_engine(const struct ub_text_room_facts *f){
 if(!memcmp(f,&bd.room.engine,sizeof *f))return;
 bd.room.engine=*f;sv_publish(UB_SUB_T_ROOM_ENGINE);
}
static void sv_session(uint32_t session,uint8_t end){
 int rc;
 if(bd.room.live&&bd.room.session==session)room_end(end==UB_BUS_END_GONE?"its process is gone":"its connection ended");
 if(end==UB_BUS_END_GONE&&bd.room.session==session)bd.room.session=0;   /* the incarnation retired: its seq forgotten */
 if(bd.brightness.phase!=UB_SUB_PHASE_PREVIEW||bd.brightness.owner_session!=session)return;
 if(bd.line_q.seq&&bd.line_q.txn.session==session)line_end(UB_BUS_O_ABORTED,0);
 rc=brightness_cancel(1);
 (void)finish(rc?rc:UB_STALE,rc?"Edit owner ended; restoration unconfirmed":"Edit owner ended; preview restored");
 bd.status_dirty=1;
}
static void sv_query(struct ub_bus_call *c,uint16_t op,const uint8_t *b,uint16_t len){
 struct ub_sub_list q;
 if(op==UB_SUB_Q_HINT){
  uint8_t o[UB_BDPLAY_HINT_BYTES];
  if(!bd.hint.held){CTL_BUS();(void)ub_bus_answer(c,UB_NO_ENGINE,0,0,0);return;}
  ub_bdplay_hint_put(o,&bd.hint.h);CTL_BUS();(void)ub_bus_answer(c,UB_OK,0,o,sizeof o);return;
 }
 if(ub_sub_list_get(b,len,&q)){CTL_BUS();(void)ub_bus_answer(c,UB_BAD_PATH,0,0,0);return;}
 if(q.path[0]){
  /* a listing starts (only once the start-up listing was posted: it would supersede a menu's) */
  struct ub_sub_req r;uint8_t id[UB_SUB_LISTING_BYTES];int rc;
  if(!bd.first_done){CTL_BUS();(void)ub_bus_busy(c,100);return;}
  zero(&r,sizeof r);r.op=op;r.seq=0;r.session=ub_bus_call_session(c);r.pid=ub_bus_call_peer(c)->pid;
  copy(r.path,q.path,sizeof r.path);
  bd.menu_asked=1;
  rc=process(&r,0);
  sv_publish_dirty();
  if(rc){CTL_BUS();(void)ub_bus_answer(c,rc,0,0,0);return;}
  ub_bus_put32(id,bd.list_q.ticket);
  CTL_BUS();(void)ub_bus_answer(c,UB_SUB_R_LISTING,0,id,sizeof id);
  return;
 }
 /* a page of the current catalogue: items from the cursor while they fit */
 if(q.rev&&q.rev!=bd.state.cat_rev){CTL_BUS();(void)ub_bus_answer(c,UB_BUS_E_CHANGED,0,0,0);return;}
 {
  uint8_t o[UB_BUS_BODY_MAX];unsigned at=UB_SUB_PAGE_HDR,i=q.cursor,n=0;
  while(i<bd.state.count&&i<UB_MAX_ITEMS){
   unsigned w=ub_sub_item_put(o+at,(unsigned)sizeof o-at,&bd.state.items[i]);
   if(!w){if(!n){i++;continue;}break;}   /* a path the wire cannot carry is skipped (never a stuck cursor) */
   at+=w;n++;i++;
  }
  ub_bus_put32(o,bd.state.cat_rev);ub_bus_put32(o+4,i<bd.state.count?i:0);ub_bus_put16(o+8,(uint16_t)n);ub_bus_put16(o+10,(uint16_t)(at-UB_SUB_PAGE_HDR));
  CTL_BUS();(void)ub_bus_answer(c,UB_OK,0,o,(uint16_t)at);
 }
}
/* the value an EDIT_BEGIN just admitted: D the sync edit started from, or the percent of the level GREEN's edit
 * started from (a level no percent names reads as the nearest percent: its owner previews before it commits) */
static int32_t begin_value(void){
 return bd.brightness.param==UB_LIVE_SYNC?bd.brightness.sync_base:(int32_t)ub_brightness_percent(bd.brightness.base_level&255u);
}
static void sv_mutation(struct ub_bus_call *c,uint16_t op,const uint8_t *b,uint16_t len){
 struct ub_sub_req r;struct ub_bus_ref pend;struct txn *slot=0;int rc,bad=0;
 if(op==UB_SUB_ROOM_PREVIEW||op==UB_SUB_ROOM_STOP){room_mutation(c,op,b,len);return;}   /* family 0, no playback */
 zero(&r,sizeof r);
 r.op=op;r.seq=ub_bus_call_seq(c);r.session=ub_bus_call_session(c);r.pid=ub_bus_call_peer(c)->pid;
 switch(op){
 case UB_SUB_SELECT:bad=ub_sub_select_get(b,len,&r.epoch,r.path);break;
 case UB_SUB_RELOAD:case UB_SUB_ON:case UB_SUB_OFF:bad=ub_sub_gen_get(b,len,&r.epoch);break;
 case UB_SUB_SET_TEXT_LEVEL:bad=ub_sub_level_get(b,len,&r.epoch,&r.text_level.value);break;
 case UB_SUB_SET_ENCODING:bad=ub_sub_enc_get(b,len,&r.enc);r.epoch=r.enc.play_gen;break;
 default:{struct ub_sub_edit e={0,0,0,0};bad=ub_sub_edit_get(b,len,&e);r.epoch=e.play_gen;r.live.edit=e.edit;r.live.param=e.param;r.live.value=e.value;}
 }
 if(bad){CTL_BUS();(void)ub_bus_refuse(c,UB_BAD_PATH);return;}
 bd.menu_asked=1;
 /* The session's pending op of this family is its owner's to end first, and only by a newer op that
  * passed its checks (generation, owner, value): process() decides (PICK overtaken; a LINE ended STALE by a valid
  * PREVIEW, CANCEL or LINE, a COMMIT or BEGIN behind it BUSY; ENC superseded). A pending ref no slot holds can never
  * be settled otherwise: ABORTED (a defect). */
 CTL_BUS();pend=ub_bus_call_pending(c);
 if(pend.seq){
  struct txn *s[4]={&bd.cand.txn,&bd.line_q.txn,&bd.commit_txn,&bd.enc_q.txn};int held=0;
  for(unsigned i=0;i<4u;i++)if(s[i]->ref.seq==pend.seq&&s[i]->ref.session==pend.session&&s[i]->ref.gen==pend.gen)held=1;
  if(!held){ub_log_line("life","bdplay.sock: session %u's op %u pending without its owner: aborted",pend.session,pend.seq);sv_settle(&pend,UB_BUS_O_ABORTED,UB_STALE,0,0);}
 }
 rc=process(&r,&slot);
 sv_publish_dirty();
 CTL_BUS();
 if(slot){
  const struct ub_bus_op *o=ub_bus_call_op(c);
  if(ub_bus_defer(c,o->defer_max_ms,&slot->ref)==1)   /* cannot happen: the family's pending op was ended first */
   ub_log_line("life","bdplay.sock: op 0x%04x of session %u admitted while its family was pending (its receipt is lost)",(unsigned)op,r.session);
  return;
 }
 if(rc==UB_OK&&op==UB_SUB_EDIT_BEGIN){   /* the value admitted with the edit, which its owner starts from */
  uint8_t v[4];ub_bus_put32(v,(uint32_t)begin_value());(void)ub_bus_done(c,rc,v,sizeof v);
 }else if(rc==UB_OK||rc==UB_LIMIT)(void)ub_bus_done(c,rc,0,0);
 else if(rc==UB_BUSY)(void)ub_bus_busy(c,op==UB_SUB_EDIT_COMMIT?UB_SUB_LINE_BUSY_RETRY_MS:100u);
 else (void)ub_bus_refuse(c,rc);
}
/* the server's events, at most UB_SV_EVENTS_PER_TURN per call; the number taken */
static unsigned sv_drain(void){
 struct ub_bus_server_event ev;unsigned n=0;
 if(!sv_ep.open)return 0;
 for(;;){
  CTL_BUS();
  if(n>=UB_SV_EVENTS_PER_TURN||!ub_bus_server_next(&sv_ep.s,&ev))break;
  n++;
  if(ev.kind==UB_BUS_SEV_REQUEST){
   uint16_t len=0;const uint8_t *b;const struct ub_bus_op *o;
   CTL_BUS();o=ub_bus_call_op(ev.call);CTL_BUS();b=ub_bus_call_body(ev.call,&len);
   if(!ctl_rule_for(o->op)){   /* an op without an admission rule is never dispatched */
    CTL_BUS();(void)(o->kind==UB_BUS_K_QUERY?ub_bus_answer(ev.call,UB_BAD_PATH,0,0,0):ub_bus_refuse(ev.call,UB_BAD_PATH));
   }else if(o->kind==UB_BUS_K_QUERY)sv_query(ev.call,o->op,b,len);
   else sv_mutation(ev.call,o->op,b,len);
  }else if(ev.kind==UB_BUS_SEV_SESSION)sv_session(ev.session,ev.end);
 }
 return n;
}

/* ---- the life record and the hooks' posts, on this thread ---------------------- */
/* A preview of D does not cross a playback. */
static void sync_preview_end(void){
 if(bd.brightness.param==UB_LIVE_SYNC&&bd.brightness.phase==UB_SUB_PHASE_PREVIEW)(void)brightness_cancel(1);
}
/* the playback this controller served is no longer current (SessionEnd, a Close, a newer Open): its
 * candidate (its receipt ABORTED on the bus), its committed file, its engine
 * and binding, a live preview. Whether or not the controller ever saw ENDING. The loaded byte is
 * stock's from here. */
static void ctl_settle(void){
 bd.gen_done=1;   /* the playback's facts were recorded when they were accepted (fact_*), under their own disc */
 /* What the playback's end leaves unfinished ends ABORTED, what took effect with its real
  * outcome; a COMMIT's save goes on (its receipt with the save's answer) */
 line_end(UB_BUS_O_ABORTED,0);
 enc_supersede(UB_BUS_O_ABORTED);
 sync_preview_end();
 cand_drop();bd.committed_path[0]=0;subtitle_set(UB_SUBTITLE_NORMAL);   /* the panel sees no file */
 own_stop("playback end");
 if(bd.brightness.phase==UB_SUB_PHASE_PREVIEW){bds.text_level=bd.brightness.base_desired;brightness_edit_end();}
 remembered_notice_end();
 if(++bd.state.epoch==0)bd.state.epoch=1;   /* the menu's requests for that playback are stale */
 bd.status_dirty=1;
}
/* A new playback is this controller's (its natural Open's job, or ACTIVE without one): nothing of the last one
 * comes back; its play_dat and the player's whole record decide, not the last session's kept fields. */
static void ctl_adopt(uint32_t gen){
 bd.gen=gen;bd.gen_done=0;
 sm_disc(gen,0);   /* its disc only from its own Open's hint (open_inputs) */
 initialize();
 cand_drop();bd.committed_path[0]=0;bd.cur_committed=0;bd.fw_allowed=0;
 bd.settings.mask=0;bd.settings.gen++;
 if(++bd.state.epoch==0)bd.state.epoch=1;
 bd.status_dirty=1;
}
/* The natural Open's job, claimed once (the candidate model above):
 * first the start-up hint of this generation is asked (its claim: Open evidence for engage's Initial On) and
 * waited for at most UB_HINT_WAIT_MS from the claim, inside the job's own deadline, without blocking this thread
 * (CP_HINT, hint_open_step on every pass). Then the decision's inputs (open_decide): a choice made in this process
 * wins over the disc memory, which wins over the player's own sub.srt (the only path its autostart opens). The
 * file is probed on the io thread; the decision is start_engine's (ub_life_decide_open at the start), or "no
 * engine" in cand_end (C3). A decision refused (the hook gave up, SessionEnd, a newer Open) leaves nothing
 * started. */
#define UB_HINT_WAIT_MS 1500u   /* the natural Open waits this long after its claim for the start-up hint */
static int open_decide(const struct ub_bdplay_hint *h);
/* The claim binds the job's scope: the job's generation and the hook's own deadline, no disc yet; the
 * hint wait is its child (UB_HINT_WAIT_MS from the claim, inside the job's deadline). The candidate's own deadline after
 * the decision is the claim + UB_LOAD_DEADLINE_MS. */
static void ctl_open(const struct ub_open_job *job,int claim_ok,uint32_t claim){
 zero(&bd.cand,sizeof bd.cand);
 bd.cand.origin=CAND_NATURAL;
 bd.cand.scope.gen=bd.cand.scope.job=job->gen;bd.cand.scope.epoch=bd.state.epoch;bd.cand.scope.due=job->deadline_ms;bd.cand.scope.timed=1;
 if(claim_ok&&(int32_t)(job->deadline_ms-UB_OPEN_WAIT_MS-claim)>0)claim=job->deadline_ms-UB_OPEN_WAIT_MS;   /* never before
                                                         * the Open's own post (its deadline: the post + UB_OPEN_WAIT_MS) */
 bd.cand.claim_ok=claim_ok;bd.cand.claim=claim;bd.cand.t0=log_ms();   /* sampled before this pass's cleanup; no clock: no
                                                                  * claim time (the job's due stays after the decision) */
 ctl_child(&bd.cand.scope,UB_HINT_WAIT_MS,&bd.cand.hint);
 copy(bd.cand.path,job->path,sizeof bd.cand.path);   /* the player's file, until the decision */
 bd.cand.phase=CP_HINT;
 hint_ask(job->gen,UB_BDPLAY_HINT_F_OPEN);
 hint_open_step();
}
/* every pass while the natural Open waits for its hint: dropped once its job is not CLAIMED or past the hook's
 * deadline (the hook gave up, a newer Open, SessionEnd); decided with the hint once it is there, without it once an
 * answer said "no hint" for this generation or the wait (the job's child) is over */
static void hint_open_step(void){
 int have;
 if(bd.cand.phase!=CP_HINT)return;
 if(ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME)){cand_drop();return;}
 if(ctl_scope_late(&bd.cand.hint)){(void)open_decide(0);return;}   /* the wait is over: the job's fallback, without the hint */
 have=hint_for(bd.cand.scope.job);
 if(!have&&!hint_none_for(bd.cand.scope.job))return;
 (void)open_decide(have?&bd.hint.h:0);
}
/* the Open's inputs from its hint, or without one (no autoload, play_dat untouched, the intent from play_dat
 * b5 as stock left it, no disc memory for this generation: nothing it does is learned per disc). With the hint,
 * play_dat gets the disc's start bytes (one non-blocking try: stock's post-Open read takes them; visibility does
 * not depend on them) and the intent is start_on. */
static void open_inputs(const struct ub_bdplay_hint *h){
 zero(bd.hint_autoload,sizeof bd.hint_autoload);
 bd.sync_memory.active=0;bd.sync_memory.path[0]=0;bd.sync_memory.ms=0;
 sm_disc(bd.cand.scope.job,h&&(h->disc_flags&UB_HINT_D_MEMORY)?h->disc_id:0);   /* no hint, no disc for this playback */
 if(!h){
  int32_t a[5];uint32_t on;
  CTL_SLOW(3);
  if(!ub_playdat_attrs(a,&on)){atomic_write(&bd.preferred_enabled,on);atomic_write(&bd.display_known,1);}
  ub_log_line("life","gen %u: Open decided without the start-up hint (link %s)",bd.cand.scope.job,link_name(bd.link_state));
  return;
 }
 bd.sync_memory.active=(h->disc_flags&UB_HINT_D_MEMORY)!=0;
 if((h->disc_flags&UB_HINT_D_AUTOLOAD)&&ub_sub_path_ok(h->autoload,sizeof h->autoload)&&valid_path(h->autoload)&&!hidden_file(h->autoload)&&
    (text_name(h->autoload)||ub_engines.sup_name(h->autoload))){
  copy(bd.hint_autoload,h->autoload,sizeof bd.hint_autoload);
  copy(bd.sync_memory.path,h->autoload,sizeof bd.sync_memory.path);bd.sync_memory.ms=ub_sync_norm(h->sync_ms);bd.sync_memory.active=1;
 }
 bd.cand.start.valid=1;bd.cand.start.on=h->start_on;bd.cand.start.position=(int8_t)h->start_position;bd.cand.start.size=(uint8_t)h->start_size;
 bd.cand.start.sync=(int8_t)h->start_sync;bd.cand.start.code=(uint8_t)h->start_code;
 if(h->start_on>=0){atomic_write(&bd.preferred_enabled,h->start_on!=0);atomic_write(&bd.display_known,1);}
 else{int32_t a[5];uint32_t on;CTL_SLOW(3);if(!ub_playdat_attrs(a,&on)){atomic_write(&bd.preferred_enabled,on);atomic_write(&bd.display_known,1);}}
}
/* The natural Open's start bytes, right before its decision (start_engine, cand_end's C3) and only while its job
 * is still claimed and in time: an Open given up or replaced before it was decided never leaves its bytes in play_dat
 * (a later Open decided without a hint reads b5 as stock left it). With style (a file opens) b0 and b2 get the file's
 * pair, which stock's post-Open read hands to TEXT, and the player's pair is kept for when the file is not shown;
 * without, the player's own stay (an earlier file's pair still there is put back first). One non-blocking try; never
 * under life_lock. */
static void open_start_write(int style){
 int rc,back;unsigned char was[2];
 if(!bd.cand.start.valid)return;
 bd.cand.start.valid=0;
 if(ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME))return;
 back=bd.pair.valid&&bd.pair.held;   /* a playback before this one left its file's pair (pair_step did not put it back yet) */
 CTL_SLOW(3);rc=ub_playdat_start(style||back,style?bd.cand.start.position:bd.pair.ppos,style?bd.cand.start.size:bd.pair.psize,
                                  bd.cand.start.sync,bd.cand.start.code,bd.cand.start.on,was);
 if(rc){ub_log_line("life","gen %u: play_dat start bytes not written (%s); the player's values stay",bd.cand.scope.job,rc==-2?"busy":"unreadable");return;}
 if(!style){bd.pair.valid=0;return;}
 if(!back){bd.pair.ppos=(int8_t)was[0];bd.pair.psize=was[1];}
 bd.pair.hpos=bd.cand.start.position;bd.pair.hsize=bd.cand.start.size;
 bd.pair.valid=1;bd.pair.gen=bd.cand.scope.job;bd.pair.held=1;bd.pair.ready=0;bd.pair.at=log_ms();
}
#define UB_PAIR_READ_MS 2000u   /* no post-Open record by then: stock read play_dat long before (it reads it at once) */
/* Every tick: play_dat's pair follows what is on screen. The viewer's On (the popup's External row, the menu's On, a
 * SELECT) writes the file's pair, TEXT's height and size now (Helper's settings record: the start's, a Configurator
 * height), and keeps the pair it replaces as the player's (a step made while Off included); the viewer's Off and the
 * playback's end put the player's back, so the next disc, with a file or without, finds the player's own. A busy
 * lock is tried again on a later tick; not while an Open waits for its hint (its start write puts the pair back). */
static void pair_step(void){
 int want,rc;int8_t pos;uint8_t size;unsigned char was[2];
 if(!bd.pair.valid||open_waits_hint())return;
 want=bd.pair.gen==bd.gen&&!bd.gen_done&&display_intent();
 if(want==(int)bd.pair.held)return;
 if(!want&&bd.pair.gen==bd.gen&&!bd.gen_done&&!bd.pair.ready&&log_ms()-bd.pair.at<UB_PAIR_READ_MS)return;   /* the file's pair
                                                         * goes to TEXT first (a start with the viewer's Off) */
 pos=bd.pair.ppos;size=bd.pair.psize;
 if(want){
  if(bd.settings.mask>>UB_ATTR_POSITION&1u)bd.pair.hpos=(int8_t)-bd.settings.rec[UB_ATTR_POSITION];
  if(bd.settings.mask>>UB_ATTR_SIZE&1u&&bd.settings.rec[UB_ATTR_SIZE]>=0&&bd.settings.rec[UB_ATTR_SIZE]<=2)bd.pair.hsize=(uint8_t)bd.settings.rec[UB_ATTR_SIZE];
  pos=bd.pair.hpos;size=bd.pair.hsize;
 }
 CTL_SLOW(3);rc=ub_playdat_pair(pos,size,was);
 if(rc==-2)return;   /* held by stock this instant: a later tick */
 if(rc){bd.pair.valid=0;ub_log_line("life","gen %u: play_dat position and size not written (unreadable)",bd.pair.gen);return;}
 if(want){bd.pair.ppos=(int8_t)was[0];bd.pair.psize=was[1];}
 bd.pair.held=(uint32_t)want;
 ub_log_line("life","gen %u: play_dat position %d size %u, %s",bd.pair.gen,(int)pos,(unsigned)size,want?"the file's":"the player's own");
 if(!want&&(bd.pair.gen!=bd.gen||bd.gen_done))bd.pair.valid=0;
}
/* The inputs decided, with the hint or without it, and the first probe (checked on the job: not CLAIMED or past the
 * hook's deadline, the candidate is dropped now). The hint only while its wait is in time. The disc is bound into the
 * job's scope here, after the inputs: the hint's disc with a memory, else none. */
static int open_decide(const struct ub_bdplay_hint *h){
 char path[UB_SOURCE_BYTES];int remembered,v=ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME);const char *chosen;unsigned kind;
 if(v){cand_drop();return v;}
 if(h&&ctl_scope_late(&bd.cand.hint))h=0;   /* a hint taken after its wait is late */
 copy(path,bd.cand.path,sizeof path);
 bd.cand.phase=CP_NONE;bd.cand.path[0]=0;
 open_inputs(h);
 copy(bd.cand.scope.disc,bd.sm.disc[0]&&bd.sm.disc_gen==bd.cand.scope.job?bd.sm.disc:"",sizeof bd.cand.scope.disc);
 chosen=bd.explicit_selection && valid_path(bd.chosen_path)?bd.chosen_path:path;
 remembered=!bd.explicit_selection && bd.hint_autoload[0] && equal(path,UB_DEFAULT_SRT);
 if(remembered)chosen=bd.hint_autoload;
 kind=bd.explicit_selection?UB_SUB_KIND_CHOSEN:remembered?UB_SUB_KIND_REMEMBERED:UB_SUB_KIND_DEFAULT;
 bd.cand.kind=kind;
 bd.cand.remembered=remembered;
 /* open_inputs read play_dat (blocking): the job decided again at once before the first probe */
 if((v=ctl_check(&bd.cand.scope,CTL_N_LIVE|CTL_N_TIME))){cand_drop();return v;}
 if(cand_probe(chosen))cand_end(UB_SUBTITLE_WHY_UNREADABLE);   /* refused before any probe: the same C3 route */
 return CTL_GO;
}
/* The controller's view of the life record, first on every wake: it settles every generation that ended or was
 * replaced, claims the natural Open's job once and decides it, and adopts a playback ACTIVE without one (the
 * hook gave up). Each ub_life_* call takes and releases life_lock inside; no lock is held across a step. */
static void ctl_life(void){
 for(;;){
  struct ub_life_view v;struct ub_open_job job;int live,now_ok;uint32_t ending=ub_life_ending();   /* first: the view is as new */
  uint64_t now=0;now_ok=!ctl_clock(&now);   /* a claim's time, before any cleanup below blocks */
  ub_life_view(&v);
  if(ending&&ending!=bd.end_no){   /* 5.4: a new ending: the facts held now go as NOW stages, its hook waits */
   if(bd.gen&&!bd.gen_done&&v.ended_gen==bd.gen)ctl_settle();   /* its playback's last viewer action first */
   bd.end_no=ending;bd.end_pending=1;
   if(bd.sm.pend||bd.sm.prev.pend)bd.sm.urgent=1;
   if(!facts_admitted())ub_log_line("life","ending %u (gen %u): facts for engage pending (link engage %s)",ending,v.ended_gen,link_name(bd.link_state));
  }
  live=v.state==UB_LIFE_OPENING||v.state==UB_LIFE_ACTIVE;
  if(bd.gen&&!bd.gen_done&&(!live||v.gen!=bd.gen))ctl_settle();
  if(ub_life_take_open(&job)){
   if(bd.gen&&!bd.gen_done)ctl_settle();   /* a newer Open replaced the playback between the view and the claim */
   ctl_adopt(job.gen);ctl_open(&job,now_ok,(uint32_t)now);
   continue;                               /* the decision took time: look again */
  }
  if(v.state==UB_LIFE_OPENING&&v.open_phase==UB_OPEN_POSTED&&v.open_gen==v.gen&&v.gen!=bd.gen)continue;   /* it moved
                                                    * between the view and the claim (the hook gave up, a newer Open) */
  if(live&&v.gen!=bd.gen&&v.state==UB_LIFE_ACTIVE)ctl_adopt(v.gen);
  return;
 }
}
/* ESL_Set_DisplayMode's record (0 = on), accepted with its playback's scope s: the viewer's toggle sets the one
 * display intent (the fact for the scope's disc); a firmware switch moves the engine's display within the intent, and
 * sets the intent only while it is not known yet for the playback (today's rule), never a fact. */
static void display_switch(const struct ctl_scope *s,uint32_t mode,int viewer){
 if(viewer||!atomic_read(&bd.display_known)){
  atomic_write(&bd.preferred_enabled,mode==0);atomic_write(&bd.display_known,1);
  if(viewer)fact_display(s,mode==0);
 }
 /* O2: the firmware's switch is fw_allowed; the viewer's toggle allows. The engine follows
  * every switch; a firmware On only within the intent (the firmware turns On from b5, which the intent wrote;
  * never over the viewer's Off) */
 bd.fw_allowed=viewer?1u:mode==0;
 display_apply();
}
/* ESL_Set_Attr's record into Helper's kept settings and to TEXT. D is not a field of the record: a whole record
 * (selector 0, play_dat b3 at Open) and a sync record (4) are kept with field 4 at 0. Where no Synchronization
 * window edits D, the player's own row is how D is edited: D := 1000 * s', committed like the window's OK, its fact
 * recorded now for the disc of the post's scope s (0: no row edit, the controller's own Position record). */
static int attr_apply(const struct ctl_scope *s,const int32_t *attrs) {
 int32_t rec[5];const int32_t *pass=attrs;const struct sub_engine *e=eng_now();
 if(attrs && (attrs[0]==UB_ATTR_WHOLE || attrs[0]==UB_ATTR_SYNC)){
  memcpy(rec,attrs,sizeof rec);
  if(s && attrs[0]==UB_ATTR_SYNC && ub_attr_valid(attrs) && !atomic_read(&bd.sync_window)){SWITCH_SEAM(9);sync_row_edit(s,attrs[UB_ATTR_SYNC]);}
  rec[UB_ATTR_SYNC]=0;pass=rec;
  if(s&&attrs[0]==UB_ATTR_WHOLE&&bd.pair.gen==bd.gen)bd.pair.ready=1;   /* stock's post-Open read took play_dat's pair */
 }
 if(ub_attr_valid(pass)){
  settings_merge_locked(pass);
  if(e&&e->set_attrs)e->set_attrs(pass);   /* size and position restyle TEXT; PGS keeps none */
 }
 return e?0:3;
}
/* The hooks' posts in their order: a record of the playback this controller serves is
 * applied, accepted with that playback's scope (its disc: the facts it makes are recorded now, for that disc); one of
 * another playback (ended, or replaced by a newer Open) is dropped. A record of a newer playback than the one served
 * is looked at again once the life record was (its Open's job first). Generation 0 (no playback adopted yet): the
 * settings record before an Open, no disc. */
static void hook_drain(void){
 struct ub_hook_post p[UB_HOOK_SLOTS];unsigned n=ub_hooks_take(p),i;
 for(i=0;i<n;i++){
  struct ctl_scope s;
  if((int32_t)(p[i].play_gen-bd.gen)>0)ctl_life();
  if(p[i].play_gen!=bd.gen||(bd.gen&&(bd.gen_done||!ctl_live())))continue;   /* another playback, or this one ended */
  ctl_scope_here(&s);
  if(p[i].kind==UB_POST_ATTR)(void)attr_apply(&s,p[i].rec);
  else display_switch(&s,(uint32_t)p[i].rec[0],p[i].kind==UB_POST_VIEWER);
 }
}
/* the hooks' answer, after a step of this thread */
static void present_publish(void){atomic_write(&bd.engine_present,eng_now()!=0);}
/* One pass over what the other threads posted and the bus brought: the life record, engage.sock's events (its
 * answers before the Open that waits for them), bdplay.sock's requests (on the playback the record says is current),
 * the hint's step, then the hooks' records. */
static void ctl_pass(void){ctl_life();(void)link_drain();style_step();(void)sv_drain();hint_send();hint_open_step();hook_drain();prod_send();present_publish();}

#define UB_FIRST_LIST_WAIT_MS 3000u   /* the first listing waits this long for a start-up hint (its start folder); not
                                     * UB_HINT_WAIT_MS, which bounds a natural Open's wait */
/* The start-up (once): the hint's brightness, the first listing in the hint's folder once a hint is there or after
 * UB_FIRST_LIST_WAIT_MS. Never a wait on this thread: the life record is served meanwhile. 1 when the first
 * listing ran on this pass. */
static int ctl_startup(void){
 uint64_t now=0;
 if(bd.first_done)return 0;
 (void)ub_payload_now_ms(&now);
 if(!bd.started_ms)bd.started_ms=now?now:1;
 if(!bd.hint.held&&now-bd.started_ms<UB_FIRST_LIST_WAIT_MS)return 0;
 if(bd.brightness.seed_pending)(void)text_level_restore();
 bd.listed_without_hint=!bd.hint.held;
 worker_first_listing();
 bd.first_done=1;
 return 1;
}
/* The controller's sleep: the eventfd read to zero, then whatever was posted is looked at (the
 * wake rule); a post after the read leaves the generation changed, so the next sleep returns at once. */
#ifdef UB_HOST_TEST
static pthread_mutex_t test_ctl_mu=PTHREAD_MUTEX_INITIALIZER;   /* the tests' controller (below) */
static volatile uint32_t test_ctl_threaded,test_ctl_stop;
static void (*ub_test_ctl_slept)(int started,int timeout_ms);   /* tests: the controller's thread goes to sleep */
static void (*ub_test_ctl_timeout)(int timeout_ms);   /* tests: the timeout its poll() takes, every deadline folded in */
#endif
/* The waiting records' nearest due into the loop's timeout: each record by the phase that waits for its
 * due, never by a ticket (an engage ticket can stay open after its due; that due would make poll() return at once forever):
 * the candidate while PROBING or LOADING, its hint wait while CP_HINT, its lookup while CP_ENC (a child: never after the
 * candidate's own), a line question, an encoding choice, a COMMIT of D or GREEN while its edit is in COMMIT. Each is
 * settled on the turn its due passes (its tick runs on every turn), so an expired due is slept on at most once. No
 * clock: they are late at their next check, the caller's timeout stays. */
static void ctl_dues(int *timeout_ms){
 uint32_t due[4];unsigned n=0,i;uint64_t now;
 if(bd.cand.phase==CP_HINT)due[n++]=bd.cand.hint.due;
 else if(bd.cand.phase==CP_ENC)due[n++]=bd.cand.enc.due;
 else if(bd.cand.phase==CP_PROBING||bd.cand.phase==CP_LOADING)due[n++]=bd.cand.scope.due;
 if(bd.line_q.seq)due[n++]=bd.line_q.scope.due;
 if(bd.enc_q.txn.id)due[n++]=bd.enc_q.scope.due;
 if(bd.brightness.phase==UB_SUB_PHASE_COMMIT)due[n++]=bd.brightness.param==UB_LIVE_SYNC?bd.sm.commit.scope.due:bd.green.scope.due;
 if(!n||ctl_clock(&now))return;
 for(i=0;i<n;i++){int32_t left=(int32_t)(due[i]-(uint32_t)now);if(left<*timeout_ms)*timeout_ms=left>0?left:0;}
}
/* The one poll(): the controller's eventfd, engage.sock's descriptor and bdplay.sock's; the
 * timeout is the nearest of the caller's (the engines' outcomes and a line answer are looked at every 20 ms while
 * one is awaited, else every 200 ms: a safety net), both endpoints' deadlines and the waiting records' dues. No
 * lock is held. After it: the eventfd read to zero first, then each endpoint's readiness handed to it (dispatch,
 * POLLHUP/POLLERR/POLLNVAL included: the bus decides) and its tick when due; these only arm work that link_drain
 * and sv_drain take. */
static void ctl_sleep(uint32_t *seen,int timeout_ms){
 int fd=ub_precision_wake_fd(&bds.wake);struct pollfd p[2+UB_BUS_WATCH_MAX];struct ub_bus_watch w,sw[UB_BUS_WATCH_MAX];
 unsigned n=0,si=0,sn=0,k;int li=-1;uint64_t now=0,dl;
#ifdef UB_HOST_TEST
 if(ub_test_ctl_slept)ub_test_ctl_slept((int)bd.first_done,timeout_ms);
#endif
 if(fd>=0)p[n++]=(struct pollfd){fd,POLLIN,0};
 if(link_ep.open){
  CTL_BUS();
  if(ub_bus_client_watch(&link_ep.c,&w,1)){li=(int)n;p[n++]=(struct pollfd){w.fd,w.events,0};}
  CTL_BUS();
  dl=ub_bus_client_deadline(&link_ep.c);
  if(!ub_payload_now_ms(&now)&&dl!=UINT64_MAX){uint64_t left=dl>now?dl-now:0;if(left<(uint64_t)timeout_ms)timeout_ms=(int)left;}
 }
 if(sv_ep.open){
  CTL_BUS();sn=ub_bus_server_watch(&sv_ep.s,sw,UB_BUS_WATCH_MAX);si=n;
  for(k=0;k<sn;k++)p[n++]=(struct pollfd){sw[k].fd,sw[k].events,0};
  CTL_BUS();dl=ub_bus_server_deadline(&sv_ep.s);
  if(!ub_payload_now_ms(&now)&&dl!=UINT64_MAX){uint64_t left=dl>now?dl-now:0;if(left<(uint64_t)timeout_ms)timeout_ms=(int)left;}
 }
 ctl_dues(&timeout_ms);
 if(ub_precision_wake_generation(&bds.wake)!=*seen)timeout_ms=0;   /* a post since the last turn: look at once */
#ifdef UB_HOST_TEST
 if(ub_test_ctl_timeout)ub_test_ctl_timeout(timeout_ms);
#endif
 if(n)(void)poll(p,n,timeout_ms);
 else usleep((unsigned)timeout_ms*1000u);
 if(fd>=0&&(p[0].revents&(POLLNVAL|POLLERR))&&!bd.loop_fault){   /* 5.2: fatal for the loop (the hooks see their deadlines) */
  bd.loop_fault=1;ub_log_line("life","controller: its eventfd failed (revents 0x%x); the controller stops",(unsigned)p[0].revents);
 }
 ub_precision_wake_drain(&bds.wake);
 *seen=ub_precision_wake_generation(&bds.wake);
 if(link_ep.open){
  if(li>=0&&p[li].revents){CTL_BUS();ub_bus_client_dispatch(&link_ep.c,p[li].fd,p[li].revents);}
  CTL_BUS();
  dl=ub_bus_client_deadline(&link_ep.c);
  if(!ub_payload_now_ms(&now)&&dl<=now){CTL_BUS();ub_bus_client_tick(&link_ep.c);}
 }
 if(sv_ep.open){
  for(k=0;k<sn;k++)if(p[si+k].revents){CTL_BUS();ub_bus_server_dispatch(&sv_ep.s,p[si+k].fd,p[si+k].revents);}
  CTL_BUS();dl=ub_bus_server_deadline(&sv_ep.s);
  if(!ub_payload_now_ms(&now)&&dl<=now){CTL_BUS();ub_bus_server_tick(&sv_ep.s);}
 }
}
/* What the io thread finished: taken after the life record, the hook posts and the
 * pass's request, so a newer request supersedes a result first and an ended playback's result is dropped. */
static void ctl_results(void){probe_results();listing_results();}
/* One turn of the controller after its sleep (the tests run it through ub_test_ctl_turn). */
static struct { uint32_t tick,alive_gen;uint64_t env_at,alive_at; } turn;
/* The heartbeat: one "life: alive" line every UB_CTL_ALIVE_MS while a playback is OPENING
 * or ACTIVE and the controller has adopted it (its generation is bd.gen: the engine and the display named are that
 * playback's), the first one period after the controller saw it live; a new generation starts a new period. The
 * fields are the controller's own state, one copy of the life record (ub_life_view releases life_lock before the
 * line), the engage.sock link and this process's lost log lines (line.c). The commits pending join the line with
 * their owner. */
#define UB_CTL_ALIVE_MS 60000u
#ifdef UB_HOST_TEST
static uint64_t (*ub_test_ctl_now)(void);   /* tests: the heartbeat's clock */
#endif
static uint64_t alive_now(void){
 uint64_t now=0;
#ifdef UB_HOST_TEST
 if(ub_test_ctl_now)return ub_test_ctl_now();
#endif
 (void)ub_payload_now_ms(&now);
 return now?now:1;
}
static void alive_tick(void){
 struct ub_life_view v;struct ub_engine_now n;const struct sub_engine *e;uint64_t now;
 ub_life_view(&v);
 if((v.state!=UB_LIFE_OPENING&&v.state!=UB_LIFE_ACTIVE)||v.gen!=bd.gen){turn.alive_at=0;return;}
 now=alive_now();
 if(!turn.alive_at||turn.alive_gen!=v.gen){turn.alive_at=now;turn.alive_gen=v.gen;return;}
 if(now-turn.alive_at<UB_CTL_ALIVE_MS)return;
 turn.alive_at=now;
 e=eng_now();zero(&n,sizeof n);
 if(e)e->now(&n);
 ub_log_line("life","alive gen %u %s, engine %s %s, present %s, link engage %s, log lost %u",v.gen,v.state==UB_LIFE_OPENING?"OPENING":"ACTIVE",
             e?e->name:"none",content_name(n.content),own_display_on()?"shown":"hidden",link_name(bd.link_state),ub_log_lost());
}
static void ctl_turn(void){
 unsigned long old_signature;
 ctl_pass();
 if(ctl_startup())bd.status_dirty=1;
 /* Only the menu's listings wait for the start-up listing to be posted (sv_query answers them BUSY until then);
  * the io results, the candidate, the engines' failures and every record that waits for a due (a GREEN COMMIT, an
  * encoding choice: mutations, admitted before it too) are looked at on every pass (a natural Open before the
  * hint is probed, started and decided at once; each due settled on its turn). */
 if(bd.first_done&&bd.brightness.seed_pending){(void)text_level_restore();bd.status_dirty=1;}   /* the hint's brightness after
                                                         * the first listing */
 brightness_tick();
 ctl_results();
 cand_tick();             /* after the pass's requests: a newer selection first */
 encoding_tick();
 engine_failure_tick();   /* after the pass's requests */
 sync_tick();   /* play_dat b3 follows D also before the start-up listing */
 if(++turn.tick==5){
  turn.tick=0;old_signature=bd.state.active*2+bd.state.enabled;snapshot();
  if(old_signature!=bd.state.active*2+bd.state.enabled)bd.status_dirty=1;
 }
 room_publish();     /* TEXT's last room picture (its post woke this turn) */
#ifdef UB_HOST_TEST
 if(test_room_engine_on){test_room_engine_on=0;room_engine(&test_room_engine);}   /* a test's TEXT view, on this thread */
#endif
 sv_publish_dirty();
 prod_send();       /* the facts and the sync save to engage, then the link's drain below sends them */
 present_publish();
 alive_tick();
 sv_open();   /* not served yet (no bus directory): tried again, once a second */
 /* what this turn armed goes out; an event taken now is looked at before the next sleep */
 if(link_drain()+sv_drain())ub_precision_wake_signal(&bds.wake);
 /* TEXT's environment (the output's profile, the room's engine record) and Classic's saved height once a second
  * (text_mode.h ub_text_env_step; style_position) */
 {uint64_t now;
  if(bd.first_done&&ub_engines.text_env_on()&&!ub_payload_now_ms(&now)&&now-turn.env_at>=UB_ENGINES_TEXT_ENV_MS){
   struct ub_text_room_facts f;zero(&f,sizeof f);
   turn.env_at=now;ub_engines.text_env_step(&f);room_engine(&f);style_position();
  }}
}
void *ub_ctl_main(void *unused) {
 uint32_t woke;int first=1;(void)unused;
#ifdef UB_HOST_TEST
 atomic_write(&test_ctl_threaded,1);   /* this thread is the tests' controller: a post only wakes it */
 pthread_mutex_lock(&test_ctl_mu);
#endif
 ub_precision_wake_init(&bds.wake);woke=ub_precision_wake_generation(&bds.wake)-1u;   /* the first pass at once */
 initialize();
 link_open();   /* on this thread: the endpoints' one owner */
 sv_open();
#ifdef UB_HOST_TEST
 pthread_mutex_unlock(&test_ctl_mu);
 while(!atomic_read(&test_ctl_stop)&&!bd.loop_fault) {
#else
 while(!bd.loop_fault) {
#endif
  /* 20 ms while a line question is out: its answer becomes D at once, not a tick
   * later (a cue the old D starts meanwhile showed for ~93 ms on the player) */
  ctl_sleep(&woke,first?0:bd.line_q.seq||cand_loading()||!bd.first_done?20:200);first=0;
#ifdef UB_HOST_TEST
  pthread_mutex_lock(&test_ctl_mu);ctl_turn();pthread_mutex_unlock(&test_ctl_mu);
 }
 pthread_mutex_lock(&test_ctl_mu);
 if(link_ep.open){CTL_BUS();ub_bus_client_close(&link_ep.c);link_ep.open=0;}
 if(sv_ep.open){CTL_BUS();ub_bus_server_close(&sv_ep.s);sv_ep.open=0;}
 pthread_mutex_unlock(&test_ctl_mu);
#else
  ctl_turn();
 }
#endif
 return (void *)0;
}
/* Classic's height saved in the Subtitle Configurator (style_position, on this thread), applied as the player's
 * own Position record (selector 2: the settings record every switch hands over, and the running engine) */
static void ctl_look_position(int32_t neg_position){
 int32_t rec[5]={UB_ATTR_POSITION,0,neg_position,0,0};
 (void)attr_apply(0,rec);
}
#ifdef UB_HOST_TEST
/* The tests' controller (harness H). In the payload one thread runs this unit; a test has none
 * by default: "being the controller" is holding test_ctl_mu, and a post (ub_ctl_wake) runs the pass inline on
 * the posting thread when the controller is free, as the presenter steps inline in ub_pres_wait. A post while
 * another thread holds it is looked at by that thread before it leaves (ub_test_ctl_unlock), so none is lost.
 * A test that needs the controller on a thread of its own (a hook waiting for a decision a gated probe holds)
 * sets threaded and runs ub_test_ctl_thread. */

/* A post marks pending and runs the pass when the controller is free; when another thread holds it, that
 * thread runs it as it leaves (ub_test_ctl_unlock sees pending). The mark is set before the try, so a post that
 * lands while the holder is inside is never lost, whenever it took the lock. */
static volatile uint32_t test_ctl_pending;
static void test_ctl_pump(void){
 for(;;){
  atomic_write(&test_ctl_pending,1);
  if(pthread_mutex_trylock(&test_ctl_mu))return;   /* the holder runs it as it leaves */
  while(__atomic_exchange_n(&test_ctl_pending,0,__ATOMIC_ACQ_REL)){ctl_pass();ctl_results();}
  present_publish();
  pthread_mutex_unlock(&test_ctl_mu);
  if(!atomic_read(&test_ctl_pending))return;      /* a post while this thread let go: once more */
 }
}
void ub_test_ctl_lock(void){pthread_mutex_lock(&test_ctl_mu);}
void ub_test_ctl_unlock(void){
 present_publish();
 pthread_mutex_unlock(&test_ctl_mu);
 if(!atomic_read(&test_ctl_threaded)&&atomic_read(&test_ctl_pending))test_ctl_pump();
}
void ub_test_ctl_threaded(int on){atomic_write(&test_ctl_threaded,(uint32_t)on);}
/* one turn of the payload's loop, as the controller's thread runs it (without the sleep) */
void ub_test_ctl_turn(void){pthread_mutex_lock(&test_ctl_mu);ctl_turn();pthread_mutex_unlock(&test_ctl_mu);}
/* the tests' controller thread: the payload's sleep and pass, and the candidate's and failures' ticks */
void *ub_test_ctl_thread(void *unused){
 uint32_t woke=ub_precision_wake_generation(&bds.wake)-1u;(void)unused;
 while(!atomic_read(&test_ctl_stop)){
  ctl_sleep(&woke,20);
  pthread_mutex_lock(&test_ctl_mu);ctl_pass();ctl_results();cand_tick();engine_failure_tick();present_publish();pthread_mutex_unlock(&test_ctl_mu);
 }
 return 0;
}
void ub_test_ctl_thread_stop(pthread_t t){atomic_write(&test_ctl_stop,1);ub_precision_wake_signal(&bds.wake);pthread_join(t,0);atomic_write(&test_ctl_stop,0);}
#endif
/* An engine's post (engines.h bind_host): the controller's eventfd only; what it posted is read on the next turn */
static void ctl_post(void){ub_precision_wake_signal(&bds.wake);}
void ub_ctl_wake(void){
 ub_precision_wake_signal(&bds.wake);
#ifdef UB_HOST_TEST
 if(!atomic_read(&test_ctl_threaded))test_ctl_pump();
#endif
}
const struct sub_engine *ub_ctl_engine(void){return eng_now();}
/* the hooks' answer: an engine runs in a playback that is live (an ended one's engine waits for the controller's
 * settle, its callbacks get 3 as with stock after Close) */
int ub_ctl_engine_present(void){return atomic_read(&bd.engine_present)!=0&&ub_life_live();}
int ub_ctl_subtitle_live(void){return subtitle_live();}
#ifdef UB_HOST_TEST
/* Every test starts from the controller's initial state: both contexts assigned whole,
 * the switch seam cleared, the tests' controller free; then the one-time setup (ub_test_reset in lifecycle.c
 * resets every unit, this one last) */
void ub_ctl_test_reset(void) UB_BD_LOCAL;
void ub_ctl_test_reset(void){
 if(bds.wake.fd>=0)close(bds.wake.fd);
 if(link_ep.open){ub_bus_client_close(&link_ep.c);link_ep.open=0;}   /* a test that ran the loop closed it already */
 if(sv_ep.open){ub_bus_server_close(&sv_ep.s);}
 zero(&sv_ep,sizeof sv_ep);
 test_hint_on=0;ub_test_bus_seam=0;test_link_wanted=0;test_sv_wanted=0;zero(&test_prod,sizeof test_prod);
 bd=(struct ub_bdplay_ctx){0};bds=(struct ub_bdplay_start)UB_BDPLAY_START_INIT;turn.tick=0;turn.env_at=0;turn.alive_at=0;turn.alive_gen=0;
 ub_test_switch_seam=0;ub_test_slow_seam=0;ub_test_slow_seq=0;ub_test_fresh_soft=0;ub_test_fresh_fails=0;ub_test_ctl_slept=0;ub_test_ctl_timeout=0;ub_test_ctl_clock=0;ub_test_ctl_now=0;ub_test_display_facts=0;test_ctl_mu=(pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;test_ctl_threaded=test_ctl_stop=test_ctl_pending=0;
 ub_precision_wake_init(&bds.wake);
 initialize();
}
/* Tests without an engage: every hint the controller asks is answered at once with h (its life_gen the
 * request's), as engage would; and, as a READY link would, a refresh for the generation now. h 0: none (asks
 * end "no hint" at once: no endpoint). */
void ub_test_hint(const struct ub_bdplay_hint *h){
 ub_test_ctl_lock();
 test_hint_on=h!=0;if(h)test_hint=*h;
 if(h){bd.hint.none=0;hint_ask(bd.gen,0);}
 ub_test_ctl_unlock();
}
/* a test without an engage: the producer's sends recorded (test_prod), its stages admitted at the next pass */
void ub_test_prod(int on){ub_test_ctl_lock();zero(&test_prod,sizeof test_prod);test_prod.on=on;ub_test_ctl_unlock();}
/* the test's answer to a recorded op (a COMMIT's DONE, TERMINAL, REFUSED or LOST), as engage's would come */
void ub_test_prod_answer(uint32_t ticket,uint8_t state,uint8_t outcome,int32_t result,int32_t detail,int32_t value,const void *body,uint16_t len){
 struct ub_bus_outcome o;
 zero(&o,sizeof o);o.ticket=ticket;o.state=state;o.outcome=outcome;o.result=result;o.detail=detail;o.value=value;o.body=body;o.body_len=len;
 ub_test_ctl_lock();prod_outcome(&o);ub_test_ctl_unlock();
}
/* a test with an engage server: the controller's loop (ub_ctl_main) opens its engage.sock client */
void ub_test_link(int on){test_link_wanted=on;}
/* a test with a dispsrv side: the controller's loop serves bdplay.sock */
void ub_test_srv(int on){test_sv_wanted=on;}
/* a session's end as the server reports it (DETACHED, or GONE when gone): its live edit goes back */
void ub_test_session_end(uint32_t session,int gone){ub_test_ctl_lock();sv_session(session,gone?UB_BUS_END_GONE:UB_BUS_END_DETACHED);ub_test_ctl_unlock();}
/* The owner check's positive control: a bus call on the controller's client from the calling thread (the owner check fires
 * there; fd -1 changes nothing) */
void ub_test_ctl_bus_poke(void){if(link_ep.open)ub_bus_client_dispatch(&link_ep.c,-1,0);}
/* a request processed, then whatever it woke handled (the io results on the next pass, as in the payload) */
int ub_test_process(const struct ub_sub_req *r,struct ub_sub_state *out) {
 int rc;ub_test_ctl_lock();rc=process(r,0);ub_test_ctl_unlock();
 ub_test_ctl_lock();snapshot();*out=bd.state;ub_test_ctl_unlock();return rc;
}
int ub_test_valid_path(const char *path){return valid_path(path);}
void ub_test_refresh(struct ub_sub_state *out){ub_test_ctl_lock();snapshot();*out=bd.state;ub_test_ctl_unlock();}
/* the controller's per-pass parts after its request (failures, D) */
void ub_test_tick(void){ub_test_ctl_lock();ctl_pass();ctl_results();cand_tick();encoding_tick();engine_failure_tick();sync_tick();ub_test_ctl_unlock();}
/* one pass in the controller's order: the posts, its request, then failures and D */
int ub_test_dispatch(const struct ub_sub_req *r,struct ub_sub_state *out){
 int rc=-1;ub_test_ctl_lock();
 ctl_pass();
 if(r)rc=process(r,0);
 ctl_results();
 cand_tick();engine_failure_tick();sync_tick();
 if(out)*out=bd.state;
 ub_test_ctl_unlock();return rc;
}
/* what the controller sends after its pass (its facts to engage) */
void ub_test_flush(void){
 ub_test_ctl_lock();prod_send();(void)link_drain();ub_test_ctl_unlock();
}
/* the seam test (separate units): Helper's kept Set_Attr record and the fields known */
void ub_ctl_test_settings(int32_t rec[5],uint32_t *mask) UB_BD_LOCAL;
void ub_ctl_test_settings(int32_t rec[5],uint32_t *mask){
 ub_test_ctl_lock();memcpy(rec,bd.settings.rec,sizeof bd.settings.rec);*mask=bd.settings.mask;ub_test_ctl_unlock();
}
/* the seam test: the posts the controller's eventfd counted (an engine's post through bind_host lands here) */
uint32_t ub_ctl_test_posts(void) UB_BD_LOCAL;
uint32_t ub_ctl_test_posts(void){return ub_precision_wake_generation(&bds.wake);}
#endif
