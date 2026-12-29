/*
**   DecombUCF: repairs the combing that compression leaves in film frames after inverse
**   telecine, by making the whole frame out of its cleaner field.
**   The script function DecombUCF v3.13 with the filters it needs, as one plugin.
**
**   This program is free software; you can redistribute it and/or modify
**   it under the terms of the GNU General Public License as published by
**   the Free Software Foundation; either version 2 of the License, or
**   (at your option) any later version. See LICENSE.
*/
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "avisynth.h"
#include "analysis.h"
#include "bob.h"

const AVS_Linkage* AVS_linkage = nullptr;

namespace {

const char* const NMAX = "_DecombUCF_nmax";

std::string format(const char* f, ...)
{
  char buffer[1024];
  va_list args;
  va_start(args, f);
  vsnprintf(buffer, sizeof(buffer), f, args);
  va_end(args);
  return buffer;
}

PClip invoke(IScriptEnvironment* env, const char* name, std::initializer_list<AVSValue> args, const char* const* names = nullptr)
{
  return env->Invoke(name, AVSValue(args.begin(), int(args.size())), names).AsClip();
}

PClip subtitle(IScriptEnvironment* env, PClip c, const std::string& text, int y = -1, int font_width = 0)
{
  const char* names[] = { nullptr, nullptr, "y", "font_width" };
  const AVSValue args[] = { c, env->SaveString(text.c_str()), y < 0 ? AVSValue() : AVSValue(y), font_width ? AVSValue(font_width) : AVSValue() };
  return env->Invoke("Subtitle", AVSValue(args, 4), names).AsClip();
}

struct Filter : public GenericVideoFilter
{
  explicit Filter(PClip c) : GenericVideoFilter(c) {}
  int clamp(int n) const { return std::min(std::max(n, 0), vi.num_frames - 1); }
  int __stdcall SetCacheHints(int cachehints, int) override { return cachehints == CACHE_GET_MTMODE ? MT_NICE_FILTER : 0; }
};

// Frame n of the clip with one field made anew
class KeepField : public Filter
{
  const int which;
public:
  KeepField(PClip bob, int w) : Filter(bob), which(w)
  {
    vi.num_frames /= 2;
    vi.SetFPS(vi.fps_numerator, vi.fps_denominator * 2);
  }
  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override { return child->GetFrame(2 * clamp(n) + which, env); }
  bool __stdcall GetParity(int n) override { return child->GetParity(2 * n); }
};

// What all parts share
struct Common
{
  PClip source, bob, keep[2];
  Analyzer analyzer;
  int first; // parity of the first field, 0 for top
  Common(PClip c, const Settings& s, const Kernels& k, IScriptEnvironment* env)
    : source(c), bob(new Bob(c, k, env)), analyzer(s, k, c->GetVideoInfo(), env), first(c->GetParity(0) ? 0 : 1)
  {
    for (int i = 0; i < 2; ++i) keep[i] = new KeepField(bob, i);
  }
};
using Shared = std::shared_ptr<Common>;

// Tells the filter given as nr how strong the noise is
class MarkNoise : public Filter
{
  const Shared shared;
public:
  MarkNoise(PClip c, Shared s) : Filter(c), shared(std::move(s)) {}
  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override
  {
    PVideoFrame frame = child->GetFrame(clamp(n), env);
    const double nmax = shared->analyzer.analyze(frame, shared->first).nmax;
    env->MakePropertyWritable(&frame);
    env->propSetFloat(env->getFramePropsRW(frame), NMAX, nmax, PROPAPPENDMODE_REPLACE);
    return frame;
  }
};

// The filter given as nr. It may use the variable nmax, so it is made anew for each frame.
PClip noise_filter(PClip c, const Shared& shared, const char* nr, bool with_nmax, IScriptEnvironment* env)
{
  std::string text = nr;
  text.erase(std::remove_if(text.begin(), text.end(), [](unsigned char ch) { return isspace(ch) != 0; }), text.end());
  if (text.empty() || !_stricmp(text.c_str(), "NOOP()") || !_stricmp(text.c_str(), "last")) return c;
  if (with_nmax) c = new MarkNoise(c, shared);
  text = with_nmax ? format("nmax = propGetFloat(\"%s\")\npropDelete(\"%s\")\n", NMAX, NMAX) : "nmax = Undefined()\n";
  text += nr;
  return invoke(env, "ScriptClip", { c, env->SaveString(text.c_str()) });
}

// The list of frames for ConditionalReader, in the order of the frames where possible
class FrameList
{
  std::string name;
  std::mutex mutex;
  std::map<int, std::string> waiting; // finished, but an earlier frame is not
  std::vector<bool> done;
  int next = 0;

