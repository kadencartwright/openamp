#include <NAM/dsp.h>
#include <NAM/get_dsp.h>

#include "helpers.h"
#include "node_factory.h"
#include "nodes/nam_node.h"

using namespace openamp;
using namespace openamp::test;

TEST_CASE("Every upstream example model (incl. A2 / slimmable / LSTM) loads and runs allocation-free") {
  for (const auto& entry : std::filesystem::directory_iterator(NAM_EXAMPLE_MODELS)) {
    if (entry.path().extension() != ".nam") continue;
    CAPTURE(entry.path().filename().string());
    auto meta = inspectNamModel(entry.path().string());
    CHECK(meta["inputs"] == 1);
    CHECK(meta["outputs"] == 1);
    NamNode n("amp");
    n.prepare(48000, 64);
    n.loadAsset(json{{"path", entry.path().string()}});
    rtalloc::reset();
    auto y = runNode(n, {synthGuitarDI(48000, 0.5)});
    CHECK(rtalloc::count() == 0);
    CHECK(allFinite(y[0]));
    CHECK(rms(y[0]) > 1e-4);
  }
}

TEST_CASE("A2 model is recognised as a slimmable container (file version 0.7.0)") {
  auto meta = inspectNamModel(model("A2.nam"));
  CHECK(meta["architecture"] == "SlimmableContainer");
  CHECK(meta["version"] == "0.7.0");
  CHECK(meta["family"] == "A2 (slimmable)");
  CHECK(meta["version_support"] == "full");
  CHECK(meta["slimmable_breakpoints"].size() >= 1);
}

TEST_CASE("NAM node output equals direct NeuralAmpModelerCore output (no added processing)") {
  const std::string path = model("wavenet_a1_standard.nam");
  NamNode n("amp");
  n.setParam("normalize", 0.f);
  n.setParam("calibrate", 0.f);
  n.prepare(48000, 64);
  n.loadAsset(json{{"path", path}});
  auto x = synthGuitarDI(48000, 0.5);
  auto y = runNode(n, {x});
  auto dsp = nam::get_dsp(std::filesystem::path(path));
  dsp->Reset(48000, 64);
  std::vector<float> ref(x.size());
  for (std::size_t p = 0; p + 64 <= x.size(); p += 64) {
    float* ip = x.data() + p;
    float* op = ref.data() + p;
    dsp->process(&ip, &op, 64);
  }
  float err = 0;
  for (std::size_t i = 0; i < ref.size(); ++i) err = std::max(err, std::fabs(ref[i] - y[0][i]));
  CHECK(err < 1e-6f);
}

TEST_CASE("Model hot-swap crossfades without a click") {
  NamNode n("amp");
  n.setParam("normalize", 0.f);
  n.setParam("calibrate", 0.f);
  n.prepare(48000, 64);
  n.loadAsset(json{{"path", model("wavenet.nam")}});
  auto x = synthSine(48000, 1.0, 220, 0.2f);
  std::vector<float> y(x.size());
  for (std::size_t p = 0; p + 64 <= x.size(); p += 64) {
    if (p == 64 * 300) n.loadAsset(json{{"path", model("lstm.nam")}});  // swap mid-stream
    const float* ip = x.data() + p;
    float* op = y.data() + p;
    RtScope rt;
    n.process(&ip, &op, 64);
  }
  n.collectGarbage();
  // Click detector: the largest step during the swap window must not exceed the
  // largest step of the steady-state signal on either side by much.
  const float steady = std::max(maxStep(y, 64 * 100, 64 * 290), maxStep(y, 64 * 400, 64 * 700));
  const float swap = maxStep(y, 64 * 295, 64 * 340);
  CHECK(swap < steady * 1.5f + 1e-3f);
  CHECK(n.info()["path"] == model("lstm.nam"));
}

TEST_CASE("Invalid model files are rejected with a clear error") {
  NamNode n("amp");
  n.prepare(48000, 64);
  CHECK_THROWS_WITH_AS(n.loadAsset(json{{"path", "/no/such.nam"}}), doctest::Contains("not found"), NodeError);
  const auto bad = tmpDir() / "bad.nam";
  { std::ofstream(bad) << "{not json"; }
  CHECK_THROWS_WITH_AS(n.loadAsset(json{{"path", bad.string()}}), doctest::Contains("JSON"), NodeError);
}

