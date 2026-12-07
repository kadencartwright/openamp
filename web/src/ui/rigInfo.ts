// Pure helpers behind the pedalboard, capture picker and stage views: what a
// pedal tile shows, which scenes change what, how captures group and filter.
// Kept free of the view code so they are easy to test.
import { captureScene, hasTempo, isInstrument, sfzName } from "../shared/graphOps.ts"
import type { CatalogEntry, GraphState, LibraryItem, NodeState, ParamDesc, RigState, Scene, Telemetry } from "../shared/protocol.ts"
import { splitPort } from "../shared/protocol.ts"
import { assetLabel, formatValue, typeLabel } from "./format.ts"

// ---------------------------------------------------------------- colours

// Scene colours by slot (CLN blue, OD1 yellow, LD red, PAD violet, then more).
export const SCENE_COLORS = ["#5aa9e6", "#e0b43b", "#ff6b4a", "#a78bfa", "#3fa7a0", "#e0823b", "#9cc3ff", "#d97ab0"]
export const sceneColor = (i: number) => SCENE_COLORS[i % SCENE_COLORS.length]!

// Block colours by type (the pedal body and its LED).
const TYPE_COLORS: Record<string, string> = {
  nam: "#e0823b",
  ir: "#6b7fd6",
  drive: "#e0b43b",
  comp: "#d9677f",
  octave: "#9b7bea",
  chorus: "#5aa9e6",
  delay: "#3fa7a0",
  tape: "#c98a5a",
  reverb: "#3fa7a0",
  ambient: "#3fa7a0",
  lv2: "#b05fc2",
  pad: "#7c8cf0"
}
const INSTRUMENT_COLOR = "#4fb3d9"
export const typeColor = (type: string) => TYPE_COLORS[type] ?? "#8b93a1"
// A block's colour: hosted instruments (pianos, organ) get their own.
export const nodeColor = (n: NodeState) => (n.type === "lv2" && isInstrument(n) ? INSTRUMENT_COLOR : typeColor(n.type))

// The presets of the mode the rig is in (the list, arrows and stepping).
export const modePresets = (rig: RigState) => rig.presets.filter((p) => p.mode === rig.preset.mode)

// ---------------------------------------------------------------- names

const SHORT: Record<string, string> = {
  gate: "Gate",
  gain: "Gain",
  drive: "Drive",
  comp: "Comp",
  octave: "Octave",
  nam: "Amp",
  ir: "Cab IR",
  eq: "EQ",
  pan: "Pan",
  chorus: "Chorus",
  delay: "Delay",
  tape: "Tape",
  reverb: "Hall reverb",
  ambient: "Ambient",
  pad: "Pad",
  input: "IN",
  output: "OUT"
}

// The name on a pedal: the graph's `ui.label` if it has one, else a short type name.
export const blockName = (n: NodeState, catalog: ReadonlyArray<CatalogEntry>): string => {
  const label = (n.ui as { label?: unknown } | undefined)?.label
  if (typeof label === "string" && label.trim()) return label.trim()
  const plugin = (n.info as { name?: unknown } | null | undefined)?.name
  if (n.type === "lv2" && typeof plugin === "string" && plugin) return plugin.replace(/^mda\s+/i, "")
  return SHORT[n.type] ?? typeLabel(n.type, catalog)
}

// ---------------------------------------------------------------- values

const param = (n: NodeState, id: string) => n.params.find((p) => p.id === id)
export const paramValue = (p: ParamDesc) => p.value ?? p.default

