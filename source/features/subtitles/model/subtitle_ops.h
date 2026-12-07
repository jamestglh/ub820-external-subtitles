/* SUBTITLE family (0x04) on bdplay.sock: op and topic numbers, families, kinds and deadlines,
 * and the family's vocabulary both ends share:
 * result codes, the catalogue's items, subtitle states, the encoding offer. Shared by the server (bdplay
 * controller) and the client (apl_dispsrv); the wire codecs are features/subtitles/model/
 * subtitle_wire.h. Listed in platform/bus/ops.h's UB_BUS_BODY_HEADERS (its numbers are the registry's; the topic
 * table's order is ops.h's UB_BDPLAY_TOPIC_*). Values only: no code, no platform/bus include, so TEXT's engine can
 * name its encoding record without reaching the bus. */
#ifndef UB_SUBTITLE_OPS_H
#define UB_SUBTITLE_OPS_H
#include <stdint.h>

/* Every playback-scoped mutation (all but LIST/LIST_FLAT/HINT and the room's ROOM_PREVIEW/ROOM_STOP) carries the playback generation it targets
 * (STATUS topic); a mismatch is REFUSED(UB_SUB_E_PLAYBACK) before any effect. Live edits carry their edit id,
 * the room preview its preview sequence: both belong to the session that sent them. LIST's first request
 * carries <= 240 bytes of path after the 8-byte page prefix (QUERY body cap 256); continuations name the
 * catalogue revision instead of a path. */
#define UB_SUB_E_PLAYBACK 0x0401
/* An EDIT_COMMIT whose value is not the one the edit's preview put in effect: REFUSED, the edit stays a PREVIEW (its
 * owner previews the value, then commits again). REFUSED(UB_STALE) and REFUSED(UB_SUB_E_PLAYBACK) on an edit op
 * always mean the edit is no longer the client's; UB_SUB_E_LAG never does. */
#define UB_SUB_E_LAG 0x0402
/* deferred families: one pending op per (session, family) */
enum ub_sub_family {UB_SUBF_NONE=0,UB_SUBF_PICK=1,UB_SUBF_EDIT=2,UB_SUBF_SAVE=3,UB_SUBF_ENC=4};

/* queries */
#define UB_SUB_Q_LIST          0x0401u   /* paged; UB_SUB_R_LISTING (its id) while io lists */
#define UB_SUB_Q_LIST_FLAT     0x0402u
#define UB_SUB_Q_HINT          0x0403u   /* CTL only */
/* mutations */
#define UB_SUB_SELECT          0x0410u   /* PICK, defer <= 14000 ms */
#define UB_SUB_RELOAD          0x0411u   /* PICK */
#define UB_SUB_ON              0x0412u   /* 0 */
#define UB_SUB_OFF             0x0413u   /* 0 */
#define UB_SUB_SET_TEXT_LEVEL  0x0414u   /* 0 */
#define UB_SUB_EDIT_BEGIN      0x0420u   /* EDIT */
#define UB_SUB_EDIT_PREVIEW    0x0421u   /* EDIT; coalesce key = edit id and param */
#define UB_SUB_EDIT_LINE       0x0422u   /* EDIT, defer <= 2500 ms */
#define UB_SUB_EDIT_CANCEL     0x0423u   /* EDIT */
#define UB_SUB_EDIT_COMMIT     0x0424u   /* SAVE, defer <= 30000 ms; BUSY(retry <= 50 ms) while a LINE is pending;
                                          * clients use give_up_ms >= 5000 */
#define UB_SUB_SET_ENCODING    0x0430u   /* ENC, defer <= 10000 ms; carries play_gen, the offer identity
                                          * (text_session, record_seq) and the file key: any mismatch STALE before
                                          * any effect; Auto + ASKED ("Not now") is DONE at once */
#define UB_SUB_ROOM_PREVIEW    0x0440u   /* 0; blob read before the answer: REFUSED if it fails */
#define UB_SUB_ROOM_STOP       0x0441u   /* 0 */
/* The room's preview (ROOM_PREVIEW): not playback-scoped (no play_gen): the picture
 * belongs to (session, preview seq) and outlives a playback. Its facts, as the room and TEXT both name them: */
