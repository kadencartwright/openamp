#include "backend/jack_backend.h"

#include <jack/jack.h>
#include <jack/midiport.h>
#include <cctype>
#include <cstdlib>

#include <cstring>
#include <iostream>
#include <sstream>

namespace openamp {

namespace {
// How long connections must stay unchanged before they are remembered.
constexpr auto kRoutingSettle = std::chrono::milliseconds(750);

std::vector<std::string> splitBar(const std::string& s) {
  if (!s.empty() && s[0] == '~') return {s};  // a regex keeps its own '|'
  std::vector<std::string> out;
  std::stringstream ss(s);
  std::string item;
  while (std::getline(ss, item, '|'))
    if (!item.empty()) out.push_back(item);
  return out;
}
}  // namespace

JackBackend::JackBackend(Engine& engine, JackConfig opts) : engine_(engine), opts_(std::move(opts)) {
  if (!opts_.routingFile.empty()) memory_ = RoutingMemory::load(opts_.routingFile);
}

JackBackend::~JackBackend() { stop(); }

void JackBackend::open() {
  jack_status_t st;
  const int flags = JackNoStartServer | (opts_.serverName.empty() ? 0 : JackServerName);
  client_ = opts_.serverName.empty() ? jack_client_open(opts_.clientName.c_str(), JackOptions(flags), &st)
                                     : jack_client_open(opts_.clientName.c_str(), JackOptions(flags), &st,
                                                        opts_.serverName.c_str());
  if (!client_)
    throw std::runtime_error("jack_client_open failed (status 0x" + std::to_string(int(st)) +
                             "). Is PipeWire (pw-jack) or jackd running?");
  sampleRate_ = jack_get_sample_rate(client_);
  bufferSize_ = int(jack_get_buffer_size(client_));
  for (int c = 0; c < engine_.numInputs(); ++c) {
    const std::string name = "in_" + std::to_string(c + 1);
    in_.push_back(jack_port_register(client_, name.c_str(), JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput, 0));
  }
  for (int c = 0; c < engine_.numOutputs(); ++c) {
    const std::string name = "out_" + std::to_string(c + 1);
    out_.push_back(jack_port_register(client_, name.c_str(), JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput, 0));
  }
  for (auto* p : in_)
    if (!p) throw std::runtime_error("jack_port_register failed");
  for (auto* p : out_)
    if (!p) throw std::runtime_error("jack_port_register failed");
  if (opts_.midi) midiIn_ = jack_port_register(client_, "midi_in", JACK_DEFAULT_MIDI_TYPE, JackPortIsInput, 0);
  inPtr_.resize(in_.size());
  outPtr_.resize(out_.size());
  jack_set_process_callback(client_, &JackBackend::processCb, this);
  jack_set_xrun_callback(client_, &JackBackend::xrunCb, this);
  jack_set_buffer_size_callback(client_, &JackBackend::bufsizeCb, this);
  jack_set_sample_rate_callback(client_, &JackBackend::srateCb, this);
  jack_on_shutdown(client_, &JackBackend::shutdownCb, this);
  jack_set_port_registration_callback(client_, &JackBackend::portRegCb, this);
  if (!opts_.routingFile.empty()) jack_set_port_connect_callback(client_, &JackBackend::portConnectCb, this);
}

int JackBackend::processCb(unsigned nframes, void* arg) {
  auto* self = static_cast<JackBackend*>(arg);
  for (std::size_t c = 0; c < self->in_.size(); ++c)
    self->inPtr_[c] = static_cast<const float*>(jack_port_get_buffer(self->in_[c], nframes));
  for (std::size_t c = 0; c < self->out_.size(); ++c)
    self->outPtr_[c] = static_cast<float*>(jack_port_get_buffer(self->out_[c], nframes));
  if (self->midiIn_) {
    void* mb = jack_port_get_buffer(self->midiIn_, nframes);
    const std::uint32_t count = jack_midi_get_event_count(mb);
    for (std::uint32_t i = 0; i < count; ++i) {
      jack_midi_event_t ev;
      if (jack_midi_event_get(&ev, mb, i) != 0 || ev.size == 0 || ev.size > 3) continue;
      MidiEvent m{};
      m.frame = ev.time;
      m.size = std::uint8_t(ev.size);
      std::memcpy(m.data, ev.buffer, ev.size);
      self->engine_.midiIn().push(m);  // control service (mappings, MIDI learn)
      self->engine_.addMidi(m);        // instruments
    }
  }
  if (self->changedSampleRate() > 0) {  // wrong rate until the restart: stay silent
    for (auto* o : self->outPtr_) std::memset(o, 0, sizeof(float) * nframes);
    return 0;
  }
  self->engine_.process(self->inPtr_.data(), self->outPtr_.data(), int(nframes));
  return 0;
}

int JackBackend::xrunCb(void* arg) {
  auto* self = static_cast<JackBackend*>(arg);
  self->xruns_.fetch_add(1);
  self->engine_.noteXrun();
  return 0;
}

int JackBackend::bufsizeCb(unsigned nframes, void* arg) {
  // The engine notices a block-size mismatch itself and requests a rebuild;
  // multiples of the internal block are served by sub-blocking.
  static_cast<JackBackend*>(arg)->bufferSize_ = int(nframes);
  return 0;
}

int JackBackend::srateCb(unsigned nframes, void* arg) {
  // Everything (filters, delay lines, model resamplers) is built for one rate.
  // JACK also calls this once at activation with the current rate.
  static_cast<JackBackend*>(arg)->newRate_.store(double(nframes));
  return 0;
}

void JackBackend::shutdownCb(void* arg) { static_cast<JackBackend*>(arg)->shutdown_ = true; }

void JackBackend::portRegCb(unsigned, int registered, void* arg) {
  // Notification thread: no JACK calls allowed here, just flag it.
  auto* self = static_cast<JackBackend*>(arg);
  if (registered) self->portsChanged_ = true;
  else self->connsChanged_ = true;  // a device going away: let it settle before remembering
}

void JackBackend::portConnectCb(unsigned, unsigned, int, void* arg) {
  static_cast<JackBackend*>(arg)->connsChanged_ = true;
}

void JackBackend::poll() {
  if (!client_) return;
  const auto now = std::chrono::steady_clock::now();
  if (connsChanged_.exchange(false)) {
    rememberPending_ = true;
    lastConnChange_ = now;
  }
  if (rememberPending_ && now - lastConnChange_ >= kRoutingSettle) {
    rememberPending_ = false;
    if (!shutdown_) rememberRouting();
  }
  // Re-routing waits until the latest change is remembered, so a device
  // appearing right after a manual disconnect does not bring the old link back.
  if (!rememberPending_ && portsChanged_.exchange(false)) autoconnect();
}

std::vector<std::pair<std::string, jack_port_t*>> JackBackend::ownPorts() const {
  std::vector<std::pair<std::string, jack_port_t*>> v;
  for (auto* p : in_) v.emplace_back(jack_port_short_name(p), p);
  for (auto* p : out_) v.emplace_back(jack_port_short_name(p), p);
  if (midiIn_) v.emplace_back(jack_port_short_name(midiIn_), midiIn_);
  return v;
}

void JackBackend::rememberRouting() {
  if (opts_.routingFile.empty()) return;
  RoutingMemory next = memory_;
  const auto exists = [this](const std::string& name) { return jack_port_by_name(client_, name.c_str()) != nullptr; };
  for (const auto& [name, port] : ownPorts()) {
    std::vector<std::string> now;
    if (const char** cs = jack_port_get_all_connections(client_, port)) {
      for (int k = 0; cs[k]; ++k) now.emplace_back(cs[k]);
      jack_free(cs);
    }
    if (auto r = rememberPort(memory_.find(name), std::move(now), exists)) next.ports[name] = std::move(*r);
    else next.ports.erase(name);
  }
  if (next.ports == memory_.ports) return;
  if (!next.save(opts_.routingFile)) {
    std::cerr << "openamp-engine: could not save the routing to " << opts_.routingFile << "\n";
    return;
  }
  std::lock_guard lk(logMutex_);
  memory_ = std::move(next);
}

void JackBackend::start() {
  if (jack_activate(client_) != 0) throw std::runtime_error("jack_activate failed");
  autoconnect();
}

namespace {
// ALSA's loopback MIDI port (and PipeWire's bridge of it) is not an instrument.
bool isMidiThrough(const std::string& name, jack_port_t* port) {
  auto through = [](std::string s) {
    for (auto& ch : s) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return s.find("midi through") != std::string::npos || s.find("midi-through") != std::string::npos;
  };
  if (through(name)) return true;
  if (port) {
    char* aliases[2] = {static_cast<char*>(std::malloc(jack_port_name_size())),
                        static_cast<char*>(std::malloc(jack_port_name_size()))};
    const int n = jack_port_get_aliases(port, aliases);
    bool hit = false;
    for (int k = 0; k < n; ++k) hit = hit || through(aliases[k]);
    std::free(aliases[0]);
    std::free(aliases[1]);
    if (hit) return true;
  }
  return false;
}
}  // namespace

void JackBackend::autoconnect() {
  json log = json::array();
  // '~regex' -> first matching port with the wanted direction; else literal.
  auto resolve = [&](const std::string& spec, unsigned long flags, const char* type) -> std::string {
    if (spec.empty() || spec[0] != '~') return spec;
    const char** ports = jack_get_ports(client_, spec.c_str() + 1, type, flags);
    if (!ports) return {};
    std::string first = ports[0] ? ports[0] : "";
    jack_free(ports);
    return first;
  };
  auto link = [&](const std::string& spec, const std::string& src, const std::string& dst) {
    if (src.empty() || dst.empty()) {
      log.push_back(json{{"spec", spec}, {"ok", false}, {"error", "no port matches"}});
      return;
    }
    const int rc = jack_connect(client_, src.c_str(), dst.c_str());
    log.push_back(json{{"spec", spec}, {"from", src}, {"to", dst}, {"ok", rc == 0 || rc == EEXIST}});
  };
  // A port routed before follows its remembered peers (those present now);
  // the configured specs are only the defaults for ports that never were.
  auto remembered = [&](jack_port_t* own, bool ownIsSink) {
    const auto peers = memory_.find(jack_port_short_name(own));
    if (!peers) return false;
    for (const auto& peer : *peers) {
      if (!jack_port_by_name(client_, peer.c_str())) {
        log.push_back(json{{"spec", peer}, {"remembered", true}, {"ok", false}, {"error", "not present"}});
        continue;
      }
      const std::string src = ownIsSink ? peer : jack_port_name(own), dst = ownIsSink ? jack_port_name(own) : peer;
      const int rc = jack_connect(client_, src.c_str(), dst.c_str());
      log.push_back(json{{"spec", peer}, {"remembered", true}, {"from", src}, {"to", dst}, {"ok", rc == 0 || rc == EEXIST}});
    }
    return true;
  };
  for (std::size_t c = 0; c < in_.size(); ++c) {
    if (remembered(in_[c], true) || c >= opts_.connectInputs.size()) continue;
    for (const auto& p : splitBar(opts_.connectInputs[c]))
      link(p, resolve(p, JackPortIsOutput, JACK_DEFAULT_AUDIO_TYPE), jack_port_name(in_[c]));
  }
  for (std::size_t c = 0; c < out_.size(); ++c) {
    if (remembered(out_[c], false) || c >= opts_.connectOutputs.size()) continue;
    for (const auto& p : splitBar(opts_.connectOutputs[c]))
      link(p, jack_port_name(out_[c]), resolve(p, JackPortIsInput, JACK_DEFAULT_AUDIO_TYPE));
  }
  // MIDI sources add up (a keyboard and a foot controller): the remembered
  // ones and every port the defaults match ("~regex": all matching sources;
  // "@hardware": every physical MIDI source except ALSA's "Midi Through").
  if (midiIn_) {
    remembered(midiIn_, true);
    for (const auto& spec : opts_.connectMidi)
      for (const auto& p : splitBar(spec)) {
        std::vector<std::string> srcs;
        if (p == "@hardware" || (!p.empty() && p[0] == '~')) {
          const bool hw = p == "@hardware";
          const char** ports = jack_get_ports(client_, hw ? nullptr : p.c_str() + 1, JACK_DEFAULT_MIDI_TYPE,
                                              JackPortIsOutput | (hw ? JackPortIsPhysical : 0));
          for (int k = 0; ports && ports[k]; ++k) {
            const std::string name = ports[k];
            jack_port_t* port = jack_port_by_name(client_, ports[k]);
            if (port && jack_port_is_mine(client_, port)) continue;
            if (hw && isMidiThrough(name, port)) continue;
            srcs.push_back(name);
          }
          if (ports) jack_free(ports);
          if (srcs.empty()) log.push_back(json{{"spec", p}, {"ok", false}, {"error", "no port matches"}});
        } else {
          srcs.push_back(p);
        }
        for (const auto& s : srcs) link(p, s, jack_port_name(midiIn_));
      }
  }
  std::lock_guard lk(logMutex_);
  connectLog_ = std::move(log);
}

void JackBackend::stop() {
  if (!client_) return;
  jack_deactivate(client_);
  jack_client_close(client_);
  client_ = nullptr;
}

json JackBackend::status() const {
  json s{{"backend", "jack"},
         {"client", client_ ? jack_get_client_name(client_) : ""},
         {"sample_rate", sampleRate_},
         {"buffer_size", bufferSize_.load()},
         {"requested_buffer", requestedBuffer_.load()},
         {"xruns", xruns_.load()},
         {"server_shutdown", shutdown_.load()},
         {"autoconnect", [this] {
            std::lock_guard lk(logMutex_);
            return connectLog_;
          }()}};
  if (!opts_.routingFile.empty()) {
    std::lock_guard lk(logMutex_);
    s["routing_file"] = opts_.routingFile;
    s["routing"] = memory_.toJson()["ports"];
  }
  if (client_) {
    s["cpu_load_pct"] = jack_cpu_load(client_);
    // Latency the graph reports between our ports and the hardware (frames).
    jack_latency_range_t cap{}, play{};
    if (!in_.empty()) jack_port_get_latency_range(in_[0], JackCaptureLatency, &cap);
    if (!out_.empty()) jack_port_get_latency_range(out_[0], JackPlaybackLatency, &play);
    s["capture_latency_frames"] = {std::uint32_t(cap.min), std::uint32_t(cap.max)};
    s["playback_latency_frames"] = {std::uint32_t(play.min), std::uint32_t(play.max)};
    const double rt = double(cap.max + play.max) + 0.0;
    s["reported_roundtrip_ms"] = sampleRate_ > 0 ? 1000.0 * rt / sampleRate_ : 0.0;
    s["note"] = "reported latency excludes converter/USB delays; measure real round trip with jack_iodelay loopback";
  }
  return s;
}

json JackBackend::listPorts() const {
  json out = json::array();
  if (!client_) return out;
  const char** ports = jack_get_ports(client_, nullptr, nullptr, 0);
  if (!ports) return out;
  for (int i = 0; ports[i]; ++i) {
    jack_port_t* p = jack_port_by_name(client_, ports[i]);
    if (!p) continue;
    const int f = jack_port_flags(p);
    json aliases = json::array();
    char a1[jack_port_name_size()], a2[jack_port_name_size()];
    char* al[2] = {a1, a2};
    const int na = jack_port_get_aliases(p, al);
    for (int k = 0; k < na; ++k) aliases.push_back(al[k]);
    json conns = json::array();
    if (const char** cs = jack_port_get_all_connections(client_, p)) {
      for (int k = 0; cs[k]; ++k) conns.push_back(cs[k]);
      jack_free(cs);
    }
    out.push_back(json{{"name", ports[i]},
                       {"type", jack_port_type(p)},
                       {"direction", (f & JackPortIsInput) ? "input" : "output"},
                       {"physical", bool(f & JackPortIsPhysical)},
                       {"aliases", aliases},
                       {"connections", conns}});
  }
  jack_free(ports);
  return out;
}

json JackBackend::connect(const json& req) {
  if (!client_) throw std::runtime_error("not connected to JACK");
  const std::string from = req.value("from", ""), to = req.value("to", "");
  const int rc = req.value("disconnect", false) ? jack_disconnect(client_, from.c_str(), to.c_str())
                                                : jack_connect(client_, from.c_str(), to.c_str());
  if (rc != 0 && rc != EEXIST) throw std::runtime_error("jack (dis)connect failed: " + from + " -> " + to);
  return json{{"from", from}, {"to", to}, {"connected", !req.value("disconnect", false)}};
}

json JackBackend::setBufferSize(int frames) {
  if (!client_) throw std::runtime_error("not connected to JACK");
  if (frames != 0 && (frames < 16 || frames > 4096 || (frames & (frames - 1)) != 0))
    throw std::runtime_error("buffer size must be a power of two from 16 to 4096 (0: the server's own)");
  const bool pipewire = std::string(jack_get_version_string()).find("PipeWire") != std::string::npos;
  int n = frames;
  if (!pipewire) {
    if (frames != 0 && requestedBuffer_ == 0) bufferBeforeRequest_ = bufferSize_.load();
    if (frames == 0) n = requestedBuffer_ != 0 ? bufferBeforeRequest_ : 0;
  }
  if (n != 0 || pipewire) {
    if (const int rc = jack_set_buffer_size(client_, jack_nframes_t(n)); rc != 0)
      throw std::runtime_error("the server refused buffer size " + std::to_string(n) + " (" + std::to_string(rc) + ")");
  }
  requestedBuffer_ = frames;
  return json{{"requested", frames}, {"buffer_size", bufferSize_.load()}};
}

BackendHooks JackBackend::hooks() {
  return BackendHooks{[this] { return status(); }, [this] { return listPorts(); },
                      [this](const json& r) { return connect(r); }, [this](int f) { return setBufferSize(f); }};
}

}  // namespace openamp
