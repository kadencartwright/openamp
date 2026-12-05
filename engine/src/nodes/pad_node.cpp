#include "nodes/pad_node.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace openamp {

namespace {
enum P { kLevel, kAttack, kRelease, kBright, kRes, kDetune, kWidth, kSub, kAir, kMove, kVel, kZone };
constexpr float kSawSpread[PadNode::kSaws] = {-1.f, -0.45f, 0.f, 0.45f, 1.f};
constexpr float kMaxDetuneCents = 28.f;
constexpr float kVoiceGain = 0.06f;
constexpr float kLfoHz = 0.13f;

inline float polyBlep(float t, float dt) noexcept {
  if (t < dt) {
    t /= dt;
    return t + t - t * t - 1.f;
  }
  if (t > 1.f - dt) {
    t = (t - 1.f) / dt;
    return t * t + t + t + 1.f;
  }
  return 0.f;
}
// Sine of 2*pi*phase (phase in [0,1)): refined parabola (~0.1 % error).
inline float fastSin(float phase) noexcept {
  const float x = phase < 0.5f ? 2.f * phase : 2.f * phase - 2.f;  // sin(pi * x), x in [-1, 1)
  const float y = 4.f * x * (1.f - std::fabs(x));
  return 0.225f * (y * std::fabs(y) - y) + y;
}
inline float wrap(float p) noexcept { return p >= 1.f ? p - 1.f : p; }
}  // namespace

PadNode::PadNode(std::string id)
    : Node(std::move(id), "pad", 0, 2, [] {
        std::vector<ParamDesc> ps{
            ParamDesc::cont("level_db", "Level", "dB", -40.f, 6.f, 0.f),
            ParamDesc::cont("attack_s", "Swell", "s", 0.005f, 8.f, 1.f, true),
            ParamDesc::cont("release_s", "Release", "s", 0.05f, 12.f, 3.f, true),
            ParamDesc::cont("brightness_hz", "Brightness", "Hz", 200.f, 12000.f, 2500.f, true),
            ParamDesc::cont("resonance", "Resonance", "", 0.f, 1.f, 0.15f),
            ParamDesc::cont("detune", "Detune", "", 0.f, 1.f, 0.35f),
            ParamDesc::cont("width", "Width", "", 0.f, 1.f, 0.8f),
            ParamDesc::cont("sub", "Sub", "", 0.f, 1.f, 0.25f),
            ParamDesc::cont("air", "Air", "", 0.f, 1.f, 0.2f),
            ParamDesc::cont("movement", "Movement", "", 0.f, 1.f, 0.3f),
            ParamDesc::cont("velocity", "Velocity", "", 0.f, 1.f, 0.3f)};
        MidiZone::addParams(ps);
        return ps;
      }()),
      zone_(kZone) {}

void PadNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  for (auto& v : voices_) v = Voice{};
  // Start the saws a little apart (not evenly spread: with Detune at 0 they
  // would cancel); detuned, they drift apart on their own.
  for (int k = 0; k < kVoices; ++k)
    for (int s = 0; s < kSaws; ++s) voices_[k].phase[s] = std::fmod(0.05f * float(s) + 0.37f * float(k), 1.f);
  nEvents_ = 0;
  pedal_ = false;
  bend_ = modWheel_ = 0.f;
  expression_ = 1.f;
  level_.prepare(sr, 20.f, std::pow(10.f, param(kLevel) / 20.f));
  expr_.prepare(sr, 30.f, 1.f);
  lfo_ = 0.0;
}

int PadNode::activeVoices() const noexcept {
  int k = 0;
  for (const auto& v : voices_) k += v.key >= 0;
  return k;
}

void PadNode::midi(const MidiEvent* ev, int count) noexcept {
  nEvents_ += zone_.filter(*this, ev, count, events_.data() + nEvents_, int(events_.size()) - nEvents_);
}

