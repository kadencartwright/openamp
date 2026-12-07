// The rig: everything the control service adds on top of the engine.
//
// - keeps a mirror of the live graph (engine `describe`) for the UI
// - presets (stored graphs) and scenes (param/bypass snapshots of a preset)
// - chain editing (insert / remove / move) as whole-graph swaps
// - the asset library (NAM models, IR WAVs), validated by the engine
// - MIDI foot-controller mappings
// - session autosave, so a restart comes back to the same sound
//
// All mutations run one at a time behind a semaphore; the engine itself does
// the real-time-safe parts (off-thread prepare, click-free swap).
import { Context, Effect, Layer, Schema, Semaphore, Stream, SubscriptionRef } from "effect"
import * as fs from "node:fs/promises"
import * as path from "node:path"
import {
  addInstrument,
  applyPreferences,
  captureScene,
  globMatch,
  defaultScenes,
  hasTempo,
  tapTempo,
  GraphOpError,
  insertAfter,
  isInstrument,
  modeOf,
  moveAfter,
  removeNode,
  sceneBatch,
  sfzName,
  specFromState,
  uniqueId,
  usedOutputs
} from "../shared/graphOps.ts"
import type {
  AssetKind,
  AssetSource,
  CatalogEntry,
  Graph,
  GraphNode,
  GraphState,
  LibraryItem,
  MidiMapping,
  Mode,
  MidiTarget,
  Preset,
  PresetSummary,
  RigState,
  Rpc,
  Scene
} from "../shared/protocol.ts"
import * as P from "../shared/protocol.ts"
import { Config } from "./config.ts"
import { EngineClient, EngineError } from "./engine.ts"
import { newId, readJson, safeName, writeFileAtomic, writeJson } from "./store.ts"

export class RigError extends Schema.TaggedError<RigError>()("RigError", { message: Schema.String }) {}

const fail = (message: string) => Effect.fail(new RigError({ message }))
const fromEngine = (e: EngineError) => new RigError({ message: e.message })

// The rig of the mode you are not in, kept as you left it (unsaved edits too).
const Stashed = Schema.Struct({
  presetId: Schema.NullOr(Schema.String),
  name: Schema.String,
  dirty: Schema.Boolean,
  scene: Schema.Number,
  scenes: Schema.Array(P.Scene),
  graph: P.Graph
})
type Stashed = typeof Stashed.Type

const Session = Schema.Struct({
  presetId: Schema.NullOr(Schema.String),
  name: Schema.String,
  dirty: Schema.Boolean,
  scene: Schema.Number,
  scenes: Schema.Array(P.Scene),
  graph: Schema.NullOr(P.Graph),
  mode: Schema.optionalKey(P.Mode),
  stash: Schema.optionalKey(Schema.Struct({ guitar: Schema.optionalKey(Stashed), keys: Schema.optionalKey(Stashed) })),
  hostBuffer: Schema.optionalKey(Schema.Struct({
    guitar: Schema.optionalKey(Schema.NullOr(Schema.Number)),
    keys: Schema.optionalKey(Schema.NullOr(Schema.Number))
  }))
})
type Session = typeof Session.Type

// Host buffer per mode until you pick one in the I/O tab (null: the audio
// server's own, engine.blockSize under the module). Keys: instruments start
// many voices at once (a chord with the pedal down) and a keyboard player
// does not hear a few ms the way a guitarist monitoring through the amp does.
export const hostBufferChoices = [64, 128, 256, 512, 1024] as const
const defaultHostBuffer: Record<Mode, number | null> = { guitar: null, keys: 256 }

const LibraryIndex = Schema.Struct({ items: Schema.Array(P.LibraryItem) })
const MidiFile = Schema.Struct({ mappings: Schema.Array(P.MidiMapping) })

export interface Template {
  readonly id: string
  readonly name: string
  readonly graph: Graph
  // Optional footswitch scenes shipped with the template (`meta.scenes`).
  readonly scenes: ReadonlyArray<Scene> | null
  readonly mode: Mode
}

// Template scenes may name only what changes; every scene is completed with
// the template's own values so switching scenes is deterministic both ways.
export const templateScenes = (g: Graph): Array<Scene> | null => {
  const raw = g.meta?.scenes
  if (!Array.isArray(raw)) return null
  const decoded = Schema.decodeUnknownExit(Schema.Array(P.Scene))(raw)
  if (decoded._tag === "Failure" || decoded.value.length === 0) return null
  const scenes = decoded.value
  const touchedParams = new Map<string, Set<string>>()
  const touchedBypass = new Set<string>()
  for (const sc of scenes) {
    for (const [node, ps] of Object.entries(sc.params)) {
      const set = touchedParams.get(node) ?? new Set<string>()
      for (const k of Object.keys(ps)) set.add(k)
      touchedParams.set(node, set)
    }
    for (const node of Object.keys(sc.bypass)) touchedBypass.add(node)
  }
  const base = (node: string, param: string) => g.nodes.find((n) => n.id === node)?.params?.[param]
  return scenes.map((sc) => {
    const params: Record<string, Record<string, number>> = {}
    for (const [node, keys] of touchedParams) {
      for (const k of keys) {
        const v = sc.params[node]?.[k] ?? base(node, k)
        if (v !== undefined) (params[node] ??= {})[k] = v
      }
    }
    const bypass: Record<string, boolean> = {}
    for (const node of touchedBypass) bypass[node] = sc.bypass[node] ?? g.nodes.find((n) => n.id === node)?.bypass ?? false
    return { name: sc.name, params, bypass }
  })
}

