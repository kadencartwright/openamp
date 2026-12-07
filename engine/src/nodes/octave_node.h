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
// Two banks, for speed and for chords. Separating two notes Δf apart takes
// about 1/Δf of listening, so narrow bands (good chords) are slow to speak.
// A second, fast bank with wide bands runs alongside. While the accurate bank
// has much less octave than the fast one (it hasn't caught up with a new
// note yet), the octaves come from the fast bank; as it catches up they
// crossfade back. A steady chord keeps the two level, so it stays accurate.
// A sub-octave can come out in either of two polarities and each bank picks
// its own, so the bank that is (nearly) silent in the mix keeps lining its
// sub-octaves up with the audible one's: the crossfade doesn't dip.
//
// Measured (sine notes, Dry off, time to full level): −1 / +1 octaves in
// 3.5–10 ms instead of 10–23 ms; +2 in 5–12 ms instead of 20–35 ms. The +2
// can still dip 3–5 dB during the handover (it multiplies the banks' phase
// differences by four), about 10 dB on low E. No added latency on the dry path.
class OctaveNode final : public Node {
 public:
  static constexpr int kMaxBands = 96;
  explicit OctaveNode(std::string id);
  void prepare(double sr, int maxBlock) override;
  void process(const float* const* in, float* const* out, int n) noexcept override;
  int bandsForTest() const noexcept { return slow_.n; }
  // Fast note-start path: 0 off, 1 normal, 2 always (to measure what it buys).
  void setFastPathForTest(int mode) noexcept { fastMode_ = mode; }
  float mixForTest() const noexcept { return mix_; }

  // One filter bank and its partial tracking.
  struct Bank {
    struct Layout {
      double linStep, linTop, ratio, top, bottom, ampSmoothMs, freqSmoothMs;
    };
    // A complex number per band, stored as two float arrays (real parts, then
    // imaginary parts) so the per-band loops vectorise (SSE / AVX / NEON).
    struct Cs {
      std::array<float, kMaxBands> re{}, im{};
    };
    int n = 0;
    // Per band: pole, the two stages' state, the partial estimate P, its unit
    // phasor, the tracked half / quarter phasors, the smoothed phase advance.
    Cs pole, unitPole, s1, z, P, w, h, q, freq;
    std::array<float, kMaxBands> fc{}, gainIn{}, invGain2{}, amp{}, up1Mask{}, up2Mask{};
    std::array<int, kMaxBands> dir{}, peak{}, nearest{};  // nearest: band of the other bank
    // Scratch: values gathered from other bands (or the other bank) so the
    // loops using them stay vectorisable, and synth's per-band terms.
    Cs gA, gB, gC;
    std::array<float, kMaxBands> term{};
    float ampSmooth = 0.f, freqSmooth = 0.f;
    void prepare(double sr, const Layout& l);
    void mapTo(const Bank& other);
    void analyse(float s) noexcept;
    void findPeaks() noexcept;
    // Follow the peaks' half / quarter phases; if `align` is given, each peak
    // also takes the polarity of the other bank's band at its frequency.
    void track(const Bank* align) noexcept;
    float synth(float g2, float g1, float u1, float u2) noexcept;
    void sanitize() noexcept;
  };

 private:
  void updateFilter() noexcept;
  Bank slow_, fast_;
  int fastMode_ = 1;
  // Note-start crossfade: 0 = accurate bank, 1 = fast bank; driven by the two
  // banks' smoothed octave power.
  float mix_ = 0.f, powSlow_ = 0.f, powFast_ = 0.f, powSmooth_ = 0.f;
  float mixUp_ = 0.f, mixDown_ = 0.f;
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
