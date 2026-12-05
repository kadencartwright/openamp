#include "nodes/lv2_node.h"

#include <cmath>

#include <lilv/lilv.h>
#include <lv2/atom/atom.h>
#include <lv2/atom/forge.h>
#include <lv2/atom/util.h>
#include <lv2/patch/patch.h>
#include <lv2/resize-port/resize-port.h>
#include <lv2/buf-size/buf-size.h>
#include <lv2/midi/midi.h>
#include <lv2/presets/presets.h>
#include <lv2/worker/worker.h>
#include <lv2/core/lv2.h>
#include <lv2/options/options.h>
#include <lv2/parameters/parameters.h>
#include <lv2/urid/urid.h>

#include <semaphore.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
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
                                                LV2_WORKER__schedule,
                                                LV2_BUF_SIZE__boundedBlockLength,
                                                LV2_BUF_SIZE__fixedBlockLength,
                                                LV2_BUF_SIZE__powerOf2BlockLength,
                                                "http://lv2plug.in/ns/lv2core#isLive",
                                                "http://lv2plug.in/ns/lv2core#hardRTCapable",
                                                "http://lv2plug.in/ns/lv2core#inPlaceBroken"};

  struct Classes {
    LilvNode *audio, *control, *input, *output, *atom, *cv, *toggled, *integer, *enumeration, *optional, *midiEvent,
        *preset, *minimumSize, *writable, *range, *path, *label, *scalePoint, *value;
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
    c.midiEvent = lilv_new_uri(world_, LV2_MIDI__MidiEvent);
    c.preset = lilv_new_uri(world_, LV2_PRESETS__Preset);
    c.minimumSize = lilv_new_uri(world_, LV2_RESIZE_PORT__minimumSize);
    c.writable = lilv_new_uri(world_, LV2_PATCH__writable);
    c.range = lilv_new_uri(world_, "http://www.w3.org/2000/01/rdf-schema#range");
    c.path = lilv_new_uri(world_, LV2_ATOM__Path);
    c.label = lilv_new_uri(world_, "http://www.w3.org/2000/01/rdf-schema#label");
    c.scalePoint = lilv_new_uri(world_, LV2_CORE__scalePoint);
    c.value = lilv_new_uri(world_, "http://www.w3.org/1999/02/22-rdf-syntax-ns#value");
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
          std::vector<float> values;
          if (lilv_port_has_property(p, port, c.toggled)) {
            pd.kind = ParamDesc::Kind::Toggle;
          } else if (lilv_port_has_property(p, port, c.enumeration)) {
            // A list of named values (e.g. "64 voices"): a choice; the
            // plugin gets the value, the UI the index.
            std::vector<std::pair<float, std::string>> pts;
            // Read directly: lilv's own scale points skip a point whose label
            // comes in several languages (sfizz's do).
            if (LilvNodes* sp = lilv_port_get_value(p, port, c.scalePoint)) {
              LILV_FOREACH(nodes, k, sp) {
                const LilvNode* pt = lilv_nodes_get(sp, k);
                LilvNode* v = lilv_world_get(H.world(), pt, c.value, nullptr);
                LilvNode* l = lilv_world_get(H.world(), pt, c.label, nullptr);
                if (v && l && (lilv_node_is_float(v) || lilv_node_is_int(v)))
                  pts.emplace_back(lilv_node_as_float(v), lilv_node_as_string(l));
                if (v) lilv_node_free(v);
                if (l) lilv_node_free(l);
              }
              lilv_nodes_free(sp);
            }
            if (!pts.empty()) {
              std::sort(pts.begin(), pts.end());
              std::vector<std::string> labels;
              std::size_t def = 0;
              for (std::size_t k = 0; k < pts.size(); ++k) {
                labels.push_back(pts[k].second);
                values.push_back(pts[k].first);
                if (std::fabs(pts[k].first - d) < std::fabs(pts[def].first - d)) def = k;
              }
              pd = ParamDesc::choice(sym, name, labels, int(def));
            }
          }
          params->push_back(pd);
          pm.choiceValues.push_back(std::move(values));
        }
      } else {
        pm.controlOut.push_back(i);
        pm.controlOutSymbols.emplace_back(lilv_node_as_string(lilv_port_get_symbol(p, port)));
      }
    } else if (lilv_port_is_a(p, port, c.atom)) {
      if (in && pm.midiIn < 0 && lilv_port_supports_event(p, port, c.midiEvent)) pm.midiIn = int(pm.atomIn.size());
      (in ? pm.atomIn : pm.atomOut).push_back(i);
      // At least 32 KiB (hundreds of MIDI events per block), or what the plugin asks for.
      std::size_t bytes = 32768;
      if (LilvNodes* ms = lilv_port_get_value(p, port, c.minimumSize)) {
        if (lilv_nodes_size(ms) > 0) bytes = std::max<std::size_t>(bytes, std::size_t(lilv_node_as_int(lilv_nodes_get_first(ms))));
        lilv_nodes_free(ms);
      }
      (in ? pm.atomInBytes : pm.atomOutBytes).push_back(std::min<std::size_t>(bytes, 1u << 22));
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

// Everything a node for this plugin needs: ports, params (the plugin's
// controls, then the MIDI zone for an instrument, then Preset if it has any),
// and its presets' control values.
Lv2Node::Desc describePlugin(const std::string& uri) {
  auto& H = Lv2Host::get();
  Lv2Node::Desc d;
  d.plugin = H.find(uri);
  if (!d.plugin) throw NodeError("LV2 plugin not found: " + uri + " (check LV2_PATH)");
  const std::string r = analyse(d.plugin, d.ports, &d.params);
  if (!r.empty()) throw NodeError("LV2 plugin " + uri + " unsupported: " + r);
  const int nControl = int(d.params.size());
  // Files the plugin can be told to load (patch:writable parameters of type
  // atom:Path, e.g. sfizz's SFZ file). The one whose URI names "sfz" first.
  if (LilvNodes* w = lilv_world_find_nodes(H.world(), lilv_plugin_get_uri(d.plugin), H.c.writable, nullptr)) {
    LILV_FOREACH(nodes, i, w) {
      const LilvNode* prm = lilv_nodes_get(w, i);
      if (!lilv_world_ask(H.world(), prm, H.c.range, H.c.path)) continue;
      LilvNode* lab = lilv_world_get(H.world(), prm, H.c.label, nullptr);
      d.files.push_back({lilv_node_as_uri(prm), lab ? lilv_node_as_string(lab) : "File"});
      if (lab) lilv_node_free(lab);
    }
    lilv_nodes_free(w);
    // The instrument file first: one whose label or name says SFZ (sfizz
    // also takes a Scala tuning file).
    auto rank = [](const std::pair<std::string, std::string>& f) {
      std::string name = f.first.substr(f.first.find_last_of("#:/") + 1) + " " + f.second;
      for (auto& ch : name) ch = char(std::tolower(static_cast<unsigned char>(ch)));
      return name.find("sfz") != std::string::npos ? 0 : name.find("tuning") != std::string::npos ? 2 : 1;
    };
    std::stable_sort(d.files.begin(), d.files.end(), [&](const auto& a, const auto& b) { return rank(a) < rank(b); });
  }
  if (d.ports.midiIn >= 0) {
    // Instruments: a level of their own (mixing a piano under a pad), then
    // the keyboard zone.
    d.levelParam = int(d.params.size());
    d.params.push_back(ParamDesc::cont("level_db", "Level", "dB", -40.f, 12.f, 0.f));
    d.zoneParam = int(d.params.size());
    MidiZone::addParams(d.params);
  }
  LilvNodes* related = lilv_plugin_get_related(d.plugin, H.c.preset);
  const LV2_URID tFloat = H.map(LV2_ATOM__Float), tDouble = H.map(LV2_ATOM__Double), tInt = H.map(LV2_ATOM__Int),
                 tLong = H.map(LV2_ATOM__Long), tBool = H.map(LV2_ATOM__Bool);
  LILV_FOREACH(nodes, i, related) {
    const LilvNode* pr = lilv_nodes_get(related, i);
    lilv_world_load_resource(H.world(), pr);
    LilvState* st = lilv_state_new_from_world(H.world(), &H.mapFeature, pr);
    if (!st) continue;
    Lv2Node::Preset preset;
    const char* label = lilv_state_get_label(st);
    preset.label = label && *label ? label : lilv_node_as_uri(pr);
    struct Ctx {
      const std::vector<ParamDesc>* params;
      const std::vector<std::vector<float>>* choiceValues;
      int nControl;
      Lv2Node::Preset* out;
      LV2_URID f, d, i, l, b;
    } ctx{&d.params, &d.ports.choiceValues, nControl, &preset, tFloat, tDouble, tInt, tLong, tBool};
    lilv_state_emit_port_values(
        st,
        [](const char* sym, void* ud, const void* value, uint32_t size, uint32_t type) {
          auto* c = static_cast<Ctx*>(ud);
          float v;
          if (type == c->f && size == sizeof(float)) v = *static_cast<const float*>(value);
          else if (type == c->d && size == sizeof(double)) v = float(*static_cast<const double*>(value));
          else if ((type == c->i || type == c->b) && size == sizeof(int32_t)) v = float(*static_cast<const int32_t*>(value));
          else if (type == c->l && size == sizeof(int64_t)) v = float(*static_cast<const int64_t*>(value));
          else return;
          for (int k = 0; k < c->nControl; ++k) {
            if ((*c->params)[std::size_t(k)].id != sym) continue;
            const auto& vals = (*c->choiceValues)[std::size_t(k)];
            if (!vals.empty()) {  // a value of a list: its index
              std::size_t best = 0;
              for (std::size_t j = 0; j < vals.size(); ++j)
                if (std::fabs(vals[j] - v) < std::fabs(vals[best] - v)) best = j;
              v = float(best);
            }
            c->out->values.emplace_back(k, v);
          }
        },
        &ctx);
    lilv_state_free(st);
    if (!preset.values.empty()) d.presets.push_back(std::move(preset));
  }
  lilv_nodes_free(related);
  std::sort(d.presets.begin(), d.presets.end(), [](const auto& a, const auto& b) { return a.label < b.label; });
  if (!d.presets.empty()) {
    std::vector<std::string> labels{"(plugin default)"};
    for (const auto& p : d.presets) labels.push_back(p.label);
    d.presetParam = int(d.params.size());
    d.params.push_back(ParamDesc::choice("lv2_preset", "Preset", labels, 0));
  }
  return d;
}

}  // namespace

