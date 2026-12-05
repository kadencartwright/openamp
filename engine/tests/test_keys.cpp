#include <cmath>

#include "helpers.h"
#include "instrument.h"
#include "nodes/pad_node.h"

using namespace openamp;
using namespace openamp::test;

namespace {
constexpr double kSr = 48000.0;

MidiEvent noteOn(int key, int vel = 100, std::uint32_t frame = 0, int ch = 0) {
  return MidiEvent{frame, 3, {std::uint8_t(0x90 | ch), std::uint8_t(key), std::uint8_t(vel)}};
}
MidiEvent noteOff(int key, std::uint32_t frame = 0, int ch = 0) {
  return MidiEvent{frame, 3, {std::uint8_t(0x80 | ch), std::uint8_t(key), 0}};
}
MidiEvent cc(int num, int val, std::uint32_t frame = 0, int ch = 0) {
  return MidiEvent{frame, 3, {std::uint8_t(0xB0 | ch), std::uint8_t(num), std::uint8_t(val)}};
}

// Power of one frequency in a stretch (Goertzel), normalised to a full-scale sine = 0.5.
double tone(const std::vector<float>& v, double hz, std::size_t from, std::size_t to) {
  const double w = 2.0 * M_PI * hz / kSr, c = 2.0 * std::cos(w);
  double s1 = 0, s2 = 0;
  for (std::size_t i = from; i < to; ++i) {
    const double s0 = v[i] + c * s1 - s2;
    s2 = s1;
    s1 = s0;
  }
  const double n = double(to - from);
  return (s1 * s1 + s2 * s2 - c * s1 * s2) / (n * n) * 2.0;
}
double db(double p) { return 10.0 * std::log10(std::max(p, 1e-20)); }

// Plays a pad: events at absolute sample positions; returns left and right.
struct Played {
  std::vector<float> l, r;
};
Played play(PadNode& p, std::vector<std::pair<std::size_t, MidiEvent>> events, double seconds) {
  const std::size_t len = std::size_t(kSr * seconds);
  Played out{std::vector<float>(len, 0.f), std::vector<float>(len, 0.f)};
  std::size_t e = 0;
  for (std::size_t pos = 0; pos + 64 <= len; pos += 64) {
    std::vector<MidiEvent> block;
    while (e < events.size() && events[e].first < pos + 64) {
      MidiEvent m = events[e].second;
      m.frame = std::uint32_t(events[e].first - pos);
      block.push_back(m);
      ++e;
    }
    float* o[2] = {out.l.data() + pos, out.r.data() + pos};
    p.midi(block.data(), int(block.size()));
    RtScope rt;
    p.process(nullptr, o, 64);
  }
  return out;
}

// A plain pad for measuring pitch: one saw, no layers, dark, instant.
void plain(PadNode& p) {
  for (auto [id, v] : std::initializer_list<std::pair<const char*, float>>{
           {"detune", 0.f}, {"sub", 0.f}, {"air", 0.f}, {"movement", 0.f}, {"width", 0.f},
           {"brightness_hz", 700.f}, {"attack_s", 0.005f}, {"release_s", 0.1f}, {"level_db", 0.f}})
    p.setParam(id, v);
}
}  // namespace

