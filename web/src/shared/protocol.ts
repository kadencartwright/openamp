// Wire types shared by the control service and the touch UI.
//
// Three layers talk to each other:
//   engine  <-NDJSON/unix socket->  control service  <-HTTP + WebSocket->  UI
// The engine's own JSON (graphs, node descriptions, telemetry) is passed through
// mostly untouched; the control service adds presets, scenes, the asset
// library, MIDI mappings and TONE3000 on top.
import { Schema } from "effect"

// ---------------------------------------------------------------- engine graph

export const NodeId = Schema.String.check(Schema.isPattern(/^[A-Za-z0-9_.-]{1,64}$/))

export const GraphNode = Schema.Struct({
  id: Schema.String,
  type: Schema.String,
  config: Schema.optionalKey(Schema.Record(Schema.String, Schema.Unknown)),
  asset: Schema.optionalKey(Schema.Unknown),
  params: Schema.optionalKey(Schema.Record(Schema.String, Schema.Number)),
  bypass: Schema.optionalKey(Schema.Boolean),
  ui: Schema.optionalKey(Schema.Record(Schema.String, Schema.Unknown))
})
export type GraphNode = typeof GraphNode.Type

export const GraphEdge = Schema.Struct({
  from: Schema.String, // "node:port"
  to: Schema.String,
  gain_db: Schema.optionalKey(Schema.Number)
})
export type GraphEdge = typeof GraphEdge.Type

export const Graph = Schema.Struct({
  meta: Schema.optionalKey(Schema.Record(Schema.String, Schema.Unknown)),
  nodes: Schema.Array(GraphNode),
  edges: Schema.Array(GraphEdge)
})
export type Graph = typeof Graph.Type

export const ParamDesc = Schema.Struct({
  id: Schema.String,
  name: Schema.String,
  unit: Schema.String,
  min: Schema.Number,
  max: Schema.Number,
  default: Schema.Number,
  kind: Schema.Literals(["continuous", "toggle", "choice"]),
  choices: Schema.optionalKey(Schema.Array(Schema.String)),
  log: Schema.optionalKey(Schema.Boolean),
  value: Schema.optionalKey(Schema.Number)
})
export type ParamDesc = typeof ParamDesc.Type

// One live node as the engine's `describe` reports it.
export const NodeState = Schema.Struct({
  id: Schema.String,
  type: Schema.String,
  inputs: Schema.Number,
  outputs: Schema.Number,
  bypass: Schema.Boolean,
  bypassable: Schema.Boolean,
  params: Schema.Array(ParamDesc),
  config: Schema.Unknown,
  asset: Schema.Unknown,
  info: Schema.Unknown,
  ui: Schema.optionalKey(Schema.Unknown)
})
export type NodeState = typeof NodeState.Type

export const GraphState = Schema.Struct({
  generation: Schema.Number,
  nodes: Schema.Array(NodeState),
  edges: Schema.Array(GraphEdge),
  meta: Schema.optionalKey(Schema.Unknown)
})
export type GraphState = typeof GraphState.Type

export const CatalogEntry = Schema.Struct({
  type: Schema.String,
  label: Schema.String,
  category: Schema.String,
  description: Schema.String,
  params: Schema.Array(ParamDesc),
  inputs: Schema.optionalKey(Schema.Number),
  outputs: Schema.optionalKey(Schema.Number),
  config: Schema.optionalKey(Schema.Unknown),
  has_asset: Schema.optionalKey(Schema.Boolean)
})
export type CatalogEntry = typeof CatalogEntry.Type

const Meter = Schema.Struct({ peak: Schema.Number, clips: Schema.Number })

export const TunerReading = Schema.Struct({
  hz: Schema.Number, // 0 = no clear pitch
  level_db: Schema.Number,
  channel: Schema.Number,
  muting: Schema.Boolean,
  clarity: Schema.optionalKey(Schema.Number),
  note: Schema.optionalKey(Schema.String),
  octave: Schema.optionalKey(Schema.Number),
  cents: Schema.optionalKey(Schema.Number)
})
export type TunerReading = typeof TunerReading.Type

