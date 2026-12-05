// The Rig tab as a pedalboard: the top bar, the chain drawn as pedal tiles on
// one screen, and the block editor with touch knobs and a side panel.
import { hasTempo, layoutColumns } from "../shared/graphOps.ts"
import type { LibraryItem, MidiTarget, NodeState, ParamDesc, RigState, Telemetry } from "../shared/protocol.ts"
import { assetLabel, assetPath, dbText, delayTimeText, describeInfo, formatValue, grText, meterPct, nodeTitle, sceneLetter, SLIDER_STEPS, toSlider } from "./format.ts"
import type { AppModel, H } from "./model.ts"
import { ab, M } from "./model.ts"
import {
  blockFile,
  blockName,
  captureOf,
  echoMs,
  echoTaps,
  GEAR_LABEL,
  knobArc,
  knobPointer,
  liveScenes,
  modePresets,
  nodeColor,
  paramValue,
  sceneColor,
  sceneVarying,
  signedDb,
  stereoOut,
  tileSubtitle,
  tileValues,
  typeColor
} from "./rigInfo.ts"

// ------------------------------------------------------------------ top bar

const CpuRing = (h: H, pct: number) => {
  const r = 16, c = 2 * Math.PI * r
  const color = pct > 70 ? "#ff4d4d" : pct > 50 ? "#ffb000" : "#36c26b"
  return h.svg.class("cpu-ring").attrs({ viewBox: "0 0 40 40", role: "img", "aria-label": `DSP load ${pct.toFixed(0)}%` }).children(
    h.circle.attrs({ cx: "20", cy: "20", r: String(r), fill: "none", stroke: "#262c38", "stroke-width": "5" }),
    h.circle.attrs({
      cx: "20",
      cy: "20",
      r: String(r),
      fill: "none",
      stroke: color,
      "stroke-width": "5",
      "stroke-linecap": "round",
      "stroke-dasharray": `${((Math.min(100, pct) / 100) * c).toFixed(1)} ${c.toFixed(1)}`,
      transform: "rotate(-90 20 20)"
    }),
    h.svgText.attrs({ x: "20", y: "24.5", "text-anchor": "middle" }).children(pct.toFixed(0))
  )
}

const StatusPills = (h: H, t: Telemetry | null, connected: boolean, rig: RigState | null) => {
  if (!connected) return h.div.class("status").children(h.span.class("pill bad").children("UI offline"))
  if (!rig?.engine.connected) return h.div.class("status").children(h.span.class("pill bad").children("Engine down"))
  if (!t) return h.div.class("status").children(h.span.class("pill").children("…"))
  return h.div.class("status").attr("title", `DSP load avg ${t.load_avg_pct.toFixed(0)}% / max ${t.load_max_pct.toFixed(0)}%`).children(
    CpuRing(h, t.load_max_pct),
    h.span.class(`pill ${t.xruns > 0 ? "warn" : "ok"}`).attr("title", "dropouts (xruns) since the engine started")
      .children(`${t.xruns} dropout${t.xruns === 1 ? "" : "s"}`),
    h.span.class("pill").attr("title", "sample rate / block size")
      .children(`${(t.sample_rate / 1000).toFixed(0)}k · ${t.block_size}${t.host_block !== t.block_size ? `/${t.host_block}` : ""}`),
    t.state !== "running" && h.span.class("pill warn").children(t.state)
  )
}

export const tapNodeOf = (rig: RigState | null) =>
  rig?.graph?.nodes.find((n) => hasTempo(n.type) && !n.bypass) ?? rig?.graph?.nodes.find((n) => hasTempo(n.type))

// Tap tempo for a delay: the tempo and the echo time; MIDI-learnable on the MIDI tab.
export const TapButton = (h: H, n: NodeState, cls: string) => {
  const bpm = n.params.find((p) => p.id === "bpm")?.value
  return h.button.class(`tap ${cls}`).attr("aria-label", `Tap tempo for ${n.id}`)
    .on("pointerdown", M.PressedTap({ node: n.id }))
    .children(
      h.span.class("tap-dot"),
      h.span.class("tap-label").children("TAP"),
      bpm !== undefined && h.span.class("tap-bpm").children(`${Math.round(bpm)}`),
      h.span.class("tap-ms").children(`${Math.round(echoMs(n))} ms`)
    )
}

