#include "helpers.h"
#include "node_factory.h"
#include "nodes/basic_nodes.h"
#include "nodes/fx_nodes.h"
#include "nodes/ir_node.h"
#include "nodes/octave_node.h"

using namespace openamp;
using namespace openamp::test;

TEST_CASE("Gate closes on silence-level noise and opens on playing") {
  GateNode g("g", 1);
  g.setParam("threshold_db", -50.f);
  g.prepare(48000, 64);
  std::vector<float> x(48000, 0.f);
  std::uint32_t r = 5;
  for (std::size_t i = 0; i < x.size(); ++i) {
    r = r * 1664525u + 1013904223u;
    x[i] = 0.0005f * (float(r >> 8) / float(1u << 24) - 0.5f);  // ~ -72 dBFS hum/hiss
  }
  auto pluck = synthGuitarDI(48000, 0.5);
  for (std::size_t i = 0; i < pluck.size(); ++i) x[24000 + i] += pluck[i];
  auto y = runNode(g, {x});
  CHECK(rms(y[0], 12000, 23000) < rms(x, 12000, 23000) * 0.01);  // >40 dB reduction while closed
  CHECK(rms(y[0], 24500, 30000) > rms(x, 24500, 30000) * 0.9);   // transparent while open
}

TEST_CASE("Delay places the echo at the set time, L/R independent without ping-pong") {
  DelayNode d("d");
  d.setParam("time_ms", 10.f);
  d.setParam("spread_ms", 0.f);
  d.setParam("feedback", 0.f);
  d.setParam("mix", 1.f);
  d.prepare(48000, 64);
  std::vector<float> l(4800, 0.f), r(4800, 0.f);
  l[0] = 1.f;
  auto y = runNode(d, {l, r});
  std::size_t argmax = 0;
  for (std::size_t i = 0; i < y[0].size(); ++i)
    if (std::fabs(y[0][i]) > std::fabs(y[0][argmax])) argmax = i;
  CHECK(argmax == 480);
  CHECK(peak(y[1]) == 0.f);  // nothing leaks into the right channel
}

TEST_CASE("Ping-pong delay alternates channels") {
  DelayNode d("d");
  d.setParam("time_ms", 10.f);
  d.setParam("spread_ms", 0.f);
  d.setParam("feedback", 0.5f);
  d.setParam("mix", 1.f);
  d.setParam("tone_hz", 20000.f);
  d.setParam("ping_pong", 1.f);
  d.prepare(48000, 64);
  std::vector<float> l(9600, 0.f), r(9600, 0.f);
  l[0] = 1.f;
  auto y = runNode(d, {l, r});
  CHECK(peak(y[0], 470, 500) > 0.3f);   // first echo left
  CHECK(peak(y[1], 950, 990) > 0.1f);   // second echo right
  CHECK(peak(y[1], 470, 500) < 1e-3f);
}

TEST_CASE("Reverb decays, stays finite and keeps a dry-only right channel silent at mix 0") {
  ReverbNode rv("r");
  rv.setParam("decay_s", 1.0f);
  rv.setParam("mix", 1.f);
  rv.setParam("predelay_ms", 0.f);
  rv.prepare(48000, 64);
  std::vector<float> l(48000 * 3, 0.f), r(48000 * 3, 0.f);
  for (int i = 0; i < 480; ++i) l[i] = synthSine(48000, 0.01, 440, 0.5f)[i];
  auto y = runNode(rv, {l, r});
  CHECK(allFinite(y[0]));
  CHECK(allFinite(y[1]));
  const double early = rms(y[0], 2400, 9600), late = rms(y[0], 48000 * 2, 48000 * 3);
  CHECK(early > 1e-4);
  CHECK(late < early * 0.01);  // > 40 dB down after ~2 s with RT60 = 1 s
  CHECK(rms(y[1], 2400, 9600) > 1e-5);  // stereo spread from a left-only input

  ReverbNode dry("r2");
  dry.setParam("mix", 0.f);
  dry.prepare(48000, 64);
  auto z = runNode(dry, {l, r});
  CHECK(peak(z[1]) == 0.f);
}

