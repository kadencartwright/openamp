#include "helpers.h"

using namespace openamp;
using namespace openamp::test;

namespace {
json g(const char* s) { return json::parse(s); }
AudioData render(Engine& e, const AudioData& in) { return renderOffline(e, in, e.blockSize(), 0.0, nullptr); }
}  // namespace

TEST_CASE("Graph validation errors") {
  Engine e(testConfig());
  CHECK_THROWS_WITH(e.graph().apply(g(R"({"nodes":[{"id":"in","type":"input"}]})")), doctest::Contains("exactly one"));
  CHECK_THROWS_WITH(e.graph().apply(g(R"({"nodes":[{"id":"in","type":"input"},{"id":"in","type":"output"}]})")),
                    doctest::Contains("duplicate"));
  CHECK_THROWS_WITH(e.graph().apply(g(R"({"nodes":[{"id":"in","type":"input"},{"id":"out","type":"output"},
      {"id":"a","type":"gain"},{"id":"b","type":"gain"}],
      "edges":[{"from":"a:0","to":"b:0"},{"from":"b:0","to":"a:0"}]})")),
                    doctest::Contains("cycle"));
  CHECK_THROWS_WITH(e.graph().apply(g(R"({"nodes":[{"id":"in","type":"input"},{"id":"out","type":"output"}],
      "edges":[{"from":"in:5","to":"out:0"}]})")),
                    doctest::Contains("output(s)"));
  CHECK_THROWS_WITH(e.graph().apply(g(R"({"nodes":[{"id":"in","type":"input"},{"id":"out","type":"output"},{"id":"x y","type":"gain"}]})")),
                    doctest::Contains("invalid node id"));
  CHECK_FALSE(e.hasGraph());
}

TEST_CASE("Edges split, sum and apply gain") {
  Engine e(testConfig());
  e.graph().apply(g(R"({"nodes":[{"id":"in","type":"input"},{"id":"out","type":"output","params":{"dc_block":0,"safety":0}}],
    "edges":[{"from":"in:0","to":"out:0"},{"from":"in:0","to":"out:1","gain_db":-6.0206},
             {"from":"in:1","to":"out:1"}]})"));
  AudioData in;
  in.sampleRate = 48000;
  in.channels = 2;
  in.data = {std::vector<float>(4800, 0.5f), std::vector<float>(4800, 0.25f)};
  auto out = render(e, in);
  // (the output node's master gain ramps up over 30 ms at startup; check after it)
  CHECK(out.data[0][3000] == doctest::Approx(0.5f));
  CHECK(out.data[1][3000] == doctest::Approx(0.5f * 0.5f + 0.25f).epsilon(1e-3));
}

TEST_CASE("Nodes are reused across rebuilds when structure is unchanged") {
  Engine e(testConfig());
  const char* a = R"({"nodes":[{"id":"in","type":"input"},{"id":"g","type":"gain","params":{"gain_db":-3}},{"id":"out","type":"output"}],
    "edges":[{"from":"in:0","to":"g:0"},{"from":"g:0","to":"out:0"}]})";
  e.graph().apply(g(a));
  auto first = e.graph().node("g");
  auto r = e.graph().apply(g(R"({"nodes":[{"id":"in","type":"input"},{"id":"g","type":"gain","params":{"gain_db":-6}},{"id":"out","type":"output"}],
    "edges":[{"from":"in:0","to":"g:0"},{"from":"g:0","to":"out:1"}]})"));
  CHECK(e.graph().node("g") == first);
  CHECK(first->param(0) == -6.f);
  CHECK(std::find(r.reused.begin(), r.reused.end(), "g") != r.reused.end());
  e.graph().apply(g(R"({"nodes":[{"id":"in","type":"input"},{"id":"g","type":"gain","config":{"channels":2}},{"id":"out","type":"output"}],
    "edges":[{"from":"in:0","to":"g:0"},{"from":"g:0","to":"out:0"}]})"));
  CHECK(e.graph().node("g") != first);  // channel count changed -> new instance
}

TEST_CASE("Bypass crossfades instead of stepping") {
  Engine e(testConfig());
  e.graph().apply(g(R"({"nodes":[{"id":"in","type":"input"},{"id":"g","type":"gain","params":{"gain_db":-20}},
    {"id":"out","type":"output","params":{"dc_block":0}}],
    "edges":[{"from":"in:0","to":"g:0"},{"from":"g:0","to":"out:0"}]})"));
  auto x = synthSine(48000, 0.5, 100, 0.5f);
  std::vector<float> y(x.size()), dummy(x.size());
  for (std::size_t p = 0; p + 64 <= x.size(); p += 64) {
    if (p == 64 * 100) e.graph().node("g")->bypass = true;
    const float* ip[2] = {x.data() + p, nullptr};
    float* op[2] = {y.data() + p, dummy.data() + p};
    e.process(ip, op, 64);
  }
  CHECK(peak(y, 64 * 50, 64 * 99) == doctest::Approx(0.05f).epsilon(0.05));
  CHECK(peak(y, 64 * 200, 64 * 300) == doctest::Approx(0.5f).epsilon(0.05));
  const float sineStep = maxStep(x, 100, 20000);
  CHECK(maxStep(y, 64 * 99, 64 * 120) <= sineStep * 1.05f);
}

TEST_CASE("Example graphs in the repo parse and build") {
  Engine e(testConfig());
  auto j = json::parse(std::ifstream(std::string(OPENAMP_GRAPHS_DIR) + "/default.json"));
  auto r = e.graph().apply(j);
  CHECK(r.created.size() == 8);
  auto d = e.graph().describe();
  CHECK(d["nodes"].size() == 8);
}

TEST_CASE("Every rig template builds with real assets and plays clean, finite audio") {
  const std::string ir = synthIrFile(100);
  for (const auto& f : std::filesystem::directory_iterator(OPENAMP_GRAPHS_DIR)) {
    if (f.path().extension() != ".json") continue;
    CAPTURE(f.path().filename().string());
    std::ifstream in(f.path());
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto subst = [&](const std::string& var, const std::string& value) {
      for (std::size_t p; (p = text.find(var)) != std::string::npos;) text.replace(p, var.size(), value);
    };
    subst("${OPENAMP_MODEL_B}", model("A2.nam"));
    subst("${OPENAMP_MODEL}", model("wavenet.nam"));
    subst("${OPENAMP_IR}", ir);
    // Keys rigs (played from MIDI, hosting LV2 instruments) have their own test.
    if (json::parse(text)["meta"].value("mode", "guitar") == "keys") continue;
    Engine e(testConfig());
    REQUIRE_NOTHROW(e.graph().apply(json::parse(text)));
    // Everything on: worst case for level and CPU.
    for (auto& n : e.graph().nodes()) n->bypass.store(false);
    auto x = synthGuitarDI(48000, 2.0);
    AudioData di = mono(x);
    auto y = renderOffline(e, di, 64, 1.0, nullptr);
    CHECK(allFinite(y.data[0]));
    CHECK(allFinite(y.data[1]));
    CHECK(peak(y.data[0]) <= 1.f);
    CHECK(peak(y.data[0], 48000) > 0.01f);  // audible
  }
}
