#include <algorithm>
#include <cmath>
#include <numeric>

#include "helpers.h"
#include "nodes/fx_nodes.h"
#include "rt.h"

using namespace openamp;
using namespace openamp::test;

namespace {
constexpr double kSr = 48000.0;

std::vector<float> runTape(std::vector<std::pair<const char*, float>> params, const std::vector<float>& x,
                           TapeNode* keep = nullptr) {
  TapeNode own("tape");
  TapeNode& t = keep ? *keep : own;
  // Clean defaults for measuring; each test turns on what it looks at.
  t.setParam("mix", 1.f);
  t.setParam("feedback", 0.f);
  t.setParam("wow", 0.f);
  t.setParam("age", 0.f);
  t.setParam("drive", 0.f);
  for (auto [id, v] : params) t.setParam(id, v);
  t.prepare(kSr, 64);
  return runNode(t, {x})[0];
}

std::size_t argmaxIn(const std::vector<float>& v, std::size_t from, std::size_t to) {
  std::size_t best = from;
  for (std::size_t i = from; i < std::min(to, v.size()); ++i)
    if (std::fabs(v[i]) > std::fabs(v[best])) best = i;
  return best;
}

// Deterministic white noise in [-a, a].
std::vector<float> noiseBurst(std::size_t len, std::size_t burst, float a) {
  std::vector<float> x(len, 0.f);
  std::uint32_t s = 12345;
  for (std::size_t i = 0; i < burst; ++i) {
    s = s * 1664525u + 1013904223u;
    x[i] = a * (float(s >> 8) / float(1u << 24) * 2.f - 1.f);
  }
  return x;
}

std::vector<float> sine(double hz, float amp, double seconds) {
  std::vector<float> x(std::size_t(kSr * seconds));
  for (std::size_t i = 0; i < x.size(); ++i) x[i] = amp * float(std::sin(2.0 * M_PI * hz * double(i) / kSr));
  return x;
}

// Spread (standard deviation, in samples) of a sine's period, from rising
// zero crossings located to a fraction of a sample.
double periodSpread(const std::vector<float>& v, std::size_t from, std::size_t to) {
  std::vector<double> zc;
  for (std::size_t i = from + 1; i < std::min(to, v.size()); ++i)
    if (v[i - 1] < 0.f && v[i] >= 0.f) zc.push_back(double(i - 1) + double(-v[i - 1]) / double(v[i] - v[i - 1]));
  std::vector<double> per;
  for (std::size_t k = 1; k < zc.size(); ++k) per.push_back(zc[k] - zc[k - 1]);
  const double mean = std::accumulate(per.begin(), per.end(), 0.0) / double(per.size());
  double var = 0;
  for (double p : per) var += (p - mean) * (p - mean);
  return std::sqrt(var / double(per.size()));
}
}  // namespace

TEST_CASE("Tape: the echo lands at Time; Sync follows the tempo like the stereo delay") {
  std::vector<float> x(48000, 0.f);
  x[0] = 0.1f;  // small: the tape stays linear
  auto y = runTape({{"time_ms", 250.f}}, x);
  const std::size_t at = argmaxIn(y, 100, y.size());
  CHECK(at >= 12000);
  CHECK(at <= 12012);  // the playback filters delay the peak by a few samples at most
  CHECK(peak(y, 0, 11900) < 1e-6f);  // mix 1: nothing before the echo

  std::vector<float> z(std::size_t(kSr), 0.f);
  z[0] = 0.1f;
  y = runTape({{"sync", 2.f}, {"bpm", 100.f}}, z);  // dotted 1/8 at 100 BPM = 450 ms
  const std::size_t s = argmaxIn(y, 100, y.size());
  CHECK(s >= 21600);
  CHECK(s <= 21612);
}

TEST_CASE("Tape: all three heads play at 1/3, 2/3 and 1 of Time") {
  std::vector<float> x(24000, 0.f);
  x[0] = 0.1f;
  auto y = runTape({{"time_ms", 300.f}, {"heads", 3.f}}, x);
  for (std::size_t at : {4800u, 9600u, 14400u}) {
    const std::size_t m = argmaxIn(y, at - 200, at + 200);
    CHECK(m >= at);
    CHECK(m <= at + 12);
    CHECK(peak(y, at - 200, at + 200) > 0.02f);
  }
  CHECK(peak(y, 5200, 9400) < 1e-3f);  // nothing between the heads
}

