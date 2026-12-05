// The real-time engine: runs the current CompiledGraph on fixed internal blocks,
// swaps graphs at block boundaries behind a short fade, keeps outputs muted at
// startup, and records telemetry (DSP time vs deadline, xruns, meters).
#pragma once

#include <array>
#include <atomic>
#include <memory>

#include "dsp/pitch.h"
#include "graph.h"
#include "rt.h"

namespace openamp {

struct EngineConfig {
  double sampleRate = 48000.0;
  int blockSize = 64;  // internal block; host buffers must be a multiple of it
  int inputs = 2;
  int outputs = 2;
  float swapFadeMs = 6.f;        // fade-out + fade-in around a structural graph swap
  float startupMuteMs = 300.f;   // silence after the first graph arrives (prewarm / settle)
  float startupFadeMs = 200.f;   // then fade in
};

class Engine {
 public:
  explicit Engine(EngineConfig cfg);
  ~Engine();

  // ---- configuration (non-RT)
  double sampleRate() const noexcept { return cfg_.sampleRate; }
  int blockSize() const noexcept { return blockSize_.load(); }
  int numInputs() const noexcept { return cfg_.inputs; }
  int numOutputs() const noexcept { return cfg_.outputs; }
  void setSampleRate(double sr) {
    cfg_.sampleRate = sr;
    muteGain_.prepare(sr, 20.f, 1.f);
  }
  void setBlockSize(int b) { blockSize_.store(b); }
  const EngineConfig& config() const noexcept { return cfg_; }
  GraphManager& graph() noexcept { return graph_; }

  // ---- graph handoff (non-RT)
  void submit(std::unique_ptr<CompiledGraph> g);
  std::size_t collectGarbage();  // destroy retired graphs / node slots
  bool hasGraph() const noexcept { return liveGeneration_.load() != 0; }
  std::uint64_t liveGeneration() const noexcept { return liveGeneration_.load(); }
  // Non-zero when the host asked for a block size the current plan cannot serve.
  int requestedBlockSize() const noexcept { return requestedBlock_.load(); }
  void clearRequestedBlockSize() noexcept { requestedBlock_.store(0); }

  // ---- RT entry. Any n; n must be a multiple of the internal block size or the
  // block is silenced and a rebuild is requested.
  void process(const float* const* in, float* const* out, int n) noexcept;

  // ---- control (any thread)
  std::atomic<bool> masterMute{false};
  // Tuner: while on, the audio thread copies one input into a tap; telemetry
  // then carries the detected pitch. `tunerMute` silences the output meanwhile
  // without touching the user's mute.
  void setTuner(bool on, int channel, bool mute) noexcept;
  bool tunerOn() const noexcept { return tunerOn_.load(std::memory_order_relaxed); }
  json tunerJson();  // non-RT; null when the tuner is off
  void noteXrun() noexcept { xruns_.fetch_add(1, std::memory_order_relaxed); }
  SpscQueue<MidiEvent>& midiIn() noexcept { return midi_; }
  // Audio thread, before process(): MIDI for this period (frames within it, in
  // order) to play the instruments. Dropped past kMaxRtMidi per period.
  void addMidi(const MidiEvent& e) noexcept {
    if (rtMidiCount_ < kMaxRtMidi) rtMidi_[std::size_t(rtMidiCount_++)] = e;
  }
  static constexpr int kMaxRtMidi = 512;

  struct Telemetry {
    std::uint64_t callbacks, frames, xruns, deadlineMisses, rtAllocs, swaps, badBlocks, generation;
    double sampleRate;
    int blockSize, hostBlock;
    double dspAvgUs, dspMaxUs, periodUs, loadAvgPct, loadMaxPct;
    std::array<std::uint64_t, 6> loadHistogram;  // <25, <50, <75, <90, <100, >=100 %
    std::string state;
  };
  // Reads counters; max values and meters are reset by each call.
  Telemetry telemetry() noexcept;
  json telemetryJson(bool includeMeters = true);
  std::array<PeakMeter, kMaxChannels> inputMeters;
  std::array<PeakMeter, kMaxChannels> outputMeters;  // post-fade, what the DAC gets

 private:
  void runBlock(const float* const* in, float* const* out, int offset, int n) noexcept;
  CompiledGraph* takePending(int hostBlock) noexcept;

  EngineConfig cfg_;
  std::atomic<int> blockSize_;
  GraphManager graph_;

  // Graph handoff
  std::atomic<CompiledGraph*> pending_{nullptr};
  std::atomic<int> pendingBlock_{0};  // block size of the last submitted graph (hint)
  CompiledGraph* current_ = nullptr;  // audio thread only
  RetireQueue retired_{64};
  std::atomic<std::uint64_t> liveGeneration_{0};
  std::atomic<int> requestedBlock_{0};

  // Fades (audio thread only)
  enum class State { Empty, StartupMute, FadingIn, Running, FadingOut };
  State state_ = State::Empty;
  float fadeGain_ = 0.f, fadeStep_ = 0.f;
  std::int64_t startupWait_ = 0;
  Smoothed muteGain_;
  std::atomic<int> publicState_{0};

  // Telemetry
  std::atomic<std::uint64_t> callbacks_{0}, frames_{0}, xruns_{0}, misses_{0}, swaps_{0}, badBlocks_{0};
  std::atomic<std::uint64_t> dspNsMax_{0}, dspNsSum_{0}, dspCount_{0};
  std::atomic<int> hostBlock_{0};
  std::array<std::atomic<std::uint64_t>, 6> hist_{};
  SpscQueue<MidiEvent> midi_{512};
  std::array<MidiEvent, kMaxRtMidi> rtMidi_{}, rtBlockMidi_{};
  int rtMidiCount_ = 0, rtMidiPos_ = 0;

  // Tuner
  std::atomic<bool> tunerOn_{false}, tunerMute_{false}, tunerResetPending_{false};
  std::atomic<int> tunerChannel_{0};
  std::atomic<std::uint64_t> tunerSince_{0};  // tap position when the tuner went on
  SampleTap tunerTap_{16384};
  PitchDetector pitch_;          // telemetry thread only
  PitchSmoother smooth_;         // telemetry thread only
  std::vector<float> tapBuf_;    // telemetry thread only: raw input
  std::vector<float> pitchBuf_;  // telemetry thread only: decimated to <= 48 kHz
  int pitchDecim_ = 1;
  double pitchRate_ = 0.0;
  json lastTuner_;
  std::uint64_t lastTunerFrames_ = 0;
};

}  // namespace openamp