  void write(const std::string& text)
  {
    if (text.empty()) return;
    if (FILE* f = fopen(name.c_str(), "a")) {
      fputs(text.c_str(), f);
      fclose(f);
    }
  }

public:
  FrameList(const char* file, const std::string& header, int frames, IScriptEnvironment* env) : done(frames)
  {
    char full[MAX_PATH * 4];
    const DWORD n = GetFullPathNameA(file, sizeof(full), full, nullptr); // the current folder may change
    name = n && n < sizeof(full) ? full : file;
    FILE* f = fopen(name.c_str(), "w");
    if (!f) env->ThrowError("DecombUCF: cannot write to '%s'", file);
    fputs(header.c_str(), f);
    fclose(f);
  }
  ~FrameList()
  {
    std::string text;
    for (auto& w : waiting) text += w.second;
    write(text);
  }
  void add(int n, const std::string& line)
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (done[n]) return;
    done[n] = true;
    if (!line.empty()) waiting[n] = line;
    while (next < int(done.size()) && done[next]) ++next;
    std::string text;
    while (!waiting.empty() && waiting.begin()->first < next) {
      text += waiting.begin()->second;
      waiting.erase(waiting.begin());
    }
    write(text);
  }
};

// debug=0, 4 and 7
class DecombUCF : public Filter
{
  const Shared shared;
  const PClip nr;
  const int debug;
  const std::unique_ptr<FrameList> list;

public:
  DecombUCF(Shared s, PClip noise, int d, FrameList* l) : Filter(s->source), shared(std::move(s)), nr(noise), debug(d), list(l) {}

  static std::string line(int n, const Analysis& a, double luma, bool with_threshold)
  {
    std::string t = format("%d\t%d\t#%8.2f\t%5.1f\t%5.1f\t%5.1f\t%5.1f\t", n,
      a.verdict == Analysis::NR ? 3 : a.verdict == Analysis::FIRST ? 1 : 2, a.diff, a.diff1, a.navg1_d, a.nmin, luma);
    if (a.verdict == Analysis::NR) {
      if (with_threshold) t += format("%5.1f\t", a.diff < 0 ? -a.min_thresh : a.min_thresh);
      return t + format("%5.1f\x81\xA1\t\n", a.nmax);
    }
    return t + format("%5.1f\t\n", a.verdict == Analysis::FIRST ? -a.min_thresh : a.min_thresh);
  }

  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override
  {
    n = clamp(n);
    PVideoFrame src = child->GetFrame(n, env);
    const Analysis a = shared->analyzer.analyze(src, shared->first);
    PVideoFrame out = src;
    if (debug != 4) {
      if (a.verdict == Analysis::FIRST) out = shared->keep[0]->GetFrame(n, env);
      else if (a.verdict == Analysis::SECOND) out = shared->keep[1]->GetFrame(n, env);
      else if (a.verdict == Analysis::NR && nr != child) out = nr->GetFrame(n, env);
    }
    if (list) {
      const bool listed = a.verdict >= Analysis::NR;
      list->add(n, listed ? line(n, a, shared->analyzer.average_luma(a.verdict == Analysis::NR ? src : out), debug == 4) : std::string());
    }
    return out;
  }
};

// debug=1 and 5. These put the picture together with the filters of AviSynth, one frame at a time.
class Show : public Filter
{
  const Shared shared;
  const Settings s;
  const PClip nr;
  const int debug;
  const std::unique_ptr<FrameList> list;
  std::string images;
  PClip fields[2]; // debug=5: both fields side by side, the better one on the left