export const Telemetry = Schema.Struct({
  callbacks: Schema.Number,
  xruns: Schema.Number,
  deadline_misses: Schema.Number,
  rt_allocations: Schema.Number,
  graph_swaps: Schema.Number,
  bad_block_sizes: Schema.Number,
  generation: Schema.Number,
  sample_rate: Schema.Number,
  block_size: Schema.Number,
  host_block: Schema.Number,
  period_us: Schema.Number,
  dsp_avg_us: Schema.Number,
  dsp_max_us: Schema.Number,
  load_avg_pct: Schema.Number,
  load_max_pct: Schema.Number,
  state: Schema.String,
  muted: Schema.Boolean,
  inputs: Schema.optionalKey(Schema.Array(Meter)),
  outputs: Schema.optionalKey(Schema.Array(Meter)),
  output_overs: Schema.optionalKey(Schema.Array(Schema.Number)),
  // Per-node output peaks; compressors also report gain reduction (dB).
  // DSP time per block (µs): average and worst since the last telemetry,
  // peak since reset_dsp; `overruns`: periods over the deadline in which
  // this block took the most time.
  nodes: Schema.optionalKey(Schema.Record(
    Schema.String,
    Schema.Struct({
      peaks: Schema.Array(Schema.Number),
      gr_db: Schema.optionalKey(Schema.Number),
      dsp_avg_us: Schema.optionalKey(Schema.Number),
      dsp_max_us: Schema.optionalKey(Schema.Number),
      dsp_peak_us: Schema.optionalKey(Schema.Number),
      overruns: Schema.optionalKey(Schema.Number)
    })
  )),
  // Present while the tuner is on (the engine mutes the output meanwhile).
  tuner: Schema.optionalKey(Schema.NullOr(TunerReading))
})
export type Telemetry = typeof Telemetry.Type

// ---------------------------------------------------------------- rig model

// A scene is a set of parameter/bypass overrides on top of a preset's graph.
// Switching scenes never rebuilds the graph: it is one `set_params` batch.
export const Scene = Schema.Struct({
  name: Schema.String,
  params: Schema.Record(Schema.String, Schema.Record(Schema.String, Schema.Number)),
  bypass: Schema.Record(Schema.String, Schema.Boolean)
})
export type Scene = typeof Scene.Type

export const Preset = Schema.Struct({
  id: Schema.String,
  name: Schema.String,
  graph: Graph,
  scenes: Schema.Array(Scene),
  scene: Schema.Number,
  updated: Schema.String
})
export type Preset = typeof Preset.Type

// Guitar mode: the input (guitar) through amps and pedals. Keys mode: a MIDI
// keyboard plays instrument blocks (pad, LV2 pianos, organ...). Each preset
// belongs to one mode; the top bar switches between them.
export const Mode = Schema.Literals(["guitar", "keys"])
export type Mode = typeof Mode.Type

export const PresetSummary = Schema.Struct({ id: Schema.String, name: Schema.String, updated: Schema.String, mode: Mode })
export type PresetSummary = typeof PresetSummary.Type

export const AssetKind = Schema.Literals(["nam", "ir"])
export type AssetKind = typeof AssetKind.Type

// Where a library file came from. TONE3000 items keep the creator, licence and
// page so the UI can attribute them (required by the TONE3000 API terms).
export const AssetSource = Schema.Union([
  Schema.Struct({ kind: Schema.Literal("upload") }),
  Schema.Struct({ kind: Schema.Literal("local"), path: Schema.String }),
  Schema.Struct({
    kind: Schema.Literal("tone3000"),
    toneId: Schema.String,
    modelId: Schema.String,
    title: Schema.String,
    creator: Schema.String,
    license: Schema.String,
    url: Schema.String
  })
])
export type AssetSource = typeof AssetSource.Type

export const LibraryItem = Schema.Struct({
  id: Schema.String,
  kind: AssetKind,
  name: Schema.String,
  file: Schema.String, // absolute path the engine loads
  size: Schema.Number,
  added: Schema.String,
  source: AssetSource,
  info: Schema.Unknown, // engine `inspect` result
  favourite: Schema.optionalKey(Schema.Boolean)
})
export type LibraryItem = typeof LibraryItem.Type