TEST_CASE("Output node: safety clip limits overs and counts them before the clipper") {
  OutputNode o("out", 2);
  o.setParam("dc_block", 0.f);
  o.prepare(48000, 64);
  auto loud = synthSine(48000, 0.1, 100, 1.5f);
  std::vector<float> quiet(loud.size(), 0.f);
  auto y = runNode(o, {loud, quiet});
  CHECK(peak(y[0]) <= 1.f);
  CHECK(o.preClip[0].takeClips() > 0);
  CHECK(o.preClip[1].takeClips() == 0);
  CHECK(peak(y[1]) == 0.f);
}

TEST_CASE("EQ at flat settings is transparent") {
  EqNode e("eq", 1);
  e.prepare(48000, 64);
  auto x = synthSine(48000, 0.5, 1000, 0.5f);
  auto y = runNode(e, {x});
  CHECK(rms(y[0], 4800) == doctest::Approx(rms(x, 4800)).epsilon(0.02));
}

TEST_CASE("IR node: crossfaded IR swap, mono and stereo outputs, resampling") {
  IrNode ir("cab", true);
  ir.prepare(48000, 64);
  ir.loadAsset(json{{"path", synthIrFile(100, 44100)}});
  auto info = ir.info();
  CHECK(info["resampled"] == true);
  CHECK(info["file_sample_rate"] == 44100.0);
  auto x = synthGuitarDI(48000, 1.0);
  auto y = runNode(ir, {x});
  CHECK(rms(y[0]) > 0.01);
  CHECK(y[0] == y[1]);  // mono IR duplicated to both outputs
  CHECK_THROWS_AS(ir.loadAsset(json{{"path", "/nonexistent.wav"}}), std::exception);
}

TEST_CASE("Catalog lists built-in node types with parameters") {
  auto cat = nodeCatalog();
  std::set<std::string> types;
  for (auto& t : cat) types.insert(t["type"].get<std::string>());
  for (const char* t : {"gate", "gain", "comp", "octave", "nam", "ir", "eq", "pan", "delay", "reverb", "ambient", "drive", "chorus"}) CHECK(types.count(t));
  CHECK_THROWS(createNode("x", "nope", json::object()));
}

namespace {
// Amplitude of one frequency component (Goertzel, Hann window).
double toneLevel(const std::vector<float>& x, std::size_t from, std::size_t len, double hz, double sr = 48000) {
  const double w = 2.0 * M_PI * hz / sr, c = 2.0 * std::cos(w);
  double s1 = 0, s2 = 0, wsum = 0;
  for (std::size_t i = 0; i < len; ++i) {
    const double win = 0.5 - 0.5 * std::cos(2.0 * M_PI * double(i) / double(len - 1));
    wsum += win;
    const double s0 = double(x[from + i]) * win + c * s1 - s2;
    s2 = s1;
    s1 = s0;
  }
  return 2.0 * std::sqrt(std::max(0.0, s1 * s1 + s2 * s2 - c * s1 * s2)) / wsum;
}
double db(double a) { return 20.0 * std::log10(std::max(a, 1e-12)); }
}  // namespace

TEST_CASE("Drive: level-compensated, more harmonics with more drive, voicings differ") {
  auto x = synthSine(48000, 1.0, 220, 0.25f);  // -12 dBFS, a typical DI peak
  auto run = [&](float drive, int voicing) {
    DriveNode d("od");
    d.setParam("drive", drive);
    d.setParam("voicing", float(voicing));
    d.setParam("tone", 1.f);
    d.prepare(48000, 64);
    return runNode(d, {x})[0];
  };
  for (int v = 0; v < 3; ++v) {
    auto lo = run(0.f, v), hi = run(1.f, v);
    CAPTURE(v);
    CHECK(allFinite(lo));
    CHECK(allFinite(hi));
    // Third-harmonic distortion grows with drive.
    const double h3lo = toneLevel(lo, 9600, 32768, 660) / toneLevel(lo, 9600, 32768, 220);
    const double h3hi = toneLevel(hi, 9600, 32768, 660) / toneLevel(hi, 9600, 32768, 220);
    CHECK(h3hi > h3lo * 3.0);
  }
  // Crunch is asymmetric: it makes even harmonics; the symmetric voicings barely do.
  auto crunch = run(0.8f, 2), transparent = run(0.8f, 0);
  const double h2c = toneLevel(crunch, 9600, 32768, 440) / toneLevel(crunch, 9600, 32768, 220);
  const double h2t = toneLevel(transparent, 9600, 32768, 440) / toneLevel(transparent, 9600, 32768, 220);
  CHECK(h2c > h2t * 10.0);
}

