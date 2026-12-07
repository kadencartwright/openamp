#include "nodes/octave_node.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace openamp {

namespace {
constexpr double kTwoPi = 6.283185307179586;
// Band layouts. Each band's -3 dB bandwidth equals its spacing, so a partial
// always has a band within 3 dB of it. The level picking the peaks and each
// band's measured frequency are smoothed: notes beating inside a band would
// otherwise make the peaks flicker and the frequency estimate spike.
//   Accurate: 25 Hz apart up to 375 Hz, then 6.7 % (about a semitone).
//   Fast:     60 Hz apart up to 300 Hz, then 20 %: speaks in a few ms, but
//             close notes share a band.
using Layout = OctaveNode::Bank::Layout;
constexpr Layout kAccurate{25.0, 375.0, 1.067, 9000.0, 40.0, 6.0, 15.0};
constexpr Layout kFast{60.0, 300.0, 1.2, 9000.0, 50.0, 1.5, 3.0};
constexpr double kCascadeBw = 0.6435942529;  // -3 dB width of two cascaded one-poles, per one-pole width
constexpr float kMaxCorrection = 1.5f;       // a partial is within 3 dB of its peak band's centre gain
// Note starts: the fast bank takes over (within 1 ms) when its octave power is
// more than 2x (3 dB over) the accurate bank's, fully at 8x; it hands back
// over 15 ms once the accurate bank is within 3 dB. Powers are smoothed over 10 ms,
// so notes beating inside the fast bank's wide bands (a held chord) don't
// look like a new note.
constexpr double kMixUpMs = 1.0, kMixDownMs = 15.0, kPowSmoothMs = 10.0;
constexpr float kRatioStart = 2.f, kRatioFull = 8.f;
// The bank under this share of the mix lines its polarity up with the other
// (a flip there is all but inaudible). A held chord never brings the fast bank
// in (see the power smoothing), so the accurate bank only ever lines up with
// it on a new note.
constexpr float kAlignBelow = 0.1f;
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
  const Cx r{1.f + u.re, u.im};
  const float m = r.re * r.re + r.im * r.im;
  const float k = 1.f / std::sqrt(m);
  const bool tiny = m < 1e-12f;
  const Cx s{tiny ? 0.f : r.re * k, tiny ? 1.f : r.im * k};
  const bool flip = s.re * near.re + s.im * near.im < 0.f;
  return {flip ? -s.re : s.re, flip ? -s.im : s.im};
}
inline Cx principalHalf(Cx u) noexcept { return halfAngle(u, {1.f, 0.f}); }
}  // namespace

// x86-64: the per-band loops are also built for AVX2 (8 floats at a time)
// and picked at load time on CPUs that have it; the portable build otherwise
// only uses SSE2. No FMA in the AVX2 build, so both give the same output.
#if defined(__x86_64__) && defined(__GNUC__) && !defined(__AVX2__)
#define OPENAMP_OCTAVE_SIMD __attribute__((target_clones("avx2", "default")))
#else
#define OPENAMP_OCTAVE_SIMD
#endif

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

void OctaveNode::Bank::prepare(double sr, const Layout& l) {
  n = 0;
  std::array<double, kMaxBands> bw{};
  for (double f = l.bottom; f <= std::min(l.top, 0.42 * sr) && n < kMaxBands;) {
    const double step = f < l.linTop ? l.linStep : f * (l.ratio - 1.0);
    fc[n] = float(f);
    bw[n] = step;
    ++n;
    f += step;
  }
  for (int k = 0; k < kMaxBands; ++k) {
    s1.re[k] = s1.im[k] = z.re[k] = z.im[k] = P.re[k] = P.im[k] = freq.re[k] = freq.im[k] = 0.f;
    amp[k] = term[k] = 0.f;
    w.re[k] = h.re[k] = q.re[k] = 1.f;
    w.im[k] = h.im[k] = q.im[k] = 0.f;
    pole.re[k] = pole.im[k] = unitPole.im[k] = 0.f;
    unitPole.re[k] = gainIn[k] = invGain2[k] = 1.f;
    up1Mask[k] = up2Mask[k] = 0.f;
    dir[k] = 0;
    peak[k] = k;
  }
  for (int k = 0; k < n; ++k) {
    const double r = std::exp(-M_PI * (bw[k] / kCascadeBw) / sr), ang = kTwoPi * fc[k] / sr;
    const float pr = float(r * std::cos(ang)), pi = float(r * std::sin(ang));
    pole.re[k] = pr;
    pole.im[k] = pi;
    const float pm = std::sqrt(pr * pr + pi * pi);
    unitPole.re[k] = pr / pm;
    unitPole.im[k] = pi / pm;
    const float g = float(1.0 - r);  // each stage unity at the band centre
    gainIn[k] = g;
    invGain2[k] = 1.f / (g * g);
    // Up-shifted bands fade out between 0.40 and 0.45 fs.
    auto fade = [&](double f) { return float(std::clamp((0.45 * sr - f) / (0.05 * sr), 0.0, 1.0)); };
    up1Mask[k] = fade(2.0 * fc[k]);
    up2Mask[k] = fade(4.0 * fc[k]);
  }
  ampSmooth = float(std::exp(-1.0 / (l.ampSmoothMs * 1e-3 * sr)));
  freqSmooth = float(std::exp(-1.0 / (l.freqSmoothMs * 1e-3 * sr)));
}

