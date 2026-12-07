#include "helpers.h"
#include "graph.h"
#include "node_factory.h"

using namespace openamp;
using namespace openamp::test;

namespace {
const char* kPass = R"({"nodes":[{"id":"in","type":"input"},{"id":"out","type":"output","params":{"dc_block":0}}],
  "edges":[{"from":"in:0","to":"out:0"},{"from":"in:1","to":"out:1"}]})";
}

TEST_CASE("Outputs are silent until a graph exists, then muted for the startup window, then fade in") {
  EngineConfig cfg = testConfig();
  cfg.startupMuteMs = 100.f;
  cfg.startupFadeMs = 50.f;
  Engine e(cfg);
  std::vector<float> x(64, 0.5f), y0(64), y1(64);
  const float* ip[2] = {x.data(), x.data()};
  float* op[2] = {y0.data(), y1.data()};
  e.process(ip, op, 64);
  CHECK(peak(y0) == 0.f);  // no graph
  e.graph().apply(json::parse(kPass));
  std::vector<float> all;
  for (int b = 0; b < 300; ++b) {
    e.process(ip, op, 64);
    all.insert(all.end(), y0.begin(), y0.end());
  }
  CHECK(peak(all, 0, 4800 - 64) == 0.f);              // 100 ms mute
  CHECK(peak(all, 4800 + 64, 4800 + 1200) < 0.5f);   // fading in
  CHECK(all.back() == doctest::Approx(0.5f));          // fully open
  CHECK(maxStep(all) < 0.5f / 2400.f * 1.5f);          // linear ramp, no step
}

TEST_CASE("Structural graph swap happens behind a short fade (no click) and is allocation-free") {
  Engine e(testConfig());
  const char* a = R"({"nodes":[{"id":"in","type":"input"},{"id":"g1","type":"gain","params":{"gain_db":0}},{"id":"out","type":"output","params":{"dc_block":0}}],
    "edges":[{"from":"in:0","to":"g1:0"},{"from":"g1:0","to":"out:0"}]})";
  const char* b = R"({"nodes":[{"id":"in","type":"input"},{"id":"eq","type":"eq","params":{"mid_db":6}},{"id":"out","type":"output","params":{"dc_block":0}}],
    "edges":[{"from":"in:0","to":"eq:0"},{"from":"eq:0","to":"out:0"}]})";
  e.graph().apply(json::parse(a));
  auto x = synthSine(48000, 1.0, 200, 0.3f);
  std::vector<float> y(x.size()), d(x.size());
  rtalloc::reset();
  for (std::size_t p = 0; p + 64 <= x.size(); p += 64) {
    if (p == 64 * 200) e.graph().apply(json::parse(b));
    if (p % (64 * 50) == 0) e.collectGarbage();
    const float* ip[2] = {x.data() + p, nullptr};
    float* op[2] = {y.data() + p, d.data() + p};
    e.process(ip, op, 64);
  }
  CHECK(rtalloc::count() == 0);
  CHECK(e.telemetry().swaps == 1);
  CHECK(e.liveGeneration() == 2);
  const float steady = maxStep(y, 64 * 50, 64 * 190);
  CHECK(maxStep(y, 64 * 195, 64 * 230) <= steady * 1.6f);
  CHECK(peak(y, 64 * 400, 64 * 700) > 0.3f);  // new graph (+6 dB mid) audible
}

TEST_CASE("Host buffers that are multiples of the internal block are sub-blocked bit-exactly") {
  auto in = mono(synthGuitarDI(48000, 1.0));
  const char* fx = R"({"nodes":[{"id":"in","type":"input"},{"id":"d","type":"delay"},{"id":"r","type":"reverb"},{"id":"out","type":"output"}],
    "edges":[{"from":"in:0","to":"d:0"},{"from":"in:0","to":"d:1"},{"from":"d:0","to":"r:0"},{"from":"d:1","to":"r:1"},
             {"from":"r:0","to":"out:0"},{"from":"r:1","to":"out:1"}]})";
  Engine a(testConfig(64)), b(testConfig(64));
  a.graph().apply(json::parse(fx));
  b.graph().apply(json::parse(fx));
  auto ya = renderOffline(a, in, 64, 0.0, nullptr);
  auto yb = renderOffline(b, in, 256, 0.0, nullptr);
  CHECK(ya.data[0] == yb.data[0]);
  CHECK(ya.data[1] == yb.data[1]);
}

