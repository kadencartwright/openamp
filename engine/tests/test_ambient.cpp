// Ambient reverb (Cloud Seed port): decay calibration, diffusion, low end,
// stereo, transparency, block-size independence, glitch-free size changes.
#include <cmath>

#include "helpers.h"
#include "nodes/ambient_node.h"

using namespace openamp;
using namespace openamp::test;

namespace {
constexpr double kSr = 48000;

std::vector<float> noiseBurst(double seconds, double burstS, float amp = 0.3f) {
  std::vector<float> x(std::size_t(seconds * kSr), 0.f);
  std::uint32_t r = 11;
  for (std::size_t i = 0; i < std::size_t(burstS * kSr); ++i) {
    r = r * 1664525u + 1013904223u;
    x[i] = amp * (float(r >> 8) / float(1u << 24) - 0.5f) * 2.f;
  }
  return x;
}

std::vector<float> sineBurst(double seconds, double burstS, double hz, float amp = 0.3f) {
  std::vector<float> x(std::size_t(seconds * kSr), 0.f);
  for (std::size_t i = 0; i < std::size_t(burstS * kSr); ++i) x[i] = amp * float(std::sin(2 * M_PI * hz * double(i) / kSr));
  return x;
}

double db(double v) { return 20.0 * std::log10(std::max(v, 1e-12)); }

// RT60 from the slope between two windows of the tail (100 ms RMS windows).
double rt60(const std::vector<float>& y, double t1, double t2) {
  auto at = [&](double t) { return db(rms(y, std::size_t(t * kSr), std::size_t((t + 0.1) * kSr))); };
  return 60.0 * (t2 - t1) / (at(t1) - at(t2));
}

std::vector<std::vector<float>> wetOnly(AmbientReverbNode& n, const std::vector<float>& x, int block = 64) {
  n.setParam("mix", 1.f);
  n.setParam("predelay_ms", 0.f);
  n.prepare(kSr, 256);
  return runNode(n, {x, x}, block);
}

double correlation(const std::vector<float>& a, const std::vector<float>& b, std::size_t from, std::size_t to) {
  double ab = 0, aa = 0, bb = 0;
  for (std::size_t i = from; i < to; ++i) ab += double(a[i]) * b[i], aa += double(a[i]) * a[i], bb += double(b[i]) * b[i];
  return ab / std::sqrt(aa * bb + 1e-30);
}
}  // namespace

TEST_CASE("Ambient: measured decay time follows the Decay knob") {
  for (float target : {2.f, 6.f}) {
    AmbientReverbNode n("a");
    n.setParam("decay_s", target);
    n.setParam("low_end", 1.f);  // full-length lows: broadband decay ~ Decay
    n.setParam("damping_hz", 16000.f);
    auto y = wetOnly(n, noiseBurst(target * 1.2 + 1.0, 0.3));
    CHECK(allFinite(y[0]));
    CHECK(allFinite(y[1]));
    const double t1 = 0.6, t2 = 0.6 + target * 0.5;
    const double measured = rt60(y[0], t1, t2);
    MESSAGE("decay " << target << " s -> measured RT60 " << measured << " s");
    CHECK(measured > target * 0.75);
    CHECK(measured < target * 1.3);
  }
}

TEST_CASE("Ambient: a mono input comes out as a wide, decorrelated stereo tail") {
  AmbientReverbNode n("a");
  auto y = wetOnly(n, noiseBurst(3.0, 0.3));
  const double c = correlation(y[0], y[1], std::size_t(0.5 * kSr), std::size_t(2.5 * kSr));
  MESSAGE("L/R correlation " << c);
  CHECK(std::fabs(c) < 0.3);
  CHECK(rms(y[1], std::size_t(0.5 * kSr)) == doctest::Approx(rms(y[0], std::size_t(0.5 * kSr))).epsilon(0.3));
}

TEST_CASE("Ambient: high diffusion smears the attack, low diffusion leaves it grainy") {
  std::vector<float> click(std::size_t(1.0 * kSr), 0.f);
  click[0] = 1.f;
  auto crest = [&](float diffusion) {
    AmbientReverbNode n("a");
    n.setParam("diffusion", diffusion);
    n.setParam("mod_depth", 0.f);
    auto y = wetOnly(n, click);
    const std::size_t a = 0, b = std::size_t(0.25 * kSr);
    return double(peak(y[0], a, b)) / rms(y[0], a, b);
  };
  const double grainy = crest(0.f), smooth = crest(1.f);
  MESSAGE("crest factor of the first 250 ms: diffusion 0 -> " << grainy << ", diffusion 1 -> " << smooth);
  CHECK(smooth < grainy * 0.5);
}

