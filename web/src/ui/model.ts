// The UI's Model and Messages, shared by the view modules and the component.
import { Schema } from "effect"
import { Command, UiSchema } from "effect/ui"
import type { Html } from "effect/ui/html"
import type { Rpc } from "../shared/protocol.ts"
import { AssetKind, MidiTarget as MidiTargetSchema, Mode as ModeSchema, Rpc as RpcSchema } from "../shared/protocol.ts"
import { SendRpc } from "./services.ts"

export const Tab = Schema.Literals(["rig", "library", "io", "midi", "stage"])
export type Tab = typeof Tab.Type
export const Sheet = Schema.Literals(["presets", "insert", "move", "save", "picker", "sfz"])
export type Sheet = typeof Sheet.Type
export const PickFilter = Schema.Literals(["all", "amp_cab", "amp", "pedal", "favourite"])

// A parameter being changed by touch: the value shown while the engine catches
// up, and for a knob where the press started (to turn drag distance into value).
const Drag = Schema.Struct({
  node: Schema.String,
  param: Schema.String,
  value: Schema.Number,
  startY: Schema.Number,
  startPos: Schema.Number, // slider units (0..SLIDER_STEPS) at the press
  moved: Schema.Boolean
})
export type Drag = typeof Drag.Type

const KnobRef = Schema.Struct({ node: Schema.String, param: Schema.String })

// The capture / IR picker: which block it loads into and what is chosen.
const Picker = Schema.Struct({
  node: Schema.String,
  query: Schema.String,
  filter: PickFilter,
  item: Schema.NullOr(Schema.String),
  ir: Schema.NullOr(Schema.String) // IR to load with an amp-only capture
})
export type Picker = typeof Picker.Type

export const AppModel = Schema.Struct({
  tab: Tab,
  selected: Schema.NullOr(Schema.String),
  sheet: Schema.NullOr(Sheet),
  drag: Schema.NullOr(Drag),
  knobMenu: Schema.NullOr(KnobRef),
  picker: Schema.NullOr(Picker),
  presetName: Schema.String,
  toneId: Schema.String,
  ports: Schema.Unknown,
  error: Schema.NullOr(Schema.String),
  busy: Schema.Number
})
export type AppModel = typeof AppModel.Type

const Files = Schema.Array(Schema.instanceOf(File))

export const AppMessage = UiSchema.TaggedEnum({
  SelectedTab: { tab: Tab },
  SelectedNode: { id: Schema.NullOr(Schema.String) },
  OpenedSheet: { sheet: Schema.NullOr(Sheet) },
  // ---- live control
  ToggledBypass: { node: Schema.String, bypass: Schema.Boolean },
  MovedParam: { node: Schema.String, param: Schema.String, value: Schema.Number },
  ReleasedParam: {},
  PressedParamReset: { node: Schema.String, param: Schema.String, value: Schema.Number },
  PressedKnob: { node: Schema.String, param: Schema.String, y: Schema.Number },
  DraggedKnob: { y: Schema.Number, fine: Schema.Boolean },
  ReleasedKnob: {},
  CancelledKnob: {},
  // A press ended somewhere on the page while a knob drag was live.
  PointerUpAnywhere: {},
  OpenedKnobMenu: { node: Schema.String, param: Schema.String },
  ClosedKnobMenu: {},
  PressedScene: { index: Schema.Number },
  PressedMute: { on: Schema.Boolean },
  PressedTap: { node: Schema.String },
  PressedTuner: { on: Schema.Boolean },
  // ---- stage keys (resolved against the live rig in update)
  PressedStageSwitch: { index: Schema.Number },
  PressedStageScene: { index: Schema.Number },
  PressedStageTap: {},
  PressedStageMute: {},
  PressedStageTuner: {},
  // ---- presets / chain
  PressedLoadPreset: { id: Schema.String },
  PressedPresetStep: { delta: Schema.Number },
  PressedNewPreset: { template: Schema.String },
  UpdatedPresetName: { name: Schema.String },
  PressedSave: { asNew: Schema.Boolean },
  PressedDeletePreset: { id: Schema.String },
  PressedInsert: { type: Schema.String, uri: Schema.NullOr(Schema.String) },
  PressedMode: { mode: ModeSchema },
  PressedSfz: { file: Schema.String },
  PressedRescanSfz: {},
  PressedMove: { after: Schema.String },
  PressedRemove: { node: Schema.String },
  PressedAssign: { node: Schema.String, item: Schema.NullOr(Schema.String) },
  // ---- capture picker
  OpenedPicker: { node: Schema.String },
  UpdatedPickQuery: { query: Schema.String },
  PressedPickFilter: { filter: PickFilter },
  PressedPickItem: { id: Schema.String },
  PressedPickIr: { id: Schema.NullOr(Schema.String) },
  PressedPickLoad: {},
  PressedFavourite: { id: Schema.String, on: Schema.Boolean },
  // ---- library
  ChoseFiles: { kind: AssetKind, files: Files },
  SucceededUpload: { item: Schema.Unknown },
  PressedDeleteItem: { id: Schema.String },
  PressedTone3000: {},
  PressedTone3000Logout: {},
  UpdatedToneId: { value: Schema.String },
  PressedToneImport: {},
  ReceivedLoginUrl: { url: Schema.String },
  // ---- I/O, MIDI, settings
  PressedListPorts: {},
  ReceivedPorts: { ports: Schema.Unknown },
  PressedConnect: { from: Schema.String, to: Schema.String, disconnect: Schema.Boolean },
  PressedBlockSize: { size: Schema.Number },
  PressedHostBuffer: { frames: Schema.NullOr(Schema.Number) },
  PressedResetDsp: {},
  PressedLearn: { target: Schema.NullOr(MidiTargetSchema) },
  PressedRemoveMapping: { id: Schema.String },
  PressedDismissNotice: {},
  PressedFullscreen: {},
  // ---- command results
  SucceededRpc: {},
  FailedRpc: { message: Schema.String },
  DismissedError: {}
})
export type AppMessage = typeof AppMessage.Type
export const M = AppMessage

export type H = Html.H<AppMessage>
export const ab = (b: boolean): "true" | "false" => (b ? "true" : "false")

// Every control goes through SendRpc; the new state comes back over the
// WebSocket, so success needs no handling beyond clearing "busy".
export const rpc = (req: Rpc) =>
  SendRpc.make({ req: Schema.decodeUnknownSync(RpcSchema)(req) }).pipe(
    Command.match({
      onSuccess: () => M.SucceededRpc(),
      onFailure: (e) => M.FailedRpc({ message: e.message })
    })
  )

export const initialModel = (): AppModel => ({
  tab: "rig",
  selected: null,
  sheet: null,
  drag: null,
  knobMenu: null,
  picker: null,
  presetName: "",
  toneId: "",
  ports: null,
  error: null,
  busy: 0
})
