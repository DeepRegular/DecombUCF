#pragma once
#include <string>
#include "avisynth.h"
#include "kernels.h"

struct Settings
{
  double x[5], y[5];
  double off_t, off_b, fd_thresh, namax_thresh, nrt1y, nrt2y, nrt2x, nrw;
  int namax_diff, chroma;
  std::string fd_text, namax_text; // as the script prints them
};

struct Analysis
{
  double field_diff = 0;                        // per 100 pixels
  double noise_y[2] = { -1, -1 }, noise_uv[2] = { -1, -1 }; // first and second field
  double diff1 = 0, diff = 0, navg1 = 0, navg1_d = 0, nmin = 0, nmax = 0, min_thresh = 0;
  enum Verdict { CLEAN, KEEP, NR, FIRST, SECOND } verdict = CLEAN; // which field to keep
  bool reversed = false;
};

class Analyzer
{
  const Settings s;
  const Kernels& k;
  const VideoInfo vi;
  const bool centred; // Invert keeps 128 of chroma, see invert_is_centred
  double threshold(double x) const;
public:
  Analyzer(const Settings& settings, const Kernels& kernels, const VideoInfo& v, IScriptEnvironment* env)
    : s(settings), k(kernels), vi(v), centred(invert_is_centred(env)) {}
  // Invert turns chroma x into 255 - x before AviSynth+ 3.7.6 and into 256 - x since. The
  // script gives what the installed one gives, so ask it.
  static bool invert_is_centred(IScriptEnvironment* env);
  double field_diff(const PVideoFrame& frame) const;
  // The "con" clip of the script: one plane of one field without the outer 4 rows and columns
  void residue(const PVideoFrame& frame, int plane, int field, uint8_t* dst, ptrdiff_t pitch) const;
  // first: the parity of the first field, 0 for top
  Analysis analyze(const PVideoFrame& frame, int first) const;
  double average_luma(const PVideoFrame& frame) const;
};