// ------------------------------------------------------------------ worker
MessageRing::MessageRing(std::size_t capacity) {
  std::size_t c = 1;
  while (c < capacity) c <<= 1;
  buf_.assign(c, 0);
  mask_ = c - 1;
}

void MessageRing::copyIn(std::size_t at, const void* src, std::size_t n) noexcept {
  const auto* s = static_cast<const std::uint8_t*>(src);
  for (std::size_t k = 0; k < n; ++k) buf_[(at + k) & mask_] = s[k];
}
void MessageRing::copyOut(std::size_t at, void* dst, std::size_t n) const noexcept {
  auto* d = static_cast<std::uint8_t*>(dst);
  for (std::size_t k = 0; k < n; ++k) d[k] = buf_[(at + k) & mask_];
}

bool MessageRing::push(const void* data, std::uint32_t size) noexcept {
  const std::size_t head = head_.load(std::memory_order_relaxed), tail = tail_.load(std::memory_order_acquire);
  if (buf_.size() - (head - tail) < sizeof(std::uint32_t) + size) return false;
  copyIn(head, &size, sizeof(size));
  copyIn(head + sizeof(size), data, size);
  head_.store(head + sizeof(size) + size, std::memory_order_release);
  return true;
}

int MessageRing::pop(void* out, std::uint32_t cap) noexcept {
  const std::size_t tail = tail_.load(std::memory_order_relaxed), head = head_.load(std::memory_order_acquire);
  if (head == tail) return 0;
  std::uint32_t size = 0;
  copyOut(tail, &size, sizeof(size));
  const bool fits = size <= cap;
  if (fits) copyOut(tail + sizeof(size), out, size);
  tail_.store(tail + sizeof(size) + size, std::memory_order_release);
  return fits ? int(size) : -1;
}

