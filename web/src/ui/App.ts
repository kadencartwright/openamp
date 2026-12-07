// The OpenAmp touch UI: one root component, laid out for a 16" touch screen
// on a stand (big targets, no hover, no right-click, works in fullscreen).
//
// Fetched/pushed data (rig state, telemetry) lives in stream queries; the
// Model holds only what the user is doing (tab, selection, open sheet, knob
// being turned, picker choice, text drafts).
import { AsyncResult } from "effect/reactivity"
import { Command, Component } from "effect/ui"
import { Html, HtmlSubscription } from "effect/ui/html"
import type { LibraryItem, MidiTarget, RigState, Telemetry } from "../shared/protocol.ts"
import { fromSlider, sceneLetter, SLIDER_STEPS, typeLabel } from "./format.ts"
import type { H, Tab } from "./model.ts"
import { AppMessage, AppModel, ab, initialModel, M, rpc } from "./model.ts"
import { cabAfter, PickerSheet, pickPlan } from "./picker.ts"
import { hasTempo } from "../shared/graphOps.ts"
import { libraryItemOf, RigTab, tapNodeOf, TopBar } from "./rigView.ts"
import { captureOf, dspRows, modePresets, rankIrs, stageSwitches } from "./rigInfo.ts"
import {
  CommandLayers,
  ConnectionQuery,
  LiveLayers,
  Navigate,
  RigQuery,
  SendRpc,
  TelemetryQuery,
  ToggleFullscreen,
  UploadAsset
} from "./services.ts"
import { STAGE_SCENE_KEYS, STAGE_SWITCH_KEYS, StageTab } from "./stage.ts"
import { TunerStrip } from "./tuner.ts"

export { AppMessage, AppModel, Sheet, Tab } from "./model.ts"

// ------------------------------------------------------------------ views

const Attribution = (h: H, i: LibraryItem) =>
  i.source.kind === "tone3000"
    ? h.span.class("attribution").children(
      `${i.source.title}${i.source.creator ? ` by ${i.source.creator}` : ""} · ${i.source.license} · `,
      h.a.attrs({ href: i.source.url, target: "_blank", rel: "noopener" }).children("TONE3000")
    )
    : h.span.class("attribution").children(i.source.kind === "upload" ? "uploaded" : `from ${i.source.kind === "local" ? i.source.path : ""}`)

const LibraryTab = (h: H, rig: RigState, model: AppModel) => {
  const sel = model.selected ? rig.graph?.nodes.find((n) => n.id === model.selected) : undefined
  const section = (kind: "nam" | "ir", title: string, accept: string) =>
    h.section.class("library-section").children(
      h.div.class("section-head").children(
        h.h2.children(title),
        h.label.class("button").children(
          `Add ${kind === "nam" ? ".nam files" : "IR WAVs"}`,
          h.input.attrs({ type: "file", accept, multiple: "" }).class("visually-hidden").value("")
            .on("change", ({ files }) => M.ChoseFiles({ kind, files }))
        )
      ),
      h.ul.class("library-list").children(
        rig.library.filter((i) => i.kind === kind).map((i) =>
          h.li.key(i.id).children(
            h.div.class("lib-main").children(h.strong.children(i.name), Attribution(h, i)),
            sel && sel.type === kind &&
              h.button.on("click", M.PressedAssign({ node: sel.id, item: i.id })).children(`Load into ${sel.id}`),
            h.button.class("small danger").on("click", M.PressedDeleteItem({ id: i.id })).children("Delete")
          )
        )
      )
    )
  return h.div.class("library-tab").children(
    model.busy > 0 && h.p.class("hint").attr("role", "status").children("Working…"),
    section("nam", "Amp models (NAM)", ".nam"),
    section("ir", "Cabinet IRs", ".wav,.flac,.aiff,.aif"),
    h.section.class("library-section tone3000").children(
      h.h2.children("TONE3000"),
      !rig.tone3000.configured
        ? h.p.class("hint").children(
          "Not configured. Register an OAuth client at tone3000.com and pass its id with --tone3000-client-id-file (see README).",
        )
        : h.div.children(
          h.p.children(
            rig.tone3000.connected ? "Connected. " : "",
            "Pick a tone on TONE3000; its models download into this library with their creator and licence."
          ),
          h.div.class("row").children(
            h.button.class("primary").on("click", M.PressedTone3000()).children("Browse & select a tone"),
            rig.tone3000.connected &&
              h.form.class("row").on("submit", M.PressedToneImport()).children(
                h.input.attrs({ type: "text", inputmode: "numeric", placeholder: "Tone id", "aria-label": "Tone id" })
                  .value(model.toneId).on("input", ({ value }) => M.UpdatedToneId({ value })),
                h.button.attr("type", "submit").children("Import by id")
              ),
            rig.tone3000.connected && h.button.on("click", M.PressedTone3000Logout()).children("Disconnect")
          )
        ),
      h.p.class("powered").children(
        "Powered by ",
        h.a.attrs({ href: "https://www.tone3000.com", target: "_blank", rel: "noopener" }).children("TONE3000")
      )
    )
  )
}

