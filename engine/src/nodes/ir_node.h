#pragma once
#include "dsp/convolver.h"
#include "node.h"

namespace openamp {

struct IrData {
  double sampleRate = 0;
  std::vector<std::vector<float>> channels;  // resampled, trimmed, normalised
  json meta;
};

// Load an impulse response file, resample to `engineRate`, trim to maxMs with a
// short fade-out, and optionally energy-normalise. Non-RT.
IrData loadImpulseResponse(const std::string& path, double engineRate, double maxMs, bool normalize);
json inspectImpulseResponse(const std::string& path);

// Cabinet / impulse-response convolution. Mono in; 1 output (mono IR) or 2
// outputs (config "stereo": true; a stereo IR file gives true stereo, a mono IR is
// duplicated). IR changes are crossfaded.
class IrNode final : public Node {
 public:
  IrNode(std::string id, bool stereoOut);
  void prepare(double sr, int maxBlock) override;
  void loadAsset(const json& asset) override;  // {"path", "max_ms"=500, "normalize"=true}
  json info() const override;
  void collectGarbage() override { swap_.collectGarbage(); }
  void process(const float* const* in, float* const* out, int n) noexcept override;

  struct Slot {
    std::vector<std::unique_ptr<PartitionedConvolver>> conv;  // 1 or 2
  };

 private:
  SlotSwapper<Slot> swap_;
  AlignedBuffer a_[2], b_[2];
  Smoothed level_, mix_;
  json info_;
};

}  // namespace openamp
