/* Mask effects of the styled path: grayscale dilation by a disc
 * (outlines) and box blurs (softness, shadows), on 8-bit masks. No floating point in the
 * loops; every size is checked by the caller (st_effect_* never writes outside the given
 * planes). */
#include "st_internal.h"
#include <string.h>

/* half widths of the disc of radius r8 (1/8 px) per row offset dy = -R..R; returns R */
static int32_t disc(uint32_t r8, int32_t *hw) {
 int32_t R = (int32_t)((r8 + 7) / 8), dy;
 uint64_t rr = (uint64_t)r8 * r8;          /* (r * 8)^2 */
 for (dy = -R; dy <= R; dy++) {
  uint64_t d = (uint64_t)(dy * 8) * (uint64_t)(dy * 8);
  int32_t k = 0;
  if (d > rr) { hw[dy + R] = -1; continue; }
  while ((uint64_t)((k + 1) * 8) * (uint64_t)((k + 1) * 8) + d <= rr) k++;
  hw[dy + R] = k;
 }
 return R;
}

/* dst (dw x dh, zeroed by the caller) = src (sw x sh, placed at (pad, pad) in dst) dilated
 * by the disc of radius r8/8 px; dw = sw + 2 pad, pad >= R. tmp needs ST_DILATE_TMP(dw, r8)
 * bytes.
 * The disc is a stack of rows of half width k(dy); the row maximum over half width k grows
 * from the one over k - 1 by two compares per pixel. So each source row gives, for k = 0
 * .. R in turn, its window maximum, which is merged by max into every output row whose
 * disc row has that half width: O(R) compares per pixel, loops of independent iterations,
 * no division. */
void st_effect_dilate(const uint8_t *src, int32_t sw, int32_t sh, uint32_t r8, uint8_t *dst, int32_t dw, int32_t dh,
                      int32_t pad, uint8_t *tmp) {
 int32_t hw[2 * 64 + 1], R, sy, dy, k, x;
 uint8_t *row, *m;
 if (r8 > 8 * 64) r8 = 8 * 64;
 R = disc(r8, hw);
 if (pad < R || dw != sw + 2 * pad || dh != sh + 2 * pad) return;
 /* row: the source row placed in dw with R more zeros each side (row[-R .. dw + R)) | m (dw) */
 row = tmp + R; m = row + dw + R;
 for (sy = 0; sy < sh; sy++) {
  memset(row - R, 0, (size_t)(dw + 2 * R));
  memcpy(row + pad, src + (size_t)sy * (size_t)sw, (size_t)sw);
  memcpy(m, row, (size_t)dw);
  for (k = 0; k <= R; k++) {
   const uint8_t *lo = row - k, *hi = row + k;
   if (k) for (x = 0; x < dw; x++) { uint8_t a = lo[x] > hi[x] ? lo[x] : hi[x]; m[x] = a > m[x] ? a : m[x]; }
   for (dy = -R; dy <= R; dy++) {           /* output row sy + pad - dy sees source row sy at disc row dy */
    int32_t oy = sy + pad - dy;
    uint8_t *o;
    if (hw[dy + R] != k || oy < 0 || oy >= dh) continue;
    o = dst + (size_t)oy * (size_t)dw;
    for (x = 0; x < dw; x++) o[x] = m[x] > o[x] ? m[x] : o[x];
   }
  }
 }
}

/* In place box blurs, one horizontal and one vertical pass of radius r[i] per entry, zeros
 * outside the plane. Window sums are at most 255 * 129, so 16-bit sums are exact (and
 * differences of 16-bit prefix sums too, modulo 2^16); the output is sum * (1/n in Q16),
 * rounded. Every inner loop has independent iterations (no carried dependency except
 * the prefix sum), so the compiler can use NEON on the player.
 * - horizontal: a prefix sum of the row padded with r zeros each side, then differences;
 * - vertical: one sum per column, rows walked in memory order, reading a copy of the plane.
 * tmp: ST_BLUR_TMP(w, h) bytes, 2-byte aligned: prefix (w + 2 * 64 + 2), column sums (w), copy. */
