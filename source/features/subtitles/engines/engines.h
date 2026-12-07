/* The external-subtitle engines of apl_meda_bdplay with Helper (TEXT for a .srt, PGS for a .sup) as the rest of
 * the payload sees them: their platforms, the one engine interface the controller drives, and a small facade of
 * the other calls the host makes. Stateless: the engines' state lives in their one unit (engines.c, which alone
 * includes pgs_mode.h and text_mode.h; build.py refuses a second reader of a stateful header). The engines name
 * nothing of hosts/: what they need of the host comes through their platforms and the callbacks bound
 * here. */
#ifndef UB_ENGINES_H
#define UB_ENGINES_H
#include <stdint.h>
#include "features/subtitles/model/sub_present.h"
#include "features/subtitles/model/sub_sync.h"
#include "features/subtitles/model/subtitle_ops.h"   /* struct ub_enc_choice: TEXT's encoding record */
/* an encoding choice's outcome (choice_outcome): still running, in effect, refused (the file as it was), gone (a newer
 * choice, another file or session, cancelled) */
enum { UB_ENGINE_CHOICE_PENDING=0, UB_ENGINE_CHOICE_APPLIED=1, UB_ENGINE_CHOICE_REFUSED=-1, UB_ENGINE_CHOICE_GONE=-2 };

#define UB_ENGINES_API __attribute__((visibility("hidden")))

/* Everything outside libc that PGS mode calls. Bound to the firmware's own libufs exports and the host's
 * snapshots in the payload; a test binds fakes. Signatures as used by apl_meda_bdplay 1.82 (see
 * lib/pgs/README.md). The window's X11 / Xdx / UCDD calls are the presenter's, not PGS's. */
struct ub_pgs_platform {
 int (*ufs_init)(void);
 int (*ufs_open)(const char *, uint32_t, uint32_t, uint32_t *);
 int (*ufs_read)(uint32_t, void *, uint64_t, uint64_t *);
 int (*ufs_seek)(uint32_t, int64_t, int, int64_t *);   /* optional; verified at run time */
 int (*ufs_close)(uint32_t);
 int (*moc_get)(void *pairs, int count); /* optional: MOC monitor attributes ({u16 key, s16 value}), 0 = ok:
                                          * the host's output-profile observer calls it, never PGS */
 int (*output)(struct ub_output_snap *out); /* optional: the observer's snapshot (0 stable copy, -1 none) */
 int (*clock)(struct ub_clock_snap *io);   /* optional: the clock thread's snapshot for the current playback
                                           * (media_clock.h ub_mc_read: 0 new copy, 1 *io kept, -1 none) */
 /* optional: the first vsync of the presenter's grid after monotonic us `after` and its period (TEXT's
  * ub_clock_ops.next_vsync); 0, or -1 when the grid is not locked */
 int (*next_vsync)(int64_t after_us, int64_t *mono_us, uint32_t *period_us);
};
/* Beyond PGS's platform (UFS, the host's snapshots): TEXT's loader, and whether a playback is live now. */
struct ub_text_platform {
 void *(*dl_open)(const char *path);                 /* dlopen(path, RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE) */
 void *(*dl_sym)(void *handle, const char *name);    /* handle 0: RTLD_DEFAULT (the player's FreeType for fw2311) */
 const char *(*dl_error)(void);
 /* playback gen is OPENING or ACTIVE now (one load of the life record's published word; no lock, any thread). An engine
  * whose authorization is deferred (a request admitted live, completed later on its own thread) keeps the request's
  * play_gen and checks live(play_gen) at its one commit point, so a completion after the playback's end is GONE (TEXT:
  * ub_text_choice_done_locked) */
 int (*live)(uint32_t gen);
};
/* What the presenter measured of the PGS commit that just landed (the host's DAVEX runtime), for PGS's commit
 * line: monotonic ms; target and plan 0 when the commit was not aimed at a vsync. */
struct ub_pgs_landing {
 int64_t began, written, flushed, done, target, plan, wake;
 uint32_t lead_us;                        /* PGS's vsync lead (aimed) */
 uint32_t cost_ms;                        /* PGS's learnt commit cost (not aimed) */
 uint32_t x_errors;                       /* the X error handler's count now */
};