export const MidiTarget = Schema.Union([
  Schema.Struct({
    kind: Schema.Literal("param"),
    node: Schema.String,
    param: Schema.String,
    min: Schema.Number,
    max: Schema.Number
  }),
  Schema.Struct({ kind: Schema.Literal("bypass"), node: Schema.String }),
  Schema.Struct({ kind: Schema.Literal("tap"), node: Schema.String }),
  Schema.Struct({ kind: Schema.Literal("scene"), index: Schema.Number }),
  Schema.Struct({ kind: Schema.Literal("preset"), id: Schema.String }),
  Schema.Struct({ kind: Schema.Literal("mute") })
])
export type MidiTarget = typeof MidiTarget.Type

export const MidiMapping = Schema.Struct({
  id: Schema.String,
  message: Schema.Literals(["cc", "pc", "note"]),
  channel: Schema.Number, // 1..16, 0 = any
  number: Schema.Number,
  target: MidiTarget
})
export type MidiMapping = typeof MidiMapping.Type

// ---------------------------------------------------------------- pushed state

export const EngineLink = Schema.Struct({
  connected: Schema.Boolean,
  error: Schema.NullOr(Schema.String),
  status: Schema.Unknown
})

export const RigState = Schema.Struct({
  engine: EngineLink,
  graph: Schema.NullOr(GraphState),
  preset: Schema.Struct({
    id: Schema.NullOr(Schema.String),
    name: Schema.String,
    dirty: Schema.Boolean,
    scene: Schema.Number,
    scenes: Schema.Array(Scene),
    mode: Mode
  }),
  presets: Schema.Array(PresetSummary),
  templates: Schema.Array(Schema.Struct({ id: Schema.String, name: Schema.String, mode: Mode })),
  // Installed LV2 instruments the engine can host ("+ Add" in keys mode).
  instruments: Schema.Array(Schema.Struct({ uri: Schema.String, name: Schema.String, outputs: Schema.Number })),
  // The host buffer (frames) each mode asks the audio server for; null =
  // the server's own (engine.blockSize under the NixOS module).
  hostBuffer: Schema.Struct({ guitar: Schema.NullOr(Schema.Number), keys: Schema.NullOr(Schema.Number) }),
  // SFZ instruments found in the SFZ folders (for sfizz blocks).
  sfz: Schema.Struct({
    dirs: Schema.Array(Schema.String),
    files: Schema.Array(Schema.Struct({ file: Schema.String, name: Schema.String }))
  }),
  catalog: Schema.Array(CatalogEntry),
  library: Schema.Array(LibraryItem),
  midi: Schema.Struct({
    mappings: Schema.Array(MidiMapping),
    learning: Schema.NullOr(MidiTarget),
    last: Schema.NullOr(Schema.Array(Schema.Number))
  }),
  tone3000: Schema.Struct({ configured: Schema.Boolean, connected: Schema.Boolean }),
  notice: Schema.NullOr(Schema.String)
})
export type RigState = typeof RigState.Type

// Frames the control service pushes over /api/ws.
export const ServerFrame = Schema.Union([
  Schema.Struct({ type: Schema.Literal("state"), state: RigState }),
  Schema.Struct({ type: Schema.Literal("telemetry"), data: Telemetry })
])
export type ServerFrame = typeof ServerFrame.Type

// ---------------------------------------------------------------- commands

