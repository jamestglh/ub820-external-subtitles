/* The TEXT bootstrap pair (an exception to one mechanism per concern): how bdplay with
 * Helper learns which text engine to map at each TEXT session start. Both
 * live in UB_TEXT_DIR (tmpfs, 0700, root):
 *
 *   libubsubtext-<sha16>.so  the engine, published by engage's subtitles
 *                            module from the copy embedded in engage
 *                            (helper/text_publish.h; 0500; a new build gets a
 *                            new name, so a live player never sees its mapped
 *                            file replaced);
 *   handoff                  engage -> TEXT: mode, library path, SHA-256 and
 *                            size, the disc's Classic size and row patch
 *                            (written atomically when it changes, read and
 *                            checked by TEXT at each session start,
 *                            text_mode.h ub_text_handoff_ok; TEXT then checks
 *                            the library's hash on the descriptor it maps).
 *
 * The pair is a file pair because TEXT's producer maps the library by path
 * (dlopen of the descriptor it hashed) when a session starts, and a library
 * file the next build never replaces in place is what keeps a mapped engine
 * valid; the record names that file and its hash. Nothing else of TEXT
 * goes through /tmp: its look comes on the STYLE topic (the controller), its
 * session's outcome goes to the controller (ub_engine_now), and its counters
 * are the summary lines of its log channel.
 *
 * A fixed-size little-endian record with magic, version and size; a reader
 * checks all three. Fields are only appended. No pointers, no platform
 * calls. Shared by the writer (engage, ARM) and the reader (the
 * apl_meda_bdplay payload, ARM): the offsets below are part of the format. */
#ifndef UB_TEXT_HANDOFF_H
#define UB_TEXT_HANDOFF_H
#include <stddef.h>
#include <stdint.h>

#ifndef UB_TEXT_DIR
#define UB_TEXT_DIR "/tmp/.ub820_text"
#endif
#define UB_TEXT_HANDOFF UB_TEXT_DIR "/handoff"
#define UB_TEXT_LIB_PREFIX "libubsubtext-"
#define UB_TEXT_PATH_BYTES 128u

/* modules.cfg [external_subtitles] text_renderer, and the handoff's mode */
enum {
 UB_TEXT_NATIVE = 0,   /* modules.cfg's old value (now own); never in a valid handoff */
 UB_TEXT_SHADOW = 1,   /* retired (one engine): a reserved number; TEXT refuses it (no
                        * valid handoff, no start) */
 UB_TEXT_OWN = 2       /* libubsubtext draws on the DAVEX layer */
};

#define UB_TEXT_HANDOFF_MAGIC 0x48545855u   /* "UXTH" */
#define UB_TEXT_HANDOFF_VERSION 1u
struct ub_text_handoff {
 uint32_t magic, version, size;
 uint32_t mode;                            /* UB_TEXT_* */
 char library[UB_TEXT_PATH_BYTES];         /* absolute path inside UB_TEXT_DIR */
 char sha256[65];                          /* of the library, lower-case hex */
 uint8_t reserved0[3];
 uint32_t library_bytes;
 int32_t font_percent;                     /* /tmp/ti_font_size, what native Open reads */
 int32_t bottom_align;                     /* the helper's row patch (0 stock, 1 aligned) */
 char style[UB_TEXT_PATH_BYTES];           /* "" (the look comes on the STYLE topic); NUL-terminated */
 uint32_t flags;                           /* UB_TEXT_HANDOFF_* */
};
enum { UB_TEXT_HANDOFF_VERBOSE = 1u };      /* one log line per commit (test builds) */
_Static_assert(sizeof(struct ub_text_handoff) == 356, "handoff record");
_Static_assert(offsetof(struct ub_text_handoff, mode) == 12 && offsetof(struct ub_text_handoff, library) == 16 &&
               offsetof(struct ub_text_handoff, sha256) == 144 && offsetof(struct ub_text_handoff, reserved0) == 209 &&
               offsetof(struct ub_text_handoff, library_bytes) == 212 && offsetof(struct ub_text_handoff, font_percent) == 216 &&
               offsetof(struct ub_text_handoff, bottom_align) == 220 && offsetof(struct ub_text_handoff, style) == 224 &&
               offsetof(struct ub_text_handoff, flags) == 352, "handoff record offsets");
#endif
