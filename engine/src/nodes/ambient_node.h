// Ambient reverb: a port of the Cloud Seed algorithm (Ghost Note Audio,
// https://github.com/GhostNoteAudio/CloudSeedCore, MIT licence; see
// ambient_node.cpp for the notice). OpenAmp's version is not made or endorsed
// by Ghost Note Audio.
//
// Per channel (L and R use different random tunings, so a mono guitar comes out
// wide):
//   low cut -> pre-delay -> early diffuser (chain of modulated allpasses)
//     -> N parallel feedback lines, each:
//          modulated delay -> late diffuser (modulated allpasses, inside the
//          loop) -> low shelf (Low end) -> high shelf (Damping) -> feedback
//
// Differences from Cloud Seed: feedback is per sample (Cloud Seed feeds back a
// whole block later, so its decay depends on the host buffer size), decay is
// calibrated over the full loop including the diffusers, the two shelves are set
// from target decay times instead of fixed dB, the multitap early-reflection
// stage is left out, line / allpass lengths glide when Size changes instead of
// jumping, and the 45 raw parameters are folded into pedal-style controls.
#pragma once
#include <array>
#include <cstdint>

#include "dsp/biquad.h"
#include "node.h"

namespace openamp {

namespace ambient {

// Interpolated delay whose length is modulated by a sine and glides towards a
// target. The modulator is evaluated every kModUpdate samples (as in Cloud Seed).
struct ModDelay {
  static constexpr int kModUpdate = 8;
  AlignedBuffer buf;
  int size = 0, w = 0, count = 0;
  float base = 1.f, target = 1.f;  // samples
  float modAmt = 0.f, modTarget = 0.f;  // samples; depth glides like the length
  float phase = 0.f, phaseInc = 0.f;  // cycles; increment per update
  float glide = 1.f;                  // one-pole coefficient per update
  float d = 1.f;                      // current total delay (samples)

  void allocate(int maxDelaySamples);
  void clear() noexcept;
  inline void update() noexcept;
  inline float read() const noexcept;
  inline void write(float x) noexcept;
};

// Schroeder allpass on a ModDelay: H(z) = (-g + z^-D) / (1 - g z^-D).
struct ModAllpass {
  ModDelay line;
  float g = 0.f;
  inline float tick(float x) noexcept;
};

}  // namespace ambient

class AmbientReverbNode final : public Node {
 public:
  static constexpr int kLines = 8;        // parallel feedback lines per channel
  static constexpr int kEarlyStages = 8;  // early (input) diffuser allpasses
  static constexpr int kLateStages = 4;   // allpasses inside each line

  explicit AmbientReverbNode(std::string id);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;

 private:
  struct Line {
    ambient::ModDelay delay;
    std::array<ambient::ModAllpass, kLateStages> diff;
    Biquad lowShelf, highShelf;
    float fb = 0.f, state = 0.f;
  };
  struct Channel {
    Biquad lowCut;
    std::array<ambient::ModAllpass, kEarlyStages> early;
    std::array<Line, kLines> lines;
    // Random tunings (fixed per channel).
    std::array<float, kEarlyStages> earlyScale{}, earlyModScale{}, earlyRateScale{};
    std::array<float, kLines> lineScale{}, lineModScale{}, lineRateScale{};
    std::array<std::array<float, kLateStages>, kLines> lateScale{}, lateModScale{}, lateRateScale{};
  };

  void updateParams(bool force) noexcept;
  std::array<Channel, 2> ch_;
  AlignedBuffer pre_[2];
  int preSize_ = 0, preWrite_ = 0;
  Smoothed preDelay_;  // samples; glides so Pre-delay changes don't click
  AlignedBuffer x_[2], dry_[2], wet_, mixBuf_, wg_;
  Smoothed mix_, wetGain_;
  float wetTarget_ = 1.f;
  std::array<float, 9> last_{};
};

}  // namespace openamp