void OctaveNode::Bank::mapTo(const Bank& other) {
  for (int k = 0; k < n; ++k) {
    int best = 0;
    for (int j = 1; j < other.n; ++j)
      if (std::fabs(other.fc[j] - fc[k]) < std::fabs(other.fc[best] - fc[k])) best = j;
    nearest[k] = best;
  }
}

// The per-band loops below are written without branches (both sides worked
// out, then picked) so the compiler vectorises them; the results are the same
// as the branching form, bit for bit.

// Two cascaded complex one-poles per band. Each band's partial estimate
// P = z / H(ω̂), with ω̂ the band's instantaneous frequency (from z's phase
// advance), so P has the partial's own amplitude and phase wherever it sits.
OPENAMP_OCTAVE_SIMD
void OctaveNode::Bank::analyse(float s) noexcept {
  const float as = ampSmooth, fs1 = 1.f - freqSmooth;
  for (int k = 0; k < n; ++k) {
    const Cx p{pole.re[k], pole.im[k]}, a1{s1.re[k], s1.im[k]}, zo{z.re[k], z.im[k]};
    const float g = gainIn[k];
    const Cx n1{g * s + p.re * a1.re - p.im * a1.im, p.re * a1.im + p.im * a1.re};
    const Cx nz{g * n1.re + p.re * zo.re - p.im * zo.im, g * n1.im + p.re * zo.im + p.im * zo.re};
    s1.re[k] = n1.re;
    s1.im[k] = n1.im;
    z.re[k] = nz.re;
    z.im[k] = nz.im;
    const float a2 = nz.re * nz.re + nz.im * nz.im;
    amp[k] = a2 + as * (amp[k] - a2);  // smoothed power: only compared
    // e^{jω̂}: the smoothed, level-weighted phase advance z·conj(z_prev).
    const Cx adv = mulConj(nz, zo);
    const Cx acc{freq.re[k] + fs1 * (adv.re - freq.re[k]), freq.im[k] + fs1 * (adv.im - freq.im[k])};
    freq.re[k] = acc.re;
    freq.im[k] = acc.im;
    // No signal yet: the band centre.
    const float em = acc.re * acc.re + acc.im * acc.im;
    const float k1 = 1.f / std::sqrt(em);
    const bool live = em > 1e-36f;
    const float ur = unitPole.re[k], ui = unitPole.im[k];
    const Cx e{live ? acc.re * k1 : ur, live ? acc.im * k1 : ui};
    // D = 1 - pole·e^{-jω̂}; 1/H(ω̂) = D² / g².
    const Cx pe = mulConj(p, e);
    const Cx D{1.f - pe.re, -pe.im};
    Cx corr = mul(D, D);
    const float inv = invGain2[k];
    corr = {corr.re * inv, corr.im * inv};
    const float cm = std::sqrt(corr.re * corr.re + corr.im * corr.im);
    const bool clip = cm > kMaxCorrection;
    corr = {clip ? corr.re * kMaxCorrection / cm : corr.re, clip ? corr.im * kMaxCorrection / cm : corr.im};
    const Cx Pk = mul(nz, corr);
    P.re[k] = Pk.re;
    P.im[k] = Pk.im;
    const float pa = std::sqrt(Pk.re * Pk.re + Pk.im * Pk.im);
    // w = P / |P|, or unchanged while P is ~0. (Written as one division of
    // picked operands: the compiler turns "keep the old value" into a
    // conditional store, which doesn't vectorise.)
    const bool some = pa > 1e-12f;
    const float den = some ? pa : 1.f;
    w.re[k] = (some ? Pk.re : w.re[k]) / den;
    w.im[k] = (some ? Pk.im : w.im[k]) / den;
  }
}

