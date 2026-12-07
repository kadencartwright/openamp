// Audio graph node interface.
//
// Threading contract:
//  * construct / prepare / loadAsset / info / collectGarbage: non-RT threads only.
//  * process: audio thread only; must not allocate, lock, block or do I/O.
//  * setParam / bypass: any thread (lock-free atomics); the audio thread smooths.
#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "json.hpp"
#include "rt.h"

namespace openamp {

using json = nlohmann::json;

// One MIDI channel message (1-3 bytes). `frame` is the offset within the
// audio block it belongs to.
struct MidiEvent {
  std::uint32_t frame;
  std::uint8_t size;
  std::uint8_t data[3];
};

struct ParamDesc {
  enum class Kind { Continuous, Toggle, Choice };
  std::string id;
  std::string name;
  std::string unit;
  float min = 0.f, max = 1.f, def = 0.f;
  Kind kind = Kind::Continuous;
  std::vector<std::string> choices;  // Kind::Choice: value is the index
  bool logScale = false;             // UI hint
  json toJson() const;

  static ParamDesc cont(std::string id, std::string name, std::string unit, float min, float max, float def,
                        bool log = false) {
    ParamDesc p;
    p.id = std::move(id);
    p.name = std::move(name);
    p.unit = std::move(unit);
    p.min = min;
    p.max = max;
    p.def = def;
    p.logScale = log;
    return p;
  }
  static ParamDesc toggle(std::string id, std::string name, bool def) {
    ParamDesc p = cont(std::move(id), std::move(name), "", 0.f, 1.f, def ? 1.f : 0.f);
    p.kind = Kind::Toggle;
    return p;
  }
  static ParamDesc choice(std::string id, std::string name, std::vector<std::string> choices, int def) {
    ParamDesc p = cont(std::move(id), std::move(name), "", 0.f, float(choices.size() - 1), float(def));
    p.kind = Kind::Choice;
    p.choices = std::move(choices);
    return p;
  }
};

class NodeError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

class Node {
 public:
  Node(std::string id, std::string type, int numInputs, int numOutputs, std::vector<ParamDesc> params);
  virtual ~Node();
  Node(const Node&) = delete;
  Node& operator=(const Node&) = delete;

  const std::string& id() const noexcept { return id_; }
  const std::string& type() const noexcept { return type_; }
  int numInputs() const noexcept { return numInputs_; }
  int numOutputs() const noexcept { return numOutputs_; }

  // ---- non-RT
  virtual void prepare(double sampleRate, int maxBlock);
  bool prepared() const noexcept { return prepared_; }
  double sampleRate() const noexcept { return sampleRate_; }
  int maxBlock() const noexcept { return maxBlock_; }
  // Structural config this node was built from; a node is reused across graph
  // rebuilds only if type and structural config are identical.
  const json& structuralConfig() const noexcept { return structural_; }
  void setStructuralConfig(json c) { structural_ = std::move(c); }
  // Replace the node's asset (model / IR file). Loads and prepares on the calling
  // (non-RT) thread, then hands the result to the audio thread, which crossfades.
  virtual void loadAsset(const json& asset);
  virtual json asset() const;  // currently requested asset (json null if none)
  virtual json info() const;   // asset metadata for the UI
  virtual void collectGarbage() {}
  virtual bool bypassable() const noexcept { return true; }
  // Gain reduction (dB, the most since the last call) for nodes that compress;
  // negative for nodes that don't. Called from the control thread.
  virtual float takeGainReductionDb() noexcept { return -1.f; }

  // ---- RT
  virtual void process(const float* const* in, float* const* out, int n) noexcept = 0;
  // Instruments: the MIDI for the next process() call (frames within that
  // block, in order), handed over just before it. allNotesOff() comes when the
  // block is bypassed, so nothing hangs while it is not processed.
  virtual bool acceptsMidi() const noexcept { return false; }
  virtual void midi(const MidiEvent* ev, int count) noexcept {
    (void)ev;
    (void)count;
  }
  virtual void allNotesOff() noexcept {}

  // ---- params (any thread)
  const std::vector<ParamDesc>& params() const noexcept { return params_; }
  int paramIndex(const std::string& id) const noexcept;
  void setParam(int index, float value) noexcept;
  bool setParam(const std::string& id, float value) noexcept;
  float param(int index) const noexcept { return values_[index].load(std::memory_order_relaxed); }

