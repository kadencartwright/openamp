import { describe, expect, it } from "vitest"
import {
  addInstrument,
  applyPreferences,
  globMatch,
  sfzName,
  captureScene,
  GraphOpError,
  insertAfter,
  isInstrument,
  layoutColumns,
  modeOf,
  moveAfter,
  removeNode,
  sceneBatch,
  specFromState,
  tapTempo,
  topoOrder,
  uniqueId,
  withScene
} from "../src/shared/graphOps.ts"
import type { Graph, GraphState } from "../src/shared/protocol.ts"

const chain: Graph = {
  nodes: [
    { id: "in", type: "input" },
    { id: "amp", type: "nam" },
    { id: "cab", type: "ir", config: { stereo: true } },
    { id: "rev", type: "reverb" },
    { id: "out", type: "output" }
  ],
  edges: [
    { from: "in:0", to: "amp:0" },
    { from: "amp:0", to: "cab:0" },
    { from: "cab:0", to: "rev:0" },
    { from: "cab:1", to: "rev:1" },
    { from: "rev:0", to: "out:0" },
    { from: "rev:1", to: "out:1" }
  ]
}
const edges = (g: Graph) => g.edges.map((e) => `${e.from}>${e.to}`).sort()

describe("insertAfter", () => {
  it("splices a mono block into a mono link", () => {
    const g = insertAfter(chain, "amp", { id: "gain", type: "gain" }, 1, 1, 1)
    expect(edges(g)).toContain("amp:0>gain:0")
    expect(edges(g)).toContain("gain:0>cab:0")
    expect(edges(g)).not.toContain("amp:0>cab:0")
    expect(g.nodes.map((n) => n.id)).toEqual(["in", "amp", "gain", "cab", "rev", "out"])
  })

  it("splices a stereo block into a stereo link, keeping channels apart", () => {
    const g = insertAfter(chain, "cab", { id: "dly", type: "delay" }, 2, 2, 2)
    expect(edges(g)).toEqual(expect.arrayContaining(["cab:0>dly:0", "cab:1>dly:1", "dly:0>rev:0", "dly:1>rev:1"]))
    expect(edges(g).filter((e) => e.startsWith("cab:"))).toHaveLength(2)
  })

  it("feeds both inputs of a stereo block from a mono source", () => {
    const g = insertAfter(chain, "amp", { id: "dly", type: "delay" }, 2, 2, 1)
    expect(edges(g)).toEqual(expect.arrayContaining(["amp:0>dly:0", "amp:0>dly:1", "dly:0>cab:0"]))
  })

  it("keeps a stereo block stereo when its mono source fanned out to L and R", () => {
    const mono: Graph = {
      nodes: [{ id: "in", type: "input" }, { id: "amp", type: "nam" }, { id: "out", type: "output" }],
      edges: [{ from: "in:0", to: "amp:0" }, { from: "amp:0", to: "out:0" }, { from: "amp:0", to: "out:1" }]
    }
    const g = insertAfter(mono, "amp", { id: "rev", type: "reverb" }, 2, 2, 1)
    expect(edges(g)).toEqual(["amp:0>rev:0", "amp:0>rev:1", "in:0>amp:0", "rev:0>out:0", "rev:1>out:1"])
  })

  it("refuses to insert after the output or duplicate ids", () => {
    expect(() => insertAfter(chain, "out", { id: "x", type: "gain" }, 1, 1, 2)).toThrow(GraphOpError)
    expect(() => insertAfter(chain, "amp", { id: "cab", type: "gain" }, 1, 1, 1)).toThrow(GraphOpError)
    expect(() => insertAfter(chain, "nope", { id: "x", type: "gain" }, 1, 1, 1)).toThrow(GraphOpError)
  })
})