struct Lv2Node::WorkerState {
  LV2_Worker_Schedule schedule{};
  const LV2_Worker_Interface* iface = nullptr;
  LV2_Handle handle = nullptr;
  MessageRing requests, responses;
  std::vector<std::uint8_t> rtBuf = std::vector<std::uint8_t>(1 << 16);  // audio thread's response buffer
  sem_t sem{};
  std::atomic<bool> stop{false};
  std::thread thread;
  WorkerState() {
    sem_init(&sem, 0, 0);
    schedule.handle = this;
    schedule.schedule_work = [](LV2_Worker_Schedule_Handle h, uint32_t size, const void* data) {
      auto* w = static_cast<WorkerState*>(h);
      if (!w->requests.push(data, size)) return LV2_WORKER_ERR_NO_SPACE;
      sem_post(&w->sem);
      return LV2_WORKER_SUCCESS;
    };
  }
  ~WorkerState() { sem_destroy(&sem); }
  void start() {
    thread = std::thread([this] {
      std::vector<std::uint8_t> buf(1 << 16);
      while (true) {
        while (sem_wait(&sem) != 0) {
        }
        if (stop.load()) return;
        const int n = requests.pop(buf.data(), std::uint32_t(buf.size()));
        if (n <= 0 || !iface || !iface->work) continue;
        iface->work(
            handle,
            [](LV2_Worker_Respond_Handle h, uint32_t size, const void* data) {
              return static_cast<WorkerState*>(h)->responses.push(data, size) ? LV2_WORKER_SUCCESS
                                                                              : LV2_WORKER_ERR_NO_SPACE;
            },
            this, uint32_t(n), buf.data());
      }
    });
  }
  void finish() {
    if (!thread.joinable()) return;
    stop = true;
    sem_post(&sem);
    thread.join();
  }
};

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
                       {"instrument", pm.midiIn >= 0},
                       {"params", ps},
                       {"supported", reason.empty()},
                       {"reason", reason}});
  }
  return out;
}