// Every UI action is one POST /api/rpc with one of these bodies. The response
// is `{ok: true, result}` or `{ok: false, error}`; the new state arrives over
// the WebSocket.
export const Rpc = Schema.Union([
  Schema.TaggedStruct("SetParam", { node: Schema.String, param: Schema.String, value: Schema.Number }),
  Schema.TaggedStruct("SetBypass", { node: Schema.String, bypass: Schema.Boolean }),
  // Switch between guitar and keys: the other mode's rig is kept as it was.
  Schema.TaggedStruct("SetMode", { mode: Mode }),
  // The file a block loads (an SFZ instrument for sfizz): one found by ScanSfz.
  Schema.TaggedStruct("SetNodeFile", { node: Schema.String, file: Schema.String }),
  Schema.TaggedStruct("ScanSfz", {}),
  // For the current mode; null = the server's own buffer.
  Schema.TaggedStruct("SetHostBuffer", { frames: Schema.NullOr(Schema.Number) }),
  Schema.TaggedStruct("ResetDsp", {}),
  Schema.TaggedStruct("Tap", { node: Schema.String }),
  Schema.TaggedStruct("Mute", { on: Schema.Boolean }),
  Schema.TaggedStruct("Tuner", { on: Schema.Boolean }),
  Schema.TaggedStruct("InsertNode", {
    type: Schema.String,
    after: Schema.String,
    config: Schema.optionalKey(Schema.Record(Schema.String, Schema.Unknown))
  }),
  Schema.TaggedStruct("RemoveNode", { node: Schema.String }),
  Schema.TaggedStruct("MoveNode", { node: Schema.String, after: Schema.String }),
  Schema.TaggedStruct("SetGraph", { graph: Graph }),
  Schema.TaggedStruct("AssignAsset", { node: Schema.String, item: Schema.NullOr(Schema.String) }),
  // Several loads and on/off switches as one step (the capture picker loads an
  // amp-only capture with a cab IR, or a full-rig capture with the IR off).
  Schema.TaggedStruct("AssignAssets", {
    assets: Schema.Array(Schema.Struct({ node: Schema.String, item: Schema.NullOr(Schema.String) })),
    bypass: Schema.Array(Schema.Struct({ node: Schema.String, bypass: Schema.Boolean }))
  }),
  Schema.TaggedStruct("SetFavourite", { id: Schema.String, on: Schema.Boolean }),
  Schema.TaggedStruct("LoadPreset", { id: Schema.String }),
  Schema.TaggedStruct("NewPreset", { template: Schema.String, name: Schema.String }),
  Schema.TaggedStruct("SavePreset", { name: Schema.optionalKey(Schema.String), asNew: Schema.Boolean }),
  Schema.TaggedStruct("DeletePreset", { id: Schema.String }),
  Schema.TaggedStruct("SelectScene", { index: Schema.Number }),
  Schema.TaggedStruct("StoreScene", { index: Schema.Number, name: Schema.optionalKey(Schema.String) }),
  Schema.TaggedStruct("DeleteLibraryItem", { id: Schema.String }),
  Schema.TaggedStruct("ImportPath", { kind: AssetKind, path: Schema.String }),
  Schema.TaggedStruct("Tone3000Login", {}),
  Schema.TaggedStruct("Tone3000Logout", {}),
  Schema.TaggedStruct("Tone3000Import", { toneId: Schema.String }),
  Schema.TaggedStruct("MidiLearn", { target: Schema.NullOr(MidiTarget) }),
  Schema.TaggedStruct("MidiAdd", { mapping: MidiMapping }),
  Schema.TaggedStruct("MidiRemove", { id: Schema.String }),
  Schema.TaggedStruct("ListPorts", {}),
  Schema.TaggedStruct("Connect", { from: Schema.String, to: Schema.String, disconnect: Schema.Boolean }),
  Schema.TaggedStruct("Rebuild", { blockSize: Schema.Number }),
  Schema.TaggedStruct("DismissNotice", {})
])
export type Rpc = typeof Rpc.Type

export const RpcResponse = Schema.Union([
  Schema.Struct({ ok: Schema.Literal(true), result: Schema.Unknown }),
  Schema.Struct({ ok: Schema.Literal(false), error: Schema.String })
])
export type RpcResponse = typeof RpcResponse.Type

// ---------------------------------------------------------------- helpers

export const splitPort = (ref: string): readonly [string, number] => {
  const i = ref.lastIndexOf(":")
  if (i < 0) return [ref, 0]
  const port = Number(ref.slice(i + 1))
  return [ref.slice(0, i), Number.isInteger(port) ? port : 0]
}
export const portRef = (node: string, port: number) => `${node}:${port}`

export const gainToDb = (g: number) => (g <= 1e-6 ? -120 : 20 * Math.log10(g))
