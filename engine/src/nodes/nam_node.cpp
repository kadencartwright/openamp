#include "nodes/nam_node.h"

#include <NAM/dsp.h>
#include <NAM/get_dsp.h>
#include <NAM/slimmable.h>

#include "dsp/model_resampler.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>

namespace openamp {

struct NamNode::Slot {
  std::unique_ptr<nam::DSP> dsp;
  float normGain = 1.f;  // loudness normalisation (to -18 dB) when the model provides loudness
  // Calibration (NaN when the model doesn't say): the analogue level, in dBu,
  // that was 0 dBFS at the model's input / output when it was captured.
  double inputLevelDbu = std::nan("");
  double outputLevelDbu = std::nan("");
  bool pedal = false;  // gear_type "pedal": output is calibrated, not loudness-normalised
  Smoothed inCal, outCal;
  // Set when the model's training rate differs from the engine rate: the model
  // runs at its own rate behind a resampler (see dsp/model_resampler.h).
  std::unique_ptr<ModelResampler> resampler;
  ModelResampler::BlockProcessFunc runModel;
};

namespace {
constexpr float kTargetLoudnessDb = -18.f;
constexpr float kMaxNormDb = 18.f;  // limit for loudness normalization either way
constexpr float kMaxCalDb = 24.f;   // limit for level calibration either way
// Scarlett 2i2 (3rd gen) instrument input at minimum gain: 0 dBFS = +12.5 dBu.
constexpr float kDefaultInterfaceDbu = 12.5f;

json readNamHeader(const std::string& path) {
  std::ifstream f(path);
  if (!f) throw NodeError("cannot open model '" + path + "'");
  json j;
  try {
    f >> j;
  } catch (const std::exception& e) {
    throw NodeError("model '" + path + "' is not valid JSON: " + e.what());
  }
  return j;
}
}  // namespace

json inspectNamModel(const std::string& path) {
  if (!std::filesystem::is_regular_file(path)) throw NodeError("model file not found: " + path);
  const json j = readNamHeader(path);
  json out{{"path", path}};
  out["version"] = j.value("version", "");
  out["architecture"] = j.value("architecture", "");
  out["sample_rate"] = j.contains("sample_rate") && j["sample_rate"].is_number() ? j["sample_rate"] : json(nullptr);
  out["metadata"] = j.contains("metadata") && j["metadata"].is_object() ? j["metadata"] : json::object();
  const auto support = nam::is_version_supported(out["version"].get<std::string>());
  out["version_support"] = support == nam::Supported::YES ? "full" : support == nam::Supported::PARTIAL ? "partial" : "no";
  // Load it for real: this validates weights and reports the true channel layout.
  nam::DspLoadOptions opts;
  opts.prewarm = false;
  auto dsp = nam::get_dsp(std::filesystem::path(path), opts);
  if (!dsp) throw NodeError("NeuralAmpModelerCore could not build model");
  out["inputs"] = dsp->NumInputChannels();
  out["outputs"] = dsp->NumOutputChannels();
  out["expected_sample_rate"] = dsp->GetExpectedSampleRate();
  out["arbitrary_sample_rate"] = dsp->SupportsArbitrarySampleRate();
  if (dsp->HasInputLevel()) out["input_level_dbu"] = dsp->GetInputLevel();
  if (dsp->HasOutputLevel()) out["output_level_dbu"] = dsp->GetOutputLevel();
  out["has_loudness"] = dsp->HasLoudness();
  if (dsp->HasLoudness()) out["loudness_db"] = dsp->GetLoudness();
  if (auto* slim = dynamic_cast<nam::SlimmableModel*>(dsp.get())) out["slimmable_breakpoints"] = slim->GetSlimmableSizeBreakpoints();
  // "A2" models are published as SlimmableContainer files of WaveNet submodels.
  out["family"] = out["architecture"] == "SlimmableContainer" ? "A2 (slimmable)" : out["architecture"];
  return out;
}

NamNode::NamNode(std::string id)
    : Node(std::move(id), "nam", 1, 1,
           {ParamDesc::cont("input_db", "Input", "dB", -24.f, 24.f, 0.f),
            ParamDesc::cont("output_db", "Output", "dB", -40.f, 24.f, 0.f),
            ParamDesc::toggle("normalize", "Normalize", true),
            ParamDesc::toggle("calibrate", "Calibrate", true),
            ParamDesc::cont("interface_dbu", "Interface level", "dBu", -10.f, 30.f, kDefaultInterfaceDbu),
            // Polarity flip of the block's output, for lining up two captures
            // (e.g. one per side of a stereo rig) whose amps invert differently.
            ParamDesc::toggle("invert", "Phase invert", false)}) {}

// Input calibration: the engine's input is in the interface's scale (0 dBFS =
// Interface level dBu); the model expects its capture scale (0 dBFS = the
// model's input_level_dbu). A pedal model's output is put back into the
// interface scale, so a calibrated amp model after it sees the right level.
static float calInDb(const NamNode::Slot& s, float iface) {
  return std::isfinite(s.inputLevelDbu) ? std::clamp(float(iface - s.inputLevelDbu), -kMaxCalDb, kMaxCalDb) : 0.f;
}
static float calOutDb(const NamNode::Slot& s, float iface) {
  return s.pedal && std::isfinite(s.outputLevelDbu) ? std::clamp(float(s.outputLevelDbu - iface), -kMaxCalDb, kMaxCalDb)
                                                    : 0.f;
}

NamNode::~NamNode() = default;

float NamNode::outputGain() const noexcept { return dbToGain(param(1)) * (param(5) >= 0.5f ? -1.f : 1.f); }

void NamNode::prepare(double sr, int maxBlock) {
  Node::prepare(sr, maxBlock);
  scratchIn_.resize(maxBlock);
  scratchA_.resize(maxBlock);
  scratchB_.resize(maxBlock);
  scratchCal_.resize(maxBlock);
  inGain_.prepare(sr, 20.f, dbToGain(param(0)));
  outGain_.prepare(sr, 20.f, outputGain());
}

void NamNode::loadAsset(const json& asset) {
  if (!prepared_) throw NodeError("nam node not prepared");
  if (asset.is_null() || (asset.is_object() && asset.value("path", "").empty())) {
    swap_.publish(std::make_unique<Slot>());  // empty slot = pass-through, crossfaded
    std::lock_guard lk(assetMutex_);
    asset_ = nullptr;
    info_ = json::object();
    return;
  }
  const std::string path = asset.value("path", "");
  json meta = inspectNamModel(path);
  if (meta["inputs"] != 1 || meta["outputs"] != 1)
    throw NodeError("model has " + meta["inputs"].dump() + " in / " + meta["outputs"].dump() +
                    " out channels; the nam node supports mono 1->1 models");
  auto slot = std::make_unique<Slot>();
  nam::DspLoadOptions opts;
  opts.prewarm = false;
  slot->dsp = nam::get_dsp(std::filesystem::path(path), opts);
  json warnings = json::array();
  // A model that doesn't say was trained at 48 kHz (NAM's convention, as in its plugin).
  const double declared = slot->dsp->GetExpectedSampleRate();
  const double expected = declared > 0 ? declared : 48000.0;
  const bool resample =
      expected > 0 && std::fabs(expected - sampleRate_) > 0.5 && !slot->dsp->SupportsArbitrarySampleRate();
  if (asset.contains("slim") && asset["slim"].is_number()) {
    if (auto* slim = dynamic_cast<nam::SlimmableModel*>(slot->dsp.get()))
      slim->SetSlimmableSize(asset["slim"].get<double>());
    else
      warnings.push_back("model is not slimmable; 'slim' ignored");
  }
  // Reset() allocates and prewarms: done here, on the loader thread.
  slot->dsp->SetPrewarmOnReset(true);
  if (resample) {
    // The model sees blocks of up to ceil(maxBlock * expected / engine rate).
    const int modelBlock = int(std::ceil(double(maxBlock_) * expected / sampleRate_)) + 1;
    slot->dsp->Reset(expected, modelBlock);
    slot->resampler = std::make_unique<ModelResampler>(expected);
    slot->resampler->Reset(sampleRate_, maxBlock_);
    nam::DSP* model = slot->dsp.get();
    slot->runModel = [model](float** in, float** out, int k) { model->process(in, out, k); };
    meta["resampled"] = json{{"engine_rate", sampleRate_},
                             {"model_rate", expected},
                             {"latency_samples", slot->resampler->GetLatency()}};
  } else {
    slot->dsp->Reset(sampleRate_, maxBlock_);
  }
  if (slot->dsp->HasLoudness()) {
    // Bounded: corrupt or unusual loudness metadata must not turn a model load
    // into a +50 dB jump (the output stage would hard-clip at full scale).
    const double loud = slot->dsp->GetLoudness();
    const float want = std::isfinite(loud) ? kTargetLoudnessDb - float(loud) : 0.f;
    const float got = std::clamp(want, -kMaxNormDb, kMaxNormDb);
    if (got != want)
      warnings.push_back("model loudness metadata (" + std::to_string(loud) + " dB) is out of range; normalization limited to " +
                         std::to_string(int(got)) + " dB");
    slot->normGain = dbToGain(got);
  }
  if (meta.contains("input_level_dbu")) slot->inputLevelDbu = meta["input_level_dbu"].get<double>();
  if (meta.contains("output_level_dbu")) slot->outputLevelDbu = meta["output_level_dbu"].get<double>();
  slot->pedal = meta["metadata"].is_object() && meta["metadata"].value("gear_type", "") == "pedal";
  {
    const bool cal = param(3) >= 0.5f;
    const float iface = param(4);
    slot->inCal.prepare(sampleRate_, 30.f, dbToGain(cal ? calInDb(*slot, iface) : 0.f));
    slot->outCal.prepare(sampleRate_, 30.f, dbToGain(cal ? calOutDb(*slot, iface) : 0.f));
    meta["calibration_db"] = calInDb(*slot, iface);
    if (slot->pedal && std::isfinite(slot->outputLevelDbu)) meta["output_calibration_db"] = calOutDb(*slot, iface);
  }
  meta["norm_gain_db"] = gainToDb(slot->normGain);
  meta["warnings"] = warnings;
  meta["prewarm_samples"] = slot->dsp->GetPrewarmSamples();
  swap_.publish(std::move(slot));
  std::lock_guard lk(assetMutex_);
  asset_ = asset;
  info_ = std::move(meta);
}

json NamNode::info() const {
  std::lock_guard lk(assetMutex_);
  return info_.is_null() ? json::object() : info_;
}

void NamNode::process(const float* const* in, float* const* out, int n) noexcept {
  swap_.beginBlock(int(sampleRate_ * 0.03));  // 30 ms model crossfade
  inGain_.setTarget(dbToGain(param(0)));
  // A polarity flip ramps through zero with the output gain: no click.
  outGain_.setTarget(outputGain());
  const bool normalize = param(2) >= 0.5f;
  const bool calibrate = param(3) >= 0.5f;
  const float iface = param(4);
  float* x = scratchIn_.data();
  for (int i = 0; i < n; ++i) x[i] = (in[0] ? in[0][i] : 0.f) * inGain_.next();

  auto run = [&](Slot* s, float* dst) noexcept {
    if (!s || !s->dsp) {
      std::memcpy(dst, x, sizeof(float) * n);  // no model: pass through
      return;
    }
    s->inCal.setTarget(dbToGain(calibrate ? calInDb(*s, iface) : 0.f));
    const bool calOut = calibrate && s->pedal && std::isfinite(s->outputLevelDbu);
    s->outCal.setTarget(dbToGain(calOut ? calOutDb(*s, iface) : 0.f));
    float* c = scratchCal_.data();
    for (int i = 0; i < n; ++i) c[i] = x[i] * s->inCal.next();
    float* ip = c;
    float* op = dst;
    if (s->resampler)
      s->resampler->ProcessBlock(&ip, &op, n, s->runModel);
    else
      s->dsp->process(&ip, &op, n);
    // A pedal with calibrated output keeps its real level (it drives the amp);
    // everything else is loudness-normalised if asked.
    const float post = (normalize && !calOut) ? s->normGain : 1.f;
    for (int i = 0; i < n; ++i) dst[i] *= post * s->outCal.next();
  };
  if (swap_.crossfading()) {
    run(swap_.current(), scratchA_.data());
    run(swap_.next(), scratchB_.data());
    swap_.mix(scratchA_.data(), scratchB_.data(), out[0], n, true);
  } else {
    run(swap_.current(), out[0]);
  }
  for (int i = 0; i < n; ++i) out[0][i] *= outGain_.next();
}

}  // namespace openamp
