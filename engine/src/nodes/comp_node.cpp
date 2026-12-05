#include <algorithm>
#include <cmath>

#include "nodes/fx_nodes.h"

namespace openamp {

namespace {
struct Ratio {
  float slope;     // dB of gain reduction per dB over the threshold (1 - 1/ratio)
  float kneeDb;    // soft knee width
  float threshDb;  // threshold offset from kThresholdDb
  float colour;    // FET colour at full gain reduction
};
// Lower ratios have the softer knee, as the real unit does. "all" is the
// all-buttons trick: past limiting (loud notes come out slightly quieter),
// engaging a little earlier, and dirtier.
constexpr Ratio kRatios[] = {
    {1.f - 1.f / 4.f, 6.f, 0.f, 0.04f},
    {1.f - 1.f / 8.f, 4.f, 0.f, 0.04f},
    {1.f - 1.f / 12.f, 3.f, 0.f, 0.04f},
    {1.f - 1.f / 20.f, 2.f, 0.f, 0.04f},
    {1.1f, 8.f, -3.f, 0.12f},
};
constexpr float kMaxGrDb = 40.f;
constexpr float kFullColourGrDb = 24.f;
constexpr float kSlowAttackS = 0.15f;  // how long compression must last before the release lengthens
constexpr float kSlowReleaseMul = 5.f;
constexpr float kSlowShare = 0.7f;     // the long release tail starts this far down

inline float coef(double sr, double seconds) noexcept { return float(std::exp(-1.0 / std::max(1.0, sr * seconds))); }
}  // namespace

CompNode::CompNode(std::string id)
    : Node(std::move(id), "comp", 1, 1,
           {ParamDesc::cont("input_db", "Input", "dB", -20.f, 40.f, 6.f),
            ParamDesc::cont("output_db", "Output", "dB", -30.f, 20.f, 0.f),
            ParamDesc::cont("attack_ms", "Attack", "ms", 0.02f, 20.f, 2.f, true),
            ParamDesc::cont("release_ms", "Release", "ms", 50.f, 1100.f, 250.f, true),
            ParamDesc::choice("ratio", "Ratio", {"4:1", "8:1", "12:1", "20:1", "all"}, 0),
            ParamDesc::cont("mix", "Mix", "", 0.f, 1.f, 1.f)}) {}

void CompNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  inGain_.prepare(sr, 20.f, std::pow(10.f, param(0) / 20.f));
  outGain_.prepare(sr, 20.f, std::pow(10.f, param(1) / 20.f));
  mix_.prepare(sr, 20.f, std::clamp(param(5), 0.f, 1.f));
  grFast_ = grSlow_ = 0.f;
  dc_.prepare(sr, 5.0);
}

void CompNode::process(const float* const* in, float* const* out, int n) noexcept {
  inGain_.setTarget(std::pow(10.f, param(0) / 20.f));
  outGain_.setTarget(std::pow(10.f, param(1) / 20.f));
  mix_.setTarget(std::clamp(param(5), 0.f, 1.f));
  const Ratio& r = kRatios[std::clamp(int(param(4) + 0.5f), 0, 4)];
  const float attS = std::clamp(param(2), 0.02f, 20.f) * 1e-3f;
  const float relS = std::clamp(param(3), 50.f, 1100.f) * 1e-3f;
  const float aA = coef(sampleRate_, attS), aR = coef(sampleRate_, relS);
  const float aSA = coef(sampleRate_, kSlowAttackS), aSR = coef(sampleRate_, relS * kSlowReleaseMul);
  const float thresh = kThresholdDb + r.threshDb;
  const float threshLin = std::pow(10.f, thresh / 20.f);
  const float halfKnee = 0.5f * r.kneeDb;
  constexpr float kDbPerNeper = 8.685889638f;  // 20 / ln 10

  const float* x = in[0];
  float* y = out[0];
  float grPeak = 0.f;
  for (int i = 0; i < n; ++i) {
    const float dry = x ? x[i] : 0.f;
    const float s = dry * inGain_.next();
    // Gain computer (soft knee), on the instantaneous level in dB.
    const float over = kDbPerNeper * std::log(std::max(std::fabs(s), 1e-6f)) - thresh;
    float target = 0.f;
    if (over > halfKnee) target = r.slope * over;
    else if (over > -halfKnee) target = r.slope * (over + halfKnee) * (over + halfKnee) / (2.f * r.kneeDb);
    target = std::min(target, kMaxGrDb);
    // Fast envelope (Attack / Release) and a slow one that only charges under
    // sustained compression; the release tail lengthens with it.
    grFast_ = target + (target > grFast_ ? aA : aR) * (grFast_ - target);
    grSlow_ = target + (target > grSlow_ ? aSA : aSR) * (grSlow_ - target);
    const float gr = std::max(grFast_, kSlowShare * grSlow_);
    grPeak = std::max(grPeak, gr);
    float w = s * std::exp(-gr / kDbPerNeper);
    // FET colour: second harmonic, growing with gain reduction, bounded.
    const float u = w / threshLin;
    const float c = r.colour * std::min(gr, kFullColourGrDb) / kFullColourGrDb;
    w = dc_.tick(w + c * threshLin * std::min(u * u, 4.f));
    const float m = mix_.next();
    y[i] = (m * w + (1.f - m) * dry) * outGain_.next();
  }
  if (!std::isfinite(grFast_) || !std::isfinite(grSlow_)) grFast_ = grSlow_ = 0.f;
  if (grPeak > grMeter_.load(std::memory_order_relaxed)) grMeter_.store(grPeak, std::memory_order_relaxed);
}

}  // namespace openamp
