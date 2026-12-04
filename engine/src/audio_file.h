#pragma once
#include <string>
#include <vector>

namespace openamp {

struct AudioData {
  double sampleRate = 0;
  int channels = 0;
  std::vector<std::vector<float>> data;  // [channel][frame]
  std::size_t frames() const { return data.empty() ? 0 : data[0].size(); }
};

AudioData readAudioFile(const std::string& path);  // throws std::runtime_error
// Writes 32-bit float WAV (or 24-bit PCM when pcm24 is set).
void writeAudioFile(const std::string& path, const AudioData& audio, bool pcm24 = false);

}  // namespace openamp