// The two values a pedal tile shows, with short labels.
const TILE_PARAMS: Record<string, ReadonlyArray<[string, string]>> = {
  gate: [["threshold_db", "Thresh"], ["release_ms", "Release"]],
  gain: [["gain_db", "Gain"]],
  drive: [["drive", "Drive"], ["tone", "Tone"]],
  comp: [["input_db", "Input"], ["attack_ms", "Attack"]],
  octave: [["sub1", "−1 oct"], ["up1", "+1 oct"]],
  nam: [["input_db", "Input"], ["output_db", "Output"]],
  ir: [["mix", "Mix"], ["level_db", "Level"]],
  eq: [["hpf_hz", "Low cut"], ["lpf_hz", "High cut"]],
  pan: [["pan", "Pan"], ["level_db", "Level"]],
  chorus: [["rate_hz", "Rate"], ["mix", "Mix"]],
  delay: [["feedback", "Fdbk"], ["mix", "Mix"]],
  reverb: [["decay_s", "Decay"], ["mix", "Mix"]],
  ambient: [["decay_s", "Decay"], ["mix", "Mix"]],
  pad: [["attack_s", "Swell"], ["level_db", "Level"]]
}

// Compact value text for a tile ("9.0 kHz" -> "9k", "120 ms" stays).
export const compactValue = (p: ParamDesc, v: number): string => {
  if (p.unit === "Hz" && v >= 1000) return `${(v / 1000).toFixed(v >= 10000 ? 0 : 1).replace(/\.0$/, "")}k`
  if (p.unit === "s") return `${v.toFixed(v < 10 ? 1 : 0)} s`
  if (p.unit === "dB") return `${v > 0 ? "+" : ""}${v.toFixed(0)}`
  return formatValue(p, v)
}

export const tileValues = (n: NodeState): Array<[string, string]> => {
  if (hasTempo(n.type)) {
    const ms = echoMs(n)
    const mix = param(n, "mix")
    return [["Echo", `${Math.round(ms)} ms`], ...(mix ? [["Mix", compactValue(mix, paramValue(mix))] as [string, string]] : [])]
  }
  const wanted = TILE_PARAMS[n.type] ?? (isInstrument(n) ? [["level_db", "Level"], ["transpose", "Trans"]] as const : undefined)
  const ps = wanted
    ? wanted.flatMap(([id, label]) => {
      const p = param(n, id)
      return p ? [[label, p] as const] : []
    })
    : n.params.filter((p) => p.kind === "continuous").slice(0, 2).map((p) => [p.name, p] as const)
  return ps.map(([label, p]) => [label, compactValue(p, paramValue(p))])
}

// The second line of a tile ("transparent", "♪. sync", the capture name...).
// A block that loads a file (sfizz: an SFZ instrument): what it says, what is loaded.
export const blockFile = (n: NodeState) => {
  const info = (n.info ?? {}) as { file_label?: unknown; file?: unknown; file_found?: unknown }
  if (typeof info.file_label !== "string") return null
  const file = typeof info.file === "string" ? info.file : null
  return { label: info.file_label, file, name: file ? sfzName(file) : null, missing: file !== null && info.file_found === false }
}

