// Concurrency stress: a real-time-like audio thread runs the engine while a
// control thread hammers it the way the UI / MIDI / presets do (param sweeps to
// both extremes, bypass flapping, model + IR hot swaps, structural graph swaps,
// rebuilds, garbage collection, mute). The audio thread must never allocate and
// the output must stay finite and within the safety clipper.
#include <atomic>
#include <chrono>
#include <random>
#include <thread>

#include "helpers.h"

using namespace openamp;
using namespace openamp::test;

namespace {
json chainSpec(const std::string& model, const std::string& ir, bool withFx) {
  json nodes = json::array({
      {{"id", "in"}, {"type", "input"}},
      {{"id", "gate"}, {"type", "gate"}},
      {{"id", "amp"}, {"type", "nam"}, {"asset", {{"path", model}}}},
      {{"id", "cab"}, {"type", "ir"}, {"config", {{"stereo", true}}}, {"asset", {{"path", ir}}}},
  });
  json edges = json::array({
      {{"from", "in:0"}, {"to", "gate:0"}},
      {{"from", "gate:0"}, {"to", "amp:0"}},
      {{"from", "amp:0"}, {"to", "cab:0"}},
  });
  std::string last = "cab";
  if (withFx) {
    nodes.push_back({{"id", "delay"}, {"type", "delay"}});
    nodes.push_back({{"id", "reverb"}, {"type", "reverb"}});
    nodes.push_back({{"id", "ambient"}, {"type", "ambient"}});
    for (int c = 0; c < 2; ++c) {
      edges.push_back({{"from", "cab:" + std::to_string(c)}, {"to", "delay:" + std::to_string(c)}});
      edges.push_back({{"from", "delay:" + std::to_string(c)}, {"to", "reverb:" + std::to_string(c)}});
      edges.push_back({{"from", "reverb:" + std::to_string(c)}, {"to", "ambient:" + std::to_string(c)}});
    }
    last = "ambient";
  }
  nodes.push_back({{"id", "out"}, {"type", "output"}});
  for (int c = 0; c < 2; ++c)
    edges.push_back({{"from", last + ":" + std::to_string(c)}, {"to", "out:" + std::to_string(c)}});
  return {{"nodes", nodes}, {"edges", edges}};
}
}  // namespace

TEST_CASE("Stress: concurrent control traffic never allocates on the audio thread or corrupts output") {
  Engine e(testConfig(64));
  const std::string irA = synthIrFile(100, 48000), irB = synthIrFile(200, 44100);
  const std::vector<std::string> models = {model("wavenet.nam"), model("A2.nam"), model("lstm.nam")};
  REQUIRE_NOTHROW(e.graph().apply(chainSpec(models[0], irA, true)));

  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> blocks{0}, nonFinite{0};
  std::atomic<float> worst{0.f};
  rtalloc::reset();

  std::thread audio([&] {
    std::mt19937 rng(1);
    std::uniform_real_distribution<float> hot(-1.5f, 1.5f);  // deliberately clipping input
    std::vector<float> in(64), l(64), r(64);
    float w = 0.f;
    while (!stop.load()) {
      for (auto& s : in) s = hot(rng);
      const float* ip[2] = {in.data(), in.data()};
      float* op[2] = {l.data(), r.data()};
      e.process(ip, op, 64);
      for (int i = 0; i < 64; ++i) {
        if (!std::isfinite(l[i]) || !std::isfinite(r[i])) nonFinite.fetch_add(1);
        w = std::max({w, std::fabs(l[i]), std::fabs(r[i])});
      }
      blocks.fetch_add(1);
    }
    worst.store(w);
  });

  std::mt19937 rng(7);
  auto pick = [&](std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(rng); };
  int structural = 0, assetSwaps = 0, paramWrites = 0;
  // At least 4 s and 12 structural swaps (slow sanitizer builds take longer), capped at 120 s.
  const auto t0 = std::chrono::steady_clock::now();
  auto more = [&] {
    const auto el = std::chrono::steady_clock::now() - t0;
    return el < std::chrono::seconds(120) && (el < std::chrono::seconds(4) || structural < 12);
  };
  for (int it = 0; more(); ++it) {
    auto nodes = e.graph().nodes();
    for (auto& n : nodes) {
      const auto& ps = n->params();
      for (std::size_t p = 0; p < ps.size(); ++p) {
        // The output's safety clipper stays on (its default); "off" is a deliberate
        // user choice and the extreme-gain sweep would legitimately exceed 0 dBFS.
        if (n->type() == "output" && ps[p].id == "safety") continue;
        const float v = (it + int(p)) % 3 == 0 ? ps[p].min : (it % 3 == 1 ? ps[p].max : ps[p].def);
        n->setParam(int(p), v);
        ++paramWrites;
      }
      if (n->bypassable()) n->bypass.store(pick(2) == 0);
    }
    if (it % 7 == 0) e.masterMute.store(pick(4) == 0);
    if (it % 5 == 0) {
      if (auto amp = e.graph().node("amp")) amp->loadAsset(json{{"path", models[pick(models.size())]}}), ++assetSwaps;
      if (auto cab = e.graph().node("cab")) cab->loadAsset(json{{"path", pick(2) ? irA : irB}}), ++assetSwaps;
    }
    if (it % 11 == 0) {
      CHECK_NOTHROW(e.graph().apply(chainSpec(models[pick(models.size())], pick(2) ? irA : irB, pick(2) == 0)));
      ++structural;
    }
    if (it % 17 == 0) CHECK_NOTHROW(e.graph().rebuild(64));
    e.collectGarbage();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  e.masterMute.store(false);
  stop.store(true);
  audio.join();
  e.collectGarbage();

  MESSAGE("blocks=" << blocks.load() << " structural=" << structural << " assetSwaps=" << assetSwaps
                    << " paramWrites=" << paramWrites << " swaps=" << e.telemetry().swaps);
  CHECK(blocks.load() > 1000);
  CHECK(structural > 5);
  CHECK(assetSwaps > 10);
  CHECK(rtalloc::count() == 0);
  CHECK(nonFinite.load() == 0);
  CHECK(worst.load() <= 1.f);
  CHECK(e.telemetry().swaps >= std::uint64_t(structural));
}