// Each band follows its louder neighbour uphill to a peak.
OPENAMP_OCTAVE_SIMD
void OctaveNode::Bank::findPeaks() noexcept {
  if (n < 2) {
    if (n == 1) dir[0] = 0, peak[0] = 0;
    return;
  }
  auto pick = [](float a, float l, float r) noexcept { return (r > a && r >= l) ? 1 : (l > a ? -1 : 0); };
  dir[0] = pick(amp[0], -1.f, amp[1]);
  for (int k = 1; k < n - 1; ++k) dir[k] = pick(amp[k], amp[k - 1], amp[k + 1]);
  dir[n - 1] = pick(amp[n - 1], amp[n - 2], -1.f);
  for (int k = n - 1; k >= 0; --k)
    if (dir[k] == 0) peak[k] = k;
    else if (dir[k] == 1) peak[k] = peak[k + 1];
  for (int k = 0; k < n; ++k)
    if (dir[k] == -1) peak[k] = peak[k - 1];
}

namespace {
inline Cx cube(Cx c) noexcept { return mul(mul(c, c), c); }
}  // namespace

OPENAMP_OCTAVE_SIMD
void OctaveNode::Bank::track(const Bank* align) noexcept {
  // Peaks follow their half and quarter phase continuously. (Only a few bands
  // are peaks at a time: this loop stays scalar.)
  for (int k = 0; k < n; ++k) {
    if (dir[k] != 0) continue;
    Cx hh = halfAngle({w.re[k], w.im[k]}, {h.re[k], h.im[k]});
    Cx qq = halfAngle(hh, {q.re[k], q.im[k]});
    if (align) {
      // Take the polarity that makes this bank's octaves of this partial
      // agree with the other bank's at the same frequency. Compared on the
      // outputs themselves (P·conj(h), P·conj(q)³), not on h and q: while a
      // band is still building up after a note starts it rings at its own
      // centre, so its phase estimate can be far off, and matching h alone
      // could leave the outputs opposed. h → -h needs q → j·q (q² = h still);
      // q → -q flips the −2 octave only.
      const int j = nearest[k];  // this band's nearest band in the other bank
      const Cx P0{P.re[k], P.im[k]}, P1{align->P.re[j], align->P.im[j]};
      const Cx th{align->h.re[j], align->h.im[j]}, tq{align->q.re[j], align->q.im[j]};
      const Cx o1 = mulConj(P0, hh), t1 = mulConj(P1, th);
      if (o1.re * t1.re + o1.im * t1.im < 0.f) {
        hh = {-hh.re, -hh.im};
        qq = {-qq.im, qq.re};
      }
      const Cx o2 = mulConj(P0, cube(qq)), t2 = mulConj(P1, cube(tq));
      if (o2.re * t2.re + o2.im * t2.im < 0.f) qq = {-qq.re, -qq.im};
    }
    h.re[k] = hh.re;
    h.im[k] = hh.im;
    q.re[k] = qq.re;
    q.im[k] = qq.im;
  }
  // The other bands keep their half / quarter phases locked to their peak's,
  // so a peak moving to a neighbour band continues seamlessly. (A band's peak
  // is always a peak, so the gathered values are already final.)
  for (int k = 0; k < n; ++k) {
    const int p = peak[k];
    gA.re[k] = w.re[p];
    gA.im[k] = w.im[p];
    gB.re[k] = h.re[p];
    gB.im[k] = h.im[p];
    gC.re[k] = q.re[p];
    gC.im[k] = q.im[p];
  }
  for (int k = 0; k < n; ++k) {
    const Cx hr = principalHalf(mulConj({w.re[k], w.im[k]}, {gA.re[k], gA.im[k]}));
    const Cx hk = mul({gB.re[k], gB.im[k]}, hr);
    const Cx qk = mul({gC.re[k], gC.im[k]}, principalHalf(hr));
    const bool follows = peak[k] != k;
    const float hr0 = h.re[k], hi0 = h.im[k], qr0 = q.re[k], qi0 = q.im[k];
    h.re[k] = follows ? hk.re : hr0;
    h.im[k] = follows ? hk.im : hi0;
    q.re[k] = follows ? qk.re : qr0;
    q.im[k] = follows ? qk.im : qi0;
  }
}