TEST_CASE("Drive: switching it on or turning up Drive barely changes the level of a guitar") {
  auto x = synthGuitarDI(48000, 2.0);
  for (int v = 0; v < 3; ++v)
    for (float dr : {0.f, 0.5f, 1.f}) {
      DriveNode d("od");
      d.setParam("drive", dr);
      d.setParam("voicing", float(v));
      d.prepare(48000, 64);
      auto y = runNode(d, {x})[0];
      CAPTURE(v);
      CAPTURE(dr);
      const double change = db(rms(y, 4800)) - db(rms(x, 4800));
      CHECK(change > -3.0);
      CHECK(change < 4.0);
    }
}

TEST_CASE("Drive: mid boost voicing cuts lows relative to transparent") {
  std::vector<float> x(48000);
  for (std::size_t i = 0; i < x.size(); ++i)
    x[i] = 0.02f * float(std::sin(2.0 * M_PI * 100.0 * double(i) / 48000.0) + std::sin(2.0 * M_PI * 750.0 * double(i) / 48000.0));
  auto run = [&](int voicing) {
    DriveNode d("od");
    d.setParam("drive", 0.f);
    d.setParam("voicing", float(voicing));
    d.prepare(48000, 64);
    return runNode(d, {x})[0];
  };
  auto t = run(0), m = run(1);
  const double tiltT = toneLevel(t, 9600, 32768, 750) / toneLevel(t, 9600, 32768, 100);
  const double tiltM = toneLevel(m, 9600, 32768, 750) / toneLevel(m, 9600, 32768, 100);
  CHECK(db(tiltM) - db(tiltT) > 6.0);
}

TEST_CASE("Drive: anti-aliased clipping keeps aliases well below the signal") {
  // A 7 kHz tone driven hard: true harmonics are at 14, 21 kHz; anything at
  // 1 kHz or 6 kHz is aliasing (49 kHz -> 1 kHz, 42 kHz -> 6 kHz).
  auto x = synthSine(48000, 1.0, 7000, 0.25f);
  DriveNode d("od");
  d.setParam("drive", 1.f);
  d.setParam("voicing", 2.f);
  d.setParam("tone", 1.f);
  d.prepare(48000, 64);
  auto y = runNode(d, {x})[0];
  const double fund = toneLevel(y, 9600, 32768, 7000);
  const double alias = std::max(toneLevel(y, 9600, 32768, 1000), toneLevel(y, 9600, 32768, 6000));
  MESSAGE("drive alias level: " << db(alias / fund) << " dB re fundamental");
  CHECK(db(alias / fund) < -36.0);  // measured: about -40 dB
}

TEST_CASE("Chorus: mix 0 is transparent; a mono input becomes stereo") {
  auto x = synthGuitarDI(48000, 1.0);
  {
    ChorusNode c("ch");
    c.setParam("mix", 0.f);
    c.prepare(48000, 64);
    auto y = runNode(c, {x, x});
    for (std::size_t i = 0; i < x.size(); i += 97) REQUIRE(y[0][i] == doctest::Approx(x[i]).epsilon(1e-6));
  }
  ChorusNode c("ch");
  c.setParam("mix", 0.5f);
  c.setParam("depth", 0.6f);
  c.setParam("width", 1.f);
  c.prepare(48000, 64);
  auto y = runNode(c, {x, x});
  CHECK(allFinite(y[0]));
  CHECK(allFinite(y[1]));
  double diff = 0, sum = 0;
  for (std::size_t i = 4800; i < x.size(); ++i) {
    diff += std::pow(double(y[0][i] - y[1][i]), 2);
    sum += std::pow(double(y[0][i] + y[1][i]), 2);
  }
  CHECK(diff / sum > 0.01);  // L and R differ: stereo width from a mono source
  CHECK(std::fabs(db(rms(y[0], 4800)) - db(rms(x, 4800))) < 3.0);
}