export const tileSubtitle = (n: NodeState, rig: RigState): string => {
  const f = blockFile(n)
  if (f) return f.missing ? "file missing" : f.name ?? `no ${f.label}`
  if (isInstrument(n)) {
    // Its preset (LV2), else what part of the keyboard plays it.
    const pr = param(n, "lv2_preset")
    if (pr && paramValue(pr) >= 0.5) {
      // "Concert Piano" on the Piano block reads "Concert".
      const label = formatValue(pr, paramValue(pr))
      const name = blockName(n, rig.catalog).toLowerCase()
      return label.split(/\s+/).filter((w) => w.toLowerCase() !== name).join(" ") || label
    }
    const lo = param(n, "key_low"), hi = param(n, "key_high")
    const zone = lo && hi && (paramValue(lo) > 0 || paramValue(hi) < 127)
      ? `${formatValue(lo, paramValue(lo))}–${formatValue(hi, paramValue(hi))}`
      : null
    return zone ?? (n.type === "pad" ? "pad synth" : "instrument")
  }
  if (n.type === "drive") {
    const v = param(n, "voicing")
    return v ? formatValue(v, paramValue(v)) : n.id
  }
  if (n.type === "comp") {
    const r = param(n, "ratio")
    const v = r ? formatValue(r, paramValue(r)) : null
    return v === "all" ? "all buttons" : v ?? n.id
  }
  if (n.type === "octave") {
    // The voices that are up: "−1 · dry · +1".
    const on = (id: string) => {
      const p = param(n, id)
      return p !== undefined && paramValue(p) > 0.02
    }
    const voices = [["sub2", "−2"], ["sub1", "−1"], ["dry", "dry"], ["up1", "+1"], ["up2", "+2"]]
      .filter(([id]) => on(id!)).map(([, label]) => label)
    return voices.length ? voices.join(" · ") : "silent"
  }
  if (n.type === "delay") {
    const s = param(n, "sync")
    const sync = s ? Math.round(paramValue(s)) : 0
    return sync > 0 ? s?.choices?.[sync] ?? "sync" : "free time"
  }
  if (n.type === "tape") {
    // The note value when synced (as on the delay), else the heads playing.
    const s = param(n, "sync")
    const sync = s ? Math.round(paramValue(s)) : 0
    if (sync > 0) return s?.choices?.[sync] ?? "sync"
    const heads = param(n, "heads")
    return TAPE_HEADS_SHORT[heads ? Math.round(paramValue(heads)) : 0] ?? "1 head"
  }
  if (n.type === "nam" || n.type === "ir") return assetLabel(n, rig.library) ?? "no file"
  return n.id
}

const SYNC_FACTORS = [0, 1, 0.75, 0.5, 2 / 3, 2]
const TAPE_HEADS_SHORT = ["1 head", "short+long", "mid+long", "3 heads"]

// The delay's echo time in ms, following tempo sync the way the engine does.
export const echoMs = (n: NodeState): number => {
  const sync = Math.round(param(n, "sync")?.value ?? 0)
  const bpm = param(n, "bpm")?.value ?? 120
  const lo = n.type === "tape" ? 40 : 1
  if (sync <= 0 || sync >= SYNC_FACTORS.length) return param(n, "time_ms")?.value ?? 0
  return Math.max(lo, Math.min(2000, (60000 / bpm) * SYNC_FACTORS[sync]!))
}

// The tape echo's playback heads per Heads setting, in thirds of Time.
const TAPE_HEADS: ReadonlyArray<ReadonlyArray<number>> = [[3], [1, 3], [2, 3], [1, 2, 3]]

// Echoes after a single hit, as [ms, level relative to the dry hit], for the
// echo graph. The tape echo's heads all feed the repeats (as the engine
// does: the heads' average goes back to the tape); the tape's losses are left out.
export const echoTaps = (n: NodeState, span: number, max = 24): Array<[number, number]> => {
  const ms = echoMs(n)
  const fb = param(n, "feedback")?.value ?? 0.3
  const mix = param(n, "mix")?.value ?? 0.3
  const out: Array<[number, number]> = []
  if (ms <= 0) return out
  if (n.type !== "tape") {
    for (let k = 1, a = mix; k <= max && a > 0.01 && k * ms <= span; k++, a *= fb) out.push([k * ms, a])
    return out
  }
  const heads = TAPE_HEADS[Math.round(param(n, "heads")?.value ?? 0)] ?? TAPE_HEADS[0]!
  const unit = ms / 3, steps = Math.floor(span / unit)
  const tape: Array<number> = [1]
  for (let k = 1; k <= steps; k++) {
    const h = heads.reduce((s, p) => s + (tape[k - p] ?? 0), 0) / heads.length
    tape.push(fb * h)
    const a = h * Math.sqrt(heads.length) * mix
    if (a > 0.01) out.push([k * unit, a])
    if (out.length >= max) break
  }
  return out
}

// ---------------------------------------------------------------- signal path

// A block's output is stereo when two or more of its output ports are wired.
export const stereoOut = (g: GraphState, id: string): boolean =>
  new Set(g.edges.map((e) => splitPort(e.from)).filter(([n]) => n === id).map(([, p]) => p)).size >= 2