void PadNode::allNotesOff() noexcept {
  std::array<MidiEvent, 64> scratch{};
  while (zone_.releaseAll(scratch.data(), int(scratch.size())) == int(scratch.size())) {
  }
  for (auto& v : voices_) v.gate = v.sustained = false;
  pedal_ = false;
}

void PadNode::noteOn(int key, int vel) noexcept {
  Voice* pick = nullptr;
  for (auto& v : voices_)
    if (v.key == key) pick = &v;  // the same key still ringing: play it again
  if (!pick)
    for (auto& v : voices_)
      if (v.key < 0) {
        pick = &v;
        break;
      }
  if (!pick) {  // steal: the quietest released voice, else the quietest
    for (auto& v : voices_)
      if (!v.gate && !v.sustained && (!pick || v.env < pick->env)) pick = &v;
    if (!pick)
      for (auto& v : voices_)
        if (!pick || v.env < pick->env) pick = &v;
  }
  // The envelope carries on from where it is: no click when a voice is reused.
  pick->key = key;
  pick->gate = true;
  pick->sustained = false;
  const float sens = std::clamp(param(kVel), 0.f, 1.f);
  pick->vel = 1.f - sens * (1.f - float(vel) / 127.f);
  pick->age = clock_++;
}

void PadNode::noteOff(int key) noexcept {
  for (auto& v : voices_)
    if (v.key == key && v.gate) {
      v.gate = false;
      v.sustained = pedal_;
    }
}

void PadNode::handle(const MidiEvent& e) noexcept {
  const int type = e.data[0] & 0xF0;
  if (type == 0x90 && e.data[2] > 0) noteOn(e.data[1], e.data[2]);
  else if (type == 0x80 || type == 0x90) noteOff(e.data[1]);
  else if (type == 0xE0 && e.size >= 3) bend_ = 2.f * (float((e.data[2] << 7) | e.data[1]) - 8192.f) / 8192.f;
  else if (type == 0xB0 && e.size >= 3) {
    const int cc = e.data[1], val = e.data[2];
    if (cc == 64) {
      pedal_ = val >= 64;
      if (!pedal_)
        for (auto& v : voices_) v.sustained = false;
    } else if (cc == 1) {
      modWheel_ = float(val) / 127.f;
    } else if (cc == 11) {
      expression_ = float(val) / 127.f;
    } else if (cc == 120 || cc == 123) {
      for (auto& v : voices_) v.gate = v.sustained = false;
      if (cc == 120)
        for (auto& v : voices_) v.env = 0.f;
    }
  }
}

