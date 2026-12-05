// Pure edits on engine graphs, used by the control service for chain editing
// ("insert after", "remove", "move") and by the UI to lay the graph out.
import type { Graph, GraphEdge, GraphNode, GraphState, Scene } from "./protocol.ts"
import { portRef, splitPort } from "./protocol.ts"

export class GraphOpError extends Error {}

const nodeOf = (ref: string) => splitPort(ref)[0]
const portOf = (ref: string) => splitPort(ref)[1]

const dedupe = (edges: ReadonlyArray<GraphEdge>): Array<GraphEdge> => {
  const seen = new Set<string>()
  return edges.filter((e) => {
    const k = `${e.from}>${e.to}`
    if (seen.has(k)) return false
    seen.add(k)
    return true
  })
}

export const uniqueId = (graph: Graph, base: string): string => {
  const clean = base.replace(/[^A-Za-z0-9_.-]/g, "").slice(0, 48) || "node"
  const ids = new Set(graph.nodes.map((n) => n.id))
  if (!ids.has(clean)) return clean
  for (let i = 2;; ++i) if (!ids.has(`${clean}${i}`)) return `${clean}${i}`
}

// The distinct output ports of `id` that feed anything, ascending.
export const usedOutputs = (graph: Graph, id: string): Array<number> =>
  [...new Set(graph.edges.filter((e) => nodeOf(e.from) === id).map((e) => portOf(e.from)))].sort((a, b) => a - b)

// Inserts `node` (with nIn inputs and nOut outputs) between `after` and
// everything `after` fed. Channel i of the new node reads `after`'s i-th used
// output (the last one repeats, so mono feeds both sides of a stereo effect);
// downstream connections keep their destination and take the new node's
// matching output.
export const insertAfter = (
  graph: Graph,
  after: string,
  node: GraphNode,
  nIn: number,
  nOut: number,
  afterOutputs: number
): Graph => {
  const anchor = graph.nodes.find((n) => n.id === after)
  if (!anchor) throw new GraphOpError(`no node '${after}'`)
  if (anchor.type === "output") throw new GraphOpError("cannot insert after the output")
  if (graph.nodes.some((n) => n.id === node.id)) throw new GraphOpError(`node '${node.id}' already exists`)
  if (nIn < 1 || nOut < 1) throw new GraphOpError("only nodes with audio inputs and outputs can be inserted")
  let used = usedOutputs(graph, after)
  if (used.length === 0) used = Array.from({ length: Math.max(1, afterOutputs) }, (_, i) => i)
  const rewired: Array<GraphEdge> = []
  const kept: Array<GraphEdge> = []
  // When the new block has more outputs than the anchor uses (mono source
  // fanned out to L and R, stereo effect inserted), the k-th destination of an
  // anchor output takes the next new output, so the effect stays stereo.
  const spread = used.length < nOut
  const ordinal = new Map<number, number>()
  for (const e of graph.edges) {
    if (nodeOf(e.from) !== after) {
      kept.push(e)
      continue
    }
    const idx = used.indexOf(portOf(e.from))
    const k = ordinal.get(idx) ?? 0
    ordinal.set(idx, k + 1)
    rewired.push({ ...e, from: portRef(node.id, Math.min(spread ? idx + k : idx, nOut - 1)) })
  }
  const feeds: Array<GraphEdge> = Array.from({ length: nIn }, (_, i) => ({
    from: portRef(after, used[Math.min(i, used.length - 1)]!),
    to: portRef(node.id, i)
  }))
  const at = graph.nodes.indexOf(anchor)
  const nodes = [...graph.nodes.slice(0, at + 1), node, ...graph.nodes.slice(at + 1)]
  return { ...graph, nodes, edges: dedupe([...kept, ...feeds, ...rewired]) }
}

