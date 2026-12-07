/* Every store header codec, the owned-destination rule (ub_ufs_owned) and the record grammar
 * (ufs_grammar.h: "freestanding, no division, no libc") in one freestanding PIC object (tests/run_tests.py,
 * job store_headers): no imports, no division helper. */
#include "platform/store/ufs_abi.h"
#include "platform/store/ufs_grammar.h"
#include "platform/store/store_wire.h"
int ub_check(const unsigned char *b, unsigned t, unsigned char *o, char *hex);
int ub_check(const unsigned char *b, unsigned t, unsigned char *o, char *hex) {
 struct ub_ufs_record r; struct ub_ufs_media m; struct ub_store_commit_hdr h; struct ub_store_get_hdr q;
 struct ub_store_answer_hdr a; struct ub_store_state_hdr s; struct ub_store_state_dom d[UB_STORE_D_MAX];
 int k = 0;
 k += ub_ufs_record_get(b, t, &r); ub_ufs_record_put(o, &r);
 ub_ufs_media_get(b, &m); ub_ufs_media_put(o, &m); ub_ufs_hex_put(hex, o); k += ub_ufs_hex_get(o, hex);
 k += ub_ufs_media_same(&m, &m) + ub_ufs_media_verifiable(&m) + ub_ufs_op_writes(b[0]) + (int)ub_ufs_fnv1a(b, 512);
 k += ub_ufs_owned((const char *)b);
 k += ub_store_commit_hdr_get(b, 40, 2, &h); ub_store_commit_hdr_put(o, &h);
 k += ub_store_get_hdr_get(b, 12, &q); k += ub_store_answer_hdr_get(b, 28, &a); ub_store_answer_hdr_put(o, &a);
 k += ub_store_state_get(b, 40, &s, d); ub_store_state_hdr_put(o, &s); ub_store_state_dom_put(o + 32, d);
 return k;
}
int ub_check_grammar(const unsigned char *b, unsigned n, const struct ub_ufs_gram_ctx *c, uint8_t *cls, uint8_t *verified);
int ub_check_grammar(const unsigned char *b, unsigned n, const struct ub_ufs_gram_ctx *c, uint8_t *cls, uint8_t *verified) {
 struct ub_ufs_gram g;
 int k = 0;
 ub_ufs_gram_init(&g, c, 0x0badc0deu);
 for (unsigned i = 0; i + UB_UFS_RECORD_BYTES <= n; i += UB_UFS_RECORD_BYTES) k += ub_ufs_gram_feed(&g, b + i);
 k += ub_ufs_gram_complete(&g, 1, ub_ufs_gram_exit(&g)) + ub_ufs_gram_stops(c, 0, cls[0], 0);
 ub_ufs_gram_classify(&g, 1, 0, cls, verified);
 return k;
}