void PadNode::renderVoice(Voice& v, float* l, float* r, int from, int to) noexcept {
  const float sr = float(sampleRate_);
  const float detune = std::clamp(param(kDetune), 0.f, 1.f) * kMaxDetuneCents;
  const float width = std::clamp(param(kWidth), 0.f, 1.f);
  const float sub = std::clamp(param(kSub), 0.f, 1.f) * 0.8f;
  const float air = std::clamp(param(kAir), 0.f, 1.f) * 0.35f;
  const float move = std::clamp(param(kMove), 0.f, 1.f);
  const float lfo = float(std::sin(2.0 * M_PI * lfo_));
  const float base = 440.f * std::exp2((float(v.key) - 69.f + bend_) / 12.f);

  float inc[kSaws], gl[kSaws], gr[kSaws];
  for (int s = 0; s < kSaws; ++s) {
    // Each voice's saws drift a little with Movement (fixed pattern per voice).
    const float drift = move * 3.f * std::sin(float(s) * 1.7f + float(v.age % 7) + lfo * 2.f);
    inc[s] = std::min(0.45f, base * std::exp2((kSawSpread[s] * detune + drift) / 1200.f) / sr);
    const float pan = kSawSpread[s] * width;  // -1..1
    const float a = (pan + 1.f) * 0.25f * float(M_PI);
    gl[s] = std::cos(a);
    gr[s] = std::sin(a);
  }
  const float subInc = std::min(0.45f, base * 0.5f / sr), airInc = std::min(0.45f, base * 2.f / sr);
  const bool airOn = air > 0.f && base * 2.f < 0.45f * sr;

  // Filter: Brightness, opened a little by the envelope, velocity and mod wheel,
  // drifting with Movement. Coefficients once per segment.
  const float octs = 0.6f * move * lfo + 0.5f * v.env + 0.3f * (v.vel - 0.5f) + 1.5f * modWheel_;
  const float fc = std::clamp(param(kBright) * std::exp2(octs), 30.f, 0.45f * sr);
  const float g = std::tan(float(M_PI) * fc / sr);
  const float k1 = 1.414f, k2 = 2.f - 1.8f * std::clamp(param(kRes), 0.f, 1.f);
  const float a11 = 1.f / (1.f + g * (g + k1)), a12 = g * a11, a13 = g * a12;
  const float a21 = 1.f / (1.f + g * (g + k2)), a22 = g * a21, a23 = g * a22;
  const float gain = kVoiceGain * v.vel;

  for (int i = from; i < to; ++i) {
    if (v.gate || v.sustained) v.env = std::min(1.f, v.env + attackStep_);
    else v.env *= releaseMul_;
    float sl = 0.f, srr = 0.f;
    for (int s = 0; s < kSaws; ++s) {
      const float p = v.phase[s];
      const float saw = 2.f * p - 1.f - polyBlep(p, inc[s]);
      v.phase[s] = wrap(p + inc[s]);
      sl += saw * gl[s];
      srr += saw * gr[s];
    }
    const float sb = sub * fastSin(v.subPhase);
    v.subPhase = wrap(v.subPhase + subInc);
    const float fl = v.l2.tick(v.l1.tick(sl + sb, a11, a12, a13), a21, a22, a23);
    const float fr = v.r2.tick(v.r1.tick(srr + sb, a11, a12, a13), a21, a22, a23);
    float a = 0.f;
    if (airOn) {
      a = air * fastSin(v.airPhase);
      v.airPhase = wrap(v.airPhase + airInc);
    }
    const float amp = v.env * v.env * gain;  // squared: swells in smoothly
    l[i] += (fl + a) * amp;
    r[i] += (fr + a) * amp;
  }
}

void PadNode::process(const float* const* /*in*/, float* const* out, int n) noexcept {
  const float sr = float(sampleRate_);
  attackStep_ = 1.f / std::max(1.f, std::clamp(param(kAttack), 0.005f, 8.f) * sr);
  // env^2 is the level: env at -30 dB is the level at -60 dB, after Release.
  releaseMul_ = std::exp(std::log(0.0316228f) / std::max(1.f, std::clamp(param(kRelease), 0.05f, 12.f) * sr));
  level_.setTarget(std::pow(10.f, param(kLevel) / 20.f));

  float* l = out[0];
  float* r = out[1];
  std::memset(l, 0, sizeof(float) * std::size_t(n));
  std::memset(r, 0, sizeof(float) * std::size_t(n));
  int pos = 0, e = 0;
  while (pos < n) {
    while (e < nEvents_ && int(events_[std::size_t(e)].frame) <= pos) handle(events_[std::size_t(e++)]);
    const int next = e < nEvents_ ? std::clamp(int(events_[std::size_t(e)].frame), pos + 1, n) : n;
    for (auto& v : voices_)
      if (v.key >= 0) renderVoice(v, l, r, pos, next);
    pos = next;
  }
  while (e < nEvents_) handle(events_[std::size_t(e++)]);
  nEvents_ = 0;
  for (auto& v : voices_)
    if (v.key >= 0 && !v.gate && !v.sustained && v.env < 1e-3f) {
      const auto phase = v.phase;
      v = Voice{};
      v.phase = phase;
    }
  lfo_ += double(kLfoHz) * double(n) / double(sr);
  if (lfo_ >= 1.0) lfo_ -= 1.0;

  expr_.setTarget(expression_ * expression_);
  for (int i = 0; i < n; ++i) {
    const float g = level_.next() * expr_.next();
    l[i] *= g;
    r[i] *= g;
  }
}

}  // namespace openamp
