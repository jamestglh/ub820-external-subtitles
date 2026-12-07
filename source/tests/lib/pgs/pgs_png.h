/* Tiny uncompressed (stored-deflate) RGBA PNG writer for test output. */
#ifndef UB_TEST_PGS_PNG_H
#define UB_TEST_PGS_PNG_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t png_crc_table[256];
static void png_crc_init(void) {
 uint32_t n, c, k;
 for (n = 0; n < 256; n++) {
  for (c = n, k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
  png_crc_table[n] = c;
 }
}
static uint32_t png_crc(uint32_t c, const uint8_t *p, size_t n) {
 while (n--) c = png_crc_table[(c ^ *p++) & 0xff] ^ (c >> 8);
 return c;
}
static void png_be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void png_chunk(FILE *f, const char *type, const uint8_t *data, size_t n) {
 uint8_t b[8];
 uint32_t c;
 png_be32(b, (uint32_t)n);
 fwrite(b, 1, 4, f);
 fwrite(type, 1, 4, f);
 if (n) fwrite(data, 1, n, f);
 c = png_crc(0xffffffffu, (const uint8_t *)type, 4);
 c = png_crc(c, data, n) ^ 0xffffffffu;
 png_be32(b, c);
 fwrite(b, 1, 4, f);
}
/* argb: 0xAARRGGBB, w*h pixels, row-major. Returns 0 on success. */
static int png_write_argb(const char *path, const uint32_t *argb, unsigned w, unsigned h) {
 size_t raw_n = (size_t)h * (1 + 4 * (size_t)w), blocks = raw_n / 65535 + 1, z_n = 2 + raw_n + 5 * blocks + 4, i, o = 0;
 uint8_t *raw = malloc(raw_n), *z = malloc(z_n), hdr[13];
 uint32_t a = 1, b = 0;
 FILE *f;
 unsigned x, y;
 if (!raw || !z) { free(raw); free(z); return -1; }
 if (!png_crc_table[1]) png_crc_init();
 for (y = 0; y < h; y++) {
  uint8_t *r = raw + (size_t)y * (1 + 4 * (size_t)w);
  *r++ = 0;
  for (x = 0; x < w; x++) {
   uint32_t p = argb[(size_t)y * w + x];
   *r++ = p >> 16; *r++ = p >> 8; *r++ = p; *r++ = p >> 24;
  }
 }
 z[o++] = 0x78; z[o++] = 0x01;
 for (i = 0; i < raw_n || i == 0;) {
  size_t n = raw_n - i > 65535 ? 65535 : raw_n - i;
  z[o++] = i + n == raw_n;
  z[o++] = n & 0xff; z[o++] = n >> 8; z[o++] = ~n & 0xff; z[o++] = (~n >> 8) & 0xff;
  memcpy(z + o, raw + i, n);
  o += n;
  i += n;
  if (!n) break;
 }
 for (i = 0; i < raw_n; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
 png_be32(z + o, (b << 16) | a);
 o += 4;
 png_be32(hdr, w); png_be32(hdr + 4, h);
 hdr[8] = 8; hdr[9] = 6; hdr[10] = 0; hdr[11] = 0; hdr[12] = 0;
 f = fopen(path, "wb");
 if (!f) { free(raw); free(z); return -1; }
 fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
 png_chunk(f, "IHDR", hdr, 13);
 png_chunk(f, "IDAT", z, o);
 png_chunk(f, "IEND", 0, 0);
 free(raw);
 free(z);
 return fclose(f) ? -1 : 0;
}
#endif