TEST_CASE("Unsupported host buffer sizes are silenced and request a rebuild") {
  Engine e(testConfig(64));
  e.graph().apply(json::parse(kPass));
  std::vector<float> x(96, 0.5f), y(96, 9.f), z(96, 9.f);
  const float* ip[2] = {x.data(), x.data()};
  float* op[2] = {y.data(), z.data()};
  e.process(ip, op, 96);
  CHECK(peak(y) == 0.f);
  CHECK(e.requestedBlockSize() == 96);
  e.graph().rebuild(96);
  CHECK(e.blockSize() == 96);
  e.process(ip, op, 96);  // swap
  CHECK(e.telemetry().badBlocks == 1);
}

TEST_CASE("Rebuild keeps live parameter, bypass and asset changes") {
  Engine e(testConfig(64));
  e.graph().apply(json::parse(R"({"nodes":[{"id":"in","type":"input"},{"id":"g","type":"gain"},{"id":"amp","type":"nam"},
    {"id":"out","type":"output"}],"edges":[{"from":"in:0","to":"g:0"},{"from":"g:0","to":"amp:0"},{"from":"amp:0","to":"out:0"}]})"));
  e.graph().node("g")->setParam("gain_db", -7.f);
  e.graph().node("g")->bypass.store(true);
  e.graph().node("amp")->loadAsset(json{{"path", model("wavenet.nam")}});
  e.graph().rebuild(128);
  auto g = e.graph().node("g");
  CHECK(g->param(g->paramIndex("gain_db")) == doctest::Approx(-7.f));
  CHECK(g->bypass.load());
  CHECK(e.graph().node("amp")->asset().value("path", "") == model("wavenet.nam"));
}

TEST_CASE("A running engine adopts a rebuilt plan when the host buffer size changes") {
  Engine e(testConfig(64));
  e.graph().apply(json::parse(kPass));
  std::vector<float> x(128, 0.5f), y(128), z(128);
  const float* ip[2] = {x.data(), x.data()};
  float* op[2] = {y.data(), z.data()};
  for (int i = 0; i < 200; ++i) e.process(ip, op, 64);  // running at 64
  CHECK(peak(y) > 0.4f);
  e.process(ip, op, 96);  // host switched to 96: silence + request
  CHECK(peak(std::vector<float>(y.begin(), y.begin() + 96)) == 0.f);
  REQUIRE(e.requestedBlockSize() == 96);
  e.clearRequestedBlockSize();
  e.graph().rebuild(96);
  for (int i = 0; i < 200; ++i) e.process(ip, op, 96);  // must pick up the 96 plan
  CHECK(e.telemetry().badBlocks == 1);
  CHECK(peak(std::vector<float>(y.begin(), y.begin() + 96)) > 0.4f);
  // A plan for a size the host can't serve is not adopted: the current plan
  // keeps playing (no silence, no rebuild request) until a fitting one arrives.
  e.graph().rebuild(128);
  for (int i = 0; i < 10; ++i) e.process(ip, op, 96);
  CHECK(e.requestedBlockSize() == 0);
  CHECK(peak(std::vector<float>(y.begin(), y.begin() + 96)) > 0.4f);
  e.graph().rebuild(96);
  for (int i = 0; i < 200; ++i) e.process(ip, op, 96);
  CHECK(peak(std::vector<float>(y.begin(), y.begin() + 96)) > 0.4f);
}

TEST_CASE("Stereo independence: separate chains per output never bleed") {
  Engine e(testConfig());
  e.graph().apply(json::parse(R"({"nodes":[{"id":"in","type":"input"},
    {"id":"a","type":"eq","params":{"low_db":6}},{"id":"b","type":"delay","params":{"mix":0.5}},
    {"id":"out","type":"output"}],
    "edges":[{"from":"in:0","to":"a:0"},{"from":"a:0","to":"out:0"},
             {"from":"in:1","to":"b:0"},{"from":"in:1","to":"b:1"},{"from":"b:0","to":"out:1"}]})"));
  AudioData in;
  in.sampleRate = 48000;
  in.channels = 2;
  in.data = {synthGuitarDI(48000, 1.0), std::vector<float>(48000, 0.f)};
  auto out = renderOffline(e, in, 64, 0.5, nullptr);
  CHECK(rms(out.data[0]) > 0.01);
  CHECK(peak(out.data[1]) == 0.f);  // nothing from input 1 reaches output 2
}

