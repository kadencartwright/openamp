// Ambient reverb, ported from the Cloud Seed reverb algorithm.
//
// Derived from Cloud Seed Core (https://github.com/GhostNoteAudio/CloudSeedCore):
//
//   Copyright (c) 2024 Ghost Note Engineering Ltd
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy
//   of this software and associated documentation files (the "Software"), to
//   deal in the Software without restriction, including without limitation the
//   rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
//   sell copies of the Software, and to permit persons to whom the Software is
//   furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in
//   all copies or substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
//   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
//   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
//   FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
//   IN THE SOFTWARE.
//
// This rewrite (allocation-free, per-sample feedback, decay-calibrated shelves,
// pedal-style controls) is part of OpenAmp and is not made or endorsed by Ghost
// Note Audio. See ambient_node.h for the differences.
#include "nodes/ambient_node.h"

#include <algorithm>
#include <cmath>

namespace openamp {

namespace ambient {

void ModDelay::allocate(int maxDelaySamples) {
  size = std::max(4, maxDelaySamples + 4);
  buf.resize(std::size_t(size));
  w = 0;
  count = 0;
}

void ModDelay::clear() noexcept {
  buf.clear();
  w = 0;
}

inline void ModDelay::update() noexcept {
  phase += phaseInc;
  if (phase >= 1.f) phase -= std::floor(phase);
  base += (target - base) * glide;
  modAmt += (modTarget - modAmt) * glide;
  float t = base + modAmt * std::sin(2.f * float(M_PI) * phase);
  d = std::clamp(t, 1.f, float(size - 2));
}

inline float ModDelay::read() const noexcept {
  const int di = int(d);
  const float frac = d - float(di);
  int i0 = w - di;
  if (i0 < 0) i0 += size;
  const int i1 = i0 == 0 ? size - 1 : i0 - 1;
  const float* b = buf.data();
  return b[i0] + (b[i1] - b[i0]) * frac;
}

inline void ModDelay::write(float x) noexcept {
  buf.data()[w] = x;
  w = w + 1 == size ? 0 : w + 1;
  if (++count == kModUpdate) {
    count = 0;
    update();
  }
}

inline float ModAllpass::tick(float x) noexcept {
  const float bo = line.read();
  const float v = x + g * bo;
  line.write(v);
  return bo - g * v;
}

}  // namespace ambient

namespace {
constexpr float kMaxPreMs = 500.f;
// Line length at size 0..1 (before the per-line 0.5..1.5 spread).
constexpr float kLineMinMs = 25.f, kLineRatio = 12.f;  // 25 .. 300 ms
constexpr float kLineSpreadMax = 1.5f;
constexpr float kLineModMs = 2.0f;   // at Mod depth 1
constexpr float kLateModMs = 0.5f;
constexpr float kEarlyModMs = 0.3f;
constexpr float kLateBaseMinMs = 8.f, kLateBaseRangeMs = 32.f;    // 8 .. 40 ms
constexpr float kEarlyBaseMinMs = 4.f, kEarlyBaseRangeMs = 12.f;  // 4 .. 16 ms
constexpr float kCross = 0.2f;        // L/R input cross-feed
constexpr float kHighRatio = 0.35f;   // RT60 above Damping relative to Decay
constexpr float kLowShelfHz = 250.f;
constexpr float kGlideMs = 200.f;     // size changes glide (no clicks)
constexpr float kWetGain = 0.75f;
// Longer decays pile up more energy (about +15 dB from 1 s to 30 s); scaling the
// wet level by (decay / 6 s)^-0.2 keeps that to ~4 dB, so turning up Decay
// mostly lengthens the tail instead of making it much louder.
constexpr float kDecayRef = 6.f, kDecayComp = 0.2f;

// Cloud Seed's LCG (a = 22695477, c = 1), 32-bit state.
struct Lcg {
  std::uint32_t x;
  float next() noexcept {
    x = x * 22695477u + 1u;
    return float(x >> 8) * (1.f / 16777216.f);  // [0, 1)
  }
};

float lineMs(float size) { return kLineMinMs * std::pow(kLineRatio, std::clamp(size, 0.f, 1.f)); }
}  // namespace

AmbientReverbNode::AmbientReverbNode(std::string id)
    : Node(std::move(id), "ambient", 2, 2,
           {ParamDesc::cont("mix", "Mix", "", 0.f, 1.f, 0.35f),
            ParamDesc::cont("decay_s", "Decay", "s", 0.5f, 30.f, 6.f, true),
            ParamDesc::cont("size", "Size", "", 0.f, 1.f, 0.6f),
            ParamDesc::cont("diffusion", "Diffusion", "", 0.f, 1.f, 0.8f),
            ParamDesc::cont("predelay_ms", "Pre-delay", "ms", 0.f, kMaxPreMs, 20.f),
            ParamDesc::cont("mod_depth", "Mod depth", "", 0.f, 1.f, 0.4f),
            ParamDesc::cont("mod_rate_hz", "Mod rate", "Hz", 0.05f, 4.f, 0.35f, true),
            ParamDesc::cont("low_end", "Low end", "", 0.f, 1.f, 0.6f),
            ParamDesc::cont("damping_hz", "Damping", "Hz", 1000.f, 16000.f, 6000.f, true),
            ParamDesc::cont("lowcut_hz", "Low cut", "Hz", 20.f, 600.f, 80.f, true)}) {
  // Fixed random tunings, different per channel (stereo decorrelation).
  std::uint32_t seeds[2] = {0x2f1d3a5bu, 0x9e3779b9u};
  for (int c = 0; c < 2; ++c) {
    Lcg r{seeds[c]};
    auto& C = ch_[std::size_t(c)];
    for (int s = 0; s < kEarlyStages; ++s) {
      C.earlyScale[s] = 0.1f * std::pow(10.f, r.next());  // 0.1 .. 1.0, log-spread
      C.earlyModScale[s] = 0.85f + 0.3f * r.next();
      C.earlyRateScale[s] = 0.85f + 0.3f * r.next();
    }
    for (int k = 0; k < kLines; ++k) {
      // Stratified 0.5 .. 1.5 so no two lines land on the same length.
      C.lineScale[k] = 0.5f + (float(k) + 0.15f + 0.7f * r.next()) / float(kLines);
      C.lineModScale[k] = 0.7f + 0.3f * r.next();
      C.lineRateScale[k] = 0.7f + 0.3f * r.next();
      for (int s = 0; s < kLateStages; ++s) {
        C.lateScale[k][s] = 0.1f * std::pow(10.f, r.next());
        C.lateModScale[k][s] = 0.85f + 0.3f * r.next();
        C.lateRateScale[k][s] = 0.85f + 0.3f * r.next();
      }
    }
    for (auto& ap : C.early) ap.line.phase = r.next();
    for (auto& l : C.lines) {
      l.delay.phase = r.next();
      for (auto& ap : l.diff) ap.line.phase = r.next();
    }
  }
}

void AmbientReverbNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  const float ms = float(sr) * 0.001f;
  const int lineMax = int(std::ceil(lineMs(1.f) * kLineSpreadMax * ms + kLineModMs * ms));
  const int lateMax = int(std::ceil((kLateBaseMinMs + kLateBaseRangeMs + kLateModMs) * ms));
  const int earlyMax = int(std::ceil((kEarlyBaseMinMs + kEarlyBaseRangeMs + kEarlyModMs) * ms));
  for (auto& C : ch_) {
    C.lowCut.reset();
    for (auto& ap : C.early) ap.line.allocate(earlyMax);
    for (auto& l : C.lines) {
      l.delay.allocate(lineMax);
      for (auto& ap : l.diff) ap.line.allocate(lateMax);
      l.lowShelf.reset();
      l.highShelf.reset();
      l.state = 0.f;
    }
  }
  preSize_ = int(kMaxPreMs * ms) + maxBlock + 2;
  for (auto& p : pre_) p.resize(std::size_t(preSize_));
  preWrite_ = 0;
  for (auto& b : x_) b.resize(std::size_t(maxBlock));
  for (auto& b : dry_) b.resize(std::size_t(maxBlock));
  wet_.resize(std::size_t(maxBlock));
  mixBuf_.resize(std::size_t(maxBlock));
  wg_.resize(std::size_t(maxBlock));
  mix_.prepare(sr, 20.f, param(0));
  preDelay_.prepare(sr, kGlideMs, param(4) * ms);
  updateParams(true);
  wetGain_.prepare(sr, 50.f, wetTarget_);
}

