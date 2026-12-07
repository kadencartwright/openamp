// @vitest-environment happy-dom
// The pedalboard, knob, capture picker and stage screens.
import { assert, describe, expect, it } from "@effect/vitest"
import { Effect } from "effect"
import { HtmlLocator, HtmlScene } from "effect/ui/html/testing"
import { Locator, Story } from "effect/ui/testing"
import type { LibraryItem, NodeState, ParamDesc, RigState, Telemetry } from "../src/shared/protocol.ts"
import { AppMessage, AppNoDeps } from "../src/ui/App.ts"
import { pickPlan } from "../src/ui/picker.ts"
import {
  calibrationDb,
  captureMake,
  captureOf,
  echoTaps,
  filterItems,
  groupItems,
  initials,
  blockFile,
  blockName,
  dspRows,
  liveScenes,
  modePresets,
  rankIrs,
  sceneSummary,
  sceneVarying,
  stageSwitches,
  stereoOut,
  tileSubtitle,
  tileValues
} from "../src/ui/rigInfo.ts"
import { formatValue, grText, noteName } from "../src/ui/format.ts"
import { tapNodeOf } from "../src/ui/rigView.ts"
import { SendRpc } from "../src/ui/services.ts"
import { tunerState } from "../src/ui/tuner.ts"

const p = (id: string, value: number, extra: Partial<ParamDesc> = {}): ParamDesc => ({
  id,
  name: id,
  unit: "",
  min: 0,
  max: 1,
  default: 0.5,
  kind: "continuous",
  value,
  ...extra
})

const node = (id: string, type: string, params: Array<ParamDesc>, extra: Partial<NodeState> = {}): NodeState => ({
  id,
  type,
  inputs: 1,
  outputs: 1,
  bypass: false,
  bypassable: type !== "input" && type !== "output",
  params,
  config: {},
  asset: null,
  info: {},
  ...extra
})

const nam = (id: string, name: string, meta: Record<string, string>, level?: number): LibraryItem => ({
  id,
  kind: "nam",
  name,
  file: `/lib/nam/${id}.nam`,
  size: 1,
  added: "",
  source: { kind: "upload" },
  info: { family: "A2 (slimmable)", ...(level !== undefined ? { input_level_dbu: level } : {}), metadata: meta }
})
const ir = (id: string, name: string): LibraryItem => ({
  id,
  kind: "ir",
  name,
  file: `/lib/ir/${id}.wav`,
  size: 1,
  added: "",
  source: { kind: "upload" },
  info: { length_ms: 500, channels: 1 }
})

const library: Array<LibraryItem> = [
  nam("c30", "94 Match C30 A 3 MV30", { gear_make: "Matchless C-30", modeled_by: "signaltheory", gear_type: "amp_cab", tone_type: "clean" }, 6.5),
  nam("ac30di", "AC30-6 TB Nrm 3 DI", { gear_make: "VOX AC30", modeled_by: "signaltheory", gear_type: "amp", tone_type: "vox" }, 6.5),
  nam("kilt", "Kilt X DRV", { gear_make: "JHS Kilt 10", modeled_by: "signaltheory", gear_type: "pedal" }, 6.5),
  { ...nam("bare", "Old capture", {}), favourite: true },
  ir("dc30", "TF MATCH DC30 G12H U87"),
  ir("green", "TF AC30 2x12 G12M GREEN BETA 57")
]

const delay = node("dly", "delay", [
  p("time_ms", 380, { unit: "ms", min: 1, max: 2000 }),
  p("feedback", 0.4),
  p("mix", 0.3),
  { ...p("sync", 2, { kind: "choice", min: 0, max: 5 }), choices: ["free", "1/4", "dotted 1/8", "1/8", "1/4 triplet", "1/2"] },
  p("bpm", 100, { unit: "BPM", min: 40, max: 240 })
], { inputs: 2, outputs: 2 })

const graph = {
  generation: 1,
  nodes: [
    node("in", "input", [], { inputs: 0, outputs: 2 }),
    node("od1", "drive", [p("drive", 0.35), p("tone", 0.55)], { bypass: true, ui: { label: "Drive 1" } }),
    node("amp", "nam", [p("input_db", 0, { unit: "dB", min: -24, max: 24, default: 0 }), p("interface_dbu", 12.5, { unit: "dBu", min: -10, max: 30 })], {
      asset: { path: "/lib/nam/c30.nam" },
      info: { family: "A2 (slimmable)", calibration_db: 6 }
    }),
    node("cab", "ir", [p("mix", 1)], { outputs: 2 }),
    delay,
    node("verb", "ambient", [p("mix", 0.55), p("decay_s", 12, { unit: "s", min: 0.5, max: 30 })], { inputs: 2, outputs: 2 }),
    node("out", "output", [], { inputs: 2, outputs: 2 })
  ],
  edges: [
    { from: "in:0", to: "od1:0" },
    { from: "od1:0", to: "amp:0" },
    { from: "amp:0", to: "cab:0" },
    { from: "cab:0", to: "dly:0" },
    { from: "cab:1", to: "dly:1" },
    { from: "dly:0", to: "verb:0" },
    { from: "dly:1", to: "verb:1" },
    { from: "verb:0", to: "out:0" },
    { from: "verb:1", to: "out:1" }
  ]
}

