#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <thread>

#include "control_server.h"
#include "helpers.h"

using namespace openamp;
using namespace openamp::test;

namespace {
struct Client {
  int fd = -1;
  std::string buf;
  explicit Client(const std::string& path) {
    fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::strncpy(a.sun_path, path.c_str(), sizeof(a.sun_path) - 1);
    for (int i = 0; i < 50 && ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0; ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ~Client() { ::close(fd); }
  void send(const json& j) {
    const std::string s = j.dump() + "\n";
    REQUIRE(::write(fd, s.data(), s.size()) == ssize_t(s.size()));
  }
  json next() {  // next message (response or event)
    char tmp[65536];
    for (;;) {
      if (auto nl = buf.find('\n'); nl != std::string::npos) {
        json j = json::parse(buf.substr(0, nl));
        buf.erase(0, nl + 1);
        return j;
      }
      const ssize_t r = ::read(fd, tmp, sizeof(tmp));
      REQUIRE(r > 0);
      buf.append(tmp, std::size_t(r));
    }
  }
  json call(json j) {
    static int id = 0;
    j["id"] = ++id;
    send(j);
    for (;;) {
      json m = next();
      if (m.contains("id") && m["id"] == j["id"]) return m;
    }
  }
};
}  // namespace

TEST_CASE("Control socket: commands, errors, permissions, telemetry events") {
  Engine e(testConfig());
  const std::string path = (tmpDir() / "ctl.sock").string();
  ControlServer srv(e, path);
  srv.start();
  struct stat st {};
  REQUIRE(::stat(path.c_str(), &st) == 0);
  CHECK((st.st_mode & 0777) == 0600);

  Client c(path);
  CHECK(c.call({{"cmd", "ping"}})["result"]["pong"] == true);
  auto bad = c.call({{"cmd", "frobnicate"}});
  CHECK(bad["ok"] == false);
  CHECK(bad["error"].get<std::string>().find("unknown command") != std::string::npos);

  auto g = json::parse(std::ifstream(std::string(OPENAMP_GRAPHS_DIR) + "/default.json"));
  auto r = c.call({{"cmd", "set_graph"}, {"graph", g}});
  REQUIRE(r["ok"] == true);
  CHECK(r["result"]["generation"] == 1);

  CHECK(c.call({{"cmd", "set_param"}, {"node", "reverb"}, {"param", "mix"}, {"value", 0.5}})["ok"] == true);
  CHECK(e.graph().node("reverb")->param(0) == 0.5f);
  CHECK(c.call({{"cmd", "set_param"}, {"node", "reverb"}, {"param", "nope"}, {"value", 1}})["ok"] == false);
  CHECK(c.call({{"cmd", "set_bypass"}, {"node", "reverb"}, {"bypass", true}})["ok"] == true);
  CHECK(e.graph().node("reverb")->bypass.load());
  auto batch = c.call({{"cmd", "set_params"},
                       {"params", json::array({{{"node", "gate"}, {"param", "threshold_db"}, {"value", -40}}})},
                       {"bypass", json::array({{{"node", "delay"}, {"bypass", false}}})}});
  CHECK(batch["ok"] == true);
  CHECK(e.graph().node("gate")->param(0) == -40.f);
  CHECK_FALSE(e.graph().node("delay")->bypass.load());

  auto spec = c.call({{"cmd", "get_graph"}})["result"];
  CHECK(spec["nodes"].size() == 8);
  auto load = c.call({{"cmd", "load_asset"}, {"node", "amp"}, {"asset", {{"path", model("lstm.nam")}}}});
  CHECK(load["ok"] == true);
  CHECK(load["result"]["node"]["info"]["architecture"] == "LSTM");
  auto inspect = c.call({{"cmd", "inspect"}, {"kind", "nam"}, {"path", model("A2.nam")}});
  CHECK(inspect["result"]["family"] == "A2 (slimmable)");

  // Telemetry subscription delivers events while audio runs.
  c.call({{"cmd", "subscribe"}, {"telemetry_hz", 30}});
  std::atomic<bool> stop{false};
  std::thread audio([&] {
    std::vector<float> x(64, 0.1f), y(64), z(64);
    const float* ip[2] = {x.data(), x.data()};
    float* op[2] = {y.data(), z.data()};
    while (!stop) {
      e.process(ip, op, 64);
      std::this_thread::sleep_for(std::chrono::microseconds(1333));
    }
  });
  json ev;
  for (int i = 0; i < 20; ++i) {
    ev = c.next();
    if (ev.value("event", "") == "telemetry") break;
  }
  stop = true;
  audio.join();
  CHECK(ev["event"] == "telemetry");
  CHECK(ev["data"].contains("load_avg_pct"));
  CHECK(ev["data"]["nodes"].contains("amp"));
  srv.stop();
}

TEST_CASE("Control socket: host_buffer goes to the backend, reset_dsp clears the per-block peaks") {
  Engine e(testConfig());
  e.graph().apply(json::parse(R"({"nodes":[{"id":"in","type":"input"},{"id":"eq","type":"eq"},{"id":"out","type":"output"}],
    "edges":[{"from":"in:0","to":"eq:0"},{"from":"eq:0","to":"out:0"}]})"));
  {
    const std::string path = (tmpDir() / "ctl-nobuf.sock").string();
    ControlServer srv(e, path);  // a backend without buffer control (virtual)
    srv.start();
    Client c(path);
    auto r = c.call({{"cmd", "host_buffer"}, {"frames", 256}});
    CHECK(r["ok"] == false);
    CHECK(r["error"].get<std::string>().find("cannot change the host buffer") != std::string::npos);
    srv.stop();
  }
  std::vector<int> asked;
  BackendHooks hooks;
  hooks.setBufferSize = [&](int f) {
    asked.push_back(f);
    return json{{"requested", f}};
  };
  const std::string path = (tmpDir() / "ctl-buf.sock").string();
  ControlServer srv(e, path, hooks);
  srv.start();
  Client c(path);
  CHECK(c.call({{"cmd", "host_buffer"}, {"frames", 256}})["result"]["requested"] == 256);
  CHECK(c.call({{"cmd", "host_buffer"}, {"frames", 0}})["ok"] == true);
  CHECK(c.call({{"cmd", "host_buffer"}, {"frames", "big"}})["ok"] == false);
  CHECK(asked == std::vector<int>{256, 0});

  e.graph().node("eq")->dsp.nsPeak = 5000;
  e.graph().node("eq")->dsp.overruns = 3;
  CHECK(c.call({{"cmd", "reset_dsp"}})["ok"] == true);
  CHECK(e.graph().node("eq")->dsp.nsPeak == 0);
  CHECK(e.graph().node("eq")->dsp.overruns == 0);
  srv.stop();
}