// Adds an instrument (no audio inputs, played from MIDI) alongside the others:
// its outputs feed what `like` (an instrument already in the rig) feeds, so
// they mix; with none, what the input feeds (mono chains get both sides).
export const addInstrument = (graph: Graph, node: GraphNode, nOut: number, like: string | null): Graph => {
  if (graph.nodes.some((n) => n.id === node.id)) throw new GraphOpError(`node '${node.id}' already exists`)
  const source = like ?? graph.nodes.find((n) => n.type === "input")?.id
  if (!source) throw new GraphOpError("nowhere to connect the instrument")
  const from = graph.edges.filter((e) => nodeOf(e.from) === source)
  if (from.length === 0) throw new GraphOpError(`'${source}' feeds nothing: add a block after it first`)
  const used = usedOutputs(graph, source)
  // Output j takes the place of used port j; a mono instrument feeds every
  // side, extra outputs wrap around.
  const feeds: Array<GraphEdge> = []
  for (let k = 0; k < Math.max(nOut, used.length); k++) {
    const j = Math.min(k, nOut - 1), port = used[k % used.length]!
    for (const e of from) if (portOf(e.from) === port) feeds.push({ from: portRef(node.id, j), to: e.to })
  }
  const at = graph.nodes.findIndex((n) => n.id === source)
  const nodes = [...graph.nodes.slice(0, at + 1), node, ...graph.nodes.slice(at + 1)]
  return { ...graph, nodes, edges: dedupe([...graph.edges, ...feeds]) }
}

// Which mode a rig is for: its own `meta.mode`, else keys if it has the
// built-in pad or nothing listens to the input.
export const modeOf = (graph: Graph): "guitar" | "keys" => {
  const m = graph.meta?.mode
  if (m === "keys" || m === "guitar") return m
  if (graph.nodes.some((n) => n.type === "pad")) return "keys"
  const input = graph.nodes.find((n) => n.type === "input")
  return input && graph.nodes.length > 2 && !graph.edges.some((e) => nodeOf(e.from) === input.id) ? "keys" : "guitar"
}

// Blocks a MIDI keyboard plays.
export const isInstrument = (n: { readonly type: string; readonly info?: unknown }) =>
  n.type === "pad" || (n.type === "lv2" && (n.info as { instrument?: unknown } | null | undefined)?.instrument === true)

// Removes a node and bridges its inputs straight to its outputs so the signal
// keeps flowing (input i bridges to output i, extra outputs take the last).
export const removeNode = (graph: Graph, id: string): Graph => {
  const node = graph.nodes.find((n) => n.id === id)
  if (!node) throw new GraphOpError(`no node '${id}'`)
  if (node.type === "input" || node.type === "output") throw new GraphOpError(`the ${node.type} node cannot be removed`)
  const incoming = graph.edges.filter((e) => nodeOf(e.to) === id)
  const outgoing = graph.edges.filter((e) => nodeOf(e.from) === id)
  const inPorts = [...new Set(incoming.map((e) => portOf(e.to)))].sort((a, b) => a - b)
  const outPorts = [...new Set(outgoing.map((e) => portOf(e.from)))].sort((a, b) => a - b)
  const bridged: Array<GraphEdge> = []
  for (const out of outgoing) {
    if (inPorts.length === 0) break
    const port = inPorts[Math.min(outPorts.indexOf(portOf(out.from)), inPorts.length - 1)]
    for (const src of incoming.filter((e) => portOf(e.to) === port)) {
      const gain = (src.gain_db ?? 0) + (out.gain_db ?? 0)
      bridged.push(gain === 0 ? { from: src.from, to: out.to } : { from: src.from, to: out.to, gain_db: gain })
    }
  }
  return {
    ...graph,
    nodes: graph.nodes.filter((n) => n.id !== id),
    edges: dedupe([...graph.edges.filter((e) => nodeOf(e.from) !== id && nodeOf(e.to) !== id), ...bridged])
  }
}

export const moveAfter = (
  graph: Graph,
  id: string,
  after: string,
  nIn: number,
  nOut: number,
  afterOutputs: number
): Graph => {
  if (id === after) return graph
  const node = graph.nodes.find((n) => n.id === id)
  if (!node) throw new GraphOpError(`no node '${id}'`)
  return insertAfter(removeNode(graph, id), after, node, nIn, nOut, afterOutputs)
}

