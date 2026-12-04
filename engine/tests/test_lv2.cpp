#include "helpers.h"
#include "node_factory.h"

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