describe("removeNode", () => {
  it("bridges a mono-in stereo-out block", () => {
    const g = removeNode(chain, "cab")
    expect(edges(g)).toEqual(expect.arrayContaining(["amp:0>rev:0", "amp:0>rev:1"]))
    expect(g.nodes.find((n) => n.id === "cab")).toBeUndefined()
  })

  it("bridges a stereo block channel by channel", () => {
    const g = removeNode(chain, "rev")
    expect(edges(g)).toEqual(expect.arrayContaining(["cab:0>out:0", "cab:1>out:1"]))
    expect(edges(g)).not.toContain("cab:0>out:1")
  })

  it("keeps edge gains when bridging", () => {
    const g0: Graph = { ...chain, edges: chain.edges.map((e) => e.to === "cab:0" ? { ...e, gain_db: -6 } : e) }
    const g = removeNode(g0, "cab")
    expect(g.edges.find((e) => e.to === "rev:0")?.gain_db).toBe(-6)
  })

  it("protects input and output", () => {
    expect(() => removeNode(chain, "in")).toThrow(GraphOpError)
    expect(() => removeNode(chain, "out")).toThrow(GraphOpError)
  })

  it("insert then remove restores the original wiring", () => {
    const g = removeNode(insertAfter(chain, "cab", { id: "eq", type: "eq" }, 2, 2, 2), "eq")
    expect(edges(g)).toEqual(edges(chain))
  })
})

describe("moveAfter / order / layout", () => {
  it("moves a block and keeps the graph acyclic", () => {
    const g = moveAfter(chain, "rev", "amp", 2, 2, 1)
    expect(topoOrder(g)).toEqual(["in", "amp", "rev", "cab", "out"])
  })

  it("detects cycles", () => {
    const g: Graph = { ...chain, edges: [...chain.edges, { from: "rev:0", to: "amp:0" }] }
    expect(() => topoOrder(g)).toThrow(GraphOpError)
  })

  it("lays parallel chains out in shared columns", () => {
    const dual: Graph = {
      nodes: ["in", "a", "b", "ca", "cb", "out"].map((id) => ({ id, type: id === "in" ? "input" : id === "out" ? "output" : "gain" })),
      edges: [
        { from: "in:0", to: "a:0" },
        { from: "in:0", to: "b:0" },
        { from: "a:0", to: "ca:0" },
        { from: "b:0", to: "cb:0" },
        { from: "ca:0", to: "out:0" },
        { from: "cb:0", to: "out:1" }
      ]
    }
    expect(layoutColumns(dual)).toEqual([["in"], ["a", "b"], ["ca", "cb"], ["out"]])
  })

  it("makes unique ids", () => {
    expect(uniqueId(chain, "amp")).toBe("amp2")
    expect(uniqueId(chain, "delay")).toBe("delay")
    expect(uniqueId(chain, "bad id!")).toBe("badid")
  })
})

describe("specFromState", () => {
  it("turns a described graph back into a spec with live values", () => {
    const spec = specFromState({
      generation: 2,
      meta: { name: "x" },
      edges: [{ from: "in:0", to: "g:0" }],
      nodes: [{
        id: "g",
        type: "gain",
        inputs: 1,
        outputs: 1,
        bypass: true,
        bypassable: true,
        params: [{ id: "gain_db", name: "Gain", unit: "dB", min: -24, max: 24, default: 0, kind: "continuous", value: -3 }],
        config: { channels: 1 },
        asset: null,
        info: {}
      }]
    })
    expect(spec).toEqual({
      meta: { name: "x" },
      edges: [{ from: "in:0", to: "g:0" }],
      nodes: [{ id: "g", type: "gain", config: { channels: 1 }, asset: null, params: { gain_db: -3 }, bypass: true }]
    })
  })
})