enum ub_sub_room_profile {UB_SUB_RP_UNKNOWN=0,UB_SUB_RP_SDR=1,UB_SUB_RP_HDR=2,UB_SUB_RP_DV=3,UB_SUB_RP_END};
/* plates: film night snow forest black grey white red yellow blue test (the film's own picture, else drawn) */
#define UB_SUB_ROOM_PLATES     11u
/* the picture's shape (black bars over the plate only): 16:9, 1.85:1, 2.39:1, 4:3 */
#define UB_SUB_ROOM_FRAMES     4u
/* the sample: two lines, one, three, italic, then the film's own cue (else two lines) */
#define UB_SUB_ROOM_SAMPLES    5u
#define UB_SUB_ROOM_SAMPLE_FILM 4u
#define UB_SUB_ROOM_NO_POSITION 1000   /* the preview names no Classic height */
/* ROOM_ENGINE's subtitles: what the film shows now */
enum ub_sub_room_subs {UB_SUB_RS_OFF=0,UB_SUB_RS_TEXT=1,UB_SUB_RS_PGS=2,UB_SUB_RS_END};
/* topics, in the server's topic-table order (entry 0 is the core RECEIPT topic) */
#define UB_SUB_T_STATUS        0x0401u
#define UB_SUB_T_CATALOGUE     0x0402u
#define UB_SUB_T_ENC_OFFER     0x0403u
#define UB_SUB_T_ROOM_ENGINE   0x0404u   /* the room's preview */
#define UB_SUB_T_ROOM_SHOWN    0x0405u   /* the room's preview */
#define UB_SUB_T_TEXT_STATUS   0x0406u   /* reserved, never published */

#define UB_SUB_DEFER_PICK_MS   14000u    /* 10 s candidate deadline + 4 s return */
#define UB_SUB_DEFER_LINE_MS   2500u     /* 2 s line wait + margin */
#define UB_SUB_DEFER_SAVE_MS   30000u
#define UB_SUB_DEFER_ENC_MS    10000u
#define UB_SUB_LINE_BUSY_RETRY_MS 50u  /* LINE pending + COMMIT: BUSY hint, never more */

/* content of a source session (#7), carried in receipts' value and in STATUS */
enum ub_content {UB_CONTENT_UNKNOWN=0,UB_CONTENT_EMPTY=1,UB_CONTENT_COMPLETE=2,UB_CONTENT_TRUNCATED=3,UB_CONTENT_PARTIAL=4,UB_CONTENT_END};
/* An APPLIED SELECT / RELOAD's value is the loaded file's content
 * (bits 0-7) and what of it will not show as written (bits 8-15, the engines' UB_LOST_* bits, sub_sync.h), taken at
 * the READY that committed it; the other bits are 0. A NORMAL load with nothing lost is 0. A reader that finds a
 * reserved bit set, or a content past UB_CONTENT_END, claims no loss. */
enum ub_sub_lost {UB_SUB_LOST_SKIPPED=1u,UB_SUB_LOST_CUT=2u,UB_SUB_LOST_REPLACED=4u,UB_SUB_LOST_NOFONT=8u,UB_SUB_LOST_RTL=16u,
 UB_SUB_LOST_ALL=31u};
#define UB_SUB_LOADED(content, lost) ((int32_t)(((uint32_t)(content) & 0xffu) | ((uint32_t)(lost) & 0xffu) << 8))
#define UB_SUB_LOADED_CONTENT(v) ((uint32_t)(v) & 0xffu)
#define UB_SUB_LOADED_LOST(v) ((uint32_t)(v) >> 8 & 0xffu)
#define UB_SUB_LOADED_RESERVED(v) ((uint32_t)(v) >> 16)

/* ---- the family's results (the op owner's codes, >= 0) ----
 * In a REFUSED answer (before any effect), in a receipt's result, and in the CATALOGUE topic's result. BUSY is
 * never a result: the server answers bus BUSY (nothing happened). UB_SUB_R_LISTING answers a LIST that started a
 * listing: its body names the listing (u32 id) and the CATALOGUE topic follows. */
#define UB_OK 0
#define UB_BUSY 1
#define UB_NO_ENGINE 2
#define UB_BAD_PATH 3
#define UB_IO_ERROR 4
#define UB_PARSE_ERROR 5
#define UB_STALE 6
#define UB_LIMIT 7          /* a listing cut at UB_MAX_ITEMS (or a stick too large to walk): partial, as current */
#define UB_SUB_R_LISTING 8

