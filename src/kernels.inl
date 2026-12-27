/*
**   Plain loops that the compiler turns into vector code.
**
**   field_diff: FieldDiff of TIVTC, Copyright (C) Kevin Stone, pinterf
**   blur:       BinomialBlur of VariableBlur, Copyright (C) Tonny Petersen, Kevin Stone
**   contrast, alike, all3, extend, fill:
**               TMM2, Copyright (C) OKA Motofumi, and TMM and TDeint, Copyright (C) Kevin Stone
**
**   This program is free software; you can redistribute it and/or modify
**   it under the terms of the GNU General Public License as published by
**   the Free Software Foundation; either version 2 of the License, or
**   (at your option) any later version. See LICENSE.
*/
#include "kernels.h"
#include <cstring>
#include <immintrin.h>

#define VECTORIZE _Pragma("clang loop vectorize(assume_safety) interleave(enable)")

namespace {

using u8 = uint8_t;
using u16 = uint16_t;

inline u8 min8(u8 a, u8 b) { return a < b ? a : b; }
inline u8 max8(u8 a, u8 b) { return a > b ? a : b; }
inline u8 dist8(u8 a, u8 b) { return u8(max8(a, b) - min8(a, b)); }

uint64_t field_diff(const u8* src, ptrdiff_t pitch, int width, int height)
{
  uint64_t total = 0;
  for (int y = 0; y < height; ++y) {
    const u8* c = src + y * pitch;
    // beyond the border: the row on the other side
    const u8* p = y >= 1 ? c - pitch : c + pitch;
    const u8* n = y < height - 1 ? c + pitch : c - pitch;
    const u8* pp = y >= 2 ? c - 2 * pitch : c + 2 * pitch;
    const u8* nn = y < height - 2 ? c + 2 * pitch : c - 2 * pitch;
    uint32_t sum = 0;
    int x = 0;
#ifdef __AVX2__
    const __m256i three = _mm256_set1_epi16(3), ones = _mm256_set1_epi16(1);
    __m256i acc = _mm256_setzero_si256();
    auto load = [&](const u8* s) { return _mm256_cvtepu8_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(s + x))); };
    for (; x + 16 <= width; x += 16) {
      const __m256i even = _mm256_add_epi16(_mm256_add_epi16(load(pp), load(nn)), _mm256_slli_epi16(load(c), 2));
      const __m256i odd = _mm256_mullo_epi16(_mm256_add_epi16(load(p), load(n)), three);
      acc = _mm256_add_epi32(acc, _mm256_madd_epi16(_mm256_abs_epi16(_mm256_sub_epi16(even, odd)), ones));
    }
    alignas(32) uint32_t part[8];
    _mm256_store_si256(reinterpret_cast<__m256i*>(part), acc);
    for (uint32_t v : part) sum += v;
#else
    const __m128i zero = _mm_setzero_si128(), three = _mm_set1_epi16(3), ones = _mm_set1_epi16(1);
    __m128i acc = zero;
    auto load = [&](const u8* s) { return _mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(s + x)), zero); };
    for (; x + 8 <= width; x += 8) {
      const __m128i even = _mm_add_epi16(_mm_add_epi16(load(pp), load(nn)), _mm_slli_epi16(load(c), 2));
      const __m128i odd = _mm_mullo_epi16(_mm_add_epi16(load(p), load(n)), three);
      const __m128i d = _mm_sub_epi16(even, odd);
      acc = _mm_add_epi32(acc, _mm_madd_epi16(_mm_max_epi16(d, _mm_sub_epi16(zero, d)), ones));
    }
    alignas(16) uint32_t part[4];
    _mm_store_si128(reinterpret_cast<__m128i*>(part), acc);
    for (uint32_t v : part) sum += v;
#endif
    for (; x < width; ++x) {
      const int t = pp[x] + nn[x] + 4 * c[x] - 3 * (p[x] + n[x]);
      sum += t < 0 ? -t : t;
    }
    total += sum;
  }
  return total;
}