const scene = (name: string, mix: number, decay: number, od1Off: boolean) => ({
  name,
  params: { verb: { mix, decay_s: decay }, dly: { mix: 0.3, feedback: 0.4 } },
  bypass: { od1: od1Off, cab: false }
})

const rig: RigState = {
  engine: { connected: true, error: null, status: {} },
  graph,
  preset: { id: "p1", name: "Sunday AM", dirty: false, scene: 1, scenes: [scene("CLN", 0.28, 4.5, true), scene("PAD", 0.55, 12, true), scene("LD", 0.3, 5, false)], mode: "guitar" },
  presets: [{ id: "p0", name: "Early", updated: "" , mode: "guitar" }, { id: "p1", name: "Sunday AM", updated: "" , mode: "guitar" }, { id: "p2", name: "Evening", updated: "" , mode: "guitar" }],
  templates: [],
  instruments: [],
  hostBuffer: { guitar: null, keys: 256 },
  sfz: { dirs: ["/home/u/Music/sfz"], files: [] },
  catalog: [
    { type: "nam", label: "NAM amp", category: "amp", description: "", params: [] },
    { type: "ir", label: "Cabinet IR", category: "cab", description: "", params: [] },
    { type: "delay", label: "Stereo delay", category: "time", description: "", params: [] },
    { type: "ambient", label: "Ambient reverb", category: "time", description: "", params: [] },
    { type: "drive", label: "Drive", category: "drive", description: "", params: [] }
  ],
  library,
  midi: { mappings: [], learning: null, last: null },
  tone3000: { configured: false, connected: false },
  notice: null
}

const telemetry: Telemetry = {
  callbacks: 1, xruns: 0, deadline_misses: 0, rt_allocations: 0, graph_swaps: 0, bad_block_sizes: 0, generation: 1,
  sample_rate: 48000, block_size: 64, host_block: 64, period_us: 1333, dsp_avg_us: 100, dsp_max_us: 200,
  load_avg_pct: 7, load_max_pct: 12, state: "running", muted: false,
  inputs: [{ peak: 0.1, clips: 0 }], outputs: [{ peak: 0.3, clips: 0 }, { peak: 0.3, clips: 0 }], output_overs: [0, 0]
}
const loaded = { rig, telemetry, connected: true }
const lastReq = (s: { pending: ReadonlyArray<{ command: { args: unknown } }> }) =>
  (s.pending[s.pending.length - 1]!.command.args as { req: Record<string, unknown> }).req

describe("rig helpers", () => {
  it("reads what a capture is from its metadata", () => {
    const c = captureOf(library[1]!)
    assert.strictEqual(c.gear, "amp")
    assert.strictEqual(c.make, "VOX AC30")
    assert.strictEqual(calibrationDb(c, 12.5), 6)
    assert.strictEqual(calibrationDb({ ...c, levelDbu: -30 }, 12.5), 24) // clamped like the engine
    assert.isNull(calibrationDb(captureOf(library[3]!), 12.5))
  })

  it("trusts a capture's make only when it matches the file (not the mic someone typed in)", () => {
    assert.strictEqual(captureMake("94 Match C30 A 3 MV30", "Matchless C-30", "matchless"), "Matchless C-30")
    assert.strictEqual(captureMake("AC30-6 TB Nrm 3 DI", "VOX AC30", "vox"), "VOX AC30")
    assert.strictEqual(captureMake("TF 66 PRINCETON 1 - Top Boost", "Fender Princeton Reverb 1966", "1x10"), "Fender Princeton Reverb 1966")
    assert.strictEqual(captureMake("Match SPR-C 120 3 ES412", "Matchless Superchief 120", "boutique"), "Matchless Superchief 120")
    assert.strictEqual(captureMake("TF AC30 G12M 5 - NORMAL", "Shure 545", "ac30"), "AC30") // the mic, not the amp
    assert.strictEqual(captureMake("mystery", "Shure 545", null), null)
    assert.strictEqual(captureMake("Kilt X DRV", null, "jhs"), null)
  })

  it("filters by words and by kind, and groups by gear", () => {
    const nams = library.filter((i) => i.kind === "nam")
    assert.deepStrictEqual(filterItems(nams, "ac30 vox", "all").map((i) => i.id), ["ac30di"])
    assert.deepStrictEqual(filterItems(nams, "", "pedal").map((i) => i.id), ["kilt"])
    assert.deepStrictEqual(filterItems(nams, "", "amp").map((i) => i.id), ["ac30di"])
    assert.deepStrictEqual(filterItems(nams, "", "favourite").map((i) => i.id), ["bare"])
    assert.deepStrictEqual(groupItems(nams).map((g) => g.group), [
      "Matchless C-30 · signaltheory",
      "VOX AC30 · signaltheory",
      "JHS Kilt 10 · signaltheory",
      "Other"
    ])
    assert.strictEqual(initials(library[1]!), "AC30")
    assert.strictEqual(initials(library[2]!), "JK")
  })

  it("suggests the IR that shares words with the capture", () => {
    const irs = library.filter((i) => i.kind === "ir")
    assert.strictEqual(rankIrs(irs, library[1]!)[0]!.id, "green")
  })

  it("marks params that change between scenes, reading the active one live", () => {
    // Stored PAD still says mix 0.55, but the rig moved: the live value wins.
    const live = { ...rig, graph: { ...graph, nodes: graph.nodes.map((n) => (n.id === "verb" ? { ...n, params: [p("mix", 0.9), p("decay_s", 12)] } : n)) } }
    assert.strictEqual(liveScenes(live)[1]!.params.verb!.mix, 0.9)
    assert.strictEqual(liveScenes(live)[0]!.params.verb!.mix, 0.28)
    assert.deepStrictEqual([...sceneVarying(rig.preset.scenes, "verb")].sort(), ["decay_s", "mix"])
    assert.strictEqual(sceneVarying(rig.preset.scenes, "dly").size, 0)
  })

  it("summarises a scene and picks the stage footswitches", () => {
    assert.deepStrictEqual(sceneSummary(rig.preset.scenes[2]!, graph, rig), [
      "Drive 1",
      "Amp · 94 Match C30 A 3 MV30",
      "Cab · IR",
      "Delay 30% · fb 40%",
      "Ambient 5 s"
    ])
    assert.deepStrictEqual(stageSwitches(graph).map((n) => n.id), ["od1", "dly", "verb"])
  })

  it("knows mono from stereo and what a tile shows", () => {
    assert.isFalse(stereoOut(graph, "amp"))
    assert.isTrue(stereoOut(graph, "cab"))
    assert.deepStrictEqual(tileValues(delay), [["Echo", "450 ms"], ["Mix", "30%"]])
  })
})

