#include "offline.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace openamp {

AudioData renderOffline(Engine& engine, const AudioData& input, int hostBlock, double tailSeconds, OfflineStats* stats) {
  const int nin = engine.numInputs(), nout = engine.numOutputs();
  const std::size_t frames = input.frames() + std::size_t(tailSeconds * engine.sampleRate());
  const std::size_t padded = ((frames + hostBlock - 1) / hostBlock) * hostBlock;
  std::vector<std::vector<float>> in(nin, std::vector<float>(padded, 0.f));
  for (int c = 0; c < nin && c < input.channels; ++c) std::copy(input.data[c].begin(), input.data[c].end(), in[c].begin());
  AudioData out;
  out.sampleRate = engine.sampleRate();
  out.channels = nout;
  out.data.assign(nout, std::vector<float>(padded, 0.f));
  std::vector<const float*> ip(nin);
  std::vector<float*> op(nout);
  if (stats) stats->callbackNs.reserve(padded / hostBlock);
  for (std::size_t pos = 0; pos < padded; pos += hostBlock) {
    for (int c = 0; c < nin; ++c) ip[c] = in[c].data() + pos;
    for (int c = 0; c < nout; ++c) op[c] = out.data[c].data() + pos;
    const auto t0 = monotonicNanos();
    engine.process(ip.data(), op.data(), hostBlock);
    const auto dt = double(monotonicNanos() - t0);
    if (stats) {
      stats->callbackNs.push_back(dt);
      stats->totalNs += dt;
    }
  }
  for (auto& ch : out.data) ch.resize(frames);
  if (stats) stats->frames = frames;
  return out;
}

std::vector<float> synthGuitarDI(double sr, double seconds, std::uint32_t seed) {
  const std::size_t n = std::size_t(sr * seconds);
  std::vector<float> out(n, 0.f);
  std::uint32_t rng = seed * 2654435761u + 12345u;
  auto rnd = [&]() {
    rng = rng * 1664525u + 1013904223u;
    return float(rng >> 8) / float(1u << 24) * 2.f - 1.f;
  };
  const double notes[] = {82.41, 110.0, 146.83, 196.0, 246.94, 329.63, 164.81, 220.0};
  const std::size_t step = std::size_t(sr * 0.5);
  int k = 0;
  for (std::size_t start = 0; start < n; start += step, ++k) {
    const double f = notes[k % 8];
    const int period = std::max(2, int(sr / f));
    std::vector<float> line(period);
    for (auto& v : line) v = rnd();
    const float amp = 0.25f + 0.1f * float(k % 3);
    std::size_t idx = 0;
    const std::size_t len = std::min(n - start, std::size_t(sr * 1.5));
    for (std::size_t i = 0; i < len; ++i) {
      const std::size_t a = idx % period, b = (idx + 1) % period;
      const float v = 0.4985f * (line[a] + line[b]);
      line[a] = v;
      ++idx;
      out[start + i] += v * amp;
    }
  }
  return out;
}

std::vector<float> synthCabIR(double sr, double ms) {
  const std::size_t n = std::max<std::size_t>(16, std::size_t(sr * ms * 0.001));
  std::vector<float> h(n, 0.f);
  // {frequency Hz, decay s, amplitude}: broad, low-Q resonances like a 1x12 cab.
  const double modes[][3] = {{105, 0.004, 0.35}, {240, 0.003, 0.4}, {900, 0.0015, 0.35}, {1800, 0.0012, 0.45},
                             {2700, 0.0010, 0.4}, {3900, 0.0008, 0.2}};
  for (const auto& m : modes)
    for (std::size_t i = 0; i < n; ++i) {
      const double t = double(i) / sr;
      h[i] += float(m[2] * std::exp(-t / m[1]) * std::sin(2.0 * M_PI * m[0] * t));
    }
  h[0] += 1.0f;
  float lp = 0.f;
  const float a = float(1.0 - std::exp(-2.0 * M_PI * 5000.0 / sr));
  for (auto& v : h) v = (lp += (v - lp) * a);
  return h;
}

std::vector<float> synthSine(double sr, double seconds, double hz, float amp) {
  std::vector<float> v(std::size_t(sr * seconds));
  for (std::size_t i = 0; i < v.size(); ++i) v[i] = amp * float(std::sin(2.0 * M_PI * hz * double(i) / sr));
  return v;
}

Percentiles percentiles(std::vector<double> v) {
  if (v.empty()) return {0, 0, 0, 0, 0};
  std::sort(v.begin(), v.end());
  auto at = [&](double q) { return v[std::min(v.size() - 1, std::size_t(q * double(v.size() - 1) + 0.5))]; };
  const double mean = std::accumulate(v.begin(), v.end(), 0.0) / double(v.size());
  return {mean, at(0.5), at(0.99), at(0.999), v.back()};
}

}  // namespace openamp
