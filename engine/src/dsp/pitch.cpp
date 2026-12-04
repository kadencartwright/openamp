#include "dsp/pitch.h"

#include <algorithm>
#include <cmath>

namespace openamp {

SampleTap::SampleTap(int capacityPow2) {
  std::uint64_t cap = 1;
  while (cap < std::uint64_t(std::max(2, capacityPow2))) cap <<= 1;
  buf_.reset(new std::atomic<float>[cap]);
  for (std::uint64_t i = 0; i < cap; ++i) buf_[i].store(0.f, std::memory_order_relaxed);
  mask_ = cap - 1;
}

void SampleTap::write(const float* x, int n) noexcept {
  const std::uint64_t w = w_.load(std::memory_order_relaxed);
  pending_.store(w + std::uint64_t(n), std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);  // announce before overwriting
  for (int i = 0; i < n; ++i) buf_[(w + std::uint64_t(i)) & mask_].store(x[i], std::memory_order_relaxed);
  w_.store(w + std::uint64_t(n), std::memory_order_release);
}

bool SampleTap::readLatest(float* dst, int n, std::uint64_t since) const noexcept {
  if (n <= 0 || std::uint64_t(n) > mask_ + 1) return false;
  for (int attempt = 0; attempt < 4; ++attempt) {
    const std::uint64_t end = w_.load(std::memory_order_acquire);
    if (end < since || end - since < std::uint64_t(n)) return false;
    const std::uint64_t start = end - std::uint64_t(n);
    for (int i = 0; i < n; ++i) dst[i] = buf_[(start + std::uint64_t(i)) & mask_].load(std::memory_order_relaxed);
    // If the copy saw any sample of a later write, it also sees that write's
    // announcement (fence pairing); the copy is good if no write reached back
    // onto [start, end).
    std::atomic_thread_fence(std::memory_order_acquire);
    const std::uint64_t reach = pending_.load(std::memory_order_relaxed);
    if (reach - start <= mask_ + 1) return true;
  }
  return false;
}

void PitchDetector::prepare(double sampleRate, float minHz, float maxHz) {
  sr_ = sampleRate;
  tauMin_ = std::max(2, int(std::floor(sr_ / double(maxHz))));
  tauMax_ = std::max(tauMin_ + 2, int(std::ceil(sr_ / double(minHz))));
  window_ = tauMax_;  // the window holds one period of the lowest note (d(τ) needs window + τ)
  d_.assign(std::size_t(tauMax_ + 2), 0.f);
}

Pitch PitchDetector::detect(const float* x, int n) {
  Pitch out;
  if (n < needed()) return out;
  // Use the newest samples.
  x += n - needed();
  double energy = 0.0;
  for (int i = 0; i < window_; ++i) energy += double(x[i]) * x[i];
  const double rms = std::sqrt(energy / window_);
  out.levelDb = rms > 1e-9 ? float(20.0 * std::log10(rms)) : -120.f;
  if (out.levelDb < gateDb) return out;

  // Difference function d(τ) and its cumulative-mean-normalised form d'(τ).
  d_[0] = 1.f;
  double running = 0.0;
  for (int tau = 1; tau <= tauMax_ + 1; ++tau) {
    double s = 0.0;
    for (int j = 0; j < window_; ++j) {
      const double diff = double(x[j]) - double(x[j + tau]);
      s += diff * diff;
    }
    running += s;
    d_[std::size_t(tau)] = running > 0.0 ? float(s * tau / running) : 1.f;
  }

  // First dip under the threshold, then walk down to its local minimum.
  int tau = -1;
  for (int t = tauMin_; t <= tauMax_; ++t) {
    if (d_[std::size_t(t)] < threshold) {
      while (t + 1 <= tauMax_ && d_[std::size_t(t + 1)] < d_[std::size_t(t)]) ++t;
      tau = t;
      break;
    }
  }
  if (tau < 0) return out;

  // Parabolic interpolation around the minimum for sub-sample lag.
  const float a = d_[std::size_t(tau - 1)], b = d_[std::size_t(tau)], c = d_[std::size_t(tau + 1)];
  const float den = a + c - 2.f * b;
  const float shift = std::fabs(den) > 1e-12f ? std::clamp(0.5f * (a - c) / den, -0.5f, 0.5f) : 0.f;
  out.hz = float(sr_ / (double(tau) + shift));
  out.clarity = std::clamp(1.f - b, 0.f, 1.f);
  return out;
}

float PitchSmoother::push(float hz) noexcept {
  if (!started_) {  // nothing to agree with yet
    started_ = true;
    prev_ = hz;
    return shown_;
  }
  const bool agree = (hz <= 0.f && prev_ <= 0.f) ||
                     (hz > 0.f && prev_ > 0.f && std::fabs(std::log2(double(hz) / double(prev_))) < 1.0 / 24.0);
  prev_ = hz;
  if (agree) shown_ = hz;
  return shown_;
}

NoteReading nearestNote(float hz, float a4) {
  static const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  NoteReading r;
  if (!(hz > 0.f)) return r;
  const double midi = 69.0 + 12.0 * std::log2(double(hz) / double(a4));
  r.midi = int(std::lround(midi));
  r.cents = float((midi - r.midi) * 100.0);
  r.name = names[((r.midi % 12) + 12) % 12];
  r.octave = r.midi / 12 - 1;
  return r;
}

}  // namespace openamp
