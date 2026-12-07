// JACK client backend. On NixOS this runs against PipeWire's JACK implementation
// (pw-jack) or a real jackd; the code is identical for both.
#pragma once
#include <atomic>
#include <chrono>
#include <mutex>
#include <vector>

#include "backend/backend.h"
#include "backend/routing_memory.h"

typedef struct _jack_client jack_client_t;
typedef struct _jack_port jack_port_t;

namespace openamp {

struct JackConfig {
  std::string clientName = "openamp";
  std::string serverName;                 // empty = default server
  std::vector<std::string> connectInputs;  // per engine input: "port" or "p1|p2"
  std::vector<std::string> connectOutputs; // per engine output: "port" or "p1|p2" (e.g. mirror to headphones)
  std::vector<std::string> connectMidi;    // MIDI sources for midi_in
  // A port spec starting with '~' is a regular expression (jack_get_ports),
  // e.g. "~Scarlett 2i2.*capture_(FL|AUX0)", so configs survive USB serials and
  // re-plugging. Autoconnect re-runs whenever ports appear.
  // Where the last-used routing is kept (empty: not remembered). A port that
  // has been routed once follows its remembered connections; the specs above
  // are only the defaults for ports that never were.
  std::string routingFile;
  bool midi = true;
};

class JackBackend final : public AudioBackend {
 public:
  JackBackend(Engine& engine, JackConfig opts);
  ~JackBackend() override;
  void open() override;
  double sampleRate() const override { return sampleRate_; }
  int bufferSize() const override { return bufferSize_.load(); }
  void start() override;
  void stop() override;
  json status() const override;
  void poll() override;
  bool alive() const override { return !shutdown_.load(); }
  double changedSampleRate() const override {
    const double r = newRate_.load();
    return r > 0 && r != sampleRate_ ? r : 0.0;
  }
  BackendHooks hooks() override;
  json listPorts() const;
  json connect(const json& req);
  // Requests a period size of `frames` (a power of two, 16..4096) from the
  // server, or with 0 drops the request. Under PipeWire this is the engine
  // node's own node.force-quantum: the graph runs at that size while the
  // engine is in it, other clients' settings are untouched, and 0 hands the
  // choice back to PipeWire (the engine's node.latency). A real jackd has one
  // buffer size for everyone: 0 restores the size from before the first request.
  json setBufferSize(int frames);

 private:
  static int processCb(unsigned nframes, void* arg);
  static int xrunCb(void* arg);
  static int bufsizeCb(unsigned nframes, void* arg);
  static int srateCb(unsigned nframes, void* arg);
  static void shutdownCb(void* arg);
  static void portRegCb(unsigned port, int registered, void* arg);
  static void portConnectCb(unsigned a, unsigned b, int connected, void* arg);
  void autoconnect();
  void rememberRouting();
  std::vector<std::pair<std::string, jack_port_t*>> ownPorts() const;

  Engine& engine_;
  JackConfig opts_;
  jack_client_t* client_ = nullptr;
  std::vector<jack_port_t*> in_, out_;
  jack_port_t* midiIn_ = nullptr;
  std::vector<const float*> inPtr_;
  std::vector<float*> outPtr_;
  double sampleRate_ = 0;
  std::atomic<int> bufferSize_{0};
  std::atomic<int> requestedBuffer_{0};  // the last setBufferSize request (0: none)
  int bufferBeforeRequest_ = 0;  // jackd: the size to go back to
  std::atomic<bool> shutdown_{false};
  std::atomic<double> newRate_{0.0};  // set by the sample-rate callback
  std::atomic<std::uint64_t> xruns_{0};
  std::atomic<bool> portsChanged_{false};
  // Connections changed (or a port went away): remember the routing once it
  // has been quiet for a moment, so an unplug's link and port removals land
  // together and the unplugged device is not forgotten.
  std::atomic<bool> connsChanged_{false};
  bool rememberPending_ = false;
  std::chrono::steady_clock::time_point lastConnChange_{};
  RoutingMemory memory_;  // main thread only (poll / start); status() copies under logMutex_
  mutable std::mutex logMutex_;
  json connectLog_ = json::array();
};

}  // namespace openamp
