// Real-time utilities shared by the engine. Everything in this header that is
// called from the audio thread is allocation-free, lock-free and does no I/O.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <vector>

namespace openamp {

constexpr int kMaxChannels = 8;

// ---------------------------------------------------------------------------
// Audio-thread allocation accounting (see rt_alloc.cpp). The audio thread marks
// itself with RtScope; operator new called while inside the scope increments a
// global counter that is exported through telemetry and asserted on in tests.
namespace rtalloc {
std::uint64_t count() noexcept;          // total allocations seen on RT-marked threads
void reset() noexcept;
bool inRtScope() noexcept;
void enter() noexcept;
void leave() noexcept;
}  // namespace rtalloc

struct RtScope {
  RtScope() noexcept { rtalloc::enter(); }
  ~RtScope() { rtalloc::leave(); }
  RtScope(const RtScope&) = delete;
  RtScope& operator=(const RtScope&) = delete;
};

// ---------------------------------------------------------------------------
// Flush denormals to zero for the lifetime of the scope (x86 SSE MXCSR, AArch64 FPCR).
class ScopedNoDenormals {
 public:
  ScopedNoDenormals() noexcept;
  ~ScopedNoDenormals();

 private:
  std::uintptr_t saved_ = 0;
};

inline std::uint64_t monotonicNanos() noexcept {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);  // vDSO, no syscall in practice
  return std::uint64_t(ts.tv_sec) * 1000000000ull + std::uint64_t(ts.tv_nsec);
}

inline float dbToGain(float db) noexcept { return db <= -120.f ? 0.f : std::pow(10.f, db * 0.05f); }
inline float gainToDb(float g) noexcept { return g <= 1e-6f ? -120.f : 20.f * std::log10(g); }

// ---------------------------------------------------------------------------
// Single-producer single-consumer bounded queue (wait-free). T must be trivially
// copyable so push/pop never allocate.
template <typename T>
class SpscQueue {
 public:
  explicit SpscQueue(std::size_t capacityPow2 = 1024) {
    std::size_t cap = 1;
    while (cap < capacityPow2) cap <<= 1;
    buffer_.resize(cap);
    mask_ = cap - 1;
  }
  bool push(const T& v) noexcept {
    const auto head = head_.load(std::memory_order_relaxed);
    const auto tail = tail_.load(std::memory_order_acquire);
    if (head - tail > mask_) return false;
    buffer_[head & mask_] = v;
    head_.store(head + 1, std::memory_order_release);
    return true;
  }
  bool pop(T& out) noexcept {
    const auto tail = tail_.load(std::memory_order_relaxed);
    const auto head = head_.load(std::memory_order_acquire);
    if (tail == head) return false;
    out = buffer_[tail & mask_];
    tail_.store(tail + 1, std::memory_order_release);
    return true;
  }
  std::size_t capacity() const noexcept { return mask_ + 1; }

 private:
  std::vector<T> buffer_;
  std::size_t mask_ = 0;
  alignas(64) std::atomic<std::size_t> head_{0};
  alignas(64) std::atomic<std::size_t> tail_{0};
};

// Objects the audio thread stops using are handed back to a non-RT thread for
// destruction through a RetireQueue; the audio thread never frees memory.
struct Retired {
  void* ptr = nullptr;
  void (*destroy)(void*) = nullptr;
};

class RetireQueue {
 public:
  explicit RetireQueue(std::size_t cap = 256) : q_(cap) {}
  template <typename T>
  bool retire(T* p) noexcept {  // audio thread
    if (!p) return true;
    return q_.push(Retired{p, [](void* x) { delete static_cast<T*>(x); }});
  }
  std::size_t drain() {  // non-RT thread
    Retired r;
    std::size_t n = 0;
    while (q_.pop(r)) {
      r.destroy(r.ptr);
      ++n;
    }
    return n;
  }

 private:
  SpscQueue<Retired> q_;
};

// ---------------------------------------------------------------------------
// Linear-ramp parameter smoother. setTarget() and next() are called on the audio
// thread only; cross-thread parameter values arrive through std::atomic<float>.
class Smoothed {
 public:
  void prepare(double sampleRate, float rampMs, float initial) noexcept {
    rampSamples_ = std::max(1, int(sampleRate * rampMs * 0.001));
    current_ = target_ = initial;
    remaining_ = 0;
    step_ = 0.f;
  }
  void setTarget(float t) noexcept {
    if (t == target_) return;
    target_ = t;
    remaining_ = rampSamples_;
    step_ = (target_ - current_) / float(rampSamples_);
  }
  void snap(float v) noexcept {
    current_ = target_ = v;
    remaining_ = 0;
  }
  float next() noexcept {
    if (remaining_ > 0) {
      current_ += step_;
      if (--remaining_ == 0) current_ = target_;
    }
    return current_;
  }
  bool isSmoothing() const noexcept { return remaining_ > 0; }
  float current() const noexcept { return current_; }
  float target() const noexcept { return target_; }

 private:
  float current_ = 0.f, target_ = 0.f, step_ = 0.f;
  int rampSamples_ = 1, remaining_ = 0;
};

// Peak meter written by the audio thread and read/reset by the control thread.
struct PeakMeter {
  std::atomic<float> peak{0.f};
  std::atomic<std::uint32_t> clips{0};  // samples with |x| >= 1.0 since last read
  void update(const float* x, int n) noexcept {
    float m = 0.f;
    std::uint32_t c = 0;
    for (int i = 0; i < n; ++i) {
      const float a = std::fabs(x[i]);
      m = a > m ? a : m;
      c += a >= 1.0f ? 1u : 0u;
    }
    if (m > peak.load(std::memory_order_relaxed)) peak.store(m, std::memory_order_relaxed);
    if (c) clips.fetch_add(c, std::memory_order_relaxed);
  }
  float takePeak() noexcept { return peak.exchange(0.f, std::memory_order_relaxed); }
  std::uint32_t takeClips() noexcept { return clips.exchange(0, std::memory_order_relaxed); }
};

// 64-byte aligned float buffer, allocated off the audio thread.
class AlignedBuffer {
 public:
  AlignedBuffer() = default;
  explicit AlignedBuffer(std::size_t n) { resize(n); }
  void resize(std::size_t n);
  float* data() noexcept { return data_.get(); }
  const float* data() const noexcept { return data_.get(); }
  std::size_t size() const noexcept { return size_; }
  void clear() noexcept {
    if (size_) std::fill(data_.get(), data_.get() + size_, 0.f);
  }

 private:
  struct Free {
    void operator()(float* p) const noexcept;
  };
  std::unique_ptr<float, Free> data_;
  std::size_t size_ = 0;
};

}  // namespace openamp