// Guitar or keys: each has its own presets; the other mode's rig is kept.
const ModeToggle = (h: H, rig: RigState | null) => {
  const mode = rig?.preset.mode ?? "guitar"
  return h.div.class("mode-toggle segmented").attr("role", "group").attr("aria-label", "Mode").children(
    (["guitar", "keys"] as const).map((m) =>
      h.button.key(m).class(mode === m ? "active" : "")
        .attr("aria-pressed", ab(mode === m))
        .disabled(!rig?.engine.connected)
        .on("click", M.PressedMode({ mode: m }))
        .children(m === "guitar" ? "Guitar" : "Keys")
    )
  )
}

export const TopBar = (h: H, rig: RigState | null, t: Telemetry | null, connected: boolean, stage: boolean) => {
  const muted = t?.muted ?? false
  const tapNode = tapNodeOf(rig)
  const scenes = rig?.preset.scenes ?? []
  const list = rig ? modePresets(rig) : []
  const keys = rig?.preset.mode === "keys"
  const idx = rig ? list.findIndex((p) => p.id === rig.preset.id) : -1
  const subtitle = !rig
    ? ""
    : stage
    ? "STAGE MODE · LOCKED"
    : idx >= 0
    ? `PRESET ${idx + 1} OF ${list.length}`
    : "NOT SAVED YET"
  return h.header.class(`topbar${stage ? " stage-top" : ""}`).children(
    !stage && ModeToggle(h, rig),
    h.div.class("preset-box").children(
      h.button.class("arrow").attr("aria-label", "Previous preset").disabled(!rig || list.length === 0)
        .on("click", M.PressedPresetStep({ delta: -1 })).children("‹"),
      h.button.class("preset-button").attr("aria-label", "Presets").on("click", M.OpenedSheet({ sheet: "presets" })).children(
        h.span.class("preset-name").children(
          rig?.preset.name ?? "OpenAmp",
          rig?.preset.dirty ? h.span.class("dirty").attr("aria-label", "unsaved changes") : null
        ),
        h.span.class("preset-sub").children(subtitle)
      ),
      h.button.class("arrow").attr("aria-label", "Next preset").disabled(!rig || list.length === 0)
        .on("click", M.PressedPresetStep({ delta: 1 })).children("›")
    ),
    !stage &&
      h.div.class("scenes").attr("role", "group").attr("aria-label", "Scenes").children(
        (scenes.length > 0 ? scenes : [null, null, null, null]).slice(0, 8).map((s, i) =>
          h.button.key(`scene${i}`)
            .class(`scene${rig?.preset.scene === i ? " active" : ""}`)
            .attr("style", `--c:${sceneColor(i)}`)
            .attr("aria-pressed", ab(rig?.preset.scene === i))
            .disabled(!rig)
            .on("click", M.PressedScene({ index: i }))
            .children(s?.name && s.name.length <= 4 ? s.name : sceneLetter(i), h.i.class("scene-bar"))
        )
      ),
    !stage && tapNode && TapButton(h, tapNode, "topbar-tap"),
    StatusPills(h, t, connected, rig),
    !stage && h.button.class("save").disabled(!rig).on("click", M.OpenedSheet({ sheet: "save" })).children("Save"),
    !stage && !keys && h.button.class(`tune${t?.tuner ? " active" : ""}`).attr("aria-pressed", ab(!!t?.tuner)).attr("aria-label", "Tuner")
      .disabled(!rig?.engine.connected).on("click", M.PressedTuner({ on: !t?.tuner })).children("♮ Tune"),
    stage && h.button.on("click", M.SelectedTab({ tab: "rig" })).children("✎ Edit"),
    h.button.class(`mute${muted ? " active" : ""}`).attr("aria-pressed", ab(muted))
      .on("click", M.PressedMute({ on: !muted })).children(muted ? "MUTED" : "Mute"),
    h.button.class("icon").attr("aria-label", "Fullscreen").on("click", M.PressedFullscreen()).children("⛶")
  )
}

// ------------------------------------------------------------------ board

const peakOf = (t: Telemetry | null, id: string) => Math.max(0, ...(t?.nodes?.[id]?.peaks ?? []))

// Gain-reduction meter for a compressor tile: a bar growing from the right,
// full at 20 dB, with the number.
const GrMeter = (h: H, n: NodeState, t: Telemetry | null) => {
  const gr = n.bypass ? 0 : t?.nodes?.[n.id]?.gr_db ?? 0
  return h.span.class("ped-gr").attr("title", "Gain reduction").children(
    h.span.class("gr-bar").children(h.b.attr("style", `width:${Math.min(100, (gr / 20) * 100).toFixed(1)}%`)),
    h.span.class("gr-db").children(grText(gr))
  )
}

