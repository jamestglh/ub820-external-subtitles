/* libpgs: Blu-ray Presentation Graphics (.sup) parser, RLE decoder and
 * composition engine. Original C99, no libc calls, no allocation, no I/O.
 *
 * Three independent parts:
 *  - pgs_reader:  feed arbitrary byte chunks, get whole segments back.
 *  - pgs_scanner: header-only index pass; tells the caller what to read and
 *                 where, so a long .sup is indexed with seeks, not loaded.
 *  - pgs_decoder: consumes segments, keeps epoch state and composes each
 *                 display set into an 8-bit LUT8 canvas + YCbCrA palette.
 *
 * Every multi-byte field is read byte by byte (big-endian); no structure is
 * ever overlaid on file data. Sizes from the file are bounded by the limits
 * below before they are used. A compiler may emit memcpy/memset/memmove for
 * the plain loops in pgs.c; nothing else is required from the environment.
 *
 * Define PGS_API (for example as `static`) before including pgs.c to embed
 * the library into a single translation unit.
 */
#ifndef UB_PGS_H
#define UB_PGS_H
#include <stddef.h>
#include <stdint.h>

#ifndef PGS_API
#define PGS_API
#endif

#define PGS_MAX_WIDTH 1920u
#define PGS_MAX_HEIGHT 1080u
#define PGS_MAX_OBJECT_DATA (4u << 20)   /* encoded RLE bytes of one object */
#define PGS_MAX_OBJECT_DIM 4096u         /* object width/height */
#define PGS_MAX_OBJECTS 64u              /* object ids held per epoch */
#define PGS_MAX_PALETTES 8u
#define PGS_MAX_WINDOWS 2u
#define PGS_MAX_COMP_OBJECTS 2u
#define PGS_MAX_DIRTY 4u
#define PGS_CLEAR_INDEX 0xffu            /* canvas background; always transparent */
#define PGS_HEADER_SIZE 13u
#define PGS_MAX_SEGMENT 65535u
#define PGS_MIN_ARENA 65536u
#define PGS_RECOMMENDED_ARENA (4u << 20)

enum pgs_segment_type {
 PGS_SEG_PDS = 0x14, PGS_SEG_ODS = 0x15, PGS_SEG_PCS = 0x16,
 PGS_SEG_WDS = 0x17, PGS_SEG_END = 0x80
};
/* PCS composition_state (top two bits). EPOCH_CONTINUE is treated like an
 * acquisition point: a refresh that does not discard decoder state. */
enum pgs_comp_state {
 PGS_STATE_NORMAL = 0x00, PGS_STATE_ACQUISITION = 0x40,
 PGS_STATE_EPOCH_START = 0x80, PGS_STATE_EPOCH_CONTINUE = 0xc0
};
enum pgs_result {
 PGS_OK = 0,          /* segment accepted, nothing to show yet */
 PGS_FRAME = 1,       /* a display set completed; pgs_decoder_frame() is new */
 PGS_IGNORED = 2,     /* segment malformed or out of place; counted, skipped */
 PGS_ERR_ARG = -1     /* bad arguments to an API call */
};
enum pgs_options {
 PGS_OPT_FORCED_ONLY = 1u   /* draw only composition objects flagged forced */
};
enum pgs_matrix { PGS_MATRIX_BT709 = 0, PGS_MATRIX_BT601 = 1 };

struct pgs_rect { uint16_t x, y, w, h; };
struct pgs_ycbcra { uint8_t y, cb, cr, a; };

/* One segment. data points into the reader's buffer and stays valid until
 * the next pgs_reader_next() call. offset is the stream offset of "PG". */
struct pgs_segment {
 uint64_t offset;
 uint32_t pts, dts;          /* 90 kHz, as stored (32 bits) */
 uint8_t type;
 uint16_t size;
 const uint8_t *data;
};

/* ---------------------------------------------------------------- reader */
struct pgs_reader {
 uint64_t pos;               /* stream offset of the next byte fed */
 uint64_t seg_offset;
 uint64_t resync_bytes;      /* bytes skipped looking for a header */
 uint32_t segments;
 uint32_t body_len;
 uint8_t hdr_len, have_header;
 uint8_t hdr[PGS_HEADER_SIZE];
 uint8_t body[PGS_MAX_SEGMENT];
};
PGS_API void pgs_reader_init(struct pgs_reader *r, uint64_t start_offset);
/* Consumes bytes from *data and *len. Returns 1 with *seg filled when a whole
 * segment is ready (unconsumed input stays in *data, *len), 0 when all input
 * was consumed and more is needed, PGS_ERR_ARG on bad arguments. Bytes that
 * cannot start a header ("PG" + known type) are skipped and counted. */
