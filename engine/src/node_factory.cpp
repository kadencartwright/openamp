#include "node_factory.h"

#include "nodes/ambient_node.h"
#include "nodes/basic_nodes.h"
#include "nodes/fx_nodes.h"
#include "nodes/ir_node.h"
#include "nodes/nam_node.h"
#include "nodes/octave_node.h"
#include "nodes/pad_node.h"
#ifdef OPENAMP_WITH_LV2
#include "nodes/lv2_node.h"
#endif

namespace openamp {

namespace {
int channelsFrom(const json& c, int def) {
  const int ch = c.is_object() ? c.value("channels", def) : def;
  if (ch < 1 || ch > kMaxChannels) throw NodeError("channels must be 1.." + std::to_string(kMaxChannels));
  return ch;
}

struct TypeEntry {
  const char* type;
  const char* label;
  const char* category;
  const char* description;
};
constexpr TypeEntry kTypes[] = {
    {"gate", "Noise gate", "dynamics", "Hysteresis gate with attack/hold/release"},
    {"gain", "Gain", "utility", "Clean gain stage (boost / trim)"},
    {"comp", "FET compressor", "dynamics",
     "1176-style studio compressor (as in the Cali76 pedal): Input drives it, fast attack, 4/8/12/20:1 or all-buttons, dry blend"},
    {"drive", "Drive", "drive", "Overdrive pedal: transparent, mid boost or crunch voicing"},
    {"octave", "Poly octave", "pitch",
     "Polyphonic octave generator (POG2-style): -2, -1, dry, +1, +2 octave levels, attack swell, resonant filter, detune"},
    {"pad", "Pad synth", "instrument",
     "Worship pad played from a MIDI keyboard: detuned saws, sub and air layers, slow swell and long release, "
     "moving filter; sustain pedal, expression pedal swells, mod wheel opens it"},
    {"nam", "NAM amp", "amp", "Neural Amp Modeler model (.nam: WaveNet, LSTM, ConvNet, Linear, A2 slimmable)"},
    {"ir", "Cabinet IR", "cab", "Impulse-response convolution (WAV)"},
    {"eq", "EQ", "tone", "Low cut, bass, mid, treble, high cut"},
    {"pan", "Pan (mono to stereo)", "utility", "Constant-power mono to stereo"},
    {"chorus", "Stereo chorus", "modulation", "Modulated delay chorus, L/R LFOs offset for width"},
    {"delay", "Stereo delay", "time", "Dual delay with tap tempo sync, ping-pong and damped feedback"},
    {"tape", "Tape echo", "time",
     "Tape delay (Space Echo / Echoplex style): up to three playback heads, wow & flutter, tape age and saturation; "
     "runs away above 100 % repeats; tap tempo sync"},
    {"reverb", "Stereo reverb", "time", "Hall: 8-line FDN reverb"},
    {"ambient", "Ambient reverb", "time",
     "Huge diffused, modulated tails (port of the Cloud Seed algorithm by Ghost Note Audio, MIT)"},
#ifdef OPENAMP_WITH_LV2
    {"lv2", "LV2 plugin", "plugin",
     "Hosted LV2 plugin: effects, and instruments played from MIDI (with their presets)"},
#endif
};
}  // namespace

json normalizeConfig(const std::string& type, const json& config) {
  const json c = config.is_object() ? config : json::object();
  if (type == "input" || type == "output" || type == "gain" || type == "gate" || type == "eq")
    return json{{"channels", channelsFrom(c, 1)}};
  if (type == "ir") return json{{"stereo", c.value("stereo", false)}};
  if (type == "lv2") {
    json o{{"uri", c.value("uri", "")}};
    if (c.contains("preset") && c["preset"].is_string()) o["preset"] = c["preset"];
    if (c.contains("file") && c["file"].is_string() && !c["file"].get<std::string>().empty()) o["file"] = c["file"];
    return o;
  }
  return json::object();
}

std::shared_ptr<Node> createNode(const std::string& id, const std::string& type, const json& config) {
  const json c = normalizeConfig(type, config);
  std::shared_ptr<Node> n;
  if (type == "input") n = std::make_shared<InputNode>(id, c["channels"]);
  else if (type == "output") n = std::make_shared<OutputNode>(id, c["channels"]);
  else if (type == "gain") n = std::make_shared<GainNode>(id, c["channels"]);
  else if (type == "gate") n = std::make_shared<GateNode>(id, c["channels"]);
  else if (type == "eq") n = std::make_shared<EqNode>(id, c["channels"]);
  else if (type == "pan") n = std::make_shared<PanNode>(id);
  else if (type == "nam") n = std::make_shared<NamNode>(id);
  else if (type == "ir") n = std::make_shared<IrNode>(id, c["stereo"].get<bool>());
  else if (type == "drive") n = std::make_shared<DriveNode>(id);
  else if (type == "comp") n = std::make_shared<CompNode>(id);
  else if (type == "octave") n = std::make_shared<OctaveNode>(id);
  else if (type == "chorus") n = std::make_shared<ChorusNode>(id);
  else if (type == "delay") n = std::make_shared<DelayNode>(id);
  else if (type == "tape") n = std::make_shared<TapeNode>(id);
  else if (type == "pad") n = std::make_shared<PadNode>(id);
  else if (type == "reverb") n = std::make_shared<ReverbNode>(id);
  else if (type == "ambient") n = std::make_shared<AmbientReverbNode>(id);
#ifdef OPENAMP_WITH_LV2
  else if (type == "lv2") n = std::make_shared<Lv2Node>(id, c["uri"].get<std::string>(), c.value("preset", ""), c.value("file", ""));
#endif
  else throw NodeError("unknown node type '" + type + "'");
  n->setStructuralConfig(c);
  return n;
}

json nodeCatalog() {
  json out = json::array();
  for (const auto& t : kTypes) {
    json entry{{"type", t.type}, {"label", t.label}, {"category", t.category}, {"description", t.description}};
    if (std::string(t.type) != "lv2") {
      auto n = createNode("probe", t.type, json::object());
      json ps = json::array();
      for (const auto& p : n->params()) ps.push_back(p.toJson());
      entry["params"] = ps;
      entry["inputs"] = n->numInputs();
      entry["outputs"] = n->numOutputs();
      entry["config"] = n->structuralConfig();
      entry["has_asset"] = std::string(t.type) == "nam" || std::string(t.type) == "ir";
    } else {
      entry["params"] = json::array();
      entry["config"] = json{{"uri", ""}};
    }
    out.push_back(entry);
  }
  return out;
}

json inspectAsset(const std::string& kind, const std::string& path) {
  if (kind == "nam") return inspectNamModel(path);
  if (kind == "ir") return inspectImpulseResponse(path);
  throw NodeError("unknown asset kind '" + kind + "'");
}

}  // namespace openamp