const VMeter = (h: H, peak: number, clip: boolean, key: string) =>
  h.i.key(key).class(`vm${clip ? " clip" : ""}`).children(
    h.b.attr("style", `height:${meterPct(peak).toFixed(1)}%`)
  )

const IoTile = (h: H, n: NodeState, rig: RigState, t: Telemetry | null, selected: boolean) => {
  const input = n.type === "input"
  const meters = (input ? t?.inputs : t?.outputs) ?? []
  const used = input ? meters.slice(0, Math.max(1, rig.graph ? new Set(rig.graph.edges.filter((e) => e.from.startsWith(`${n.id}:`)).map((e) => e.from)).size : 1)) : meters
  const overs = t?.output_overs ?? []
  return h.button.key(n.id).class(`io-tile${selected ? " sel" : ""}`)
    .attr("aria-label", `${nodeTitle(n, rig.catalog)} ${n.id}`)
    .on("click", M.SelectedNode({ id: selected ? null : n.id }))
    .children(
      h.span.class("io-name").children(input ? "IN" : "OUT"),
      h.span.class("io-meters").children(
        used.map((m, i) => VMeter(h, m.peak, input ? m.clips > 0 : (overs[i] ?? 0) > 0, `m${i}`))
      ),
      h.span.class("io-db").children(used.map((m) => dbText(m.peak)).join(" / ") || "–")
    )
}

const Footswitch = (h: H, n: NodeState) =>
  h.button.class(`fs${n.bypass ? "" : " on"}`)
    .attr("aria-pressed", ab(!n.bypass))
    .attr("aria-label", `${n.bypass ? "Enable" : "Bypass"} ${n.id}`)
    .on("click", M.ToggledBypass({ node: n.id, bypass: !n.bypass }))

// The capture loaded into an amp block, as a library item (if it came from there).
export const libraryItemOf = (n: NodeState, library: ReadonlyArray<LibraryItem>) => {
  const p = assetPath(n)
  return p ? library.find((i) => i.file === p) ?? null : null
}

const interfaceDbu = (n: NodeState) => n.params.find((p) => p.id === "interface_dbu")?.value ?? 12.5

const AmpBadges = (h: H, n: NodeState, item: LibraryItem | null) => {
  const info = (n.info ?? {}) as Record<string, unknown>
  const family = typeof info.family === "string" ? info.family : null
  const cap = item ? captureOf(item) : null
  const cal = typeof info.calibration_db === "number" && info.calibration_db !== 0 ? info.calibration_db : null
  const inverted = (n.params.find((p) => p.id === "invert")?.value ?? 0) >= 0.5
  return h.span.class("badges").children(
    inverted && h.span.class("badge r").attr("title", "Phase inverted").children("Ø"),
    family && h.span.class("badge").children(family.startsWith("A2") ? "A2" : family.split(" ")[0]!),
    cap && cap.gear !== "unknown" && h.span.class(`badge ${cap.gear === "amp" ? "b" : "g"}`).children(GEAR_LABEL[cap.gear].toUpperCase()),
    cal !== null && h.span.class("badge y").children(signedDb(cal).replace(".0 dB", " dB"))
  )
}

// The block's own label ("Amp L"), else its id.
const blockLabel = (n: NodeState) => {
  const label = (n.ui as { label?: unknown } | undefined)?.label
  return typeof label === "string" && label.trim() ? label.trim() : n.id
}