/* ---- the engines ------------------------------
 * One external-subtitle product, two engines behind one interface: TEXT for
 * a .srt (text_mode.h), PGS for a .sup (pgs_mode.h). The firmware's loaded flag
 * stays 1 while one runs, so its Draw, Close and OPTIONS calls keep coming. An
 * engine only prepares: the controller binds its session to the one presenter,
 * which shows it; an engine keeps no display flag. */
enum {UB_ENGINE_TEXT = 1, UB_ENGINE_PGS = 2};   /* struct sub_engine id (= the legacy status's UB_RECOVER_*) */
struct sub_engine {
 uint32_t id;                    /* UB_ENGINE_TEXT, UB_ENGINE_PGS (line_q.engine too) */
 const char *name;
 int (*probe)(const char *path); /* the file opens and reads (UFS I/O, no lock of the controller held) */
 int (*start)(const char *path,unsigned level,int32_t sync_ms,const int32_t attrs[5]);
 void (*stop)(const char *why);  /* its session retired: nothing of it is published after this */
 unsigned (*level)(void);
 void (*set_level)(unsigned level);
 /* PGS only, until it reads the clock thread's snapshot: the admitted samples as before, for its own
  * estimator (0 for an engine that reads the snapshot). session: the engine session the clock thread took
  * the sample for (ub_engine_now.session); a sample for another session is not taken (an engine switch or a
  * new playback between the clock's checks and this call) */
 void (*clock)(uint64_t ticks,uint64_t stamp,int precise,uint32_t session);
 void (*clock_coarse)(uint64_t ticks,uint64_t stamp,uint32_t session);
 void (*set_sync_ms)(int64_t ms);
 void (*set_attrs)(const int32_t *rec);   /* 0: the engine keeps no record field (PGS) */
 void (*now)(struct ub_engine_now *n);   /* its session, D and outcome in one snapshot */
 void (*line_ask)(uint32_t seq,int dir,int32_t k_ms,int64_t anchor90);   /* Line now (sub_sync.h) */
 int (*line_answer)(uint32_t seq,struct ub_line_ans *out);
 int restarts_in_place;   /* its start replaces its own session (PGS): no stop before it */
 /* the encoding chooser, 0 for an engine without one (PGS): choose reads the file whose
  * key it is again that way (-1: not the current file's key), outcome settles the ticket
  * (0 pending, 1 applied, -1 refused: the file as it was, -2 gone); play_gen: the playback the request was admitted in
  * (its outcome is GONE once that playback is not live, ub_text_platform.live) */
 int (*choose_encoding)(const unsigned char key[32],uint32_t enc,uint32_t flags,uint32_t session,uint32_t play_gen,uint32_t *ticket);
 int (*choice_outcome)(uint32_t ticket);   /* UB_ENGINE_CHOICE_* */
 void (*choice_cancel)(uint32_t ticket);   /* the core gave up (overtaken, its deadline): nothing is installed */
 void (*clock_moved)(void);   /* the clock thread published a new snapshot (on its thread); 0 none */
 /* the presenter's source: its kind, operations and visibility policy; ops 0: an
  * engine that binds nothing (a test's) */
 uint32_t kind;
 const struct ub_source_ops *src_ops;
 uint32_t premap_ms,unmap_idle_ms;
 /* the encoding memory, 0 for an engine without a chooser (PGS): file_key on the io thread
  * after a passed probe: the file's key (SHA-256 of all its bytes, the ENC_OFFER key), 0 ok, -1 not read;
  * enc_preset on the controller's thread right before every start: the stored choice the controller's
  * STORE_GET(ENCODINGS, key) found (have 1: enc, UB_ST_ENC_*, 0 auto; have 0 or key 0: none). The session that
  * start begins takes it; its own key must be key, else it reads the file by detection. */
 int (*file_key)(const char *path,unsigned char key[32]);
 void (*enc_preset)(const unsigned char *key,int have,uint32_t enc);
};
extern const struct sub_engine ub_engine_text UB_ENGINES_API, ub_engine_pgs UB_ENGINES_API;

/* TEXT's environment step (the output's profile, the room's engine record) runs this often on the
 * controller thread, no lock held (= text_mode.h's UB_TEXT_ENV_MS) */
#define UB_ENGINES_TEXT_ENV_MS 1000u
/* A style document's largest size (= style_wire.h's UB_STYLE_DOC_MAX and the bus's blob limit; the controller
 * checks the equality, TEXT names no bus header) */
