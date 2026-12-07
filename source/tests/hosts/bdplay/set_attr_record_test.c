/* set_attr_record.h: the player's Set_Attr records exactly as apl_meda_bdplay builds them:
 * each partial record changes only its field; the whole
 * record (selector 0, at Open) changes all; unknown selectors and a sync outside play_dat's
 * signed byte are refused; the sync is read only from a record that carries one. */
#include "features/subtitles/model/set_attr_record.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { printf("set_attr_record_test FAILED: %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
static int same(const int32_t *a, int32_t s, int32_t c, int32_t p, int32_t z, int32_t y) { return a[0] == s && a[1] == c && a[2] == p && a[3] == z && a[4] == y; }
int main(void) {
 int32_t cur[5] = {0, 0, 8, 2, -3}, sync = 99;
 /* the three call sites: 0x18656 (0x185e0: 1, 3, 4), 0x18922 (Position: 2), 0x18992 (Open: 0) */
 const int32_t code[5] = {1, 1, 0, 0, 0}, size[5] = {3, 0, 0, 1, 0}, sy[5] = {4, 0, 0, 0, 5}, pos[5] = {2, 0, -12, 0, 0}, open[5] = {0, 0, 4, 0, 0};
 CHECK(!ub_attr_merge(cur, code) && same(cur, 0, 1, 8, 2, -3));          /* Character Code: only the code */
 CHECK(!ub_attr_merge(cur, size) && same(cur, 0, 1, 8, 1, -3));          /* Size: only the size */
 CHECK(!ub_attr_merge(cur, pos) && same(cur, 0, 1, -12, 1, -3));         /* Position: only the position */
 CHECK(!ub_attr_merge(cur, sy) && same(cur, 0, 1, -12, 1, 5));           /* Synchronization: only the sync */
 CHECK(!ub_attr_merge(cur, open) && same(cur, 0, 0, 4, 0, 0));           /* Open: the whole record */
 /* the sync only from records that carry one */
 CHECK(!ub_attr_sync(code, &sync) && !ub_attr_sync(size, &sync) && !ub_attr_sync(pos, &sync) && sync == 99);
 CHECK(ub_attr_sync(sy, &sync) && sync == 5 && ub_attr_sync(open, &sync) && sync == 0);
 /* refused, cur unchanged: unknown selectors, a sync out of range, no record */
 {
  const int32_t s5[5] = {5, 1, 1, 1, 1}, neg[5] = {-1, 1, 1, 1, 1}, far4[5] = {4, 0, 0, 0, 31}, far0[5] = {0, 0, 0, 0, -31}, farp[5] = {2, 0, 33, 0, 0};
  const int32_t far3[5] = {3, 0, 99, 2, 999};   /* fields the record does not carry are not read, not even checked */
  int32_t keep[5];
  memcpy(keep, cur, sizeof keep);
  CHECK(ub_attr_merge(cur, s5) && ub_attr_merge(cur, neg) && ub_attr_merge(cur, far4) && ub_attr_merge(cur, far0) && ub_attr_merge(cur, farp) && ub_attr_merge(cur, 0));
  CHECK(!memcmp(keep, cur, sizeof keep) && !ub_attr_sync(far4, &sync) && !ub_attr_sync(0, &sync));
  CHECK(!ub_attr_merge(cur, far3) && same(cur, 0, 0, 4, 2, 0));
 }
 printf("set_attr_record_test passed: Character Code, Size, Position, Synchronization each alone; Open whole; unknown selectors and positions and syncs beyond stock's bounds refused\n");
 return 0;
}