const PedalTile = (h: H, n: NodeState, rig: RigState, t: Telemetry | null, selected: boolean) => {
  const color = nodeColor(n)
  const title = nodeTitle(n, rig.catalog)
  const select = M.SelectedNode({ id: selected ? null : n.id })
  const cls = `ped type-${n.type}${n.bypass ? " off" : ""}${selected ? " sel" : ""}`
  const meter = h.span.class("ped-meter").children(h.b.attr("style", `width:${n.bypass ? 0 : meterPct(peakOf(t, n.id)).toFixed(1)}%`))
  if (n.type === "nam") {
    const item = libraryItemOf(n, rig.library)
    const name = assetLabel(n, rig.library)
    return h.div.key(n.id).class(`${cls} amp`).attr("style", `--c:${color}`).children(
      h.button.class("ped-main").attr("aria-label", `${title} ${n.id}`).on("click", select).children(
        h.span.class("led"),
        h.span.class("ped-name").children(item ? captureOf(item).make ?? blockName(n, rig.catalog) : blockName(n, rig.catalog)),
        h.span.class("ped-sub").children(`${blockLabel(n)} · NAM`),
        h.span.class("grill"),
        h.span.class(`ped-capture${name ? "" : " empty"}`).children(name ?? "no capture — tap to choose"),
        AmpBadges(h, n, item),
        meter
      ),
      n.bypassable && Footswitch(h, n)
    )
  }
  if (n.type === "ir" && (n.bypass || !assetPath(n))) {
    // The amp feeding this cab (each side of a dual-amp rig has its own).
    const g = rig.graph
    const feeder = g?.edges.find((e) => e.to.split(":")[0] === n.id)?.from.split(":")[0]
    const amp = g?.nodes.find((x) => x.id === feeder && x.type === "nam") ?? g?.nodes.find((x) => x.type === "nam")
    const item = amp ? libraryItemOf(amp, rig.library) : null
    const gear = item ? captureOf(item).gear : "unknown"
    const inAmp = gear === "amp_cab" || gear === "pedal_amp"
    return h.div.key(n.id).class(`${cls} slot`).attr("style", `--c:${color}`).children(
      h.button.class("ped-main").attr("aria-label", `${title} ${n.id}`).on("click", select).children(
        h.span.class("ped-name").children(blockName(n, rig.catalog)),
        h.span.class("ped-sub").children("cab IR"),
        h.span.class("slot-note").children(
          inAmp && n.bypass ? "In the amp capture." : assetPath(n) ? "Off." : "No IR loaded.",
          h.br,
          assetPath(n) ? "Tap to edit." : "Tap to choose one."
        )
      ),
      n.bypassable && Footswitch(h, n)
    )
  }
  return h.div.key(n.id).class(cls).attr("style", `--c:${color}`).children(
    h.button.class("ped-main").attr("aria-label", `${title} ${n.id}`).on("click", select).children(
      h.span.class("led"),
      h.span.class("ped-name").children(blockName(n, rig.catalog)),
      h.span.class("ped-sub").children(tileSubtitle(n, rig)),
      h.span.class("ped-kv").children(
        tileValues(n).map(([k, v]) => h.span.key(k).class("kv").children(h.span.children(k), h.b.children(v)))
      ),
      n.type === "comp" && GrMeter(h, n, t),
      meter
    ),
    n.bypassable && Footswitch(h, n)
  )
}

const Board = (h: H, rig: RigState, t: Telemetry | null, selected: string | null) => {
  const g = rig.graph
  if (!g) return h.p.class("empty").children("Waiting for the engine…")
  let columns: Array<Array<string>>
  try {
    columns = layoutColumns(g)
  } catch {
    columns = [g.nodes.map((n) => n.id)]
  }
  // Keys rigs don't use the input (the keyboard plays the instruments): no tile for it.
  const unused = (id: string) =>
    rig.preset.mode === "keys" && byId.get(id)?.type === "input" && !g.edges.some((e) => e.from.split(":")[0] === id)
  const byId = new Map(g.nodes.map((n) => [n.id, n]))
  columns = columns.map((col) => col.filter((id) => !unused(id))).filter((col) => col.length > 0)
  const stereo = (col: ReadonlyArray<string>) => col.some((id) => stereoOut(g, id))
  return h.div.class("board").attr("role", "group").attr("aria-label", "Signal chain").children(
    columns.flatMap((col, i) => [
      i > 0 && h.span.key(`w${i}`).class(`wire${stereo(columns[i - 1]!) ? " stereo" : ""}`)
        .attr("title", stereo(columns[i - 1]!) ? "stereo" : "mono"),
      h.div.key(`col${i}`).class(`column${col.length > 3 ? " grid2" : ""}`).children(
        col.map((id) => byId.get(id)).filter((n): n is NodeState => n !== undefined).map((n) =>
          n.type === "input" || n.type === "output"
            ? IoTile(h, n, rig, t, n.id === selected)
            : PedalTile(h, n, rig, t, n.id === selected)
        )
      )
    ])
  )
}

// ------------------------------------------------------------------ editor

const KNOB_KEYS: Record<string, number> = { ArrowUp: 10, ArrowRight: 10, ArrowDown: -10, ArrowLeft: -10, PageUp: 100, PageDown: -100 }

