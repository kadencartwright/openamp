#include <algorithm>
#include <cmath>

#include "nodes/fx_nodes.h"

namespace openamp {

namespace {
constexpr float kMaxBaseMs = 25.f;
constexpr float kMaxSweepMs = 6.f;  // depth 1 = +-3 ms around the base delay
constexpr double kTwoPi = 6.283185307179586;

// 4-point Hermite read, d >= 2 samples behind the write head.
inline float readHermite(const float* b, int size, int write, float d) noexcept {
  const int di = int(d);
  const float t = d - float(di);
  auto at = [&](int k) noexcept {  // k samples behind write
    int i = write - k;
    while (i < 0) i += size;
    return b[i];
  };
  const float xm1 = at(di - 1), x0 = at(di), x1 = at(di + 1), x2 = at(di + 2);
  const float c1 = 0.5f * (x1 - xm1);
  const float c2 = xm1 - 2.5f * x0 + 2.f * x1 - 0.5f * x2;
  const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
  return ((c3 * t + c2) * t + c1) * t + x0;
}
}  // namespace

ChorusNode::ChorusNode(std::string id)
    : Node(std::move(id), "chorus", 2, 2,
           {ParamDesc::cont("rate_hz", "Rate", "Hz", 0.05f, 5.f, 0.6f, true),
            ParamDesc::cont("depth", "Depth", "", 0.f, 1.f, 0.35f),
            ParamDesc::cont("delay_ms", "Delay", "ms", 3.f, kMaxBaseMs, 8.f),
            ParamDesc::cont("mix", "Mix", "", 0.f, 1.f, 0.4f),
            ParamDesc::cont("width", "Width", "", 0.f, 1.f, 1.f),
            ParamDesc::cont("tone_hz", "Tone", "Hz", 1000.f, 20000.f, 9000.f, true)}) {}

void ChorusNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  size_ = int(sr * (kMaxBaseMs + kMaxSweepMs) * 0.001) + 8;
  for (auto& l : line_) {
    l.resize(std::size_t(size_));
    l.clear();
  }
  write_ = 0;
  phase_ = 0.0;
  mix_.prepare(sr, 20.f, param(3));
  depth_.prepare(sr, 50.f, param(1));
  base_.prepare(sr, 100.f, param(2));
  width_.prepare(sr, 50.f, param(4));
  lp_[0] = lp_[1] = 0.f;
}

void ChorusNode::process(const float* const* in, float* const* out, int n) noexcept {
  const float sr = float(sampleRate_);
  mix_.setTarget(param(3));
  depth_.setTarget(param(1));
  base_.setTarget(param(2));
  width_.setTarget(param(4));
  const double inc = double(param(0)) / sampleRate_;
  const float lpCoef = 1.f - std::exp(-float(kTwoPi) * param(5) / sr);
  const float msToSamples = 0.001f * sr;
  for (int i = 0; i < n; ++i) {
    const float xl = in[0] ? in[0][i] : 0.f;
    const float xr = in[1] ? in[1][i] : xl;
    line_[0].data()[write_] = xl;
    line_[1].data()[write_] = xr;
    const float depthMs = depth_.next() * kMaxSweepMs * 0.5f;
    const float baseMs = base_.next();
    const double offset = 0.5 * double(width_.next());  // up to 180 degrees between L and R
    const float ml = float(std::sin(kTwoPi * phase_));
    const float mr = float(std::sin(kTwoPi * (phase_ + offset)));
    const float dl = std::max(2.f, (baseMs + depthMs * (1.f + ml)) * msToSamples);
    const float dr = std::max(2.f, (baseMs + depthMs * (1.f + mr)) * msToSamples);
    const float wl = readHermite(line_[0].data(), size_, write_, dl);
    const float wr = readHermite(line_[1].data(), size_, write_, dr);
    lp_[0] += (wl - lp_[0]) * lpCoef;
    lp_[1] += (wr - lp_[1]) * lpCoef;
    const float m = mix_.next();
    out[0][i] = xl * (1.f - 0.5f * m) + lp_[0] * m;
    out[1][i] = xr * (1.f - 0.5f * m) + lp_[1] * m;
    write_ = write_ + 1 == size_ ? 0 : write_ + 1;
    phase_ += inc;
    if (phase_ >= 1.0) phase_ -= 1.0;
  }
}

}  // namespace openamp
