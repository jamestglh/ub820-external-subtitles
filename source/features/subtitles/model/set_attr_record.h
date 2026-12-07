/* The player's ESL_Set_Attr record as Helper's own engines (PGS, TEXT own and
 * shadow) must read it. Stock firmware, apl_meda_bdplay, every caller of
 * 0x143c0:
 *
 *   [0] selector  [1] character code  [2] -position  [3] size  [4] sync (s)
 *
 *   selector 0  the whole record, from play_dat (0x1894c, call 0x18992:
 *               after a file is opened);
 *   selector 1, 3, 4  OPTIONS Character Code, Size, Synchronization
 *               (0x185e0, call 0x18656);
 *   selector 2  OPTIONS Position (from 0x12fe8 through the function at
 *               0x18730, which zeroes the record at 0x18744; call 0x18922).
 *
 * A partial record carries only the field its selector names; its other
 * fields are zero, not values. Stock ESL reads the selector, and so do
 * Helper's engines: a reader that took every field would reset the sync of
 * PGS and TEXT to 0 at a Size, Character Code or Position change, and TEXT's
 * size and position too. The field a selector names has the selector's own index.
 * Stock ESL_Set_Attr (0x1d2ac) refuses a carried position beyond +-32 or a
 * sync beyond +-30 (rc 2) and 0x1d850 applies field i only for selector
 * 0 or i; an unknown selector changes nothing. The same rules here. */
#ifndef UB_SET_ATTR_RECORD_H
#define UB_SET_ATTR_RECORD_H
#include <stdint.h>

#define UB_ATTR_WHOLE 0
#define UB_ATTR_CODE 1
#define UB_ATTR_POSITION 2
#define UB_ATTR_SIZE 3
#define UB_ATTR_SYNC 4

/* the record carries field f (1..4) */
static inline int ub_attr_carries(const int32_t *rec, int f) { return rec[0] == UB_ATTR_WHOLE || rec[0] == f; }
/* a selector the player sends, with the position and sync it carries within stock's bounds */
static inline int ub_attr_valid(const int32_t *rec) {
 return rec && rec[0] >= UB_ATTR_WHOLE && rec[0] <= UB_ATTR_SYNC &&
        (!ub_attr_carries(rec, UB_ATTR_POSITION) || (rec[UB_ATTR_POSITION] >= -32 && rec[UB_ATTR_POSITION] <= 32)) &&
        (!ub_attr_carries(rec, UB_ATTR_SYNC) || (rec[UB_ATTR_SYNC] >= -30 && rec[UB_ATTR_SYNC] <= 30));
}
/* cur, a whole record, takes only what rec carries (and stays a whole record:
 * selector 0). 0 done, -1 not a record the player sends (cur unchanged). */
static inline int ub_attr_merge(int32_t cur[5], const int32_t *rec) {
 int f;
 if (!ub_attr_valid(rec)) return -1;
 for (f = UB_ATTR_CODE; f <= UB_ATTR_SYNC; f++) if (ub_attr_carries(rec, f)) cur[f] = rec[f];
 cur[0] = UB_ATTR_WHOLE;
 return 0;
}
/* the sync rec carries: 1 and *sync, else 0 (another field's record, or invalid) */
static inline int ub_attr_sync(const int32_t *rec, int32_t *sync) {
 if (!ub_attr_valid(rec) || !ub_attr_carries(rec, UB_ATTR_SYNC)) return 0;
 *sync = rec[UB_ATTR_SYNC];
 return 1;
}
#endif