Lv2Node::Lv2Node(std::string id, const std::string& uri, const std::string& preset, const std::string& file)
    : Lv2Node(std::move(id), uri, describePlugin(uri), preset, file) {}

Lv2Node::Lv2Node(std::string id, const std::string& uri, Desc d, const std::string& preset, const std::string& file)
    : Node(std::move(id), "lv2", int(d.ports.audioIn.size()), int(d.ports.audioOut.size()), d.params),
      uri_(uri),
      plugin_(d.plugin),
      ports_(std::move(d.ports)),
      presets_(std::move(d.presets)),
      presetParam_(d.presetParam),
      levelParam_(d.levelParam),
      zone_(d.zoneParam),
      file_(file) {
  if (!file_.empty()) {
    if (d.files.empty()) throw NodeError("LV2 plugin " + uri + " does not load files");
    fileParam_ = d.files.front().first;
    fileLabel_ = d.files.front().second;
  } else if (!d.files.empty()) {
    fileLabel_ = d.files.front().second;
  }
  controlValues_.resize(ports_.controlIn.size());
  controlOutValues_.resize(ports_.controlOut.size());
  if (!preset.empty()) {
    auto it = std::find_if(presets_.begin(), presets_.end(), [&](const Preset& p) { return p.label == preset; });
    if (it == presets_.end()) throw NodeError("LV2 plugin " + uri + " has no preset '" + preset + "'");
    setParam(presetParam_, float(it - presets_.begin() + 1));
  }
}

