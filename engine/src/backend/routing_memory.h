// Remembers what each engine port (in_1, out_2, midi_in, ...) was last
// connected to, whoever made the connection (the UI, qpwgraph, pw-link), so the
// routing survives restarts, reboots and re-plugging. The configured
// --connect-* specs only apply to a port that has never been routed.
#pragma once
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "node.h"  // json

namespace openamp {

struct RoutingMemory {
  // Engine port short name -> the other ports it was connected to (sorted).
  // A port that is absent has never been routed; an empty list means it was
  // deliberately left unconnected.
  std::map<std::string, std::vector<std::string>> ports;

  std::optional<std::vector<std::string>> find(const std::string& port) const;
  // Missing or unreadable file: nothing remembered (with a note on stderr if
  // the file exists but cannot be parsed).
  static RoutingMemory load(const std::string& path);
  // Atomic replace (write a temp file, then rename). False on failure.
  bool save(const std::string& path) const;
  json toJson() const;
  static RoutingMemory fromJson(const json& j);
};

// One engine port's new memory, from what it is connected to now.
//   - Never routed and still unconnected: stays unrouted (the configured
//     default keeps applying, e.g. until the interface is plugged in).
//   - Remembered peers that no longer exist (their device is unplugged) are
//     kept, so plugging it back in restores the routing...
//   - ...unless the port is now connected to something new: the user
//     re-routed it, and the new connections are what is remembered.
//   - Remembered peers that still exist but are no longer connected were
//     disconnected on purpose and are dropped.
std::optional<std::vector<std::string>> rememberPort(const std::optional<std::vector<std::string>>& before,
                                                     std::vector<std::string> now,
                                                     const std::function<bool(const std::string&)>& exists);

}  // namespace openamp
