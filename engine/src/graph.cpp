#include "graph.h"

#include <cmath>

#include <algorithm>
#include <cstring>
#include <queue>
#include <regex>
#include <set>

#include "engine.h"
#include "node_factory.h"

namespace openamp {

namespace {
void parseEndpoint(const json& v, std::string& id, int& port) {
  if (v.is_string()) {
    const std::string s = v.get<std::string>();
    const auto colon = s.rfind(':');
    if (colon == std::string::npos) {
      id = s;
      port = 0;
    } else {
      id = s.substr(0, colon);
      try {
        port = std::stoi(s.substr(colon + 1));
      } catch (...) {
        throw GraphError("bad port in endpoint '" + s + "'");
      }
    }
  } else if (v.is_object()) {
    id = v.value("node", "");
    port = v.value("port", 0);
  } else {
    throw GraphError("edge endpoint must be \"node:port\"");
  }
  if (id.empty() || port < 0) throw GraphError("invalid edge endpoint");
}

const std::regex kIdRe("^[A-Za-z0-9_.-]{1,64}$");
}  // namespace

// ------------------------------------------------------------------ spec
GraphSpec GraphSpec::parse(const json& j) {
  if (!j.is_object()) throw GraphError("graph must be a JSON object");
  GraphSpec g;
  if (!j.contains("nodes") || !j["nodes"].is_array()) throw GraphError("graph.nodes must be an array");
  std::set<std::string> ids;
  for (const auto& n : j["nodes"]) {
    NodeSpec ns;
    ns.id = n.value("id", "");
    ns.type = n.value("type", "");
    if (!std::regex_match(ns.id, kIdRe)) throw GraphError("invalid node id '" + ns.id + "'");
    if (!ids.insert(ns.id).second) throw GraphError("duplicate node id '" + ns.id + "'");
    if (ns.type.empty()) throw GraphError("node '" + ns.id + "' has no type");
    if (n.contains("config") && n["config"].is_object()) ns.config = n["config"];
    if (n.contains("asset")) ns.asset = n["asset"];
    if (ns.asset.is_string()) ns.asset = json{{"path", ns.asset}};
    if (n.contains("params")) {
      if (!n["params"].is_object()) throw GraphError("node '" + ns.id + "': params must be an object");
      for (auto it = n["params"].begin(); it != n["params"].end(); ++it) {
        if (!it.value().is_number()) throw GraphError("node '" + ns.id + "': param '" + it.key() + "' must be a number");
        ns.params[it.key()] = it.value().get<float>();
      }
    }
    ns.bypass = n.value("bypass", false);
    if (n.contains("ui") && n["ui"].is_object()) ns.ui = n["ui"];
    g.nodes.push_back(std::move(ns));
  }
  int inputs = 0, outputs = 0;
  for (const auto& n : g.nodes) {
    inputs += n.type == "input";
    outputs += n.type == "output";
  }
  if (inputs != 1 || outputs != 1) throw GraphError("graph needs exactly one 'input' and one 'output' node");
  if (j.contains("edges")) {
    if (!j["edges"].is_array()) throw GraphError("graph.edges must be an array");
    for (const auto& e : j["edges"]) {
      EdgeSpec es;
      parseEndpoint(e.value("from", json()), es.from, es.fromPort);
      parseEndpoint(e.value("to", json()), es.to, es.toPort);
      es.gainDb = e.value("gain_db", 0.f);
      if (!ids.count(es.from) || !ids.count(es.to))
        throw GraphError("edge references unknown node: " + es.from + " -> " + es.to);
      g.edges.push_back(es);
    }
  }
  if (j.contains("meta") && j["meta"].is_object()) g.meta = j["meta"];
  return g;
}

json GraphSpec::toJson() const {
  json ns = json::array(), es = json::array();
  for (const auto& n : nodes) {
    json p = json::object();
    for (const auto& [k, v] : n.params) p[k] = v;
    ns.push_back(json{{"id", n.id}, {"type", n.type}, {"config", n.config}, {"asset", n.asset},
                      {"params", p}, {"bypass", n.bypass}, {"ui", n.ui}});
  }
  for (const auto& e : edges) {
    json ej{{"from", e.from + ":" + std::to_string(e.fromPort)}, {"to", e.to + ":" + std::to_string(e.toPort)}};
    if (e.gainDb != 0.f) ej["gain_db"] = e.gainDb;
    es.push_back(ej);
  }
  return json{{"nodes", ns}, {"edges", es}, {"meta", meta}};
}

const NodeSpec* GraphSpec::find(const std::string& id) const {
  for (const auto& n : nodes)
    if (n.id == id) return &n;
  return nullptr;
}

// ------------------------------------------------------------------ compile
std::unique_ptr<CompiledGraph> compileGraph(const GraphSpec& spec,
                                            const std::map<std::string, std::shared_ptr<Node>>& nodes, int block,
                                            double sampleRate, std::uint64_t generation) {
  auto g = std::make_unique<CompiledGraph>();
  g->block_ = block;
  g->generation_ = generation;

  // Port range checks.
  for (const auto& e : spec.edges) {
    const auto& from = nodes.at(e.from);
    const auto& to = nodes.at(e.to);
    if (e.fromPort >= from->numOutputs())
      throw GraphError("edge " + e.from + ":" + std::to_string(e.fromPort) + " -> " + e.to + ": '" + e.from + "' has " +
                       std::to_string(from->numOutputs()) + " output(s)");
    if (e.toPort >= to->numInputs())
      throw GraphError("edge " + e.from + " -> " + e.to + ":" + std::to_string(e.toPort) + ": '" + e.to + "' has " +
                       std::to_string(to->numInputs()) + " input(s)");
  }

  // Topological order (Kahn). Ties keep spec order for deterministic plans.
  std::map<std::string, int> indeg;
  std::map<std::string, std::vector<std::string>> succ;
  for (const auto& n : spec.nodes) indeg[n.id] = 0;
  std::set<std::pair<std::string, std::string>> seen;
  for (const auto& e : spec.edges) {
    if (e.from == e.to) throw GraphError("self-loop on node '" + e.from + "'");
    if (seen.insert({e.from, e.to}).second) {
      succ[e.from].push_back(e.to);
      indeg[e.to]++;
    }
  }
  std::vector<std::string> order;
  std::vector<std::string> ready;
  for (const auto& n : spec.nodes)
    if (indeg[n.id] == 0) ready.push_back(n.id);
  while (!ready.empty()) {
    // pick the earliest in spec order
    auto best = ready.begin();
    for (auto it = ready.begin(); it != ready.end(); ++it) {
      auto pos = [&](const std::string& id) {
        for (std::size_t i = 0; i < spec.nodes.size(); ++i)
          if (spec.nodes[i].id == id) return i;
        return spec.nodes.size();
      };
      if (pos(*it) < pos(*best)) best = it;
    }
    const std::string id = *best;
    ready.erase(best);
    order.push_back(id);
    for (const auto& s : succ[id])
      if (--indeg[s] == 0) ready.push_back(s);
  }
  if (order.size() != spec.nodes.size()) throw GraphError("graph contains a cycle (feedback loops are not supported)");

  // Count buffers: one per node output channel, one per mixed input, one zero buffer.
  struct InSrc {
    std::string node;
    int port;
    float gain;
  };
  std::map<std::pair<std::string, int>, std::vector<InSrc>> inputs;
  for (const auto& e : spec.edges) inputs[{e.to, e.toPort}].push_back({e.from, e.fromPort, dbToGain(e.gainDb)});
  std::size_t nbufs = 1;
  for (const auto& id : order) {
    const auto& n = nodes.at(id);
    nbufs += std::size_t(n->numOutputs());
    for (int c = 0; c < n->numInputs(); ++c) {
      auto it = inputs.find({id, c});
      if (it != inputs.end() && (it->second.size() > 1 || it->second[0].gain != 1.f)) ++nbufs;
    }
  }
  g->pool_.resize(nbufs * std::size_t(block));
  std::size_t next = 1;
  auto alloc = [&]() { return g->pool_.data() + (next++) * std::size_t(block); };
  const float* zero = g->pool_.data();

  std::map<std::pair<std::string, int>, float*> outBuf;
  for (const auto& id : order) {
    const auto& n = nodes.at(id);
    CompiledGraph::Step st;
    st.node = n.get();
    st.nIn = n->numInputs();
    st.nOut = n->numOutputs();
    st.bypassable = n->bypassable();
    st.bypassMix = (st.bypassable && n->bypass.load()) ? 1.f : 0.f;
    st.bypassStep = float(block) / float(sampleRate * 0.010);  // 10 ms bypass crossfade
    st.midi = n->acceptsMidi();
    st.notesOff = st.bypassMix >= 1.f;
    st.quietLimit = std::max(1, int(0.25 * sampleRate / double(block)));
    st.quietBlocks = st.notesOff ? st.quietLimit : 0;
    for (int c = 0; c < st.nIn; ++c) {
      auto it = inputs.find({id, c});
      if (it == inputs.end()) {
        st.in[c] = zero;
      } else if (it->second.size() == 1 && it->second[0].gain == 1.f) {
        st.in[c] = outBuf.at({it->second[0].node, it->second[0].port});
      } else {
        CompiledGraph::Sum sum;
        sum.dst = alloc();
        for (const auto& s : it->second) sum.srcs.push_back({outBuf.at({s.node, s.port}), s.gain});
        st.in[c] = sum.dst;
        st.sums.push_back(std::move(sum));
      }
    }
    for (int c = 0; c < st.nOut; ++c) {
      st.out[c] = alloc();
      outBuf[{id, c}] = st.out[c];
    }
    if (n->type() == "input")
      for (int c = 0; c < st.nOut; ++c) g->inputBufs_.push_back(st.out[c]);
    if (n->type() == "output")
      for (int c = 0; c < st.nOut; ++c) g->outputBufs_.push_back(st.out[c]);
    g->steps_.push_back(std::move(st));
    g->keepAlive_.push_back(n);
  }
  return g;
}

void CompiledGraph::endPeriod(bool overran) noexcept {
  Node* slowest = nullptr;
  for (auto& st : steps_) {
    if (overran && (!slowest || st.node->dsp.periodNs > slowest->dsp.periodNs)) slowest = st.node;
  }
  if (slowest && slowest->dsp.periodNs > 0) slowest->dsp.overruns.fetch_add(1, std::memory_order_relaxed);
  for (auto& st : steps_) st.node->dsp.periodNs = 0;
}

void CompiledGraph::process(int n, const MidiEvent* ev, int count) noexcept {
  for (auto& st : steps_) {
    for (auto& s : st.sums) {
      float* d = s.dst;
      const auto& first = s.srcs[0];
      for (int i = 0; i < n; ++i) d[i] = first.buf[i] * first.gain;
      for (std::size_t k = 1; k < s.srcs.size(); ++k) {
        const float* b = s.srcs[k].buf;
        const float gk = s.srcs[k].gain;
        for (int i = 0; i < n; ++i) d[i] += b[i] * gk;
      }
    }
    const float target = (st.bypassable && st.node->bypass.load(std::memory_order_relaxed)) ? 1.f : 0.f;
    const float m0 = st.bypassMix;
    float m1 = m0;
    if (m0 < target) m1 = std::min(target, m0 + st.bypassStep);
    if (m0 > target) m1 = std::max(target, m0 - st.bypassStep);
    st.bypassMix = m1;
    if (st.midi) {
      // An instrument switched off (a scene change) hears no more notes and
      // lets the ones it is playing ring out (their release, sustain), like
      // lifting your hands; once its output has been silent for ~0.25 s it is
      // no longer run. No crossfade: it has no input to pass on.
      if (target >= 1.f && !st.notesOff) {
        st.node->allNotesOff();
        st.notesOff = true;
        st.quietBlocks = 0;
      } else if (target < 1.f) {
        st.notesOff = false;
        st.quietBlocks = 0;
      }
      if (st.notesOff && st.quietBlocks >= st.quietLimit) {
        for (int c = 0; c < st.nOut; ++c) std::memset(st.out[c], 0, sizeof(float) * n);
      } else {
        const std::uint64_t t0 = monotonicNanos();
        st.node->midi(ev, st.notesOff ? 0 : count);
        st.node->process(st.in.data(), st.out.data(), n);
        st.node->dsp.add(monotonicNanos() - t0);
        if (st.notesOff) {
          float pk = 0.f;
          for (int c = 0; c < st.nOut; ++c)
            for (int i = 0; i < n; ++i) pk = std::max(pk, std::fabs(st.out[c][i]));
          st.quietBlocks = pk < 1e-5f ? st.quietBlocks + 1 : 0;
        }
      }
      for (int c = 0; c < st.nOut; ++c) {
        float* o = st.out[c];
        bool bad = false;
        for (int i = 0; i < n; ++i)
          if (!std::isfinite(o[i])) {
            o[i] = 0.f;
            bad = true;
          }
        if (bad) st.node->nonFinite.fetch_add(1, std::memory_order_relaxed);
        st.node->outMeters[c].update(o, n);
      }
      continue;
    }

    auto dry = [&](int c) noexcept -> const float* {
      if (st.nIn == 0) return nullptr;
      return st.in[std::min(c, st.nIn - 1)];
    };
    if (m0 >= 1.f && m1 >= 1.f) {
      for (int c = 0; c < st.nOut; ++c) {
        const float* d = dry(c);
        if (d)
          std::memcpy(st.out[c], d, sizeof(float) * n);
        else
          std::memset(st.out[c], 0, sizeof(float) * n);
      }
    } else {
      const std::uint64_t t0 = monotonicNanos();
      st.node->process(st.in.data(), st.out.data(), n);
      st.node->dsp.add(monotonicNanos() - t0);
      if (m0 > 0.f || m1 > 0.f) {
        const float step = (m1 - m0) / float(n);
        for (int c = 0; c < st.nOut; ++c) {
          const float* d = dry(c);
          float* o = st.out[c];
          float m = m0;
          for (int i = 0; i < n; ++i, m += step) o[i] = o[i] * (1.f - m) + (d ? d[i] : 0.f) * m;
        }
      }
    }
    // NaN/Inf containment: a misbehaving model/plugin must not poison the
    // feedback state of everything downstream (delay/reverb lines, DC blocker)
    // or reach the DAC. Bad samples become silence and are counted.
    for (int c = 0; c < st.nOut; ++c) {
      float* o = st.out[c];
      bool bad = false;
      for (int i = 0; i < n; ++i)
        if (!std::isfinite(o[i])) {
          o[i] = 0.f;
          bad = true;
        }
      if (bad) st.node->nonFinite.fetch_add(1, std::memory_order_relaxed);
      st.node->outMeters[c].update(o, n);
    }
  }
}

// ------------------------------------------------------------------ manager
GraphManager::GraphManager(Engine& engine) : engine_(engine) {}

GraphManager::Result GraphManager::apply(const json& j, bool lenientAssets) {
  GraphSpec spec = GraphSpec::parse(j);
  std::lock_guard lk(applyMutex_);
  return applyLocked(spec, false, engine_.blockSize(), lenientAssets);
}

GraphManager::Result GraphManager::rebuild(int newBlockSize) {
  if (!validBlockSize(newBlockSize))
    throw GraphError("unsupported block size " + std::to_string(newBlockSize) + " (16..4096, a multiple of 16)");
  std::lock_guard lk(applyMutex_);
  GraphSpec current;
  {
    std::lock_guard lk2(mutex_);
    current = liveSpecLocked();  // keep live tweaks and loaded models/IRs
  }
  Result r = applyLocked(current, true, newBlockSize, true);
  engine_.setBlockSize(newBlockSize);  // only once a plan for it exists
  return r;
}

GraphManager::Result GraphManager::applyLocked(const GraphSpec& specIn, bool forceNew, int block, bool lenientAssets) {
  GraphSpec spec = specIn;
  Result r;
  const double sr = engine_.sampleRate();
  std::map<std::string, std::shared_ptr<Node>> next;
  std::vector<std::pair<std::shared_ptr<Node>, json>> liveAssetChanges;
  // Reused nodes are live in the running plan: their params/bypass change only
  // after everything that can fail (creation, asset loads, compile) succeeded.
  std::vector<std::pair<std::shared_ptr<Node>, const NodeSpec*>> deferredParams;

  auto applyParams = [&](Node& n, const NodeSpec& ns) {
    // A plugin preset first: it sets the plugin's other params, which the
    // spec's own values (tweaks on top of the preset) then override.
    if (auto it = ns.params.find("lv2_preset"); it != ns.params.end()) n.setParam(it->first, it->second);
    for (const auto& [k, v] : ns.params)
      if (k != "lv2_preset" && !n.setParam(k, v))
        r.warnings.push_back("node '" + ns.id + "': unknown param '" + k + "' ignored");
    n.bypass.store(ns.bypass && n.bypassable());
  };

  for (auto& ns : spec.nodes) {
    json cfg = ns.config;
    if (ns.type == "input") cfg["channels"] = engine_.numInputs();
    if (ns.type == "output") cfg["channels"] = engine_.numOutputs();
    const json norm = normalizeConfig(ns.type, cfg);
    ns.config = norm;
    auto it = registry_.find(ns.id);
    if (!forceNew && it != registry_.end() && it->second->type() == ns.type && it->second->structuralConfig() == norm) {
      auto n = it->second;
      deferredParams.emplace_back(n, &ns);
      const json cur = n->asset();
      if (cur != ns.asset && !(cur.is_null() && ns.asset.is_null())) liveAssetChanges.emplace_back(n, ns.asset);
      next[ns.id] = n;
      r.reused.push_back(ns.id);
    } else {
      std::shared_ptr<Node> n;
      try {
        n = createNode(ns.id, ns.type, cfg);
        applyParams(*n, ns);
        n->prepare(sr, block);
        if (!ns.asset.is_null()) {
          try {
            n->loadAsset(ns.asset);
          } catch (const std::exception& e) {
            if (!lenientAssets) throw;
            r.warnings.push_back("node '" + ns.id + "': asset not loaded: " + e.what());
            r.failedAssets.push_back(ns.id);
            ns.asset = json();
          }
        }
      } catch (const std::exception& e) {
        throw GraphError("node '" + ns.id + "': " + e.what());
      }
      next[ns.id] = n;
      r.created.push_back(ns.id);
    }
  }

  auto compiled = compileGraph(spec, next, block, sr, generation_ + 1);
  ++generation_;
  for (auto& [n, ns] : deferredParams) applyParams(*n, *ns);

  for (auto& [n, asset] : liveAssetChanges) {
    try {
      n->loadAsset(asset);
    } catch (const std::exception& e) {
      r.warnings.push_back("node '" + n->id() + "': asset not changed: " + e.what());
      r.failedAssets.push_back(n->id());
      for (auto& ns : spec.nodes)
        if (ns.id == n->id()) ns.asset = n->asset();
    }
  }

  engine_.submit(std::move(compiled));
  {
    std::lock_guard lk(mutex_);
    registry_ = std::move(next);  // dropped nodes stay alive in the old plan until it retires
    spec_ = std::move(spec);
  }
  r.generation = generation_;
  return r;
}

std::shared_ptr<Node> GraphManager::node(const std::string& id) {
  std::lock_guard lk(mutex_);
  auto it = registry_.find(id);
  return it == registry_.end() ? nullptr : it->second;
}

std::vector<std::shared_ptr<Node>> GraphManager::nodes() {
  std::lock_guard lk(mutex_);
  std::vector<std::shared_ptr<Node>> out;
  for (const auto& ns : spec_.nodes) {
    auto it = registry_.find(ns.id);
    if (it != registry_.end()) out.push_back(it->second);
  }
  return out;
}

GraphSpec GraphManager::liveSpecLocked() const {
  // The applied spec with live parameter values, bypass and assets (which the
  // control socket changes without a new spec) folded back in.
  GraphSpec s = spec_;
  for (auto& ns : s.nodes) {
    auto it = registry_.find(ns.id);
    if (it == registry_.end()) continue;
    for (const auto& p : it->second->params()) ns.params[p.id] = it->second->param(it->second->paramIndex(p.id));
    ns.bypass = it->second->bypass.load();
    ns.asset = it->second->asset();
  }
  return s;
}

json GraphManager::spec() {
  std::lock_guard lk(mutex_);
  return liveSpecLocked().toJson();
}

json GraphManager::describe() {
  std::lock_guard lk(mutex_);
  json nodes = json::array();
  for (const auto& ns : spec_.nodes) {
    auto it = registry_.find(ns.id);
    if (it == registry_.end()) continue;
    json d = it->second->describe();
    d["ui"] = ns.ui;
    nodes.push_back(std::move(d));
  }
  return json{{"generation", generation_}, {"nodes", nodes}, {"edges", spec_.toJson()["edges"]}, {"meta", spec_.meta}};
}

void GraphManager::collectGarbage() {
  std::lock_guard lk(mutex_);
  for (auto& [id, n] : registry_) n->collectGarbage();
}

}  // namespace openamp