interface PortInfo {
  readonly name: string
  readonly type: string
  readonly direction: "input" | "output"
  readonly physical: boolean
  readonly connections: ReadonlyArray<string>
}

const IoTab = (h: H, rig: RigState, t: Telemetry | null, model: AppModel) => {
  const backend = (rig.engine.status as { backend?: Record<string, unknown> } | null)?.backend ?? {}
  const client = typeof backend.client === "string" && backend.client ? backend.client : "openamp"
  const ports: ReadonlyArray<PortInfo> | null = Array.isArray(model.ports) ? (model.ports as Array<PortInfo>) : null
  const mine = (p: PortInfo) => p.name.startsWith(`${client}:`)
  const mode = rig.preset.mode
  const dsp = dspRows(rig, t)
  const isMidi = (p: PortInfo) => p.type.includes("midi")
  const rows: Array<[string, string]> = [
    ["Backend", String(backend.backend ?? "?")],
    ["Sample rate", t ? `${t.sample_rate} Hz` : "?"],
    ["Internal block", t ? `${t.block_size}` : "?"],
    ["Host buffer", t ? `${t.host_block} (${(t.period_us / 1000).toFixed(2)} ms)` : "?"],
    ["DSP load avg / max", t ? `${t.load_avg_pct.toFixed(1)} % / ${t.load_max_pct.toFixed(1)} %` : "?"],
    ["xruns / deadline misses", t ? `${t.xruns} / ${t.deadline_misses}` : "?"],
    ["RT allocations", t ? String(t.rt_allocations) : "?"]
  ]
  if (backend.reported_roundtrip_ms !== undefined)
    rows.push(["JACK-reported round trip", `${Number(backend.reported_roundtrip_ms).toFixed(2)} ms (measure with jack_iodelay)`])
  // One row per engine port; buttons for every compatible port on the other side.
  const portRows = (own: ReadonlyArray<PortInfo>, others: ReadonlyArray<PortInfo>, ownIsSink: boolean) =>
    own.map((o) =>
      h.div.key(o.name).class("port-row").children(
        h.strong.children(o.name.slice(client.length + 1)),
        others.filter((x) => isMidi(x) === isMidi(o)).map((x) => {
          const on = o.connections.includes(x.name)
          return h.button.key(x.name).class(on ? "active" : "").attr("aria-pressed", ab(on))
            .on("click", M.PressedConnect({ from: ownIsSink ? x.name : o.name, to: ownIsSink ? o.name : x.name, disconnect: on }))
            .children(x.name)
        })
      )
    )
  return h.div.class("io-tab").children(
    h.section.children(
      h.h2.children("Engine"),
      h.dl.class("info").children(rows.flatMap(([k, v]) => [h.dt.children(k), h.dd.children(v)])),
      backend.backend === "jack"
        ? h.div.class("row").attr("role", "group").attr("aria-label", "Host buffer").children(
          h.span.children(`Host buffer (${mode} mode): `),
          [null, 64, 128, 256, 512, 1024].map((b) =>
            h.button.key(`hb${b ?? "server"}`).class(rig.hostBuffer[mode] === b ? "active" : "")
              .attr("aria-pressed", ab(rig.hostBuffer[mode] === b))
              .on("click", M.PressedHostBuffer({ frames: b })).children(b === null ? "Server" : String(b))
          )
        )
        : null,
      h.div.class("row").attr("role", "group").attr("aria-label", "Block size").children(
        h.span.children("Block size: "),
        [32, 64, 128].map((b) =>
          h.button.key(`b${b}`).class(t?.block_size === b ? "active" : "")
            .on("click", M.PressedBlockSize({ size: b })).children(String(b))
        )
      ),
      h.p.class("hint").children(
        "Host buffer: the period OpenAmp asks PipeWire/JACK for while it is in this mode (remembered per mode; " +
          "\"Server\" = the system's own, engine.blockSize). Larger is safer against crackles, smaller has less latency. " +
          "Block size: how the engine splits each period internally."
      )
    ),
    h.section.children(
      h.div.class("section-head").children(
        h.h2.children("DSP per block"),
        h.button.on("click", M.PressedResetDsp()).children("Reset")
      ),
      h.table.class("dsp").children(
        h.thead.children(h.tr.children(
          h.th.children("Block"),
          h.th.children("avg µs"),
          h.th.children("peak µs"),
          h.th.children("overruns")
        )),
        h.tbody.children(dsp.map((r) =>
          h.tr.key(r.id).class(r.overruns > 0 ? "bad" : "").children(
            h.td.children(r.name),
            h.td.children(r.avgUs.toFixed(0)),
            h.td.children(r.peakUs.toFixed(0)),
            h.td.children(String(r.overruns))
          )
        ))
      ),
      h.p.class("hint").children(
        `Each block's time per call, against ${t ? (t.period_us).toFixed(0) : "?"} µs per period. ` +
          "Peak and overruns count until Reset; overruns: periods that ran out of time with this block taking the most of it. " +
          "Every overrun is a crackle."
      )
    ),
    h.section.children(
      h.div.class("section-head").children(
        h.h2.children("Ports"),
        h.button.on("click", M.PressedListPorts()).children("Refresh")
      ),
      ports
        ? h.div.class("ports").children(
          h.h3.children("Engine inputs ← sources"),
          portRows(ports.filter((p) => mine(p) && p.direction === "input"), ports.filter((p) => !mine(p) && p.direction === "output"), true),
          h.h3.children("Engine outputs → destinations"),
          portRows(ports.filter((p) => mine(p) && p.direction === "output"), ports.filter((p) => !mine(p) && p.direction === "input"), false)
        )
        : h.p.class("hint").children(
          model.ports === null ? "Tap Refresh to list JACK/PipeWire ports." : "This backend has no ports to route."
        ),
      h.p.class("hint").children(
        "OpenAmp remembers these connections, also ones made in qpwgraph or pw-link, and restores them after a restart or when the device is plugged back in."
      )
    )
  )
}