describe("compressor", () => {
  const comp = node("comp", "comp", [
    p("input_db", 6, { unit: "dB", min: -20, max: 40 }),
    p("attack_ms", 2, { unit: "ms", min: 0.02, max: 20, log: true }),
    { ...p("ratio", 0, { kind: "choice", min: 0, max: 4 }), choices: ["4:1", "8:1", "12:1", "20:1", "all"] }
  ])
  const withComp = {
    ...rig,
    graph: {
      ...graph,
      nodes: [graph.nodes[0]!, comp, ...graph.nodes.slice(1)],
      edges: [{ from: "in:0", to: "comp:0" }, { from: "comp:0", to: "od1:0" }, ...graph.edges.slice(1)]
    },
    catalog: [...rig.catalog, { type: "comp", label: "FET compressor", category: "dynamics", description: "", params: [] }]
  }

  it("shows the ratio, Input and Attack on its tile, and gets a stage footswitch", () => {
    assert.deepStrictEqual(tileValues(comp), [["Input", "+6"], ["Attack", "2.0 ms"]])
    assert.strictEqual(tileSubtitle(comp, withComp), "4:1")
    assert.strictEqual(tileSubtitle({ ...comp, params: comp.params.map((x) => x.id === "ratio" ? { ...x, value: 4 } : x) }, withComp), "all buttons")
    assert.deepStrictEqual(stageSwitches(withComp.graph).map((n) => n.id), ["comp", "od1", "dly", "verb"])
    assert.strictEqual(grText(0.01), "0 dB")
    assert.strictEqual(grText(4.46), "−4.5 dB")
  })

  it.effect("the board meters its gain reduction", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      s.loaded("rig", withComp).loaded("telemetry", { ...telemetry, nodes: { comp: { peaks: [0.2], gr_db: 6.2 } } })
        .loaded("connected", true)
        .expect(Locator.text("−6.2 dB")).toExist()
        .expect(Locator.text("4:1")).toExist()
    }))
})

describe("poly octave", () => {
  const oct = node("oct", "octave", [
    p("sub2", 0), p("sub1", 0.5), p("dry", 1), p("up1", 0.6), p("up2", 0),
    p("attack_ms", 1, { unit: "ms", min: 1, max: 2000, log: true })
  ])
  it("lists the voices that are up, shows −1 and +1 on its tile, gets a footswitch", () => {
    assert.strictEqual(tileSubtitle(oct, rig), "−1 · dry · +1")
    assert.strictEqual(tileSubtitle({ ...oct, params: oct.params.map((x) => ({ ...x, value: 0 })) }, rig), "silent")
    assert.deepStrictEqual(tileValues(oct), [["−1 oct", "50%"], ["+1 oct", "60%"]])
    assert.deepStrictEqual(stageSwitches({ ...graph, nodes: [...graph.nodes, oct] }).map((n) => n.id), ["od1", "dly", "verb", "oct"])
  })
})

