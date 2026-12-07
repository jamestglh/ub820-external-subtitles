/* Large documents on the bus (the blob lane).
 *
 * A bus frame carries at most 4072 body bytes and a mutation at most 1024.
 * A document larger than that (a style look of up to 64 KiB, the room's
 * preview snapshot) travels as an immutable file in UB_BUS_BLOB_DIR, and the
 * bus message carries its ub_bus_blob_ref. The file is owned by its publisher:
 *
 *   name     <publisher pid>.<publisher birth32>.<sha256 hex>, 0600, written
 *            under <dir>/.tmp-<pid>.<birth32>-<n> and renamed into place;
 *   refcount the publisher keeps one in-process count per (sha256, size),
 *            owned by its bus handling thread (owner-asserted like every
 *            endpoint). put() of content it already holds only increments the
 *            count (no second file, no extra slot); drop() decrements and
 *            unlinks only at zero. Equal documents therefore share one file
 *            safely: style.cfg == style.yours.cfg after "Save as Your style";
 *            a room PREVIEW and a STYLE_SAVE of the same look;
 *   reader   knows the publisher (the authenticated peer of the session or of
 *            the topic's server) and opens that name with strict checks;
 *   handoff  a mutation's receiver reads the whole document before it answers;
 *            the publisher drops its reference once the referencing ticket is
 *            final (any state but QUEUED/SENT/UNKNOWN-admission). A topic's
 *            publisher holds a reference while the topic names the document
 *            and drops it after a newer snapshot replaced it; a reader that
 *            finds it gone waits for the next event (level-triggered);
 *   crash    engage removes the files and temporaries of every publisher
 *            incarnation that ub_bus_proc_birth() confirms gone (inconclusive:
 *            kept), including its own previous incarnation's at start.
 * No age-based sweep: nothing is deleted while its publisher may still need it.
 */
#ifndef UB_BUS_BLOB_H
#define UB_BUS_BLOB_H
#include <stdint.h>
#include "platform/bus/bus.h"

#define UB_BUS_BLOB_DIR       UB_BUS_ROOT "/blob"   /* 0700, created by engage */
#define UB_BUS_BLOB_MAX       65536u
#define UB_BUS_BLOB_LIVE_MAX  8u   /* distinct documents one publisher holds at once (<= 512 KiB) */

static inline int ub_bus_blob_none(const struct ub_bus_blob_ref *r) {
 uint8_t any = 0; for (unsigned i = 0; i < 32u; i++) any |= r->sha256[i];
 return !r->size && !any && !r->reserved;
}
/* Publisher (its handling thread only). 0 and *ref set: a new file, or one more
 * reference to a document it already holds. -1: error, size 0 or above
 * UB_BUS_BLOB_MAX, or UB_BUS_BLOB_LIVE_MAX distinct documents already held. */
int  ub_bus_blob_put(const void *data, uint32_t size, struct ub_bus_blob_ref *ref);
/* Drops one reference; the file is unlinked when the count reaches zero. A ref
 * the publisher does not hold is ignored (logged). */
void ub_bus_blob_drop(const struct ub_bus_blob_ref *ref);
/* Reader. Refuses (-1) a ref with reserved != 0, size 0, size > UB_BUS_BLOB_MAX
 * or size > cap; opens with O_NOFOLLOW; refuses anything but a regular file of
 * its uid with mode exactly 0600 and st_size == ref->size; reads it whole and
 * checks SHA-256. Returns ref->size on success. */
int32_t ub_bus_blob_get(const struct ub_bus_peer *publisher, const struct ub_bus_blob_ref *ref,
                        void *buf, uint32_t cap);
/* engage only: remove files and .tmp- temporaries of publisher incarnations
 * confirmed gone. */
void ub_bus_blob_reap(void);
#endif