void AmbientReverbNode::updateParams(bool force) noexcept {
  const std::array<float, 9> now{param(1), param(2), param(3), param(5), param(6),
                                 param(7), param(8), param(9), 0.f};
  if (!force && now == last_) return;
  last_ = now;
  const float sr = float(sampleRate_), ms = sr * 0.001f;
  const float decay = std::max(0.1f, now[0]), size = now[1], diffusion = now[2];
  const float depth = now[3], rate = now[4], lowEnd = now[5], dampHz = now[6], lowCutHz = now[7];
  const float lowRatio = 0.15f + 0.85f * lowEnd;
  wetTarget_ = kWetGain / 2.8284271f * std::pow(decay / kDecayRef, -kDecayComp);  // / sqrt(kLines)
  const float glide = 1.f - std::exp(-float(ambient::ModDelay::kModUpdate) / (kGlideMs * ms));
  const float perUpdate = float(ambient::ModDelay::kModUpdate) / sr;  // seconds per mod update

  const float earlyG = 0.75f * diffusion;
  const float lateG = 0.15f + 0.7f * diffusion;
  const float earlyBase = (kEarlyBaseMinMs + kEarlyBaseRangeMs * size) * ms;
  const float lateBase = (kLateBaseMinMs + kLateBaseRangeMs * size) * ms;
  const float lineBase = lineMs(size) * ms;
  const auto hp = BiquadCoeffs::make(BiquadCoeffs::Type::HighPass, sampleRate_, lowCutHz, 0.7071, 0);

  for (auto& C : ch_) {
    C.lowCut.c = hp;
    for (int s = 0; s < kEarlyStages; ++s) {
      auto& ap = C.early[std::size_t(s)];
      ap.g = earlyG;
      ap.line.target = std::max(1.f, earlyBase * C.earlyScale[s]);
      ap.line.modTarget = std::min(depth * kEarlyModMs * ms * C.earlyModScale[s], ap.line.target - 1.f);
      ap.line.phaseInc = rate * 1.3f * C.earlyRateScale[s] * perUpdate;
      ap.line.glide = glide;
      if (force) ap.line.base = ap.line.target, ap.line.modAmt = ap.line.modTarget;
    }
    for (int k = 0; k < kLines; ++k) {
      auto& l = C.lines[std::size_t(k)];
      l.delay.target = lineBase * C.lineScale[k];
      l.delay.modTarget = std::min(depth * kLineModMs * ms * C.lineModScale[k], l.delay.target - 2.f);
      l.delay.phaseInc = rate * C.lineRateScale[k] * perUpdate;
      l.delay.glide = glide;
      if (force) l.delay.base = l.delay.target, l.delay.modAmt = l.delay.modTarget;
      float loop = l.delay.target + 1.f;
      for (int s = 0; s < kLateStages; ++s) {
        auto& ap = l.diff[std::size_t(s)];
        ap.g = lateG;
        ap.line.target = std::max(1.f, lateBase * C.lateScale[k][s]);
        ap.line.modTarget = std::min(depth * kLateModMs * ms * C.lateModScale[k][s], ap.line.target - 1.f);
        ap.line.phaseInc = rate * 1.7f * C.lateRateScale[k][s] * perUpdate;
        ap.line.glide = glide;
        if (force) ap.line.base = ap.line.target, ap.line.modAmt = ap.line.modTarget;
        // An allpass delays by its line length on average over frequency.
        loop += ap.line.target;
      }
      // Mid-band gain per pass for a 60 dB decay in `decay` seconds; the shelves
      // shorten the decay below kLowShelfHz and above Damping.
      const float passDb = -60.f * loop / (decay * sr);
      l.fb = std::pow(10.f, passDb / 20.f);
      const float lowDb = std::max(-30.f, passDb * (1.f / lowRatio - 1.f));
      const float highDb = std::max(-30.f, passDb * (1.f / kHighRatio - 1.f));
      l.lowShelf.c = BiquadCoeffs::make(BiquadCoeffs::Type::LowShelf, sampleRate_, kLowShelfHz, 0.7071, lowDb);
      l.highShelf.c = BiquadCoeffs::make(BiquadCoeffs::Type::HighShelf, sampleRate_, dampHz, 0.7071, highDb);
    }
  }
  if (force)
    for (auto& C : ch_) {
      for (auto& ap : C.early) ap.line.update();
      for (auto& l : C.lines) {
        l.delay.update();
        for (auto& ap : l.diff) ap.line.update();
      }
    }
}

