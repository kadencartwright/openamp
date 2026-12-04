// Tuner: the YIN detector, the lock-free input tap and the engine's tuner mode.
#include "helpers.h"

#include "dsp/pitch.h"

using namespace openamp;
using namespace openamp::test;

namespace {

// A guitar-like note: 12 harmonics, a weak fundamental (the classic octave-error
// trap), a pluck decay and a little noise; `stiffness` makes upper partials sharp
// the way a real string's are.
std::vector<float> pluck(double sr, double hz, double seconds, float fundamental = 0.35f, double stiffness = 0.0) {
  std::vector<float> x(std::size_t(sr * seconds));
  std::uint32_t seed = 12345;
  for (std::size_t i = 0; i < x.size(); ++i) {
    const double t = double(i) / sr;
    double s = 0.0;
    for (int k = 1; k <= 12; ++k) {
      const double fk = hz * k * std::sqrt(1.0 + stiffness * k * k);
      const double a = (k == 1 ? fundamental : 1.0 / k) * std::exp(-t * (1.5 + 0.4 * k));
      s += a * std::sin(2.0 * M_PI * fk * t + 0.7 * k);
    }
    seed = seed * 1664525u + 1013904223u;
    s += 0.002 * (double(seed >> 8) / double(1 << 24) - 0.5);
    x[i] = float(0.3 * s);
  }
  return x;
}

double centsOff(double hz, double ref) { return 1200.0 * std::log2(hz / ref); }

}  // namespace

TEST_CASE("Tuner: YIN finds open-string pitches to within a cent, without octave errors") {
  for (const double sr : {48000.0, 44100.0, 96000.0}) {
    PitchDetector d;
    d.prepare(sr);
    // Low B (7-string / drop tunings), then standard E A D G B E, then a high fret.
    for (const double hz : {61.74, 82.41, 110.0, 146.83, 196.0, 246.94, 329.63, 659.26}) {
      const auto x = pluck(sr, hz, 0.25);
      // Analyse 100 ms into the note, as the tuner does while a string rings.
      const int n = d.needed();
      const std::size_t at = std::size_t(0.1 * sr);
      const Pitch p = d.detect(x.data() + at, n);
      INFO("sr " << sr << " note " << hz << " got " << p.hz);
      REQUIRE(p.hz > 0.f);
      CHECK(std::fabs(centsOff(p.hz, hz)) < 0.5);
      CHECK(p.clarity > 0.8f);
    }
  }
}

TEST_CASE("Tuner: a stiff string (sharp upper partials) still reads within a few cents") {
  PitchDetector d;
  d.prepare(48000);
  for (const double hz : {82.41, 110.0, 196.0, 329.63}) {
    const auto x = pluck(48000, hz, 0.25, 0.35f, 0.00008);  // 12th partial ~10 cents sharp
    const Pitch p = d.detect(x.data() + 4800, d.needed());
    INFO(hz << " -> " << p.hz);
    REQUIRE(p.hz > 0.f);
    CHECK(std::fabs(centsOff(p.hz, hz)) < 4.0);
    CHECK(centsOff(p.hz, hz) > 0.0);  // biased sharp, like the string itself
  }
}

TEST_CASE("Tuner: silence and noise give no pitch") {
  PitchDetector d;
  d.prepare(48000);
  std::vector<float> silence(std::size_t(d.needed()), 0.f);
  CHECK(d.detect(silence.data(), d.needed()).hz == 0.f);
  std::vector<float> noise(std::size_t(d.needed()));
  std::uint32_t seed = 1;
  for (auto& v : noise) {
    seed = seed * 1664525u + 1013904223u;
    v = 0.3f * (float(seed >> 8) / float(1 << 24) - 0.5f);
  }
  const Pitch p = d.detect(noise.data(), d.needed());
  CHECK(p.hz == 0.f);
  CHECK(p.levelDb > -30.f);  // loud, just not pitched
}

TEST_CASE("Tuner: note names and cents") {
  CHECK(nearestNote(440.f).name == "A");
  CHECK(nearestNote(440.f).octave == 4);
  CHECK(nearestNote(440.f).cents == doctest::Approx(0.f).epsilon(0.001));
  CHECK(nearestNote(82.41f).name == "E");
  CHECK(nearestNote(82.41f).octave == 2);
  CHECK(nearestNote(445.f).cents == doctest::Approx(19.56f).epsilon(0.01));
  CHECK(nearestNote(277.18f).name == "C#");
  CHECK(nearestNote(0.f).name.empty());
}

TEST_CASE("Tuner: a single stray reading never reaches the display") {
  PitchSmoother s;
  CHECK(s.push(110.f) == 0.f);      // a first frame alone (maybe the pick) shows nothing
  CHECK(s.push(110.2f) == 110.2f);  // agrees with the last frame
  CHECK(s.push(55.1f) == 110.2f);   // an octave slip is held back
  CHECK(s.push(110.1f) == 110.2f);  // (disagrees with the slip: still held)
  CHECK(s.push(0.f) == 110.2f);     // a single dropout is held back too
  CHECK(s.push(0.f) == 0.f);        // two silent frames: the note has ended
  CHECK(s.push(82.4f) == 0.f);      // a new note shows one frame later
  CHECK(s.push(82.5f) == 82.5f);
  s.reset();
  CHECK(s.push(196.f) == 0.f);  // nothing carried over from before the reset
  CHECK(s.push(196.1f) == 196.1f);
}