TEST_CASE("Delay sync: dotted eighth at 100 BPM puts the echo at 450 ms") {
  DelayNode d("d");
  d.setParam("sync", 2.f);  // dotted 1/8
  d.setParam("bpm", 100.f);
  d.setParam("spread_ms", 0.f);
  d.setParam("feedback", 0.f);
  d.setParam("mix", 1.f);
  d.prepare(48000, 64);
  std::vector<float> l(48000, 0.f);
  l[0] = 1.f;
  auto y = runNode(d, {l, l});
  std::size_t argmax = 0;
  for (std::size_t i = 0; i < y[0].size(); ++i)
    if (std::fabs(y[0][i]) > std::fabs(y[0][argmax])) argmax = i;
  CHECK(argmax == 21600);  // 0.75 * 600 ms
}

namespace {
double dbOf(double v) { return 20.0 * std::log10(std::max(v, 1e-12)); }
std::vector<float> runComp(std::vector<std::pair<const char*, float>> params, const std::vector<float>& x,
                           CompNode* keep = nullptr) {
  CompNode own("comp");
  CompNode& c = keep ? *keep : own;
  for (auto [id, v] : params) c.setParam(id, v);
  c.prepare(48000, 64);
  return runNode(c, {x})[0];
}
}  // namespace

TEST_CASE("Comp: unity below the threshold; the ratio sets the curve above it") {
  const float atThresh = std::pow(10.f, CompNode::kThresholdDb / 20.f);
  // 20 dB below the threshold: untouched (within the knee's reach of nothing).
  auto quiet = synthSine(48000, 1.0, 220, atThresh * 0.1f);
  auto y = runComp({{"input_db", 0.f}}, quiet);
  CHECK(std::fabs(dbOf(peak(y, 24000)) - dbOf(atThresh * 0.1)) < 0.2);
  // Driven 20 dB over: 4:1 takes ~15 dB off, 20:1 ~19 dB.
  auto x = synthSine(48000, 1.0, 220, atThresh);
  const double in = dbOf(atThresh) + 20.0;
  auto r4 = runComp({{"input_db", 20.f}, {"ratio", 0.f}}, x);
  auto r20 = runComp({{"input_db", 20.f}, {"ratio", 3.f}}, x);
  CHECK(dbOf(peak(r4, 24000)) - in == doctest::Approx(-15.0).epsilon(0.1));
  CHECK(dbOf(peak(r20, 24000)) - in == doctest::Approx(-19.0).epsilon(0.1));
  // All-buttons: past limiting, so pushing harder comes out (slightly) quieter.
  auto all20 = runComp({{"input_db", 20.f}, {"ratio", 4.f}}, x);
  auto all30 = runComp({{"input_db", 30.f}, {"ratio", 4.f}}, x);
  CHECK(peak(all30, 24000) < peak(all20, 24000));
  CHECK(allFinite(all30));
}

TEST_CASE("Comp: attack lets the pick through when slow, clamps it when fast") {
  const float atThresh = std::pow(10.f, CompNode::kThresholdDb / 20.f);
  std::vector<float> x(48000, 0.f);
  for (std::size_t i = 4800; i < x.size(); ++i) x[i] = atThresh * float(std::sin(2.0 * M_PI * 440.0 * double(i) / 48000.0));
  auto fast = runComp({{"input_db", 20.f}, {"attack_ms", 0.02f}}, x);
  auto slow = runComp({{"input_db", 20.f}, {"attack_ms", 20.f}}, x);
  const std::size_t from = 4800, to = 4800 + 96;  // first 2 ms of the note
  CHECK(peak(slow, from, to) > 2.f * peak(fast, from, to));
  // Settled, both compress hard (the slow one rides each cycle's peak a
  // little less, as a slow attack does).
  const double in = dbOf(atThresh) + 20.0;
  CHECK(dbOf(peak(fast, 36000)) - in < -13.0);
  CHECK(dbOf(peak(slow, 36000)) - in < -12.0);
}