  std::string noise(const Analysis& a, int f) const
  {
    std::string t = "[";
    if (s.chroma != 1) t += "Y : " + format("%f", a.noise_y[f]).substr(0, 8) + "]";
    if (s.chroma == 2) t += "  [";
    if (s.chroma != 0) t += "UV : " + format("%f", a.noise_uv[f]).substr(0, 8) + "]";
    return t;
  }

  PClip overlay(const Analysis& a, IScriptEnvironment* env)
  {
    if (a.verdict == Analysis::CLEAN)
      return subtitle(env, child, format("[A] notbob  //  Fdiff =  %f  (FieldDiff < %s)", a.field_diff, s.fd_text.c_str()));
    const std::string details = format("navg1 : %.2f / nmin : %.2f / diff1 : %.3f / nrt : %.1f", a.navg1_d, a.nmin, a.diff1, a.nmax);
    if (a.verdict == Analysis::KEEP || a.verdict == Analysis::NR) {
      const bool filter = a.verdict == Analysis::NR;
      PClip c = subtitle(env, filter ? nr : child, format("[B] notbob  //  diff =  %f  (|NoiseDiff| < %.2f)", a.diff, a.min_thresh));
      c = subtitle(env, c, "Noise // Top  " + noise(a, 0) + " / Bottom  " + noise(a, 1), 24);
      c = subtitle(env, c, details, 44);
      return filter ? subtitle(env, c, "NR", 62) : c;
    }
    const int f = a.verdict == Analysis::FIRST ? 0 : 1;
    PClip kept = subtitle(env, shared->keep[f], std::string(f ? " [C] bottom // diff : " : " [C] top        // diff : ")
      + format("%f", a.diff).substr(0, 8) + format(" (%.2f) / Navg: %.2f (%s)", a.min_thresh, a.navg1, s.namax_text.c_str()), -1, 16);
    kept = subtitle(env, kept, " Noise  " + noise(a, f), 24, 16);
    kept = subtitle(env, kept, " " + details, 44, 16);
    PClip other = subtitle(env, shared->keep[1 - f], " deleted", -1, 16);
    other = subtitle(env, other, " Noise  " + noise(a, 1 - f), 24, 16);
    PClip c = invoke(env, "HorizontalReduceBy2", { invoke(env, "StackHorizontal", { kept, other }) });
    return a.reversed ? subtitle(env, c, "Reversed", 62) : c;
  }

  PClip picture(int n, const Analysis& a, IScriptEnvironment* env)
  {
    PClip c = a.verdict == Analysis::NR ? child : fields[a.verdict == Analysis::FIRST ? 0 : 1];
    c = subtitle(env, c, std::to_string(n));
    const char* matrix[] = { nullptr, "matrix" };
    c = invoke(env, "ConvertToRGB32", { c, "Rec709" }, matrix);
    c = invoke(env, "ImageWriter", { c, env->SaveString(images.c_str()), n, -1, "jpg" });
    return invoke(env, vi.Is420() ? "ConvertToYV12" : vi.Is422() ? "ConvertToYV16" : "ConvertToYV24", { c, "Rec709" }, matrix);
  }

public:
  Show(Shared sh, const Settings& settings, PClip noise, int d, FrameList* l, const char* file, IScriptEnvironment* env)
    : Filter(sh->source), shared(std::move(sh)), s(settings), nr(noise), debug(d), list(l)
  {
    if (debug != 5) return;
    if (!env->FunctionExists("ImageWriter")) env->ThrowError("DecombUCF: debug=5 needs ImageWriter (ImageSeq.dll)");
    images = file;
    images = images.substr(0, images.size() > 4 ? images.size() - 4 : 0) + "_img_";
    PClip bob = invoke(env, "Bob", { child });
    PClip f[2] = { invoke(env, "SelectEven", { bob }), invoke(env, "SelectOdd", { bob }) };
    for (int i = 0; i < 2; ++i)
      fields[i] = invoke(env, "HorizontalReduceBy2", { invoke(env, "StackHorizontal", { f[i], f[1 - i] }) });
  }

  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override
  {
    n = clamp(n);
    PVideoFrame src = child->GetFrame(n, env);
    const Analysis a = shared->analyzer.analyze(src, shared->first);
    if (debug == 1) return overlay(a, env)->GetFrame(n, env);
    const bool listed = a.verdict >= Analysis::NR;
    list->add(n, listed ? DecombUCF::line(n, a, shared->analyzer.average_luma(src), true) : std::string());
    return listed ? picture(n, a, env)->GetFrame(n, env) : src;
  }