const MidiTab = (h: H, rig: RigState) => {
  const learning = rig.midi.learning
  const targetText = (t: MidiTarget) =>
    t.kind === "param"
      ? `${t.node} · ${t.param}`
      : t.kind === "bypass"
      ? `${t.node} on/off`
      : t.kind === "scene"
      ? `Scene ${sceneLetter(t.index)}`
      : t.kind === "preset"
      ? `Preset ${rig.presets.find((p) => p.id === t.id)?.name ?? t.id}`
      : t.kind === "tap"
      ? `${t.node} tap tempo`
      : "Mute"
  const bypassable = rig.graph?.nodes.filter((n) => n.bypassable && n.type !== "input" && n.type !== "output") ?? []
  const delays = rig.graph?.nodes.filter((n) => hasTempo(n.type)) ?? []
  const learnButton = (t: MidiTarget, label: string) =>
    h.button.key(label).class(learning && targetText(learning) === targetText(t) ? "active" : "")
      .on("click", M.PressedLearn({ target: t })).children(label)
  return h.div.class("midi-tab").children(
    h.section.children(
      h.h2.children("MIDI foot controller"),
      learning
        ? h.div.class("learning").attr("role", "status").children(
          `Learning ${targetText(learning)}: press a footswitch or move a pedal…`,
          h.button.on("click", M.PressedLearn({ target: null })).children("Cancel")
        )
        : h.p.class("hint").children(
          "Tap a target, then press the switch on your controller. Sliders have their own MIDI learn button."
        ),
      rig.midi.last && h.p.class("hint").children(`Last MIDI: ${rig.midi.last.map((b) => b.toString(16).padStart(2, "0")).join(" ")}`),
      h.h3.children("Scenes"),
      h.div.class("row wrap").children(
        [0, 1, 2, 3].map((i) => learnButton({ kind: "scene", index: i }, `Scene ${sceneLetter(i)}`)),
        learnButton({ kind: "mute" }, "Mute")
      ),
      h.h3.children("Block on/off"),
      h.div.class("row wrap").children(bypassable.map((n) => learnButton({ kind: "bypass", node: n.id }, n.id))),
      delays.length > 0 && h.h3.children("Tap tempo"),
      delays.length > 0 &&
        h.div.class("row wrap").children(delays.map((n) => learnButton({ kind: "tap", node: n.id }, `Tap ${n.id}`))),
      h.h3.children("Presets"),
      h.div.class("row wrap").children(rig.presets.map((p) => learnButton({ kind: "preset", id: p.id }, p.name)))
    ),
    h.section.children(
      h.h2.children("Mappings"),
      rig.midi.mappings.length === 0
        ? h.p.class("hint").children("None yet.")
        : h.ul.class("library-list").children(
          rig.midi.mappings.map((m) =>
            h.li.key(m.id).children(
              h.div.class("lib-main").children(
                h.strong.children(`${m.message.toUpperCase()} ${m.number}${m.channel ? ` ch ${m.channel}` : ""}`),
                h.span.children(` → ${targetText(m.target)}`)
              ),
              h.button.class("small danger").on("click", M.PressedRemoveMapping({ id: m.id })).children("Remove")
            )
          )
        )
    )
  )
}