void Lv2Node::onParam(int index) noexcept {
  if (index != presetParam_ || presetParam_ < 0) return;
  const int v = int(std::lround(param(index)));
  if (v <= 0 || v > int(presets_.size())) return;
  // Choosing a preset (again) loads its values; tweaks made after it stay
  // until it is chosen again.
  for (const auto& [i, val] : presets_[std::size_t(v - 1)].values) setParam(i, val);
}

void Lv2Node::stopWorker() {
  if (worker_) worker_->finish();
}

void Lv2Node::freeInstance() {
  stopWorker();
  if (instance_) {
    if (active_) lilv_instance_deactivate(instance_);
    lilv_instance_free(instance_);
    instance_ = nullptr;
    active_ = false;
  }
  worker_.reset();
}

Lv2Node::~Lv2Node() { freeInstance(); }

void Lv2Node::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  level_.prepare(sr, 20.f, levelParam_ >= 0 ? std::pow(10.f, param(levelParam_) / 20.f) : 1.f);
  auto& H = Lv2Host::get();
  freeInstance();
  blockLen_ = maxBlock;
  rate_ = float(sr);
  const LV2_URID tInt = H.map(LV2_ATOM__Int), tFloat = H.map(LV2_ATOM__Float);
  LV2_Options_Option opts[] = {
      {LV2_OPTIONS_INSTANCE, 0, H.map(LV2_BUF_SIZE__maxBlockLength), sizeof(int32_t), tInt, &blockLen_},
      {LV2_OPTIONS_INSTANCE, 0, H.map(LV2_BUF_SIZE__minBlockLength), sizeof(int32_t), tInt, &blockLen_},
      {LV2_OPTIONS_INSTANCE, 0, H.map(LV2_BUF_SIZE__nominalBlockLength), sizeof(int32_t), tInt, &blockLen_},
      {LV2_OPTIONS_INSTANCE, 0, H.map(LV2_PARAMETERS__sampleRate), sizeof(float), tFloat, &rate_},
      {LV2_OPTIONS_INSTANCE, 0, 0, 0, 0, nullptr}};
  worker_ = std::make_unique<WorkerState>();
  LV2_Feature fMap{LV2_URID__map, &H.mapFeature}, fUnmap{LV2_URID__unmap, &H.unmapFeature},
      fOpts{LV2_OPTIONS__options, opts}, fBounded{LV2_BUF_SIZE__boundedBlockLength, nullptr},
      fFixed{LV2_BUF_SIZE__fixedBlockLength, nullptr}, fPow2{LV2_BUF_SIZE__powerOf2BlockLength, nullptr},
      fWorker{LV2_WORKER__schedule, &worker_->schedule};
  const bool pow2 = (maxBlock & (maxBlock - 1)) == 0;
  const LV2_Feature* features[] = {&fMap, &fUnmap, &fOpts, &fBounded, &fFixed, &fWorker, pow2 ? &fPow2 : nullptr, nullptr};
  instance_ = lilv_plugin_instantiate(plugin_, sr, features);
  if (!instance_) throw NodeError("LV2 instantiate failed: " + uri_);
  worker_->iface = static_cast<const LV2_Worker_Interface*>(lilv_instance_get_extension_data(instance_, LV2_WORKER__interface));
  worker_->handle = lilv_instance_get_handle(instance_);
  if (worker_->iface) worker_->start();
  midiType_ = H.map(LV2_MIDI__MidiEvent);
  zero_.resize(maxBlock);
  sink_.resize(maxBlock);
  pendingMidi_.assign(1024, MidiEvent{});
  nPending_ = 0;
  for (std::size_t k = 0; k < ports_.controlIn.size(); ++k)
    lilv_instance_connect_port(instance_, ports_.controlIn[k], &controlValues_[k]);
  for (std::size_t k = 0; k < ports_.controlOut.size(); ++k)
    lilv_instance_connect_port(instance_, ports_.controlOut[k], &controlOutValues_[k]);
  atomBufs_.clear();
  const LV2_URID seq = H.map(LV2_ATOM__Sequence);
  for (std::size_t k = 0; k < ports_.atomIn.size(); ++k) {
    const uint32_t idx = ports_.atomIn[k];
    atomBufs_.emplace_back((ports_.atomInBytes[k] + 7) / 8, 0);
    auto* s = reinterpret_cast<LV2_Atom_Sequence*>(atomBufs_.back().data());
    s->atom.type = seq;
    s->atom.size = sizeof(LV2_Atom_Sequence_Body);
    lilv_instance_connect_port(instance_, idx, s);
  }
  for (std::size_t k = 0; k < ports_.atomOut.size(); ++k) {
    atomBufs_.emplace_back((ports_.atomOutBytes[k] + 7) / 8, 0);
    lilv_instance_connect_port(instance_, ports_.atomOut[k], atomBufs_.back().data());
  }
  // The file to load (sfizz's SFZ): a patch:Set message, sent with the first block.
  fileMsg_.clear();
  if (!fileParam_.empty()) {
    fileMsg_.assign((file_.size() + 256) / 8 + 1, 0);
    LV2_Atom_Forge forge;
    lv2_atom_forge_init(&forge, &H.mapFeature);
    lv2_atom_forge_set_buffer(&forge, reinterpret_cast<uint8_t*>(fileMsg_.data()), fileMsg_.size() * 8);
    LV2_Atom_Forge_Frame frame;
    lv2_atom_forge_object(&forge, &frame, 0, H.map(LV2_PATCH__Set));
    lv2_atom_forge_key(&forge, H.map(LV2_PATCH__property));
    lv2_atom_forge_urid(&forge, H.map(fileParam_.c_str()));
    lv2_atom_forge_key(&forge, H.map(LV2_PATCH__value));
    lv2_atom_forge_path(&forge, file_.c_str(), uint32_t(file_.size()));
    lv2_atom_forge_pop(&forge, &frame);
  }
  sendFile_ = !fileMsg_.empty();
  for (uint32_t idx : ports_.optionalUnconnected) lilv_instance_connect_port(instance_, idx, nullptr);
  lilv_instance_activate(instance_);
  active_ = true;
}