void blur(u8* dst, ptrdiff_t dst_pitch, const u8* src, ptrdiff_t src_pitch, int width, int height, u16* tmp)
{
  auto row = [&](int y) { return src + (y < 0 ? 0 : y >= height ? height - 1 : y) * src_pitch; };
  u16* const t = tmp + 2;
  for (int y = 0; y < height; ++y) {
    const u8 *a = row(y - 2), *b = row(y - 1), *c = row(y), *d = row(y + 1), *e = row(y + 2);
    VECTORIZE
    for (int x = 0; x < width; ++x)
      t[x] = u16(a[x] + e[x] + 4 * (b[x] + d[x]) + 6 * c[x]);
    t[-2] = t[-1] = t[0];
    t[width] = t[width + 1] = t[width - 1];
    VECTORIZE
    for (int x = 0; x < width; ++x)
      dst[x] = u8(u16(t[x - 2] + t[x + 2] + 4 * (t[x - 1] + t[x + 1]) + 6 * t[x] + 128) >> 8);
    dst += dst_pitch;
  }
}

// centred: chroma is inverted about 128, as Invert does from AviSynth+ 3.7.6
void residue(u8* dst, const u8* src, const u8* blurred, bool centred, int width)
{
  const u8 one = centred ? 1 : 0;
  VECTORIZE
  for (int x = 0; x < width; ++x) {
    const u8 m = u8((u16(src[x]) + u8(255 - blurred[x] + (blurred[x] ? one : u8(0))) + 1) >> 1);
    u8 r = m < 128 ? 0 : 255;
    r = m == 127 ? u8(56) : r;
    r = m == 128 ? u8(128) : r;
    r = m == 129 ? u8(199) : r;
    dst[x] = r;
  }
}

uint32_t sad(const u8* a, const u8* b, int width)
{
  uint32_t s = 0;
  VECTORIZE
  for (int x = 0; x < width; ++x) s += a[x] > b[x] ? a[x] - b[x] : b[x] - a[x];
  return s;
}

uint32_t sad128(const u8* a, int width)
{
  uint32_t s = 0;
  VECTORIZE
  for (int x = 0; x < width; ++x) s += a[x] > 128 ? a[x] - 128 : 128 - a[x];
  return s;
}

uint32_t sum(const u8* a, int width)
{
  uint32_t s = 0;
  VECTORIZE
  for (int x = 0; x < width; ++x) s += a[x];
  return s;
}

template<int HS, int VS>
inline u8 contrast_at(u8 c, u8 ul, u8 u, u8 ur, u8 l, u8 r, u8 dl, u8 d, u8 dr)
{
  auto half = [](u8 v) { return u8((u16(v) + 1) >> 1); };
  auto quarter = [](u8 v) { return u8(min8(v, 253) + 2) >> 2; }; // saturates, as the SSE2 code of TMM2
  const u8 lo = min8(min8(min8(ul, ur), min8(dl, dr)), min8(u, d));
  const u8 hi = max8(max8(max8(ul, ur), max8(dl, dr)), max8(u, d));
  u8 v = max8(dist8(lo, c), dist8(hi, c)); // rounding is monotonic: the greater one is enough
  v = VS == 2 ? u8(quarter(v)) : half(v);
  u8 h = max8(dist8(l, c), dist8(r, c));
  if (HS) h = half(h);
  return max8(v, h);
}