/* ---- the catalogue (LIST pages; CATALOGUE topic) ---- */
#define UB_MAX_ITEMS 64u
#define UB_PATH_BYTES 256u  /* a path with its NUL */
#define UB_PATH_LIMIT 250u  /* bytes a USB path may use */
#define UB_NAME_BYTES 128u
#define UB_FLAT_DEPTH 3u    /* LIST_FLAT: folders up to this deep below /mnt/usb */
#define UB_KIND_FILE 1u
#define UB_KIND_DIR 2u
/* One entry, decoded: a file or a folder; the synthetic parent row is a folder named ".." whose path is the
 * parent. The name is the path's last part, cut at UB_NAME_BYTES (the wire carries the path only). */
struct ub_item { uint32_t kind; char name[UB_NAME_BYTES]; char path[UB_PATH_BYTES]; };
/* What a catalogue's list is (CATALOGUE kind), bdplay's word, never inferred from its rows: one
 * folder's listing; every subtitle file of the stick (LIST_FLAT); the folder a LIST_FLAT gave instead when one list
 * could not hold the stick (its line says why). Values are appended only, right above the end. */
enum ub_sub_list_kind { UB_LIST_FOLDER=0, UB_LIST_FLAT=1, UB_LIST_FALLBACK=2, UB_LIST_KIND_END };

/* ---- the live edit (EDIT_*): its parameter and phase (STATUS) ----
 * BRIGHTNESS: value percent 0..100. SYNC: value D in ms (sync_offset.h range); LINE: -1 last, +1 next line now. */
enum ub_sub_live_param { UB_LIVE_BRIGHTNESS=0, UB_LIVE_SYNC=1, UB_LIVE_END };
/* COMMIT: its COMMIT is saving; the edit ends with the save's receipt */
enum ub_sub_phase { UB_SUB_PHASE_NONE=0, UB_SUB_PHASE_PREVIEW=1, UB_SUB_PHASE_COMMIT=2, UB_SUB_PHASE_END };

/* ---- STATUS ----
 * Every value below that the wire carries is a tagged enum whose last member is its end: a value is only appended
 * right above the end; every reader bounds by the end and maps a value with a switch on the enum's type listing the
 * end and no default, the fail-closed answer after it ("one vocabulary per wire value"). */
/* the viewer's intent: UNKNOWN before the Open read it */
enum ub_display_intent { UB_DISPLAY_INTENT_OFF=0, UB_DISPLAY_INTENT_ON=1, UB_DISPLAY_INTENT_UNKNOWN=2, UB_DISPLAY_INTENT_END };
/* a failed session's engine (recovery notice) */
enum ub_recover_engine { UB_RECOVER_NONE=0, UB_RECOVER_TEXT=1, UB_RECOVER_PGS=2, UB_RECOVER_END };
#define UB_STATUS_ENC(v) ((v)&0xffu)
#define UB_STATUS_ENC_CONFIDENCE(v) (((v)>>8)&0xffu)
#define UB_STATUS_ENC_FORCED(v) (((v)>>16)&0xffu)
#define UB_STATUS_ENC_BOM(v) (((v)>>24)&1u)
#define UB_STATUS_ENC_PACK(enc,conf,forced,bom) (((enc)&0xffu)|(((conf)&0xffu)<<8)|(((forced)&0xffu)<<16)|(((bom)&1u)<<24))
/* a SELECT's REFUSED receipt (detail) and an UNAVAILABLE subtitle: why its file did not open (4 retired) */
enum ub_subtitle_why { UB_SUBTITLE_WHY_NONE=0, UB_SUBTITLE_WHY_TOO_LARGE=1, UB_SUBTITLE_WHY_UNREADABLE=2, UB_SUBTITLE_WHY_NOT_SUBTITLES=3,
       UB_SUBTITLE_WHY_DISPLAY=5, UB_SUBTITLE_WHY_TEXT_UNAVAILABLE=6, UB_SUBTITLE_WHY_MEMORY=7,
       UB_SUBTITLE_WHY_TIMEOUT=8, UB_SUBTITLE_WHY_START=9, UB_SUBTITLE_WHY_COUNT=10 };
