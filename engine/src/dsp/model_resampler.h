// Runs a NAM model at the sample rate it was trained at when the engine runs at
// another one (e.g. a 48 kHz capture on a 44.1 kHz-only USB interface), the way
// the official NAM plugin does: upstream AudioDSPTools' Lanczos resampling
// container (input -> model rate -> model -> engine rate).
//
// Buffers are sized in Reset() (loader thread); ProcessBlock() then neither
// allocates nor locks, as long as the processing function is a std::function
// whose target fits its small-object buffer (one pointer capture does).
#pragma once

namespace iplug {
// The upstream header expects iPlug2's constants.
inline constexpr double PI = 3.141592653589793238462643383279502884;
}  // namespace iplug
#ifndef DEFAULT_BLOCK_SIZE
#define DEFAULT_BLOCK_SIZE 1024  // only a default argument; we always pass the block size
#endif

#include <dsp/ResamplingContainer/ResamplingContainer.h>

namespace openamp {
// Mono; Lanczos A = 12 (as in NAM's plugin): ~0.5 ms each way at 44.1/48 kHz.
using ModelResampler = dsp::ResamplingContainer<float, 1, 12>;
}  // namespace openamp
