#include "nodes/octave_node.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace openamp {

namespace {
constexpr double kTwoPi = 6.283185307179586;
// Band layout: 25 Hz apart up to 375 Hz (narrower bands would be too slow on
// the low strings), then a constant 6.7 % (about a semitone) up to 9 kHz. Each
// band's -3 dB bandwidth equals its spacing, so a partial always has a band
// within 3 dB of it.
constexpr double kLinStep = 25.0, kLinTop = 375.0, kRatio = 1.067, kTop = 9000.0, kBottom = 40.0;
constexpr double kCascadeBw = 0.6435942529;  // -3 dB width of two cascaded one-poles, per one-pole width
constexpr float kMaxCorrection = 1.5f;       // a partial is within 3 dB of its peak band's centre gain
// Smoothing of what picks the peaks (band levels) and of each band's measured
// frequency: neighbouring notes beat against each other inside a band, and
// unsmoothed, the peaks flicker and the frequency estimate spikes.
constexpr double kAmpSmoothMs = 6.0, kFreqSmoothMs = 15.0;
constexpr float kDetuneBaseMs = 12.f, kDetuneSweepMs = 1.5f, kDetuneHz = 0.8f;

struct Cx {
  float re, im;
};
inline Cx mul(Cx a, Cx b) noexcept { return {a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re}; }
inline Cx mulConj(Cx a, Cx b) noexcept { return {a.re * b.re + a.im * b.im, a.im * b.re - a.re * b.im}; }  // a·conj(b)
inline Cx conj(Cx a) noexcept { return {a.re, -a.im}; }
// The square root of a unit phasor nearest `near` (the branch that keeps it
// continuous); for unit u, ±(1+u)/|1+u| are its two roots.
inline Cx halfAngle(Cx u, Cx near) noexcept {
  Cx r{1.f + u.re, u.im};
  const float m = r.re * r.re + r.im * r.im;
  if (m < 1e-12f) r = {0.f, 1.f};
  else {
    const float k = 1.f / std::sqrt(m);
    r = {r.re * k, r.im * k};
  }
  if (r.re * near.re + r.im * near.im < 0.f) r = {-r.re, -r.im};
  return r;
}
inline Cx principalHalf(Cx u) noexcept { return halfAngle(u, {1.f, 0.f}); }
}  // namespace

OctaveNode::OctaveNode(std::string id)
    : Node(std::move(id), "octave", 1, 1,
           {ParamDesc::cont("sub2", "−2 oct", "", 0.f, 1.f, 0.f),
            ParamDesc::cont("sub1", "−1 oct", "", 0.f, 1.f, 0.5f),
            ParamDesc::cont("dry", "Dry", "", 0.f, 1.f, 1.f),
            ParamDesc::cont("up1", "+1 oct", "", 0.f, 1.f, 0.5f),
            ParamDesc::cont("up2", "+2 oct", "", 0.f, 1.f, 0.f),
            ParamDesc::cont("attack_ms", "Attack", "ms", 1.f, 2000.f, 1.f, true),
            ParamDesc::cont("filter_hz", "Filter", "Hz", 200.f, 16000.f, 16000.f, true),
            ParamDesc::cont("q", "Q", "", 0.5f, 8.f, 0.707f, true),
            ParamDesc::cont("detune", "Detune", "", 0.f, 1.f, 0.f),
            ParamDesc::cont("level_db", "Level", "dB", -24.f, 12.f, 0.f)}) {}

void OctaveNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  // Bands.
  std::array<double, kMaxBands> fc{}, bw{};
  int n = 0;
  for (double f = kBottom; f <= std::min(kTop, 0.42 * sr) && n < kMaxBands;) {
    const double step = f < kLinTop ? kLinStep : f * (kRatio - 1.0);
    fc[n] = f;
    bw[n] = step;
    ++n;
    f += step;
  }
  bands_ = n;
  for (int k = 0; k < n; ++k) {
    const double r = std::exp(-M_PI * (bw[k] / kCascadeBw) / sr), w = kTwoPi * fc[k] / sr;
    pole_[k] = {float(r * std::cos(w)), float(r * std::sin(w))};
    gainIn_[k] = float(1.0 - r);  // each stage unity at the band centre
    s1_[k] = z_[k] = P_[k] = {0.f, 0.f};
    freq_[k] = {0.f, 0.f};
    amp_[k] = 0.f;
    w_[k] = h_[k] = q_[k] = {1.f, 0.f};
    // Up-shifted bands fade out between 0.40 and 0.45 fs.
    auto fade = [&](double f) { return float(std::clamp((0.45 * sr - f) / (0.05 * sr), 0.0, 1.0)); };
    up1Mask_[k] = fade(2.0 * fc[k]);
    up2Mask_[k] = fade(4.0 * fc[k]);
  }
  ampSmooth_ = float(std::exp(-1.0 / (kAmpSmoothMs * 1e-3 * sr)));
  freqSmooth_ = float(std::exp(-1.0 / (kFreqSmoothMs * 1e-3 * sr)));
  sub2_.prepare(sr, 20.f, param(0));
  sub1_.prepare(sr, 20.f, param(1));
  dry_.prepare(sr, 20.f, param(2));
  up1_.prepare(sr, 20.f, param(3));
  up2_.prepare(sr, 20.f, param(4));
  detune_.prepare(sr, 50.f, param(8));
  level_.prepare(sr, 20.f, std::pow(10.f, param(9) / 20.f));
  envFast_ = envSlow_ = 0.f;
  lastCut_ = lastQ_ = -1.f;
  updateFilter();
  lp_.reset();
  size_ = int(sr * (kDetuneBaseMs + kDetuneSweepMs) * 0.001) + 8;
  line_.resize(std::size_t(size_));
  line_.clear();
  write_ = 0;
  lfo_ = 0.0;
  dc_.prepare(sr, 10.0);
}