PGS_API int pgs_reader_next(struct pgs_reader *r, const uint8_t **data, size_t *len,
                            struct pgs_segment *seg);

/* --------------------------------------------------------------- scanner */
enum pgs_index_flags {
 PGS_IDX_COMPLETE = 1u,       /* END segment seen */
 PGS_IDX_ENTRY_POINT = 2u,    /* epoch start / acquisition point / continue */
 PGS_IDX_PALETTE_UPDATE = 4u, /* palette-only update */
 PGS_IDX_FORCED = 8u,         /* at least one composition object forced */
 PGS_IDX_EMPTY = 16u          /* zero composition objects (clears) */
};
struct pgs_index_entry {
 uint64_t offset;            /* "PG" of the PCS */
 uint32_t length;            /* bytes up to and including END (or the next PCS) */
 uint32_t pts;
 uint16_t composition_number;
 uint8_t state, flags, objects, reserved[3];
};
struct pgs_scanner {
 uint64_t pos, end_pos;
 uint32_t want;
 uint8_t phase, have_cur, last_pts_valid;
 uint32_t last_pts, seg_size;
 struct pgs_index_entry cur;
 uint32_t segments, entries, resyncs, pts_backwards, bad_pcs;
 uint64_t resync_bytes;
 uint64_t seen_end;          /* end of the furthest bytes actually supplied */
 /* appended: how the file ended and what it holds */
 uint8_t end;                /* enum pgs_scan_end, PGS_END_NONE while scanning */
 uint8_t damaged;            /* sticky: a set flushed without its END, or any resync */
 uint32_t usable;            /* display sets complete (END seen) that draw at least one object */
};
/* How the scan ended. CLEAN: end of file exactly at a segment boundary. TRUNCATED: inside a header, a PCS
 * or a segment body, or a segment that claims bytes past the end. RESYNC: while resynchronising. */
enum pgs_scan_end { PGS_END_NONE = 0, PGS_END_CLEAN, PGS_END_TRUNCATED, PGS_END_RESYNC };
#define PGS_SCAN_WINDOW 4096u
PGS_API void pgs_scan_init(struct pgs_scanner *s, uint64_t start_offset);
/* Bytes the scanner wants next and where; 0 when the scan has finished. */
PGS_API uint32_t pgs_scan_want(const struct pgs_scanner *s, uint64_t *offset);
/* Supply the bytes read at that offset; len < want means end of file.
 * Returns 1 with *out filled when a display set entry is complete. */
PGS_API int pgs_scan_feed(struct pgs_scanner *s, const uint8_t *data, size_t len,
                          struct pgs_index_entry *out);
/* Entries must be in file order with non-decreasing PTS. Returns the index of
 * the last entry with pts <= target (n if none) and sets *start to the
 * nearest entry point at or before it (decoder reset, then feed start..idx). */
PGS_API size_t pgs_index_find(const struct pgs_index_entry *e, size_t n, uint32_t target,
                              size_t *start);

/* --------------------------------------------------------------- decoder */
struct pgs_object_info {
 uint16_t object_id, x, y;
 uint8_t window_id, forced, cropped, drawn;
 struct pgs_rect crop;       /* in object pixels, when cropped */
 struct pgs_rect area;       /* canvas pixels written; w=h=0 when not drawn */
};
struct pgs_window_info { uint8_t id; struct pgs_rect r; };

