#include "backend/routing_memory.h"

#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iostream>

namespace openamp {

std::optional<std::vector<std::string>> RoutingMemory::find(const std::string& port) const {
  const auto it = ports.find(port);
  if (it == ports.end()) return std::nullopt;
  return it->second;
}

json RoutingMemory::toJson() const {
  json p = json::object();
  for (const auto& [k, v] : ports) p[k] = v;
  return json{{"version", 1}, {"ports", p}};
}

RoutingMemory RoutingMemory::fromJson(const json& j) {
  RoutingMemory m;
  if (!j.is_object() || !j.contains("ports") || !j["ports"].is_object()) return m;
  for (const auto& [k, v] : j["ports"].items()) {
    if (!v.is_array()) continue;
    std::vector<std::string> peers;
    for (const auto& p : v)
      if (p.is_string() && !p.get<std::string>().empty()) peers.push_back(p.get<std::string>());
    std::sort(peers.begin(), peers.end());
    peers.erase(std::unique(peers.begin(), peers.end()), peers.end());
    m.ports[k] = std::move(peers);
  }
  return m;
}

RoutingMemory RoutingMemory::load(const std::string& path) {
  std::ifstream f(path);
  if (!f) return {};
  try {
    return fromJson(json::parse(f));
  } catch (const std::exception& e) {
    std::cerr << "openamp-engine: ignoring unreadable routing memory " << path << ": " << e.what() << "\n";
    return {};
  }
}

bool RoutingMemory::save(const std::string& path) const {
  const std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::trunc);
    if (!f) return false;
    f << toJson().dump(2) << "\n";
    f.flush();
    if (!f) return false;
  }
  if (std::rename(tmp.c_str(), path.c_str()) != 0) {
    ::unlink(tmp.c_str());
    return false;
  }
  return true;
}

std::optional<std::vector<std::string>> rememberPort(const std::optional<std::vector<std::string>>& before,
                                                     std::vector<std::string> now,
                                                     const std::function<bool(const std::string&)>& exists) {
  std::sort(now.begin(), now.end());
  now.erase(std::unique(now.begin(), now.end()), now.end());
  if (!before) {
    if (now.empty()) return std::nullopt;
    return now;
  }
  std::vector<std::string> prev = *before;
  std::sort(prev.begin(), prev.end());
  const auto known = [&](const std::string& p) { return std::binary_search(prev.begin(), prev.end(), p); };
  if (!std::all_of(now.begin(), now.end(), known)) return now;  // re-routed
  std::vector<std::string> out;
  for (const auto& p : prev)
    if (std::binary_search(now.begin(), now.end(), p) || !exists(p)) out.push_back(p);
  return out;
}

}  // namespace openamp
