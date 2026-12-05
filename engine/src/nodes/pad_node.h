#pragma once
#include <array>

#include "instrument.h"
#include "node.h"

namespace openamp {

// Worship pad synth, played from MIDI. Per voice: five detuned PolyBLEP saws
// spread across the stereo field (Detune, Width), a sine an octave down (Sub)
// and one an octave up after the filter (Air), through a 24 dB low-pass per
// side (Brightness, Resonance) that opens a little with the envelope and drifts
// slowly (Movement). Swell is the attack (up to 8 s), Release up to 12 s.
// MIDI: sustain pedal (CC64), expression (CC11) for swells, mod wheel (CC1)
// opens the filter, pitch bend +-2 semitones, velocity (Velocity sets how much).
// 16 voices; a new note past that takes over the quietest one, smoothly.
// Plus the MIDI zone params (channel, key range, transpose).
class PadNode final : public Node {
 public:
  static constexpr int kVoices = 16;
  static constexpr int kSaws = 5;
  explicit PadNode(std::string id);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;
  bool acceptsMidi() const noexcept override { return true; }
  void midi(const MidiEvent* ev, int count) noexcept override;
  void allNotesOff() noexcept override;
  int activeVoices() const noexcept;

 private:
  struct Svf {
    float ic1 = 0.f, ic2 = 0.f;
    inline float tick(float x, float a1, float a2, float a3) noexcept {
      const float v3 = x - ic2;
      const float v1 = a1 * ic1 + a2 * v3;
      const float v2 = ic2 + a2 * ic1 + a3 * v3;
      ic1 = 2.f * v1 - ic1;
      ic2 = 2.f * v2 - ic2;
      return v2;
    }
  };
  struct Voice {
    int key = -1;          // sounding key, -1 = free
    bool gate = false;     // key down
    bool sustained = false;// released while the pedal is down
    float vel = 1.f;
    float env = 0.f;
    std::uint32_t age = 0;
    std::array<float, kSaws> phase{};
    float subPhase = 0.f, airPhase = 0.f;
    Svf l1, l2, r1, r2;
  };
  void noteOn(int key, int vel) noexcept;
  void noteOff(int key) noexcept;
  void handle(const MidiEvent& e) noexcept;
  void renderVoice(Voice& v, float* l, float* r, int from, int to) noexcept;

  MidiZone zone_;
  std::array<Voice, kVoices> voices_{};
  std::array<MidiEvent, 640> events_{};
  int nEvents_ = 0;
  std::uint32_t clock_ = 0;
  bool pedal_ = false;
  float bend_ = 0.f;       // semitones
  float modWheel_ = 0.f;   // 0..1
  float expression_ = 1.f; // 0..1 (CC11)
  Smoothed level_, expr_;
  double lfo_ = 0.0;
  // Per block (from params): envelope coefficients and the filter.
  float attackStep_ = 0.f, releaseMul_ = 1.f;
};

}  // namespace openamp