TEST_CASE("Deadline telemetry: load percentages and histogram are populated") {
  Engine e(testConfig());
  e.graph().apply(json::parse(kPass));
  std::vector<float> x(64), y(64), z(64);
  const float* ip[2] = {x.data(), x.data()};
  float* op[2] = {y.data(), z.data()};
  for (int i = 0; i < 100; ++i) e.process(ip, op, 64);
  e.noteXrun();
  auto t = e.telemetry();
  CHECK(t.callbacks == 100);
  CHECK(t.xruns == 1);
  CHECK(t.periodUs == doctest::Approx(1333.33).epsilon(0.001));
  std::uint64_t h = 0;
  for (auto v : t.loadHistogram) h += v;
  CHECK(h == 100);
  auto j = e.telemetryJson(true);
  CHECK(j["nodes"].contains("out"));
}

TEST_CASE("Reference render: DSP-only graph output is deterministic and matches the stored reference") {
  const char* fx = R"({"nodes":[{"id":"in","type":"input"},{"id":"gate","type":"gate"},{"id":"eq","type":"eq","params":{"mid_db":4}},
    {"id":"pan","type":"pan"},{"id":"d","type":"delay"},{"id":"r","type":"reverb"},{"id":"out","type":"output"}],
    "edges":[{"from":"in:0","to":"gate:0"},{"from":"gate:0","to":"eq:0"},{"from":"eq:0","to":"pan:0"},
             {"from":"pan:0","to":"d:0"},{"from":"pan:1","to":"d:1"},{"from":"d:0","to":"r:0"},{"from":"d:1","to":"r:1"},
             {"from":"r:0","to":"out:0"},{"from":"r:1","to":"out:1"}]})";
  auto in = mono(synthGuitarDI(48000, 2.0));
  Engine a(testConfig()), b(testConfig());
  a.graph().apply(json::parse(fx));
  b.graph().apply(json::parse(fx));
  auto ya = renderOffline(a, in, 64, 1.0, nullptr);
  auto yb = renderOffline(b, in, 64, 1.0, nullptr);
  CHECK(ya.data == yb.data);
  const std::string ref = std::string(OPENAMP_TEST_DATA) + "/ref_fx.wav";
  if (!std::filesystem::exists(ref) || std::getenv("OPENAMP_UPDATE_REFERENCE")) {
    writeAudioFile(ref, ya);
    MESSAGE("wrote reference " << ref);
  }
  auto r = readAudioFile(ref);
  REQUIRE(r.channels == 2);
  REQUIRE(r.frames() == ya.frames());
  // Tolerance allows for FMA/vectorisation differences across CPUs (-100 dBFS).
  for (int c = 0; c < 2; ++c) {
    double err = 0;
    for (std::size_t i = 0; i < r.frames(); ++i) err = std::max(err, double(std::fabs(r.data[c][i] - ya.data[c][i])));
    CHECK(err < 1e-5);
  }
}

// Regression (independent review): a graph for a different block size used to
// be swapped in *between* sub-blocks of one host period, so the remaining
// sub-blocks wrote the old block length into the new plan's smaller buffers.
TEST_CASE("Graph handoff happens only at period boundaries, for plans that fit the period") {
  const char* stereo = R"({"nodes":[{"id":"in","type":"input"},{"id":"g","type":"gain","config":{"channels":2}},{"id":"out","type":"output","params":{"dc_block":0}}],
   "edges":[{"from":"in:0","to":"g:0"},{"from":"in:1","to":"g:1"},{"from":"g:0","to":"out:0"},{"from":"g:1","to":"out:1"}]})";
  SUBCASE("rebuild to a smaller block while the host period spans several sub-blocks") {
    Engine e(testConfig(128));
    e.graph().apply(json::parse(stereo));
    std::vector<float> a(256, 0.25f), l(256), r(256);
    const float* ip[2] = {a.data(), a.data()};
    float* op[2] = {l.data(), r.data()};
    for (int i = 0; i < 200; ++i) e.process(ip, op, 256);
    e.graph().rebuild(64);
    for (int i = 0; i < 50; ++i) {
      e.process(ip, op, 256);
      e.collectGarbage();
    }
    CHECK(e.liveGeneration() == 2);
    CHECK(e.telemetry().badBlocks == 0);
    CHECK(peak(l) == doctest::Approx(0.25f));
  }
  SUBCASE("first graph adopted only when its block fits the host period") {
    Engine e(testConfig(64));
    e.graph().apply(json::parse(stereo));  // built for 64; host runs 96
    std::vector<float> a(96, 0.25f), l(96), r(96);
    const float* ip[2] = {a.data(), a.data()};
    float* op[2] = {l.data(), r.data()};
    e.process(ip, op, 96);
    CHECK(e.liveGeneration() == 0);
    CHECK(e.requestedBlockSize() == 96);
    CHECK(peak(l) == 0.f);
    e.graph().rebuild(96);
    for (int i = 0; i < 400; ++i) e.process(ip, op, 96);
    CHECK(e.liveGeneration() == 2);
    CHECK(peak(l) == doctest::Approx(0.25f));
  }
}