describe("tape echo", () => {
  const tape = (vals: Record<string, number> = {}) =>
    node("tape", "tape", [
      p("time_ms", vals.time_ms ?? 300, { unit: "ms", min: 40, max: 2000, log: true }),
      p("feedback", vals.feedback ?? 0.5, { max: 1.1 }),
      p("mix", vals.mix ?? 0.4),
      { ...p("heads", vals.heads ?? 0, { kind: "choice", min: 0, max: 3 }), choices: ["long", "short + long", "middle + long", "all three"] },
      { ...p("sync", vals.sync ?? 0, { kind: "choice", min: 0, max: 5 }), choices: ["free", "1/4", "dotted 1/8", "1/8", "1/4 triplet", "1/2"] },
      p("bpm", vals.bpm ?? 120, { min: 40, max: 240 })
    ], { inputs: 2, outputs: 2 })

  it("shows its echo time and heads on the tile, and gets a stage footswitch", () => {
    assert.deepStrictEqual(tileValues(tape()), [["Echo", "300 ms"], ["Mix", "40%"]])
    assert.strictEqual(tileSubtitle(tape(), rig), "1 head")
    assert.strictEqual(tileSubtitle(tape({ heads: 1 }), rig), "short+long")
    assert.strictEqual(tileSubtitle(tape({ heads: 3, sync: 2, bpm: 100 }), rig), "dotted 1/8")
    assert.deepStrictEqual(tileValues(tape({ sync: 2, bpm: 100 }))[0], ["Echo", "450 ms"])
    // Repeats run to 110 % (an engine float: 1.1000000238): still a percentage.
    assert.strictEqual(formatValue(p("feedback", 1.05, { max: 1.1000000238 }), 1.05), "105%")
    assert.deepStrictEqual(stageSwitches({ ...graph, nodes: [...graph.nodes, tape()] }).map((n) => n.id), ["od1", "dly", "verb", "tape"])
  })

  it("echo graph: one head repeats every Time; with all three, every head feeds the repeats", () => {
    const one = echoTaps(tape(), 1500)
    assert.deepStrictEqual(one.map(([t]) => Math.round(t)), [300, 600, 900, 1200, 1500])
    assert.ok(Math.abs(one[0]![1] - 0.4) < 1e-9 && Math.abs(one[1]![1] - 0.2) < 1e-9)
    const all = echoTaps(tape({ heads: 3, feedback: 0.6 }), 600)
    // 100, 200, 300 ms from the hit, then the repeats of those through every head.
    assert.deepStrictEqual(all.map(([t]) => Math.round(t)), [100, 200, 300, 400, 500, 600])
    assert.ok(all[3]![1] > 0 && all.every(([, a]) => a <= 0.4))
  })

  it("tap tempo drives it (the tempo stays song-wide), also on the stage screen", () => {
    const withTape = { ...rig, graph: { ...graph, nodes: graph.nodes.filter((n) => n.type !== "delay").concat(tape()) } }
    assert.strictEqual(tapNodeOf(withTape)?.id, "tape")
  })
})

describe("knobs", () => {
  it.effect("dragging up raises the value and sends it; a tap opens the options", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, loaded)
      s.send(AppMessage.PressedKnob({ node: "verb", param: "mix", y: 400 }))
      assert.include(s.model.drag, { node: "verb", param: "mix", value: 0.55, moved: false })
      s.send(AppMessage.DraggedKnob({ y: 398, fine: false })) // jitter: nothing sent
      assert.strictEqual(s.pending.length, 0)
      s.send(AppMessage.DraggedKnob({ y: 356, fine: false })).expectExact(SendRpc)
      const req = lastReq(s)
      assert.strictEqual(req._tag, "SetParam")
      expect(req.value as number).toBeCloseTo(0.75, 2) // 44 px of 220 = +20 %
      s.resolve(SendRpc, null)
      s.send(AppMessage.ReleasedKnob())
      assert.isNull(s.model.drag)
      assert.isNull(s.model.knobMenu)

      s.send(AppMessage.PressedKnob({ node: "verb", param: "mix", y: 400 }))
      s.send(AppMessage.ReleasedKnob())
      assert.deepStrictEqual(s.model.knobMenu, { node: "verb", param: "mix" })
    }))

  it.effect("Shift turns four times finer", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, loaded)
      s.send(AppMessage.PressedKnob({ node: "verb", param: "mix", y: 400 }))
      s.send(AppMessage.DraggedKnob({ y: 356, fine: true })).expectExact(SendRpc)
      expect(lastReq(s).value as number).toBeCloseTo(0.6, 2)
      s.resolve(SendRpc, null)
    }))

  it.effect("a drag whose knob went away ends at the next release anywhere", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, loaded)
      s.send(AppMessage.SelectedNode({ id: "verb" }))
      s.send(AppMessage.PressedKnob({ node: "verb", param: "mix", y: 400 }))
      s.send(AppMessage.PointerUpAnywhere()) // the knob is still there: its own pointerup decides
      assert.isNotNull(s.model.drag)
      s.send(AppMessage.SelectedTab({ tab: "stage" })) // a second finger changes tab
      assert.isNull(s.model.drag)
      s.send(AppMessage.SelectedTab({ tab: "rig" }))
      s.send(AppMessage.PressedKnob({ node: "verb", param: "mix", y: 400 }))
      s.send(AppMessage.SelectedNode({ id: "dly" }))
      assert.isNull(s.model.drag)
      s.send(AppMessage.SelectedNode({ id: "verb" }))
      s.send(AppMessage.PressedKnob({ node: "gone", param: "mix", y: 400 })) // removed by another client
      s.send(AppMessage.PointerUpAnywhere())
      assert.isNull(s.model.drag)
    }))

  it.effect("the editor shows knobs, scene marks and the scene table", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      s.loaded("rig", rig).loaded("telemetry", telemetry).loaded("connected", true)
        .click(HtmlLocator.role("button", { name: "Ambient reverb verb" }))
        .expect(HtmlLocator.role("slider", { name: "mix" })).toExist()
        .expect(Locator.text("2 set per scene · now PAD")).toExist()
        .expect(Locator.text("12.00 s")).toExist()
        .expect(HtmlLocator.role("img", { name: "Tail: 12.0 s to silence" })).toExist()
    }))
})