TEST_CASE("Tape: each repeat is darker than the last, more so with an older tape") {
  const auto x = noiseBurst(std::size_t(kSr * 1.2), 480, 0.05f);
  // High-frequency share of a stretch: energy of the first difference over energy.
  auto brightness = [](const std::vector<float>& v, std::size_t from, std::size_t to) {
    double e = 0, d = 0;
    for (std::size_t i = from + 1; i < to; ++i) {
      e += double(v[i]) * v[i];
      d += double(v[i] - v[i - 1]) * (v[i] - v[i - 1]);
    }
    return d / std::max(e, 1e-20);
  };
  const std::size_t T = 9600;  // 200 ms
  auto echoBrightness = [&](float age) {
    auto y = runTape({{"time_ms", 200.f}, {"feedback", 0.8f}, {"age", age}}, x);
    std::vector<double> b;
    for (int k = 1; k <= 4; ++k) b.push_back(brightness(y, k * T, k * T + 1200));
    return b;
  };
  const auto fresh = echoBrightness(0.f), old = echoBrightness(1.f);
  for (int k = 1; k < 4; ++k) {
    CHECK(old[k] < old[k - 1]);
    CHECK(fresh[k] < fresh[k - 1]);
  }
  CHECK(old[0] < 0.5 * fresh[0]);
}

TEST_CASE("Tape: wow & flutter wobble the echo's pitch; off, the echo is steady") {
  const auto x = sine(1000.0, 0.1f, 3.0);
  // Echo only (mix 1, no repeats), measured well after it starts.
  const auto steady = runTape({{"time_ms", 100.f}}, x);
  const auto wobbly = runTape({{"time_ms", 100.f}, {"wow", 1.f}}, x);
  const double s0 = periodSpread(steady, 9600, steady.size());
  const double s1 = periodSpread(wobbly, 9600, wobbly.size());
  CHECK(s0 < 0.005);
  CHECK(s1 > 0.05);   // a 48-sample period moving by tenths of a sample: a few cents
  CHECK(s1 < 0.5);    // ...not a warble
}

TEST_CASE("Tape: above 100 % repeats it runs away and settles; Saturation lowers where") {
  const auto x = noiseBurst(std::size_t(kSr * 4), 2400, 0.3f);
  auto run = [&](float drive) { return runTape({{"time_ms", 150.f}, {"feedback", 1.1f}, {"drive", drive}, {"wow", 0.3f}}, x); };
  const auto clean = run(0.f), hot = run(1.f);
  for (const auto* y : {&clean, &hot}) {
    CHECK(allFinite(*y));
    CHECK(peak(*y) < 1.2f);                          // bounded by the tape
    CHECK(rms(*y, y->size() - 24000, y->size()) > 1e-3);  // still going after 4 s
  }
  CHECK(rms(hot, hot.size() - 24000, hot.size()) < 0.7 * rms(clean, clean.size() - 24000, clean.size()));
  // Below 100 % (with the tape's losses) it dies away.
  const auto fading = runTape({{"time_ms", 150.f}, {"feedback", 0.6f}, {"age", 0.5f}}, x);
  CHECK(rms(fading, fading.size() - 24000, fading.size()) < 1e-4);
}

TEST_CASE("Tape: changing Time glides like the motor (no clicks, no reverse); Mix 0 is dry; no allocations") {
  const auto x = sine(440.0, 0.1f, 3.0);
  TapeNode t("tape");
  t.setParam("mix", 1.f);
  t.setParam("feedback", 0.f);
  t.setParam("wow", 0.f);
  t.setParam("time_ms", 150.f);
  t.prepare(kSr, 64);
  std::vector<float> y(x.size(), 0.f);
  float* op[2] = {y.data(), nullptr};
  std::vector<float> r(x.size(), 0.f);
  op[1] = r.data();
  rtalloc::reset();
  for (std::size_t pos = 0; pos + 64 <= x.size(); pos += 64) {
    if (pos == 48000) t.setParam("time_ms", 900.f);
    if (pos == 96000) t.setParam("time_ms", 60.f);
    const float* ip[2] = {x.data() + pos, x.data() + pos};
    float* o[2] = {op[0] + pos, op[1] + pos};
    RtScope rt;
    t.process(ip, o, 64);
  }
  CHECK(rtalloc::count() == 0);
  CHECK(allFinite(y));
  // The read speed stays within 0.5x..1.5x: the steepest a 0.1 sine at 440 Hz
  // can get is 1.5x its slope (plus a little filter overshoot).
  const float slope = 0.1f * float(2.0 * M_PI * 440.0 / kSr);
  CHECK(maxStep(y, 7300, y.size()) < 1.6f * slope);
  CHECK(maxStep(y, 7300, y.size()) > 1.2f * slope);  // it did speed up on the way back down

  std::vector<float> l(9600, 0.f);
  for (std::size_t i = 0; i < l.size(); ++i) l[i] = float(std::sin(double(i) * 0.05)) * 0.3f;
  TapeNode d("tape");
  d.setParam("mix", 0.f);
  d.prepare(kSr, 64);
  const auto out = runNode(d, {l, l});
  float err = 0;
  for (std::size_t i = 0; i < l.size(); ++i) err = std::max({err, std::fabs(out[0][i] - l[i]), std::fabs(out[1][i] - l[i])});
  CHECK(err < 1e-6f);
}
