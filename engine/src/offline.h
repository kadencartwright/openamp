// Offline (faster than real time) rendering and synthetic test signals. Uses the
// exact same Engine/graph code path as the live backends.
#pragma once
#include <cstdint>
#include <vector>

#include "audio_file.h"
#include "engine.h"

namespace openamp {

struct OfflineStats {
  std::vector<double> callbackNs;  // processing time per host callback
  double totalNs = 0;
  std::size_t frames = 0;
};

// Renders `input` (resized/padded to the engine's input count) through the
// engine's current graph. tailSeconds of silence is appended.
AudioData renderOffline(Engine& engine, const AudioData& input, int hostBlock, double tailSeconds, OfflineStats* stats);

// Deterministic guitar-like DI test signal: Karplus-Strong plucks over several
// strings at roughly instrument level (peaks around -12 dBFS).
std::vector<float> synthGuitarDI(double sampleRate, double seconds, std::uint32_t seed = 1);
// Synthetic, clearly non-measured cabinet-like IR (decaying resonances, 1-pole
// low-pass, ~5 kHz roll-off). For tests/benchmarks only; not a real cab capture.
std::vector<float> synthCabIR(double sampleRate, double ms);
std::vector<float> synthSine(double sampleRate, double seconds, double hz, float amp);

struct Percentiles {
  double mean, p50, p99, p999, max;
};
Percentiles percentiles(std::vector<double> v);

}  // namespace openamp