describe("capture picker", () => {
  it.effect("an amp-only capture loads with the suggested cab IR, in one step", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, loaded)
      s.send(AppMessage.OpenedPicker({ node: "amp" }))
      assert.strictEqual(s.model.sheet, "picker")
      assert.strictEqual(s.model.picker?.item, "c30") // the loaded one
      s.send(AppMessage.PressedPickItem({ id: "ac30di" }))
      assert.strictEqual(s.model.picker?.ir, "green")
      s.send(AppMessage.PressedPickLoad()).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), {
        _tag: "AssignAssets",
        assets: [{ node: "amp", item: "ac30di" }, { node: "cab", item: "green" }],
        bypass: []
      })
      assert.isNull(s.model.sheet)
      s.resolve(SendRpc, null)
    }))

  it("an amp + cab capture switches a running Cabinet IR off; a pedal just loads", () => {
    const picker = { node: "amp", query: "", filter: "all" as const, item: "c30", ir: null }
    assert.deepStrictEqual(pickPlan(rig, picker)?.bypass, [{ node: "cab", bypass: true }])
    assert.deepStrictEqual(pickPlan(rig, { ...picker, item: "kilt" })?.bypass, [])
    const cabOff = { ...rig, graph: { ...graph, nodes: graph.nodes.map((n) => (n.id === "cab" ? { ...n, bypass: true } : n)) } }
    assert.deepStrictEqual(pickPlan(cabOff, { ...picker, item: "ac30di", ir: "dc30" })?.bypass, [{ node: "cab", bypass: false }])
  })

  it("\"No IR\" for an amp-only capture switches a running cab off rather than keep the old IR", () => {
    const picker = { node: "amp", query: "", filter: "all" as const, item: "ac30di", ir: null }
    assert.deepStrictEqual(pickPlan(rig, picker), {
      assets: [{ node: "amp", item: "ac30di" }],
      bypass: [{ node: "cab", bypass: true }],
      label: "Load amp · Cab IR off"
    })
    const cabOff = { ...rig, graph: { ...graph, nodes: graph.nodes.map((n) => (n.id === "cab" ? { ...n, bypass: true } : n)) } }
    assert.deepStrictEqual(pickPlan(cabOff, picker)?.bypass, [])
    assert.strictEqual(pickPlan(cabOff, picker)?.label, "Load amp (no cab)")
  })

  it.effect("a plain load is a single AssignAsset", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, loaded)
      s.send(AppMessage.OpenedPicker({ node: "amp" }))
      s.send(AppMessage.PressedPickItem({ id: "kilt" }))
      s.send(AppMessage.PressedPickLoad()).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "AssignAsset", node: "amp", item: "kilt" })
      s.resolve(SendRpc, null)
      s.send(AppMessage.PressedFavourite({ id: "kilt", on: true })).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "SetFavourite", id: "kilt", on: true })
      s.resolve(SendRpc, null)
    }))

  it.effect("the sheet searches, filters and explains the missing cab", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      s.loaded("rig", rig).loaded("telemetry", telemetry).loaded("connected", true)
        .click(HtmlLocator.role("button", { name: "NAM amp amp" }))
        .click(HtmlLocator.role("button", { name: "Choose capture…" }))
        .expect(HtmlLocator.role("dialog", { name: "Choose a file" })).toExist()
        .expect(Locator.text("VOX AC30 · signaltheory")).toExist()
        .click(HtmlLocator.role("button", { name: "Pedals 1" }))
        .expect(HtmlLocator.role("button", { name: "Kilt X DRV" })).toExist()
        .expect(HtmlLocator.role("button", { name: "AC30-6 TB Nrm 3 DI" })).toBeAbsent()
        .click(HtmlLocator.role("button", { name: "All 4" }))
        .click(HtmlLocator.role("button", { name: "AC30-6 TB Nrm 3 DI" }))
        .expect(Locator.text("This capture has no cab.")).toExist()
        .expect(HtmlLocator.role("button", { name: "Load amp + cab IR" })).toExist()
    }))
})

