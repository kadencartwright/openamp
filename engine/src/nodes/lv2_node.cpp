#include "nodes/lv2_node.h"

#include <lilv/lilv.h>
#include <lv2/atom/atom.h>
#include <lv2/buf-size/buf-size.h>
#include <lv2/core/lv2.h>
#include <lv2/options/options.h>
#include <lv2/parameters/parameters.h>
#include <lv2/urid/urid.h>

#include <cstring>
#include <map>
#include <mutex>
#include <set>

namespace openamp {

namespace {

// Process-wide lilv world + URID map. Only touched from non-RT threads.
class Lv2Host {
 public:
  static Lv2Host& get() {
    static Lv2Host h;
    return h;
  }
  LilvWorld* world() { return world_; }
  const LilvPlugin* find(const std::string& uri) {
    LilvNode* u = lilv_new_uri(world_, uri.c_str());
    const LilvPlugin* p = lilv_plugins_get_by_uri(lilv_world_get_all_plugins(world_), u);
    lilv_node_free(u);
    return p;
  }
  LV2_URID map(const char* uri) {
    std::lock_guard lk(m_);
    auto it = ids_.find(uri);
    if (it != ids_.end()) return it->second;
    const LV2_URID id = LV2_URID(names_.size() + 1);
    names_.emplace_back(uri);
    ids_.emplace(names_.back(), id);
    return id;
  }
  const char* unmap(LV2_URID id) {
    std::lock_guard lk(m_);
    return id >= 1 && id <= names_.size() ? names_[id - 1].c_str() : nullptr;
  }
  LV2_URID_Map mapFeature{this, [](LV2_URID_Map_Handle h, const char* u) { return static_cast<Lv2Host*>(h)->map(u); }};
  LV2_URID_Unmap unmapFeature{this,
                              [](LV2_URID_Unmap_Handle h, LV2_URID id) { return static_cast<Lv2Host*>(h)->unmap(id); }};
  const std::set<std::string> supportedFeatures{LV2_URID__map,
                                                LV2_URID__unmap,
                                                LV2_OPTIONS__options,
                                                LV2_BUF_SIZE__boundedBlockLength,
                                                LV2_BUF_SIZE__fixedBlockLength,
                                                LV2_BUF_SIZE__powerOf2BlockLength,
                                                "http://lv2plug.in/ns/lv2core#isLive",
                                                "http://lv2plug.in/ns/lv2core#hardRTCapable",
                                                "http://lv2plug.in/ns/lv2core#inPlaceBroken"};

  struct Classes {
    LilvNode *audio, *control, *input, *output, *atom, *cv, *toggled, *integer, *enumeration, *optional;
  } c{};