TEST_CASE("Comp: release lengthens after sustained compression (program dependent)") {
  const float atThresh = std::pow(10.f, CompNode::kThresholdDb / 20.f);
  // A loud burst, then a quiet probe tone; measure how compressed the probe is
  // 300 ms after the burst.
  auto after = [&](double burstS) {
    std::vector<float> x(std::size_t(48000 * (burstS + 1.0)), 0.f);
    const std::size_t end = std::size_t(48000 * burstS);
    for (std::size_t i = 0; i < x.size(); ++i) {
      const double ph = 2.0 * M_PI * 330.0 * double(i) / 48000.0;
      x[i] = float(std::sin(ph)) * (i < end ? atThresh : atThresh * 0.05f);
    }
    auto y = runComp({{"input_db", 20.f}, {"release_ms", 100.f}}, x);
    const std::size_t at = end + 14400;
    return dbOf(rms(y, at, at + 2400)) - dbOf(rms(x, at, at + 2400));
  };
  const double afterShort = after(0.03), afterLong = after(1.0);
  CHECK(afterLong < afterShort - 3.0);
}

TEST_CASE("Comp: Mix 0 is the dry signal; gain reduction is metered; no allocations") {
  auto x = synthGuitarDI(48000, 1.0);
  CompNode c("comp");
  auto dry = runComp({{"mix", 0.f}, {"input_db", 30.f}}, x, &c);
  float err = 0;
  for (std::size_t i = 0; i < x.size(); ++i) err = std::max(err, std::fabs(dry[i] - x[i]));
  CHECK(err < 1e-6f);
  CHECK(c.takeGainReductionDb() > 10.f);  // still metered while blended out
  CHECK(c.takeGainReductionDb() == 0.f);  // taken
  CompNode d("comp");
  d.prepare(48000, 64);
  rtalloc::reset();
  auto y = runNode(d, {x})[0];
  CHECK(rtalloc::count() == 0);
  CHECK(allFinite(y));
  CHECK(rms(y) > 1e-3);
}

namespace {
std::vector<float> runOctave(std::vector<std::pair<const char*, float>> params, const std::vector<float>& x) {
  OctaveNode o("oct");
  // Isolate one voice unless the test says otherwise.
  for (const char* id : {"sub2", "sub1", "dry", "up1", "up2"}) o.setParam(id, 0.f);
  for (auto [id, v] : params) o.setParam(id, v);
  o.prepare(48000, 64);
  return runNode(o, {x})[0];
}
std::vector<float> chord(std::initializer_list<double> hz, float amp, double seconds = 1.5) {
  std::vector<float> x(std::size_t(48000 * seconds), 0.f);
  for (double f : hz)
    for (std::size_t i = 0; i < x.size(); ++i) x[i] += amp * float(std::sin(2.0 * M_PI * f * double(i) / 48000.0));
  return x;
}
}  // namespace

TEST_CASE("Octave: each voice puts a note where it belongs, at the note's level") {
  for (double f : {82.41, 110.0, 196.0, 329.6, 659.3, 1318.5}) {
    auto x = chord({f}, 0.2f);
    const double in = toneLevel(x, 24000, 16384, f);
    for (auto [voice, ratio] : std::initializer_list<std::pair<const char*, double>>{
             {"sub2", 0.25}, {"sub1", 0.5}, {"up1", 2.0}, {"up2", 4.0}}) {
      if (f * ratio < 30.0) continue;
      auto y = runOctave({{voice, 1.f}}, x);
      CAPTURE(f);
      CAPTURE(voice);
      const double want = toneLevel(y, 24000, 16384, f * ratio);
      const double orig = toneLevel(y, 24000, 16384, f);
      CHECK(allFinite(y));
      CHECK(std::fabs(dbOf(want / in)) < 4.0);      // about the played level
      CHECK(dbOf(orig / want) < -20.0);              // and the played pitch is gone
    }
  }
}

