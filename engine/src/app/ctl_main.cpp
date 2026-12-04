// openamp-ctl: tiny command-line client for the engine control socket.
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstring>
#include <iostream>

#include "app/cli_util.h"
#include "control_server.h"

using namespace openamp;
using cli::json;

namespace {
int connectTo(const std::string& path) {
  const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_un a{};
  a.sun_family = AF_UNIX;
  std::strncpy(a.sun_path, path.c_str(), sizeof(a.sun_path) - 1);
  if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0)
    throw std::runtime_error("cannot connect to " + path + ": " + strerror(errno));
  return fd;
}
bool readLine(int fd, std::string& buf, std::string& line) {
  char tmp[65536];
  for (;;) {
    if (auto nl = buf.find('\n'); nl != std::string::npos) {
      line = buf.substr(0, nl);
      buf.erase(0, nl + 1);
      return true;
    }
    const ssize_t r = ::read(fd, tmp, sizeof(tmp));
    if (r <= 0) return false;
    buf.append(tmp, std::size_t(r));
  }
}
}  // namespace

int main(int argc, char** argv) {
  cli::Args args(argc, argv, {"help"});
  if (args.has("help") || args.positional.empty()) {
    std::cout << R"(openamp-ctl [--socket PATH] COMMAND
  status | telemetry | describe | get_graph | catalog | ports | lv2_list
  set_graph FILE.json
  set_param NODE PARAM VALUE
  bypass NODE on|off
  load NODE ASSET_PATH
  mute on|off
  watch [HZ]                   stream telemetry lines
  raw '{"cmd":"..."}'
)";
    return args.has("help") ? 0 : 2;
  }
  try {
    const auto& p = args.positional;
    json req;
    const std::string c = p[0];
    if (c == "raw") req = json::parse(p.at(1));
    else if (c == "set_graph") req = json{{"cmd", "set_graph"}, {"graph", cli::loadGraphFile(p.at(1))}};
    else if (c == "set_param") req = json{{"cmd", "set_param"}, {"node", p.at(1)}, {"param", p.at(2)}, {"value", std::stod(p.at(3))}};
    else if (c == "bypass") req = json{{"cmd", "set_bypass"}, {"node", p.at(1)}, {"bypass", p.at(2) == "on"}};
    else if (c == "load") req = json{{"cmd", "load_asset"}, {"node", p.at(1)}, {"asset", {{"path", p.at(2)}}}};
    else if (c == "mute") req = json{{"cmd", "mute"}, {"on", p.at(1) == "on"}};
    else if (c == "watch") req = json{{"cmd", "subscribe"}, {"telemetry_hz", p.size() > 1 ? std::stod(p[1]) : 2.0}};
    else req = json{{"cmd", c}};
    req["id"] = 1;
    const int fd = connectTo(args.get("socket", ControlServer::defaultSocketPath()));
    const std::string msg = req.dump() + "\n";
    if (::write(fd, msg.data(), msg.size()) != ssize_t(msg.size())) throw std::runtime_error("write failed");
    std::string buf, line;
    while (readLine(fd, buf, line)) {
      json r = json::parse(line);
      if (c == "watch") {
        if (r.contains("event")) {
          r["data"].erase("nodes");
          std::cout << r["data"].dump() << std::endl;
        }
        continue;
      }
      if (r.contains("event")) continue;
      std::cout << (r.value("ok", false) ? r["result"].dump(2) : r.dump(2)) << "\n";
      ::close(fd);
      return r.value("ok", false) ? 0 : 1;
    }
    return 1;
  } catch (const std::exception& e) {
    std::cerr << "openamp-ctl: " << e.what() << "\n";
    return 1;
  }
}
