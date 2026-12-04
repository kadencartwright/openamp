#pragma once
#include <array>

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
