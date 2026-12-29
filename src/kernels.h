#pragma once
#include <cstddef>
#include <cstdint>

// The inner loops, compiled once for each instruction set (kernels_sse2.cpp and so on).
struct Kernels
{
  // CFieldDiff(nt=0) of one plane, times 6
  uint64_t (*field_diff)(const uint8_t* src, ptrdiff_t pitch, int width, int height);
  // one round of the 5x5 binomial blur; tmp holds width + 4 values
  void (*blur)(uint8_t* dst, ptrdiff_t dst_pitch, const uint8_t* src, ptrdiff_t src_pitch, int width, int height, uint16_t* tmp);
  // the "con" clip: what the blur has taken away, in five steps around 128
  void (*residue)(uint8_t* dst, const uint8_t* src, const uint8_t* blurred, bool centred, int width);
  uint32_t (*sad)(const uint8_t* a, const uint8_t* b, int width);
  uint32_t (*sad128)(const uint8_t* a, int width);
  uint32_t (*sum)(const uint8_t* a, int width);

  // TMM2, row by row. Quarter and half of the local contrast:
  void (*contrast)(uint8_t* quarter, uint8_t* half, const uint8_t* up, const uint8_t* mid, const uint8_t* down, int width, int hs, int vs);
  // where two fields of the same parity are alike, by either threshold
  void (*alike)(uint8_t* q, uint8_t* h, const uint8_t* a, const uint8_t* b,
    const uint8_t* qa, const uint8_t* qb, const uint8_t* ha, const uint8_t* hb, int width);
  void (*all3)(uint8_t* dst, const uint8_t* a, const uint8_t* b, const uint8_t* c, int width);
  // the strict mask, extended into the lenient one next to it
  void (*extend)(uint8_t* dst, const uint8_t* up, const uint8_t* mid, const uint8_t* down, const uint8_t* lenient, int width);
  // the missing row: taken from the still fields a and b, or from the interpolation
  void (*fill)(uint8_t* dst, const uint8_t* const* c, const uint8_t* const* o_up, const uint8_t* const* o_down,
    const uint8_t* a, const uint8_t* b, const uint8_t* interpolated, int width);
};

extern const Kernels kernels_sse2;
extern const Kernels kernels_sse41;
extern const Kernels kernels_avx;
extern const Kernels kernels_avx2;