TEST_CASE("Ambient: Low end sets how long the lows ring") {
  auto tail = [&](float lowEnd) {
    AmbientReverbNode n("a");
    n.setParam("decay_s", 6.f);
    n.setParam("low_end", lowEnd);
    n.setParam("lowcut_hz", 20.f);
    auto y = wetOnly(n, sineBurst(3.0, 0.3, 100.0));
    return db(rms(y[0], std::size_t(2.0 * kSr), std::size_t(2.5 * kSr))) -
           db(rms(y[0], std::size_t(0.4 * kSr), std::size_t(0.9 * kSr)));
  };
  const double thin = tail(0.f), full = tail(1.f);
  MESSAGE("100 Hz drop from 0.4 s to 2 s: low end 0 -> " << thin << " dB, low end 1 -> " << full << " dB");
  CHECK(thin < full - 10.0);
}

TEST_CASE("Ambient: turning up Decay lengthens the tail without making it much louder") {
  double lo = 1e9, hi = -1e9;
  for (float d : {1.f, 6.f, 30.f}) {
    AmbientReverbNode n("a");
    n.setParam("decay_s", d);
    auto x = noiseBurst(16.0, 16.0, 0.3f);
    auto y = wetOnly(n, x);
    const double level = db(rms(y[0], std::size_t(12 * kSr))) - db(rms(x, std::size_t(12 * kSr)));
    MESSAGE("decay " << d << " s: steady wet level " << level << " dB re input");
    lo = std::min(lo, level), hi = std::max(hi, level);
  }
  CHECK(lo > -10.0);
  CHECK(hi < -2.0);
  CHECK(hi - lo < 6.0);
}

TEST_CASE("Ambient: mix 0 is bit-transparent and the dry signal passes untouched") {
  AmbientReverbNode n("a");
  n.setParam("mix", 0.f);
  n.prepare(kSr, 64);
  auto x = synthGuitarDI(kSr, 1.0);
  auto y = runNode(n, {x, x});
  CHECK(y[0] == x);
  CHECK(y[1] == x);
}

TEST_CASE("Ambient: output does not depend on the host buffer size") {
  auto x = noiseBurst(256.0 * 280 / kSr, 0.2);  // whole blocks for both sizes
  AmbientReverbNode a("a"), b("b");
  auto ya = wetOnly(a, x, 32);
  auto yb = wetOnly(b, x, 256);
  CHECK(ya[0] == yb[0]);
  CHECK(ya[1] == yb[1]);
}

TEST_CASE("Ambient: one connected input feeds both sides") {
  AmbientReverbNode n("a");
  n.setParam("mix", 1.f);
  n.prepare(kSr, 64);
  auto x = noiseBurst(1.0, 0.2);
  std::vector<float> l(x.size()), r(x.size());
  for (std::size_t pos = 0; pos + 64 <= x.size(); pos += 64) {
    const float* ip[2] = {x.data() + pos, nullptr};
    float* op[2] = {l.data() + pos, r.data() + pos};
    RtScope rt;
    n.process(ip, op, 64);
  }
  CHECK(rms(l, std::size_t(0.3 * kSr)) > 1e-3);
  CHECK(rms(r, std::size_t(0.3 * kSr)) > 1e-3);
}

TEST_CASE("Ambient: sweeping every control while playing stays finite, bounded and click-free") {
  AmbientReverbNode n("a");
  n.setParam("mix", 1.f);
  n.prepare(kSr, 64);
  auto x = synthSine(kSr, 8.0, 220, 0.3f);
  std::vector<float> l(x.size()), r(x.size());
  const auto& ps = n.params();
  int step = 0;
  for (std::size_t pos = 0; pos + 64 <= x.size(); pos += 64, ++step) {
    // Every 0.25 s jump one control (not Mix) to its min or max.
    if (step % 188 == 0 && step > 0) {
      const int p = 1 + (step / 188) % int(ps.size() - 1);
      n.setParam(p, (step / 188) % 2 ? ps[std::size_t(p)].max : ps[std::size_t(p)].min);
    }
    const float* ip[2] = {x.data() + pos, x.data() + pos};
    float* op[2] = {l.data() + pos, r.data() + pos};
    RtScope rt;
    n.process(ip, op, 64);
  }
  CHECK(allFinite(l));
  CHECK(allFinite(r));
  MESSAGE("peak " << peak(l) << " max step " << maxStep(l));
  CHECK(peak(l) < 4.f);
  // A 220 Hz sine at 0.3 changes by at most ~0.009 per sample; the wet tail is a
  // sum of such sines, so a jump far above that would be a click.
  CHECK(maxStep(l) < 0.25f);
}
