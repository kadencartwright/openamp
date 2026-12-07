// @vitest-environment happy-dom
import { assert, describe, expect, it } from "@effect/vitest"
import { Effect } from "effect"
import { HtmlLocator, HtmlScene } from "effect/ui/html/testing"
import { Locator, Story } from "effect/ui/testing"
import type { RigState, Telemetry } from "../src/shared/protocol.ts"
import { AppMessage, AppNoDeps } from "../src/ui/App.ts"
import { describeInfo, formatValue, fromSlider, toSlider } from "../src/ui/format.ts"
import { SendRpc, UploadAsset } from "../src/ui/services.ts"

const param = (id: string, value: number, extra: Partial<{ unit: string; min: number; max: number; log: boolean }> = {}) => ({
  id,
  name: id,
  unit: extra.unit ?? "",
  min: extra.min ?? 0,
  max: extra.max ?? 1,
  default: 0,
  kind: "continuous" as const,
  value,
  ...(extra.log ? { log: true } : {})
})

const rig: RigState = {
  engine: { connected: true, error: null, status: { backend: { backend: "virtual" } } },
  graph: {
    generation: 3,
    nodes: [
      { id: "in", type: "input", inputs: 0, outputs: 1, bypass: false, bypassable: false, params: [], config: {}, asset: null, info: {} },
      {
        id: "amp",
        type: "nam",
        inputs: 1,
        outputs: 1,
        bypass: false,
        bypassable: true,
        params: [param("input_db", 0, { unit: "dB", min: -24, max: 24 })],
        config: {},
        asset: { path: "/lib/nam/x-Plexi.nam" },
        info: { family: "WaveNet" }
      },
      {
        id: "reverb",
        type: "reverb",
        inputs: 2,
        outputs: 2,
        bypass: true,
        bypassable: true,
        params: [param("mix", 0.2)],
        config: {},
        asset: null,
        info: {}
      },
      { id: "out", type: "output", inputs: 2, outputs: 2, bypass: false, bypassable: false, params: [], config: {}, asset: null, info: {} }
    ],
    edges: [
      { from: "in:0", to: "amp:0" },
      { from: "amp:0", to: "reverb:0" },
      { from: "amp:0", to: "reverb:1" },
      { from: "reverb:0", to: "out:0" },
      { from: "reverb:1", to: "out:1" }
    ]
  },
  preset: { id: "p1", name: "Crunch", dirty: true, scene: 0, scenes: ["A", "B", "C", "D"].map((name) => ({ name, params: {}, bypass: {} })), mode: "guitar" },
  presets: [{ id: "p1", name: "Crunch", updated: "" , mode: "guitar" }],
  templates: [{ id: "default", name: "Default rig", mode: "guitar" }],
  instruments: [],
  hostBuffer: { guitar: null, keys: 256 },
  sfz: { dirs: ["/home/u/Music/sfz"], files: [] },
  catalog: [
    { type: "nam", label: "NAM amp", category: "amp", description: "", params: [] },
    { type: "reverb", label: "Stereo reverb", category: "time", description: "", params: [] },
    { type: "gain", label: "Gain", category: "utility", description: "Clean gain", params: [] }
  ],
  library: [
    {
      id: "l1",
      kind: "nam",
      name: "Plexi",
      file: "/lib/nam/x-Plexi.nam",
      size: 1,
      added: "",
      source: { kind: "tone3000", toneId: "42", modelId: "7", title: "Plexi", creator: "someone", license: "cc-by", url: "https://www.tone3000.com/tones/42" },
      info: {}
    }
  ],
  midi: { mappings: [], learning: null, last: null },
  tone3000: { configured: true, connected: false },
  notice: null
}

const telemetry: Telemetry = {
  callbacks: 1,
  xruns: 0,
  deadline_misses: 0,
  rt_allocations: 0,
  graph_swaps: 0,
  bad_block_sizes: 0,
  generation: 3,
  sample_rate: 48000,
  block_size: 64,
  host_block: 64,
  period_us: 1333,
  dsp_avg_us: 100,
  dsp_max_us: 200,
  load_avg_pct: 7.5,
  load_max_pct: 15,
  state: "running",
  muted: false,
  inputs: [{ peak: 0.1, clips: 0 }],
  outputs: [{ peak: 0.5, clips: 0 }, { peak: 0.5, clips: 0 }],
  output_overs: [0, 0],
  nodes: { amp: { peaks: [0.3] } }
}

const loaded = { rig, telemetry, connected: true }

describe("Model info", () => {
  it("shows the capture level, calibration and what the capture includes", () => {
    const rows = new Map(
      describeInfo({
        family: "A2 (slimmable)",
        input_level_dbu: 6.5,
        calibration_db: 6,
        metadata: { name: "C30", gear_type: "amp_cab" }
      })
    )
    assert.strictEqual(rows.get("Captured at"), "6.5 dBu = 0 dBFS")
    assert.strictEqual(rows.get("Input calibration"), "+6.0 dB")
    assert.strictEqual(rows.get("Captures"), "amp + cab (turn the Cabinet IR off)")
    assert.isFalse(new Map(describeInfo({ calibration_db: 0 })).has("Input calibration"))
  })
})

