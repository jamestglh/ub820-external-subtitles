/* style_brightness.h: GREEN's saved percent in the look, through the room's own
 * document model: [style] for SDR (and an unknown output), [style.hdr] for HDR,
 * [style.dv] for DV; the rest of the file (comments, the preset, other keys and
 * sections) kept; applying it twice changes nothing more; a file the model
 * refuses is refused. */
#include "features/subtitles/helper/style_brightness.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(c) do { if (!(c)) { printf("style_brightness_test FAILED: %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
static char out[RM_DOC_BYTES], again[RM_DOC_BYTES];
static unsigned count(const char *s, const char *what) { unsigned n = 0; const char *p = s; while ((p = strstr(p, what))) { n++; p++; } return n; }
int main(void) {
 static const char look[] = "# my look\npreset = yellow\n\n[style]\noutline.width = 3px\n\n[style.hdr]\ntext.color = #FFFFFF\n";
 uint32_t used = 0, used2 = 0;
 /* no look yet (Classic): the file it makes */
 CHECK(!ub_style_brightness_doc("", 0, RM_SCOPE_BASE, 85, out, sizeof out, &used));
 out[used] = 0;
 CHECK(strstr(out, "text.brightness") && strstr(out, "85%") && !strstr(out, "[style.hdr]"));
 /* HDR: into [style.hdr] only, everything else kept */
 CHECK(!ub_style_brightness_doc(look, sizeof look - 1, RM_SCOPE_HDR, 70, out, sizeof out, &used));
 out[used] = 0;
 {
  const char *hdr = strstr(out, "[style.hdr]"), *br = strstr(out, "text.brightness");
  CHECK(hdr && br && br > hdr && count(out, "text.brightness") == 1 && strstr(out, "70%"));
  CHECK(strstr(out, "# my look") && strstr(out, "preset = yellow") && strstr(out, "outline.width") && strstr(out, "text.color"));
 }
 /* the same save again: the same file */
 CHECK(!ub_style_brightness_doc(out, used, RM_SCOPE_HDR, 70, again, sizeof again, &used2));
 CHECK(used2 == used && !memcmp(out, again, used));
 /* a new percent replaces the value in place */
 CHECK(!ub_style_brightness_doc(out, used, RM_SCOPE_HDR, 55, again, sizeof again, &used2));
 again[used2] = 0;
 CHECK(count(again, "text.brightness") == 1 && strstr(again, "55%") && !strstr(again, "70%"));
 /* DV, and out of range */
 CHECK(!ub_style_brightness_doc(look, sizeof look - 1, RM_SCOPE_DV, 100, out, sizeof out, &used));
 out[used] = 0;
 CHECK(strstr(out, "[style.dv]") && strstr(out, "100%"));
 CHECK(ub_style_brightness_doc(look, sizeof look - 1, RM_SCOPE_BASE, 101, out, sizeof out, &used));
 /* a file the model refuses (not UTF-8): refused, nothing made */
 CHECK(ub_style_brightness_doc("\xff\xfe\x01", 3, RM_SCOPE_BASE, 50, out, sizeof out, &used));
 printf("style_brightness_test passed: [style] / [style.hdr] / [style.dv] by output profile, the look kept, idempotent, refusals\n");
 return 0;
}