const PresetsSheet = (h: H, rig: RigState) =>
  h.div.class("sheet-body").children(
    h.h2.children(rig.preset.mode === "keys" ? "Keys presets" : "Guitar presets"),
    modePresets(rig).length === 0 && h.p.class("hint").children("No saved presets yet."),
    h.ul.class("library-list").children(
      modePresets(rig).map((p) =>
        h.li.key(p.id).class(p.id === rig.preset.id ? "current" : "").children(
          h.button.class("lib-main big").on("click", M.PressedLoadPreset({ id: p.id })).children(p.name),
          h.button.class("small danger").on("click", M.PressedDeletePreset({ id: p.id })).children("Delete")
        )
      )
    ),
    h.h3.children("New from template"),
    h.div.class("row wrap").children(
      rig.templates.filter((t) => t.mode === rig.preset.mode).map((t) => h.button.key(t.id).on("click", M.PressedNewPreset({ template: t.id })).children(t.name))
    )
  )

const SaveSheet = (h: H, rig: RigState, model: AppModel) =>
  h.form.class("sheet-body").on("submit", M.PressedSave({ asNew: rig.preset.id === null })).children(
    h.h2.children("Save preset"),
    h.label.children(
      "Name",
      h.input.attrs({ type: "text", maxlength: "60" }).value(model.presetName)
        .on("input", ({ value }) => M.UpdatedPresetName({ name: value }))
    ),
    h.p.class("hint").children(`Saves the chain, models, IRs and scene ${sceneLetter(rig.preset.scene)}'s settings.`),
    h.div.class("row").children(
      h.button.class("primary").attr("type", "submit").children(rig.preset.id ? "Save" : "Save new"),
      rig.preset.id && h.button.attr("type", "button").on("click", M.PressedSave({ asNew: true })).children("Save as new")
    )
  )

// Instruments (played from the MIDI keyboard) first in keys mode, last in guitar mode.
const InsertSheet = (h: H, rig: RigState, model: AppModel) => {
  const keys = rig.preset.mode === "keys"
  const effects = rig.catalog.filter((c) => c.type !== "lv2" && c.category !== "instrument")
  const instruments = [
    ...rig.catalog.filter((c) => c.category === "instrument").map((c) =>
      h.button.key(c.type).class("catalog-item instrument").on("click", M.PressedInsert({ type: c.type, uri: null })).children(
        h.strong.children(c.label),
        h.span.children(c.description)
      )
    ),
    ...rig.instruments.map((i) =>
      h.button.key(i.uri).class("catalog-item instrument").on("click", M.PressedInsert({ type: "lv2", uri: i.uri })).children(
        h.strong.children(i.name),
        h.span.children(`LV2 instrument · ${i.outputs === 1 ? "mono" : "stereo"}`)
      )
    )
  ]
  const instrumentPart = [
    h.h3.key("h-inst").children("Instruments"),
    h.p.key("p-inst").class("hint").children("Played from the MIDI keyboard; added alongside the other instruments."),
    h.div.key("inst").class("catalog").children(instruments)
  ]
  const effectPart = model.selected !== null && [
    h.h3.key("h-fx").children(`Effects after ${model.selected}`),
    h.div.key("fx").class("catalog").children(
      effects.map((c) =>
        h.button.key(c.type).class("catalog-item").on("click", M.PressedInsert({ type: c.type, uri: null })).children(
          h.strong.children(c.label),
          h.span.children(c.description)
        )
      )
    )
  ]
  return h.div.class("sheet-body").children(
    h.h2.children(keys ? "Add an instrument or effect" : `Add a block after ${model.selected ?? ""}`),
    ...(keys ? [...instrumentPart, ...(effectPart || [])] : [...(effectPart || []), ...instrumentPart])
  )
}

// SFZ instruments found in the SFZ folders, for the selected sfizz block.
const SfzSheet = (h: H, rig: RigState, model: AppModel) => {
  const n = rig.graph?.nodes.find((x) => x.id === model.selected)
  const current = (n?.info as { file?: unknown } | undefined)?.file
  return h.div.class("sheet-body").children(
    h.h2.children(`SFZ instrument for ${model.selected ?? ""}`),
    rig.sfz.files.length === 0
      ? h.p.class("hint").children(
        `No .sfz files found in ${rig.sfz.dirs.join(", ")}. Unpack an SFZ instrument (its .sfz file and its samples folder) there, then Rescan.`
      )
      : h.ul.class("library-list").children(
        rig.sfz.files.map((f) =>
          h.li.key(f.file).class(f.file === current ? "current" : "").children(
            h.button.class("lib-main big").attr("title", f.file).on("click", M.PressedSfz({ file: f.file })).children(
              h.strong.children(f.name),
              h.span.class("dim").children(` ${f.file.split("/").slice(-2, -1)[0] ?? ""}`)
            )
          )
        )
      ),
    h.div.class("row").children(
      h.button.on("click", M.PressedRescanSfz()).children("Rescan"),
      h.span.class("hint").children(`Looks in ${rig.sfz.dirs.join(", ")}`)
    )
  )
}