describe("scenes", () => {
  const p = (id: string, value: number) => ({
    id,
    name: id,
    unit: "",
    min: 0,
    max: 1,
    default: 0,
    kind: "continuous" as const,
    value
  })
  const state: GraphState = {
    generation: 1,
    edges: [],
    nodes: [
      { id: "rev", type: "reverb", inputs: 2, outputs: 2, bypass: false, bypassable: true, params: [p("mix", 0.2)], config: {}, asset: null, info: {} },
      { id: "in", type: "input", inputs: 0, outputs: 2, bypass: false, bypassable: false, params: [], config: {}, asset: null, info: {} }
    ]
  }

  it("captures and diffs", () => {
    const scene = captureScene(state, "A")
    expect(scene).toEqual({ name: "A", params: { rev: { mix: 0.2 } }, bypass: { rev: false } })
    expect(sceneBatch(state, scene)).toEqual({ params: [], bypass: [] })
    const other = { name: "B", params: { rev: { mix: 0.5 }, gone: { x: 1 } }, bypass: { rev: true, in: true } }
    expect(sceneBatch(state, other)).toEqual({
      params: [{ node: "rev", param: "mix", value: 0.5 }],
      bypass: [{ node: "rev", bypass: true }]
    })
  })

  it("never stores or recalls the tapped tempo", () => {
    const dly: GraphState = {
      generation: 1,
      edges: [],
      nodes: [{
        id: "dly",
        type: "delay",
        inputs: 2,
        outputs: 2,
        bypass: false,
        bypassable: true,
        params: [p("mix", 0.2), { ...p("bpm", 72), max: 240 }],
        config: {},
        asset: null,
        info: {}
      }]
    }
    expect(captureScene(dly, "A").params).toEqual({ dly: { mix: 0.2 } })
    const tape: GraphState = { ...dly, nodes: [{ ...dly.nodes[0]!, id: "tape", type: "tape" }] }
    expect(captureScene(tape, "A").params).toEqual({ tape: { mix: 0.2 } })
    // an old scene that did store a tempo does not drag it back
    expect(sceneBatch(dly, { name: "B", params: { dly: { mix: 0.4, bpm: 120 } }, bypass: {} }).params).toEqual([
      { node: "dly", param: "mix", value: 0.4 }
    ])
  })

  it("bakes into a graph", () => {
    const g = withScene(chain, { name: "x", params: { rev: { mix: 0.7 } }, bypass: { amp: true } })
    expect(g.nodes.find((n) => n.id === "rev")?.params).toEqual({ mix: 0.7 })
    expect(g.nodes.find((n) => n.id === "amp")?.bypass).toBe(true)
  })
})

describe("tapTempo", () => {
  it("needs two taps, then averages the last five", () => {
    let r = tapTempo([], 1000)
    expect(r.bpm).toBeNull()
    r = tapTempo(r.taps, 1600) // 600 ms = 100 BPM
    expect(r.bpm).toBe(100)
    for (const t of [2200, 2800, 3400, 4000, 4625]) r = tapTempo(r.taps, t)
    expect(r.taps).toHaveLength(5)
    expect(r.intervalMs).toBeCloseTo((4625 - 2200) / 4)
  })
  it("starts over after a pause and clamps to 40..240 BPM", () => {
    let r = tapTempo([0, 500], 5000)
    expect(r.taps).toEqual([5000])
    r = tapTempo([0], 100)
    expect(r.bpm).toBe(240)
    r = tapTempo([0], 1900)
    expect(r.bpm).toBeCloseTo(40, 0)
  })
})