describe("stage mode", () => {
  it.effect("shows scenes with what is on, footswitches and a big TAP", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      s.loaded("rig", rig).loaded("telemetry", telemetry).loaded("connected", true)
        .click(HtmlLocator.role("tab", { name: "Stage" }))
        .expect(HtmlLocator.role("button", { name: "Scene PAD" })).toExist()
        .expect(Locator.text("Ambient 12 s")).toExist()
        .expect(HtmlLocator.role("button", { name: "Enable od1" })).toExist()
        .expect(HtmlLocator.role("button", { name: "Tap tempo for dly" })).toExist()
        .expect(Locator.text("STAGE MODE · LOCKED")).toExist()
    }))

  it.effect("number keys stomp the footswitches, T taps, arrows step presets", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, loaded)
      s.send(AppMessage.PressedStageSwitch({ index: 0 })).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "SetBypass", node: "od1", bypass: false })
      s.resolve(SendRpc, null)
      s.send(AppMessage.PressedStageSwitch({ index: 9 }))
      assert.strictEqual(s.pending.length, 0)
      s.send(AppMessage.PressedStageTap()).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "Tap", node: "dly" })
      s.resolve(SendRpc, null)
      s.send(AppMessage.PressedStageScene({ index: 2 })).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "SelectScene", index: 2 })
      s.resolve(SendRpc, null)
      s.send(AppMessage.PressedStageScene({ index: 3 })) // only three scenes: D does nothing
      assert.strictEqual(s.pending.length, 0)
      s.send(AppMessage.PressedPresetStep({ delta: 1 })).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "LoadPreset", id: "p2" })
      s.resolve(SendRpc, null)
      s.send(AppMessage.PressedPresetStep({ delta: -2 })).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "LoadPreset", id: "p2" }) // wraps: 1 - 2 -> 2
      s.resolve(SendRpc, null)
    }))
})

describe("tuner", () => {
  const tuning = (cents: number): Telemetry => ({
    ...telemetry,
    muted: false,
    tuner: { hz: 110 * Math.pow(2, cents / 1200), level_db: -20, channel: 0, muting: true, clarity: 0.99, note: "A", octave: 2, cents }
  })

  it("reads a note, its cents and whether it is in tune", () => {
    const s = tunerState(tuning(-12).tuner)
    assert.strictEqual(s.kind, "note")
    if (s.kind !== "note") return
    assert.isFalse(s.inTune)
    expect(s.needle).toBeCloseTo(38, 5)
    assert.isTrue((tunerState(tuning(2).tuner) as { inTune: boolean }).inTune)
    assert.strictEqual(tunerState({ hz: 0, level_db: -90, channel: 0, muting: true }).kind, "listening")
    assert.strictEqual(tunerState(undefined).kind, "off")
  })

  it.effect("the top bar button and the U key switch the tuner", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, loaded)
      s.send(AppMessage.PressedTuner({ on: true })).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "Tuner", on: true })
      s.resolve(SendRpc, null)
      s.send(AppMessage.PressedStageTuner()).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "Tuner", on: true }) // telemetry says it is off
      s.resolve(SendRpc, null)
    }))

  it.effect("while tuning, a strip shows the note under the top bar and the stage card fills in", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      s.loaded("rig", rig).loaded("telemetry", tuning(-12)).loaded("connected", true)
        .expect(HtmlLocator.role("status", { name: "Tuner" })).toExist()
        .expect(Locator.text("A2")).toExist()
        .expect(Locator.text("−12¢ · 109.2 Hz")).toExist()
        .expect(HtmlLocator.role("button", { name: "Tuner" })).toExist()
        .click(HtmlLocator.role("tab", { name: "Stage" }))
        .expect(Locator.text("TUNER · OUTPUT MUTED")).toExist()
        .expect(HtmlLocator.role("img", { name: "-12 cents" })).toExist()
    }))

  it.effect("a reading that rounds to zero cents never shows a minus sign", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      s.loaded("rig", rig).loaded("telemetry", tuning(-0.4)).loaded("connected", true)
        .expect(Locator.text("0¢ · 110.0 Hz")).toExist()
        .expect(HtmlLocator.role("img", { name: "0 cents" })).toExist()
    }))
})

