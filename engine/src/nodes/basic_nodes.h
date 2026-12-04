#pragma once
#include "dsp/biquad.h"
#include "node.h"

namespace openamp {

// Physical capture channels. The engine writes the backend's input into this
// node's output buffers before the graph runs.
class InputNode final : public Node {
 public:
  InputNode(std::string id, int channels);
  void process(const float* const*, float* const*, int) noexcept override {}
  bool bypassable() const noexcept override { return false; }
};

// Physical playback channels with master gain, mute, DC blocking and a safety
// clipper. Clip counts are measured *before* the clipper so overs are reported.
class OutputNode final : public Node {
 public:
  OutputNode(std::string id, int channels);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;
  bool bypassable() const noexcept override { return false; }
  std::array<PeakMeter, kMaxChannels> preClip;

 private:
  Smoothed gain_;
  std::array<DcBlocker, kMaxChannels> dc_;
};

class GainNode final : public Node {
 public:
  GainNode(std::string id, int channels);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;

 private:
  Smoothed gain_;
};

// Mono -> stereo panner (constant power).
class PanNode final : public Node {
 public:
  explicit PanNode(std::string id);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;

 private:
  Smoothed pan_, level_;
};

// Noise gate with hysteresis, attack/hold/release, linked detection across channels.
class GateNode final : public Node {
 public:
  GateNode(std::string id, int channels);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;
  float currentGainForTest() const noexcept { return gain_; }

 private:
  float env_ = 0.f, gain_ = 0.f;
  bool open_ = false;
  int holdLeft_ = 0;
};

// Tone-shaping EQ: high-pass, low shelf, parametric mid, high shelf, low-pass.
class EqNode final : public Node {
 public:
  EqNode(std::string id, int channels);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;

 private:
  void updateCoeffs() noexcept;
  std::array<float, 6> last_{};
  std::array<std::array<Biquad, 5>, kMaxChannels> f_{};
};

}  // namespace openamp