// Each peak's partial, from the peak band and its two neighbours weighted by
// level (all three estimate the same partial), so a partial handing over to
// the next band crossfades instead of stepping.
OPENAMP_OCTAVE_SIMD
float OctaveNode::Bank::synth(float g2, float g1, float u1, float u2) noexcept {
  // Every band's level-weighted octave term Re(P·c), vectorised...
  for (int k = 0; k < n; ++k) {
    const float wt = amp[k];
    const Cx u{w.re[k], w.im[k]}, hk{h.re[k], h.im[k]}, qk{q.re[k], q.im[k]};
    const Cx qc = conj(qk);
    const Cx qc3 = mul(mul(qc, qc), qc);
    const Cx u3 = mul(mul(u, u), u);
    const float m1 = u1 * up1Mask[k], m2 = u2 * up2Mask[k];
    const Cx c{g1 * hk.re + g2 * qc3.re + m1 * u.re + m2 * u3.re, -g1 * hk.im + g2 * qc3.im + m1 * u.im + m2 * u3.im};
    term[k] = wt * (P.re[k] * c.re - P.im[k] * c.im);
  }
  // ...then each peak sums its own and its neighbours' terms.
  float wet = 0.f;
  for (int p = 0; p < n; ++p) {
    if (dir[p] != 0) continue;
    const int lo = std::max(0, p - 1), hi = std::min(n - 1, p + 1);
    float wsum = 0.f, part = 0.f;
    for (int k = lo; k <= hi; ++k) {
      if (k != p && peak[k] != p) continue;
      part += term[k];
      wsum += amp[k];
    }
    if (wsum > 0.f) wet += part / wsum;
  }
  return 2.f * wet;  // P is the analytic half of a real partial
}

void OctaveNode::Bank::sanitize() noexcept {
  for (int k = 0; k < n; ++k)
    if (!std::isfinite(z.re[k]) || !std::isfinite(z.im[k]) || !std::isfinite(s1.re[k]) || !std::isfinite(s1.im[k]) ||
        !std::isfinite(freq.re[k]) || !std::isfinite(freq.im[k])) {
      s1.re[k] = s1.im[k] = z.re[k] = z.im[k] = P.re[k] = P.im[k] = freq.re[k] = freq.im[k] = 0.f;
      amp[k] = 0.f;
    }
}

void OctaveNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  slow_.prepare(sr, kAccurate);
  fast_.prepare(sr, kFast);
  slow_.mapTo(fast_);
  fast_.mapTo(slow_);
  mix_ = powSlow_ = powFast_ = 0.f;
  mixUp_ = float(1.0 / (kMixUpMs * 1e-3 * sr));
  mixDown_ = float(1.0 / (kMixDownMs * 1e-3 * sr));
  powSmooth_ = float(std::exp(-1.0 / (kPowSmoothMs * 1e-3 * sr)));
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
  float* lineBuf = line_.data();
  const float* x = in[0];
  float* y = out[0];

  for (int i = 0; i < nFrames; ++i) {
    const float s = x ? x[i] : 0.f;
    const float g2 = sub2_.next(), g1 = sub1_.next(), gd = dry_.next(), u1 = up1_.next(), u2 = up2_.next();

    // 1. Both banks: analyse, find peaks, follow phases. The bank that is
    //    (nearly) silent in the mix lines its polarity up with the audible one.
    slow_.analyse(s);
    slow_.findPeaks();
    fast_.analyse(s);
    fast_.findPeaks();
    fast_.track(mix_ < kAlignBelow ? &slow_ : nullptr);
    slow_.track(mix_ > 1.f - kAlignBelow ? &fast_ : nullptr);
    const float wetSlow = slow_.synth(g2, g1, u1, u2), wetFast = fast_.synth(g2, g1, u1, u2);

    // 2. Crossfade: the fast bank while the accurate one hasn't caught up.
    powSlow_ = wetSlow * wetSlow + powSmooth_ * (powSlow_ - wetSlow * wetSlow);
    powFast_ = wetFast * wetFast + powSmooth_ * (powFast_ - wetFast * wetFast);
    float target = 0.f;
    if (fastMode_ == 2) target = 1.f;
    else if (fastMode_ == 1 && powFast_ > 1e-12f)
      target = std::clamp((powFast_ - kRatioStart * powSlow_) / ((kRatioFull - kRatioStart) * powSlow_ + 1e-12f), 0.f, 1.f);
    mix_ = target > mix_ ? std::min(target, mix_ + mixUp_) : std::max(target, mix_ - mixDown_);
    float wet = wetSlow + mix_ * (wetFast - wetSlow);
    const float ax = std::fabs(s);

    // 3. Attack swell: the octaves fade in over Attack after each new note.
    envFast_ = ax + (ax > envFast_ ? aFastUp : aFastDown) * (envFast_ - ax);
    envSlow_ = envFast_ < envSlow_ ? envFast_ : envFast_ + aSlow * (envSlow_ - envFast_);
    if (swell && envFast_ > 1e-6f) wet *= std::min(1.f, envSlow_ / envFast_);

    // 4. Filter, then detune (a slowly swept short delay blended in).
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
  // Recover from any non-finite state (the banks are otherwise unconditionally stable).
  slow_.sanitize();
  fast_.sanitize();
}

}  // namespace openamp
