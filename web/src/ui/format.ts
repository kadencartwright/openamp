// Display helpers: parameter formatting, slider mapping and meter scaling.
import type { CatalogEntry, LibraryItem, NodeState, ParamDesc } from "../shared/protocol.ts"
import { gainToDb } from "../shared/protocol.ts"

export const SLIDER_STEPS = 1000

// Slider position (0..1000) <-> parameter value; log params (frequencies,
// times) get a log taper so the useful range isn't squeezed into a corner.
export const toSlider = (p: ParamDesc, v: number) => {
  if (p.max <= p.min) return 0
  const t = p.log && p.min > 0 ? Math.log(v / p.min) / Math.log(p.max / p.min) : (v - p.min) / (p.max - p.min)
  return Math.round(Math.min(1, Math.max(0, t)) * SLIDER_STEPS)
}
export const fromSlider = (p: ParamDesc, pos: number) => {
  const t = Math.min(1, Math.max(0, pos / SLIDER_STEPS))
  return p.log && p.min > 0 ? p.min * Math.pow(p.max / p.min, t) : p.min + t * (p.max - p.min)
}

export const formatValue = (p: ParamDesc, v: number): string => {
  if (p.kind === "toggle") return v >= 0.5 ? "On" : "Off"
  if (p.kind === "choice") return p.choices?.[Math.round(v)] ?? String(Math.round(v))
  switch (p.unit) {
    case "dB":
      return `${v > 0 ? "+" : ""}${v.toFixed(1)} dB`
    case "Hz":
      // LFO rates (chorus, reverb modulation) live below 10 Hz and need decimals.
      return v >= 1000
        ? `${(v / 1000).toFixed(v >= 10000 ? 1 : 2)} kHz`
        : `${v.toFixed(v < 1 ? 2 : v < 10 ? 1 : 0)} Hz`
    case "ms":
      return v >= 1000 ? `${(v / 1000).toFixed(2)} s` : `${v.toFixed(v < 10 ? 1 : 0)} ms`
    case "s":
      return `${v.toFixed(2)} s`
    case "%":
      return `${v.toFixed(0)}%`
    case "note":
      return noteName(v)
    case "st": {
      const k = Math.round(v)
      return k === 0 ? "0 st" : `${k > 0 ? "+" : "−"}${Math.abs(k)} st`
    }
    case "":
      // 0..1 (or a little past, like the tape echo's runaway Repeats) reads as a percentage.
      return p.max <= 1.101 && p.min >= 0 ? `${Math.round(v * 100)}%` : v.toFixed(2)
    default:
      return `${v.toFixed(2)} ${p.unit}`
  }
}

// MIDI note number as a name, middle C (60) = C4.
const NOTE_NAMES = ["C", "C♯", "D", "D♯", "E", "F", "F♯", "G", "G♯", "A", "A♯", "B"]
export const noteName = (v: number) => {
  const k = Math.min(127, Math.max(0, Math.round(v)))
  return `${NOTE_NAMES[k % 12]}${Math.floor(k / 12) - 1}`
}

// Meter width 0..100 % over -60..0 dBFS.
export const meterPct = (peak: number) => Math.max(0, Math.min(100, ((gainToDb(peak) + 60) / 60) * 100))
// Gain reduction as shown on a compressor ("−4.5 dB"; no "−0").
export const grText = (gr: number) => (gr < 0.05 ? "0 dB" : `−${gr.toFixed(gr < 10 ? 1 : 0)} dB`)
export const dbText = (peak: number) => (peak <= 1e-6 ? "-inf" : gainToDb(peak).toFixed(1))

export const assetPath = (n: NodeState): string | null => {
  const a = n.asset as { path?: unknown } | null
  return a && typeof a.path === "string" ? a.path : null
}

export const assetLabel = (n: NodeState, library: ReadonlyArray<LibraryItem>): string | null => {
  const p = assetPath(n)
  if (!p) return null
  const item = library.find((i) => i.file === p)
  if (item) return item.name
  return p.split("/").pop()!.replace(/\.(nam|wav|flac|aiff?)$/i, "")
}

export const typeLabel = (type: string, catalog: ReadonlyArray<CatalogEntry>) =>
  catalog.find((c) => c.type === type)?.label ?? type

export const nodeTitle = (n: NodeState, catalog: ReadonlyArray<CatalogEntry>) =>
  n.type === "input" ? "Input" : n.type === "output" ? "Output" : `${typeLabel(n.type, catalog)}`

export const sceneLetter = (i: number) => String.fromCharCode(65 + i)

export const describeInfo = (info: unknown): Array<[string, string]> => {
  if (!info || typeof info !== "object") return []
  const i = info as Record<string, unknown>
  const out: Array<[string, string]> = []
  const add = (k: string, label: string, f: (v: unknown) => string = String) => {
    if (i[k] !== undefined && i[k] !== null && i[k] !== "") out.push([label, f(i[k])])
  }
  add("family", "Type")
  add("architecture", "Architecture")
  add("version", "File version")
  add("sample_rate", "Rate", (v) => `${v} Hz`)
  add("loudness_db", "Loudness", (v) => `${Number(v).toFixed(1)} dB`)
  const signedDb = (v: unknown) => `${Number(v) >= 0 ? "+" : ""}${Number(v).toFixed(1)} dB`
  add("input_level_dbu", "Captured at", (v) => `${Number(v).toFixed(1)} dBu = 0 dBFS`)
  if (i.input_level_dbu !== undefined) add("calibration_db", "Input calibration", signedDb)
  add("output_calibration_db", "Output calibration", signedDb)
  add("length_ms", "Length", (v) => `${Number(v).toFixed(0)} ms`)
  add("channels", "Channels")
  const meta = i.metadata as Record<string, unknown> | undefined
  if (meta && typeof meta === "object") {
    const text = (k: string) => (typeof meta[k] === "string" && meta[k] ? (meta[k] as string) : null)
    const labels: Array<[string, string]> = [["name", "Name"], ["gear_make", "Gear"], ["gear_model", "Model"], ["modeled_by", "Captured by"], ["tone_type", "Tone"]]
    for (const [k, label] of labels) {
      const v = text(k)
      if (v && !(k === "gear_model" && v === text("gear_make"))) out.push([label, v])
    }
    const gear: Record<string, string> = {
      amp_cab: "amp + cab (turn the Cabinet IR off)",
      amp: "amp only (load a cab IR after it)",
      pedal: "pedal (put it before the amp)",
      pedal_amp: "pedal into amp (no cab)"
    }
    const g = text("gear_type")
    if (g) out.push(["Captures", gear[g] ?? g])
  }
  return out
}

const SYNC_FACTORS = [0, 1, 0.75, 0.5, 2 / 3, 2]

// "Echo 450 ms · dotted 1/8 at 100 BPM" (or the free time).
export const delayTimeText = (n: NodeState): string => {
  const v = (id: string) => n.params.find((p) => p.id === id)
  const syncP = v("sync")
  const sync = Math.round(syncP?.value ?? 0)
  const bpm = v("bpm")?.value ?? 120
  if (sync <= 0 || sync >= SYNC_FACTORS.length) return `Echo ${Math.round(v("time_ms")?.value ?? 0)} ms (free). Tap to set it.`
  const ms = Math.min(2000, (60000 / bpm) * SYNC_FACTORS[sync]!)
  return `Echo ${Math.round(ms)} ms · ${syncP?.choices?.[sync] ?? ""} at ${Math.round(bpm)} BPM`
}
