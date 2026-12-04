// Tuner support: a lock-free tap that keeps the latest input samples, and a
// YIN pitch detector (de Cheveigné & Kawahara, JASA 2002) that runs off the
// audio thread on the tap's newest window.
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace openamp {

// One writer (the audio thread) keeps appending; one reader copies the newest
// n samples. The writer never waits and never allocates. Samples are relaxed
// atomics, so a read racing a write is defined; it works like a seqlock: the
// writer announces how far it is about to write before touching the samples,
// and the reader retries if that reached into the window it just copied.
class SampleTap {
 public:
  explicit SampleTap(int capacityPow2 = 8192);
  int capacity() const noexcept { return int(mask_ + 1); }
  void write(const float* x, int n) noexcept;  // audio thread
  // Samples written so far (a position to pass as `since`).
  std::uint64_t written() const noexcept { return w_.load(std::memory_order_acquire); }
  // Copies the newest n samples (oldest first). False until n samples were
  // written after position `since`, or if the writer kept lapping the copy.
  bool readLatest(float* dst, int n, std::uint64_t since = 0) const noexcept;

 private:
  std::unique_ptr<std::atomic<float>[]> buf_;
  std::uint64_t mask_;
  std::atomic<std::uint64_t> w_{0};        // samples complete
  std::atomic<std::uint64_t> pending_{0};  // samples being written (>= w_)
};

struct Pitch {
  float hz = 0.f;       // 0 when there is no clear pitch
  float clarity = 0.f;  // 1 - YIN aperiodicity at the chosen lag (0..1)
  float levelDb = -120.f;
};

class PitchDetector {
 public:
  // minHz sets the analysis window (one period of the lowest note).
  void prepare(double sampleRate, float minHz = 45.f, float maxHz = 1400.f);
  int needed() const noexcept { return window_ + tauMax_ + 2; }
  Pitch detect(const float* x, int n);  // n >= needed(); allocation-free after prepare

  float threshold = 0.15f;      // YIN absolute threshold
  float gateDb = -55.f;         // quieter than this: no pitch

 private:
  double sr_ = 48000.0;
  int tauMin_ = 2, tauMax_ = 2, window_ = 1;
  std::vector<float> d_;
};

// Shows a reading only once two frames in a row agree (within half a semitone,
// or both silent); otherwise it holds what it showed, starting from nothing.
// One stray frame (an octave slip, a pick transient, a dropout) never reaches
// the display; a new note appears one frame later.
class PitchSmoother {
 public:
  float push(float hz) noexcept;
  void reset() noexcept { started_ = false; shown_ = 0.f; }

 private:
  bool started_ = false;
  float prev_ = 0.f, shown_ = 0.f;
};

struct NoteReading {
  std::string name;  // "E", "F#"...
  int octave = 0;
  float cents = 0.f;  // -50..+50 from the nearest equal-tempered note
  int midi = 0;
};
NoteReading nearestNote(float hz, float a4 = 440.f);

}  // namespace openamp
