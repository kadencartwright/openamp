#include "node.h"

#include <algorithm>

namespace openamp {

json ParamDesc::toJson() const {
  json j{{"id", id}, {"name", name}, {"unit", unit}, {"min", min}, {"max", max}, {"default", def}};
  switch (kind) {
    case Kind::Continuous: j["kind"] = "continuous"; break;
    case Kind::Toggle: j["kind"] = "toggle"; break;
    case Kind::Choice:
      j["kind"] = "choice";
      j["choices"] = choices;
      break;
  }
  if (logScale) j["log"] = true;
  return j;
}

Node::Node(std::string id, std::string type, int numInputs, int numOutputs, std::vector<ParamDesc> params)
    : id_(std::move(id)),
      type_(std::move(type)),
      numInputs_(numInputs),
      numOutputs_(numOutputs),
      params_(std::move(params)) {
  if (numInputs_ < 0 || numInputs_ > kMaxChannels || numOutputs_ < 0 || numOutputs_ > kMaxChannels)
    throw NodeError("node '" + id_ + "': channel count out of range (max " + std::to_string(kMaxChannels) + ")");
  values_ = std::make_unique<std::atomic<float>[]>(params_.size());
  for (std::size_t i = 0; i < params_.size(); ++i) values_[i].store(params_[i].def);
}

Node::~Node() = default;

void Node::prepare(double sampleRate, int maxBlock) {
  sampleRate_ = sampleRate;
  maxBlock_ = maxBlock;
  prepared_ = true;
}

void Node::loadAsset(const json&) { throw NodeError("node type '" + type_ + "' has no loadable asset"); }

json Node::asset() const {
  std::lock_guard lk(assetMutex_);
  return asset_;
}

json Node::info() const { return json::object(); }

int Node::paramIndex(const std::string& id) const noexcept {
  for (std::size_t i = 0; i < params_.size(); ++i)
    if (params_[i].id == id) return int(i);
  return -1;
}

void Node::setParam(int index, float value) noexcept {
  if (index < 0 || std::size_t(index) >= params_.size()) return;
  const auto& d = params_[index];
  if (!std::isfinite(value)) return;
  value = std::clamp(value, d.min, d.max);
  if (d.kind != ParamDesc::Kind::Continuous) value = std::round(value);
  values_[index].store(value, std::memory_order_relaxed);
  onParam(index);
}

bool Node::setParam(const std::string& id, float value) noexcept {
  const int i = paramIndex(id);
  if (i < 0) return false;
  setParam(i, value);
  return true;
}

json Node::describe() const {
  json ps = json::array();
  for (std::size_t i = 0; i < params_.size(); ++i) {
    json p = params_[i].toJson();
    p["value"] = param(int(i));
    ps.push_back(std::move(p));
  }
  return json{{"id", id_},
              {"type", type_},
              {"inputs", numInputs_},
              {"outputs", numOutputs_},
              {"bypass", bypass.load()},
              {"bypassable", bypassable()},
              {"params", std::move(ps)},
              {"config", structural_},
              {"asset", asset()},
              {"info", info()}};
}

}  // namespace openamp
