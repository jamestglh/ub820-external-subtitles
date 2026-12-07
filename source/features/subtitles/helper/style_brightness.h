/* GREEN's saved brightness in the subtitle look (Subtitle Configurator): a brightness saved with GREEN in External Subtitles is the
 * brightness of the profile TEXT showed the edit in: text.brightness in
 * [style] for SDR (or an unknown output), [style.hdr] for HDR, [style.dv]
 * for DV. bdplay names that scope in its STYLE_GREEN_COMMIT (style_wire.h); a save
 * that is not a TEXT edit (PGS) leaves the look alone. The first GREEN in HDR thus creates the HDR override (the owner's
 * "dynamic adjustment"). Only for TEXT (text_renderer shadow or own): the
 * native engine draws with play_dat's level, which the native save already
 * holds.
 *
 * ub_style_brightness_doc() is the pure edit (the room's own document model,
 * features/subtitles/model/room_model.h, so comments, order and every other key survive);
 * style_green_request() makes it a new generation of the look in the style owner
 * (style_owner.h), staged like a room save: in effect at once (the engine reloads on the new
 * generation), on the stick with the look's next flush. A room draft based before it gets it back
 * in the style owner's prepare, computed in RAM. Included by module.c
 * before style_owner.h. */
#ifndef UB_STYLE_BRIGHTNESS_H
#define UB_STYLE_BRIGHTNESS_H
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "features/subtitles/model/room_model.h"

/* The one document parser of the helper's side (the room's, room_model.h): GREEN's edit below and
 * the style owner's check of every document it stages (style_owner.h) parse into this one buffer,
 * one at a time on engage's thread. */
static struct rm_doc ub_style_rm_doc;
/* in[0..n) (n 0: no look saved: Classic) with text.brightness = pct% in scope,
 * serialized to out. 0 ok, else the document model's refusal. */
static int ub_style_brightness_doc(const char *in, uint32_t n, unsigned scope, unsigned pct, char *out, uint32_t cap, uint32_t *used) {
 struct rm_doc *d = &ub_style_rm_doc;
 char v[8];
 int k = rm_key_find("text.brightness", 15), rc;
 if (k < 0 || pct > 100) return -1;
 if ((rc = rm_doc_parse(d, in, n))) return rc;
 snprintf(v, sizeof v, "%u%%", pct);
 if (rm_set_text(d, scope, (uint32_t)k, v)) return -1;
 return rm_doc_serialize(d, out, cap, used);
}
#ifdef UB_STYLE_BRIGHTNESS_GLUE
/* pct into the document doc[0..*n) in place (at most UB_STYLE_DOC_MAX bytes). 0 done, -1 the document
 * model cannot take it (over RM_DOC_BYTES, a refusal, or a result the room would not open again: the
 * edit can add a section and a line to a document at the limits): nothing changed. */
static int style_brightness_doc_apply(uint8_t *doc, uint32_t *n, uint32_t scope, uint32_t pct) {
 static char out[RM_DOC_BYTES];
 uint32_t used = 0;
 if (*n > RM_DOC_BYTES || ub_style_brightness_doc((const char *)doc, *n, scope, pct, out, sizeof out, &used) ||
     rm_doc_parse(&ub_style_rm_doc, out, used) != RM_DOC_OK) return -1;
 memcpy(doc, out, used); *n = used;
 return 0;
}
#endif
#endif
