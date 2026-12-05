#include "helpers.h"
#include "node_factory.h"

#include <fstream>
#include <map>

using namespace openamp;
using namespace openamp::test;

#ifdef OPENAMP_WITH_LV2
TEST_CASE("LV2: discovery and hosting a real plugin (swh amp)") {
  const char* uri = "http://plugin.org.uk/swh-plugins/amp";
  auto list = lv2ListPlugins();
  bool found = false;
  for (auto& p : list)
    if (p["uri"] == uri) {
      found = true;
      CHECK(p["supported"] == true);
    }
  if (!found) {
    MESSAGE("swh amp LV2 plugin not on LV2_PATH; skipping hosting test");
    return;
  }
  Engine e(testConfig());
  e.graph().apply(json::parse(std::string(R"({"nodes":[{"id":"in","type":"input"},
    {"id":"p","type":"lv2","config":{"uri":")") + uri + R"("},"params":{"gain":-6}},
    {"id":"out","type":"output","params":{"dc_block":0}}],
    "edges":[{"from":"in:0","to":"p:0"},{"from":"p:0","to":"out:0"}]})"));
  auto n = e.graph().node("p");
  REQUIRE(n);
  CHECK(n->numInputs() == 1);
  auto in = mono(synthSine(48000, 0.5, 440, 0.5f));
  rtalloc::reset();
  auto out = renderOffline(e, in, 64, 0.0, nullptr);
  CHECK(rtalloc::count() == 0);
  CHECK(peak(out.data[0], 4800) == doctest::Approx(0.5f * 0.501f).epsilon(0.02));
}
#endif

#ifdef OPENAMP_WITH_LV2
namespace {
bool lv2Has(const char* uri) {
  for (auto& p : lv2ListPlugins())
    if (p["uri"] == uri) return true;
  return false;
}
MidiEvent lvNote(int type, int key, int vel, std::uint32_t frame = 0) {
  return MidiEvent{frame, 3, {std::uint8_t(type), std::uint8_t(key), std::uint8_t(vel)}};
}
// Plays an instrument node: note on at 0, off at `offAt` seconds; returns the left channel.
std::vector<float> playLv2(Node& n, int key, double seconds, double offAt, long* allocs = nullptr) {
  const std::size_t len = std::size_t(48000 * seconds), off = std::size_t(48000 * offAt);
  std::vector<float> l(len), r(len);
  if (allocs) rtalloc::reset();
  for (std::size_t pos = 0; pos + 64 <= len; pos += 64) {
    std::vector<MidiEvent> ev;
    if (pos == 0) ev.push_back(lvNote(0x90, key, 100));
    if (off >= pos && off < pos + 64) ev.push_back(lvNote(0x80, key, 0, std::uint32_t(off - pos)));
    float* o[2] = {l.data() + pos, r.data() + pos};
    {
      RtScope rt;
      n.midi(ev.data(), int(ev.size()));
      n.process(nullptr, o, 64);
    }
  }
  if (allocs) *allocs = long(rtalloc::count());
  return l;
}
double toneDb(const std::vector<float>& v, double hz, std::size_t from, std::size_t to) {
  const double w = 2.0 * M_PI * hz / 48000.0, c = 2.0 * std::cos(w);
  double s1 = 0, s2 = 0;
  for (std::size_t i = from; i < to; ++i) {
    const double s0 = v[i] + c * s1 - s2;
    s2 = s1;
    s1 = s0;
  }
  const double n = double(to - from);
  return 10.0 * std::log10(std::max((s1 * s1 + s2 * s2 - c * s1 * s2) / (n * n) * 2.0, 1e-20));
}
}  // namespace

TEST_CASE("LV2 instruments: MIDI plays them (mda EPiano), presets load, zones apply, no allocations") {
  const char* uri = "http://drobilla.net/plugins/mda/EPiano";
  if (!lv2Has(uri)) {
    MESSAGE("mda EPiano not on LV2_PATH; skipping");
    return;
  }
  auto n = createNode("ep", "lv2", json{{"uri", uri}, {"preset", "Mellow"}});
  CHECK(n->acceptsMidi());
  const int pi = n->paramIndex("lv2_preset");
  REQUIRE(pi >= 0);
  const auto& choices = n->params()[std::size_t(pi)].choices;
  CHECK(std::find(choices.begin(), choices.end(), "Bright") != choices.end());
  CHECK(choices[std::size_t(n->param(pi))] == "Mellow");
  const float mellowTreble = n->param(n->paramIndex("treble_boost"));
  n->setParam("lv2_preset", float(std::find(choices.begin(), choices.end(), "Bright") - choices.begin()));
  CHECK(n->param(n->paramIndex("treble_boost")) != mellowTreble);  // the preset's values came in
  n->prepare(48000, 64);
  long allocs = -1;
  auto y = playLv2(*n, 60, 1.0, 0.6, &allocs);
  CHECK(allocs == 0);
  CHECK(allFinite(y));
  CHECK(toneDb(y, 261.63, 2400, 24000) > -40.0);
  CHECK(toneDb(y, 261.63, 2400, 24000) - toneDb(y, 277.18, 2400, 24000) > 15.0);
  // Transpose an octave down through the zone.
  auto t = createNode("ep2", "lv2", json{{"uri", uri}});
  t->setParam("transpose", -12.f);
  t->prepare(48000, 64);
  auto lo = playLv2(*t, 72, 1.0, 0.6);
  CHECK(toneDb(lo, 523.25, 2400, 24000) < toneDb(lo, 523.25 / 2.0, 2400, 24000) + 0.0);
  CHECK(toneDb(lo, 261.63, 2400, 24000) > -40.0);
  // Key range: a note outside it is not played.
  auto z = createNode("ep3", "lv2", json{{"uri", uri}});
  z->setParam("key_high", 59.f);
  z->prepare(48000, 64);
  CHECK(peak(playLv2(*z, 60, 0.5, 0.3)) == 0.f);
}

