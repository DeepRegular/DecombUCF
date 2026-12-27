/*
**   How dirty a frame is, and which of its fields is the cleaner one.
**   After the script function DecombUCF v3.13.
**
**   This program is free software; you can redistribute it and/or modify
**   it under the terms of the GNU General Public License as published by
**   the Free Software Foundation; either version 2 of the License, or
**   (at your option) any later version. See LICENSE.
*/
#include "analysis.h"
#include <cmath>
#include <vector>

bool Analyzer::invert_is_centred(IScriptEnvironment* env)
{
  const AVSValue blank[] = { 1, 64, 64, "YV12", 0x108080 };
  const char* const names[] = { "length", "width", "height", "pixel_type", "color_yuv" };
  const AVSValue clip = env->Invoke("BlankClip", AVSValue(blank, 5), names);
  const PVideoFrame frame = env->Invoke("Invert", clip).AsClip()->GetFrame(0, env);
  return *frame->GetReadPtr(PLANAR_U) == 128;
}

double Analyzer::field_diff(const PVideoFrame& frame) const
{
  uint64_t sum = 0;
  for (int p : { PLANAR_Y, PLANAR_U, PLANAR_V })
    sum += k.field_diff(frame->GetReadPtr(p), frame->GetPitch(p), frame->GetRowSize(p), frame->GetHeight(p));
  return double(sum / 6) * 100.0 / (vi.width * vi.height);
}

void Analyzer::residue(const PVideoFrame& frame, int plane, int field, uint8_t* dst, ptrdiff_t pitch) const
{
  const int width = frame->GetRowSize(plane), height = frame->GetHeight(plane) / 2;
  const ptrdiff_t src_pitch = ptrdiff_t(frame->GetPitch(plane)) * 2;
  const uint8_t* src = frame->GetReadPtr(plane) + frame->GetPitch(plane) * field;
  const int cx = 4 >> (plane == PLANAR_Y ? 0 : vi.GetPlaneWidthSubsampling(plane));
  const int cy = 4 >> (plane == PLANAR_Y ? 0 : vi.GetPlaneHeightSubsampling(plane));

  // binomialblur(3): six rounds of 3x3, done as three rounds of 5x5
  const ptrdiff_t stride = (width + 63) & ~63;
  thread_local std::vector<uint8_t> work;
  thread_local std::vector<uint16_t> tmp;
  if (work.size() < size_t(stride * height * 2)) work.resize(stride * height * 2);
  if (tmp.size() < size_t(width + 4)) tmp.resize(width + 4);
  uint8_t* const one = work.data(), * const two = one + stride * height;
  k.blur(one, stride, src, src_pitch, width, height, tmp.data());
  k.blur(two, stride, one, stride, width, height, tmp.data());
  k.blur(one, stride, two, stride, width, height, tmp.data());
  for (int y = cy; y < height - cy; ++y)
    k.residue(dst + pitch * (y - cy), src + src_pitch * y + cx, one + stride * y + cx, centred && plane != PLANAR_Y, width - 2 * cx);
}

double Analyzer::threshold(double v) const
{
  if (v < s.x[0]) return s.y[0];
  for (int i = 0; i < 4; ++i)
    if (v < s.x[i + 1])
      return ((s.y[i + 1] - s.y[i]) * v + s.x[i + 1] * s.y[i] - s.x[i] * s.y[i + 1]) / (s.x[i + 1] - s.x[i]);
  return s.y[4];
}

