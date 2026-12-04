#pragma once
#include <memory>

#include "node.h"

namespace openamp {

// Creates an unprepared node. `config` holds structural options (channel counts,
// LV2 URI, stereo IR); runtime parameters and assets are applied separately.
std::shared_ptr<Node> createNode(const std::string& id, const std::string& type, const json& config);
// Canonical structural config (defaults filled in) used to decide node reuse.
json normalizeConfig(const std::string& type, const json& config);
// Catalog of built-in node types with their parameter descriptors, for UIs.
json nodeCatalog();
// Analyse an asset file without loading it into the graph.
json inspectAsset(const std::string& kind, const std::string& path);

#ifdef OPENAMP_WITH_LV2
json lv2ListPlugins();
#endif

}  // namespace openamp