void AmbientReverbNode::process(const float* const* in, float* const* out, int n) noexcept {
  updateParams(false);
  mix_.setTarget(param(0));
  wetGain_.setTarget(wetTarget_);
  preDelay_.setTarget(std::clamp(param(4) * 0.001f * float(sampleRate_), 0.f, float(preSize_ - 2)));
  float* pd = wet_.data();  // pre-delay per sample (wet_ is free until the lines run)
  for (int i = 0; i < n; ++i) pd[i] = preDelay_.next();

  // A mono source wired to one input feeds both sides.
  const float* srcL = in[0] ? in[0] : in[1];
  const float* srcR = in[1] ? in[1] : in[0];
  float* dl = dry_[0].data();
  float* dr = dry_[1].data();
  float* m = mixBuf_.data();
  float* wg = wg_.data();
  for (int i = 0; i < n; ++i) {
    dl[i] = srcL ? srcL[i] : 0.f;
    dr[i] = srcR ? srcR[i] : 0.f;
    m[i] = mix_.next();
    wg[i] = wetGain_.next();
  }

  // Input conditioning: cross-feed, low cut, pre-delay (shared write index).
  int pw = preWrite_;
  for (int c = 0; c < 2; ++c) {
    Channel& C = ch_[std::size_t(c)];
    const float* a = c == 0 ? dl : dr;
    const float* b = c == 0 ? dr : dl;
    float* x = x_[c].data();
    float* p = pre_[c].data();
    pw = preWrite_;
    for (int i = 0; i < n; ++i) {
      p[pw] = C.lowCut.tick(a[i] * (1.f - kCross) + b[i] * kCross);
      const int di = int(pd[i]);
      const float frac = pd[i] - float(di);
      int r0 = pw - di;
      if (r0 < 0) r0 += preSize_;
      const int r1 = r0 == 0 ? preSize_ - 1 : r0 - 1;
      x[i] = p[r0] + (p[r1] - p[r0]) * frac;
      pw = pw + 1 == preSize_ ? 0 : pw + 1;
    }
  }
  preWrite_ = pw;

  for (int c = 0; c < 2; ++c) {
    Channel& C = ch_[std::size_t(c)];
    float* x = x_[c].data();
    for (auto& ap : C.early)
      for (int i = 0; i < n; ++i) x[i] = ap.tick(x[i]);
    float* w = wet_.data();
    for (int i = 0; i < n; ++i) w[i] = 0.f;
    for (auto& l : C.lines) {
      for (int i = 0; i < n; ++i) {
        float y = l.delay.read();
        l.delay.write(x[i] + l.state * l.fb);
        for (auto& ap : l.diff) y = ap.tick(y);
        y = l.highShelf.tick(l.lowShelf.tick(y));
        l.state = y;
        w[i] += y;
      }
    }
    const float* d = c == 0 ? dl : dr;
    float* o = out[c];
    for (int i = 0; i < n; ++i) o[i] = d[i] * (1.f - m[i]) + w[i] * wg[i] * m[i];
  }
}

}  // namespace openamp
