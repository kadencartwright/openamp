#include "backend/virtual_backend.h"

#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>

#include <cstring>

#include "audio_file.h"
#include "offline.h"

namespace openamp {

VirtualBackend::VirtualBackend(Engine& engine, VirtualOptions opts) : engine_(engine), opts_(std::move(opts)) {}

VirtualBackend::~VirtualBackend() { stop(); }

void VirtualBackend::open() {
  const int nin = engine_.numInputs();
  const double sr = opts_.sampleRate;
  std::vector<float> mono;
  const std::string& s = opts_.source;
  if (s == "silence") mono.assign(std::size_t(sr), 0.f);
  else if (s == "guitar") mono = synthGuitarDI(sr, 8.0);
  else if (s.rfind("sine:", 0) == 0) mono = synthSine(sr, 1.0, std::stod(s.substr(5)), 0.25f);
  else if (s == "noise") {
    mono.resize(std::size_t(sr));
    std::uint32_t r = 7;
    for (auto& v : mono) {
      r = r * 1664525u + 1013904223u;
      v = 0.1f * (float(r >> 8) / float(1u << 24) * 2.f - 1.f);
    }
  } else if (s.rfind("wav:", 0) == 0) {
    AudioData a = readAudioFile(s.substr(4));
    if (a.sampleRate != sr) throw std::runtime_error("virtual source WAV must be at the engine rate");
    source_ = a.data;
    while (int(source_.size()) < nin) source_.push_back(source_.back());
  } else {
    throw std::runtime_error("unknown virtual source '" + s + "'");
  }
  if (source_.empty()) {
    source_.assign(nin, std::vector<float>(mono.size(), 0.f));
    source_[0] = mono;  // guitar on input 1, other inputs silent (like an instrument DI)
  }
  if (!opts_.recordPath.empty())
    record_.assign(engine_.numOutputs(), std::vector<float>(std::size_t(opts_.recordSeconds * sr), 0.f));
}

void VirtualBackend::start() {
  running_ = true;
  thread_ = std::thread([this] { run(); });
}

void VirtualBackend::stop() {
  if (!running_.exchange(false)) return;
  if (thread_.joinable()) thread_.join();
  if (!opts_.recordPath.empty() && recordPos_ > 0) {
    AudioData a;
    a.sampleRate = opts_.sampleRate;
    a.channels = int(record_.size());
    for (auto& ch : record_) a.data.emplace_back(ch.begin(), ch.begin() + std::ptrdiff_t(recordPos_));
    writeAudioFile(opts_.recordPath, a);
  }
}

void VirtualBackend::run() {
  if (opts_.realtimePriority) {
    sched_param sp{};
    sp.sched_priority = opts_.rtPriority;
    rt_ = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) == 0;
  }
  const int n = opts_.bufferSize;
  const int nin = engine_.numInputs(), nout = engine_.numOutputs();
  std::vector<std::vector<float>> inBuf(nin, std::vector<float>(n)), outBuf(nout, std::vector<float>(n));
  std::vector<const float*> ip(nin);
  std::vector<float*> op(nout);
  for (int c = 0; c < nin; ++c) ip[c] = inBuf[c].data();
  for (int c = 0; c < nout; ++c) op[c] = outBuf[c].data();
  const std::int64_t periodNs = std::int64_t(1e9 * double(n) / opts_.sampleRate);
  timespec next;
  clock_gettime(CLOCK_MONOTONIC, &next);
  auto addNs = [](timespec& t, std::int64_t ns) {
    t.tv_nsec += long(ns);
    while (t.tv_nsec >= 1000000000L) {
      t.tv_nsec -= 1000000000L;
      ++t.tv_sec;
    }
  };
  const std::size_t srcLen = source_[0].size();
  while (running_) {
    addNs(next, periodNs);
    // "Capture": copy the next period of the looped source.
    for (int c = 0; c < nin; ++c)
      for (int i = 0; i < n; ++i) inBuf[c][i] = source_[c][(sourcePos_ + std::size_t(i)) % srcLen];
    sourcePos_ = (sourcePos_ + std::size_t(n)) % srcLen;
    engine_.process(ip.data(), op.data(), n);
    if (!record_.empty() && recordPos_ + std::size_t(n) <= record_[0].size()) {
      for (int c = 0; c < nout; ++c) std::memcpy(record_[c].data() + recordPos_, op[c], sizeof(float) * n);
      recordPos_ += std::size_t(n);
    }
    periods_.fetch_add(1, std::memory_order_relaxed);
    // The output had to be ready by the end of this period.
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const std::int64_t late = (std::int64_t(now.tv_sec) - next.tv_sec) * 1000000000LL + (now.tv_nsec - next.tv_nsec);
    if (late > 0) {
      overruns_.fetch_add(1, std::memory_order_relaxed);
      engine_.noteXrun();
      if (double(late) / 1000.0 > worstLatenessUs_.load()) worstLatenessUs_.store(double(late) / 1000.0);
      if (late > periodNs) next = now;  // resync like a device would after an xrun
    }
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, nullptr);
  }
}

json VirtualBackend::status() const {
  return json{{"backend", "virtual"},
              {"sample_rate", opts_.sampleRate},
              {"buffer_size", opts_.bufferSize},
              {"source", opts_.source},
              {"realtime_priority", rt_.load()},
              {"periods", periods_.load()},
              {"overruns", overruns_.load()},
              {"worst_lateness_us", worstLatenessUs_.load()},
              {"recording", !opts_.recordPath.empty()}};
}

}  // namespace openamp