describe("keys mode", () => {
  const zone = [
    { ...p("midi_channel", 0, { kind: "choice", min: 0, max: 16 }), choices: ["omni", ...Array.from({ length: 16 }, (_, i) => String(i + 1))] },
    p("key_low", 0, { unit: "note", min: 0, max: 127 }),
    p("key_high", 127, { unit: "note", min: 0, max: 127 }),
    p("transpose", 0, { unit: "st", min: -48, max: 48 })
  ]
  const piano = node("piano", "lv2", [
    p("level_db", -9, { unit: "dB", min: -40, max: 12 }),
    ...zone,
    { ...p("lv2_preset", 1, { kind: "choice", min: 0, max: 8 }), choices: ["(plugin default)", "Concert Piano", "Dark Piano", "Dance Piano", "MDA Piano", "Plain Piano", "School Piano", "Broken Piano", "Compressed Piano"] }
  ], { inputs: 0, outputs: 2, info: { name: "mda Piano", instrument: true, uri: "urn:piano" } })
  const pad = node("pad", "pad", [p("attack_s", 1.2, { unit: "s", min: 0.005, max: 8 }), p("level_db", -8, { unit: "dB", min: -40, max: 6 }), ...zone], { inputs: 0, outputs: 2 })
  const keysGraph = {
    generation: 2,
    nodes: [node("in", "input", [], { inputs: 0, outputs: 2 }), piano, pad, node("out", "output", [], { inputs: 2, outputs: 0 })],
    edges: [
      { from: "piano:0", to: "out:0" }, { from: "piano:1", to: "out:1" },
      { from: "pad:0", to: "out:0" }, { from: "pad:1", to: "out:1" }
    ]
  }
  const keysRig: RigState = {
    ...rig,
    graph: keysGraph,
    preset: { id: "k1", name: "Sunday P&W Keys", dirty: false, scene: 0, scenes: [{ name: "Piano + Pad", params: {}, bypass: {} }], mode: "keys" },
    presets: [...rig.presets, { id: "k1", name: "Sunday P&W Keys", updated: "", mode: "keys" }, { id: "k2", name: "Christmas Eve", updated: "", mode: "keys" }],
    templates: [{ id: "default", name: "Default rig", mode: "guitar" }, { id: "keys-worship", name: "Sunday P&W Keys", mode: "keys" }],
    catalog: [...rig.catalog, { type: "pad", label: "Pad synth", category: "instrument", description: "Worship pad", params: [] }],
    instruments: [{ uri: "urn:piano", name: "mda Piano", outputs: 2 }, { uri: "urn:organ", name: "setBfree Organ", outputs: 2 }]
  }

  it("names notes and semitones, and shows an instrument's preset or zone", () => {
    assert.strictEqual(noteName(60), "C4")
    assert.strictEqual(noteName(61), "C♯4")
    assert.strictEqual(formatValue(p("key_low", 21, { unit: "note", min: 0, max: 127 }), 21), "A0")
    assert.strictEqual(formatValue(p("transpose", -12, { unit: "st", min: -48, max: 48 }), -12), "−12 st")
    assert.strictEqual(formatValue(p("transpose", 7, { unit: "st", min: -48, max: 48 }), 7), "+7 st")
    assert.strictEqual(tileSubtitle(piano, keysRig), "Concert") // "Concert Piano" on the Piano block
    assert.strictEqual(tileSubtitle(pad, keysRig), "pad synth")
    const split = { ...pad, params: pad.params.map((x) => (x.id === "key_high" ? { ...x, value: 59 } : x)) }
    assert.strictEqual(tileSubtitle(split, keysRig), "C-1–B3")
    assert.deepStrictEqual(tileValues(pad), [["Swell", "1.2 s"], ["Level", "-8"]])
    assert.deepStrictEqual(tileValues(piano), [["Level", "-9"], ["Trans", "0 st"]])
    assert.deepStrictEqual(modePresets(keysRig).map((x) => x.id), ["k1", "k2"])
    assert.deepStrictEqual(modePresets(rig).map((x) => x.id), ["p0", "p1", "p2"])
    assert.deepStrictEqual(stageSwitches(keysGraph).map((n) => n.id), ["piano", "pad"])
  })

  it.effect("the toggle switches mode; preset arrows stay within the mode", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, { ...loaded, rig: keysRig })
      s.send(AppMessage.PressedPresetStep({ delta: 1 })).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "LoadPreset", id: "k2" })
      s.resolve(SendRpc, null)
      s.send(AppMessage.PressedPresetStep({ delta: -1 })).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "LoadPreset", id: "k2" }) // wraps within the two keys presets
      s.resolve(SendRpc, null)
      s.send(AppMessage.PressedMode({ mode: "guitar" })).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "SetMode", mode: "guitar" })
      s.resolve(SendRpc, null)
      // "+ Add instrument" with nothing selected: an LV2 instrument by its URI.
      s.send(AppMessage.PressedInsert({ type: "lv2", uri: "urn:organ" })).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "InsertNode", type: "lv2", after: "in", config: { uri: "urn:organ" } })
      s.resolve(SendRpc, null)
    }))

  it.effect("keys mode: the toggle, no tuner, instruments to add, long choices as a list", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      s.loaded("rig", keysRig).loaded("telemetry", telemetry).loaded("connected", true)
        .expect(HtmlLocator.role("button", { name: "Keys" })).toExist()
        .expect(HtmlLocator.role("button", { name: "Guitar" })).toExist()
        .expect(HtmlLocator.role("button", { name: "Tuner" })).toBeAbsent()
        .expect(Locator.text("PRESET 1 OF 2")).toExist()
        .expect(Locator.text("Concert")).toExist() // the piano tile: its preset
        .click(HtmlLocator.role("button", { name: "+ Add instrument" }))
        .expect(Locator.text("setBfree Organ")).toExist()
        .expect(Locator.text("Pad synth")).toExist()

      const e = yield* HtmlScene.make(AppNoDeps, {})
      e.loaded("rig", keysRig).loaded("telemetry", telemetry).loaded("connected", true)
        .click(HtmlLocator.role("button", { name: "lv2 piano" }))
        .expect(HtmlLocator.role("combobox", { name: "lv2_preset" })).toExist()
        .expect(HtmlLocator.role("combobox", { name: "midi_channel" })).toExist()
        .expect(HtmlLocator.role("slider", { name: "transpose" })).toExist()
    }))
})

