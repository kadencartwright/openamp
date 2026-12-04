// Hardware-free real-time backend: a thread woken on absolute deadlines every
// period (like a sound card interrupt) that feeds a synthetic/WAV source through
// the engine and optionally records the output. Deadline misses are counted as
// xruns, so it measures real scheduling + DSP behaviour on this machine.
#pragma once
#include <atomic>
#include <thread>
#include <vector>

#include "backend/backend.h"

namespace openamp {

struct VirtualOptions {
  double sampleRate = 48000;
  int bufferSize = 64;
  std::string source = "guitar";  // silence | guitar | sine:<hz> | noise | wav:<path>
  std::string recordPath;         // optional WAV of the outputs
  double recordSeconds = 60;
  bool realtimePriority = true;   // try SCHED_FIFO (needs rtprio rlimit)
  int rtPriority = 70;
};

class VirtualBackend final : public AudioBackend {
 public:
  VirtualBackend(Engine& engine, VirtualOptions opts);
  ~VirtualBackend() override;
  void open() override;
  double sampleRate() const override { return opts_.sampleRate; }
  int bufferSize() const override { return opts_.bufferSize; }
  void start() override;
  void stop() override;
  json status() const override;

 private:
  void run();
  Engine& engine_;
  VirtualOptions opts_;
  std::vector<std::vector<float>> source_;  // looped input per channel
  std::vector<std::vector<float>> record_;
  std::size_t recordPos_ = 0, sourcePos_ = 0;
  std::thread thread_;
  std::atomic<bool> running_{false};
  std::atomic<bool> rt_{false};
  std::atomic<std::uint64_t> overruns_{0}, periods_{0};
  std::atomic<double> worstLatenessUs_{0};
};

}  // namespace openamp