TEST_CASE("Loudness normalization is bounded for implausible model metadata") {
  // Same weights as wavenet.nam, but metadata claims -70 dB loudness (+52 dB
  // of make-up gain if unbounded).
  json m;
  {
    std::ifstream f(model("wavenet.nam"));
    f >> m;
  }
  m["metadata"]["loudness"] = -70.0;
  const auto path = (tmpDir() / "quiet_claim.nam").string();
  {
    std::ofstream f(path);
    f << m.dump();
  }
  NamNode n("amp");
  n.prepare(48000, 64);
  n.loadAsset(json{{"path", path}});
  const auto info = n.info();
  CHECK(info["norm_gain_db"].get<double>() == doctest::Approx(18.0).epsilon(0.001));
  CHECK_FALSE(info["warnings"].empty());
}

namespace {
std::vector<float> namRun(const std::string& path, const std::vector<std::pair<std::string, float>>& params,
                          const std::vector<float>& x) {
  NamNode n("amp");
  for (const auto& [id, v] : params) n.setParam(id, v);
  n.prepare(48000, 64);
  n.loadAsset(json{{"path", path}});
  return runNode(n, {x})[0];
}
double diffRms(const std::vector<float>& a, const std::vector<float>& b) {
  double s = 0;
  for (std::size_t i = 0; i < a.size(); ++i) s += double(a[i] - b[i]) * (a[i] - b[i]);
  return std::sqrt(s / double(a.size()));
}
}  // namespace

TEST_CASE("Input calibration drives the model as hard as the captured amp") {
  // A2.nam was captured with 0 dBFS = +14.76 dBu at the amp input.
  const std::string path = model("A2.nam");
  auto meta = inspectNamModel(path);
  REQUIRE(meta.contains("input_level_dbu"));
  const float level = meta["input_level_dbu"].get<float>();
  auto x = synthGuitarDI(48000, 0.5);
  // Interface level == capture level: calibration is a no-op.
  auto same = namRun(path, {{"normalize", 0.f}, {"interface_dbu", level}}, x);
  auto off = namRun(path, {{"normalize", 0.f}, {"calibrate", 0.f}}, x);
  CHECK(diffRms(same, off) < 1e-6);
  // Interface 6 dB hotter than the capture: same as +6 dB of input gain.
  auto hot = namRun(path, {{"normalize", 0.f}, {"interface_dbu", level + 6.f}}, x);
  auto gained = namRun(path, {{"normalize", 0.f}, {"calibrate", 0.f}, {"input_db", 6.f}}, x);
  CHECK(diffRms(hot, gained) < 1e-4 * rms(gained) + 1e-7);
  CHECK(diffRms(hot, off) > 0.05 * rms(off));
  // The default interface level is the Scarlett 2i2 (3rd gen) instrument input.
  NamNode n("amp");
  n.prepare(48000, 64);
  n.loadAsset(json{{"path", path}});
  CHECK(n.info()["calibration_db"].get<double>() == doctest::Approx(12.5 - level).epsilon(1e-4));
  // Models without the metadata are untouched.
  auto plain = model("wavenet_a1_standard.nam");
  CHECK(diffRms(namRun(plain, {{"normalize", 0.f}}, x), namRun(plain, {{"normalize", 0.f}, {"calibrate", 0.f}}, x)) == 0.0);
}

TEST_CASE("A calibrated pedal capture hands its real output level to the next block") {
  // Make a "pedal" copy of A2.nam that says 0 dBFS out = +19 dBu.
  json j;
  {
    std::ifstream f(model("A2.nam"));
    f >> j;
  }
  j["metadata"]["gear_type"] = "pedal";
  j["metadata"]["output_level_dbu"] = 19.0;
  const auto path = (std::filesystem::temp_directory_path() / "openamp-test-pedal.nam").string();
  std::ofstream(path) << j.dump();
  auto x = synthGuitarDI(48000, 0.5);
  const float level = inspectNamModel(path)["input_level_dbu"].get<float>();
  // With the interface at the capture's input level only the output moves:
  // by 19 - level dB, with loudness normalisation skipped (Normalize stays on).
  auto cal = namRun(path, {{"interface_dbu", level}}, x);
  auto raw = namRun(path, {{"normalize", 0.f}, {"calibrate", 0.f}, {"output_db", 19.f - level}}, x);
  CHECK(diffRms(cal, raw) < 1e-4 * rms(raw) + 1e-7);
  NamNode n("pedal");
  n.prepare(48000, 64);
  n.loadAsset(json{{"path", path}});
  CHECK(n.info()["output_calibration_db"].get<double>() == doctest::Approx(6.5));
  std::filesystem::remove(path);
}
