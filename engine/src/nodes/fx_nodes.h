#pragma once
#include <array>
#include <atomic>

#include "dsp/biquad.h"
#include "node.h"

namespace openamp {

// Stereo delay: independent L/R lines, optional ping-pong, damped feedback,
// smoothly modulated delay time (fractional, linearly interpolated).
// Sync: when not "free", the time follows Tempo (BPM, set by tap tempo) times
// the chosen note value (e.g. dotted eighth = 0.75 of a beat).
class DelayNode final : public Node {
 public:
  explicit DelayNode(std::string id);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;

 private:
  AlignedBuffer line_[2];
  int size_ = 0, write_ = 0;
  Smoothed timeL_, timeR_, mix_, fb_;
  float lp_[2] = {0, 0};
  inline float read(int ch, float delaySamples) const noexcept;
  float effectiveTimeMs() const noexcept;

 public:
  static constexpr float kSyncFactors[] = {0.f, 1.f, 0.75f, 0.5f, 2.f / 3.f, 2.f};
};

// Tape echo (Space Echo / Echoplex style). One tape loop with up to three
// playback heads at 1/3, 2/3 and 1 of Time; what each pass does to the sound:
//   - Saturation: the record head compresses and rounds off (slightly
//     asymmetric); above 100 % Repeats it runs away and settles where the
//     tape saturates instead of exploding (lower with more Saturation);
//   - Tape age: the playback band narrows (high end 9 kHz -> 2.8 kHz, low end
//     50 -> 160 Hz), so each repeat is darker and thinner than the last;
//   - Wow & flutter: the tape speed wobbles (slow wow, fast flutter, up to
//     ~8 and ~5 cents), and every repeat picks up more of it;
//   - Time changes behave like the motor: the pitch glides while the speed
//     changes, at most an octave down / half an octave up, never reversing.
// Sync and Tempo work as on the stereo delay (tap tempo). Mono tape, stereo
// dry: the echoes come out on both sides.
class TapeNode final : public Node {
 public:
  explicit TapeNode(std::string id);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;
  float effectiveTimeMs() const noexcept;
  static constexpr float kMinTimeMs = 40.f, kMaxTimeMs = 2000.f;

 private:
  void updateFilters() noexcept;
  inline float read(float delaySamples) const noexcept;
  AlignedBuffer line_;
  int size_ = 0, write_ = 0;
  double delay_ = 0.0;  // current tape delay (samples), follows the motor
  Smoothed mix_, fb_, drive_;
  Biquad lp_, lp2_, hp_;
  float lastAge_ = -1.f;
  double ph_[5] = {0, 0, 0, 0, 0};  // wow / flutter LFO phases
};

// Stereo 8-line feedback delay network reverb (Householder mixing, per-line
// damping, RT60-calibrated feedback, pre-delay, wet low-cut).
class ReverbNode final : public Node {
 public:
  static constexpr int kLines = 8;
  explicit ReverbNode(std::string id);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;

 private:
  void updateLines() noexcept;
  std::array<AlignedBuffer, kLines> lines_;
  std::array<int, kLines> len_{}, pos_{};
  std::array<float, kLines> g_{}, damp_{}, lpState_{};
  AlignedBuffer pre_[2];
  int preSize_ = 0, preWrite_ = 0;
  Smoothed mix_;
  std::array<float, 4> last_{};
  std::array<Biquad, 2> lowCut_{};
};

// Overdrive pedal (mono, sits in front of the amp). Three voicings:
//   0 transparent: wide band, symmetric soft clip blended with the clean signal
//   1 mid boost:   bass cut + mid hump into the clipper, part clean (classic
//                  green-pedal style), the usual "push the amp" drive
//   2 crunch:      fuller low end, more gain, asymmetric clipping
// The clipper uses first-order antiderivative anti-aliasing (ADAA), so there
// is no oversampling filter and no added latency (half a sample). Output is
// level-compensated so turning up Drive changes texture more than volume.
class DriveNode final : public Node {
 public:
  explicit DriveNode(std::string id);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;

 private:
  void updateFilters() noexcept;
  float lastVoicing_ = -1.f, lastTone_ = -1.f;
  Biquad pre_, mid_, post_;
  DcBlocker dc_;
  Smoothed gain_, makeup_, level_, dry_;
  double uPrev_ = 0.0;
  double bias_ = 0.0, tbias_ = 0.0;
};

// FET studio compressor, after the 1176 (the circuit the Cali76 pedal is built
// on). Mono, meant for the front of the chain:
//   - a fixed threshold, so Input sets how hard it compresses (and Output sets
//     the level);
//   - very fast attack (20 us up), release that lengthens after sustained
//     compression (a fast and a slow envelope, the larger wins);
//   - 4/8/12/20:1 and "all" (all-buttons mode: a ratio past limiting, so loud
//     notes come out slightly quieter, with more FET colour);
//   - FET colour: a little even-harmonic distortion that grows with gain
//     reduction, as the real FET does;
//   - Mix blends the dry signal back in (parallel compression).
// No lookahead, so no latency. Gain reduction is metered for the UI.
class CompNode final : public Node {
 public:
  explicit CompNode(std::string id);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;
  float takeGainReductionDb() noexcept override { return grMeter_.exchange(0.f, std::memory_order_relaxed); }

  static constexpr float kThresholdDb = -18.f;  // about a picked note's body on a DI

 private:
  Smoothed inGain_, outGain_, mix_;
  float grFast_ = 0.f, grSlow_ = 0.f;
  DcBlocker dc_;
  std::atomic<float> grMeter_{0.f};
};

// Stereo chorus: one modulated delay line per channel, sine LFOs offset in
// phase between L and R (Width), so a mono input comes out wide.
class ChorusNode final : public Node {
 public:
  explicit ChorusNode(std::string id);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;

 private:
  AlignedBuffer line_[2];
  int size_ = 0, write_ = 0;
  double phase_ = 0.0;
  Smoothed mix_, depth_, base_, width_;
  float lp_[2] = {0, 0};
};

}  // namespace openamp
