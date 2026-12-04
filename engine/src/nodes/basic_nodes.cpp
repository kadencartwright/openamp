#include "nodes/basic_nodes.h"

#include <cstring>

namespace openamp {

// ------------------------------------------------------------------ Input
InputNode::InputNode(std::string id, int channels) : Node(std::move(id), "input", 0, channels, {}) {}

// ------------------------------------------------------------------ Output
OutputNode::OutputNode(std::string id, int channels)
    : Node(std::move(id), "output", channels, channels,
           {ParamDesc::cont("gain_db", "Master", "dB", -60.f, 12.f, 0.f), ParamDesc::toggle("mute", "Mute", false),
            ParamDesc::toggle("dc_block", "DC block", true),
            ParamDesc::choice("safety", "Safety clip", {"off", "hard", "soft"}, 1)}) {}

void OutputNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  gain_.prepare(sr, 30.f, 0.f);
  for (auto& d : dc_) d.prepare(sr, 5.0);
}

void OutputNode::process(const float* const* in, float* const* out, int n) noexcept {
  const bool mute = param(1) >= 0.5f;
  gain_.setTarget(mute ? 0.f : dbToGain(param(0)));
  const bool dc = param(2) >= 0.5f;
  const int safety = int(param(3));
  const int ch = numInputs();
  // The gain ramp must be identical on all channels: evaluate it once per sample.
  for (int i = 0; i < n; ++i) {
    const float g = gain_.next();
    for (int c = 0; c < ch; ++c) out[c][i] = (in[c] ? in[c][i] : 0.f) * g;
  }
  for (int c = 0; c < ch; ++c) {
    float* o = out[c];
    if (dc)
      for (int i = 0; i < n; ++i) o[i] = dc_[c].tick(o[i]);
    preClip[c].update(o, n);
    if (safety == 1) {
      for (int i = 0; i < n; ++i) o[i] = std::clamp(o[i], -1.f, 1.f);
    } else if (safety == 2) {
      // Transparent below -3 dBFS, smooth knee up to a hard ceiling at 0 dBFS.
      constexpr float knee = 0.7071f;
      for (int i = 0; i < n; ++i) {
        const float a = std::fabs(o[i]);
        if (a > knee) {
          const float over = (a - knee) / (1.f - knee);
          const float shaped = knee + (1.f - knee) * std::tanh(over);
          o[i] = std::copysign(shaped, o[i]);
        }
      }
    }
  }
}

// ------------------------------------------------------------------ Gain
GainNode::GainNode(std::string id, int channels)
    : Node(std::move(id), "gain", channels, channels, {ParamDesc::cont("gain_db", "Gain", "dB", -60.f, 24.f, 0.f)}) {}

void GainNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  gain_.prepare(sr, 20.f, dbToGain(param(0)));
}

void GainNode::process(const float* const* in, float* const* out, int n) noexcept {
  gain_.setTarget(dbToGain(param(0)));
  const int ch = numInputs();
  for (int i = 0; i < n; ++i) {
    const float g = gain_.next();
    for (int c = 0; c < ch; ++c) out[c][i] = (in[c] ? in[c][i] : 0.f) * g;
  }
}

// ------------------------------------------------------------------ Pan
PanNode::PanNode(std::string id)
    : Node(std::move(id), "pan", 1, 2,
           {ParamDesc::cont("pan", "Pan", "", -1.f, 1.f, 0.f), ParamDesc::cont("level_db", "Level", "dB", -60.f, 12.f, 0.f)}) {}

void PanNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  pan_.prepare(sr, 20.f, param(0));
  level_.prepare(sr, 20.f, dbToGain(param(1)));
}

void PanNode::process(const float* const* in, float* const* out, int n) noexcept {
  pan_.setTarget(param(0));
  level_.setTarget(dbToGain(param(1)));
  for (int i = 0; i < n; ++i) {
    const float p = pan_.next();
    const float lv = level_.next();
    const float angle = (p + 1.f) * 0.25f * float(M_PI);
    const float x = in[0] ? in[0][i] : 0.f;
    out[0][i] = x * std::cos(angle) * lv * 1.41421356f;  // 0 dB in each side at centre
    out[1][i] = x * std::sin(angle) * lv * 1.41421356f;
  }
}

// ------------------------------------------------------------------ Gate
GateNode::GateNode(std::string id, int channels)
    : Node(std::move(id), "gate", channels, channels,
           {ParamDesc::cont("threshold_db", "Threshold", "dB", -100.f, 0.f, -65.f),
            ParamDesc::cont("hysteresis_db", "Hysteresis", "dB", 0.f, 20.f, 6.f),
            ParamDesc::cont("attack_ms", "Attack", "ms", 0.1f, 50.f, 1.f, true),
            ParamDesc::cont("hold_ms", "Hold", "ms", 0.f, 500.f, 30.f),
            ParamDesc::cont("release_ms", "Release", "ms", 5.f, 2000.f, 150.f, true),
            ParamDesc::cont("range_db", "Range", "dB", -90.f, 0.f, -80.f)}) {}

void GateNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  env_ = 0.f;
  gain_ = dbToGain(param(5));
  open_ = false;
  holdLeft_ = 0;
}

void GateNode::process(const float* const* in, float* const* out, int n) noexcept {
  const float thOpen = dbToGain(param(0));
  const float thClose = dbToGain(param(0) - param(1));
  const float sr = float(sampleRate_);
  const float attackCoef = 1.f - std::exp(-1.f / (0.001f * param(2) * sr));
  const float releaseCoef = 1.f - std::exp(-1.f / (0.001f * param(4) * sr));
  const int holdSamples = int(0.001f * param(3) * sr);
  const float floorGain = dbToGain(param(5));
  // Peak envelope follower: instant attack, ~10 ms decay.
  const float envDecay = std::exp(-1.f / (0.010f * sr));
  const int ch = numInputs();
  for (int i = 0; i < n; ++i) {
    float peak = 0.f;
    for (int c = 0; c < ch; ++c) peak = std::max(peak, std::fabs(in[c] ? in[c][i] : 0.f));
    env_ = peak > env_ ? peak : env_ * envDecay;
    if (env_ >= thOpen) {
      open_ = true;
      holdLeft_ = holdSamples;
    } else if (open_ && env_ < thClose) {
      if (holdLeft_ > 0)
        --holdLeft_;
      else
        open_ = false;
    }
    const float target = open_ ? 1.f : floorGain;
    gain_ += (target - gain_) * (target > gain_ ? attackCoef : releaseCoef);
    for (int c = 0; c < ch; ++c) out[c][i] = (in[c] ? in[c][i] : 0.f) * gain_;
  }
}

// ------------------------------------------------------------------ EQ
EqNode::EqNode(std::string id, int channels)
    : Node(std::move(id), "eq", channels, channels,
           {ParamDesc::cont("hpf_hz", "Low cut", "Hz", 20.f, 400.f, 20.f, true),
            ParamDesc::cont("low_db", "Bass", "dB", -15.f, 15.f, 0.f),
            ParamDesc::cont("mid_db", "Mid", "dB", -15.f, 15.f, 0.f),
            ParamDesc::cont("mid_hz", "Mid freq", "Hz", 200.f, 5000.f, 800.f, true),
            ParamDesc::cont("high_db", "Treble", "dB", -15.f, 15.f, 0.f),
            ParamDesc::cont("lpf_hz", "High cut", "Hz", 2000.f, 20000.f, 20000.f, true)}) {}

void EqNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  last_.fill(-1e9f);
  for (auto& ch : f_)
    for (auto& b : ch) b.reset();
  updateCoeffs();
}

void EqNode::updateCoeffs() noexcept {
  std::array<float, 6> now{param(0), param(1), param(2), param(3), param(4), param(5)};
  if (now == last_) return;
  last_ = now;
  using T = BiquadCoeffs::Type;
  const double sr = sampleRate_;
  const BiquadCoeffs cs[5] = {BiquadCoeffs::make(T::HighPass, sr, now[0], 0.7071, 0),
                              BiquadCoeffs::make(T::LowShelf, sr, 120.0, 0.7071, now[1]),
                              BiquadCoeffs::make(T::Peak, sr, now[3], 0.9, now[2]),
                              BiquadCoeffs::make(T::HighShelf, sr, 3200.0, 0.7071, now[4]),
                              BiquadCoeffs::make(T::LowPass, sr, now[5], 0.7071, 0)};
  for (auto& ch : f_)
    for (int k = 0; k < 5; ++k) ch[k].c = cs[k];
}

void EqNode::process(const float* const* in, float* const* out, int n) noexcept {
  updateCoeffs();  // pure math, no allocation; runs once per block at most
  const bool hpOn = last_[0] > 20.5f, lpOn = last_[5] < 19900.f;
  for (int c = 0; c < numInputs(); ++c) {
    auto& f = f_[c];
    const float* x = in[c];
    float* y = out[c];
    for (int i = 0; i < n; ++i) {
      float s = x ? x[i] : 0.f;
      if (hpOn) s = f[0].tick(s);
      s = f[1].tick(s);
      s = f[2].tick(s);
      s = f[3].tick(s);
      if (lpOn) s = f[4].tick(s);
      y[i] = s;
    }
  }
}

}  // namespace openamp