#define UB_ENGINES_LOOK_MAX 65536u
/* The saved look TEXT draws with: one generation of engage's STYLE topic as the
 * controller read it, the look document and Classic's size and height of the same snapshot, keyed by
 * (epoch, generation). look_n 0: no look document (Classic). TEXT copies what it keeps. */
struct ub_text_style { uint32_t epoch, generation; int32_t font_percent, position; const char *look; uint32_t look_n; };
/* The room's preview as the controller admitted it (ROOM_PREVIEW): req the controller's number for it (never
 * repeated in the process: the picture's identity), owner and seq the bdplay.sock session and its preview seq (for
 * ROOM_SHOWN), the facts with subtitle_ops.h's values (UB_SUB_RP_*, plate, frame, sample; font_percent 0 none,
 * position UB_SUB_ROOM_NO_POSITION none), the look read whole (look_n 0: none, Classic). TEXT copies it. */
struct ub_text_room_req { uint32_t req, owner, seq; uint8_t profile, plate, frame, sample; int32_t font_percent, position; const char *look; uint32_t look_n; };
/* The last preview picture TEXT drew (count moves with every one; req: the request it was drawn for) and TEXT's view
 * for the room (ROOM_ENGINE) */
struct ub_text_room_shown { uint32_t count, req, owner, seq, render_us; };
struct ub_text_room_facts { uint8_t profile, subtitles, canvas; uint32_t style_epoch, style_generation; };

/* The rest of what bdplay calls of the engines: one table (its slots point at the engines' own static
 * functions, so their linkage and inlining inside the unit stay as they are). Any thread unless noted. */
struct ub_engines {
 /* the controller's initialize() (on its thread, which the first hook's bootstrap starts): the firmware's platforms (the payload;
  * tests bind fakes themselves), and the controller's post: TEXT signals it (an eventfd, never a call into the
  * controller's code) when it has something for the controller to publish */
 void (*bind)(const struct ub_pgs_platform *pgs, const struct ub_text_platform *text);
 void (*bind_host)(void (*post)(void));
 /* the presenter glue, before its thread runs: the presenter's wake (a publication it waits for) and PGS's
  * commit-line measurements */
 void (*bind_presenter)(void (*wake)(void), int (*pgs_landing)(struct ub_pgs_landing *out));
 /* monotonic ms (a test's simulated clock when it set one), its sleep, us -> ms without a division helper */
 uint64_t (*ms)(void);
 void (*sleep_ms)(unsigned ms);
 int64_t (*us_ms)(int64_t us);
 /* the channels "pgs" and "text" of the one RAM log (PGS's: the presenter's and the grid's lines too) */
 void (*pgs_log)(const char *fmt, ...);
 void (*text_log)(const char *fmt, ...);
 /* the observer's FrameRate as the engines read it (0 unknown or older than 3 s) */
 int (*rate_now)(void);
 int (*sup_name)(const char *path);   /* a PGS file name (.sup, any case) */
 /* TEXT */
 void (*text_encoding_now)(uint32_t *enc, uint32_t *conf, uint32_t *bom, uint32_t *forced);
 /* the encoding record of TEXT's file (the ENC_OFFER topic's body): its seq, 0 none; copied into out when not seen */
 uint32_t (*text_choice_now)(struct ub_enc_choice *out, uint32_t seen);
 void (*text_green)(int percent);     /* a live GREEN edit's percent, -1 none */
 int (*text_green_commit)(void);      /* the edit's scope for its COMMIT, 0 none */
 void (*text_attrs)(int32_t out[5]);  /* TEXT's kept Set_Attr record, under its lock */
 /* the controller's thread: the saved look (a new STYLE generation); TEXT installs it at its next step */
 void (*text_style)(const struct ub_text_style *s);
 void (*text_env_start)(void);
 void (*text_env_step)(struct ub_text_room_facts *out);   /* the controller's thread: out its ROOM_ENGINE facts */
 int (*text_env_on)(void);            /* 1 once the handoff named TEXT */
 /* the controller's thread: the room's preview request (0: the room ended), the last picture drawn */
 void (*text_room)(const struct ub_text_room_req *r);
 void (*text_room_shown)(struct ub_text_room_shown *out);
 /* PGS's own clock estimate (until PGS reads the clock thread's snapshot) */
 int (*pgs_clock_snap)(struct ub_clock_snap *io);
};
extern const struct ub_engines ub_engines UB_ENGINES_API;
#endif