const MoveSheet = (h: H, rig: RigState, model: AppModel) =>
  h.div.class("sheet-body").children(
    h.h2.children(`Move ${model.selected ?? ""} after…`),
    h.div.class("row wrap").children(
      (rig.graph?.nodes ?? []).filter((n) => n.type !== "output" && n.id !== model.selected).map((n) =>
        h.button.key(n.id).on("click", M.PressedMove({ after: n.id })).children(`${typeLabel(n.type, rig.catalog)} · ${n.id}`)
      )
    )
  )

// ------------------------------------------------------------------ component

const rigOf = (q: unknown): RigState | null => (AsyncResult.isSuccess(q as never) ? (q as { value: RigState }).value : null)
const telemetryOf = (q: unknown): Telemetry | null =>
  AsyncResult.isSuccess(q as never) ? (q as { value: Telemetry }).value : null

// Drag distance for a full knob turn (px); Shift turns four times finer.
const KNOB_TRAVEL_PX = 220

export const AppNoDeps = Html.component({
  name: "OpenAmp",
  model: AppModel,
  message: AppMessage,
  queries: {
    rig: { query: RigQuery, args: () => ({}) },
    telemetry: { query: TelemetryQuery, args: () => ({}) },
    connected: { query: ConnectionQuery, args: () => ({}) }
  }
}).make({
  init: initialModel,
  subscriptions: ({ model }) => [
    model.tab === "stage" && model.sheet === null &&
      HtmlSubscription.shortcuts([
        ...STAGE_SCENE_KEYS.map((key, index) => ({ key, message: M.PressedStageScene({ index }) })),
        ...STAGE_SWITCH_KEYS.map((key, index) => ({ key, message: M.PressedStageSwitch({ index }) })),
        { key: "t", message: M.PressedStageTap() },
        { key: "m", message: M.PressedStageMute() },
        { key: "u", message: M.PressedStageTuner() }
      ]),
    model.drag !== null && HtmlSubscription.onDocument("pointerup", M.PointerUpAnywhere()),
    model.drag !== null && HtmlSubscription.onDocument("pointercancel", M.PointerUpAnywhere())
  ],
  update: {
    SelectedTab: ($, { tab }) => $.evolve({ tab, sheet: null, knobMenu: null, picker: null, drag: null }),
    SelectedNode: ($, { id }) => $.evolve({ selected: id, sheet: null, knobMenu: null, drag: null }),
    OpenedSheet: ($, { sheet }) => {
      const rig = rigOf($.queries.rig)
      return $.evolve({
        sheet,
        picker: sheet === "picker" ? $.model.picker : null,
        presetName: sheet === "save" ? rig?.preset.name ?? "" : $.model.presetName
      })
    },
    ToggledBypass: ($, { bypass, node }) => $.run(rpc({ _tag: "SetBypass", node, bypass })),
    MovedParam: ($, { node, param, value }) =>
      $.evolve({ drag: { node, param, value, startY: 0, startPos: 0, moved: true } }).run(rpc({ _tag: "SetParam", node, param, value })),
    ReleasedParam: ($) => $.evolve({ drag: null }),
    PressedParamReset: ($, { node, param, value }) =>
      $.evolve({ drag: null }).run(rpc({ _tag: "SetParam", node, param, value })),
    PressedKnob: ($, { node, param, y }) => {
      const p = rigOf($.queries.rig)?.graph?.nodes.find((n) => n.id === node)?.params.find((x) => x.id === param)
      if (!p) return $.model
      const value = p.value ?? p.default
      const t = p.log && p.min > 0 ? Math.log(value / p.min) / Math.log(p.max / p.min) : (value - p.min) / (p.max - p.min || 1)
      return $.evolve({ drag: { node, param, value, startY: y, startPos: Math.min(1, Math.max(0, t)) * SLIDER_STEPS, moved: false } })
    },
    DraggedKnob: ($, { fine, y }) => {
      const d = $.model.drag
      if (!d) return $.model
      const p = rigOf($.queries.rig)?.graph?.nodes.find((n) => n.id === d.node)?.params.find((x) => x.id === d.param)
      if (!p) return $.evolve({ drag: null })
      const dy = d.startY - y
      if (!d.moved && Math.abs(dy) < 4) return $.model
      const pos = Math.min(SLIDER_STEPS, Math.max(0, d.startPos + (dy * SLIDER_STEPS * (fine ? 0.25 : 1)) / KNOB_TRAVEL_PX))
      const value = fromSlider(p, pos)
      const next = $.evolve({ drag: { ...d, value, moved: true }, knobMenu: null })
      return value === d.value ? next : next.run(rpc({ _tag: "SetParam", node: d.node, param: d.param, value }))
    },
    ReleasedKnob: ($) => {
      const d = $.model.drag
      if (!d) return $.model
      // A tap without a turn opens the knob's options.
      return d.moved
        ? $.evolve({ drag: null })
        : $.evolve({ drag: null, knobMenu: { node: d.node, param: d.param } })
    },
    CancelledKnob: ($) => $.evolve({ drag: null }),
    // The knob's own pointerup normally ends a drag. If the knob went away
    // mid-drag (another tab, preset or block, or a remote change), its capture
    // went with it: end the drag here so a stale value is never shown.
    PointerUpAnywhere: ($) => {
      const d = $.model.drag
      if (!d) return $.model
      const live = $.model.tab === "rig" && $.model.selected === d.node &&
        (rigOf($.queries.rig)?.graph?.nodes.some((n) => n.id === d.node && n.params.some((p) => p.id === d.param)) ?? false)
      return live ? $.model : $.evolve({ drag: null })
    },
    OpenedKnobMenu: ($, { node, param }) => $.evolve({ knobMenu: { node, param }, drag: null }),
    ClosedKnobMenu: ($) => $.evolve({ knobMenu: null }),
    PressedScene: ($, { index }) => {
      const rig = rigOf($.queries.rig)
      return rig && index >= Math.max(4, rig.preset.scenes.length) ? $.model : $.run(rpc({ _tag: "SelectScene", index }))
    },
    // A stage key only reaches a scene the stage screen shows; it never creates one.
    PressedStageScene: ($, { index }) => {
      const rig = rigOf($.queries.rig)
      return rig && index < Math.min(STAGE_SCENE_KEYS.length, rig.preset.scenes.length)
        ? $.run(rpc({ _tag: "SelectScene", index }))
        : $.model
    },
    PressedMute: ($, { on }) => $.run(rpc({ _tag: "Mute", on })),
    PressedStageSwitch: ($, { index }) => {
      const g = rigOf($.queries.rig)?.graph
      const n = g ? stageSwitches(g)[index] : undefined
      return n ? $.run(rpc({ _tag: "SetBypass", node: n.id, bypass: !n.bypass })) : $.model
    },
    PressedStageTap: ($) => {
      const rig = rigOf($.queries.rig)
      const n = tapNodeOf(rig)
      return n ? $.run(rpc({ _tag: "Tap", node: n.id })) : $.model
    },
    PressedStageMute: ($) => $.run(rpc({ _tag: "Mute", on: !(telemetryOf($.queries.telemetry)?.muted ?? false) })),
    PressedLoadPreset: ($, { id }) =>
      $.evolve({ sheet: null, selected: null, knobMenu: null, picker: null, drag: null }).run(rpc({ _tag: "LoadPreset", id })),
    PressedPresetStep: ($, { delta }) => {
      const rig = rigOf($.queries.rig)
      const list = rig ? modePresets(rig) : []
      if (!rig || list.length === 0) return $.model
      const i = list.findIndex((p) => p.id === rig.preset.id)
      const n = list.length
      const next = list[i < 0 ? (delta > 0 ? 0 : n - 1) : (((i + delta) % n) + n) % n]!
      return next.id === rig.preset.id
        ? $.model
        : $.evolve({ selected: null, knobMenu: null, drag: null }).run(rpc({ _tag: "LoadPreset", id: next.id }))
    },
    PressedNewPreset: ($, { template }) =>
      $.evolve({ sheet: null, selected: null, knobMenu: null, drag: null }).run(rpc({ _tag: "NewPreset", template, name: "" })),
    UpdatedPresetName: ($, { name }) => $.evolve({ presetName: name }),
    PressedSave: ($, { asNew }) =>
      $.evolve({ sheet: null }).run(rpc({ _tag: "SavePreset", name: $.model.presetName, asNew })),
    PressedDeletePreset: ($, { id }) => $.run(rpc({ _tag: "DeletePreset", id })),
    PressedInsert: ($, { type, uri }) => {
      // Instruments join the others wherever "+ Add" was pressed; anything
      // else goes after the selected block.
      const rig = rigOf($.queries.rig)
      const after = $.model.selected ?? (type === "pad" || uri !== null ? rig?.graph?.nodes[0]?.id ?? null : null)
      if (after === null) return $.evolve({ sheet: null })
      return $.evolve({ sheet: null }).run(
        rpc({ _tag: "InsertNode", type, after, ...(uri !== null ? { config: { uri } } : {}) })
      )
    },
    PressedSfz: ($, { file }) =>
      $.model.selected === null
        ? $.evolve({ sheet: null })
        : $.evolve({ sheet: null }).run(rpc({ _tag: "SetNodeFile", node: $.model.selected, file })),
    PressedRescanSfz: ($) => $.run(rpc({ _tag: "ScanSfz" })),
    PressedMode: ($, { mode }) =>
      $.evolve({ sheet: null, selected: null, knobMenu: null, picker: null, drag: null }).run(rpc({ _tag: "SetMode", mode })),
    PressedMove: ($, { after }) =>
      $.model.selected === null
        ? $.evolve({ sheet: null })
        : $.evolve({ sheet: null }).run(rpc({ _tag: "MoveNode", node: $.model.selected, after })),
    PressedRemove: ($, { node }) => $.evolve({ selected: null, knobMenu: null, drag: null }).run(rpc({ _tag: "RemoveNode", node })),
    PressedAssign: ($, { item, node }) => $.run(rpc({ _tag: "AssignAsset", node, item })),
    OpenedPicker: ($, { node }) => {
      const rig = rigOf($.queries.rig)
      const n = rig?.graph?.nodes.find((x) => x.id === node)
      if (!rig || !n) return $.model
      const current = libraryItemOf(n, rig.library)
      const cab = n.type === "nam" ? cabAfter(rig, n.id) : undefined
      const cabItem = cab ? libraryItemOf(cab, rig.library) : null
      return $.evolve({
        sheet: "picker",
        knobMenu: null,
        picker: { node, query: "", filter: "all", item: current?.id ?? null, ir: cabItem?.id ?? null }
      })
    },
    UpdatedPickQuery: ($, { query }) => ($.model.picker ? $.evolve({ picker: { ...$.model.picker, query } }) : $.model),
    PressedPickFilter: ($, { filter }) => ($.model.picker ? $.evolve({ picker: { ...$.model.picker, filter } }) : $.model),
    PressedPickItem: ($, { id }) => {
      const p = $.model.picker
      const rig = rigOf($.queries.rig)
      if (!p || !rig) return $.model
      // An amp-only capture suggests the best-matching IR unless one is chosen.
      const item = rig.library.find((i) => i.id === id)
      let ir = p.ir
      if (item && item.kind === "nam" && captureOf(item).gear === "amp" && ir === null) {
        const best = rankIrs(rig.library.filter((i) => i.kind === "ir"), item)[0]
        ir = best?.id ?? null
      }
      return $.evolve({ picker: { ...p, item: id, ir } })
    },
    PressedPickIr: ($, { id }) => ($.model.picker ? $.evolve({ picker: { ...$.model.picker, ir: id } }) : $.model),
    PressedPickLoad: ($) => {
      const rig = rigOf($.queries.rig)
      const plan = rig && $.model.picker ? pickPlan(rig, $.model.picker) : null
      if (!plan) return $.model
      return $.evolve({ sheet: null, picker: null }).run(
        plan.assets.length === 1 && plan.bypass.length === 0
          ? rpc({ _tag: "AssignAsset", node: plan.assets[0]!.node, item: plan.assets[0]!.item })
          : rpc({ _tag: "AssignAssets", assets: plan.assets, bypass: plan.bypass })
      )
    },
    PressedFavourite: ($, { id, on }) => $.run(rpc({ _tag: "SetFavourite", id, on })),
    ChoseFiles: ($, { files, kind }) =>
      $.evolve({ busy: (b) => b + files.length }).run(
        ...files.map((file) =>
          UploadAsset.make({ kind, file }).pipe(
            Command.match({
              onSuccess: (item) => M.SucceededUpload({ item }),
              onFailure: (e) => M.FailedRpc({ message: `${file.name}: ${e.message}` })
            })
          )
        )
      ),
    SucceededUpload: ($) => $.evolve({ busy: (b) => Math.max(0, b - 1) }),
    PressedDeleteItem: ($, { id }) => $.run(rpc({ _tag: "DeleteLibraryItem", id })),
    PressedTone3000: ($) =>
      $.run(
        SendRpc.make({ req: { _tag: "Tone3000Login" } }).pipe(
          Command.match({
            onSuccess: (r) => M.ReceivedLoginUrl({ url: String((r as { url?: unknown })?.url ?? "") }),
            onFailure: (e) => M.FailedRpc({ message: e.message })
          })
        )
      ),
    ReceivedLoginUrl: ($, { url }) =>
      url.startsWith("https://") ? $.run(Navigate.make({ url }).pipe(Command.asNoop)) : $.model,
    PressedTone3000Logout: ($) => $.run(rpc({ _tag: "Tone3000Logout" })),
    UpdatedToneId: ($, { value }) => $.evolve({ toneId: value }),
    PressedToneImport: ($) =>
      $.model.toneId.trim() === ""
        ? $.model
        : $.evolve({ busy: (b) => b + 1, toneId: "" }).run(rpc({ _tag: "Tone3000Import", toneId: $.model.toneId.trim() })),
    PressedListPorts: ($) =>
      $.run(
        SendRpc.make({ req: { _tag: "ListPorts" } }).pipe(
          Command.match({
            onSuccess: (ports) => M.ReceivedPorts({ ports }),
            onFailure: () => M.ReceivedPorts({ ports: { none: true } })
          })
        )
      ),
    ReceivedPorts: ($, { ports }) => $.evolve({ ports }),
    PressedConnect: ($, { disconnect, from, to }) =>
      $.run(rpc({ _tag: "Connect", from, to, disconnect })).run(
        SendRpc.make({ req: { _tag: "ListPorts" } }).pipe(
          Command.match({
            onSuccess: (ports) => M.ReceivedPorts({ ports }),
            onFailure: (e) => M.FailedRpc({ message: e.message })
          })
        )
      ),
    PressedBlockSize: ($, { size }) => $.run(rpc({ _tag: "Rebuild", blockSize: size })),
    PressedHostBuffer: ($, { frames }) => $.run(rpc({ _tag: "SetHostBuffer", frames })),
    PressedResetDsp: ($) => $.run(rpc({ _tag: "ResetDsp" })),
    PressedTap: ($, { node }) => $.run(rpc({ _tag: "Tap", node })),
    PressedTuner: ($, { on }) => $.run(rpc({ _tag: "Tuner", on })),
    PressedStageTuner: ($) => $.run(rpc({ _tag: "Tuner", on: !telemetryOf($.queries.telemetry)?.tuner })),
    PressedLearn: ($, { target }) => $.run(rpc({ _tag: "MidiLearn", target })),
    PressedRemoveMapping: ($, { id }) => $.run(rpc({ _tag: "MidiRemove", id })),
    PressedDismissNotice: ($) => $.run(rpc({ _tag: "DismissNotice" })),
    PressedFullscreen: ($) => $.run(ToggleFullscreen.make({}).pipe(Command.asNoop)),
    SucceededRpc: ($) => ($.model.busy > 0 ? $.evolve({ busy: (b) => b - 1 }) : $.model),
    FailedRpc: ($, { message }) => $.evolve({ error: message, busy: (b) => Math.max(0, b - 1) }),
    DismissedError: ($) => $.evolve({ error: null })
  },
  view: (h, model) => {
    const rig = AsyncResult.isSuccess(h.queries.rig) ? h.queries.rig.value : null
    const t = AsyncResult.isSuccess(h.queries.telemetry) ? h.queries.telemetry.value : null
    const connected = AsyncResult.isSuccess(h.queries.connected) ? h.queries.connected.value : false
    const tabs: Array<[Tab, string, string]> = [
      ["rig", "▦", "Rig"],
      ["library", "♫", "Library"],
      ["io", "⇆", "I/O"],
      ["midi", "⎍", "MIDI"],
      ["stage", "◉", "Stage"]
    ]
    const stage = model.tab === "stage"
    return h.div.class(`app${stage ? " on-stage" : ""}`).children(
      TopBar(h, rig, t, connected, stage),
      !stage && TunerStrip(h, t),
      !connected &&
        h.div.class("banner bad").attr("role", "alert").children("Lost the connection to the control service. Retrying…"),
      connected && rig && !rig.engine.connected &&
        h.div.class("banner bad").attr("role", "alert").children(
          `Engine not reachable${rig.engine.error ? `: ${rig.engine.error}` : ""}. Audio may be off.`
        ),
      rig?.notice &&
        h.div.class("banner").attr("role", "status").children(
          h.span.children(rig.notice),
          h.button.class("small").on("click", M.PressedDismissNotice()).children("OK")
        ),
      model.error &&
        h.div.class("banner bad").attr("role", "alert").children(
          h.span.children(model.error),
          h.button.class("small").on("click", M.DismissedError()).children("OK")
        ),
      h.main.class(`content tab-${model.tab}`).children(
        rig === null
          ? h.p.class("empty").children("Connecting…")
          : model.tab === "rig"
          ? RigTab(h, rig, t, model)
          : model.tab === "library"
          ? LibraryTab(h, rig, model)
          : model.tab === "io"
          ? IoTab(h, rig, t, model)
          : model.tab === "midi"
          ? MidiTab(h, rig)
          : StageTab(h, rig, t)
      ),
      h.nav.class("tabs").attr("role", "tablist").children(
        tabs.map(([tab, icon, label]) =>
          h.button.key(tab).attr("role", "tab").attr("aria-selected", ab(model.tab === tab))
            .class(model.tab === tab ? "active" : "")
            .on("click", M.SelectedTab({ tab })).children(h.span.class("tab-icon").attr("aria-hidden", "true").children(icon), label)
        )
      ),
      model.sheet && rig &&
        h.div.class("sheet-backdrop").children(
          h.div.class(`sheet${model.sheet === "picker" ? " wide" : ""}`).attr("role", "dialog").attr("aria-modal", "true")
            .attr("aria-label", model.sheet === "picker" ? "Choose a file" : model.sheet).children(
              h.button.class("icon sheet-close").attr("aria-label", "Close").on("click", M.OpenedSheet({ sheet: null }))
                .children("✕"),
              model.sheet === "presets"
                ? PresetsSheet(h, rig)
                : model.sheet === "save"
                ? SaveSheet(h, rig, model)
                : model.sheet === "insert"
                ? InsertSheet(h, rig, model)
                : model.sheet === "picker" && model.picker
                ? PickerSheet(h, rig, model.picker)
                : model.sheet === "sfz"
                ? SfzSheet(h, rig, model)
                : MoveSheet(h, rig, model)
            )
        )
    )
  }
})

export const App = AppNoDeps.pipe(Component.provide(LiveLayers), Component.provide(CommandLayers))
