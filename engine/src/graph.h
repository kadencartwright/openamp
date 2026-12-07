// Directed audio graph: a JSON-described set of nodes and channel edges compiled
// (off the audio thread) into a flat execution plan with preallocated buffers.
#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "node.h"

namespace openamp {

class Engine;

class GraphError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

struct NodeSpec {
  std::string id, type;
  json config = json::object();
  json asset;  // null or {"path": ...}
  std::map<std::string, float> params;
  bool bypass = false;
  json ui = json::object();  // opaque, round-tripped for clients
};

struct EdgeSpec {
  std::string from;
  int fromPort = 0;
  std::string to;
  int toPort = 0;
  float gainDb = 0.f;
};

struct GraphSpec {
  std::vector<NodeSpec> nodes;
  std::vector<EdgeSpec> edges;
  json meta = json::object();
  static GraphSpec parse(const json& j);  // throws GraphError
  json toJson() const;
  const NodeSpec* find(const std::string& id) const;
};

// The immutable execution plan the audio thread runs.
class CompiledGraph {
 public:
  struct Source {
    const float* buf;
    float gain;
  };
  struct Sum {
    float* dst;
    std::vector<Source> srcs;
  };
  struct Step {
    Node* node = nullptr;
    int nIn = 0, nOut = 0;
    std::array<const float*, kMaxChannels> in{};
    std::array<float*, kMaxChannels> out{};
    std::vector<Sum> sums;  // input mixing done before the node runs
    bool bypassable = true;
    float bypassMix = 0.f;  // 0 = processed, 1 = bypassed (audio-thread state)
    float bypassStep = 0.f;
    bool midi = false;       // an instrument: gets the block's MIDI
    bool notesOff = false;   // allNotesOff() sent for the current bypass
    int quietBlocks = 0;     // bypassed instrument: blocks its tail has been silent
    int quietLimit = 1;      // ...how many make ~0.25 s
  };

  // RT. `ev` / `count`: the block's MIDI (frames within the block), for instruments.
  void process(int n, const MidiEvent* ev = nullptr, int count = 0) noexcept;
  // RT, once per engine period: if the period overran (`overran`), the block
  // that took the most time in it gets the blame; then the period times reset.
  void endPeriod(bool overran) noexcept;
  float* inputChannel(int c) noexcept { return c < int(inputBufs_.size()) ? inputBufs_[c] : nullptr; }
  const float* outputChannel(int c) const noexcept { return c < int(outputBufs_.size()) ? outputBufs_[c] : nullptr; }
  int blockSize() const noexcept { return block_; }
  std::uint64_t generation() const noexcept { return generation_; }

 private:
  friend class GraphManager;
  friend std::unique_ptr<CompiledGraph> compileGraph(const GraphSpec&, const std::map<std::string, std::shared_ptr<Node>>&,
                                                     int, double, std::uint64_t);
  int block_ = 0;
  std::uint64_t generation_ = 0;
  AlignedBuffer pool_;
  std::vector<Step> steps_;
  std::vector<float*> inputBufs_;
  std::vector<float*> outputBufs_;
  std::vector<std::shared_ptr<Node>> keepAlive_;  // released only off the audio thread
};

std::unique_ptr<CompiledGraph> compileGraph(const GraphSpec& spec,
                                            const std::map<std::string, std::shared_ptr<Node>>& nodes, int blockSize,
                                            double sampleRate, std::uint64_t generation);

// Owns the node registry and turns specs into live graphs. All methods are
// non-RT and internally serialised.
class GraphManager {
 public:
  explicit GraphManager(Engine& engine);

  struct Result {
    std::uint64_t generation = 0;
    json warnings = json::array();
    std::vector<std::string> created, reused, failedAssets;
  };
  // Builds and swaps in a new graph. Throws GraphError/NodeError on invalid
  // specs; on failure the running graph (and its live parameters) is untouched.
  // lenientAssets: a model/IR that fails to load leaves that node empty and is
  // reported in warnings instead of rejecting the whole graph.
  Result apply(const json& spec, bool lenientAssets = false);
  // Rebuild every node at a new block size (e.g. JACK/PipeWire quantum change).
  // The engine's block size changes only if the rebuild succeeds; assets that
  // no longer load become warnings, so a rebuild never silences the rig.
  Result rebuild(int newBlockSize);
  static bool validBlockSize(int b) noexcept { return b >= 16 && b <= 4096 && b % 16 == 0; }

  std::shared_ptr<Node> node(const std::string& id);
  std::vector<std::shared_ptr<Node>> nodes();  // snapshot in spec order
  json spec();
  json describe();  // live state of all nodes
  void collectGarbage();

 private:
  Result applyLocked(const GraphSpec& spec, bool forceNew, int block, bool lenientAssets);
  GraphSpec liveSpecLocked() const;  // requires mutex_
  Engine& engine_;
  std::mutex applyMutex_;  // serialises apply/rebuild (slow: model loads)
  std::mutex mutex_;       // guards registry_/spec_ (held only briefly)
  std::map<std::string, std::shared_ptr<Node>> registry_;
  GraphSpec spec_;
  std::uint64_t generation_ = 0;
};

}  // namespace openamp
