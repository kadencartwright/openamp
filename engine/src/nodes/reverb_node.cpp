#include <cmath>

#include "nodes/fx_nodes.h"

namespace openamp {

namespace {
// Mutually prime-ish base lengths (ms) for size = 1.0.
constexpr float kBaseMs[ReverbNode::kLines] = {29.7f, 37.1f, 41.1f, 43.7f, 53.3f, 59.9f, 67.7f, 73.1f};
constexpr float kMaxSize = 1.6f;
constexpr float kMaxPreMs = 250.f;
}  // namespace

ReverbNode::ReverbNode(std::string id)
    : Node(std::move(id), "reverb", 2, 2,
           {ParamDesc::cont("mix", "Mix", "", 0.f, 1.f, 0.2f),
            ParamDesc::cont("decay_s", "Decay", "s", 0.2f, 12.f, 1.8f, true),
            ParamDesc::cont("size", "Size", "", 0.3f, kMaxSize, 1.f),
            ParamDesc::cont("damping_hz", "Damping", "Hz", 1000.f, 18000.f, 7000.f, true),
            ParamDesc::cont("predelay_ms", "Pre-delay", "ms", 0.f, kMaxPreMs, 12.f),
            ParamDesc::cont("lowcut_hz", "Low cut", "Hz", 20.f, 600.f, 120.f, true)}) {}

void ReverbNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  for (int k = 0; k < kLines; ++k) {
    lines_[k].resize(std::size_t(sr * kBaseMs[k] * kMaxSize * 0.001) + 8);
    pos_[k] = 0;
    lpState_[k] = 0.f;
  }
  preSize_ = int(sr * kMaxPreMs * 0.001) + maxBlock + 2;
  for (auto& p : pre_) p.resize(std::size_t(preSize_));
  preWrite_ = 0;
  mix_.prepare(sr, 20.f, param(0));
  last_.fill(-1.f);
  updateLines();
}

void ReverbNode::updateLines() noexcept {
  const std::array<float, 4> now{param(1), param(2), param(3), param(5)};
  if (now == last_) return;
  last_ = now;
  const double sr = sampleRate_;
  const float decay = now[0], size = now[1];
  const float dampCoef = 1.f - std::exp(-2.f * float(M_PI) * now[2] / float(sr));
  for (int k = 0; k < kLines; ++k) {
    const int maxLen = int(lines_[k].size()) - 2;
    len_[k] = std::clamp(int(sr * kBaseMs[k] * size * 0.001), 8, maxLen);
    if (pos_[k] >= len_[k]) pos_[k] = 0;
    // RT60: gain per pass so that the loop decays 60 dB in `decay` seconds.
    g_[k] = std::pow(10.f, -3.f * float(len_[k]) / (decay * float(sr)));
    damp_[k] = dampCoef;
  }
  const auto hp = BiquadCoeffs::make(BiquadCoeffs::Type::HighPass, sr, now[3], 0.7071, 0);
  for (auto& b : lowCut_) b.c = hp;
}

void ReverbNode::process(const float* const* in, float* const* out, int n) noexcept {
  updateLines();
  mix_.setTarget(param(0));
  const int preDelay = std::clamp(int(param(4) * 0.001f * float(sampleRate_)), 0, preSize_ - 1);
  float* pl = pre_[0].data();
  float* pr = pre_[1].data();
  constexpr float inScale = 0.35f;
  constexpr float householder = 2.f / float(kLines);
  for (int i = 0; i < n; ++i) {
    const float xl = in[0] ? in[0][i] : 0.f;
    const float xr = in[1] ? in[1][i] : 0.f;
    pl[preWrite_] = lowCut_[0].tick(xl);
    pr[preWrite_] = lowCut_[1].tick(xr);
    int rp = preWrite_ - preDelay;
    if (rp < 0) rp += preSize_;
    const float il = pl[rp] * inScale, ir = pr[rp] * inScale;
    preWrite_ = preWrite_ + 1 == preSize_ ? 0 : preWrite_ + 1;

    float y[kLines];
    float sum = 0.f;
    for (int k = 0; k < kLines; ++k) {
      const float v = lines_[k].data()[pos_[k]];
      lpState_[k] += (v - lpState_[k]) * damp_[k];
      y[k] = lpState_[k] * g_[k];
      sum += y[k];
    }
    const float s = sum * householder;
    for (int k = 0; k < kLines; ++k) {
      const float injected = (k & 1) ? ir : il;
      const float sign = (k & 2) ? -1.f : 1.f;
      lines_[k].data()[pos_[k]] = (y[k] - s) + injected * sign;
      pos_[k] = pos_[k] + 1 >= len_[k] ? 0 : pos_[k] + 1;
    }
    const float wl = y[0] - y[2] + y[4] - y[6];
    const float wr = y[1] - y[3] + y[5] - y[7];
    const float m = mix_.next();
    out[0][i] = xl * (1.f - m) + wl * m;
    out[1][i] = xr * (1.f - m) + wr * m;
  }
}

}  // namespace openamp