export const shownValue = (model: AppModel, n: NodeState, p: ParamDesc) =>
  model.drag && model.drag.node === n.id && model.drag.param === p.id ? model.drag.value : paramValue(p)

const Knob = (h: H, n: NodeState, p: ParamDesc, model: AppModel, varies: boolean) => {
  const v = shownValue(model, n, p)
  const pos = toSlider(p, v)
  const f = pos / SLIDER_STEPS
  const dragging = model.drag?.node === n.id && model.drag.param === p.id
  const open = model.knobMenu?.node === n.id && model.knobMenu.param === p.id
  const [px, py] = knobPointer(f)
  const fromPos = (d: number) => {
    const t = Math.min(1, Math.max(0, (pos + d) / SLIDER_STEPS))
    return p.log && p.min > 0 ? p.min * Math.pow(p.max / p.min, t) : p.min + t * (p.max - p.min)
  }
  let dial = h.div.class("dial")
    .attrs({
      role: "slider",
      tabindex: "0",
      "aria-label": p.name,
      "aria-valuemin": "0",
      "aria-valuemax": String(SLIDER_STEPS),
      "aria-valuenow": String(pos),
      "aria-valuetext": formatValue(p, v)
    })
    .on("pointerdown", ({ y }) => M.PressedKnob({ node: n.id, param: p.id, y }), { capturePointer: true, preventDefault: true })
    .on("contextmenu", M.OpenedKnobMenu({ node: n.id, param: p.id }), { preventDefault: true })
    .on("keydown", ({ key }) =>
      key === "Enter" || key === " "
        ? M.OpenedKnobMenu({ node: n.id, param: p.id })
        : KNOB_KEYS[key] !== undefined
        ? M.PressedParamReset({ node: n.id, param: p.id, value: fromPos(KNOB_KEYS[key]!) })
        : undefined)
  if (dragging)
    dial = dial
      .on("pointermove", ({ shift, y }) => M.DraggedKnob({ y, fine: shift }))
      .on("pointerup", M.ReleasedKnob())
      .on("pointercancel", M.CancelledKnob())
  return h.div.key(p.id).class(`knob${varies ? " varies" : ""}${dragging ? " dragging" : ""}${open ? " open" : ""}`).children(
    dial.children(
      h.svg.attrs({ viewBox: "0 0 96 96", "aria-hidden": "true" }).children(
        h.path.class("knob-track").attrs({ d: knobArc(1) }),
        h.path.class("knob-arc").attrs({ d: knobArc(f) }),
        h.circle.class("knob-cap").attrs({ cx: "48", cy: "48", r: "27" }),
        h.line.class("knob-ptr").attrs({ x1: "48", y1: "48", x2: px.toFixed(2), y2: py.toFixed(2) })
      )
    ),
    h.span.class("knob-value").children(formatValue(p, v)),
    h.span.class("knob-label").children(p.name)
  )
}

const Switch = (h: H, n: NodeState, p: ParamDesc, model: AppModel) => {
  const v = shownValue(model, n, p)
  if (p.kind === "toggle")
    return h.div.key(p.id).class("switch").children(
      h.span.class("switch-label").children(p.name),
      h.button.class(`toggle${v >= 0.5 ? " on" : ""}`).attr("aria-pressed", ab(v >= 0.5))
        .attr("aria-label", p.name)
        .on("click", M.PressedParamReset({ node: n.id, param: p.id, value: v >= 0.5 ? 0 : 1 }))
        .children(v >= 0.5 ? "On" : "Off")
    )
  const choices = p.choices ?? []
  if (choices.length > 6)
    return h.div.key(p.id).class("switch wide").children(
      h.span.class("switch-label").children(p.name),
      h.select.attr("aria-label", p.name).value(String(Math.round(v)))
        .on("change", ({ value }) => M.PressedParamReset({ node: n.id, param: p.id, value: Number(value) }))
        .children(choices.map((c, i) => h.option.key(`o${i}`).attr("value", String(i)).children(c)))
    )
  return h.div.key(p.id).class("switch").children(
    h.span.class("switch-label").children(p.name),
    h.div.class("segmented").attr("role", "group").attr("aria-label", p.name).children(
      (p.choices ?? []).map((c, i) =>
        h.button.key(c).class(Math.round(v) === i ? "active" : "")
          .attr("aria-pressed", ab(Math.round(v) === i))
          .on("click", M.PressedParamReset({ node: n.id, param: p.id, value: i })).children(c)
      )
    )
  )
}