TEST_CASE("LV2 worker: setBfree's organ starts (background work) and plays") {
  const char* uri = "http://gareus.org/oss/lv2/b_synth";
  if (!lv2Has(uri)) {
    MESSAGE("setBfree not on LV2_PATH; skipping");
    return;
  }
  auto n = createNode("organ", "lv2", json{{"uri", uri}});
  CHECK(n->acceptsMidi());
  n->prepare(48000, 64);
  long allocs = -1;
  auto y = playLv2(*n, 57, 3.0, 2.5, &allocs);
  CHECK(allFinite(y));
  MESSAGE("setBfree allocations on the audio thread: " << allocs);
  // Its default registration: which drawbar footages sound (A3 = 220 Hz).
  for (double mul : {0.5, 1.5, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 8.0})
    MESSAGE("  " << mul << "x: " << toneDb(y, 220.0 * mul, 48000, 96000) << " dB");
  CHECK(rms(y, 48000, 96000) > 1e-3);
}
#endif

#ifdef OPENAMP_WITH_LV2
TEST_CASE("Keys template (Sunday P&W Keys): every instrument plays from MIDI, balanced, clean, no allocations") {
  for (const char* uri : {"http://drobilla.net/plugins/mda/Piano", "http://drobilla.net/plugins/mda/EPiano",
                          "http://gareus.org/oss/lv2/b_synth"})
    if (!lv2Has(uri)) {
      MESSAGE(uri << " not on LV2_PATH; skipping");
      return;
    }
  const json g = json::parse(std::ifstream(std::string(OPENAMP_GRAPHS_DIR) + "/keys-worship.json"));
  CHECK(g["meta"]["mode"] == "keys");
  const char* inst[] = {"piano", "epiano", "pad", "organ"};
  std::map<std::string, double> level;
  for (const char* solo : inst) {
    const std::string name = solo;
    CAPTURE(name);
    Engine e(testConfig(64));
    REQUIRE_NOTHROW(e.graph().apply(g));
    for (const char* other : inst) e.graph().node(other)->bypass.store(std::string(other) != solo);
    e.graph().node("pad")->setParam("attack_s", 0.05f);
    e.graph().node("pad")->setParam("level_db", 0.f);
    e.graph().node("chorus")->bypass.store(true);
    e.graph().node("delay")->bypass.store(true);
    e.graph().node("reverb")->bypass.store(true);
    std::vector<float> l(256), r(256), all;
    float* op[2] = {l.data(), r.data()};
    const float* ip[2] = {nullptr, nullptr};
    // A C major chord (C3 E3 G3 C4) held for 1.5 s at velocity 100, then let go.
    long allocs = 0;
    for (int b = 0; b < 375; ++b) {  // 2 s
      if (b == 20)
        for (int k : {48, 52, 55, 60}) e.addMidi(lvNote(0x90, k, 100));
      if (b == 300)
        for (int k : {48, 52, 55, 60}) e.addMidi(lvNote(0x80, k, 0));
      rtalloc::reset();
      {
        RtScope rt;
        e.process(ip, op, 256);
      }
      allocs += long(rtalloc::count());
      all.insert(all.end(), l.begin(), l.end());
    }
    CHECK(allFinite(all));
    CHECK(peak(all) < 0.71f);  // headroom: a chord's attack peaks below -3 dBFS
    CHECK(allocs == 0);
    level[solo] = 20.0 * std::log10(std::max(rms(all, 20 * 256 + 4800, 20 * 256 + 4800 + 48000), 1e-9));
    MESSAGE(name << ": " << level[solo] << " dBFS rms (chord), peak " << 20.0 * std::log10(std::max<double>(peak(all), 1e-9)));
    CHECK(level[solo] > -40.0);
  }
  // Balanced: no instrument more than 6 dB from the others' average.
  double avg = 0;
  for (auto& [k, v] : level) avg += v / double(level.size());
  for (auto& [k, v] : level) CHECK_MESSAGE(std::fabs(v - avg) < 6.0, k << " " << v << " vs " << avg);
}
#endif
