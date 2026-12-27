/*
**   The bob of DecombUCF: TDeint with nnedi3 for the pixels that move, and with the mask
**   of TMM2 to tell which ones do. The mask and the assembly of the picture are done
**   together, row by row, and only for the frame that is wanted.
**
**   TMM2, Copyright (C) 2016 OKA Motofumi
**   TMM and TDeint, Copyright (C) 2004-2008 Kevin Stone, additional work (C) pinterf
**
**   This program is free software; you can redistribute it and/or modify
**   it under the terms of the GNU General Public License as published by
**   the Free Software Foundation; either version 2 of the License, or
**   (at your option) any later version. See LICENSE.
*/
#include "bob.h"
#include <algorithm>
#include <cstring>

namespace {

enum { BEFORE = 3, WINDOW = 7 }; // window[i] is frame n - BEFORE + i

struct Buffer
{
  std::vector<uint8_t> data;
  ptrdiff_t stride;
  int next = 0;
  Buffer(int width, int rows) : stride((width + 2 + 63) & ~63), data() { data.resize(stride * rows + 64); }
  // a row with room for one more pixel on either side
  uint8_t* row() { return data.data() + 32 + stride * next++; }
};

} // namespace

Bob::Bob(PClip c, const Kernels& kernels, IScriptEnvironment* env)
  : GenericVideoFilter(c), k(kernels), order(c->GetParity(0) ? 1 : 0), frames(vi.num_frames)
{
  vi.num_frames *= 2;
  vi.SetFPS(vi.fps_numerator * 2, vi.fps_denominator);
}

PVideoFrame Bob::interpolate(int n, IScriptEnvironment* env)
{
  std::unique_ptr<nnedi3> worker;
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (!idle.empty()) {
      worker = std::move(idle.back());
      idle.pop_back();
    }
  }
  if (!worker)
    worker.reset(new nnedi3(child, order ? 3 : 2, false, true, true, true, true, 6, 1, 1, 0, 2,
      1, 0, 15, false, 1, false, true, env));
  PVideoFrame frame = worker->GetFrame(n, env);
  std::lock_guard<std::mutex> lock(mutex);
  idle.push_back(std::move(worker));
  return frame;
}

PVideoFrame __stdcall Bob::GetFrame(int n, IScriptEnvironment* env)
{
  n = std::min(std::max(n, 0), vi.num_frames - 1);
  const int missing = (n & 1) ? 1 - order : order; // the parity of the rows to be made
  const int source = n >> 1;
  PVideoFrame window[WINDOW];
  for (int i = 0; i < WINDOW; ++i)
    window[i] = child->GetFrame(std::min(std::max(source - BEFORE + i, 0), frames - 1), env);
  PVideoFrame interpolated = interpolate(n, env);
  PVideoFrame dst = env->NewVideoFrameP(vi, &window[BEFORE]);
  std::vector<uint8_t> leftover;
  for (int p : { PLANAR_Y, PLANAR_U, PLANAR_V })
    plane(p, source, missing, window, dst, interpolated, leftover);
  return dst;
}

