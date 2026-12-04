#include <algorithm>
#include <cmath>

#include "nodes/fx_nodes.h"

namespace openamp {

namespace {
struct Voicing {
  float hpHz, midHz, midDb, minDb, maxDb, bias, dryAt0, dryAt1;
};
// dryAt0/dryAt1: clean blend at Drive 0 / Drive 1.
constexpr Voicing kVoicings[] = {
    {90.f, 1000.f, 1.5f, 3.f, 30.f, 0.00f, 0.75f, 0.20f},  // transparent
    {450.f, 750.f, 6.0f, 6.f, 38.f, 0.00f, 0.80f, 0.50f},  // mid boost (clean path summed, like the classic circuit)
    {60.f, 900.f, 3.0f, 9.f, 48.f, 0.30f, 0.00f, 0.00f},   // crunch
};
constexpr double kRef = 0.12;  // input level (about a picked note's body) that comes out at the same level

// log(cosh(x)) without overflow.
inline double logCosh(double x) noexcept {
  const double a = std::fabs(x);
  return a + std::log1p(std::exp(-2.0 * a)) - 0.6931471805599453;
}
}  // namespace

DriveNode::DriveNode(std::string id)
    : Node(std::move(id), "drive", 1, 1,
           {ParamDesc::cont("drive", "Drive", "", 0.f, 1.f, 0.4f),
            ParamDesc::cont("tone", "Tone", "", 0.f, 1.f, 0.5f),
            ParamDesc::cont("level_db", "Level", "dB", -24.f, 12.f, 0.f),
            ParamDesc::choice("voicing", "Voicing", {"transparent", "mid boost", "crunch"}, 0)}) {}

void DriveNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  lastVoicing_ = lastTone_ = -1.f;
  updateFilters();
  pre_.reset();
  mid_.reset();
  post_.reset();
  dc_.prepare(sr, 8.0);
  uPrev_ = 0.0;
  gain_.prepare(sr, 30.f, 1.f);
  makeup_.prepare(sr, 30.f, 1.f);
  level_.prepare(sr, 20.f, 1.f);
  dry_.prepare(sr, 30.f, 0.f);
}

void DriveNode::updateFilters() noexcept {
  const float v = param(3), t = param(1);
  if (v == lastVoicing_ && t == lastTone_) return;
  lastVoicing_ = v;
  lastTone_ = t;
  const Voicing& vo = kVoicings[std::clamp(int(v + 0.5f), 0, 2)];
  using T = BiquadCoeffs::Type;
  pre_.c = BiquadCoeffs::make(T::HighPass, sampleRate_, vo.hpHz, 0.7071, 0);
  mid_.c = BiquadCoeffs::make(T::Peak, sampleRate_, vo.midHz, 0.8, vo.midDb);
  // Tone: post low-pass from 1.2 kHz (dark) to 12 kHz (bright), log taper.
  const double fc = std::min(1200.0 * std::pow(10.0, double(t)), 0.45 * sampleRate_);
  post_.c = BiquadCoeffs::make(T::LowPass, sampleRate_, fc, 0.7071, 0);
  bias_ = vo.bias;
  tbias_ = std::tanh(bias_);
}

void DriveNode::process(const float* const* in, float* const* out, int n) noexcept {
  updateFilters();
  const Voicing& vo = kVoicings[std::clamp(int(param(3) + 0.5f), 0, 2)];
  const float d = std::clamp(param(0), 0.f, 1.f);
  const double g = std::pow(10.0, (vo.minDb + d * (vo.maxDb - vo.minDb)) / 20.0);
  // Level compensation: a kRef-peak input maps to about kRef out at any drive
  // (half the peak-to-peak swing, so asymmetric clipping is not over-boosted).
  const double sat = 0.5 * (std::tanh(g * kRef + bias_) - std::tanh(-g * kRef + bias_));
  gain_.setTarget(float(g));
  makeup_.setTarget(float(kRef / std::max(1e-3, sat)));
  level_.setTarget(std::pow(10.f, param(2) / 20.f));
  dry_.setTarget(vo.dryAt0 + d * (vo.dryAt1 - vo.dryAt0));
  const double b = bias_, tb = tbias_;
  auto F = [b, tb](double u) noexcept { return logCosh(u + b) - tb * u; };  // antiderivative
  const float* x = in[0];
  float* y = out[0];
  for (int i = 0; i < n; ++i) {
    const float s = x ? x[i] : 0.f;
    const double u = double(mid_.tick(pre_.tick(s))) * gain_.next();
    const double du = u - uPrev_;
    // First-order ADAA of tanh(u + b) - tanh(b).
    const double c = std::fabs(du) > 1e-5 ? (F(u) - F(uPrev_)) / du : std::tanh(0.5 * (u + uPrev_) + b) - tb;
    uPrev_ = u;
    const float wet = float(c) * makeup_.next();
    const float dry = dry_.next();
    const float mixed = (dry * s + wet) / (1.f + dry);  // clean blend without a level jump
    y[i] = dc_.tick(post_.tick(mixed)) * level_.next();
  }
}

}  // namespace openamp
