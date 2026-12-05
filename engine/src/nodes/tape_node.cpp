#include <algorithm>
#include <cmath>

#include "nodes/fx_nodes.h"

namespace openamp {

namespace {
// Playback heads, as fractions of Time, per Heads setting.
struct Heads {
  int n;
  float pos[3];
};
constexpr Heads kHeads[] = {
    {1, {1.f, 0.f, 0.f}},                 // long
    {2, {1.f / 3.f, 1.f, 0.f}},           // short + long
    {2, {2.f / 3.f, 1.f, 0.f}},           // middle + long
    {3, {1.f / 3.f, 2.f / 3.f, 1.f}},     // all three
};
constexpr float kModMarginMs = 10.f;
// Wow (slow, three incommensurate rates so it never repeats audibly) and
// flutter (fast), in Hz, with their share of the depth.
constexpr double kRates[5] = {0.55, 0.21, 0.83, 6.7, 10.9};
constexpr float kWowMs = 1.4f, kFlutterMs = 0.06f;
constexpr float kMotorS = 0.15f;      // time constant of a speed change
constexpr double kMaxSlew = 0.5;      // read speed stays within 0.5x .. 1.5x
constexpr float kMaxDriveDb = 18.f;
constexpr float kAsym = 0.12f;        // record-head bias: a little even harmonic

// tanh-like soft clip (rational, exact slope 1 at 0, flat beyond |u| = 3).
inline float softClip(float u) noexcept {
  u = std::clamp(u, -3.f, 3.f);
  const float u2 = u * u;
  return u * (27.f + u2) / (27.f + 9.f * u2);
}
}  // namespace

TapeNode::TapeNode(std::string id)
    : Node(std::move(id), "tape", 2, 2,
           {ParamDesc::cont("time_ms", "Time", "ms", kMinTimeMs, kMaxTimeMs, 360.f, true),
            ParamDesc::cont("feedback", "Repeats", "", 0.f, 1.1f, 0.4f),
            ParamDesc::cont("mix", "Mix", "", 0.f, 1.f, 0.3f),
            ParamDesc::choice("heads", "Heads", {"long", "short + long", "middle + long", "all three"}, 0),
            ParamDesc::cont("wow", "Wow & flutter", "", 0.f, 1.f, 0.3f),
            ParamDesc::cont("age", "Tape age", "", 0.f, 1.f, 0.35f),
            ParamDesc::cont("drive", "Saturation", "", 0.f, 1.f, 0.4f),
            ParamDesc::choice("sync", "Sync", {"free", "1/4", "dotted 1/8", "1/8", "1/4 triplet", "1/2"}, 0),
            ParamDesc::cont("bpm", "Tempo", "BPM", 40.f, 240.f, 120.f)}) {}

float TapeNode::effectiveTimeMs() const noexcept {
  const int sync = std::clamp(int(param(7) + 0.5f), 0, 5);
  const float ms = sync == 0 ? param(0) : 60000.f / std::max(40.f, param(8)) * DelayNode::kSyncFactors[sync];
  return std::clamp(ms, kMinTimeMs, kMaxTimeMs);
}

void TapeNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  size_ = int(sr * (kMaxTimeMs + kModMarginMs) * 0.001) + maxBlock + 8;
  line_.resize(std::size_t(size_));
  line_.clear();
  write_ = 0;
  delay_ = effectiveTimeMs() * 0.001 * sr;
  mix_.prepare(sr, 20.f, param(2));
  fb_.prepare(sr, 20.f, param(1));
  drive_.prepare(sr, 20.f, param(6));
  lastAge_ = -1.f;
  updateFilters();
  lp_.reset();
  lp2_.reset();
  hp_.reset();
  for (auto& p : ph_) p = 0.0;
  ph_[1] = 0.37;  // start the slow LFOs apart
  ph_[2] = 0.71;
}

void TapeNode::updateFilters() noexcept {
  const float age = std::clamp(param(5), 0.f, 1.f);
  if (age == lastAge_) return;
  lastAge_ = age;
  using T = BiquadCoeffs::Type;
  const double top = 9000.0 * std::pow(2800.0 / 9000.0, double(age));
  const double bottom = 50.0 * std::pow(160.0 / 50.0, double(age));
  // Two low-passes (one gentle) for the playback roll-off; the high-pass
  // with a touch of resonance is the head bump.
  lp_.c = BiquadCoeffs::make(T::LowPass, sampleRate_, top, 0.707, 0.0);
  lp2_.c = BiquadCoeffs::make(T::LowPass, sampleRate_, top * 1.6, 0.55, 0.0);
  hp_.c = BiquadCoeffs::make(T::HighPass, sampleRate_, bottom, 0.8, 0.0);
}

