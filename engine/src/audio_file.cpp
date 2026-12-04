#include "audio_file.h"

#include <sndfile.h>

#include <stdexcept>

namespace openamp {

AudioData readAudioFile(const std::string& path) {
  SF_INFO info{};
  SNDFILE* f = sf_open(path.c_str(), SFM_READ, &info);
  if (!f) throw std::runtime_error("cannot open audio file '" + path + "': " + sf_strerror(nullptr));
  if (info.channels <= 0 || info.frames < 0) {
    sf_close(f);
    throw std::runtime_error("invalid audio file '" + path + "'");
  }
  constexpr sf_count_t kMaxFrames = sf_count_t(48000) * 60 * 30;  // 30 minutes
  if (info.frames > kMaxFrames) {
    sf_close(f);
    throw std::runtime_error("audio file too long: " + path);
  }
  std::vector<float> interleaved(std::size_t(info.frames) * info.channels);
  const sf_count_t got = sf_readf_float(f, interleaved.data(), info.frames);
  sf_close(f);
  AudioData a;
  a.sampleRate = info.samplerate;
  a.channels = info.channels;
  a.data.assign(info.channels, std::vector<float>(std::size_t(got)));
  for (sf_count_t i = 0; i < got; ++i)
    for (int c = 0; c < info.channels; ++c) a.data[c][std::size_t(i)] = interleaved[std::size_t(i) * info.channels + c];
  return a;
}

void writeAudioFile(const std::string& path, const AudioData& a, bool pcm24) {
  SF_INFO info{};
  info.samplerate = int(a.sampleRate);
  info.channels = a.channels;
  info.format = SF_FORMAT_WAV | (pcm24 ? SF_FORMAT_PCM_24 : SF_FORMAT_FLOAT);
  SNDFILE* f = sf_open(path.c_str(), SFM_WRITE, &info);
  if (!f) throw std::runtime_error("cannot write audio file '" + path + "': " + sf_strerror(nullptr));
  const std::size_t frames = a.frames();
  std::vector<float> interleaved(frames * a.channels);
  for (std::size_t i = 0; i < frames; ++i)
    for (int c = 0; c < a.channels; ++c) interleaved[i * a.channels + c] = a.data[c][i];
  sf_writef_float(f, interleaved.data(), sf_count_t(frames));
  sf_close(f);
}

}  // namespace openamp