  int __stdcall SetCacheHints(int cachehints, int) override { return cachehints == CACHE_GET_MTMODE ? MT_SERIALIZED : 0; }
};

// debug=2
class ShowFieldDiff : public Filter
{
  const Shared shared;
public:
  explicit ShowFieldDiff(Shared s) : Filter(s->source), shared(std::move(s)) {}
  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override
  {
    n = clamp(n);
    const double d = shared->analyzer.field_diff(child->GetFrame(n, env));
    PClip c = subtitle(env, child, format("Frame = %d  Diff = %.0f (sad)", n, d * vi.width * vi.height / 100.0));
    return subtitle(env, c, format("%f", d), 40)->GetFrame(n, env);
  }
  int __stdcall SetCacheHints(int cachehints, int) override { return cachehints == CACHE_GET_MTMODE ? MT_SERIALIZED : 0; }
};

// debug=3: what is measured. First the "con" clip,
class Residue : public Filter
{
  const Shared shared;
  const int chroma;
public:
  Residue(Shared s, int ch) : Filter(s->source), shared(std::move(s)), chroma(ch)
  {
    vi.width -= 8;
    vi.height = vi.height / 2 - 8;
    vi.num_frames *= 2;
  }
  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override
  {
    n = clamp(n);
    PVideoFrame src = child->GetFrame(n / 2, env), dst = env->NewVideoFrameP(vi, &src);
    for (int p : { PLANAR_Y, PLANAR_U, PLANAR_V })
      if (chroma == (p == PLANAR_Y ? 1 : 0)) // not measured
        memset(dst->GetWritePtr(p), 128, size_t(dst->GetPitch(p)) * dst->GetHeight(p));
      else
        shared->analyzer.residue(src, p, (n & 1) ? 1 - shared->first : shared->first, dst->GetWritePtr(p), dst->GetPitch(p));
    return dst;
  }
};

// then both fields and the numbers
class ShowResidue : public Filter
{
  const Kernels& k;
  const int chroma;
  PClip con;
  double difference(const PVideoFrame& a, const PVideoFrame* b, int p) const
  {
    uint64_t sum = 0;
    const int w = a->GetRowSize(p), h = a->GetHeight(p);
    for (int y = 0; y < h; ++y) {
      const uint8_t* s = a->GetReadPtr(p) + ptrdiff_t(a->GetPitch(p)) * y;
      sum += b ? k.sad(s, (*b)->GetReadPtr(p) + ptrdiff_t((*b)->GetPitch(p)) * y, w) : k.sad128(s, w);
    }
    return double(sum) / (double(w) * h);
  }
public:
  ShowResidue(PClip stacked, PClip c, int ch, const Kernels& kernels) : Filter(stacked), k(kernels), chroma(ch), con(c) {}
  static PClip create(Shared s, int chroma, const Kernels& k, IScriptEnvironment* env)
  {
    PClip con = invoke(env, "InternalCache", { new Residue(s, chroma) });
    PClip first = invoke(env, "SelectEven", { con }), second = invoke(env, "SelectOdd", { con });
    first = invoke(env, "Interleave", { first, first });
    second = invoke(env, "Invert", { invoke(env, "Interleave", { second, second }) });
    return new ShowResidue(invoke(env, "StackVertical", { con, invoke(env, "Merge", { first, second }) }), con, chroma, k);
  }
  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override
  {
    n = clamp(n);
    PVideoFrame f[2] = { con->GetFrame(n & ~1, env), con->GetFrame(n | 1, env) };
    const double y2 = difference(f[0], &f[1], PLANAR_Y) / 2;
    const double uv2 = (difference(f[0], &f[1], PLANAR_U) + difference(f[0], &f[1], PLANAR_V)) / 4;
    const std::string y = "[Y : " + format("%f", difference(f[n & 1], nullptr, PLANAR_Y)).substr(0, 8) + "]";
    const std::string uv = "[UV : " + format("%f", (difference(f[n & 1], nullptr, PLANAR_U) + difference(f[n & 1], nullptr, PLANAR_V)) / 2).substr(0, 8) + "]";
    PClip c = subtitle(env, child, format("navg2 : %.2f", chroma == 0 ? y2 : chroma == 1 ? uv2 : (y2 + uv2) / 2), vi.height / 2);
    c = subtitle(env, c, " Noise  " + (chroma == 0 ? y : chroma == 1 ? uv : y + "  " + uv), 22);
    return subtitle(env, c, format("frame = %.1f", n / 2.0))->GetFrame(n, env);
  }
  int __stdcall SetCacheHints(int cachehints, int) override { return cachehints == CACHE_GET_MTMODE ? MT_SERIALIZED : 0; }
};

