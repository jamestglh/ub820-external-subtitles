/* Accounted heap with a hard cap. Each block carries a 16-byte header with its size,
 * so st_free needs no size argument and accounting cannot drift. A shrinking realloc
 * keeps the block (and its charge): the library frees rather than shrinks. */
#include "st_internal.h"
#include <stdlib.h>
#include <string.h>

#define ST_HDR ST_HEAP_HDR

void *st_alloc(struct st_heap *h, size_t n) {
 unsigned char *p;
 if (!h || n > (size_t)0x7fffffff - ST_HDR || n + ST_HDR > (size_t)(h->cap - h->used)) return 0;
 p = calloc(1, n + ST_HDR);
 if (!p) return 0;
 memcpy(p, &n, sizeof n);
 h->used += (uint32_t)(n + ST_HDR);
 if (h->used > h->peak) h->peak = h->used;
 return p + ST_HDR;
}

void st_free(struct st_heap *h, void *v) {
 unsigned char *p = v;
 size_t n;
 if (!p || !h) return;
 p -= ST_HDR;
 memcpy(&n, p, sizeof n);
 h->used -= (uint32_t)(n + ST_HDR);
 free(p);
}

void *st_realloc(struct st_heap *h, void *v, size_t n) {
 unsigned char *p = v, *q;
 size_t old;
 if (!h) return 0;
 if (!p) return st_alloc(h, n);
 memcpy(&old, p - ST_HDR, sizeof old);
 if (n <= old) return v;
 q = st_alloc(h, n);
 if (!q) return 0;
 memcpy(q, p, old);
 st_free(h, p);
 return q;
}

size_t st_block_size(const void *v) {
 size_t n = 0;
 if (v) memcpy(&n, (const unsigned char *)v - ST_HDR, sizeof n);
 return n;
}