/* the synchronization save's outcome: a sync EDIT_COMMIT's APPLIED receipt (detail) and STATUS sync_saved */
enum ub_sync_save { UB_SYNC_SAVE_NONE=0, UB_SYNC_SAVE_SAVING=1, UB_SYNC_SAVE_SAVED=2, UB_SYNC_SAVE_NOT_SAVED=3,
       UB_SYNC_SAVE_NO_MEMORY=4, UB_SYNC_SAVE_STALE=5, UB_SYNC_SAVE_LATER=6,
       UB_SYNC_SAVE_UNKNOWN=7,     /* appended: the store's outcome is not known (may not have completed) */
       UB_SYNC_SAVE_END };         /* past the last value: a new value goes right above it */
/* the highest save code: every reader of a save code (STATUS sync_saved) bounds by it, never by a named value, so a
 * value appended above UB_SYNC_SAVE_END is read at both ends */
#define UB_SYNC_SAVE_MAX (UB_SYNC_SAVE_END - 1)
/* NORMAL: shown by its engine or none chosen; PENDING: its engine is reading the file (nothing shown yet);
 * UNAVAILABLE: the file could not be shown (off); EMPTY: read but it holds no subtitles */
enum ub_subtitle_state { UB_SUBTITLE_NORMAL=0, UB_SUBTITLE_PENDING=1, UB_SUBTITLE_UNAVAILABLE=2, UB_SUBTITLE_EMPTY=3,
       UB_SUBTITLE_STATE_END };
/* a brightness EDIT_COMMIT's APPLIED receipt (detail): engage's result of its STYLE_GREEN_COMMIT */
enum ub_sub_bright { UB_SUB_BRIGHT_SAVED=0, UB_SUB_BRIGHT_ERROR=1, UB_SUB_BRIGHT_STALE=2, UB_SUB_BRIGHT_UNKNOWN=3, UB_SUB_BRIGHT_END };

/* ---- the encoding offer (ENC_OFFER topic): TEXT's record for its current file ----
 * What TEXT read and how sure it was, every distinct reading of the file with one line of it, which of them the
 * question shows and whether to ask now; one record per file and TEXT session, seq +1 at every new record. The
 * answer goes back as SET_ENCODING naming (play_gen, session, seq, key). The key is SHA-256 of the file's bytes. */
#define UB_ENC_CANDS 16u                  /* every distinct reading (15 code pages + GB2312 at most) */
#define UB_ENC_ASKED 3u                   /* the question shows the first 2..3 of them */
#define UB_ENC_SAMPLE 112u                /* UTF-8, NUL included: about 44 characters of any script */
#define UB_ENC_ASK_BELOW 10u              /* ask when the confidence is under this */
enum {
 UB_ENC_ASK = 1u,          /* ask the viewer now */
 UB_ENC_UNICODE = 2u,      /* UTF-8, UTF-16 or UTF-32 (by BOM, or valid UTF-8 / UTF-16): nothing to choose */
 UB_ENC_REMEMBERED = 4u,   /* `chosen` came from the stick's memory for this key */
 UB_ENC_NO_LINE = 8u,      /* the readings differ, but no single line shows it (not asked) */
 UB_ENC_NO_GLYPHS = 16u    /* an asked reading has letters the menus' font lacks (log only) */
};
#define UB_ENC_SET_ASKED 1u                /* SET_ENCODING flags: the answer to the question ("Not now": Auto) */
struct ub_enc_cand { uint32_t enc, score; char sample[UB_ENC_SAMPLE]; };
struct ub_enc_choice {
 uint32_t seq;                       /* +1 for every record */
 uint32_t session;                   /* TEXT's session the record belongs to (0: no offer) */
 unsigned char key[32];
 char path[UB_PATH_BYTES];           /* the source path, NUL-terminated */
 uint32_t detected, confidence, chosen, flags, count, asked, sample_line;
 struct ub_enc_cand cand[UB_ENC_CANDS];
};

_Static_assert((UB_SUB_SELECT >> 8) == 0x04u && (UB_SUB_ROOM_STOP >> 8) == 0x04u, "family 0x04");
_Static_assert(UB_SUBF_ENC <= 7, "at most 7 deferred families per server");
_Static_assert(UB_PATH_LIMIT < UB_PATH_BYTES && UB_MAX_ITEMS <= 255u, "catalogue bounds");
#endif