TEST_CASE("Octave: chords stay chords (each note gets its own octave)") {
  // G3 + B3 + D4: the sub voice should hold all three an octave down, evenly.
  const std::initializer_list<double> notes = {196.0, 246.9, 293.7};
  auto x = chord(notes, 0.1f, 2.0);
  auto y = runOctave({{"sub1", 1.f}}, x);
  std::vector<double> lv;
  for (double f : notes) lv.push_back(dbOf(toneLevel(y, 24000, 32768, f / 2) / toneLevel(x, 24000, 32768, f)));
  for (double l : lv) {
    CAPTURE(l);
    CHECK(std::fabs(l) < 5.0);
  }
  auto up = runOctave({{"up1", 1.f}}, x);
  for (double f : notes) {
    CAPTURE(f);
    CHECK(std::fabs(dbOf(toneLevel(up, 24000, 32768, f * 2) / toneLevel(x, 24000, 32768, f))) < 5.0);
  }
}

TEST_CASE("Octave: dry alone is the input; Attack swells the octaves in; no allocations") {
  auto x = synthGuitarDI(48000, 1.0);
  auto dry = runOctave({{"dry", 1.f}}, x);
  float err = 0;
  for (std::size_t i = 0; i < x.size(); ++i) err = std::max(err, std::fabs(dry[i] - x[i]));
  CHECK(err < 1e-6f);

  std::vector<float> note(48000, 0.f);
  for (std::size_t i = 4800; i < note.size(); ++i) note[i] = 0.2f * float(std::sin(2.0 * M_PI * 220.0 * double(i) / 48000.0));
  auto fast = runOctave({{"sub1", 1.f}}, note), slow = runOctave({{"sub1", 1.f}, {"attack_ms", 500.f}}, note);
  const std::size_t early = 4800 + 2400;  // 50 ms into the note
  CHECK(rms(slow, early, early + 960) < 0.3 * rms(fast, early, early + 960));
  CHECK(rms(slow, 40000, 48000) > 0.8 * rms(fast, 40000, 48000));

  OctaveNode o("oct");
  o.setParam("sub2", 0.5f);
  o.setParam("up2", 0.5f);
  o.setParam("detune", 0.7f);
  o.setParam("filter_hz", 3000.f);
  o.setParam("attack_ms", 300.f);
  o.prepare(48000, 64);
  CHECK(o.bandsForTest() > 40);
  rtalloc::reset();
  auto y = runNode(o, {synthGuitarDI(48000, 2.0)})[0];
  CHECK(rtalloc::count() == 0);
  CHECK(allFinite(y));
  CHECK(peak(y) < 2.f);
}

TEST_CASE("Octave: bends and vibrato glide through the bands without clicks") {
  // A whole-step bend (220 -> 247 Hz over 300 ms) with vibrato on top: the note
  // crosses several bands, so peaks move; the octaves must stay continuous.
  std::vector<float> x(48000 * 2);
  double ph = 0;
  for (std::size_t i = 0; i < x.size(); ++i) {
    const double t = double(i) / 48000.0;
    const double bend = std::clamp((t - 0.5) / 0.3, 0.0, 1.0);
    const double f = 220.0 * std::pow(2.0, (2.0 * bend + 0.3 * std::sin(2.0 * M_PI * 5.0 * t)) / 12.0);
    ph += 2.0 * M_PI * f / 48000.0;
    x[i] = 0.2f * float(std::sin(ph));
  }
  for (std::string voice : {"sub1", "up1", "sub2"}) {
    CAPTURE(voice);
    auto y = runOctave({{voice.c_str(), 1.f}}, x);
    CHECK(allFinite(y));
    // A phase jump or level step as a partial hands over to the next band
    // would stand out against the steady note's largest step.
    const float steady = maxStep(y, 4800, 24000);
    CHECK(maxStep(y, 24000, 72000) < steady * 1.6f + 1e-3f);
    CHECK(rms(y, 48000, 96000) > 0.5 * rms(x, 48000, 96000));
  }
}