void Bob::plane(int plane, int n, int missing, const PVideoFrame* window, PVideoFrame& dst, const PVideoFrame& interpolated, std::vector<uint8_t>& leftover) const
{
  const int width = dst->GetRowSize(plane), rows = dst->GetHeight(plane) / 2;
  const bool chroma = plane != PLANAR_Y;
  const int hs = chroma && !vi.Is444() ? 1 : 0;
  const int vs = chroma && vi.Is420() ? 2 : 1;

  uint8_t* const dstp = dst->GetWritePtr(plane);
  const ptrdiff_t dst_pitch = dst->GetPitch(plane);
  // (field: 0 top, 1 bottom)
  auto field_row = [&](int i, int field, int y) {
    return window[i]->GetReadPtr(plane) + ptrdiff_t(window[i]->GetPitch(plane)) * (2 * y + field);
  };
  for (int y = 0; y < rows; ++y)
    memcpy(dstp + dst_pitch * (2 * y + 1 - missing), field_row(BEFORE, 1 - missing, y), width);

  // The seven masks in the order of time: c0 o0 c1 o1 c2 o2 c3. The stretches that end with
  // the current frame are seen from the other side when the missing field comes first.
  struct Mask
  {
    int index, field;
    bool still; // false: beyond the clip, nothing stands still there
    uint8_t *strict[4], *lenient[4], *mask[4];
  } mask[7];
  const bool later = (order == 1) == (missing == 0); // the missing field is the later one
  Buffer buffer(width, 7 * 12 + 2 * 4 * WINDOW + 4 * WINDOW + 7);
  bool used[2][WINDOW] = {}, pair[WINDOW] = {};
  uint8_t* below_last[7];
  for (int i = 0; i < 7; ++i) {
    Mask& m = mask[i];
    m.field = (i & 1) ? 1 - missing : missing;
    m.index = BEFORE - ((i & 1) || later ? 2 : 3) + i / 2;
    const int f = n - BEFORE + m.index;
    m.still = f >= 0 && f < frames - 2;
    for (int j = 0; j < 4; ++j) {
      m.strict[j] = buffer.row();
      m.lenient[j] = buffer.row();
      m.mask[j] = buffer.row();
    }
    below_last[i] = buffer.row();
    if (!m.still) continue;
    // From one frame to the next, TMM2 looks at the top field for both parities.
    pair[m.index] = pair[m.index + 1] = true;
    used[m.field][m.index] = used[m.field][m.index + 2] = true;
  }
  for (int i = 0; i + 1 < WINDOW; ++i)
    if (pair[i]) used[0][i] = used[0][i + 1] = true;

  uint8_t *quarter[2][WINDOW], *half[2][WINDOW], *pair_strict[WINDOW], *pair_lenient[WINDOW], *two[2];
  for (int i = 0; i < WINDOW; ++i) {
    for (int f = 0; f < 2; ++f) {
      quarter[f][i] = buffer.row();
      half[f][i] = buffer.row();
    }
    pair_strict[i] = buffer.row();
    pair_lenient[i] = buffer.row();
  }
  two[0] = buffer.row();
  two[1] = buffer.row();

  // the sources for pixels that stand still
  const int a = later ? BEFORE : BEFORE - 1, b = a + 1;
  bool any = false;
  for (const Mask& m : mask) any |= m.still;

  // Row y of the fields gives the first masks; those of rows y - 2 to y give the masks of
  // row y - 1, and those of y - 3 to y - 1 the output of row y - 2.
  for (int y = 0; y < rows + 2 && any; ++y) {
    if (y < rows) {
      const int up = y > 0 ? y - 1 : 1, down = y < rows - 1 ? y + 1 : rows - 2;
      for (int f = 0; f < 2; ++f)
        for (int i = 0; i < WINDOW; ++i)
          if (used[f][i])
            k.contrast(quarter[f][i], half[f][i], field_row(i, f, up), field_row(i, f, y), field_row(i, f, down), width, hs, vs);
      auto alike = [&](uint8_t* q, uint8_t* h, int f, int i, int j) {
        k.alike(q, h, field_row(i, f, y), field_row(j, f, y), quarter[f][i], quarter[f][j], half[f][i], half[f][j], width);
      };
      for (int i = 0; i + 1 < WINDOW; ++i)
        if (pair[i]) alike(pair_strict[i], pair_lenient[i], 0, i, i + 1);
      for (int j = 0; j < 7; ++j) {
        Mask& m = mask[j];
        if (!m.still) continue;
        const int i = m.index;
        alike(two[0], two[1], m.field, i, i + 2);
        uint8_t *q = m.strict[y & 3], *h = m.lenient[y & 3];
        k.all3(q, pair_strict[i], pair_strict[i + 1], two[0], width);
        k.all3(h, pair_lenient[i], pair_lenient[i + 1], two[1], width);
        q[-1] = q[1];
        q[width] = q[width - 2];
        // Below the last row TMM2 sees what follows in its buffer, which has the size of
        // luma: the first row of the lenient mask, or for the chroma of 4:2:0 a row of the
        // mask of luma.
        if (vi.Is420()) {
          const size_t half = width / 2 + 2;
          if (!chroma && y == rows / 2) {
            leftover.resize(7 * half);
            memcpy(&leftover[j * half], q - 1, half);
          }
          if (chroma && y == 0) memcpy(below_last[j] - 1, &leftover[j * (width + 2)], width + 2);
        }
        if (y == 0 && !(chroma && vi.Is420())) {
          memcpy(below_last[j], h, width);
          below_last[j][-1] = h[1];
          below_last[j][width] = h[width - 2];
        }
      }
    }
    const int e = y - 1;
    if (e >= 0 && e < rows)
      for (int j = 0; j < 7; ++j) {
        Mask& m = mask[j];
        if (!m.still) continue;
        k.extend(m.mask[e & 3], m.strict[(e > 0 ? e - 1 : 1) & 3], m.strict[e & 3],
          e < rows - 1 ? m.strict[(e + 1) & 3] : below_last[j], m.lenient[e & 3], width);
      }
    const int o = y - 2;
    if (o >= 0) {
      // the rows of the other field right above and below
      const int up = missing ? o : std::max(o - 1, 0);
      const int down = missing ? std::min(o + 1, rows - 1) : o;
      const uint8_t *c[4], *o_up[3], *o_down[3];
      for (int j = 0; j < 4; ++j) c[j] = mask[2 * j].mask[o & 3];
      for (int j = 0; j < 3; ++j) {
        o_up[j] = mask[2 * j + 1].mask[up & 3];
        o_down[j] = mask[2 * j + 1].mask[down & 3];
      }
      k.fill(dstp + dst_pitch * (2 * o + missing), c, o_up, o_down, field_row(a, missing, o), field_row(b, missing, o),
        interpolated->GetReadPtr(plane) + ptrdiff_t(interpolated->GetPitch(plane)) * (2 * o + missing), width);
    }
  }
  if (!any)
    for (int y = missing; y < 2 * rows; y += 2)
      memcpy(dstp + dst_pitch * y, interpolated->GetReadPtr(plane) + ptrdiff_t(interpolated->GetPitch(plane)) * y, width);
}