// ---------------------------------------------------------------- scenes

// The preset's scenes with the active one read from the live rig: the stored
// copy of the active scene is only refreshed when you switch away or save.
export const liveScenes = (rig: RigState): Array<Scene> => {
  const scenes = [...rig.preset.scenes]
  const cur = rig.preset.scene
  if (rig.graph && cur >= 0 && cur < scenes.length) scenes[cur] = captureScene(rig.graph, scenes[cur]!.name)
  return scenes
}

// The params of a block whose value differs between scenes ("set per scene").
export const sceneVarying = (scenes: ReadonlyArray<Scene>, node: string): Set<string> => {
  const out = new Set<string>()
  const maps = scenes.map((s) => s.params[node]).filter((m): m is Record<string, number> => m !== undefined)
  if (maps.length < 2) return out
  for (const k of new Set(maps.flatMap((m) => Object.keys(m)))) {
    const vals = maps.map((m) => m[k])
    if (vals.some((v) => v === undefined || Math.abs(v - vals[0]!) > 1e-6)) out.add(k)
  }
  return out
}

// What is on in a scene, one short line per block that makes sound.
export const sceneSummary = (scene: Scene, g: GraphState, rig: RigState): Array<string> => {
  const lines: Array<string> = []
  for (const n of g.nodes) {
    if (n.type === "input" || n.type === "output" || n.type === "gate" || n.type === "eq" || n.type === "gain") continue
    if (n.type === "pan") continue
    const bypass = scene.bypass[n.id] ?? n.bypass
    if (bypass) continue
    const v = (id: string) => scene.params[n.id]?.[id] ?? param(n, id)?.value
    const name = blockName(n, rig.catalog)
    switch (n.type) {
      case "nam": {
        const a = assetLabel(n, rig.library)
        lines.push(a ? `${name} · ${a}` : name)
        break
      }
      case "ir":
        lines.push(`Cab · ${assetLabel(n, rig.library) ?? "IR"}`)
        break
      case "drive": {
        const voicing = param(n, "voicing")
        const vi = Math.round(v("voicing") ?? 0)
        lines.push(voicing?.choices?.[vi] ? `${name} · ${voicing.choices[vi]}` : name)
        break
      }
      case "delay":
      case "tape": {
        const mix = v("mix"), fb = v("feedback")
        lines.push(`${name}${mix !== undefined ? ` ${Math.round(mix * 100)}%` : ""}${fb !== undefined ? ` · fb ${Math.round(fb * 100)}%` : ""}`)
        break
      }
      case "reverb":
      case "ambient": {
        const d = v("decay_s")
        lines.push(`${name}${d !== undefined ? ` ${d.toFixed(d < 10 ? 1 : 0).replace(/\.0$/, "")} s` : ""}`)
        break
      }
      case "pad": {
        const lvl = v("level_db")
        lines.push(lvl !== undefined && Math.round(lvl) !== 0 ? `${name} ${lvl > 0 ? "+" : "−"}${Math.abs(Math.round(lvl))} dB` : name)
        break
      }
      default:
        lines.push(name)
    }
  }
  return lines
}

// Blocks that get a big footswitch on the stage screen.
const STAGE_TYPES = new Set(["comp", "octave", "drive", "chorus", "delay", "tape", "reverb", "ambient", "lv2", "pad", "nam"])
export const stageSwitches = (g: GraphState): Array<NodeState> =>
  g.nodes.filter((n) => n.bypassable && STAGE_TYPES.has(n.type) && n.type !== "nam").slice(0, 6)

// ---------------------------------------------------------------- captures

export type GearType = "amp_cab" | "amp" | "pedal" | "pedal_amp" | "unknown"

export interface Capture {
  readonly make: string | null
  readonly modeledBy: string | null
  readonly gear: GearType
  readonly tone: string | null
  readonly family: string | null
  readonly levelDbu: number | null
  readonly loudnessDb: number | null
}