TEST_CASE("Invalid rebuild sizes are rejected without touching the running plan") {
  Engine e(testConfig(64));
  e.graph().apply(json::parse(kPass));
  CHECK_THROWS_AS(e.graph().rebuild(0), GraphError);
  CHECK_THROWS_AS(e.graph().rebuild(24), GraphError);
  CHECK_THROWS_AS(e.graph().rebuild(1 << 20), GraphError);
  CHECK(e.blockSize() == 64);
}

TEST_CASE("Rebuild survives a missing asset: the node is left empty with a warning") {
  Engine e(testConfig(64));
  const auto dir = tmpDir();
  const auto ir = (dir / "vanishing_ir.wav").string();
  std::filesystem::copy_file(synthIrFile(50), ir, std::filesystem::copy_options::overwrite_existing);
  e.graph().apply(json::parse(R"({"nodes":[{"id":"in","type":"input"},{"id":"cab","type":"ir"},{"id":"out","type":"output"}],
    "edges":[{"from":"in:0","to":"cab:0"},{"from":"cab:0","to":"out:0"}]})"));
  e.graph().node("cab")->loadAsset(json{{"path", ir}});
  std::filesystem::remove(ir);
  GraphManager::Result r;
  REQUIRE_NOTHROW(r = e.graph().rebuild(128));
  CHECK(e.blockSize() == 128);
  CHECK(r.failedAssets == std::vector<std::string>{"cab"});
  CHECK(e.graph().node("cab")->asset().is_null());
}

TEST_CASE("A rejected graph leaves live parameters of reused nodes untouched") {
  Engine e(testConfig(64));
  e.graph().apply(json::parse(R"({"nodes":[{"id":"in","type":"input"},{"id":"g","type":"gain","params":{"gain_db":-3}},{"id":"out","type":"output"}],
    "edges":[{"from":"in:0","to":"g:0"},{"from":"g:0","to":"out:0"}]})"));
  // Same 'g' (reused) with new params, plus a model that fails to load.
  const json bad = json::parse(R"({"nodes":[{"id":"in","type":"input"},{"id":"g","type":"gain","params":{"gain_db":12},"bypass":true},
    {"id":"amp","type":"nam","asset":{"path":"/nonexistent/model.nam"}},{"id":"out","type":"output"}],
    "edges":[{"from":"in:0","to":"g:0"},{"from":"g:0","to":"amp:0"},{"from":"amp:0","to":"out:0"}]})");
  CHECK_THROWS(e.graph().apply(bad));
  auto g = e.graph().node("g");
  CHECK(g->param(g->paramIndex("gain_db")) == doctest::Approx(-3.f));
  CHECK_FALSE(g->bypass.load());
  // Lenient mode: the graph is applied, the model slot stays empty, warning reported.
  GraphManager::Result r;
  REQUIRE_NOTHROW(r = e.graph().apply(bad, true));
  CHECK(r.failedAssets == std::vector<std::string>{"amp"});
  CHECK(g->param(g->paramIndex("gain_db")) == doctest::Approx(12.f));
}

TEST_CASE("NaN/Inf from a node is contained: silence downstream, counted in telemetry") {
  Engine e(testConfig(64));
  e.graph().apply(json::parse(R"({"nodes":[{"id":"in","type":"input"},{"id":"d","type":"delay","params":{"mix":0.5,"feedback":0.9}},{"id":"out","type":"output"}],
    "edges":[{"from":"in:0","to":"d:0"},{"from":"in:0","to":"d:1"},{"from":"d:0","to":"out:0"},{"from":"d:1","to":"out:1"}]})"));
  std::vector<float> x(64), l(64), r(64);
  for (int k = 0; k < 64; ++k) x[k] = 0.3f * std::sin(2.f * 3.14159265f * float(k) / 64.f);  // 750 Hz
  const float* ip[2] = {x.data(), nullptr};
  float* op[2] = {l.data(), r.data()};
  for (int i = 0; i < 100; ++i) e.process(ip, op, 64);
  // The input node passes the host buffer through: a NaN there stands in for a
  // misbehaving plugin/model upstream of the delay's feedback loop.
  x[10] = std::numeric_limits<float>::quiet_NaN();
  x[20] = std::numeric_limits<float>::infinity();
  e.process(ip, op, 64);
  x[10] = 0.3f * std::sin(2.f * 3.14159265f * 10.f / 64.f);
  x[20] = 0.3f * std::sin(2.f * 3.14159265f * 20.f / 64.f);
  bool finite = true;
  for (int i = 0; i < 2000; ++i) {
    e.process(ip, op, 64);
    for (int k = 0; k < 64; ++k) finite = finite && std::isfinite(l[k]) && std::isfinite(r[k]);
  }
  CHECK(finite);
  CHECK(peak(l) > 0.05f);  // the delay kept working (state not poisoned)
  const auto t = e.telemetryJson(true);
  CHECK(t["non_finite"].get<std::uint64_t>() >= 1);
}