void OctaveNode::updateFilter() noexcept {
  const float cut = param(6), q = param(7);
  if (cut == lastCut_ && q == lastQ_) return;
  lastCut_ = cut;
  lastQ_ = q;
  lp_.c = BiquadCoeffs::make(BiquadCoeffs::Type::LowPass, sampleRate_, std::min<double>(cut, 0.45 * sampleRate_), q, 0);
}

void OctaveNode::process(const float* const* in, float* const* out, int nFrames) noexcept {
  updateFilter();
  sub2_.setTarget(param(0));
  sub1_.setTarget(param(1));
  dry_.setTarget(param(2));
  up1_.setTarget(param(3));
  up2_.setTarget(param(4));
  detune_.setTarget(param(8));
  level_.setTarget(std::pow(10.f, param(9) / 20.f));
  const float sr = float(sampleRate_);
  const float attackS = param(5) * 1e-3f;
  const bool swell = attackS > 0.002f;
  const float aFastUp = std::exp(-1.f / (0.001f * sr)), aFastDown = std::exp(-1.f / (0.05f * sr));
  const float aSlow = std::exp(-1.f / (std::max(attackS, 0.001f) * sr));
  const double lfoInc = kTwoPi * kDetuneHz / sr;
  const int N = bands_;
  float* lineBuf = line_.data();
  const float* x = in[0];
  float* y = out[0];

  for (int i = 0; i < nFrames; ++i) {
    const float s = x ? x[i] : 0.f;
    const float g2 = sub2_.next(), g1 = sub1_.next(), gd = dry_.next(), u1 = up1_.next(), u2 = up2_.next();

    // 1. Analysis: two cascaded complex one-poles per band. Each band's
    //    partial estimate P = z / H(ω̂), with ω̂ the band's instantaneous
    //    frequency (from z's phase advance), so P has the partial's own
    //    amplitude and phase wherever it sits in the band.
    for (int k = 0; k < N; ++k) {
      const Cx p{pole_[k].re, pole_[k].im}, a1{s1_[k].re, s1_[k].im}, zo{z_[k].re, z_[k].im};
      const float g = gainIn_[k];
      const Cx n1{g * s + p.re * a1.re - p.im * a1.im, p.re * a1.im + p.im * a1.re};
      const Cx nz{g * n1.re + p.re * zo.re - p.im * zo.im, g * n1.im + p.re * zo.im + p.im * zo.re};
      s1_[k] = {n1.re, n1.im};
      z_[k] = {nz.re, nz.im};
      const float a2 = nz.re * nz.re + nz.im * nz.im;
      amp_[k] = a2 + ampSmooth_ * (amp_[k] - a2);  // smoothed power: only compared
      // e^{jω̂}: the phase advance, weighted by level and smoothed, so beats
      // between neighbouring notes don't make it spike.
      //    (freq_ is the smoothed, level-weighted advance z·conj(z_prev).)
      const Cx adv = mulConj(nz, zo);
      const Cx acc{freq_[k].re + (1.f - freqSmooth_) * (adv.re - freq_[k].re),
                   freq_[k].im + (1.f - freqSmooth_) * (adv.im - freq_[k].im)};
      freq_[k] = {acc.re, acc.im};
      Cx e = acc;
      const float em = e.re * e.re + e.im * e.im;
      if (em > 1e-36f) {
        const float k1 = 1.f / std::sqrt(em);
        e = {e.re * k1, e.im * k1};
      } else {
        e = {pole_[k].re, pole_[k].im};  // no signal yet: the band centre
        const float pm = std::sqrt(e.re * e.re + e.im * e.im);
        e = {e.re / pm, e.im / pm};
      }
      // D = 1 - pole·e^{-jω̂}; 1/H(ω̂) = D² / g².
      const Cx pe = mulConj(p, e);
      const Cx D{1.f - pe.re, -pe.im};
      Cx corr = mul(D, D);
      const float inv = 1.f / (g * g);
      corr = {corr.re * inv, corr.im * inv};
      const float cm = std::sqrt(corr.re * corr.re + corr.im * corr.im);
      if (cm > kMaxCorrection) corr = {corr.re * kMaxCorrection / cm, corr.im * kMaxCorrection / cm};
      const Cx P = mul(nz, corr);
      P_[k] = {P.re, P.im};
      const float pa = std::sqrt(P.re * P.re + P.im * P.im);
      if (pa > 1e-12f) w_[k] = {P.re / pa, P.im / pa};
    }
    // 2. Peaks: each band follows its louder neighbour uphill to a peak.
    for (int k = 0; k < N; ++k) {
      const float a = amp_[k];
      const float r = k + 1 < N ? amp_[k + 1] : -1.f, l = k > 0 ? amp_[k - 1] : -1.f;
      dir_[k] = (r > a && r >= l) ? 1 : (l > a ? -1 : 0);
    }
    for (int k = N - 1; k >= 0; --k)
      if (dir_[k] == 0) peak_[k] = k;
      else if (dir_[k] == 1) peak_[k] = peak_[k + 1];
    for (int k = 0; k < N; ++k)
      if (dir_[k] == -1) peak_[k] = peak_[k - 1];
    // 3. Each peak follows its half and quarter phase continuously.
    for (int k = 0; k < N; ++k) {
      if (dir_[k] != 0) continue;
      const Cx h = halfAngle({w_[k].re, w_[k].im}, {h_[k].re, h_[k].im});
      const Cx q = halfAngle(h, {q_[k].re, q_[k].im});
      h_[k] = {h.re, h.im};
      q_[k] = {q.re, q.im};
    }
    // 4. The other bands keep their half / quarter phases locked to their
    //    peak's, so a peak moving to a neighbour band continues seamlessly.
    for (int k = 0; k < N; ++k) {
      const int p = peak_[k];
      if (p == k) continue;
      const Cx hr = principalHalf(mulConj({w_[k].re, w_[k].im}, {w_[p].re, w_[p].im}));
      const Cx hk = mul({h_[p].re, h_[p].im}, hr);
      const Cx qk = mul({q_[p].re, q_[p].im}, principalHalf(hr));
      h_[k] = {hk.re, hk.im};
      q_[k] = {qk.re, qk.im};
    }
    // 5. Each peak's partial, from the peak band and its two neighbours
    //    weighted by level (all three estimate the same partial), so a partial
    //    handing over to the next band crossfades instead of stepping.
    float wet = 0.f;
    for (int p = 0; p < N; ++p) {
      if (dir_[p] != 0) continue;
      const int lo = std::max(0, p - 1), hi = std::min(N - 1, p + 1);
      float wsum = 0.f, part = 0.f;
      for (int k = lo; k <= hi; ++k) {
        if (k != p && peak_[k] != p) continue;
        const float wt = amp_[k];
        const Cx u{w_[k].re, w_[k].im}, h{h_[k].re, h_[k].im}, q{q_[k].re, q_[k].im};
        const Cx qc = conj(q);
        const Cx qc3 = mul(mul(qc, qc), qc);
        const Cx u3 = mul(mul(u, u), u);
        const float m1 = u1 * up1Mask_[k], m2 = u2 * up2Mask_[k];
        const Cx c{g1 * h.re + g2 * qc3.re + m1 * u.re + m2 * u3.re, -g1 * h.im + g2 * qc3.im + m1 * u.im + m2 * u3.im};
        part += wt * (P_[k].re * c.re - P_[k].im * c.im);  // Re(P·c)
        wsum += wt;
      }
      if (wsum > 0.f) wet += part / wsum;
    }
    wet *= 2.f;  // P is the analytic half of a real partial

    // 6. Attack swell: the octaves fade in over Attack after each new note.
    const float ax = std::fabs(s);
    envFast_ = ax + (ax > envFast_ ? aFastUp : aFastDown) * (envFast_ - ax);
    envSlow_ = envFast_ < envSlow_ ? envFast_ : envFast_ + aSlow * (envSlow_ - envFast_);
    if (swell && envFast_ > 1e-6f) wet *= std::min(1.f, envSlow_ / envFast_);

    // 7. Filter, then detune (a slowly swept short delay blended in).
    wet = lp_.tick(dc_.tick(wet));
    lineBuf[write_] = wet;
    const float d = detune_.next();
    if (d > 1e-4f) {
      const float delay = (kDetuneBaseMs + kDetuneSweepMs * 0.5f * float(std::sin(lfo_))) * 1e-3f * sr;
      float rp = float(write_) - delay;
      while (rp < 0.f) rp += float(size_);
      const int i0 = int(rp);
      const float t = rp - float(i0);
      const float dl = lineBuf[i0] + t * (lineBuf[(i0 + 1) % size_] - lineBuf[i0]);
      wet = wet * (1.f - 0.5f * d) + dl * 0.5f * d;
    }
    lfo_ += lfoInc;
    if (lfo_ > kTwoPi) lfo_ -= kTwoPi;
    if (++write_ >= size_) write_ = 0;

    y[i] = (gd * s + wet) * level_.next();
  }
  // Recover from any non-finite state (the bank is otherwise unconditionally stable).
  for (int k = 0; k < N; ++k)
    if (!std::isfinite(z_[k].re) || !std::isfinite(z_[k].im) || !std::isfinite(s1_[k].re) || !std::isfinite(s1_[k].im))
      s1_[k] = z_[k] = {0.f, 0.f};
}

}  // namespace openamp