// Tap a knob (without turning it) for this: fine steps, reset, MIDI learn.
const KnobMenu = (h: H, n: NodeState, p: ParamDesc, model: AppModel, rig: RigState) => {
  const v = shownValue(model, n, p)
  const pos = toSlider(p, v)
  const at = (d: number) => {
    const t = Math.min(1, Math.max(0, (pos + d) / SLIDER_STEPS))
    return p.log && p.min > 0 ? p.min * Math.pow(p.max / p.min, t) : p.min + t * (p.max - p.min)
  }
  const target: MidiTarget = { kind: "param", node: n.id, param: p.id, min: p.min, max: p.max }
  const learning = rig.midi.learning?.kind === "param" && rig.midi.learning.node === n.id && rig.midi.learning.param === p.id
  return h.div.class("knob-menu").attr("role", "group").attr("aria-label", `${p.name} options`).children(
    h.h4.children(p.name),
    h.div.class("knob-menu-value").children(formatValue(p, v)),
    h.div.class("row").children(
      h.button.attr("aria-label", `${p.name} down`).on("click", M.PressedParamReset({ node: n.id, param: p.id, value: at(-5) })).children("−"),
      h.button.attr("aria-label", `${p.name} up`).on("click", M.PressedParamReset({ node: n.id, param: p.id, value: at(5) })).children("+")
    ),
    h.button.on("click", M.PressedParamReset({ node: n.id, param: p.id, value: p.default }))
      .children(`Reset to ${formatValue(p, p.default)}`),
    h.button.class(learning ? "active" : "").on("click", M.PressedLearn({ target: learning ? null : target }))
      .children(learning ? "Move a MIDI control…" : "MIDI learn"),
    h.button.class("ghost").on("click", M.ClosedKnobMenu()).children("Done")
  )
}

// How the tail decays: pre-delay, then an exponential fall to -60 dB at RT60.
const TailGraph = (h: H, n: NodeState) => {
  const get = (id: string, d: number) => n.params.find((p) => p.id === id)?.value ?? d
  const decay = get("decay_s", 2), pre = get("predelay_ms", 0) / 1000, mix = get("mix", 0.3)
  const span = Math.max(2, Math.ceil((decay + pre) * 1.15))
  const W = 300, H0 = 130, x = (s: number) => 8 + ((W - 16) * s) / span
  const top = 18 + (1 - Math.min(1, mix * 1.4)) * 50
  const y = (s: number) => {
    const db = (-60 * (s - pre)) / decay
    return top + ((H0 - top) * Math.min(60, -db)) / 60
  }
  const pts: Array<string> = []
  for (let i = 0; i <= 40; i++) {
    const s = pre + ((span - pre) * i) / 40
    pts.push(`${x(s).toFixed(1)} ${y(s).toFixed(1)}`)
  }
  const curve = `M${x(pre).toFixed(1)} ${top.toFixed(1)} L${pts.join(" L")}`
  return h.svg.class("side-graph").attrs({ viewBox: `0 0 ${W} ${H0 + 14}`, role: "img", "aria-label": `Tail: ${decay.toFixed(1)} s to silence` }).children(
    h.line.attrs({ x1: "8", y1: String(H0), x2: String(W - 8), y2: String(H0), stroke: "#262c38" }),
    h.path.class("tail-fill").attrs({ d: `${curve} L${x(span).toFixed(1)} ${H0} L${x(pre).toFixed(1)} ${H0} Z` }),
    h.path.class("tail-line").attrs({ d: curve }),
    h.line.class("tail-mark").attrs({ x1: x(pre + decay).toFixed(1), y1: "14", x2: x(pre + decay).toFixed(1), y2: String(H0) }),
    h.svgText.attrs({ x: (x(pre + decay) - 4).toFixed(1), y: "12", "text-anchor": "end" }).children(`RT60 ${decay.toFixed(decay < 10 ? 1 : 0)} s`),
    h.svgText.attrs({ x: "8", y: String(H0 + 12) }).children("0"),
    h.svgText.attrs({ x: String(W - 8), y: String(H0 + 12), "text-anchor": "end" }).children(`${span} s`)
  )
}

