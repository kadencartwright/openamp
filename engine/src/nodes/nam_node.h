#pragma once
#include <memory>

#include "node.h"

namespace nam {
class DSP;
}

namespace openamp {

// Metadata extracted from a .nam file without keeping the model resident.
json inspectNamModel(const std::string& path);

// Neural Amp Modeler node (mono in, mono out) using upstream NeuralAmpModelerCore.
// Calibrate (default on): models that record their capture input level
// (input_level_dbu) get Interface level - input_level_dbu of gain in front, so
// the amp is driven as hard as the real one by the same guitar. Pedal models
// with output_level_dbu are put back to the interface scale at the output.
// Model changes are loaded/prewarmed off the audio thread and crossfaded in.
class NamNode final : public Node {
 public:
  explicit NamNode(std::string id);
  ~NamNode() override;
  void prepare(double sr, int maxBlock) override;
  void loadAsset(const json& asset) override;  // {"path": "...", "slim": 0..1 (optional)}
  json info() const override;
  void collectGarbage() override { swap_.collectGarbage(); }
  void process(const float* const* in, float* const* out, int n) noexcept override;

  struct Slot;

 private:
  SlotSwapper<Slot> swap_;
  AlignedBuffer scratchIn_, scratchA_, scratchB_, scratchCal_;
  float outputGain() const noexcept;  // output level with the polarity flip
  Smoothed inGain_, outGain_;
  json info_;
};

}  // namespace openamp