json Lv2Node::info() const {
  json j{{"uri", uri_}, {"name", nodeStr(lilv_plugin_get_name(plugin_))}, {"instrument", ports_.midiIn >= 0},
          {"presets", presets_.size()}};
  if (!fileLabel_.empty()) {
    std::error_code ec;
    j["file_label"] = fileLabel_;  // this plugin loads a file (e.g. "SFZ file")
    j["file"] = file_.empty() ? json() : json(file_);
    if (!file_.empty()) j["file_found"] = std::filesystem::is_regular_file(file_, ec);
  }
  return j;
}

float Lv2Node::outputValue(const std::string& symbol) const noexcept {
  for (std::size_t k = 0; k < ports_.controlOutSymbols.size(); ++k)
    if (ports_.controlOutSymbols[k] == symbol) return controlOutValues_[k];
  return std::nanf("");
}

void Lv2Node::midi(const MidiEvent* ev, int count) noexcept {
  if (ports_.midiIn < 0 || pendingMidi_.empty()) return;
  nPending_ += zone_.filter(*this, ev, count, pendingMidi_.data() + nPending_, int(pendingMidi_.size()) - nPending_);
}

void Lv2Node::allNotesOff() noexcept {
  if (ports_.midiIn < 0 || pendingMidi_.empty()) return;
  nPending_ += zone_.releaseAll(pendingMidi_.data() + nPending_, int(pendingMidi_.size()) - nPending_);
}

