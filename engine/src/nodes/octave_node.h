#pragma once
#include <array>

#include "dsp/biquad.h"
#include "node.h"

namespace openamp {

// Polyphonic octave generator in the POG2 mould: −2, −1, dry, +1 and +2 octave
// levels, an attack swell, a resonant low-pass and detune on the octaves.
//
// How it stays polyphonic: the input is split by a bank of complex band-pass
// filters (two cascaded one-poles, about a semitone apart in the guitar's
// range), each giving an analytic signal z = a·e^{jφ}. A band louder than both
// neighbours holds one partial of one note. For that partial the band's own
// gain and phase at the measured frequency are divided out (P = z / H(ω̂)),
// and each octave voice is P turned by a rotation worked out from P's phase:
//   +1 oct: u, +2 oct: u³   (u = P/|P|, so the partial lands on 2f / 4f)
//   −1 oct: conj(h), −2 oct: conj(q)³   (h = √u and q = √h, followed sample to
//           sample so the half / quarter phase never jumps)
// Each partial of each note gets its own octave, so chords stay chords. The
// half / quarter phases of the other bands are kept locked to their peak's,
// and a partial is taken from its peak band and both neighbours weighted by
// level, so one moving to the next band (a bend, vibrato) crossfades smoothly.
// The level picking the peaks and the measured frequency are smoothed (6 ms /
// 15 ms), so notes beating against each other inside a band don't make the
// peaks flicker or the octaves warble. Up-shifted partials that would pass
// 0.45·fs are left out (no aliasing).
//
// No added latency on the dry path; the octaves reach full level 6–12 ms
// after a note starts (low E included). That is mostly the band filters
// building up (two one-poles of ~8 ms each in the low range); wider bands would
// speak faster but separate close chord notes less well.
class OctaveNode final : public Node {
 public:
  static constexpr int kMaxBands = 96;
  explicit OctaveNode(std::string id);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;
  int bandsForTest() const noexcept { return bands_; }

 private:
  struct C {
    float re = 1.f, im = 0.f;
  };
  void updateFilter() noexcept;
  int bands_ = 0;
  // Per band: pole, the two stages' state, the partial estimate P, its unit
  // phasor, and the tracked half / quarter phasors.
  std::array<C, kMaxBands> pole_{}, s1_{}, z_{}, P_{}, w_{}, h_{}, q_{}, freq_{};
  std::array<float, kMaxBands> gainIn_{}, amp_{}, up1Mask_{}, up2Mask_{};
  float ampSmooth_ = 0.f, freqSmooth_ = 0.f;
  std::array<int, kMaxBands> dir_{}, peak_{};
  Smoothed sub2_, sub1_, dry_, up1_, up2_, level_, detune_;
  float envFast_ = 0.f, envSlow_ = 0.f;
  float lastCut_ = -1.f, lastQ_ = -1.f;
  Biquad lp_;
  AlignedBuffer line_;
  int size_ = 0, write_ = 0;
  double lfo_ = 0.0;
  DcBlocker dc_;
};

}  // namespace openamp