// Echo repeats: one bar per repeat, each `feedback` times the last.
const EchoGraph = (h: H, n: NodeState) => {
  const ms = echoMs(n)
  const W = 300, H0 = 120, span = Math.max(ms * 8, 1000)
  const bars: Array<[number, number]> = [[0, 1], ...echoTaps(n, span, n.type === "tape" ? 36 : 12).map(([t, a]) => [t, Math.min(1, a)] as [number, number])]
  return h.svg.class("side-graph").attrs({ viewBox: `0 0 ${W} ${H0 + 14}`, role: "img", "aria-label": `Echoes every ${Math.round(ms)} ms` }).children(
    h.line.attrs({ x1: "8", y1: String(H0), x2: String(W - 8), y2: String(H0), stroke: "#262c38" }),
    bars.map(([t, a], i) => {
      const x = 8 + ((W - 16) * t) / span
      return h.rect.key(`b${i}`).class(i === 0 ? "echo-dry" : "echo-bar").attrs({
        x: (x - 3).toFixed(1),
        y: (H0 - (H0 - 10) * a).toFixed(1),
        width: "6",
        height: ((H0 - 10) * a).toFixed(1),
        rx: "2"
      })
    }),
    h.svgText.attrs({ x: "8", y: String(H0 + 12) }).children("dry"),
    h.svgText.attrs({ x: String(W - 8), y: String(H0 + 12), "text-anchor": "end" }).children(`${(span / 1000).toFixed(1)} s`)
  )
}

// Values that change between scenes, one column per scene.
const SceneTable = (h: H, n: NodeState, rig: RigState, varying: Set<string>) => {
  const scenes = liveScenes(rig)
  const rows = n.params.filter((p) => varying.has(p.id))
  const bypassVaries = new Set(scenes.map((s) => s.bypass[n.id])).size > 1
  if (rows.length === 0 && !bypassVaries) return h.p.class("hint").children("Same in every scene.")
  return h.table.class("scene-table").children(
    h.thead.children(h.tr.children(
      h.th,
      scenes.map((s, i) =>
        h.th.key(`s${i}`).class(i === rig.preset.scene ? "cur" : "").attr("style", `--c:${sceneColor(i)}`).children(s.name)
      )
    )),
    h.tbody.children(
      bypassVaries && h.tr.key("on").children(
        h.td.children("On"),
        scenes.map((s, i) => h.td.key(`s${i}`).class(i === rig.preset.scene ? "cur" : "").children(s.bypass[n.id] ? "–" : "●"))
      ),
      rows.map((p) =>
        h.tr.key(p.id).children(
          h.td.children(p.name),
          scenes.map((s, i) => {
            const v = s.params[n.id]?.[p.id]
            return h.td.key(`s${i}`).class(i === rig.preset.scene ? "cur" : "").children(v === undefined ? "" : formatValue(p, v))
          })
        )
      )
    )
  )
}

const SidePanel = (h: H, n: NodeState, rig: RigState, varying: Set<string>) => {
  const info = describeInfo(n.info)
  const desc = rig.catalog.find((c) => c.type === n.type)?.description
  return h.div.class("side-body").children(
    (n.type === "reverb" || n.type === "ambient") && [h.h4.key("h-tail").children("Tail"), TailGraph(h, n)],
    hasTempo(n.type) && [
      h.h4.key("h-echo").children("Echoes"),
      EchoGraph(h, n),
      h.div.key("tap").class("tap-row").children(TapButton(h, n, "big"), h.span.class("hint").children(delayTimeText(n)))
    ],
    (n.type === "nam" || n.type === "ir") && info.length > 0 && [
      h.h4.key("h-info").children(n.type === "nam" ? "Capture" : "Impulse response"),
      h.dl.key("info").class("info").children(info.flatMap(([k, v]) => [h.dt.children(k), h.dd.children(v)]))
    ],
    !["reverb", "ambient", "delay", "nam", "ir"].includes(n.type) && desc && [h.h4.key("h-what").children("What it does"), h.p.key("d").class("hint").children(desc)],
    rig.preset.scenes.length > 1 && [h.h4.key("h-sc").children("Scenes"), SceneTable(h, n, rig, varying)]
  )
}