const str = (v: unknown) => (typeof v === "string" && v.trim() ? v.trim() : null)
const num = (v: unknown) => (typeof v === "number" && Number.isFinite(v) ? v : null)

const squash = (s: string) => s.toLowerCase().replace(/[^a-z0-9]/g, "")

// The gear a capture is of. Capture metadata is hand-typed and sometimes names
// the wrong thing (e.g. the mic: "Shure 545" on an AC30 capture), so the make
// is trusted only if it shares a word with the file name or tone tag; else the
// tone tag stands in when the name contains it (AC30), else nothing.
export const captureMake = (name: string, make: string | null, tone: string | null): string | null => {
  const words = name.toLowerCase().split(/[^a-z0-9]+/).filter((w) => w.length >= 3)
  if (make) {
    const m = squash(make)
    if (words.some((w) => m.includes(w)) || (tone !== null && squash(tone).length >= 3 && m.includes(squash(tone))))
      return make
  }
  if (tone && squash(tone).length >= 3 && squash(name).includes(squash(tone))) return tone.toUpperCase()
  return null
}

export const captureOf = (item: LibraryItem): Capture => {
  const info = (item.info ?? {}) as Record<string, unknown>
  const meta = (info.metadata ?? {}) as Record<string, unknown>
  const g = str(meta.gear_type)
  return {
    make: captureMake(item.name, str(meta.gear_make) ?? str(meta.gear_model), str(meta.tone_type)),
    modeledBy: str(meta.modeled_by),
    gear: g === "amp_cab" || g === "amp" || g === "pedal" || g === "pedal_amp" ? g : "unknown",
    tone: str(meta.tone_type),
    family: str(info.family),
    levelDbu: num(info.input_level_dbu),
    loudnessDb: num(info.loudness_db)
  }
}

export const GEAR_LABEL: Record<GearType, string> = {
  amp_cab: "amp + cab",
  amp: "amp only",
  pedal: "pedal",
  pedal_amp: "pedal + amp",
  unknown: "capture"
}

// The input calibration the engine will apply (interface level - capture level,
// clamped like the engine), or null when the capture has no level.
export const calibrationDb = (c: Capture, interfaceDbu: number): number | null =>
  c.levelDbu === null ? null : Math.max(-24, Math.min(24, interfaceDbu - c.levelDbu))

export const signedDb = (v: number) => `${v >= 0 ? "+" : "−"}${Math.abs(v).toFixed(1)} dB`

export const PICK_FILTERS = ["all", "amp_cab", "amp", "pedal", "favourite"] as const
export type PickFilter = typeof PICK_FILTERS[number]

const matchesFilter = (i: LibraryItem, f: PickFilter) => {
  if (f === "all") return true
  if (f === "favourite") return i.favourite === true
  const g = captureOf(i).gear
  return f === "pedal" ? g === "pedal" || g === "pedal_amp" : g === f
}

// Every word of the query must appear in the name, make, maker or tone tag.
export const filterItems = (items: ReadonlyArray<LibraryItem>, query: string, f: PickFilter): Array<LibraryItem> => {
  const words = query.toLowerCase().split(/\s+/).filter(Boolean)
  return items.filter((i) => {
    if (!matchesFilter(i, f)) return false
    if (words.length === 0) return true
    const c = captureOf(i)
    const hay = [i.name, c.make, c.modeledBy, c.tone, GEAR_LABEL[c.gear]].filter(Boolean).join(" ").toLowerCase()
    return words.every((w) => hay.includes(w))
  })
}

export const filterCount = (items: ReadonlyArray<LibraryItem>, f: PickFilter) => items.filter((i) => matchesFilter(i, f)).length

