#pragma once
#include <doctest/doctest.h>

#include <unistd.h>

#include <cmath>
#include <fstream>
#include <set>
#include <filesystem>
#include <string>
#include <vector>

#include "engine.h"
#include "offline.h"

namespace openamp::test {

inline std::string model(const std::string& name) { return std::string(NAM_EXAMPLE_MODELS) + "/" + name; }

inline std::filesystem::path tmpDir() {
  auto p = std::filesystem::temp_directory_path() / ("openamp-test-" + std::to_string(::getpid()));
  std::filesystem::create_directories(p);
  return p;
}

inline std::string synthIrFile(double ms = 100, double sr = 48000) {
  const auto path = tmpDir() / ("ir_" + std::to_string(int(ms)) + "_" + std::to_string(int(sr)) + ".wav");
  if (!std::filesystem::exists(path)) {
    AudioData a;
    a.sampleRate = sr;
    a.channels = 1;
    a.data.push_back(synthCabIR(sr, ms));
    writeAudioFile(path.string(), a);
  }
  return path.string();
}

inline EngineConfig testConfig(int block = 64) {
  EngineConfig c;
  c.blockSize = block;
  c.startupMuteMs = 0.f;
  c.startupFadeMs = 0.02f;
  return c;
}

inline AudioData mono(std::vector<float> v, double sr = 48000) {
  AudioData a;
  a.sampleRate = sr;
  a.channels = 1;
  a.data.push_back(std::move(v));
  return a;
}

inline float peak(const std::vector<float>& v, std::size_t from = 0, std::size_t to = SIZE_MAX) {
  float m = 0;
  for (std::size_t i = from; i < std::min(to, v.size()); ++i) m = std::max(m, std::fabs(v[i]));
  return m;
}
inline double rms(const std::vector<float>& v, std::size_t from = 0, std::size_t to = SIZE_MAX) {
  double s = 0;
  std::size_t n = 0;
  for (std::size_t i = from; i < std::min(to, v.size()); ++i, ++n) s += double(v[i]) * v[i];
  return n ? std::sqrt(s / double(n)) : 0.0;
}
// Largest sample-to-sample step: a click detector for smooth test signals.
inline float maxStep(const std::vector<float>& v, std::size_t from = 1, std::size_t to = SIZE_MAX) {
  float m = 0;
  for (std::size_t i = std::max<std::size_t>(1, from); i < std::min(to, v.size()); ++i) m = std::max(m, std::fabs(v[i] - v[i - 1]));
  return m;
}
inline bool allFinite(const std::vector<float>& v) {
  for (float x : v)
    if (!std::isfinite(x)) return false;
  return true;
}

// Processes a single node directly (outside a graph) on mono/stereo buffers.
inline std::vector<std::vector<float>> runNode(Node& n, const std::vector<std::vector<float>>& in, int block = 64) {
  const std::size_t len = in.empty() ? 0 : in[0].size();
  std::vector<std::vector<float>> out(n.numOutputs(), std::vector<float>(len, 0.f));
  std::vector<const float*> ip(std::max(1, n.numInputs()));
  std::vector<float*> op(std::max(1, n.numOutputs()));
  for (std::size_t pos = 0; pos + block <= len; pos += block) {
    for (int c = 0; c < n.numInputs(); ++c) ip[c] = in[std::min<std::size_t>(c, in.size() - 1)].data() + pos;
    for (int c = 0; c < n.numOutputs(); ++c) op[c] = out[c].data() + pos;
    RtScope rt;
    n.process(ip.data(), op.data(), block);
  }
  return out;
}

}  // namespace openamp::test