export const Editor = (h: H, n: NodeState, model: AppModel, rig: RigState) => {
  const io = n.type === "input" || n.type === "output"
  const kind = n.type === "nam" ? "nam" : n.type === "ir" ? "ir" : null
  const file = blockFile(n)
  const asset = assetLabel(n, rig.library)
  const varying = sceneVarying(liveScenes(rig), n.id)
  const knobs = n.params.filter((p) => p.kind === "continuous" && !(hasTempo(n.type) && p.id === "bpm"))
  const switches = n.params.filter((p) => p.kind !== "continuous")
  const menuParam = model.knobMenu?.node === n.id ? n.params.find((p) => p.id === model.knobMenu?.param) : undefined
  const changed = n.params.filter((p) => varying.has(p.id)).length
  const sceneName = rig.preset.scenes[rig.preset.scene]?.name ?? sceneLetter(rig.preset.scene)
  return h.section.class("editor").attr("aria-label", `Edit ${n.id}`).attr("style", `--c:${nodeColor(n)}`).children(
    h.div.class("editor-head").children(
      h.span.class("swatch"),
      h.h2.children(`${blockName(n, rig.catalog)} `, h.span.class("dim").children(n.id)),
      h.span.class("chip").children(rig.catalog.find((c) => c.type === n.type)?.label ?? n.type),
      changed > 0 && h.span.class("chip amber").attr("title", "marked with a dot: these knobs are set per scene")
        .children(`${changed} set per scene · now ${sceneName}`),
      h.div.class("editor-actions").children(
        !io && n.bypassable &&
          h.button.class(`onoff${n.bypass ? "" : " on"}`).attr("aria-pressed", ab(!n.bypass))
            .on("click", M.ToggledBypass({ node: n.id, bypass: !n.bypass })).children(n.bypass ? "Off" : "On"),
        !io && h.button.on("click", M.OpenedSheet({ sheet: "move" })).children("⇄ Move"),
        n.type !== "output" && h.button.on("click", M.OpenedSheet({ sheet: "insert" })).children("+ Add after"),
        !io && h.button.class("danger").on("click", M.PressedRemove({ node: n.id })).children("Remove"),
        h.button.class("icon").attr("aria-label", "Close editor").on("click", M.SelectedNode({ id: null })).children("✕")
      )
    ),
    h.div.class("editor-body").children(
      h.div.class("editor-main").children(
        kind &&
          h.div.class("asset-row").children(
            h.span.class("dim").children(kind === "nam" ? "Capture" : "IR"),
            h.strong.class(asset ? "" : "warn").children(asset ?? "none loaded"),
            h.button.class("primary").on("click", M.OpenedPicker({ node: n.id }))
              .children(kind === "nam" ? "Choose capture…" : "Choose IR…"),
            asset && h.button.class("small").on("click", M.PressedAssign({ node: n.id, item: null })).children("Unload")
          ),
        file &&
          h.div.class("asset-row").children(
            h.span.class("dim").children(file.label),
            h.strong.class(file.name && !file.missing ? "" : "warn").children(
              file.missing ? `${file.name} (file missing)` : file.name ?? "none loaded"
            ),
            h.button.class("primary").on("click", M.OpenedSheet({ sheet: "sfz" })).children("Choose SFZ…")
          ),
        knobs.length > 0 && h.div.class("knobs").children(knobs.map((p) => Knob(h, n, p, model, varying.has(p.id)))),
        switches.length > 0 && h.div.class("switches").children(switches.map((p) => Switch(h, n, p, model))),
        knobs.length > 0 && h.p.class("hint knob-hint").children("Drag a knob up or down (Shift for fine). Tap it for reset and MIDI learn."),
        knobs.length === 0 && switches.length === 0 && h.p.class("hint").children("Nothing to adjust on this block.")
      ),
      h.aside.class("editor-side").children(menuParam ? KnobMenu(h, n, menuParam, model, rig) : SidePanel(h, n, rig, varying))
    )
  )
}

export const RigTab = (h: H, rig: RigState, t: Telemetry | null, model: AppModel) => {
  const sel = model.selected ? rig.graph?.nodes.find((n) => n.id === model.selected) : undefined
  return h.div.class("rig-tab").children(
    Board(h, rig, t, model.selected),
    sel
      ? Editor(h, sel, model, rig)
      : rig.preset.mode === "keys"
      ? h.div.class("board-hint row").children(
        h.p.class("hint").children("Play your MIDI keyboard. Tap a block to edit it; the round switch turns it on and off."),
        h.button.on("click", M.OpenedSheet({ sheet: "insert" })).children("+ Add instrument")
      )
      : h.p.class("hint board-hint").children("Tap a pedal to edit it. The round switch turns it on and off.")
  )
}