namespace {
struct Onset {
  double audibleMs, fullMs, lowestDb;
};
// How soon a voice is audible (-10 dB) and full (-3 dB) after a note starts
// (Dry off), and the lowest it dips after that (a crossfade gone wrong).
// Times are to the centre of a one-period window of the octave.
Onset onsetOf(const std::string& voice, double f, int fastMode) {
  std::vector<float> e(48000, 0.f);
  for (std::size_t i = 4800; i < e.size(); ++i) e[i] = 0.2f * float(std::sin(2.0 * M_PI * f * double(i - 4800) / 48000.0));
  OctaveNode o("oct");
  for (const char* id : {"sub2", "sub1", "dry", "up1", "up2"}) o.setParam(id, 0.f);
  o.setParam(voice, 1.f);
  o.setFastPathForTest(fastMode);
  o.prepare(48000, 64);
  auto y = runNode(o, {e})[0];
  const double outHz = voice == "sub1" ? f / 2 : voice == "sub2" ? f / 4 : voice == "up1" ? f * 2 : f * 4;
  const std::size_t win = std::size_t(48000 / outHz) + 1;
  const double fin = rms(y, 30000, 48000);
  auto reach = [&](double frac) {
    std::size_t at = 4800;
    while (at + win < 48000 && rms(y, at, at + win) < fin * frac) at += 24;
    return (double(at + win / 2) - 4800.0) / 48.0;
  };
  const double full = reach(0.707);
  double lowest = 1e9;
  for (std::size_t at = std::size_t(4800 + full * 48 - win / 2); at + win < 30000; at += 24)
    lowest = std::min(lowest, rms(y, at, at + win) / fin);
  return {reach(0.316), full, dbOf(lowest)};
}
}  // namespace

TEST_CASE("Octave: the fast path makes the octaves speak sooner, without dips, and leaves chords alone") {
  for (std::string voice : {"sub1", "up1"})
    for (double f : {196.0, 329.6, 659.3}) {
      CAPTURE(voice);
      CAPTURE(f);
      const Onset fast = onsetOf(voice, f, 1), slow = onsetOf(voice, f, 0);
      CHECK(fast.fullMs <= 10.0);
      CHECK(fast.fullMs < slow.fullMs - 5.0);
      CHECK(fast.lowestDb > -4.0);
    }
  // A held chord never brings the fast bank in: the same as the accurate bank alone.
  const std::initializer_list<double> notes = {196.0, 246.9, 293.7};
  auto x = chord(notes, 0.1f, 2.0);
  std::vector<std::vector<float>> ys;
  for (int mode : {0, 1}) {
    OctaveNode o("oct");
    for (const char* id : {"sub2", "dry", "up1", "up2"}) o.setParam(id, 0.f);
    o.setParam("sub1", 1.f);
    o.setFastPathForTest(mode);
    o.prepare(48000, 64);
    ys.push_back(runNode(o, {x})[0]);
  }
  for (double f : notes) {
    CAPTURE(f);
    CHECK(std::fabs(dbOf(toneLevel(ys[1], 24000, 32768, f / 2) / toneLevel(ys[0], 24000, 32768, f / 2))) < 0.5);
  }
}

// Onset timing report (run with OCT_MEASURE=1; OCT_FASTMODE=0 for the
// accurate bank alone).
TEST_CASE("Octave onset timing (report)" * doctest::skip(std::getenv("OCT_MEASURE") == nullptr)) {
  const int mode = std::getenv("OCT_FASTMODE") ? std::atoi(std::getenv("OCT_FASTMODE")) : 1;
  for (std::string voice : {"sub1", "up1", "sub2", "up2"})
    for (double f : {82.41, 110.0, 196.0, 329.6, 659.3}) {
      if (voice == "sub2" && f < 150) continue;  // a 20-27 Hz sub needs a longer window than this
      const Onset o = onsetOf(voice, f, mode);
      MESSAGE(voice << " " << f << " Hz: audible " << o.audibleMs << " ms, full " << o.fullMs << " ms, lowest after "
                    << o.lowestDb << " dB");
    }
}