// Expands ${VAR} and graph-relative asset paths in a template; an asset that
// cannot be resolved is dropped (the node then passes audio through) rather
// than failing the whole graph.
export const resolveTemplate = (graph: Graph, baseDir: string, env: NodeJS.ProcessEnv): Graph => ({
  ...graph,
  nodes: graph.nodes.map((n): GraphNode => {
    const a = n.asset as { path?: unknown } | null | undefined
    if (!a || typeof a !== "object" || typeof a.path !== "string") return n
    let missing = false
    const expanded = a.path.replace(/\$\{([A-Za-z_][A-Za-z0-9_]*)\}/g, (_, v: string) => {
      const value = env[v]
      if (!value) missing = true
      return value ?? ""
    })
    if (missing || !expanded) return { ...n, asset: null }
    return { ...n, asset: { ...a, path: path.isAbsolute(expanded) ? expanded : path.resolve(baseDir, expanded) } }
  })
})

export interface RigShape {
  readonly state: SubscriptionRef.SubscriptionRef<RigState>
  readonly rpc: (req: Rpc) => Effect.Effect<unknown, RigError>
  readonly importAsset: (
    kind: AssetKind,
    name: string,
    data: Uint8Array,
    source: AssetSource
  ) => Effect.Effect<LibraryItem, RigError>
  readonly setTone3000: (s: { configured: boolean; connected: boolean }) => Effect.Effect<void>
  readonly notify: (msg: string) => Effect.Effect<void>
  readonly persistNow: Effect.Effect<void>
}

export class Rig extends Context.Service<Rig, RigShape>()("openamp/Rig") {}