TEST_CASE("Tuner: the tap returns the newest samples in order across wrap-around") {
  SampleTap tap(64);
  std::vector<float> out(16);
  CHECK_FALSE(tap.readLatest(out.data(), 16));  // not enough yet
  std::vector<float> x(40);
  for (int round = 0; round < 5; ++round) {
    for (int i = 0; i < 40; ++i) x[std::size_t(i)] = float(round * 40 + i);
    tap.write(x.data(), 40);
  }
  REQUIRE(tap.readLatest(out.data(), 16));
  for (int i = 0; i < 16; ++i) CHECK(out[std::size_t(i)] == float(200 - 16 + i));
  CHECK_FALSE(tap.readLatest(out.data(), 65));  // larger than the tap
  // Only samples written after `since` count (the tuner going on).
  const std::uint64_t since = tap.written();
  CHECK_FALSE(tap.readLatest(out.data(), 16, since));
  tap.write(x.data(), 10);
  CHECK_FALSE(tap.readLatest(out.data(), 16, since));
  tap.write(x.data() + 10, 10);
  REQUIRE(tap.readLatest(out.data(), 16, since));
  CHECK(out[15] == x[19]);
}

TEST_CASE("Tuner mode: telemetry carries the note, output is muted meanwhile, allocation-free") {
  Engine e(testConfig());
  e.graph().apply(json::parse(R"({"nodes":[{"id":"in","type":"input"},{"id":"out","type":"output","params":{"dc_block":0}}],
    "edges":[{"from":"in:0","to":"out:0"},{"from":"in:0","to":"out:1"}]})"));
  const auto x = pluck(48000, 110.0 * std::pow(2.0, -12.0 / 1200.0), 1.0);  // A2, 12 cents flat
  std::vector<float> y0(x.size()), y1(x.size());
  auto run = [&](std::size_t from, std::size_t to) {
    for (std::size_t p = from; p + 64 <= to; p += 64) {
      const float* ip[2] = {x.data() + p, nullptr};
      float* op[2] = {y0.data() + p, y1.data() + p};
      e.process(ip, op, 64);
    }
  };
  run(0, 9600);  // 200 ms, tuner off
  CHECK_FALSE(e.telemetryJson(false).contains("tuner"));
  CHECK(peak(y0, 4800, 9600) > 0.05f);

  e.setTuner(true, 0, true);
  rtalloc::reset();
  run(9600, 16800);
  CHECK(rtalloc::count() == 0);
  // The first analysis has nothing to agree with yet; 150 ms later two frames agree.
  CHECK_FALSE(e.telemetryJson(false)["tuner"].contains("note"));
  run(16800, 24000);
  const json t = e.telemetryJson(false)["tuner"];
  INFO(t.dump());
  CHECK(t["note"] == "A");
  CHECK(t["octave"] == 2);
  CHECK(t["cents"].get<double>() == doctest::Approx(-12.0).epsilon(0.1));
  CHECK(peak(y0, 9600 + 4800, 24000) == 0.f);  // muted after the 20 ms mute ramp
  CHECK_FALSE(e.masterMute.load());             // the user's mute is untouched

  e.setTuner(false, 0, true);
  run(24000, 33600);
  CHECK(peak(y0, 24000 + 4800, 33600) > 0.01f);  // audible again
  CHECK_FALSE(e.telemetryJson(false).contains("tuner"));
}

TEST_CASE("Tuner mode at 96 kHz: analysed on a decimated copy, same reading") {
  EngineConfig c = testConfig();
  c.sampleRate = 96000;
  Engine e(c);
  e.graph().apply(json::parse(R"({"nodes":[{"id":"in","type":"input"},{"id":"out","type":"output"}],
    "edges":[{"from":"in:0","to":"out:0"}]})"));
  const auto x = pluck(96000, 82.41 * std::pow(2.0, 7.0 / 1200.0), 0.6);  // low E, 7 cents sharp
  std::vector<float> y0(x.size()), y1(x.size());
  e.setTuner(true, 0, true);
  auto run = [&](std::size_t from, std::size_t to) {
    for (std::size_t p = from; p + 64 <= to; p += 64) {
      const float* ip[2] = {x.data() + p, nullptr};
      float* op[2] = {y0.data() + p, y1.data() + p};
      e.process(ip, op, 64);
    }
  };
  run(0, 19200);
  e.telemetryJson(false);
  run(19200, 38400);
  const json t = e.telemetryJson(false)["tuner"];
  INFO(t.dump());
  CHECK(t["note"] == "E");
  CHECK(t["octave"] == 2);
  CHECK(t["cents"].get<double>() == doctest::Approx(7.0).epsilon(0.15));
}