describe("App update (Story)", () => {
  it.effect("bypass and scene buttons issue RPCs", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, loaded)
      s.send(AppMessage.ToggledBypass({ node: "reverb", bypass: false })).expectExact(SendRpc)
      assert.deepStrictEqual(s.pending[0]!.command.args, { req: { _tag: "SetBypass", node: "reverb", bypass: false } })
      s.resolve(SendRpc, null)
      s.send(AppMessage.PressedScene({ index: 2 })).expectExact(SendRpc)
      assert.deepStrictEqual(s.pending[0]!.command.args, { req: { _tag: "SelectScene", index: 2 } })
      s.resolve(SendRpc, null)
    }))

  it.effect("a slider drag keeps a local value until release", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, loaded)
      s.send(AppMessage.MovedParam({ node: "reverb", param: "mix", value: 0.6 })).expectExact(SendRpc)
      assert.include(s.model.drag, { node: "reverb", param: "mix", value: 0.6 })
      s.resolve(SendRpc, null)
      s.send(AppMessage.ReleasedParam())
      assert.isNull(s.model.drag)
    }))

  it.effect("a failed command shows its error", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, loaded)
      s.send(AppMessage.PressedRemove({ node: "amp" })).expectExact(SendRpc)
      s.fail(SendRpc, { _tag: "RpcError", message: "nope" } as never)
      assert.strictEqual(s.model.error, "nope")
    }))

  it.effect("uploads every chosen file", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, loaded)
      const a = new File(["{}"], "a.nam"), b = new File(["{}"], "b.nam")
      s.send(AppMessage.ChoseFiles({ kind: "nam", files: [a, b] })).expectExact(UploadAsset, UploadAsset)
      assert.strictEqual(s.model.busy, 2)
      const item = rig.library[0]!
      s.resolve(UploadAsset, item).resolve(UploadAsset, item)
      assert.strictEqual(s.model.busy, 0)
    }))
})

describe("App view (Scene)", () => {
  it.effect("renders the chain, meters and status", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      s.loaded("rig", rig).loaded("telemetry", telemetry).loaded("connected", true)
        .expect(Locator.text("Crunch")).toExist()
        .expect(Locator.text("Plexi")).toExist()
        .expect(HtmlLocator.role("img", { name: "DSP load 15%" })).toExist()
        .expect(Locator.text("0 dropouts")).toExist()
        .expect(HtmlLocator.role("button", { name: "Enable reverb" })).toExist()
    }))

  it.effect("tapping a block opens its editor with sliders", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      s.loaded("rig", rig).loaded("telemetry", telemetry).loaded("connected", true)
        .click(HtmlLocator.role("button", { name: "NAM amp amp" }))
        .expect(HtmlLocator.role("region", { name: "Edit amp" })).toExist()
        .expect(HtmlLocator.role("slider", { name: "input_db" })).toExist()
        .expect(Locator.text("0.0 dB")).toExist()
    }))

  it.effect("the library shows TONE3000 attribution", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      s.loaded("rig", rig).loaded("telemetry", telemetry).loaded("connected", true)
        .click(HtmlLocator.role("tab", { name: "Library" }))
        .expect(Locator.text("Powered by")).toExist()
        .expect(HtmlLocator.role("link", { name: "TONE3000" })).toExist()
    }))

  it.effect("warns when the engine is down", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      s.loaded("rig", { ...rig, engine: { connected: false, error: "ECONNREFUSED", status: null } })
        .loaded("telemetry", telemetry).loaded("connected", true)
        .expect(HtmlLocator.role("alert")).toHaveText("Engine not reachable: ECONNREFUSED. Audio may be off.")
    }))
})

describe("tap tempo", () => {
  const syncParam = {
    id: "sync",
    name: "Sync",
    unit: "",
    min: 0,
    max: 5,
    default: 0,
    kind: "choice" as const,
    choices: ["free", "1/4", "dotted 1/8", "1/8", "1/4 triplet", "1/2"],
    value: 2
  }
  const delay = {
    id: "dly",
    type: "delay",
    inputs: 2,
    outputs: 2,
    bypass: false,
    bypassable: true,
    params: [param("time_ms", 380, { unit: "ms", min: 1, max: 2000 }), syncParam, param("bpm", 100, { min: 40, max: 240 })],
    config: {},
    asset: null,
    info: {}
  }
  const withDelay: RigState = { ...rig, graph: { ...rig.graph!, nodes: [...rig.graph!.nodes.slice(0, 2), delay, ...rig.graph!.nodes.slice(2)] } }

  it.effect("a TAP press sends a Tap command for that delay", () =>
    Effect.gen(function*() {
      const s = yield* Story.make(AppNoDeps, {})
      s.given((m) => m, loaded)
      s.send(AppMessage.PressedTap({ node: "dly" })).expectExact(SendRpc)
      assert.deepStrictEqual(s.pending[0]!.command.args, { req: { _tag: "Tap", node: "dly" } })
      s.resolve(SendRpc, null)
    }))

  it.effect("the top bar and the delay editor show TAP with the tempo and the echo time", () =>
    Effect.gen(function*() {
      const s = yield* HtmlScene.make(AppNoDeps, {})
      s.loaded("rig", withDelay).loaded("telemetry", telemetry).loaded("connected", true)
        .expect(HtmlLocator.role("button", { name: "Tap tempo for dly" })).toExist()
        .click(HtmlLocator.role("button", { name: "delay dly" }))
        .expect(Locator.text("Echo 450 ms · dotted 1/8 at 100 BPM")).toExist()
    }))
})

describe("format", () => {
  it("maps log sliders both ways", () => {
    const p = { ...param("hz", 1000, { unit: "Hz", min: 20, max: 20000, log: true }) }
    expect(Math.abs(fromSlider(p, toSlider(p, 1000)) - 1000) / 1000).toBeLessThan(0.01)
    expect(toSlider(p, 20)).toBe(0)
    expect(toSlider(p, 20000)).toBe(1000)
    expect(formatValue(p, 2500)).toBe("2.50 kHz")
    expect(formatValue(p, 0.3)).toBe("0.30 Hz")
    expect(formatValue(p, 4)).toBe("4.0 Hz")
    expect(formatValue(p, 150)).toBe("150 Hz")
    expect(formatValue(param("mix", 0.25), 0.25)).toBe("25%")
  })
})
