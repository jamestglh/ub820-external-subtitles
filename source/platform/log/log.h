#ifndef UB_LOG_H
#define UB_LOG_H
/* The one RAM log on tmpfs, for engage, its modules and
 * every process Helper runs code in.
 *
 * Shape. Every line is "<sec>.<tenth> <channel>: <body>\n" (CLOCK_MONOTONIC), at most UB_LOG_LINE_MAX
 * bytes, appended by path: open(O_APPEND), one write(), close. No lock and no buffer: on tmpfs an
 * O_APPEND write copies the whole line under the inode lock, so lines of different processes
 * interleave only at line boundaries. A line is lost only on a failed or short write (counted per
 * process, ub_log_lost) or when its writer stalls between its open and its write across two
 * rotations (its inode is then unlinked).
 *
 * Channels. A channel is the name after the stamp: engage's modules use their module id through
 * ub_log (level-gated), every other writer names its channel itself (ub_log_line, ub_log_channel,
 * whatever the level). A producer that formats its own records (the subtitle engines' legacy
 * formatters, whose bytes log analysers read) hands them to ub_log_channel, which gives every
 * physical line its own envelope, so a byte-level demux (keep the lines of one channel, strip
 * exactly the envelope) gives back the producer's bytes unchanged.
 *
 * Segments. engage is the log's owner (ub_log_open): after its own appends and once per tick it
 * reads the current segment's size (fstat) and, above UB_LOG_SEGMENT, renames it to UB_LOG_PREV
 * (atomically replacing the older predecessor) and appends its identity line with the next segment
 * number to the new segment. Nothing is truncated under a writer. RAM: two segments plus one tick of
 * burst. Every identity line ends "pid <pid> seg <r>": a reader tells an engage restart (pid
 * changes, seg 0) from a segment it missed (seg jumps).
 */
#include <stdarg.h>
#include <stddef.h>
#ifndef UB_LOG_FILE
#define UB_LOG_FILE "/tmp/ub820_submenu.log"
#endif
/* The one predecessor segment (the current and one previous segment). */
#define UB_LOG_PREV UB_LOG_FILE ".0"
#ifndef UB_LOG_SEGMENT
#define UB_LOG_SEGMENT (512*1024)
#endif
#define UB_LOG_LINE_MAX 512
/* The body of every identity line begins so (the channel is "core"). */
#define UB_LOG_IDENTITY "UB820 Helper "
enum { UB_ALWAYS=0, UB_INFO=1, UB_DEBUG=2 };
/* Created by another process (crash reporter, ssh guard) to have the log
 * module save the log to the stick at once (save=always). */
#define UB_LOG_URGENT "/tmp/ub820_log.urgent"

/* ---- the primitive (line.c): any process, no state but the lost-line counter ------------------- */
/* One line on channel: the formatted body (trailing newlines dropped, cut to the line limit). 0, or
 * -1 when it was lost (counted). errno is kept. */
int ub_log_line(const char *channel,const char *fmt,...) __attribute__((format(printf,2,3)));
int ub_log_vline(const char *channel,const char *fmt,va_list ap);
/* One record a producer formatted itself (len bytes, one or more physical lines; a last line
 * without '\n' gets one): every physical line gets the envelope of channel, nothing else changes.
 * A physical line longer than the line limit leaves room for its envelope and is cut there (the
 * engines' formatters stay well below it). Its lines go in as few write()s as fit 1 KiB, each
 * write() whole lines. 0, or -1 when any line was lost (counted). errno is kept. */
int ub_log_channel(const char *channel,const char *record,size_t len);
/* A payload process's identity line, once per payload at its first Helper code
 * path: "<proc>[<pid>]: Helper <version> build 0x<build_id> payload <payload>" (the caller passes
 * generated/build_info.h's UB_HELPER_VERSION and UB_BUILD_ID). 0, or -1 when lost. errno is kept. */
int ub_log_payload_identity(const char *proc,const char *payload,const char *version,unsigned build_id);
/* This process's lost lines (failed or short writes) since it started. */
unsigned ub_log_lost(void);
/* The envelope "<sec>.<tenth> <channel>: " for now into out (cap >= 64): its length, or -1. */
int ub_log_envelope(char *out,size_t cap,const char *channel);
/* The primitive's append: bytes (whole lines) with one open, one write, one close; measure (may be
 * 0) runs on the open descriptor after the write. 0, or -1 counted as lost. For log.c. */
int ub_log_append(const char *bytes,size_t len,void (*measure)(int fd,void *ctx),void *ctx);

/* ---- engage (log.c) ----------------------------------------------------------------------------- */
extern int ub_log_level;
/* engage's modules: a line on channel module ("core" for 0) when level is within ub_log_level or is
 * UB_ALWAYS. In the owner it may rotate the log afterwards. */
void ub_log(const char *module,int level,const char *format,...) __attribute__((format(printf,3,4)));
/* The owner (engage): appends to the log from now on as its owner (rotation, stderr). */
void ub_log_open(void);
/* The owner's identity body (UB_LOG_IDENTITY ..., ending "pid <pid>"): written now as this segment's
 * identity line, and after every rotation. */
void ub_log_identity_set(const char *identity);
/* The owner's tick: rotates when the current segment is above UB_LOG_SEGMENT. */
void ub_log_tick(void);
/* The owner's current segment number (0 at start, +1 per rotation). */
unsigned ub_log_segment(void);
/* Another process (crash reporter): points its stderr at the log for stray library output only;
 * Helper's own lines always go by path. Never rotates. */
void ub_log_attach(void);

/* ---- the saved copy (log.c) ---------------------------------------------------------------------- */
/* What a snapshot read: both segments as it opened them (inode, size; size -1 for an absent one)
 * for a change test by (ino, size) of each, and the bytes written. */
struct ub_log_snap { unsigned long long ino,prev_ino; long long size,prev_size; unsigned long long bytes; int identity_added; };
/* Writes the newest bytes of the log to out, at most budget (>= 2 * UB_LOG_LINE_MAX): the current
 * segment opened first, then UB_LOG_PREV (the same inode twice is one segment: a rotation between
 * the two opens), each read up to its size at its open; all of the current segment (its newest
 * budget bytes when larger, and then nothing of the predecessor), else the newest part of the
 * predecessor that fills the rest, in file order, each part starting at a line. When no identity line of this owner is in what was kept,
 * the owner's current one goes first (the parts then chosen within the budget less that line).
 * 0, or -1 (nothing readable, a segment not readable up to its size, or out failed). */
int ub_log_snapshot(int out,unsigned long long budget,struct ub_log_snap *snap);
#endif
