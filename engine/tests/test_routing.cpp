#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <set>

#include "backend/routing_memory.h"
#include "helpers.h"

using namespace openamp;

namespace {
using Peers = std::vector<std::string>;
// The ports that exist right now.
auto present(std::set<std::string> s) {
  return [s = std::move(s)](const std::string& p) { return s.count(p) > 0; };
}
const std::string kScarlettL = "alsa_output.usb-Focusrite_Scarlett_2i2-00.HiFi__Line__sink:playback_FL";
const std::string kHeadAmpL = "alsa_output.usb-KINMAX_KM_HA03-01.analog-stereo:playback_FL";
}  // namespace

TEST_CASE("Routing memory: a port that was never routed keeps using the configured default") {
  CHECK_FALSE(rememberPort(std::nullopt, {}, present({})).has_value());
  const auto r = rememberPort(std::nullopt, {kScarlettL}, present({kScarlettL}));
  REQUIRE(r.has_value());
  CHECK(*r == Peers{kScarlettL});
}

TEST_CASE("Routing memory: re-routing replaces what was remembered") {
  // Scarlett -> headphone amp while both are plugged in.
  auto r = rememberPort(Peers{kScarlettL}, {kHeadAmpL}, present({kScarlettL, kHeadAmpL}));
  CHECK(*r == Peers{kHeadAmpL});
  // ...and while the Scarlett is unplugged: the new choice wins, the absent one is dropped.
  r = rememberPort(Peers{kScarlettL}, {kHeadAmpL}, present({kHeadAmpL}));
  CHECK(*r == Peers{kHeadAmpL});
}

TEST_CASE("Routing memory: unplugging a device does not forget it") {
  // Its links and ports disappear together; it is remembered for when it returns.
  auto r = rememberPort(Peers{kScarlettL}, {}, present({}));
  CHECK(*r == Peers{kScarlettL});
  // A mirrored output keeps both when one of the two is unplugged.
  r = rememberPort(Peers{kHeadAmpL, kScarlettL}, {kHeadAmpL}, present({kHeadAmpL}));
  CHECK(*r == (Peers{kScarlettL, kHeadAmpL}));  // sorted
}

TEST_CASE("Routing memory: disconnecting on purpose is remembered too") {
  // The peer still exists but is no longer connected: dropped, down to "nothing".
  auto r = rememberPort(Peers{kHeadAmpL, kScarlettL}, {kScarlettL}, present({kHeadAmpL, kScarlettL}));
  CHECK(*r == Peers{kScarlettL});
  r = rememberPort(Peers{kScarlettL}, {}, present({kScarlettL}));
  REQUIRE(r.has_value());
  CHECK(r->empty());
}

TEST_CASE("Routing memory: file round trip, sorted and deduplicated; bad files are ignored") {
  char tmpl[] = "/tmp/openamp-routing-XXXXXX";
  REQUIRE(::mkdtemp(tmpl) != nullptr);
  const std::string dir = tmpl, path = dir + "/routing.json";

  CHECK(RoutingMemory::load(path).ports.empty());  // no file yet

  RoutingMemory m;
  m.ports["in_1"] = {"alsa_input.hw_USB_0:capture_AUX0"};
  m.ports["out_1"] = {kScarlettL};
  m.ports["out_2"] = {};
  REQUIRE(m.save(path));
  const auto back = RoutingMemory::load(path);
  CHECK(back.ports == m.ports);
  CHECK_FALSE(back.find("midi_in").has_value());
  REQUIRE(back.find("out_2").has_value());
  CHECK(back.find("out_2")->empty());

  {
    std::ofstream f(path, std::ios::trunc);
    f << R"({"version":1,"ports":{"out_1":["b","a","b",""],"in_1":"nonsense"}})";
  }
  const auto messy = RoutingMemory::load(path);
  CHECK(messy.find("out_1") == std::optional<Peers>(Peers{"a", "b"}));
  CHECK_FALSE(messy.find("in_1").has_value());

  {
    std::ofstream f(path, std::ios::trunc);
    f << "{ not json";
  }
  CHECK(RoutingMemory::load(path).ports.empty());

  std::remove(path.c_str());
  ::rmdir(dir.c_str());
}