Analysis Analyzer::analyze(const PVideoFrame& frame, int first) const
{
  Analysis r;
  r.field_diff = field_diff(frame);
  if (r.field_diff < s.fd_thresh) return r;

  struct Noise { double field[2], between; };
  auto measure = [&](int plane) {
    const int ssx = plane == PLANAR_Y ? 0 : vi.GetPlaneWidthSubsampling(plane);
    const int ssy = plane == PLANAR_Y ? 0 : vi.GetPlaneHeightSubsampling(plane);
    const int width = frame->GetRowSize(plane) - 2 * (4 >> ssx), height = frame->GetHeight(plane) / 2 - 2 * (4 >> ssy);
    const ptrdiff_t stride = (width + 63) & ~63;
    thread_local std::vector<uint8_t> con;
    if (con.size() < size_t(stride * height * 2)) con.resize(stride * height * 2);
    uint8_t* const c[2] = { con.data(), con.data() + stride * height };
    residue(frame, plane, first, c[0], stride);
    residue(frame, plane, 1 - first, c[1], stride);
    uint64_t sum[3] = {};
    for (int y = 0; y < height; ++y) {
      sum[0] += k.sad128(c[0] + stride * y, width);
      sum[1] += k.sad128(c[1] + stride * y, width);
      sum[2] += k.sad(c[0] + stride * y, c[1] + stride * y, width);
    }
    const double n = double(width) * height;
    return Noise{ { sum[0] / n, sum[1] / n }, sum[2] / n };
  };

  double diff_y = 0, diff_uv = 0, avg_y = 0, avg_uv = 0, rel_y = 0, rel_uv = 0;
  if (s.chroma != 1) {
    const Noise y = measure(PLANAR_Y);
    for (int f = 0; f < 2; ++f) r.noise_y[f] = y.field[f];
    avg_y = (r.noise_y[0] + r.noise_y[1]) / 2;
    diff_y = r.noise_y[0] - r.noise_y[1];
    rel_y = y.between / 2;
  }
  if (s.chroma != 0) {
    const Noise u = measure(PLANAR_U), v = measure(PLANAR_V);
    for (int f = 0; f < 2; ++f) r.noise_uv[f] = (u.field[f] + v.field[f]) / 2;
    avg_uv = (r.noise_uv[0] + r.noise_uv[1]) / 2;
    diff_uv = r.noise_uv[0] - r.noise_uv[1];
    rel_uv = (u.between + v.between) / 4;
  }
  double navg2;
  if (s.chroma == 0) {
    r.diff1 = diff_y;
    r.navg1 = r.navg1_d = avg_y;
    navg2 = rel_y;
  }
  else if (s.chroma == 1) {
    r.diff1 = diff_uv;
    r.navg1 = -1;
    r.navg1_d = avg_uv;
    navg2 = rel_uv;
  }
  else {
    r.diff1 = (diff_y + diff_uv) / 2;
    r.navg1 = r.navg1_d = (avg_y + avg_uv) / 2;
    navg2 = (rel_y + rel_uv) / 2;
  }

  const double size = std::fabs(r.diff1), sign = r.diff1 < 0 ? -1 : 1;
  const double nmin1 = navg2 - size / 2;
  r.nmin = nmin1 < 7 ? nmin1 * 4 : nmin1 + 21;
  r.nmax = navg2 + size * s.nrw;
  const bool effect = !(r.navg1 < s.namax_thresh); // so much noise is there on purpose
  r.min_thresh = (effect ? s.namax_diff : threshold(r.nmin)) + (r.diff1 < 0 ? s.off_t : s.off_b);
  r.diff = size < 1.8 ? r.diff1 * 10
    : size < 5 ? r.diff1 * 5 + sign * 9
    : size < 10 ? r.diff1 * 2 + sign * 24
    : r.diff1 + sign * 34;

  if (std::fabs(r.diff) < r.min_thresh)
    r.verdict = r.nmax < s.nrt1y || (s.nrt2x < r.navg1_d && r.nmax < s.nrt2y) ? Analysis::KEEP : Analysis::NR;
  else {
    r.reversed = effect;
    r.verdict = (r.diff < 0) != effect ? Analysis::FIRST : Analysis::SECOND;
  }
  return r;
}

double Analyzer::average_luma(const PVideoFrame& frame) const
{
  uint64_t sum = 0;
  const int w = frame->GetRowSize(PLANAR_Y), h = frame->GetHeight(PLANAR_Y);
  for (int y = 0; y < h; ++y) sum += k.sum(frame->GetReadPtr(PLANAR_Y) + ptrdiff_t(frame->GetPitch(PLANAR_Y)) * y, w);
  return double(sum) / (double(w) * h);
}
