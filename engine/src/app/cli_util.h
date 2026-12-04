#pragma once
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "json.hpp"

namespace openamp::cli {

using json = nlohmann::json;

// Minimal "--key value" / "--flag" parser.
struct Args {
  std::map<std::string, std::vector<std::string>> kv;
  std::vector<std::string> positional;
  Args(int argc, char** argv, const std::vector<std::string>& flags) {
    for (int i = 1; i < argc; ++i) {
      std::string a = argv[i];
      if (a.rfind("--", 0) == 0) {
        std::string key = a.substr(2), val;
        if (auto eq = key.find('='); eq != std::string::npos) {
          val = key.substr(eq + 1);
          key = key.substr(0, eq);
        } else if (std::find(flags.begin(), flags.end(), key) != flags.end()) {
          val = "1";
        } else if (i + 1 < argc) {
          val = argv[++i];
        }
        kv[key].push_back(val);
      } else {
        positional.push_back(a);
      }
    }
  }
  bool has(const std::string& k) const { return kv.count(k) > 0; }
  std::string get(const std::string& k, const std::string& def = "") const {
    auto it = kv.find(k);
    return it == kv.end() || it->second.empty() ? def : it->second.back();
  }
  double num(const std::string& k, double def) const { return has(k) ? std::stod(get(k)) : def; }
  std::vector<std::string> all(const std::string& k) const {
    auto it = kv.find(k);
    return it == kv.end() ? std::vector<std::string>{} : it->second;
  }
};

inline std::vector<std::string> splitComma(const std::string& s) {
  std::vector<std::string> out;
  std::stringstream ss(s);
  std::string item;
  while (std::getline(ss, item, ',')) out.push_back(item);
  return out;
}

// Expands ${VAR} using the environment and resolves relative asset paths against
// the graph file's directory.
inline std::string expand(const std::string& s, const std::filesystem::path& base) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '$' && i + 1 < s.size() && s[i + 1] == '{') {
      const auto end = s.find('}', i);
      if (end == std::string::npos) throw std::runtime_error("unterminated ${ in '" + s + "'");
      const std::string var = s.substr(i + 2, end - i - 2);
      const char* v = std::getenv(var.c_str());
      if (!v) throw std::runtime_error("environment variable " + var + " is not set (used in graph)");
      out += v;
      i = end;
    } else {
      out += s[i];
    }
  }
  std::filesystem::path p(out);
  if (!out.empty() && p.is_relative() && !base.empty()) p = base / p;
  return p.string();
}

inline json loadGraphFile(const std::string& path) {
  std::ifstream f(path);
  if (!f) throw std::runtime_error("cannot open graph file " + path);
  json g = json::parse(f);
  const auto base = std::filesystem::path(path).parent_path();
  for (auto& n : g["nodes"]) {
    if (n.contains("asset") && n["asset"].is_object() && n["asset"].contains("path"))
      n["asset"]["path"] = expand(n["asset"]["path"].get<std::string>(), base);
    else if (n.contains("asset") && n["asset"].is_string())
      n["asset"] = json{{"path", expand(n["asset"].get<std::string>(), base)}};
  }
  return g;
}

// "node.param=value" overrides applied to a graph JSON before it is built.
inline void applyOverrides(json& g, const std::vector<std::string>& sets) {
  for (const auto& s : sets) {
    const auto dot = s.find('.'), eq = s.find('=');
    if (dot == std::string::npos || eq == std::string::npos || eq < dot) throw std::runtime_error("bad --set " + s);
    const std::string node = s.substr(0, dot), param = s.substr(dot + 1, eq - dot - 1);
    const std::string val = s.substr(eq + 1);
    bool found = false;
    for (auto& n : g["nodes"])
      if (n.value("id", "") == node) {
        if (param == "bypass") n["bypass"] = (val == "1" || val == "true");
        else n["params"][param] = std::stod(val);
        found = true;
      }
    if (!found) throw std::runtime_error("--set: no node " + node);
  }
}

inline json passthroughGraph() {
  // meta.startup_default tells the control service it may replace this graph
  // with the user's last session.
  return json::parse(R"({
    "meta": {"name": "Passthrough", "startup_default": true},
    "nodes": [ {"id":"in","type":"input"}, {"id":"out","type":"output"} ],
    "edges": [ {"from":"in:0","to":"out:0"}, {"from":"in:0","to":"out:1"} ]
  })");
}

}  // namespace openamp::cli
