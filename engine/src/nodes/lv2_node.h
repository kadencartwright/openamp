#pragma once
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#include "instrument.h"
#include "node.h"
#include "rt.h"

typedef struct LilvInstanceImpl LilvInstance;
typedef struct LilvPluginImpl LilvPlugin;

namespace openamp {

json lv2ListPlugins();

// Single-producer single-consumer queue of variable-size messages (LV2 worker
// requests and responses). Fixed capacity, lock-free, no allocation after
// construction.
class MessageRing {
 public:
  explicit MessageRing(std::size_t capacity = 1 << 16);
  bool push(const void* data, std::uint32_t size) noexcept;
  // Copies the next message into `out` (capacity `cap`); returns its size, or
  // 0 if empty (or -1 if it doesn't fit: it is skipped).
  int pop(void* out, std::uint32_t cap) noexcept;

 private:
  std::vector<std::uint8_t> buf_;
  std::size_t mask_;
  std::atomic<std::size_t> head_{0}, tail_{0};  // head: written, tail: read
  void copyIn(std::size_t at, const void* src, std::size_t n) noexcept;
  void copyOut(std::size_t at, void* dst, std::size_t n) const noexcept;
};

// Hosts an LV2 plugin: audio and control ports, plus
//  - instruments: a MIDI atom input gets the keyboard (through the MIDI zone
//    params: channel, key range, transpose);
//  - presets the plugin ships (LV2 presets of control values) as a "Preset"
//    choice; config {"preset": "<label>"} picks one when the block is created;
//  - the worker extension (background work, e.g. setBfree's organ);
//  - a file to load (config {"file": ...}: sfizz's SFZ instrument);
//  - lists of named values (lv2:enumeration) as choices;
//  - atom outputs get scratch space.
// Plugins requiring other features (state:mapPath, CV ports...) are rejected.
class Lv2Node final : public Node {
 public:
  struct PortMap {
    std::vector<uint32_t> audioIn, audioOut;
    std::vector<uint32_t> controlIn;  // parallel to the first params()
    std::vector<uint32_t> controlOut;
    std::vector<std::string> controlOutSymbols;  // parallel to controlOut
    std::vector<uint32_t> atomIn, atomOut;
    std::vector<std::size_t> atomInBytes, atomOutBytes;  // buffer sizes
    std::vector<std::vector<float>> choiceValues;  // per controlIn: the values of a list, else empty
    std::vector<uint32_t> optionalUnconnected;
    int midiIn = -1;  // index into atomIn of the port taking MIDI, -1 if none
  };
  struct Preset {
    std::string label;
    std::vector<std::pair<int, float>> values;  // param index -> value
  };
  struct Desc {
    PortMap ports;
    std::vector<ParamDesc> params;
    std::vector<Preset> presets;
    std::vector<std::pair<std::string, std::string>> files;  // writable file parameters: URI, label
    int presetParam = -1, zoneParam = -1, levelParam = -1;
    const LilvPlugin* plugin = nullptr;
  };

  // `file`: what the plugin should load (e.g. an .sfz for sfizz), sent as a
  // patch:Set of its file parameter when it starts.
  Lv2Node(std::string id, const std::string& uri, const std::string& preset = "", const std::string& file = "");
  ~Lv2Node() override;
  void prepare(double sr, int maxBlock) override;
  json info() const override;
  void process(const float* const* in, float* const* out, int n) noexcept override;
  bool acceptsMidi() const noexcept override { return ports_.midiIn >= 0; }
  void midi(const MidiEvent* ev, int count) noexcept override;
  void allNotesOff() noexcept override;
  // A value the plugin reports (an output control port, e.g. sfizz's
  // num_regions once its SFZ has loaded); NaN if there is no such port.
  float outputValue(const std::string& symbol) const noexcept;

 protected:
  void onParam(int index) noexcept override;

 private:
  Lv2Node(std::string id, const std::string& uri, Desc d, const std::string& preset, const std::string& file);
  void stopWorker();
  void freeInstance();

  std::string uri_;
  const LilvPlugin* plugin_ = nullptr;
  PortMap ports_;
  std::vector<Preset> presets_;
  int presetParam_ = -1, levelParam_ = -1;
  Smoothed level_;
  MidiZone zone_;
  std::string file_, fileParam_, fileLabel_;
  std::vector<uint64_t> fileMsg_;  // the patch:Set atom
  bool sendFile_ = false;
  std::vector<MidiEvent> pendingMidi_;  // capacity fixed in prepare
  int nPending_ = 0;
  LilvInstance* instance_ = nullptr;
  std::vector<float> controlValues_, controlOutValues_;
  std::vector<std::vector<uint64_t>> atomBufs_;  // 8-byte aligned
  AlignedBuffer zero_, sink_;
  bool active_ = false;
  int32_t blockLen_ = 0;  // LV2 option values (kept alive for the instance)
  float rate_ = 0.f;
  std::uint32_t midiType_ = 0;  // URID of midi:MidiEvent

  // Worker: requests from run() (or instantiate) go to a thread; its
  // responses are handed back at the end of the next run().
  struct WorkerState;
  std::unique_ptr<WorkerState> worker_;
};

}  // namespace openamp
