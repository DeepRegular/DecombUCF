#pragma once
#include <algorithm>
#include <memory>
#include <mutex>
#include <vector>
#include "avisynth.h"
#include "kernels.h"
#include "nnedi3/nnedi3.h"
#undef clamp

// TDeint(mode=1, edeint=nnedi3(field=-2), emask=TMM2(length=6, mode=1, nt=0, minthresh=0, maxthresh=75))
class Bob : public GenericVideoFilter
{
  const Kernels& k;
  const int order;  // 1: top field first
  const int frames; // of the source
  std::mutex mutex;
  std::vector<std::unique_ptr<nnedi3>> idle; // each serves one thread at a time

  PVideoFrame interpolate(int n, IScriptEnvironment* env);
  void plane(int plane, int n, int missing, const PVideoFrame* window, PVideoFrame& dst, const PVideoFrame& interpolated, std::vector<uint8_t>& leftover) const;

public:
  Bob(PClip c, const Kernels& kernels, IScriptEnvironment* env);
  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override;
  int __stdcall SetCacheHints(int cachehints, int) override { return cachehints == CACHE_GET_MTMODE ? MT_NICE_FILTER : 0; }
};