TEST_CASE("MIDI zone: channel, key range and transpose; note-offs follow their note") {
  struct Probe : Node {
    Probe() : Node("p", "probe", 0, 1, [] {
                std::vector<ParamDesc> ps;
                MidiZone::addParams(ps);
                return ps;
              }()) {}
    void process(const float* const*, float* const*, int) noexcept override {}
  } n;
  MidiZone z(0);
  MidiEvent out[64];
  n.setParam("midi_channel", 2.f);  // channel 2 only
  n.setParam("key_low", 48.f);
  n.setParam("key_high", 72.f);
  n.setParam("transpose", 12.f);
  const MidiEvent in[] = {noteOn(60, 100, 0, 1), noteOn(60, 100, 1, 0) /* channel 1 */, noteOn(40, 100, 2, 1) /* below */,
                          MidiEvent{3, 2, {0xC1, 5, 0}} /* program change */, cc(64, 127, 4, 1)};
  int k = z.filter(n, in, 5, out, 64);
  REQUIRE(k == 2);
  CHECK(out[0].data[1] == 72);  // 60 + 12
  CHECK(out[1].data[1] == 64);  // sustain passes
  // Transpose changes while the note is down: its note-off still ends key 72.
  n.setParam("transpose", 0.f);
  const MidiEvent off[] = {noteOff(60, 0, 1), noteOff(40, 0, 1) /* never started */};
  k = z.filter(n, off, 2, out, 64);
  REQUIRE(k == 1);
  CHECK(out[0].data[0] == 0x81);
  CHECK(out[0].data[1] == 72);
  // releaseAll ends what is still held, then sustain off / all notes off everywhere.
  const MidiEvent on2[] = {noteOn(50, 90, 0, 1)};
  z.filter(n, on2, 1, out, 64);
  k = z.releaseAll(out, 64);
  CHECK(k == 1 + 32);
  int ended = -1;
  for (int i = 0; i < k; ++i)
    if ((out[i].data[0] & 0xF0) == 0x80) ended = out[i].data[1];
  CHECK(ended == 50);
}

TEST_CASE("Pad: plays the note it is given, chords included; Transpose moves it") {
  PadNode p("pad");
  plain(p);
  p.prepare(kSr, 64);
  auto y = play(p, {{0, noteOn(57)}}, 0.5);  // A3, 220 Hz
  const double at = db(tone(y.l, 220.0, 4800, 24000));
  CHECK(at > -30.0);
  CHECK(at - db(tone(y.l, 233.1, 4800, 24000)) > 25.0);  // a semitone up: nothing

  PadNode c("pad");
  plain(c);
  c.prepare(kSr, 64);
  auto ch = play(c, {{0, noteOn(57)}, {0, noteOn(61)}, {0, noteOn(64)}, {0, noteOn(69)}}, 0.6);
  for (double hz : {220.0, 277.18, 329.63, 440.0}) CHECK(db(tone(ch.l, hz, 9600, 28800)) > at - 8.0);

  PadNode t("pad");
  plain(t);
  t.setParam("transpose", 12.f);
  t.prepare(kSr, 64);
  auto up = play(t, {{0, noteOn(57)}}, 0.5);
  CHECK(db(tone(up.l, 440.0, 4800, 24000)) - db(tone(up.l, 220.0, 4800, 24000)) > 25.0);
}

TEST_CASE("Pad: Swell fades in, Release rings out, the sustain pedal holds; expression scales it") {
  PadNode p("pad");
  plain(p);
  p.setParam("attack_s", 1.f);
  p.setParam("release_s", 0.5f);
  p.prepare(kSr, 64);
  // Note on at 0; off at 2 s; done by 3.5 s.
  auto y = play(p, {{0, noteOn(57)}, {96000, noteOff(57)}}, 3.5);
  const double early = rms(y.l, 0, 4800), full = rms(y.l, 72000, 96000);
  CHECK(early < 0.05 * full);                                 // the first 100 ms: barely there
  const double tail = rms(y.l, 96000 + 4800, 96000 + 9600);    // 100-200 ms after: -12 to -24 dB
  CHECK(tail > 0.06 * full);
  CHECK(tail < 0.3 * full);
  CHECK(rms(y.l, 96000 + 60000, 168000) < 1e-3 * full);       // gone after Release
  CHECK(p.activeVoices() == 0);

  PadNode s("pad");
  plain(s);
  s.setParam("release_s", 0.2f);
  s.prepare(kSr, 64);
  // Pedal down, play, let go of the key at 0.5 s: holds until the pedal comes up at 1.5 s.
  auto h = play(s, {{0, cc(64, 127)}, {0, noteOn(57)}, {24000, noteOff(57)}, {72000, cc(64, 0)}}, 2.5);
  const double held = rms(h.l, 12000, 24000);
  CHECK(rms(h.l, 60000, 72000) > 0.8 * held);
  CHECK(rms(h.l, 72000 + 48000, 120000) < 1e-3 * held);

  PadNode x("pad");
  plain(x);
  x.prepare(kSr, 64);
  auto ex = play(x, {{0, noteOn(57)}, {24000, cc(11, 64)}}, 1.0);
  const double ratio = rms(ex.l, 36000, 48000) / rms(ex.l, 12000, 24000);
  CHECK(ratio == doctest::Approx(std::pow(64.0 / 127.0, 2.0)).epsilon(0.05));  // expression^2
}