// debug=6: does what the list says, in the format of ConditionalReader
class FromList : public Filter
{
  const Shared shared;
  const PClip nr;
  PClip blank[4];
  std::vector<int> flags;

  void read(const char* file, IScriptEnvironment* env)
  {
    FILE* f = fopen(file, "r");
    if (!f) env->ThrowError("DecombUCF: cannot read '%s'", file);
    std::unique_ptr<FILE, int (*)(FILE*)> closer(f, fclose);
    std::vector<int> value(vi.num_frames, -1);
    int fallback = 0, offset = 0, number = 0;
    char text[4096];
    auto set = [&](int from, int to, int v) {
      for (int64_t n = std::max<int64_t>(int64_t(from) + offset, 0); n <= std::min<int64_t>(int64_t(to) + offset, vi.num_frames - 1); ++n) value[n] = v;
    };
    while (fgets(text, sizeof(text), f)) {
      ++number;
      if (!strchr(text, '\n')) // the rest of a very long line
        for (int c; (c = fgetc(f)) != EOF && c != '\n'; ) {}
      if (char* comment = strchr(text, '#')) *comment = 0;
      char word[16];
      int a, b, v, w;
      if (sscanf(text, " %15s", word) != 1) continue;
      bool ok = true;
      if (!_stricmp(word, "TYPE")) ok = sscanf(text, " %*s %15s", word) == 1 && !_stricmp(word, "INT");
      else if (!_stricmp(word, "DEFAULT")) ok = sscanf(text, " %*s %d", &fallback) == 1;
      else if (!_stricmp(word, "OFFSET")) ok = sscanf(text, " %*s %d", &offset) == 1;
      else if (!_stricmp(word, "R")) {
        ok = sscanf(text, " %*s %d %d %d", &a, &b, &v) == 3 && a <= b;
        if (ok) set(a, b, v);
      }
      else if (!_stricmp(word, "I")) {
        ok = sscanf(text, " %*s %d %d %d %d", &a, &b, &v, &w) == 4 && a <= b;
        for (int n = a; ok && n <= b; ++n) set(n, n, a == b ? v : int(v + double(w - v) * (n - a) / (b - a) + 0.5));
      }
      else {
        ok = sscanf(text, " %d %d", &a, &v) == 2;
        if (ok) set(a, a, v);
      }
      if (!ok) env->ThrowError("DecombUCF: cannot understand line %d of '%s'", number, file);
    }
    flags = value;
    for (int n = 0; n < vi.num_frames; ++n) {
      if (flags[n] < 0) flags[n] = fallback;
      if (flags[n] < 0 || flags[n] > 9) env->ThrowError("DecombUCF: the flag for frame %d in '%s' must be between 0 and 9", n, file);
    }
  }

public:
  FromList(Shared s, PClip noise, const char* file, IScriptEnvironment* env) : Filter(s->source), shared(std::move(s)), nr(noise)
  {
    read(file, env);
    const int color[4] = { 0x108080, 0xEB8080, 0x008080, 0xFF8080 };
    const char* names[] = { nullptr, "color_yuv" };
    for (int i = 0; i < 4; ++i) blank[i] = invoke(env, "BlankClip", { child, color[i] }, names);
  }

  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override
  {
    n = clamp(n);
    // a copy of the neighbour, as it comes out by its own flag
    if (flags[n] == 4) n = clamp(n - 1);
    else if (flags[n] == 5) n = clamp(n + 1);
    switch (flags[n]) {
      case 1: return shared->keep[0]->GetFrame(n, env);
      case 2: return shared->keep[1]->GetFrame(n, env);
      case 3: return nr->GetFrame(n, env);
      case 6: case 7: case 8: case 9: return blank[flags[n] - 6]->GetFrame(n, env);
    }
    return child->GetFrame(n, env);
  }
};

