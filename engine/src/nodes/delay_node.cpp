#include <algorithm>
#include <cmath>

#include "nodes/fx_nodes.h"

namespace openamp {

namespace {
constexpr float kMaxDelayMs = 2000.f;
constexpr float kMaxSpreadMs = 60.f;
}  // namespace

DelayNode::DelayNode(std::string id)
    : Node(std::move(id), "delay", 2, 2,
           {ParamDesc::cont("time_ms", "Time", "ms", 1.f, kMaxDelayMs, 380.f, true),
            ParamDesc::cont("spread_ms", "Spread", "ms", 0.f, kMaxSpreadMs, 12.f),
            ParamDesc::cont("feedback", "Feedback", "", 0.f, 0.95f, 0.35f),
            ParamDesc::cont("mix", "Mix", "", 0.f, 1.f, 0.25f),
            ParamDesc::cont("tone_hz", "Tone", "Hz", 800.f, 20000.f, 6000.f, true),
            ParamDesc::toggle("ping_pong", "Ping-pong", false),
            ParamDesc::choice("sync", "Sync", {"free", "1/4", "dotted 1/8", "1/8", "1/4 triplet", "1/2"}, 0),
            ParamDesc::cont("bpm", "Tempo", "BPM", 40.f, 240.f, 120.f)}) {}

float DelayNode::effectiveTimeMs() const noexcept {
  const int sync = std::clamp(int(param(6) + 0.5f), 0, 5);
  if (sync == 0) return param(0);
  return std::clamp(60000.f / std::max(40.f, param(7)) * kSyncFactors[sync], 1.f, kMaxDelayMs);
}

void DelayNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  size_ = int(sr * (kMaxDelayMs + kMaxSpreadMs) * 0.001) + maxBlock + 4;
  for (auto& l : line_) l.resize(std::size_t(size_));
  write_ = 0;
  // Slow ramps make delay-time changes glide (tape-like) instead of clicking.
  timeL_.prepare(sr, 250.f, effectiveTimeMs() * 0.001f * float(sr));
  timeR_.prepare(sr, 250.f, (effectiveTimeMs() + param(1)) * 0.001f * float(sr));
  mix_.prepare(sr, 20.f, param(3));
  fb_.prepare(sr, 20.f, param(2));
  lp_[0] = lp_[1] = 0.f;
}

inline float DelayNode::read(int ch, float d) const noexcept {
  // Integer/fraction split keeps indices exact (a float read position loses
  // precision near the wrap point of a ~100k-sample line).
  const int di = int(d);
  const float frac = d - float(di);
  int i0 = write_ - di;
  if (i0 < 0) i0 += size_;
  const int i1 = i0 == 0 ? size_ - 1 : i0 - 1;  // one sample further back
  const float* b = line_[ch].data();
  return b[i0] + (b[i1] - b[i0]) * frac;
}

void DelayNode::process(const float* const* in, float* const* out, int n) noexcept {
  const float sr = float(sampleRate_);
  const float timeMs = effectiveTimeMs();
  timeL_.setTarget(timeMs * 0.001f * sr);
  timeR_.setTarget((timeMs + param(1)) * 0.001f * sr);
  fb_.setTarget(param(2));
  mix_.setTarget(param(3));
  const float lpCoef = 1.f - std::exp(-2.f * float(M_PI) * param(4) / sr);
  const bool ping = param(5) >= 0.5f;
  float* bl = line_[0].data();
  float* br = line_[1].data();
  for (int i = 0; i < n; ++i) {
    const float xl = in[0] ? in[0][i] : 0.f;
    const float xr = in[1] ? in[1][i] : 0.f;
    const float dl = read(0, std::max(1.f, timeL_.next()));
    const float dr = read(1, std::max(1.f, timeR_.next()));
    lp_[0] += (dl - lp_[0]) * lpCoef;
    lp_[1] += (dr - lp_[1]) * lpCoef;
    const float fb = fb_.next();
    if (ping) {
      // Mono sum enters the left line; the lines feed each other.
      bl[write_] = 0.5f * (xl + xr) + lp_[1] * fb;
      br[write_] = lp_[0] * fb;
    } else {
      bl[write_] = xl + lp_[0] * fb;
      br[write_] = xr + lp_[1] * fb;
    }
    const float m = mix_.next();
    out[0][i] = xl * (1.f - m) + dl * m;
    out[1][i] = xr * (1.f - m) + dr * m;
    write_ = write_ + 1 == size_ ? 0 : write_ + 1;
  }
}

}  // namespace openamp