template<int HS, int VS>
void contrast_t(u8* q, u8* h, const u8* up, const u8* mid, const u8* down, int width)
{
  auto put = [&](int x, u8 at) {
    q[x] = u8(u8(min8(at, 253) + 2) >> 2);
    h[x] = u8((u16(at) + 1) >> 1);
  };
  put(0, contrast_at<HS, VS>(mid[0], up[1], up[0], up[1], mid[1], mid[1], down[1], down[0], down[1]));
  VECTORIZE
  for (int x = 1; x < width - 1; ++x) {
    const u8 at = contrast_at<HS, VS>(mid[x], up[x - 1], up[x], up[x + 1], mid[x - 1], mid[x + 1], down[x - 1], down[x], down[x + 1]);
    q[x] = u8(u8(min8(at, 253) + 2) >> 2);
    h[x] = u8((u16(at) + 1) >> 1);
  }
  const int x = width - 1;
  put(x, contrast_at<HS, VS>(mid[x], up[x - 1], up[x], up[x - 1], mid[x - 1], mid[x - 1], down[x - 1], down[x], down[x - 1]));
}

void contrast(u8* q, u8* h, const u8* up, const u8* mid, const u8* down, int width, int hs, int vs)
{
  if (hs) vs == 2 ? contrast_t<1, 2>(q, h, up, mid, down, width) : contrast_t<1, 1>(q, h, up, mid, down, width);
  else vs == 2 ? contrast_t<0, 2>(q, h, up, mid, down, width) : contrast_t<0, 1>(q, h, up, mid, down, width);
}

void alike(u8* q, u8* h, const u8* a, const u8* b, const u8* qa, const u8* qb, const u8* ha, const u8* hb, int width)
{
  VECTORIZE
  for (int x = 0; x < width; ++x) {
    const u8 d = dist8(a[x], b[x]);
    // nt=0, minthresh=0, maxthresh=75; a quarter never gets there
    q[x] = d <= min8(qa[x], qb[x]) ? 1 : 0;
    h[x] = d <= min8(min8(ha[x], hb[x]), 75) ? 1 : 0;
  }
}

void all3(u8* dst, const u8* a, const u8* b, const u8* c, int width)
{
  VECTORIZE
  for (int x = 0; x < width; ++x) dst[x] = a[x] & b[x] & c[x];
}

// the masks have one more pixel on either side
void extend(u8* dst, const u8* up, const u8* mid, const u8* down, const u8* lenient, int width)
{
  VECTORIZE
  for (int x = 0; x < width; ++x) {
    const u8 count = u8(up[x - 1] + up[x] + up[x + 1] + mid[x - 1] + mid[x + 1] + down[x - 1] + down[x] + down[x + 1]);
    const u8 near = count >= 4 ? 1 : 0;
    dst[x] = mid[x] | (lenient[x] & near);
  }
}

// c and o are masks of consecutive fields, c0 o0 c1 o1 c2 o2 c3: c of the parity that is
// missing, o of the other, where the rows above and below count. Two in a row mean that
// the picture stands still over that stretch. The table is the one for mtype=1.
void fill(u8* dst, const u8* const* c, const u8* const* o_up, const u8* const* o_down,
  const u8* a, const u8* b, const u8* interpolated, int width)
{
  const u8 *c0 = c[0], *c1 = c[1], *c2 = c[2], *c3 = c[3];
  const u8 *u0 = o_up[0], *u1 = o_up[1], *u2 = o_up[2];
  const u8 *d0 = o_down[0], *d1 = o_down[1], *d2 = o_down[2];
  VECTORIZE
  for (int x = 0; x < width; ++x) {
    const u8 any = c0[x] | c2[x] | c3[x];
    const u8 both = any & ((c1[x] & (u0[x] | u1[x] | d0[x] | d1[x])) | (c2[x] & (u1[x] | u2[x] | d1[x] | d2[x])));
    const u8 before = c0[x] & u0[x] & d0[x];
    const u8 after = c3[x] & u2[x] & d2[x];
    u8 v = interpolated[x];
    v = after ? b[x] : v;
    v = before ? a[x] : v;
    v = both ? u8((u16(a[x]) + b[x] + 1) >> 1) : v;
    dst[x] = v;
  }
}

} // namespace

extern const Kernels KERNELS = { field_diff, blur, residue, sad, sad128, sum, contrast, alike, all3, extend, fill };