// a number the way the script puts it into another script
std::string text_of(const AVSValue& v, double def)
{
  // a script function turns the integers it gets for "float" into floats
  if (v.Defined()) return format("%f", v.AsFloat());
  return def == int(def) ? std::to_string(int(def)) : format("%f", def);
}

AVSValue __cdecl Create(AVSValue args, void*, IScriptEnvironment* env)
{
  enum { CLIP, Y1, X1 = Y1 + 5, OFF_T = X1 + 5, OFF_B, TH_MODE, FD_THRESH, NAMAX_THRESH, NAMAX_DIFF,
    NRT1Y, NRT2Y, NRT2X, NRW, NR, CHROMA, DEBUG, TXT_FILE, FRAME_CACHE };
  PClip clip = args[CLIP].AsClip();
  const VideoInfo& vi = clip->GetVideoInfo();
  if (!vi.HasVideo() || !vi.IsPlanar() || vi.BitsPerComponent() != 8 || !(vi.Is420() || vi.Is422() || vi.Is444()))
    env->ThrowError("DecombUCF: the clip must be 8-bit planar YUV (YV12, YV16 or YV24)");
  if (vi.IsFieldBased()) env->ThrowError("DecombUCF: the clip must be frame based");
  if (vi.width < 64 || vi.height < 64 || (vi.height & (vi.Is420() ? 3 : 1)))
    env->ThrowError("DecombUCF: the frame must be at least 64x64, and its height a multiple of %d", vi.Is420() ? 4 : 2);

  auto choice = [&](int i, const char* name, int def, int most) {
    const int v = args[i].AsInt(def);
    if (v < 0 || v > most) env->ThrowError("DecombUCF: %s must be between 0 and %d", name, most);
    return v;
  };
  const int mode = choice(TH_MODE, "th_mode", 0, 10);
  const int debug = choice(DEBUG, "debug", 0, 7);

  Settings s;
  s.chroma = choice(CHROMA, "chroma", 1, 2);
  static const int presets[10][11] = {
    { 15, 13, 14, 15, 15, 15, 15, 15, 17, 20, 22 }, // y1 for th_mode 0 to 10, and so on
    { 20, 17, 18, 19, 20, 20, 21, 22, 25, 32, 37 },
    { 23, 17, 20, 21, 23, 23, 23, 24, 28, 38, 44 },
    { 45, 20, 40, 43, 43, 45, 45, 45, 47, 52, 52 },
    { 63, 50, 50, 63, 63, 63, 63, 63, 64, 66, 66 },
    { 20, 20, 19, 20, 20, 20, 20, 20, 20, 21, 22 }, // x1
    { 28, 28, 28, 28, 28, 28, 28, 28, 28, 30, 32 },
    { 36, 32, 36, 36, 36, 36, 36, 35, 33, 36, 35 },
    { 41, 37, 42, 41, 41, 41, 41, 41, 41, 40, 40 },
    { 50, 50, 50, 53, 53, 50, 50, 50, 48, 48, 48 } };
  for (int i = 0; i < 5; ++i) {
    s.y[i] = mode ? presets[i][mode] : args[Y1 + i].AsDblDef(presets[i][0]);
    s.x[i] = mode ? presets[5 + i][mode] : args[X1 + i].AsDblDef(presets[5 + i][0]);
  }
  auto number = [&](int i, double def) { return atof(text_of(args[i], def).c_str()); };
  s.off_t = number(OFF_T, 0);
  s.off_b = number(OFF_B, 0);
  s.fd_thresh = number(FD_THRESH, 128);
  s.fd_text = text_of(args[FD_THRESH], 128);
  s.namax_thresh = number(NAMAX_THRESH, 82);
  s.namax_text = text_of(args[NAMAX_THRESH], 82);
  s.namax_diff = args[NAMAX_DIFF].AsInt(38);
  s.nrt1y = number(NRT1Y, 28);
  s.nrt2y = number(NRT2Y, 36);
  s.nrt2x = number(NRT2X, 53.5);
  s.nrw = number(NRW, 2);

  const char* file = args[TXT_FILE].AsString("");
  if (debug >= 4 && !*file) env->ThrowError("DecombUCF: debug=%d needs txt_file", debug);

  // The bob looks at several frames around the current one, from several threads.
  clip = env->Invoke("InternalCache", clip).AsClip();
  clip->SetCacheHints(CACHE_SET_MIN_CAPACITY, std::max(args[FRAME_CACHE].AsInt(10), 16));

  const int cpu = env->GetCPUFlags();
  const Kernels& k = cpu & CPUF_AVX2 ? kernels_avx2 : cpu & CPUF_AVX ? kernels_avx : cpu & CPUF_SSE4_1 ? kernels_sse41 : kernels_sse2;
  Shared shared = std::make_shared<Common>(clip, s, k, env);
  PClip nr = debug == 2 || debug == 3 || debug == 4 || debug == 5 ? clip
    : noise_filter(clip, shared, args[NR].AsString("NOOP()"), debug != 6, env);

  FrameList* list = nullptr;
  if (debug == 4 || debug == 5 || debug == 7) {
    std::string script;
    try { script = env->Invoke("ScriptFile", AVSValue(nullptr, 0)).AsString(""); }
    catch (const IScriptEnvironment::NotFound&) {}
    list = new FrameList(file, "TYPE INT\nDEFAULT 0\n"
      "#flag:[0:NOP] [1:Bob 1st field] [2:Bob 2nd f.] [3:NR] [4:Copy bef. Frame] [5:Copy next F.] [6:Black16(TV)] [7:White235(TV)] [8:Black0(PC)] [9:White255(PC)]\n"
      "#\"" + script + "\"\n" + format("#[chroma:%d] [nrt(nmax):%.1f]\n", s.chroma, s.nrt1y)
      + "\n#frame\tflag\t#diff\t\tdiff1\tnavg1\tnmin\tluma\tdiff_th\tnrt\n", vi.num_frames, env);
  }
  switch (debug) {
    case 1: case 5: return new Show(shared, s, nr, debug, list, file, env);
    case 2: return new ShowFieldDiff(shared);
    case 3: return ShowResidue::create(shared, s.chroma, k, env);
    case 6: return new FromList(shared, nr, file, env);
  }
  return new DecombUCF(shared, nr, debug, list);
}

} // namespace

extern "C" __declspec(dllexport) const char* __stdcall AvisynthPluginInit3(IScriptEnvironment* env, const AVS_Linkage* const vectors)
{
  AVS_linkage = vectors;
  try { env->CheckVersion(9); }
  catch (const AvisynthError&) { env->ThrowError("DecombUCF: AviSynth+ 3.7.1 or later is needed"); }
  env->AddFunction("DecombUCF", "c[y1]f[y2]f[y3]f[y4]f[y5]f[x1]f[x2]f[x3]f[x4]f[x5]f[off_t]f[off_b]f[th_mode]i[fd_thresh]f"
    "[namax_thresh]f[namax_diff]i[nrt1y]f[nrt2y]f[nrt2x]f[nrw]f[nr]s[chroma]i[debug]i[txt_file]s[frame_cache]i", Create, nullptr);
  return "DecombUCF";
}