void st_effect_blur(uint8_t *p, int32_t w, int32_t h, int32_t stride, const int32_t *r, int passes, void *tmp) {
 uint16_t *pre = tmp, *sum = pre + w + 130;
 uint8_t *cp = (uint8_t *)(sum + w);
 int32_t pass, x, y;
 if (w <= 0 || h <= 0) return;
 for (pass = 0; pass < passes; pass++) {
  int32_t q = r[pass] < 0 ? 0 : r[pass] > 64 ? 64 : r[pass], n = 2 * q + 1;
  uint32_t inv = (uint32_t)((65536u + (uint32_t)n / 2) / (uint32_t)n);   /* 1/n in Q16, rounded */
  if (!q) continue;
  for (y = 0; y < h; y++) {                /* horizontal */
   uint8_t *row = p + (size_t)y * (size_t)stride;
   uint16_t acc = 0;
   for (x = 0; x <= q; x++) pre[x] = 0;    /* pre[i]: sum of padded[0 .. i - 1], padded = q zeros, row, q zeros */
   for (x = 0; x < w; x++) { acc = (uint16_t)(acc + row[x]); pre[q + 1 + x] = acc; }
   for (x = 0; x < q; x++) pre[q + 1 + w + x] = acc;
   for (x = 0; x < w; x++) row[x] = (uint8_t)(((uint32_t)(uint16_t)(pre[x + n] - pre[x]) * inv + 32768u) >> 16);
  }
  for (y = 0; y < h; y++) memcpy(cp + (size_t)y * (size_t)w, p + (size_t)y * (size_t)stride, (size_t)w);
  memset(sum, 0, 2u * (size_t)w);          /* vertical */
  for (y = 0; y < q && y < h; y++) {
   const uint8_t *in = cp + (size_t)y * (size_t)w;
   for (x = 0; x < w; x++) sum[x] = (uint16_t)(sum[x] + in[x]);
  }
  for (y = 0; y < h; y++) {
   uint8_t *row = p + (size_t)y * (size_t)stride;
   if (y + q < h) { const uint8_t *in = cp + (size_t)(y + q) * (size_t)w; for (x = 0; x < w; x++) sum[x] = (uint16_t)(sum[x] + in[x]); }
   for (x = 0; x < w; x++) row[x] = (uint8_t)(((uint32_t)sum[x] * inv + 32768u) >> 16);
   if (y - q >= 0) { const uint8_t *out = cp + (size_t)(y - q) * (size_t)w; for (x = 0; x < w; x++) sum[x] = (uint16_t)(sum[x] - out[x]); }
  }
 }
}

/* Kovesi ("Fast almost-Gaussian filtering", 2010): n = 3 boxes of widths wl (m of them) and
 * wl + 2, wl odd, whose variances (w^2 - 1) / 12 add up closest to var. Integer only. */
void st_effect_box_radii(int32_t var_q8, int32_t r[3]) {
 uint32_t v = var_q8 > 0 ? (uint32_t)var_q8 : 0, x, s = 0, bit = 1u << 30;
 int32_t wl, m, i;
 if (v > (64u * 65u / 3u) * 3u * 256u) v = (64u * 65u / 3u) * 3u * 256u;
 x = 4u * v + 256u;                        /* (12 var / 3 + 1) in Q8; its square root in Q4 */
 while (bit > x) bit >>= 2;
 while (bit) { if (x >= s + bit) { x -= s + bit; s = (s >> 1) + bit; } else s >>= 1; bit >>= 2; }
 wl = (int32_t)(s >> 4);
 if (!(wl & 1)) wl--;
 if (wl < 1) wl = 1;
 /* m = round((12 var - 3 wl^2 - 12 wl - 9) / (-4 wl - 4)), in Q8 */
 {
  int64_t num = 12 * (int64_t)v - 256 * (int64_t)(3 * wl * wl + 12 * wl + 9), den = -256 * (int64_t)(4 * wl + 4);
  m = (int32_t)((2 * num + den) / (2 * den));          /* den < 0: rounds half up */
 }
 if (m < 0) m = 0;
 if (m > 3) m = 3;
 for (i = 0; i < 3; i++) r[i] = i < m ? (wl - 1) / 2 : (wl + 1) / 2;
}
