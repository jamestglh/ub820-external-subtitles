/* The bounded JSON writer of engage ctl dump (bus.h, diagnostics). It renders the whole text
 * every time and keeps only the bytes of one window, so a page of any size needs no buffer
 * beyond the page; the FNV-1a hash of the whole text is the page walk's revision (equal text,
 * equal revision). Keys come out in call order; strings are escaped; no allocation. */
#include "platform/bus/frame.h"
#include "platform/bus/sys.h"

void ub_bus_json_init(struct ub_bus_json *j, uint8_t *buf, uint32_t start, uint32_t cap) {
 memset(j, 0, sizeof *j);
 j->buf = buf; j->start = start; j->cap = cap; j->hash = 2166136261u; j->first[0] = 1;
}
static void put(struct ub_bus_json *j, char c) {
 j->hash = (j->hash ^ (uint8_t)c) * 16777619u;
 if (j->pos >= j->start && j->pos - j->start < j->cap) j->buf[j->pos - j->start] = (uint8_t)c;
 j->pos++;
}
void ub_bus_json_raw(struct ub_bus_json *j, const char *s) { while (*s) put(j, *s++); }
static void string(struct ub_bus_json *j, const char *s) {
 static const char hex[] = "0123456789abcdef";
 put(j, '"');
 for (; *s; s++) {
  uint8_t c = (uint8_t)*s;
  if (c == '"' || c == '\\') { put(j, '\\'); put(j, (char)c); }
  else if (c < 0x20u) { ub_bus_json_raw(j, "\\u00"); put(j, hex[c >> 4]); put(j, hex[c & 15u]); }
  else put(j, (char)c);
 }
 put(j, '"');
}
/* a comma between members, then "key": inside an object */
static void member(struct ub_bus_json *j, const char *key) {
 if (!j->first[j->depth]) put(j, ',');
 j->first[j->depth] = 0;
 if (key && !j->array[j->depth]) { string(j, key); put(j, ':'); }
}
static void nest(struct ub_bus_json *j, const char *key, char c, int array) {
 member(j, key);
 put(j, c);
 if (j->depth + 1u < UB_BUS_JSON_DEPTH) { j->depth++; j->first[j->depth] = 1; j->array[j->depth] = (uint8_t)array; }
}
void ub_bus_json_begin(struct ub_bus_json *j, const char *key) { nest(j, key, '{', 0); }
void ub_bus_json_array(struct ub_bus_json *j, const char *key) { nest(j, key, '[', 1); }
void ub_bus_json_end(struct ub_bus_json *j) {
 put(j, j->array[j->depth] ? ']' : '}');
 if (j->depth) j->depth--;
}
void ub_bus_json_u32(struct ub_bus_json *j, const char *key, uint32_t v) { char d[12]; member(j, key); ub_bus_dec32(d, v); ub_bus_json_raw(j, d); }
void ub_bus_json_u64(struct ub_bus_json *j, const char *key, uint64_t v) { char d[24]; member(j, key); ub_bus_dec64(d, v); ub_bus_json_raw(j, d); }
void ub_bus_json_i32(struct ub_bus_json *j, const char *key, int32_t v) {
 char d[12]; member(j, key);
 if (v < 0) { put(j, '-'); ub_bus_dec32(d, (uint32_t)-(int64_t)v); } else ub_bus_dec32(d, (uint32_t)v);
 ub_bus_json_raw(j, d);
}
void ub_bus_json_bool(struct ub_bus_json *j, const char *key, int v) { member(j, key); ub_bus_json_raw(j, v ? "true" : "false"); }
void ub_bus_json_str(struct ub_bus_json *j, const char *key, const char *v) {
 member(j, key);
 if (v) string(j, v); else ub_bus_json_raw(j, "null");
}
void ub_bus_json_value(struct ub_bus_json *j, const char *key, const char *json) { member(j, key); ub_bus_json_raw(j, json); }