describe("keys mode", () => {
  const keys: Graph = {
    meta: { mode: "keys" },
    nodes: [
      { id: "in", type: "input" },
      { id: "piano", type: "lv2", config: { uri: "urn:piano" } },
      { id: "eq", type: "eq", config: { channels: 2 } },
      { id: "out", type: "output" }
    ],
    edges: [
      { from: "piano:0", to: "eq:0" },
      { from: "piano:1", to: "eq:1" },
      { from: "eq:0", to: "out:0" },
      { from: "eq:1", to: "out:1" }
    ]
  }

  it("an instrument joins the ones already there (its outputs mix with theirs)", () => {
    const g = addInstrument(keys, { id: "pad", type: "pad" }, 2, "piano")
    expect(edges(g)).toEqual(expect.arrayContaining(["pad:0>eq:0", "pad:1>eq:1", "piano:0>eq:0"]))
    expect(g.nodes.map((n) => n.id)).toEqual(["in", "piano", "pad", "eq", "out"])
    expect(layoutColumns(g)[0]).toEqual(["in", "piano", "pad"])
    // A mono organ feeds both sides.
    expect(edges(addInstrument(keys, { id: "organ", type: "lv2" }, 1, "piano"))).toEqual(
      expect.arrayContaining(["organ:0>eq:0", "organ:0>eq:1"])
    )
  })

  it("the first instrument in a guitar rig goes where the input feeds", () => {
    const g = addInstrument(chain, { id: "pad", type: "pad" }, 2, null)
    expect(edges(g)).toEqual(expect.arrayContaining(["in:0>amp:0", "pad:0>amp:0", "pad:1>amp:0"]))
    expect(() => addInstrument(chain, { id: "amp", type: "pad" }, 2, null)).toThrow(GraphOpError)
  })

  it("knows a rig's mode and which blocks are instruments", () => {
    expect(modeOf(keys)).toBe("keys")
    expect(modeOf(chain)).toBe("guitar")
    expect(modeOf({ ...keys, meta: {} })).toBe("keys") // nothing listens to the input
    expect(modeOf(addInstrument(chain, { id: "pad", type: "pad" }, 2, null))).toBe("keys")
    expect(modeOf({ ...chain, meta: { mode: "guitar" } })).toBe("guitar")
    expect(isInstrument({ type: "pad" })).toBe(true)
    expect(isInstrument({ type: "lv2", info: { instrument: true } })).toBe(true)
    expect(isInstrument({ type: "lv2", info: { instrument: false } })).toBe(false)
    expect(isInstrument({ type: "delay" })).toBe(false)
  })
})

describe("SFZ instruments", () => {
  it("names SFZ files and matches patterns", () => {
    expect(sfzName("/m/sfz/Salamander/SalamanderGrandPiano-V3+20200602.sfz")).toBe("Salamander Grand Piano V3")
    expect(sfzName("/m/sfz/x/SalamanderGrandPianoRetuned-V3+20200602.sfz")).toBe("Salamander Grand Piano Retuned V3")
    expect(sfzName("/m/upright_piano.sfz")).toBe("upright piano")
    expect(globMatch("SalamanderGrandPiano-*.sfz", "SalamanderGrandPiano-V3+20200602.sfz")).toBe(true)
    expect(globMatch("SalamanderGrandPiano-*.sfz", "SalamanderGrandPianoRetuned-V3+20200602.sfz")).toBe(false)
    expect(globMatch("*salamander*.SFZ", "SalamanderGrandPianoV3.sfz")).toBe(true)
    expect(globMatch("a.b", "axb")).toBe(false) // dots are literal
  })

  it("a template takes its preferred alternative when it is available", () => {
    const g: Graph = {
      meta: { name: "Keys", prefer: { piano: [{ config: { uri: "urn:sfizz", file: "sfz:Grand*.sfz" }, params: { level_db: 0 } }] } },
      nodes: [{ id: "piano", type: "lv2", config: { uri: "urn:mda", preset: "Concert Piano" }, params: { level_db: -9 } }],
      edges: []
    }
    const found = applyPreferences(g, (c) => ({ ...c, file: "/sfz/Grand.sfz" }))
    expect(found.nodes[0]).toEqual({ id: "piano", type: "lv2", config: { uri: "urn:sfizz", file: "/sfz/Grand.sfz" }, params: { level_db: 0 } })
    expect(found.meta).toEqual({ name: "Keys" })
    const none = applyPreferences(g, () => null)
    expect(none.nodes[0]!.config).toEqual({ uri: "urn:mda", preset: "Concert Piano" })
    expect(none.meta?.prefer).toBeUndefined()
  })
})