 private:
  Lv2Host() {
    world_ = lilv_world_new();
    lilv_world_load_all(world_);  // honours LV2_PATH
    c.audio = lilv_new_uri(world_, LV2_CORE__AudioPort);
    c.control = lilv_new_uri(world_, LV2_CORE__ControlPort);
    c.input = lilv_new_uri(world_, LV2_CORE__InputPort);
    c.output = lilv_new_uri(world_, LV2_CORE__OutputPort);
    c.atom = lilv_new_uri(world_, LV2_ATOM__AtomPort);
    c.cv = lilv_new_uri(world_, LV2_CORE__CVPort);
    c.toggled = lilv_new_uri(world_, LV2_CORE__toggled);
    c.integer = lilv_new_uri(world_, LV2_CORE__integer);
    c.enumeration = lilv_new_uri(world_, LV2_CORE__enumeration);
    c.optional = lilv_new_uri(world_, LV2_CORE__connectionOptional);
  }
  LilvWorld* world_ = nullptr;
  std::mutex m_;
  std::map<std::string, LV2_URID> ids_;
  std::vector<std::string> names_;
};

std::string nodeStr(LilvNode* n) {
  std::string s = n ? lilv_node_as_string(n) : "";
  if (n) lilv_node_free(n);
  return s;
}

// Returns an empty string if supported, otherwise the reason.
std::string analyse(const LilvPlugin* p, Lv2Node::PortMap& pm, std::vector<ParamDesc>* params) {
  auto& H = Lv2Host::get();
  auto& c = H.c;
  std::string reason;
  LilvNodes* req = lilv_plugin_get_required_features(p);
  LILV_FOREACH(nodes, i, req) {
    const std::string f = lilv_node_as_uri(lilv_nodes_get(req, i));
    if (!H.supportedFeatures.count(f)) reason = "requires unsupported feature " + f;
  }
  lilv_nodes_free(req);
  const uint32_t np = lilv_plugin_get_num_ports(p);
  std::vector<float> mins(np), maxs(np), defs(np);
  lilv_plugin_get_port_ranges_float(p, mins.data(), maxs.data(), defs.data());
  for (uint32_t i = 0; i < np; ++i) {
    const LilvPort* port = lilv_plugin_get_port_by_index(p, i);
    const bool in = lilv_port_is_a(p, port, c.input), out = lilv_port_is_a(p, port, c.output);
    const bool optional = lilv_port_has_property(p, port, c.optional);
    if (lilv_port_is_a(p, port, c.audio)) {
      (in ? pm.audioIn : pm.audioOut).push_back(i);
    } else if (lilv_port_is_a(p, port, c.control)) {
      if (in) {
        pm.controlIn.push_back(i);
        if (params) {
          const std::string sym = lilv_node_as_string(lilv_port_get_symbol(p, port));
          const std::string name = nodeStr(lilv_port_get_name(p, port));
          float lo = std::isnan(mins[i]) ? 0.f : mins[i], hi = std::isnan(maxs[i]) ? 1.f : maxs[i];
          if (hi <= lo) hi = lo + 1.f;
          float d = std::isnan(defs[i]) ? lo : std::clamp(defs[i], lo, hi);
          ParamDesc pd = ParamDesc::cont(sym, name, "", lo, hi, d);
          if (lilv_port_has_property(p, port, c.toggled)) pd.kind = ParamDesc::Kind::Toggle;
          params->push_back(pd);
        }
      } else {
        pm.controlOut.push_back(i);
      }
    } else if (lilv_port_is_a(p, port, c.atom)) {
      (in ? pm.atomIn : pm.atomOut).push_back(i);
    } else if (optional) {
      pm.optionalUnconnected.push_back(i);
    } else {
      reason = "port " + std::to_string(i) + " has an unsupported type (e.g. CV)";
    }
    (void)out;
  }
  if (pm.audioIn.size() > kMaxChannels || pm.audioOut.size() > kMaxChannels) reason = "too many audio ports";
  if (pm.audioOut.empty()) reason = "no audio outputs";
  return reason;
}

}  // namespace

json lv2ListPlugins() {
  auto& H = Lv2Host::get();
  json out = json::array();
  const LilvPlugins* all = lilv_world_get_all_plugins(H.world());
  LILV_FOREACH(plugins, i, all) {
    const LilvPlugin* p = lilv_plugins_get(all, i);
    Lv2Node::PortMap pm;
    std::vector<ParamDesc> params;
    const std::string reason = analyse(p, pm, &params);
    json ps = json::array();
    for (auto& d : params) ps.push_back(d.toJson());
    const LilvPluginClass* cls = lilv_plugin_get_class(p);
    out.push_back(json{{"uri", lilv_node_as_uri(lilv_plugin_get_uri(p))},
                       {"name", nodeStr(lilv_plugin_get_name(p))},
                       {"class", cls ? lilv_node_as_string(lilv_plugin_class_get_label(cls)) : ""},
                       {"audio_in", pm.audioIn.size()},
                       {"audio_out", pm.audioOut.size()},
                       {"params", ps},
                       {"supported", reason.empty()},
                       {"reason", reason}});
  }
  return out;
}

Lv2Node::Lv2Node(std::string id, const std::string& uri)
    : Node(std::move(id), "lv2",
           [&] {
             const LilvPlugin* p = Lv2Host::get().find(uri);
             if (!p) throw NodeError("LV2 plugin not found: " + uri + " (check LV2_PATH)");
             PortMap pm;
             const std::string r = analyse(p, pm, nullptr);
             if (!r.empty()) throw NodeError("LV2 plugin " + uri + " unsupported: " + r);
             return int(pm.audioIn.size());
           }(),
           [&] {
             PortMap pm;
             analyse(Lv2Host::get().find(uri), pm, nullptr);
             return int(pm.audioOut.size());
           }(),
           [&] {
             PortMap pm;
             std::vector<ParamDesc> ps;
             analyse(Lv2Host::get().find(uri), pm, &ps);
             return ps;
           }()),
      uri_(uri) {
  plugin_ = Lv2Host::get().find(uri);
  analyse(plugin_, ports_, nullptr);
  controlValues_.resize(ports_.controlIn.size());
  controlOutValues_.resize(ports_.controlOut.size());
}

Lv2Node::~Lv2Node() {
  if (instance_) {
    if (active_) lilv_instance_deactivate(instance_);
    lilv_instance_free(instance_);
  }
}

void Lv2Node::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  auto& H = Lv2Host::get();
  if (instance_) {
    if (active_) lilv_instance_deactivate(instance_);
    lilv_instance_free(instance_);
    instance_ = nullptr;
    active_ = false;
  }
  blockLen_ = maxBlock;
  rate_ = float(sr);
  const LV2_URID tInt = H.map(LV2_ATOM__Int), tFloat = H.map(LV2_ATOM__Float);
  LV2_Options_Option opts[] = {
      {LV2_OPTIONS_INSTANCE, 0, H.map(LV2_BUF_SIZE__maxBlockLength), sizeof(int32_t), tInt, &blockLen_},
      {LV2_OPTIONS_INSTANCE, 0, H.map(LV2_BUF_SIZE__minBlockLength), sizeof(int32_t), tInt, &blockLen_},
      {LV2_OPTIONS_INSTANCE, 0, H.map(LV2_BUF_SIZE__nominalBlockLength), sizeof(int32_t), tInt, &blockLen_},
      {LV2_OPTIONS_INSTANCE, 0, H.map(LV2_PARAMETERS__sampleRate), sizeof(float), tFloat, &rate_},
      {LV2_OPTIONS_INSTANCE, 0, 0, 0, 0, nullptr}};
  LV2_Feature fMap{LV2_URID__map, &H.mapFeature}, fUnmap{LV2_URID__unmap, &H.unmapFeature},
      fOpts{LV2_OPTIONS__options, opts}, fBounded{LV2_BUF_SIZE__boundedBlockLength, nullptr},
      fFixed{LV2_BUF_SIZE__fixedBlockLength, nullptr}, fPow2{LV2_BUF_SIZE__powerOf2BlockLength, nullptr};
  const bool pow2 = (maxBlock & (maxBlock - 1)) == 0;
  const LV2_Feature* features[] = {&fMap, &fUnmap, &fOpts, &fBounded, &fFixed, pow2 ? &fPow2 : nullptr, nullptr};
  instance_ = lilv_plugin_instantiate(plugin_, sr, features);
  if (!instance_) throw NodeError("LV2 instantiate failed: " + uri_);
  zero_.resize(maxBlock);
  sink_.resize(maxBlock);
  for (std::size_t k = 0; k < ports_.controlIn.size(); ++k)
    lilv_instance_connect_port(instance_, ports_.controlIn[k], &controlValues_[k]);
  for (std::size_t k = 0; k < ports_.controlOut.size(); ++k)
    lilv_instance_connect_port(instance_, ports_.controlOut[k], &controlOutValues_[k]);
  atomBufs_.clear();
  const LV2_URID seq = H.map(LV2_ATOM__Sequence), chunk = H.map(LV2_ATOM__Chunk);
  (void)chunk;
  for (uint32_t idx : ports_.atomIn) {
    atomBufs_.emplace_back(1024, 0);
    auto* s = reinterpret_cast<LV2_Atom_Sequence*>(atomBufs_.back().data());
    s->atom.type = seq;
    s->atom.size = sizeof(LV2_Atom_Sequence_Body);
    lilv_instance_connect_port(instance_, idx, s);
  }
  for (uint32_t idx : ports_.atomOut) {
    atomBufs_.emplace_back(1024, 0);
    lilv_instance_connect_port(instance_, idx, atomBufs_.back().data());
  }
  for (uint32_t idx : ports_.optionalUnconnected) lilv_instance_connect_port(instance_, idx, nullptr);
  lilv_instance_activate(instance_);
  active_ = true;
}

