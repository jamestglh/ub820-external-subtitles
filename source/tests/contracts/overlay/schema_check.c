/* The frozen style schema (lib/subtext/include/ub_subtext_schema.h) expands to exactly
 * libubsubtext's table (lib/subtext/src/st_style.c) and to the room model's names, types,
 * limits and Classic values (features/subtitles/model/room_model.h). Run by
 * tests/run_tests.py (unit schema_check, linked with st_style.c, st_cfg.c and st_heap.c
 * as room_model_test is). */
#include <stdio.h>
#include <string.h>
#include "lib/subtext/include/ub_subtext_schema.h"
#include "lib/subtext/src/st_internal.h"
#include "features/subtitles/model/room_model.h"

struct row { const char *name; int type; int32_t min, max; const char *enums; int32_t def; };
#define ROW(ID, name, type, min, max, enums, def) { name, UB_ST_T_##type, min, max, enums, def },
static const struct row schema[] = { UB_ST_SCHEMA(ROW) };
#define SAME_ID(ID, name, type, min, max, enums, def) _Static_assert((int)UB_ST_K_##ID == (int)ST_K_##ID, #ID);
UB_ST_SCHEMA(SAME_ID)
_Static_assert((int)UB_ST_KEYS == (int)ST_STYLE_KEYS && (int)UB_ST_KEYS == (int)RM_KEYS, "45 keys everywhere");
_Static_assert((int)UB_ST_T_LEN == (int)ST_V_LEN && (int)UB_ST_T_LEN == (int)RK_LEN && (int)UB_ST_T_FAMILY == (int)ST_V_FAMILY && (int)UB_ST_T_FAMILY == (int)RK_FAMILY, "types");
_Static_assert(UB_ST_CLASSIC_MAX_LINES == ST_CLASSIC_MAX_LINES, "max lines");

static int same_str(const char *a, const char *b) { return (!a && !b) || (a && b && !strcmp(a, b)); }
int main(void) {
 unsigned i, bad = 0;
 for (i = 0; i < UB_ST_KEYS; i++) {
  const struct row *s = &schema[i];
  const struct st_style_key *l = &st_style_keys[i];
  const struct rm_key *r = &rm_keys[i];
  if (!same_str(s->name, l->name) || s->type != l->type || s->min != l->min || s->max != l->max || !same_str(s->enums, l->enums) || s->def != l->def) {
   printf("libubsubtext differs at %u (%s)\n", i, s->name); bad++;
  }
  if (!same_str(s->name, r->name) || s->type != r->kind || s->min != r->min || s->max != r->max || !same_str(s->enums, r->enums) || s->def != r->def) {
   printf("room model differs at %u (%s)\n", i, s->name); bad++;
  }
 }
 if (strcmp(UB_ST_CLASSIC_FAMILY, RM_CLASSIC_FAMILY)) { printf("Classic family differs\n"); bad++; }
 printf(bad ? "schema_check FAILED: %u differences\n" : "schema_check passed (45 keys identical in both consumers)%.0u\n", bad);
 return bad != 0;
}