void Lv2Node::process(const float* const* in, float* const* out, int n) noexcept {
  if (!instance_) {
    for (int c = 0; c < numOutputs(); ++c) std::memset(out[c], 0, sizeof(float) * std::size_t(n));
    nPending_ = 0;
    return;
  }
  for (std::size_t k = 0; k < controlValues_.size(); ++k) {
    const auto& vals = ports_.choiceValues[k];
    const float v = param(int(k));
    controlValues_[k] = vals.empty() ? v : vals[std::size_t(std::clamp(int(std::lround(v)), 0, int(vals.size()) - 1))];
  }
  for (std::size_t k = 0; k < ports_.audioIn.size(); ++k)
    lilv_instance_connect_port(instance_, ports_.audioIn[k], const_cast<float*>(in[k] ? in[k] : zero_.data()));
  for (std::size_t k = 0; k < ports_.audioOut.size(); ++k) lilv_instance_connect_port(instance_, ports_.audioOut[k], out[k]);
  // Atom inputs: empty sequences, except the MIDI one, which gets this block's
  // notes. Atom outputs advertise their capacity.
  std::size_t b = 0;
  for (std::size_t k = 0; k < ports_.atomIn.size(); ++k, ++b) {
    auto* s = reinterpret_cast<LV2_Atom_Sequence*>(atomBufs_[b].data());
    s->atom.size = sizeof(LV2_Atom_Sequence_Body);
    s->body.unit = 0;
    s->body.pad = 0;
    const std::uint32_t capacity = std::uint32_t(atomBufs_[b].size() * sizeof(uint64_t) - sizeof(LV2_Atom));
    if (k == 0 && sendFile_) {  // the plugin's (first) control input: load the file
      const auto* msg = reinterpret_cast<const LV2_Atom*>(fileMsg_.data());
      const std::uint32_t need = lv2_atom_pad_size(std::uint32_t(sizeof(LV2_Atom_Event) + msg->size));
      if (s->atom.size + need <= capacity) {
        auto* ae = lv2_atom_sequence_end(&s->body, s->atom.size);
        ae->time.frames = 0;
        std::memcpy(&ae->body, msg, sizeof(LV2_Atom) + msg->size);
        s->atom.size += need;
      }
      sendFile_ = false;
    }
    if (int(k) != ports_.midiIn) continue;
    for (int e = 0; e < nPending_; ++e) {
      const MidiEvent& m = pendingMidi_[std::size_t(e)];
      const std::uint32_t need = lv2_atom_pad_size(std::uint32_t(sizeof(LV2_Atom_Event) + m.size));
      if (s->atom.size + need > capacity) break;
      auto* ae = lv2_atom_sequence_end(&s->body, s->atom.size);
      ae->time.frames = std::min<std::int64_t>(m.frame, n - 1);
      ae->body.size = m.size;
      ae->body.type = midiType_;
      std::memcpy(LV2_ATOM_BODY(&ae->body), m.data, m.size);
      s->atom.size += need;
    }
  }
  nPending_ = 0;
  for (std::size_t k = 0; k < ports_.atomOut.size(); ++k, ++b) {
    auto* a = reinterpret_cast<LV2_Atom*>(atomBufs_[b].data());
    a->size = uint32_t(atomBufs_[b].size() * sizeof(uint64_t) - sizeof(LV2_Atom));
    a->type = 0;
  }
  lilv_instance_run(instance_, uint32_t(n));
  if (worker_ && worker_->iface) {
    int sz;
    while ((sz = worker_->responses.pop(worker_->rtBuf.data(), std::uint32_t(worker_->rtBuf.size()))) != 0)
      if (sz > 0 && worker_->iface->work_response) worker_->iface->work_response(worker_->handle, uint32_t(sz), worker_->rtBuf.data());
    if (worker_->iface->end_run) worker_->iface->end_run(worker_->handle);
  }
  if (levelParam_ >= 0) {
    level_.setTarget(std::pow(10.f, param(levelParam_) / 20.f));
    for (int i = 0; i < n; ++i) {
      const float g = level_.next();
      for (int c = 0; c < numOutputs(); ++c) out[c][i] *= g;
    }
  }
}

}  // namespace openamp