TEST_CASE("Per-block DSP time: telemetry has each block's average, worst and peak; reset_dsp clears the peak") {
  Engine e(testConfig());
  e.graph().apply(json::parse(R"({"nodes":[{"id":"in","type":"input"},{"id":"rev","type":"ambient"},
    {"id":"eq","type":"eq"},{"id":"out","type":"output"}],
    "edges":[{"from":"in:0","to":"eq:0"},{"from":"eq:0","to":"rev:0"},
             {"from":"rev:0","to":"out:0"},{"from":"rev:1","to":"out:1"}]})"));
  std::vector<float> x(64, 0.1f), y(64), z(64);
  const float* ip[2] = {x.data(), x.data()};
  float* op[2] = {y.data(), z.data()};
  for (int i = 0; i < 200; ++i) e.process(ip, op, 64);
  auto j = e.telemetryJson(true);
  for (const char* id : {"rev", "eq", "out"}) {
    CAPTURE(std::string(id));
    const auto& n = j["nodes"][id];
    CHECK(n["dsp_avg_us"].get<double>() > 0.0);
    CHECK(n["dsp_max_us"].get<double>() >= n["dsp_avg_us"].get<double>());
    CHECK(n["dsp_peak_us"].get<double>() >= n["dsp_max_us"].get<double>());
    CHECK(n["overruns"].get<std::uint64_t>() == 0);  // 1.33 ms periods: nothing here comes close
  }
  // The reverb does far more work per block than the EQ.
  CHECK(j["nodes"]["rev"]["dsp_avg_us"].get<double>() > j["nodes"]["eq"]["dsp_avg_us"].get<double>());
  // The window values were taken by that read; the peak stays until reset.
  auto again = e.telemetryJson(true);
  CHECK(again["nodes"]["rev"]["dsp_avg_us"].get<double>() == 0.0);
  CHECK(again["nodes"]["rev"]["dsp_peak_us"].get<double>() > 0.0);
  for (const auto& n : e.graph().nodes()) n->dsp.nsPeak.store(0);  // what reset_dsp does
  CHECK(e.telemetryJson(true)["nodes"]["rev"]["dsp_peak_us"].get<double>() == 0.0);
}

TEST_CASE("An overrunning period is blamed on the block that took the most time in it") {
  std::map<std::string, std::shared_ptr<Node>> nodes;
  const auto spec = GraphSpec::parse(json::parse(R"({"nodes":[{"id":"in","type":"input"},{"id":"a","type":"eq"},
    {"id":"b","type":"eq"},{"id":"out","type":"output"}],
    "edges":[{"from":"in:0","to":"a:0"},{"from":"a:0","to":"b:0"},{"from":"b:0","to":"out:0"}]})"));
  for (const auto& ns : spec.nodes) {
    nodes[ns.id] = createNode(ns.id, ns.type, ns.config);
    nodes[ns.id]->prepare(48000, 64);
  }
  auto g = compileGraph(spec, nodes, 64, 48000, 1);
  g->process(64);
  for (auto& [id, n] : nodes) CHECK(n->dsp.periodNs > 0);  // process() timed every block
  g->endPeriod(false);  // on time: nobody is blamed, the period times start again
  for (auto& [id, n] : nodes) {
    CHECK(n->dsp.periodNs == 0);
    CHECK(n->dsp.overruns == 0);
  }
  nodes["a"]->dsp.periodNs = 100;
  nodes["b"]->dsp.periodNs = 900;  // e.g. two sub-blocks of a slow plugin
  nodes["out"]->dsp.periodNs = 50;
  g->endPeriod(true);
  CHECK(nodes["b"]->dsp.overruns == 1);
  CHECK(nodes["a"]->dsp.overruns == 0);
  CHECK(nodes["out"]->dsp.overruns == 0);
}
