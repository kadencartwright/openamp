#include "nodes/ir_node.h"

#include <cmath>
#include <cstring>
#include <filesystem>

#include "audio_file.h"
#include "dsp/resample.h"

namespace openamp {

json inspectImpulseResponse(const std::string& path) {
  if (!std::filesystem::is_regular_file(path)) throw NodeError("IR file not found: " + path);
  AudioData a = readAudioFile(path);
  if (a.frames() == 0) throw NodeError("IR file is empty: " + path);
  return json{{"path", path},
              {"sample_rate", a.sampleRate},
              {"channels", a.channels},
              {"frames", a.frames()},
              {"length_ms", 1000.0 * double(a.frames()) / a.sampleRate}};
}

IrData loadImpulseResponse(const std::string& path, double engineRate, double maxMs, bool normalize) {
  AudioData a = readAudioFile(path);
  if (a.frames() == 0) throw NodeError("IR file is empty: " + path);
  if (a.channels > 2) throw NodeError("IR has " + std::to_string(a.channels) + " channels; max 2");
  IrData ir;
  ir.sampleRate = engineRate;
  ir.meta = json{{"path", path},
                 {"file_sample_rate", a.sampleRate},
                 {"file_channels", a.channels},
                 {"file_length_ms", 1000.0 * double(a.frames()) / a.sampleRate}};
  for (auto& ch : a.data) ir.channels.push_back(resampleOffline(ch, a.sampleRate, engineRate));
  const std::size_t maxLen = std::max<std::size_t>(16, std::size_t(engineRate * maxMs * 0.001));
  bool trimmed = false;
  for (auto& ch : ir.channels) {
    if (ch.size() > maxLen) {
      ch.resize(maxLen);
      trimmed = true;
      const std::size_t fade = std::min<std::size_t>(maxLen / 4, std::size_t(engineRate * 0.005));
      for (std::size_t i = 0; i < fade; ++i) ch[maxLen - 1 - i] *= float(i) / float(fade);
    }
  }
  double energy = 0.0;
  for (auto& ch : ir.channels)
    for (float v : ch) energy += double(v) * v;
  energy /= double(ir.channels.size());
  if (energy <= 1e-12) throw NodeError("IR is silent: " + path);
  float gain = 1.f;
  if (normalize) {
    gain = float(1.0 / std::sqrt(energy));  // unit energy: broadband level roughly preserved
    for (auto& ch : ir.channels)
      for (float& v : ch) v *= gain;
  }
  ir.meta["resampled"] = a.sampleRate != engineRate;
  ir.meta["trimmed"] = trimmed;
  ir.meta["length_ms"] = 1000.0 * double(ir.channels[0].size()) / engineRate;
  ir.meta["normalize_gain_db"] = gainToDb(gain);
  return ir;
}

IrNode::IrNode(std::string id, bool stereoOut)
    : Node(std::move(id), "ir", 1, stereoOut ? 2 : 1,
           {ParamDesc::cont("level_db", "Level", "dB", -24.f, 12.f, 0.f),
            ParamDesc::cont("mix", "Mix", "", 0.f, 1.f, 1.f)}) {}

void IrNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  for (int c = 0; c < 2; ++c) {
    a_[c].resize(maxBlock);
    b_[c].resize(maxBlock);
  }
  level_.prepare(sr, 20.f, dbToGain(param(0)));
  mix_.prepare(sr, 20.f, param(1));
}

void IrNode::loadAsset(const json& asset) {
  if (!prepared_) throw NodeError("ir node not prepared");
  auto slot = std::make_unique<Slot>();
  json meta = json::object();
  if (!(asset.is_null() || asset.value("path", "").empty())) {
    const double maxMs = asset.value("max_ms", 500.0);
    const bool norm = asset.value("normalize", true);
    IrData ir = loadImpulseResponse(asset.value("path", ""), sampleRate_, std::clamp(maxMs, 5.0, 2000.0), norm);
    const int outs = numOutputs();
    for (int c = 0; c < outs; ++c) {
      const auto& src = ir.channels[std::min<std::size_t>(c, ir.channels.size() - 1)];
      auto conv = std::make_unique<PartitionedConvolver>();
      conv->prepare(maxBlock_, src.data(), int(src.size()));
      slot->conv.push_back(std::move(conv));
    }
    meta = ir.meta;
    meta["partitions"] = slot->conv[0]->partitions();
    if (outs == 1 && ir.channels.size() == 2) meta["warnings"] = json::array({"stereo IR in mono node: left channel used"});
  }
  swap_.publish(std::move(slot));
  std::lock_guard lk(assetMutex_);
  asset_ = asset;
  info_ = std::move(meta);
}

json IrNode::info() const {
  std::lock_guard lk(assetMutex_);
  return info_.is_null() ? json::object() : info_;
}

void IrNode::process(const float* const* in, float* const* out, int n) noexcept {
  swap_.beginBlock(int(sampleRate_ * 0.03));
  level_.setTarget(dbToGain(param(0)));
  mix_.setTarget(param(1));
  const int outs = numOutputs();
  const float* x = in[0];
  auto run = [&](Slot* s, AlignedBuffer* dst) noexcept {
    for (int c = 0; c < outs; ++c) {
      if (s && !s->conv.empty() && x)
        s->conv[c]->process(x, dst[c].data(), n);
      else if (x)
        std::memcpy(dst[c].data(), x, sizeof(float) * n);  // no IR: pass through
      else
        std::memset(dst[c].data(), 0, sizeof(float) * n);
    }
  };
  run(swap_.current(), a_);
  if (swap_.crossfading()) {
    run(swap_.next(), b_);
    for (int c = 0; c < outs; ++c) swap_.mix(a_[c].data(), b_[c].data(), a_[c].data(), n, c == outs - 1);
  }
  for (int i = 0; i < n; ++i) {
    const float lv = level_.next();
    const float m = mix_.next();
    const float dry = x ? x[i] : 0.f;
    for (int c = 0; c < outs; ++c) out[c][i] = (a_[c].data()[i] * m + dry * (1.f - m)) * lv;
  }
}

}  // namespace openamp