struct pgs_frame {
 uint32_t serial;            /* increments for every frame produced */
 uint32_t pts;               /* PCS PTS, 90 kHz */
 uint16_t width, height;     /* PCS video size, <= 1920x1080 */
 uint32_t stride;            /* canvas bytes per row */
 uint8_t *pixels;            /* LUT8; outside drawn areas = PGS_CLEAR_INDEX */
 struct pgs_ycbcra palette[256]; /* active palette; entry 0xff forced transparent */
 struct pgs_rect dirty[PGS_MAX_DIRTY]; /* canvas areas whose look may have changed */
 uint8_t dirty_count;
 uint8_t pixels_changed;     /* 0 for palette-only updates */
 uint8_t palette_changed;
 uint8_t size_changed;       /* width/height changed: redraw everything */
 uint8_t empty;              /* nothing drawn */
 uint8_t forced;             /* a composition object carries the forced flag */
 uint8_t composition_state, palette_id;
 uint8_t frame_rate;         /* PCS frame_rate code: 0x10 23.976, 0x20 24, 0x30 25, 0x40 29.97, 0x60 50, 0x70 59.94 (content, a hint only) */
 uint16_t composition_number;
 uint8_t object_count, window_count;
 struct pgs_object_info objects[PGS_MAX_COMP_OBJECTS];
 struct pgs_window_info windows[PGS_MAX_WINDOWS];
};

struct pgs_stats {
 uint32_t segments, display_sets, frames, ignored_segments;
 uint32_t ds_incomplete, ds_skipped, canvas_rejected;
 uint32_t objects_decoded, objects_invalid, objects_missing, objects_dropped;
 uint32_t objects_evicted, fragments_orphaned, windows_missing, palette_ff_opaque;
 uint32_t rle_short, rle_trailing, comp_objects_clamped, windows_clamped;
 uint32_t objects_short_declared;   /* accepted with fewer bytes than declared, all rows present */
};

struct pgs_obj_slot {
 uint32_t off, cap, len, expect;
 uint32_t age;                 /* last stored or drawn; oldest unreferenced is evicted first */
 uint16_t id, w, h;
 uint8_t used, version, complete, valid, bad;
};
struct pgs_comp {
 uint16_t object_id, x, y;
 uint8_t window_id, flags;
 struct pgs_rect crop;
};
struct pgs_pcs {
 uint32_t pts;
 uint16_t width, height, number;
 uint8_t state, palette_update, palette_id, count, frame_rate;
 struct pgs_comp obj[PGS_MAX_COMP_OBJECTS];
};

struct pgs_decoder {
 uint8_t *canvas;
 uint32_t stride, canvas_rows;
 uint8_t *arena;
 uint32_t arena_cap, arena_used;
 unsigned options;
 uint16_t width, height;
 uint8_t in_ds, skip_ds, ods_active, ods_slot, window_count, prev_count;
 uint8_t pds_seen;              /* palette ids defined by a PDS in this display set */
 uint32_t age;
 struct pgs_pcs pcs, shown;
 struct pgs_window_info windows[PGS_MAX_WINDOWS];
 struct pgs_rect prev_area[PGS_MAX_COMP_OBJECTS];
 struct pgs_obj_slot objects[PGS_MAX_OBJECTS];
 struct pgs_ycbcra palettes[PGS_MAX_PALETTES][256];
 struct pgs_frame frame;
 struct pgs_stats stats;
};

/* canvas: stride*1080 bytes or more (stride >= 1920), any alignment. The
 * decoder writes only rows < 1080 and columns < 1920 of it. arena: encoded
 * object store, >= PGS_MIN_ARENA (PGS_RECOMMENDED_ARENA suggested). Both stay
 * owned by the caller and must outlive the decoder. */
PGS_API int pgs_decoder_init(struct pgs_decoder *d, uint8_t *canvas, size_t canvas_size,
                             uint32_t stride, uint8_t *arena, size_t arena_size,
                             unsigned options);
/* Forget all epoch state (after a seek). The returned frame is empty, with
 * the previously drawn areas as dirty rectangles. */
PGS_API const struct pgs_frame *pgs_decoder_reset(struct pgs_decoder *d);
PGS_API int pgs_decoder_segment(struct pgs_decoder *d, const struct pgs_segment *s);
PGS_API const struct pgs_frame *pgs_decoder_frame(const struct pgs_decoder *d);

/* ------------------------------------------------------------- colour */
/* Limited-range YCbCr to straight-alpha 0xAARRGGBB. */
PGS_API uint32_t pgs_ycbcra_to_argb32(struct pgs_ycbcra c, int matrix);
PGS_API void pgs_palette_to_argb32(const struct pgs_ycbcra *palette, uint32_t *argb, int matrix);
/* BT.601 for SD canvases (height <= 576), BT.709 otherwise. */
PGS_API int pgs_matrix_for_size(uint16_t width, uint16_t height);

#endif