// Topological order (Kahn, ties in spec order). Throws on a cycle.
export interface GraphShape {
  readonly nodes: ReadonlyArray<{ readonly id: string }>
  readonly edges: ReadonlyArray<GraphEdge>
}

export const topoOrder = (graph: GraphShape): Array<string> => {
  const ids = graph.nodes.map((n) => n.id)
  const indeg = new Map(ids.map((id) => [id, 0]))
  const succ = new Map<string, Set<string>>(ids.map((id) => [id, new Set()]))
  for (const e of graph.edges) {
    const a = nodeOf(e.from), b = nodeOf(e.to)
    if (!succ.has(a) || !indeg.has(b) || succ.get(a)!.has(b)) continue
    succ.get(a)!.add(b)
    indeg.set(b, indeg.get(b)! + 1)
  }
  const order: Array<string> = []
  const ready = ids.filter((id) => indeg.get(id) === 0)
  while (ready.length > 0) {
    const id = ready.shift()!
    order.push(id)
    for (const s of succ.get(id)!) {
      indeg.set(s, indeg.get(s)! - 1)
      if (indeg.get(s) === 0) ready.push(s)
    }
    ready.sort((a, b) => ids.indexOf(a) - ids.indexOf(b))
  }
  if (order.length !== ids.length) throw new GraphOpError("graph has a cycle")
  return order
}

// Columns for the chain view: each node sits at its longest distance from a
// source, so a linear chain is one row and parallel amps stack in a column.
export const layoutColumns = (graph: GraphShape): Array<Array<string>> => {
  const order = topoOrder(graph)
  const depth = new Map<string, number>(order.map((id) => [id, 0]))
  for (const id of order)
    for (const e of graph.edges)
      if (nodeOf(e.from) === id) {
        const to = nodeOf(e.to)
        if (depth.has(to)) depth.set(to, Math.max(depth.get(to)!, depth.get(id)! + 1))
      }
  const columns: Array<Array<string>> = []
  for (const id of order) (columns[depth.get(id)!] ??= []).push(id)
  return columns.filter((c) => c !== undefined)
}

// The engine spec equivalent of a described graph (live values included), so
// the control service can restore or save the rig without asking the engine.
export const specFromState = (state: GraphState): Graph => ({
  ...(state.meta && typeof state.meta === "object" ? { meta: state.meta as Record<string, unknown> } : {}),
  nodes: state.nodes.map((n): GraphNode => ({
    id: n.id,
    type: n.type,
    ...(n.config && typeof n.config === "object" ? { config: n.config as Record<string, unknown> } : {}),
    asset: n.asset ?? null,
    params: Object.fromEntries(n.params.map((p) => [p.id, p.value ?? p.default])),
    bypass: n.bypass,
    ...(n.ui && typeof n.ui === "object" ? { ui: n.ui as Record<string, unknown> } : {})
  })),
  edges: state.edges
})

// ---------------------------------------------------------------- scenes

// Song-wide settings that scenes never store or recall: the tapped tempo must
// survive switching between scenes (the note value, `sync`, stays per scene).
export const isGlobalParam = (nodeType: string, paramId: string) => hasTempo(nodeType) && paramId === "bpm"

// Blocks with Time / Sync / Tempo that tap tempo drives: the stereo delay and the tape echo.
export const hasTempo = (nodeType: string) => nodeType === "delay" || nodeType === "tape"

export const captureScene = (state: GraphState, name: string): Scene => {
  const params: Record<string, Record<string, number>> = {}
  const bypass: Record<string, boolean> = {}
  for (const n of state.nodes) {
    const ps = n.params.filter((p) => !isGlobalParam(n.type, p.id))
    if (ps.length > 0) params[n.id] = Object.fromEntries(ps.map((p) => [p.id, p.value ?? p.default]))
    if (n.bypassable) bypass[n.id] = n.bypass
  }
  return { name, params, bypass }
}