  std::atomic<bool> bypass{false};
  std::array<PeakMeter, kMaxChannels> outMeters;
  std::atomic<std::uint64_t> nonFinite{0};  // blocks in which NaN/Inf output was replaced by silence

  // DSP time of this block, written by the audio thread. Sum/calls/max are
  // taken (and reset) by each telemetry read; peak and overruns run until
  // reset_dsp. `overruns`: engine periods over their deadline in which this
  // block took the most time.
  struct DspStats {
    std::atomic<std::uint64_t> nsSum{0}, calls{0}, nsMax{0}, nsPeak{0}, overruns{0};
    std::uint64_t periodNs = 0;  // audio thread only: this period's time so far
    void add(std::uint64_t ns) noexcept {
      nsSum.fetch_add(ns, std::memory_order_relaxed);
      calls.fetch_add(1, std::memory_order_relaxed);
      if (ns > nsMax.load(std::memory_order_relaxed)) nsMax.store(ns, std::memory_order_relaxed);
      if (ns > nsPeak.load(std::memory_order_relaxed)) nsPeak.store(ns, std::memory_order_relaxed);
      periodNs += ns;
    }
  } dsp;

  json describe() const;  // id, type, io, params with current values, bypass, info

 protected:
  // Called after setParam stored a new value (on the caller's thread, which
  // may be the audio thread): must be lock-free and allocation-free.
  virtual void onParam(int index) noexcept { (void)index; }
  double sampleRate_ = 48000.0;
  int maxBlock_ = 64;
  bool prepared_ = false;
  mutable std::mutex assetMutex_;  // guards asset_ (non-RT only)
  json asset_;

 private:
  std::string id_, type_;
  int numInputs_, numOutputs_;
  std::vector<ParamDesc> params_;
  std::unique_ptr<std::atomic<float>[]> values_;
  json structural_;
};

// Helper for nodes that hot-swap a heavyweight processing "slot" (a NAM model, a
// convolution kernel) with an equal-power-ish linear crossfade on the audio thread.
template <typename Slot>
class SlotSwapper {
 public:
  ~SlotSwapper() {
    delete current_;
    delete next_;
    delete pending_.exchange(nullptr);
    retire_.drain();
  }
  // non-RT: publish a fully prepared slot.
  void publish(std::unique_ptr<Slot> s) {
    Slot* old = pending_.exchange(s.release(), std::memory_order_acq_rel);
    delete old;  // never seen by the audio thread
  }
  // non-RT: install without crossfade before the node is ever processed.
  void installInitial(std::unique_ptr<Slot> s) {
    delete current_;
    current_ = s.release();
  }
  void collectGarbage() { retire_.drain(); }

  // RT: call once at the start of each block.
  void beginBlock(int fadeSamples) noexcept {
    if (!next_) {
      if (Slot* p = pending_.exchange(nullptr, std::memory_order_acq_rel)) {
        if (!current_) {
          current_ = p;
        } else {
          next_ = p;
          fadePos_ = 0;
          fadeLen_ = fadeSamples > 0 ? fadeSamples : 1;
        }
      }
    }
  }
  Slot* current() noexcept { return current_; }
  Slot* next() noexcept { return next_; }
  bool crossfading() const noexcept { return next_ != nullptr; }
  // RT: mix a (current) and b (next) into out over n samples; finishes the swap.
  void mix(const float* a, const float* b, float* out, int n, bool lastChannel) noexcept {
    const float inv = 1.f / float(fadeLen_);
    int pos = fadePos_;
    for (int i = 0; i < n; ++i) {
      const float t = pos < fadeLen_ ? float(pos) * inv : 1.f;
      out[i] = a[i] * (1.f - t) + b[i] * t;
      ++pos;
    }
    if (lastChannel) {
      fadePos_ = pos;
      if (fadePos_ >= fadeLen_) {
        retire_.retire(current_);
        current_ = next_;
        next_ = nullptr;
      }
    }
  }

 private:
  Slot* current_ = nullptr;
  Slot* next_ = nullptr;
  std::atomic<Slot*> pending_{nullptr};
  int fadePos_ = 0, fadeLen_ = 1;
  RetireQueue retire_{64};
};

}  // namespace openamp
