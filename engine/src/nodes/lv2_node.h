#pragma once
#include <vector>

#include "node.h"

typedef struct LilvInstanceImpl LilvInstance;
typedef struct LilvPluginImpl LilvPlugin;

namespace openamp {

json lv2ListPlugins();

// Hosts an LV2 plugin with audio and control ports. Atom ports get empty input
// sequences / scratch output sequences; plugins requiring unsupported features
// (worker, CV ports, state:...) are rejected at construction.
class Lv2Node final : public Node {
 public:
  Lv2Node(std::string id, const std::string& uri);
  ~Lv2Node() override;
  void prepare(double sr, int maxBlock) override;
  json info() const override;
  void process(const float* const* in, float* const* out, int n) noexcept override;

  struct PortMap {
    std::vector<uint32_t> audioIn, audioOut;
    std::vector<uint32_t> controlIn;   // parallel to params()
    std::vector<uint32_t> controlOut;
    std::vector<uint32_t> atomIn, atomOut;
    std::vector<uint32_t> optionalUnconnected;
  };

 private:
  std::string uri_;
  const LilvPlugin* plugin_ = nullptr;
  LilvInstance* instance_ = nullptr;
  PortMap ports_;
  std::vector<float> controlValues_, controlOutValues_;
  std::vector<std::vector<uint64_t>> atomBufs_;  // 8-byte aligned
  AlignedBuffer zero_, sink_;
  bool active_ = false;
  int32_t blockLen_ = 0;  // LV2 option values (kept alive for the instance)
  float rate_ = 0.f;
};

}  // namespace openamp