TEST_CASE("Pad: wide and layered by default; 20 notes on 16 voices without clicks; no allocations") {
  PadNode p("pad");
  p.setParam("attack_s", 0.005f);
  p.prepare(kSr, 64);
  std::vector<std::pair<std::size_t, MidiEvent>> ev;
  for (int k = 0; k < 20; ++k) ev.push_back({std::size_t(k) * 2400, noteOn(48 + k)});
  rtalloc::reset();
  auto y = play(p, ev, 1.5);
  CHECK(rtalloc::count() == 0);
  CHECK(allFinite(y.l));
  CHECK(allFinite(y.r));
  CHECK(p.activeVoices() == PadNode::kVoices);
  CHECK(peak(y.l) < 1.f);
  // Stereo: the two sides differ (spread saws), but carry the same level.
  double diff = 0;
  for (std::size_t i = 24000; i < 48000; ++i) diff += std::fabs(double(y.l[i]) - y.r[i]);
  CHECK(diff / 24000.0 > 0.01 * rms(y.l, 24000, 48000));
  CHECK(rms(y.r, 24000, 48000) == doctest::Approx(rms(y.l, 24000, 48000)).epsilon(0.25));
  // Stealing voices doesn't click: no step much bigger than the steady signal's.
  CHECK(maxStep(y.l, 4800, 72000) < 4.f * maxStep(y.l, 60000, 72000) + 1e-3f);
}

TEST_CASE("Engine: MIDI reaches instruments sample-accurately across sub-blocks; bypass releases notes") {
  Engine e(testConfig(64));
  const char* g = R"({"nodes":[{"id":"in","type":"input"},
      {"id":"pad","type":"pad","params":{"attack_s":0.005,"release_s":0.05,"detune":0,"sub":0,"air":0,"width":0}},
      {"id":"out","type":"output","params":{"dc_block":0}}],
    "edges":[{"from":"pad:0","to":"out:0"},{"from":"pad:1","to":"out:1"}]})";
  e.graph().apply(json::parse(g));
  std::vector<float> l(256), r(256);
  float* op[2] = {l.data(), r.data()};
  const float* ip[2] = {nullptr, nullptr};
  for (int b = 0; b < 20; ++b) e.process(ip, op, 256);  // past the startup fade
  // A note at frame 200 of a 256-frame period (internal blocks of 64): sound
  // starts exactly there.
  e.addMidi(noteOn(60, 100, 200));
  e.process(ip, op, 256);
  CHECK(peak(l, 0, 200) == 0.f);
  CHECK(peak(l, 200, 256) > 0.f);
  std::vector<float> all;
  for (int b = 0; b < 40; ++b) {
    e.process(ip, op, 256);
    all.insert(all.end(), l.begin(), l.end());
  }
  CHECK(rms(all, 4096, 10240) > 1e-3);
  // Switch it off while the key is still down: the note rings out over its
  // release (no cut), then nothing; back on, nothing hangs.
  e.graph().node("pad")->bypass.store(true);
  std::vector<float> tail;
  for (int b = 0; b < 40; ++b) {
    e.process(ip, op, 256);
    tail.insert(tail.end(), l.begin(), l.end());
  }
  CHECK(rms(tail, 0, 256) > 0.3 * rms(all, 4096, 10240));  // still sounding as it starts to release
  CHECK(maxStep(tail, 0, 512) < 2.f * maxStep(all, 4096, 10240));  // no cut
  CHECK(peak(tail, 4800, tail.size()) < 1e-4f);              // rung out (50 ms release)
  e.graph().node("pad")->bypass.store(false);
  std::vector<float> after;
  for (int b = 0; b < 40; ++b) {
    e.process(ip, op, 256);
    after.insert(after.end(), l.begin(), l.end());
  }
  CHECK(peak(after, 2048, after.size()) == 0.f);
}