// The engine batch that moves the live rig to a scene. Nodes or params the
// scene mentions that no longer exist are skipped, not errors.
export const sceneBatch = (state: GraphState, scene: Scene) => {
  const params: Array<{ node: string; param: string; value: number }> = []
  const bypass: Array<{ node: string; bypass: boolean }> = []
  for (const n of state.nodes) {
    const ps = scene.params[n.id]
    if (ps)
      for (const p of n.params)
        if (p.id in ps && ps[p.id] !== p.value && !isGlobalParam(n.type, p.id))
          params.push({ node: n.id, param: p.id, value: ps[p.id]! })
    const b = scene.bypass[n.id]
    if (b !== undefined && n.bypassable && b !== n.bypass) bypass.push({ node: n.id, bypass: b })
  }
  return { params, bypass }
}

// Bakes a scene's values into a graph (what gets stored as the preset base).
export const withScene = (graph: Graph, scene: Scene): Graph => ({
  ...graph,
  nodes: graph.nodes.map((n) => {
    const ps = scene.params[n.id]
    const b = scene.bypass[n.id]
    let out: GraphNode = n
    if (ps) out = { ...out, params: { ...n.params, ...ps } }
    if (b !== undefined) out = { ...out, bypass: b }
    return out
  })
})

export const defaultScenes = (state: GraphState | null): Array<Scene> =>
  ["A", "B", "C", "D"].map((name) => state ? captureScene(state, name) : { name, params: {}, bypass: {} })

// ---------------------------------------------------------------- tap tempo

// Taps at most `maxGapMs` apart form one tempo; the average interval of the
// last `keep` taps sets it. Returns the new tap list and the interval (ms) once
// there are two taps, else null.
export const tapTempo = (
  prev: ReadonlyArray<number>,
  now: number,
  maxGapMs = 2000,
  keep = 5
): { taps: Array<number>; intervalMs: number | null; bpm: number | null } => {
  const last = prev[prev.length - 1]
  const taps = last !== undefined && now > last && now - last <= maxGapMs ? [...prev, now].slice(-keep) : [now]
  if (taps.length < 2) return { taps, intervalMs: null, bpm: null }
  const intervalMs = (taps[taps.length - 1]! - taps[0]!) / (taps.length - 1)
  const bpm = Math.min(240, Math.max(40, Math.round((60000 / intervalMs) * 10) / 10))
  return { taps, intervalMs, bpm }
}

// ---------------------------------------------------------------- SFZ instruments

// A readable name for an SFZ file: "SalamanderGrandPiano-V3+20200602.sfz" ->
// "Salamander Grand Piano V3".
export const sfzName = (file: string): string => {
  const base = file.split("/").pop()!.replace(/\.sfz$/i, "").replace(/\+\d{6,}$/, "")
  return base.replace(/[-_]+/g, " ").replace(/([a-z])([A-Z])/g, "$1 $2").replace(/\s+/g, " ").trim() || base
}

// Does a file name match a pattern with * and ? (case-insensitive)?
export const globMatch = (pattern: string, name: string): boolean => {
  const re = pattern.replace(/[.+^${}()|[\]\\]/g, "\\$&").replace(/\*/g, ".*").replace(/\?/g, ".")
  return new RegExp(`^${re}$`, "i").test(name)
}

// A template node can name better alternatives, used when they are available:
// meta.prefer = { "<node id>": [ { config, params } ] }. An alternative is
// taken if `available(config)` says so (its plugin is installed, its file was
// found: `resolve` returns the config to use, or null).
export const applyPreferences = (
  graph: Graph,
  resolve: (config: Record<string, unknown>) => Record<string, unknown> | null
): Graph => {
  const prefer = graph.meta?.prefer
  if (!prefer || typeof prefer !== "object") return graph
  const { prefer: _, ...meta } = graph.meta!
  return {
    ...graph,
    meta,
    nodes: graph.nodes.map((n) => {
      const alts = (prefer as Record<string, unknown>)[n.id]
      if (!Array.isArray(alts)) return n
      for (const alt of alts) {
        const a = alt as { config?: Record<string, unknown>; params?: Record<string, number> }
        const config = a.config ? resolve(a.config) : null
        if (config) return { ...n, config, params: a.params ?? {} }
      }
      return n
    })
  }
}