// Groups by gear make (and who captured it), in first-seen order; IRs and
// captures without metadata fall into one "Other" group at the end.
export const groupItems = (items: ReadonlyArray<LibraryItem>): Array<{ group: string; items: Array<LibraryItem> }> => {
  const groups = new Map<string, Array<LibraryItem>>()
  for (const i of items) {
    const c = captureOf(i)
    const key = c.make ? `${c.make}${c.modeledBy ? ` · ${c.modeledBy}` : ""}` : "Other"
    groups.set(key, [...(groups.get(key) ?? []), i])
  }
  const out = [...groups].filter(([k]) => k !== "Other").map(([group, items]) => ({ group, items }))
  const other = groups.get("Other")
  return other ? [...out, { group: items.every((i) => i.kind === "ir") ? "Impulse responses" : "Other", items: other }] : out
}

// Two-to-three letter badge for a capture row ("AC", "C30", "PR").
export const initials = (item: LibraryItem): string => {
  const src = captureOf(item).make ?? item.name
  const words = src.replace(/[^A-Za-z0-9 -]/g, " ").split(/[\s-]+/).filter(Boolean)
  const model = words.find((w) => /\d/.test(w) && /[A-Za-z]/.test(w) && w.length <= 4)
  if (model) return model.toUpperCase()
  const caps = words.filter((w) => !/^\d+$/.test(w)).slice(0, 2).map((w) => w[0]!.toUpperCase()).join("")
  return caps || "?"
}

const tokens = (s: string) => new Set(s.toLowerCase().split(/[^a-z0-9]+/).filter((t) => t.length >= 3 || /\d/.test(t)))

// IRs that likely belong with a capture first (shared words such as "AC30"),
// then by name.
export const rankIrs = (irs: ReadonlyArray<LibraryItem>, capture: LibraryItem): Array<LibraryItem> => {
  const c = captureOf(capture)
  const want = tokens(`${capture.name} ${c.make ?? ""}`)
  const score = (i: LibraryItem) => [...tokens(i.name)].filter((t) => want.has(t)).length
  return [...irs].sort((a, b) => score(b) - score(a) || a.name.localeCompare(b.name))
}

// ---------------------------------------------------------------- knobs

// SVG arc for a knob: 270° sweep starting at the lower left, `f` in 0..1.
export const knobArc = (f: number, r = 38, cx = 48, cy = 48): string => {
  const a0 = 135, a1 = 135 + 270 * Math.max(0, Math.min(1, f))
  const pt = (d: number) => [cx + r * Math.cos((d * Math.PI) / 180), cy + r * Math.sin((d * Math.PI) / 180)] as const
  const [x0, y0] = pt(a0), [x1, y1] = pt(Math.max(a1, a0 + 0.01))
  return `M${x0.toFixed(2)} ${y0.toFixed(2)} A${r} ${r} 0 ${a1 - a0 > 180 ? 1 : 0} 1 ${x1.toFixed(2)} ${y1.toFixed(2)}`
}
export const knobPointer = (f: number, len = 20, cx = 48, cy = 48): readonly [number, number] => {
  const a = ((135 + 270 * Math.max(0, Math.min(1, f))) * Math.PI) / 180
  return [cx + len * Math.cos(a), cy + len * Math.sin(a)]
}

// ---------------------------------------------------------------- DSP per block

export interface DspRow {
  readonly id: string
  readonly name: string
  readonly avgUs: number
  readonly peakUs: number
  readonly overruns: number
}

// The I/O tab's table: every block with timing, the ones blamed for overruns
// first, then the slowest.
export const dspRows = (rig: RigState, t: Telemetry | null): ReadonlyArray<DspRow> =>
  (rig.graph?.nodes ?? [])
    .flatMap((n) => {
      const d = t?.nodes?.[n.id]
      if (d?.dsp_peak_us === undefined) return []
      return [{
        id: n.id,
        name: blockName(n, rig.catalog),
        avgUs: d.dsp_avg_us ?? 0,
        peakUs: d.dsp_peak_us,
        overruns: d.overruns ?? 0
      }]
    })
    .sort((a, b) => b.overruns - a.overruns || b.peakUs - a.peakUs)