json Lv2Node::info() const { return json{{"uri", uri_}, {"name", nodeStr(lilv_plugin_get_name(plugin_))}}; }

void Lv2Node::process(const float* const* in, float* const* out, int n) noexcept {
  if (!instance_) {
    for (int c = 0; c < numOutputs(); ++c) std::memset(out[c], 0, sizeof(float) * n);
    return;
  }
  for (std::size_t k = 0; k < controlValues_.size(); ++k) controlValues_[k] = param(int(k));
  for (std::size_t k = 0; k < ports_.audioIn.size(); ++k)
    lilv_instance_connect_port(instance_, ports_.audioIn[k], const_cast<float*>(in[k] ? in[k] : zero_.data()));
  for (std::size_t k = 0; k < ports_.audioOut.size(); ++k) lilv_instance_connect_port(instance_, ports_.audioOut[k], out[k]);
  // Reset atom buffers: inputs are empty sequences, outputs advertise their capacity.
  std::size_t b = 0;
  for (std::size_t k = 0; k < ports_.atomIn.size(); ++k, ++b) {
    auto* s = reinterpret_cast<LV2_Atom_Sequence*>(atomBufs_[b].data());
    s->atom.size = sizeof(LV2_Atom_Sequence_Body);
  }
  for (std::size_t k = 0; k < ports_.atomOut.size(); ++k, ++b) {
    auto* a = reinterpret_cast<LV2_Atom*>(atomBufs_[b].data());
    a->size = uint32_t(atomBufs_[b].size() * sizeof(uint64_t) - sizeof(LV2_Atom));
    a->type = 0;
  }
  lilv_instance_run(instance_, uint32_t(n));
}

}  // namespace openamp