inline float TapeNode::read(float d) const noexcept {
  // 4-point Hermite between the samples d and d+1 back (d >= 2).
  const int di = int(d);
  const float t = d - float(di);
  auto at = [&](int back) {
    int i = write_ - back;
    if (i < 0) i += size_;
    return line_.data()[i];
  };
  const float ym1 = at(di - 1), y0 = at(di), y1 = at(di + 1), y2 = at(di + 2);
  const float c1 = 0.5f * (y1 - ym1);
  const float c2 = ym1 - 2.5f * y0 + 2.f * y1 - 0.5f * y2;
  const float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
  return ((c3 * t + c2) * t + c1) * t + y0;
}

void TapeNode::process(const float* const* in, float* const* out, int n) noexcept {
  const double sr = sampleRate_;
  const double target = effectiveTimeMs() * 0.001 * sr;
  mix_.setTarget(std::clamp(param(2), 0.f, 1.f));
  fb_.setTarget(std::clamp(param(1), 0.f, 1.1f));
  drive_.setTarget(std::clamp(param(6), 0.f, 1.f));
  updateFilters();
  const Heads& heads = kHeads[std::clamp(int(param(3) + 0.5f), 0, 3)];
  const float headGain = 1.f / float(heads.n);
  const float outGain = std::sqrt(float(heads.n));  // several heads: about the same echo level
  const float wow = std::clamp(param(4), 0.f, 1.f);
  const float wowS = wow * kWowMs * 0.001f * float(sr), flutS = wow * kFlutterMs * 0.001f * float(sr);
  const double motor = 1.0 - std::exp(-1.0 / (kMotorS * sr));
  double inc[5];
  for (int k = 0; k < 5; ++k) inc[k] = kRates[k] / sr;
  const float maxD = float(size_ - maxBlock_ - 4);

  float* line = line_.data();
  float g = std::pow(10.f, drive_.current() * kMaxDriveDb / 20.f);
  for (int i = 0; i < n; ++i) {
    const float xl = in[0] ? in[0][i] : 0.f;
    const float xr = in[1] ? in[1][i] : xl;
    const float x = 0.5f * (xl + xr);

    // Motor: follow the set time, slew-limited (the pitch glides, never reverses).
    delay_ += std::clamp((target - delay_) * motor, -kMaxSlew, kMaxSlew);
    for (int k = 0; k < 5; ++k) {
      ph_[k] += inc[k];
      if (ph_[k] >= 1.0) ph_[k] -= 1.0;
    }
    constexpr float tau = 6.283185307f;
    const float w = (0.6f * std::sin(tau * float(ph_[0])) + 0.3f * std::sin(tau * float(ph_[1])) +
                     0.2f * std::sin(tau * float(ph_[2]))) / 1.1f;
    const float f = 0.7f * std::sin(tau * float(ph_[3])) + 0.3f * std::sin(tau * float(ph_[4]));
    const float d = float(delay_) + wowS * w + flutS * f;

    float head = 0.f;
    for (int h = 0; h < heads.n; ++h) head += read(std::clamp(heads.pos[h] * d, 2.f, maxD));
    float p = hp_.tick(lp2_.tick(lp_.tick(head * headGain)));

    // Record: input plus repeats, through the saturating head.
    if (drive_.isSmoothing()) g = std::pow(10.f, drive_.next() * kMaxDriveDb / 20.f);
    const float rec = x + fb_.next() * p;
    float y = (softClip(g * rec + kAsym) - softClip(kAsym)) / g;
    if (!std::isfinite(y)) y = 0.f;
    line[write_] = y;
    write_ = write_ + 1 == size_ ? 0 : write_ + 1;

    const float m = mix_.next();
    const float wet = p * outGain * m;
    out[0][i] = xl * (1.f - m) + wet;
    out[1][i] = xr * (1.f - m) + wet;
  }
  if (!std::isfinite(lp_.z1 + lp_.z2 + lp2_.z1 + lp2_.z2 + hp_.z1 + hp_.z2)) {
    lp_.reset();
    lp2_.reset();
    hp_.reset();
    line_.clear();
  }
}

}  // namespace openamp