export const makeRig = Effect.gen(function*() {
  const cfg = yield* Config
  const engine = yield* EngineClient
  const lock = yield* Semaphore.make(1)

  const presetsDir = path.join(cfg.stateDir, "presets")
  const libraryDir = path.join(cfg.stateDir, "library")
  const sessionFile = path.join(cfg.stateDir, "session.json")
  const libraryFile = path.join(libraryDir, "index.json")
  const midiFile = path.join(cfg.stateDir, "midi.json")
  yield* Effect.promise(() => fs.mkdir(presetsDir, { recursive: true, mode: 0o700 }))
  yield* Effect.promise(() => fs.mkdir(libraryDir, { recursive: true, mode: 0o700 }))

  // ------------------------------------------------------------ mutable state
  const session: { -readonly [K in keyof Session]: Session[K] } = {
    ...(yield* readJson(sessionFile, Session, {
      presetId: null,
      name: "Untitled",
      dirty: false,
      scene: 0,
      scenes: [],
      graph: null
    }))
  }
  let graph: GraphState | null = null
  let catalog: ReadonlyArray<CatalogEntry> = []
  let presets: Array<PresetSummary> = []
  let library: Array<LibraryItem> = [...(yield* readJson(libraryFile, LibraryIndex, { items: [] })).items]
  let mappings: Array<MidiMapping> = [...(yield* readJson(midiFile, MidiFile, { mappings: [] })).mappings]
  let learning: MidiTarget | null = null
  let lastMidi: ReadonlyArray<number> | null = null
  let notice: string | null = null
  let tone3000 = { configured: false, connected: false }
  let sessionDirty = false
  let lv2Cache: ReadonlyArray<
    { uri: string; name?: string; audio_in: number; audio_out: number; instrument?: boolean; supported?: boolean }
  > | null = null
  let instruments: Array<{ uri: string; name: string; outputs: number }> = []
  let sfzFiles: Array<{ file: string; name: string }> = []
  const mode = (): Mode => session.mode ?? "guitar"
  const bufferFor = (m: Mode): number | null => {
    const set = session.hostBuffer?.[m]
    return set === undefined ? defaultHostBuffer[m] : set
  }

  const loadTemplates = Effect.promise(async (): Promise<Array<Template>> => {
    const files = (await fs.readdir(cfg.graphsDir).catch(() => [] as Array<string>)).filter((f) => f.endsWith(".json"))
    const out: Array<Template> = []
    for (const f of files.sort()) {
      try {
        const g = Schema.decodeUnknownSync(P.Graph)(JSON.parse(await fs.readFile(path.join(cfg.graphsDir, f), "utf8")))
        const name = typeof g.meta?.name === "string" ? g.meta.name : f.replace(/\.json$/, "")
        out.push({
          id: f.replace(/\.json$/, ""),
          name,
          graph: resolveTemplate(g, cfg.graphsDir, process.env),
          scenes: templateScenes(g),
          mode: modeOf(g)
        })
      } catch {
        // a broken template is skipped, not fatal
      }
    }
    out.sort((a, b) => (a.id === "default" ? -1 : b.id === "default" ? 1 : a.name.localeCompare(b.name)))
    return out
  })
  const templates = yield* loadTemplates

  const loadPresetList = Effect.promise(async () => {
    const files = (await fs.readdir(presetsDir).catch(() => [] as Array<string>)).filter((f) => f.endsWith(".json"))
    const out: Array<PresetSummary> = []
    for (const f of files) {
      try {
        const p = JSON.parse(await fs.readFile(path.join(presetsDir, f), "utf8"))
        if (typeof p.id === "string" && typeof p.name === "string") {
          const g = p.graph && Array.isArray(p.graph.nodes) && Array.isArray(p.graph.edges) ? p.graph : null
          out.push({ id: p.id, name: p.name, updated: String(p.updated ?? ""), mode: g ? modeOf(g) : "guitar" })
        }
      } catch {
        // skipped
      }
    }
    return out.sort((a, b) => a.name.localeCompare(b.name))
  })
  presets = yield* loadPresetList

  const build = (link: { connected: boolean; error: string | null }, status: unknown): RigState => ({
    engine: { connected: link.connected, error: link.error, status },
    graph,
    preset: {
      id: session.presetId,
      name: session.name,
      dirty: session.dirty,
      scene: session.scene,
      scenes: session.scenes,
      mode: mode()
    },
    presets,
    templates: templates.map(({ id, mode, name }) => ({ id, name, mode })),
    instruments,
    hostBuffer: { guitar: bufferFor("guitar"), keys: bufferFor("keys") },
    sfz: { dirs: cfg.sfzDirs, files: sfzFiles },
    catalog,
    library,
    midi: { mappings, learning, last: lastMidi },
    tone3000,
    notice
  })

  let engineStatus: unknown = null
  const state = yield* SubscriptionRef.make<RigState>(build({ connected: false, error: "connecting" }, null))
  const publish = Effect.gen(function*() {
    const link = yield* SubscriptionRef.get(engine.link)
    yield* SubscriptionRef.set(state, build(link, engineStatus))
  })
  const touch = (dirty = true) =>
    Effect.gen(function*() {
      if (dirty) session.dirty = true
      sessionDirty = true
      yield* publish
    })

  // ------------------------------------------------------------ engine helpers
  const call = (cmd: string, args?: Record<string, unknown>) => engine.call(cmd, args).pipe(Effect.mapError(fromEngine))

  // Ask the audio server for the current mode's buffer. Backends without
  // buffer control (virtual) just say so; that is not an error for the rig.
  let bufferAsked: number | undefined
  const applyBuffer = Effect.suspend(() => {
    const frames = bufferFor(mode()) ?? 0
    if (frames === bufferAsked) return Effect.void
    return call("host_buffer", { frames }).pipe(
      Effect.tap(() => Effect.sync(() => (bufferAsked = frames))),
      Effect.catch((e: RigError) => Effect.logDebug(`host buffer ${frames}: ${e.message}`))
    )
  })

  const decode = <S extends Schema.Top & { readonly DecodingServices: never }>(schema: S, value: unknown, what: string) =>
    Effect.try({
      try: () => Schema.decodeUnknownSync(schema)(value) as S["Type"],
      catch: (e) => new RigError({ message: `unexpected ${what} from engine: ${String(e)}` })
    })

  const refresh = Effect.gen(function*() {
    graph = yield* decode(P.GraphState, yield* call("describe"), "describe")
  })
  const liveSpec = Effect.flatMap(call("get_graph"), (g) => decode(P.Graph, g, "graph"))

  // Applies a graph; if it fails because of an asset (file removed, bad
  // model) retry once without the failing assets so the rig still plays.
  // The engine applies the graph even if a model/IR no longer loads (that
  // node is left empty and reported), so one missing file never silences the
  // whole rig or drops the other blocks' assets.
  const applyGraph = (g: Graph) =>
    Effect.gen(function*() {
      const r = yield* call("set_graph", { graph: g, lenient_assets: true })
      const res = r as { warnings?: Array<string>; failed_assets?: Array<string> }
      const failed = res.failed_assets ?? []
      const warnings = res.warnings ?? []
      if (failed.length > 0) notice = `Missing model/IR for: ${failed.join(", ")} — ${warnings.join("; ")}`
      else if (warnings.length > 0) notice = warnings.join("; ")
      yield* refresh
      return r
    })

  const sceneApply = (scene: Scene) =>
    Effect.gen(function*() {
      if (!graph) return
      const batch = sceneBatch(graph, scene)
      if (batch.params.length + batch.bypass.length > 0) yield* call("set_params", batch)
      yield* refresh
    })

  // SFZ instruments in the SFZ folders, 4 levels deep (an instrument's own
  // folder inside a vendor folder inside the SFZ folder...). Sample folders
  // are skipped quickly: only .sfz files are listed.
  const scanSfz = Effect.promise(async () => {
    const out: Array<{ file: string; name: string }> = []
    const walk = async (dir: string, depth: number): Promise<void> => {
      if (depth > 4 || out.length >= 2000) return
      const entries = await fs.readdir(dir, { withFileTypes: true }).catch(() => [])
      for (const e of entries) {
        if (e.name.startsWith(".")) continue
        const full = path.join(dir, e.name)
        const isDir = e.isDirectory() || (e.isSymbolicLink() && (await fs.stat(full).catch(() => null))?.isDirectory())
        if (isDir) await walk(full, depth + 1)
        else if (/\.sfz$/i.test(e.name)) out.push({ file: full, name: sfzName(full) })
      }
    }
    for (const d of cfg.sfzDirs) await walk(d, 1)
    sfzFiles = out.sort((a, b) => a.name.localeCompare(b.name) || a.file.localeCompare(b.file))
  })

  // A template's preferred alternatives (meta.prefer): an LV2 plugin that is
  // installed, with its file ("sfz:<pattern>": an SFZ instrument found in the
  // SFZ folders) if it needs one.
  const withPreferences = (g: Graph) =>
    Effect.gen(function*() {
      if (!g.meta?.prefer) return g
      yield* scanSfz
      return applyPreferences(g, (config) => {
        if (typeof config.uri === "string" && !(lv2Cache ?? []).some((p) => p.uri === config.uri && p.supported !== false))
          return null
        if (typeof config.file !== "string") return config
        if (!config.file.startsWith("sfz:")) return config
        const pattern = config.file.slice(4)
        const hit = sfzFiles.find((f) => globMatch(pattern, path.basename(f.file)))
        return hit ? { ...config, file: hit.file } : null
      })
    })

  // Installed LV2 plugins (none if the engine was built without LV2).
  const loadLv2List = Effect.gen(function*() {
    if (!catalog.some((c) => c.type === "lv2")) return
    lv2Cache = (yield* call("lv2_list").pipe(Effect.orElseSucceed(() => []))) as typeof lv2Cache
    instruments = (lv2Cache ?? [])
      .filter((p) => p.instrument === true && p.supported !== false && p.audio_out > 0)
      .map((p) => ({ uri: p.uri, name: p.name ?? p.uri, outputs: p.audio_out }))
      .sort((a, b) => a.name.localeCompare(b.name))
  })

  // ------------------------------------------------------------ engine (re)connect
  const onConnected = Effect.gen(function*() {
    catalog = yield* decode(Schema.Array(P.CatalogEntry), yield* call("catalog"), "catalog")
    yield* loadLv2List
    yield* scanSfz
    const status = (yield* call("status")) as { generation?: number }
    engineStatus = status
    const live = yield* liveSpec
    if (!status.generation || live.meta?.startup_default === true) {
      // Fresh engine (first start, or it restarted under us): restore the rig
      // we last saw, else the saved session, else the default template.
      const g = (graph ? specFromState(graph) : null) ?? session.graph ?? templates[0]?.graph
      if (g) {
        const hadSession = graph !== null || session.graph !== null
        yield* applyGraph(g)
        if (!hadSession) {
          session.name = templates[0]?.name ?? "Untitled"
          session.scenes = templates[0]?.scenes ? [...templates[0].scenes] : defaultScenes(graph)
          if (templates[0]?.scenes) yield* sceneApply(session.scenes[0]!)
        }
      }
    } else {
      // The engine kept running while we restarted: adopt its graph.
      yield* refresh
    }
    if (session.scenes.length === 0) session.scenes = defaultScenes(graph)
    bufferAsked = undefined  // a restarted engine starts with no request
    yield* applyBuffer
    yield* touch(false)
  }).pipe(
    Effect.catch((e: RigError) =>
      Effect.gen(function*() {
        notice = `Engine setup failed: ${e.message}`
        yield* Effect.logError(notice)
        yield* publish
      })
    ),
    lock.withPermits(1)
  )

  // ------------------------------------------------------------ operations
  const nodeState = (id: string) => graph?.nodes.find((n) => n.id === id)

  const patchParam = (node: string, param: string, value: number) => {
    if (!graph) return
    graph = {
      ...graph,
      nodes: graph.nodes.map((n) =>
        n.id !== node ? n : { ...n, params: n.params.map((p) => (p.id === param ? { ...p, value } : p)) }
      )
    }
  }
  const patchBypass = (node: string, bypass: boolean) => {
    if (!graph) return
    graph = { ...graph, nodes: graph.nodes.map((n) => (n.id !== node ? n : { ...n, bypass })) }
  }

  const setParam = (node: string, param: string, value: number) =>
    Effect.gen(function*() {
      const p = nodeState(node)?.params.find((x) => x.id === param)
      if (!p) return yield* fail(`no parameter ${node}.${param}`)
      const v = Math.min(p.max, Math.max(p.min, value))
      yield* call("set_param", { node, param, value: v })
      patchParam(node, param, v)
      // A plugin preset sets the plugin's other values too: read them back.
      if (param === "lv2_preset") yield* refresh
      yield* touch()
    })

  const setBypass = (node: string, bypass: boolean) =>
    Effect.gen(function*() {
      yield* call("set_bypass", { node, bypass })
      patchBypass(node, bypass && (nodeState(node)?.bypassable ?? false))
      yield* touch()
    })

  const portsOf = (type: string, config: Record<string, unknown>) =>
    Effect.gen(function*() {
      if (type === "lv2") {
        if (!lv2Cache) lv2Cache = (yield* call("lv2_list")) as typeof lv2Cache
        const p = lv2Cache!.find((x) => x.uri === config.uri)
        if (!p) return yield* fail(`unknown LV2 plugin ${String(config.uri)}`)
        return { nIn: p.audio_in, nOut: p.audio_out }
      }
      const c = catalog.find((x) => x.type === type)
      if (!c) return yield* fail(`unknown node type '${type}'`)
      if (typeof config.channels === "number") return { nIn: config.channels, nOut: config.channels }
      if (type === "ir") return { nIn: 1, nOut: config.stereo ? 2 : 1 }
      return { nIn: c.inputs ?? 1, nOut: c.outputs ?? 1 }
    })

  const insertNode = (type: string, after: string, config0: Record<string, unknown> = {}) =>
    Effect.gen(function*() {
      const spec = yield* liveSpec
      const anchor = nodeState(after)
      if (!anchor) return yield* fail(`no node '${after}'`)
      const entry = catalog.find((x) => x.type === type)
      const config: Record<string, unknown> = { ...config0 }
      const width = Math.max(1, usedOutputs(spec, after).length || anchor.outputs)
      // Channel-count nodes follow the width of the signal they are put on.
      if (entry && typeof (entry.config as Record<string, unknown> | undefined)?.channels === "number")
        config.channels = Math.min(width, 8)
      if (type === "ir" && config.stereo === undefined) config.stereo = width >= 2
      const { nIn, nOut } = yield* portsOf(type, config)
      const instrument = type === "pad" || (type === "lv2" && instruments.some((i) => i.uri === config.uri))
      const lv2Name = instrument && type === "lv2" ? instruments.find((i) => i.uri === config.uri)?.name : undefined
      const base = type !== "lv2" ? type : lv2Name ? (lv2Name.replace(/^mda\s+/i, "").split(/\s+/)[0] ?? "plugin").toLowerCase() : "plugin"
      const id = uniqueId(spec, base)
      const node: GraphNode = { id, type, config }
      // Instruments have no audio input: they join the others (or the input's
      // place), wherever "+ Add" was pressed.
      const like = graph?.nodes.find((n) => isInstrument(n))?.id ?? null
      const next = yield* Effect.try({
        try: () => instrument ? addInstrument(spec, node, nOut, like) : insertAfter(spec, after, node, nIn, nOut, anchor.outputs),
        catch: (e) => new RigError({ message: (e as Error).message })
      })
      yield* applyGraph(next)
      yield* touch()
      return { id }
    })

  const graphOp = (f: (g: Graph) => Graph) =>
    Effect.gen(function*() {
      const spec = yield* liveSpec
      const next = yield* Effect.try({
        try: () => f(spec),
        catch: (e) => new RigError({ message: e instanceof GraphOpError ? e.message : String(e) })
      })
      yield* applyGraph(next)
      yield* touch()
    })

  // Moving to a rig of the other mode: the current one is kept (as it is now,
  // unsaved edits included) and comes back when you switch back. Call before
  // applying the new graph; run the returned effect once it is applied.
  const leaveFor = (to: Mode) => {
    if (to === mode() || !graph) return Effect.void
    captureCurrent()
    const from = mode()
    const kept: Stashed = {
      presetId: session.presetId,
      name: session.name,
      dirty: session.dirty,
      scene: session.scene,
      scenes: session.scenes,
      graph: specFromState(graph)
    }
    return Effect.gen(function*() {
      const { [to]: _, ...rest } = session.stash ?? {}
      session.stash = { ...rest, [from]: kept }
      session.mode = to
      yield* applyBuffer
    })
  }

  const fromTemplate = (t: Template, name: string) =>
    Effect.gen(function*() {
      const switched = leaveFor(t.mode)
      yield* applyGraph(yield* withPreferences(t.graph))
      yield* switched
      session.presetId = null
      session.name = name.trim() || t.name
      session.scene = 0
      session.scenes = t.scenes ? [...t.scenes] : defaultScenes(graph)
      if (t.scenes) yield* sceneApply(session.scenes[0]!)
      yield* touch()
    })

  // The toggle in the top bar. Back to a mode you were in: its rig as you left
  // it. Else its newest preset; else its template (the keys one is saved as a
  // preset, so it is in the list from then on).
  const setMode = (to: Mode) =>
    Effect.gen(function*() {
      if (to === mode()) return
      const kept = session.stash?.[to]
      if (kept) {
        const switched = leaveFor(to)
        yield* applyGraph(kept.graph)
        yield* switched
        session.presetId = kept.presetId
        session.name = kept.name
        session.scene = kept.scene
        session.scenes = [...kept.scenes]
        session.dirty = kept.dirty
        return yield* touch(false)
      }
      const newest = presets.filter((p) => p.mode === to).sort((a, b) => b.updated.localeCompare(a.updated))[0]
      if (newest) return yield* loadPreset(newest.id)
      const t = templates.find((x) => x.mode === to)
      if (!t) return yield* fail(`no ${to} template installed`)
      yield* fromTemplate(t, t.name)
      if (to === "keys") yield* savePreset(t.name, true)
    })

  const loadPreset = (id: string) =>
    Effect.gen(function*() {
      if (!/^[A-Za-z0-9_-]+$/.test(id)) return yield* fail("bad preset id")
      const p = yield* readJson(path.join(presetsDir, `${id}.json`), P.Preset, null as unknown as Preset)
      if (!p) return yield* fail(`no preset '${id}'`)
      const switched = leaveFor(modeOf(p.graph))
      yield* applyGraph(p.graph)
      yield* switched
      session.presetId = p.id
      session.name = p.name
      session.scenes = p.scenes.length > 0 ? [...p.scenes] : defaultScenes(graph)
      session.scene = Math.min(Math.max(0, p.scene), session.scenes.length - 1)
      yield* sceneApply(session.scenes[session.scene]!)
      session.dirty = false
      yield* touch(false)
    })

  const captureCurrent = () => {
    if (!graph) return
    const scenes = [...session.scenes]
    const name = scenes[session.scene]?.name ?? String.fromCharCode(65 + session.scene)
    scenes[session.scene] = captureScene(graph, name)
    session.scenes = scenes
  }

  const savePreset = (name: string | undefined, asNew: boolean) =>
    Effect.gen(function*() {
      const spec = yield* liveSpec
      captureCurrent()
      const id = asNew || !session.presetId ? newId() : session.presetId
      const preset: Preset = {
        id,
        name: (name ?? session.name).trim() || "Untitled",
        graph: { ...spec, meta: { ...spec.meta, name: name ?? session.name, mode: mode() } },
        scenes: session.scenes,
        scene: session.scene,
        updated: new Date().toISOString()
      }
      yield* writeJson(path.join(presetsDir, `${id}.json`), preset)
      session.presetId = id
      session.name = preset.name
      session.dirty = false
      presets = yield* loadPresetList
      yield* touch(false)
      return { id }
    })

  const selectScene = (index: number) =>
    Effect.gen(function*() {
      if (!Number.isInteger(index) || index < 0 || index > 7) return yield* fail("scene index must be 0..7")
      captureCurrent() // a scene remembers its tweaks while you switch away
      const scenes = [...session.scenes]
      while (scenes.length <= index) scenes.push(graph ? captureScene(graph, String.fromCharCode(65 + scenes.length)) : { name: String.fromCharCode(65 + scenes.length), params: {}, bypass: {} })
      session.scenes = scenes
      session.scene = index
      yield* sceneApply(scenes[index]!)
      yield* touch()
    })

  const storeScene = (index: number, name: string | undefined) =>
    Effect.gen(function*() {
      if (!graph) return yield* fail("no graph")
      if (!Number.isInteger(index) || index < 0 || index > 7) return yield* fail("scene index must be 0..7")
      const scenes = [...session.scenes]
      scenes[index] = captureScene(graph, name ?? scenes[index]?.name ?? String.fromCharCode(65 + index))
      session.scenes = scenes.map((s, i) => s ?? { name: String.fromCharCode(65 + i), params: {}, bypass: {} })
      yield* touch()
    })

  // ------------------------------------------------------------ library
  const persistLibrary = Effect.suspend(() => writeJson(libraryFile, { items: library }))

  const importAsset = (kind: AssetKind, name: string, data: Uint8Array, source: AssetSource) =>
    Effect.gen(function*() {
      if (data.byteLength === 0) return yield* fail("empty file")
      if (data.byteLength > cfg.maxUploadBytes) return yield* fail("file too large")
      const ext = kind === "nam" ? ".nam" : (path.extname(name).toLowerCase() || ".wav")
      if (kind === "ir" && ![".wav", ".flac", ".aiff", ".aif"].includes(ext))
        return yield* fail("IRs must be WAV/FLAC/AIFF files")
      const id = newId()
      const base = safeName(path.basename(name, path.extname(name)))
      const file = path.join(libraryDir, kind, `${id}-${base}${ext}`)
      yield* writeFileAtomic(file, data, 0o600)
      const info = yield* call("inspect", { kind, path: file }).pipe(
        Effect.tapError(() => Effect.promise(() => fs.rm(file, { force: true })))
      )
      const item: LibraryItem = {
        id,
        kind,
        name: base.replace(/_/g, " "),
        file,
        size: data.byteLength,
        added: new Date().toISOString(),
        source,
        info
      }
      library = [...library, item]
      yield* persistLibrary
      yield* touch(false)
      return item
    })

  // What load_asset gets for `itemId` in `node`; fails (changing nothing) if the
  // block or item is missing or of the wrong kind.
  const assetFor = (node: string, itemId: string | null) =>
    Effect.gen(function*() {
      const n = nodeState(node)
      if (!n) return yield* fail(`no node '${node}'`)
      if (itemId === null) return null
      const item = library.find((x) => x.id === itemId)
      if (!item) return yield* fail("no such library item")
      if ((item.kind === "nam") !== (n.type === "nam") || (item.kind === "ir") !== (n.type === "ir"))
        return yield* fail(`a ${item.kind.toUpperCase()} cannot be loaded into a ${n.type} block`)
      return { path: item.file }
    })

  const assignAsset = (node: string, itemId: string | null) =>
    Effect.gen(function*() {
      const asset = yield* assetFor(node, itemId)
      yield* call("load_asset", { node, asset })
      yield* refresh
      yield* touch()
    })

  // Several loads and on/off switches as one step (the capture picker: an amp
  // capture plus its cab IR, or switching the cab off for an amp+cab capture).
  // Everything is checked before anything changes; if the engine rejects a
  // load part-way, the blocks already changed get their previous file back.
  // A switch made here is a rig decision, not a per-scene one, so it is written
  // into every scene too (otherwise the next scene change would undo it).
  const assignAssets = (
    assets: ReadonlyArray<{ readonly node: string; readonly item: string | null }>,
    bypass: ReadonlyArray<{ readonly node: string; readonly bypass: boolean }>
  ) =>
    Effect.gen(function*() {
      const plan: Array<{ node: string; asset: unknown; before: unknown }> = []
      for (const a of assets) {
        const asset = yield* assetFor(a.node, a.item)
        const prev = (nodeState(a.node)?.asset as { path?: string } | null | undefined)?.path
        plan.push({ node: a.node, asset, before: prev ? { path: prev } : null })
      }
      for (const b of bypass) if (!nodeState(b.node)) return yield* fail(`no node '${b.node}'`)
      const done: typeof plan = []
      for (const step of plan) {
        yield* call("load_asset", { node: step.node, asset: step.asset }).pipe(
          Effect.catch((e: RigError) =>
            Effect.gen(function*() {
              for (const d of done.reverse()) yield* Effect.ignore(call("load_asset", { node: d.node, asset: d.before }))
              yield* refresh
              yield* publish
              return yield* Effect.fail(e)
            })
          )
        )
        done.push(step)
      }
      if (plan.length > 0) yield* refresh
      for (const b of bypass) {
        yield* call("set_bypass", { node: b.node, bypass: b.bypass })
        const on = b.bypass && (nodeState(b.node)?.bypassable ?? false)
        patchBypass(b.node, on)
        session.scenes = session.scenes.map((sc) =>
          b.node in sc.bypass ? { ...sc, bypass: { ...sc.bypass, [b.node]: on } } : sc
        )
      }
      return yield* touch()
    })

  const deleteLibraryItem = (id: string) =>
    Effect.gen(function*() {
      const item = library.find((x) => x.id === id)
      if (!item) return yield* fail("no such library item")
      const inUse = graph?.nodes.some((n) => (n.asset as { path?: string } | null)?.path === item.file)
      if (inUse) return yield* fail("that file is loaded in the current rig; unload it first")
      library = library.filter((x) => x.id !== id)
      yield* persistLibrary
      if (item.file.startsWith(libraryDir + path.sep)) yield* Effect.promise(() => fs.rm(item.file, { force: true }))
      yield* touch(false)
    })

  const importPath = (kind: AssetKind, file: string) =>
    Effect.gen(function*() {
      if (!path.isAbsolute(file)) return yield* fail("path must be absolute")
      const st = yield* Effect.promise(() => fs.stat(file).catch(() => null))
      if (!st?.isFile()) return yield* fail("not a file")
      const data = yield* Effect.promise(() => fs.readFile(file))
      return yield* importAsset(kind, path.basename(file), data, { kind: "local", path: file })
    })

  // ------------------------------------------------------------ tap tempo
  // Taps less than 2 s apart form one tempo (average of the last 5). A synced
  // delay follows the tempo; a free one gets the tapped interval as its time.
  const taps = new Map<string, Array<number>>()
  const tap = (node: string, now: number = Date.now()) =>
    Effect.gen(function*() {
      const n = nodeState(node)
      if (!n || !hasTempo(n.type)) return yield* fail("tap tempo needs a delay or tape echo block")
      const r = tapTempo(taps.get(node) ?? [], now)
      taps.set(node, r.taps)
      if (r.intervalMs === null || r.bpm === null) return { bpm: null }
      const { bpm, intervalMs: interval } = r
      yield* setParam(node, "bpm", bpm)
      const sync = n.params.find((p) => p.id === "sync")?.value ?? 0
      if (sync === 0) yield* setParam(node, "time_ms", Math.min(2000, Math.max(1, interval)))
      return { bpm }
    })

  // ------------------------------------------------------------ MIDI
  const persistMidi = Effect.suspend(() => writeJson(midiFile, { mappings }))

  const handleMidi = (bytes: ReadonlyArray<number>) =>
    Effect.gen(function*() {
      const [status = 0, d1 = 0, d2 = 0] = bytes
      const type = status & 0xf0
      const channel = (status & 0x0f) + 1
      const message = type === 0xb0 ? "cc" : type === 0xc0 ? "pc" : type === 0x90 && d2 > 0 ? "note" : null
      if (!message) return
      lastMidi = [...bytes]
      if (learning) {
        mappings = [
          ...mappings.filter((m) => !(m.message === message && m.number === d1 && (m.channel === channel || m.channel === 0))),
          { id: newId(), message, channel, number: d1, target: learning }
        ]
        learning = null
        yield* persistMidi
        yield* publish
        return
      }
      for (const m of mappings) {
        if (m.message !== message || m.number !== d1 || (m.channel !== 0 && m.channel !== channel)) continue
        const t = m.target
        const on = message === "cc" ? d2 >= 64 : null // footswitch CC: >=64 = pressed/on
        yield* Effect.gen(function*() {
          switch (t.kind) {
            case "param":
              if (message === "cc") yield* setParam(t.node, t.param, t.min + (d2 / 127) * (t.max - t.min))
              break
            case "bypass": {
              const n = nodeState(t.node)
              if (n) yield* setBypass(t.node, on === null ? !n.bypass : !on)
              break
            }
            case "scene":
              if (on !== false) yield* selectScene(t.index)
              break
            case "preset":
              if (on !== false) yield* loadPreset(t.id)
              break
            case "tap":
              if (on !== false) yield* tap(t.node)
              break
            case "mute": {
              const muted = (engineStatus as { muted?: boolean } | null)?.muted ?? false
              const next = on === null ? !muted : on
              yield* call("mute", { on: next })
              engineStatus = { ...(engineStatus as object), muted: next }
              break
            }
          }
        }).pipe(Effect.catch((e: RigError) => Effect.logWarning(`MIDI action failed: ${e.message}`)))
      }
      yield* publish
    })

  // ------------------------------------------------------------ dispatch
  const rpc = (req: Rpc): Effect.Effect<unknown, RigError> =>
    Effect.gen(function*() {
      switch (req._tag) {
        case "SetParam":
          return yield* setParam(req.node, req.param, req.value)
        case "SetBypass":
          return yield* setBypass(req.node, req.bypass)
        case "Tap":
          return yield* tap(req.node)
        case "Mute": {
          const r = yield* call("mute", { on: req.on })
          engineStatus = { ...(engineStatus as object), muted: req.on }
          yield* publish
          return r
        }
        case "Tuner": {
          // Listen to the input the rig actually uses (the first wired input port).
          const inNode = graph?.nodes.find((n) => n.type === "input")
          const edge = inNode ? graph?.edges.find((e) => P.splitPort(e.from)[0] === inNode.id) : undefined
          const channel = edge ? P.splitPort(edge.from)[1] : 0
          return yield* call("tuner", { on: req.on, channel, mute: true })
        }
        case "InsertNode":
          return yield* insertNode(req.type, req.after, req.config)
        case "RemoveNode":
          return yield* graphOp((g) => removeNode(g, req.node))
        case "MoveNode": {
          const n = nodeState(req.node), a = nodeState(req.after)
          if (!n || !a) return yield* fail("no such node")
          return yield* graphOp((g) => {
            // Channel-count blocks re-fit to the width of their new position.
            const cfg0 = g.nodes.find((x) => x.id === req.node)?.config
            if (typeof cfg0?.channels !== "number") return moveAfter(g, req.node, req.after, n.inputs, n.outputs, a.outputs)
            const width = Math.min(8, Math.max(1, usedOutputs(g, req.after).length || a.outputs))
            const g2 = { ...g, nodes: g.nodes.map((x) => (x.id === req.node ? { ...x, config: { ...cfg0, channels: width } } : x)) }
            return moveAfter(g2, req.node, req.after, width, width, a.outputs)
          })
        }
        case "SetGraph":
          yield* applyGraph(req.graph)
          return yield* touch()
        case "AssignAsset":
          return yield* assignAsset(req.node, req.item)
        case "AssignAssets":
          return yield* assignAssets(req.assets, req.bypass)
        case "SetFavourite": {
          if (!library.some((x) => x.id === req.id)) return yield* fail("no such library item")
          library = library.map((x) => (x.id === req.id ? { ...x, favourite: req.on } : x))
          yield* persistLibrary
          return yield* touch(false)
        }
        case "LoadPreset":
          return yield* loadPreset(req.id)
        case "NewPreset": {
          const t = templates.find((x) => x.id === req.template)
          if (!t) return yield* fail(`no template '${req.template}'`)
          return yield* fromTemplate(t, req.name)
        }
        case "SetMode":
          return yield* setMode(req.mode)
        case "ScanSfz":
          yield* scanSfz
          return yield* publish
        case "SetHostBuffer": {
          if (req.frames !== null && !(hostBufferChoices as ReadonlyArray<number>).includes(req.frames))
            return yield* fail(`buffer must be one of ${hostBufferChoices.join(", ")}`)
          session.hostBuffer = { ...session.hostBuffer, [mode()]: req.frames }
          yield* applyBuffer
          return yield* touch(false)
        }
        case "ResetDsp":
          yield* call("reset_dsp")
          return
        case "SetNodeFile": {
          // Only files the scan found: the UI can't make the engine open anything else.
          yield* scanSfz
          if (!sfzFiles.some((f) => f.file === req.file)) return yield* fail("not an SFZ instrument in the SFZ folders")
          if (!nodeState(req.node)) return yield* fail(`no node '${req.node}'`)
          return yield* graphOp((g) => ({
            ...g,
            nodes: g.nodes.map((n) => (n.id === req.node ? { ...n, config: { ...n.config, file: req.file } } : n))
          }))
        }
        case "SavePreset":
          return yield* savePreset(req.name, req.asNew)
        case "DeletePreset": {
          if (!/^[A-Za-z0-9_-]+$/.test(req.id)) return yield* fail("bad preset id")
          yield* Effect.promise(() => fs.rm(path.join(presetsDir, `${req.id}.json`), { force: true }))
          presets = yield* loadPresetList
          if (session.presetId === req.id) {
            session.presetId = null
            session.dirty = true
          }
          return yield* touch(false)
        }
        case "SelectScene":
          return yield* selectScene(req.index)
        case "StoreScene":
          return yield* storeScene(req.index, req.name)
        case "DeleteLibraryItem":
          return yield* deleteLibraryItem(req.id)
        case "ImportPath":
          return yield* importPath(req.kind, req.path)
        case "MidiLearn":
          learning = req.target
          return yield* publish
        case "MidiAdd":
          mappings = [...mappings.filter((m) => m.id !== req.mapping.id), req.mapping]
          yield* persistMidi
          return yield* publish
        case "MidiRemove":
          mappings = mappings.filter((m) => m.id !== req.id)
          yield* persistMidi
          return yield* publish
        case "ListPorts":
          return yield* call("ports")
        case "Connect":
          return yield* call("connect", { from: req.from, to: req.to, disconnect: req.disconnect })
        case "Rebuild": {
          if (![32, 64, 128, 256].includes(req.blockSize)) return yield* fail("block size must be 32, 64, 128 or 256")
          const r = yield* call("rebuild", { block_size: req.blockSize })
          engineStatus = yield* call("status")
          yield* refresh
          yield* publish
          return r
        }
        case "DismissNotice":
          notice = null
          return yield* publish
        case "Tone3000Login":
        case "Tone3000Logout":
        case "Tone3000Import":
          return yield* fail("handled by the TONE3000 service")
      }
    }).pipe(lock.withPermits(1))

  // ------------------------------------------------------------ background work
  // Link state replays its current value, so a connection made before this
  // subscription started is not missed.
  let wasConnected = false
  yield* SubscriptionRef.changes(engine.link).pipe(
    Stream.runForEach((link) => {
      const rising = link.connected && !wasConnected
      wasConnected = link.connected
      return rising ? onConnected : publish
    }),
    Effect.forkScoped
  )
  yield* engine.events.pipe(
    Stream.runForEach((ev) => {
      switch (ev.event) {
        case "midi": {
          const d = (ev.data as { data?: unknown })?.data ?? ev.data
          return Array.isArray(d) ? lock.withPermits(1)(handleMidi(d as Array<number>)) : Effect.void
        }
        case "graph":
          // A rebuild the engine did on its own (host block size changed).
          return (ev.data as { rebuilt?: boolean })?.rebuilt
            ? lock.withPermits(1)(
              Effect.gen(function*() {
                engineStatus = yield* call("status")
                yield* refresh
                yield* publish
              }).pipe(Effect.ignore)
            )
            : Effect.void
        case "telemetry": {
          const t = ev.data as { muted?: boolean; block_size?: number }
          const s = engineStatus as { muted?: boolean; block_size?: number } | null
          if (s && (t.muted !== s.muted || t.block_size !== s.block_size)) {
            engineStatus = { ...s, muted: t.muted, block_size: t.block_size }
            return publish
          }
          return Effect.void
        }
        default:
          return Effect.void
      }
    }),
    Effect.forkScoped
  )

  // Session autosave: the live graph + scenes, every 2 s when something changed.
  const persistSession = Effect.gen(function*() {
    if (!sessionDirty || !graph) return
    sessionDirty = false
    captureCurrent()
    session.graph = specFromState(graph)
    yield* writeJson(sessionFile, session satisfies Session)
  }).pipe(lock.withPermits(1), Effect.catchCause(() => Effect.void))

  yield* persistSession.pipe(Effect.andThen(Effect.sleep("2 seconds")), Effect.forever, Effect.forkScoped)
  yield* Effect.addFinalizer(() => persistSession)

  return Rig.of({
    state,
    rpc,
    importAsset: (kind, name, data, source) => lock.withPermits(1)(importAsset(kind, name, data, source)),
    setTone3000: (s) =>
      Effect.gen(function*() {
        tone3000 = s
        yield* publish
      }),
    notify: (msg) =>
      Effect.gen(function*() {
        notice = msg
        yield* publish
      }),
    persistNow: Effect.gen(function*() {
      sessionDirty = true
      yield* persistSession
    })
  })
})

export const RigLive = Layer.effect(Rig, makeRig)
