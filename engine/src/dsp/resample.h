#pragma once
#include <vector>

namespace openamp {
// Offline (non-RT) band-limited resampler: Kaiser-windowed sinc. Used for IRs
// whose file sample rate differs from the engine rate.
std::vector<float> resampleOffline(const std::vector<float>& in, double srcRate, double dstRate);
}  // namespace openamp