describe("sfizz (SFZ instruments)", () => {
  const grand = (file: string | null, found = true) =>
    node("grand", "lv2", [p("volume", 0, { unit: "", min: -80, max: 6 })], {
      inputs: 0,
      outputs: 2,
      info: { name: "sfizz", instrument: true, file_label: "SFZ file", file, ...(file ? { file_found: found } : {}) }
    })
  const file = "/home/u/Music/sfz/Salamander/SalamanderGrandPiano-V3+20200602.sfz"
  const sfzRig: RigState = {
    ...rig,
    graph: { generation: 3, nodes: [grand(null)], edges: [] },
    sfz: { dirs: ["/home/u/Music/sfz"], files: [{ file, name: "Salamander Grand Piano V3" }] }
  }

  it("the tile says which instrument is loaded, or that none is / the file is gone", () => {
    assert.strictEqual(tileSubtitle(grand(file), rig), "Salamander Grand Piano V3")
    assert.strictEqual(tileSubtitle(grand(null), rig), "no SFZ file")
    assert.strictEqual(tileSubtitle(grand(file, false), rig), "file missing")
    assert.isNull(blockFile(node("d", "delay", [])))
  })

  it.effect("choosing an SFZ sends it for the selected block", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, { ...loaded, rig: sfzRig })
      s.send(AppMessage.SelectedNode({ id: "grand" }))
      s.send(AppMessage.OpenedSheet({ sheet: "sfz" }))
      s.send(AppMessage.PressedSfz({ file })).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "SetNodeFile", node: "grand", file })
      s.resolve(SendRpc, null)
      assert.isNull(s.model.sheet)
    }))

  it.effect("the editor offers the SFZ list", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      s.loaded("rig", sfzRig).loaded("telemetry", telemetry).loaded("connected", true)
        .click(HtmlLocator.role("button", { name: "lv2 grand" }))
        .expect(Locator.text("none loaded")).toExist()
        .click(HtmlLocator.role("button", { name: "Choose SFZ…" }))
        .expect(Locator.text("Salamander Grand Piano V3")).toExist()
    }))
})

describe("I/O tab: host buffer per mode, DSP per block", () => {
  const jackRig: RigState = { ...rig, engine: { connected: true, error: null, status: { backend: { backend: "jack" } } } }
  const timed: Telemetry = {
    ...telemetry,
    nodes: {
      dly: { peaks: [0, 0], dsp_avg_us: 20, dsp_max_us: 30, dsp_peak_us: 90, overruns: 0 },
      verb: { peaks: [0, 0], dsp_avg_us: 150, dsp_max_us: 300, dsp_peak_us: 1400, overruns: 3 },
      od1: { peaks: [0], dsp_avg_us: 10, dsp_max_us: 10, dsp_peak_us: 200, overruns: 0 },
      out: { peaks: [0, 0] } // an older engine: no timing
    }
  }

  it("lists blocks with timing, the ones blamed for overruns first, then by peak", () => {
    const rows = dspRows(jackRig, timed)
    assert.deepStrictEqual(rows.map((r) => r.id), ["verb", "od1", "dly"])
    const verb = rig.graph!.nodes.find((n) => n.id === "verb")!
    assert.deepStrictEqual(rows[0], { id: "verb", name: blockName(verb, rig.catalog), avgUs: 150, peakUs: 1400, overruns: 3 })
    assert.deepStrictEqual(dspRows(jackRig, null), [])
  })

  it.effect("picks the host buffer for the current mode and resets the DSP counters", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, { ...loaded, rig: jackRig, telemetry: timed })
      s.send(AppMessage.PressedHostBuffer({ frames: 128 })).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "SetHostBuffer", frames: 128 })
      s.resolve(SendRpc, null)
      s.send(AppMessage.PressedHostBuffer({ frames: null })).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "SetHostBuffer", frames: null })
      s.resolve(SendRpc, null)
      s.send(AppMessage.PressedResetDsp()).expectExact(SendRpc)
      assert.deepStrictEqual(lastReq(s), { _tag: "ResetDsp" })
      s.resolve(SendRpc, null)
    }))

  it.effect("shows the mode's buffer (keys: 256 until changed) and the slowest blocks", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      const keysRig: RigState = { ...jackRig, preset: { ...jackRig.preset, mode: "keys" } }
      s.loaded("rig", keysRig).loaded("telemetry", timed).loaded("connected", true)
        .click(HtmlLocator.role("tab", { name: "I/O" }))
        .expect(Locator.text("Host buffer (keys mode):")).toExist()
        .expect(HtmlLocator.role("button", { name: "256" })).toHaveAttribute("aria-pressed", "true")
        .expect(HtmlLocator.role("button", { name: "Server" })).toHaveAttribute("aria-pressed", "false")
        .expect(Locator.text("1400")).toExist()
    }))

  it.effect("no host buffer choice on a backend that has none (virtual)", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      s.loaded("rig", rig).loaded("telemetry", timed).loaded("connected", true)
        .click(HtmlLocator.role("tab", { name: "I/O" }))
        .expect(Locator.text("DSP per block")).toExist()
        .expect(HtmlLocator.role("button", { name: "Server" })).toBeAbsent()
    }))
})
