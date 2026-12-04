// The capture / IR picker: search, filters, captures grouped by amp, and a
// detail pane that explains the capture and loads it (with a cab IR for an
// amp-only capture, or with the Cabinet IR switched off for a full-rig one).
import type { LibraryItem, NodeState, RigState } from "../shared/protocol.ts"
import { assetPath, describeInfo } from "./format.ts"
import type { H, Picker } from "./model.ts"
import { ab, M } from "./model.ts"
import type { PickFilter } from "./rigInfo.ts"
import {
  calibrationDb,
  captureOf,
  filterCount,
  filterItems,
  GEAR_LABEL,
  groupItems,
  initials,
  PICK_FILTERS,
  rankIrs,
  signedDb,
  typeColor
} from "./rigInfo.ts"

const FILTER_LABEL: Record<PickFilter, string> = {
  all: "All",
  amp_cab: "Amp + cab",
  amp: "Amp only",
  pedal: "Pedals",
  favourite: "★ Favourites"
}

// The Cabinet IR block that follows an amp block (or the only one).
export const cabAfter = (rig: RigState, ampId: string): NodeState | undefined => {
  const nodes = rig.graph?.nodes ?? []
  const i = nodes.findIndex((n) => n.id === ampId)
  return nodes.slice(i + 1).find((n) => n.type === "ir") ?? nodes.find((n) => n.type === "ir")
}

export interface PickPlan {
  readonly assets: Array<{ node: string; item: string | null }>
  readonly bypass: Array<{ node: string; bypass: boolean }>
  readonly label: string
}

// What "Load" will do for the current choice.
export const pickPlan = (rig: RigState, p: Picker): PickPlan | null => {
  const node = rig.graph?.nodes.find((n) => n.id === p.node)
  const item = rig.library.find((i) => i.id === p.item)
  if (!node || !item) return null
  const assets = [{ node: node.id, item: item.id }]
  const bypass: Array<{ node: string; bypass: boolean }> = []
  if (node.type !== "nam") return { assets, bypass, label: "Load IR" }
  const gear = captureOf(item).gear
  const cab = cabAfter(rig, node.id)
  if (cab && gear === "amp") {
    const ir = rig.library.find((i) => i.id === p.ir)
    if (ir) {
      assets.push({ node: cab.id, item: ir.id })
      if (cab.bypass) bypass.push({ node: cab.id, bypass: false })
      return { assets, bypass, label: "Load amp + cab IR" }
    }
    // "No IR": the amp plays without a cab, so a cab still on goes off.
    if (!cab.bypass) {
      bypass.push({ node: cab.id, bypass: true })
      return { assets, bypass, label: "Load amp · Cab IR off" }
    }
    return { assets, bypass, label: "Load amp (no cab)" }
  }
  if (cab && (gear === "amp_cab" || gear === "pedal_amp") && !cab.bypass) {
    bypass.push({ node: cab.id, bypass: true })
    return { assets, bypass, label: "Load · Cab IR off" }
  }
  return { assets, bypass, label: "Load capture" }
}

const Row = (h: H, i: LibraryItem, p: Picker, loaded: string | null, iface: number) => {
  const c = captureOf(i)
  const cal = calibrationDb(c, iface)
  const sub = i.kind === "nam"
    ? [c.tone, GEAR_LABEL[c.gear], cal !== null && Math.abs(cal) >= 0.05 ? `${signedDb(cal)} cal` : null].filter(Boolean).join(" · ")
    : [(i.info as { length_ms?: number })?.length_ms ? `${(i.info as { length_ms: number }).length_ms} ms` : null, (i.info as { channels?: number })?.channels === 2 ? "stereo" : "mono"]
      .filter(Boolean).join(" · ")
  const sel = p.item === i.id
  return h.div.key(i.id).class(`pick-row${sel ? " sel" : ""}`).children(
    h.button.class("pick-main").attr("aria-pressed", ab(sel)).attr("aria-label", i.name)
      .on("click", M.PressedPickItem({ id: i.id })).children(
        h.span.class("av").attr("style", `--c:${typeColor(c.gear === "pedal" ? "drive" : i.kind === "ir" ? "ir" : "nam")}`).children(initials(i)),
        h.span.class("pick-text").children(
          h.b.children(i.name, loaded === i.file ? h.span.class("loaded").children(" ● loaded") : null),
          h.span.children(sub)
        )
      ),
    h.button.class(`star${i.favourite ? " on" : ""}`)
      .attr("aria-label", `${i.favourite ? "Unfavourite" : "Favourite"} ${i.name}`)
      .attr("aria-pressed", ab(i.favourite === true))
      .on("click", M.PressedFavourite({ id: i.id, on: !i.favourite })).children(i.favourite ? "★" : "☆")
  )
}

const Detail = (h: H, rig: RigState, p: Picker, node: NodeState, iface: number) => {
  const item = rig.library.find((i) => i.id === p.item)
  if (!item)
    return h.div.class("pick-detail empty").children(
      h.p.class("hint").children(node.type === "nam" ? "Choose a capture on the left." : "Choose an IR on the left.")
    )
  const c = captureOf(item)
  const cal = calibrationDb(c, iface)
  const cab = node.type === "nam" ? cabAfter(rig, node.id) : undefined
  const plan = pickPlan(rig, p)
  const rows: Array<[string, string]> = []
  if (item.kind === "nam") {
    if (c.levelDbu !== null) rows.push(["Captured at", `${c.levelDbu.toFixed(1)} dBu (your interface: ${iface.toFixed(1)} dBu)`])
    if (cal !== null) rows.push(["Calibration", Math.abs(cal) < 0.05 ? "none needed" : `${signedDb(cal)}, so it breaks up like the real amp`])
    else rows.push(["Calibration", "no level in the file: set Input by ear"])
    if (c.loudnessDb !== null) rows.push(["Loudness", `${c.loudnessDb.toFixed(1)} dB (levelled to the others)`])
    if (c.family) rows.push(["Model", c.family])
  } else rows.push(...describeInfo(item.info))
  const src = item.source
  if (src.kind === "tone3000") rows.push(["From", `${src.title}${src.creator ? ` by ${src.creator}` : ""} · ${src.license}`])
  // Every IR, best name matches first (the list scrolls).
  const irs = rankIrs(rig.library.filter((i) => i.kind === "ir"), item)
  return h.div.class("pick-detail").children(
    h.div.class("badges").children(
      item.kind === "nam" && h.span.class(`badge ${c.gear === "amp" ? "b" : "g"}`).children(GEAR_LABEL[c.gear].toUpperCase()),
      c.family && h.span.class("badge").children(c.family.startsWith("A2") ? "A2" : c.family),
      cal !== null && Math.abs(cal) >= 0.05 && h.span.class("badge y").children(`${signedDb(cal)} CAL`)
    ),
    h.h3.children(item.name),
    h.p.class("by").children([c.make, c.modeledBy && `captured by ${c.modeledBy}`, c.tone && `tone: ${c.tone}`].filter(Boolean).join(" · ") || item.kind.toUpperCase()),
    h.dl.class("info").children(rows.flatMap(([k, v]) => [h.dt.children(k), h.dd.children(v)])),
    cab && c.gear === "amp" &&
      h.div.class("callout").children(
        h.b.children("This capture has no cab."),
        ` Pick an IR for ${cab.id}:`,
        h.div.class("irs").attr("role", "group").attr("aria-label", "Cab IR").children(
          irs.map((ir) =>
            h.button.key(ir.id).class(`ir${p.ir === ir.id ? " on" : ""}`).attr("aria-pressed", ab(p.ir === ir.id))
              .on("click", M.PressedPickIr({ id: ir.id })).children(`${p.ir === ir.id ? "◉" : "○"} ${ir.name}`)
          ),
          h.button.key("none").class(`ir${p.ir === null ? " on" : ""}`).attr("aria-pressed", ab(p.ir === null))
            .on("click", M.PressedPickIr({ id: null })).children(`${p.ir === null ? "◉" : "○"} No IR (I'll add a cab later)`)
        )
      ),
    cab && (c.gear === "amp_cab" || c.gear === "pedal_amp") && !cab.bypass &&
      h.div.class("callout").children(h.b.children("This capture includes the cab,"), ` so loading it switches ${cab.id} off.`),
    c.gear === "pedal" && h.div.class("callout").children(h.b.children("Pedal capture:"), " best in a block before the amp, with its own output level."),
    h.div.class("pick-actions").children(
      h.button.on("click", M.OpenedSheet({ sheet: null })).children("Cancel"),
      plan && h.button.class("primary").on("click", M.PressedPickLoad()).children(plan.label)
    )
  )
}

export const PickerSheet = (h: H, rig: RigState, p: Picker) => {
  const node = rig.graph?.nodes.find((n) => n.id === p.node)
  if (!node) return h.p.class("hint").children("That block is gone.")
  const kind = node.type === "ir" ? "ir" : "nam"
  const all = rig.library.filter((i) => i.kind === kind)
  const shown = filterItems(all, p.query, p.filter)
  const loaded = assetPath(node)
  const iface = node.params.find((x) => x.id === "interface_dbu")?.value ?? 12.5
  const filters = kind === "nam" ? PICK_FILTERS : (["all", "favourite"] as const)
  return h.div.class("picker").children(
    h.div.class("pick-list").children(
      h.input.class("search").attrs({
        type: "search",
        placeholder: kind === "nam" ? `Search ${all.length} captures — try "AC30" or "pedal"` : `Search ${all.length} IRs`,
        "aria-label": kind === "nam" ? "Search captures" : "Search IRs"
      }).value(p.query).on("input", ({ value }) => M.UpdatedPickQuery({ query: value })),
      h.div.class("chips").attr("role", "group").attr("aria-label", "Filter").children(
        filters.map((f) =>
          h.button.key(f).class(`chip${p.filter === f ? " on" : ""}`).attr("aria-pressed", ab(p.filter === f))
            .on("click", M.PressedPickFilter({ filter: f }))
            .children(`${FILTER_LABEL[f]}${f === "favourite" ? "" : ` ${filterCount(all, f)}`}`)
        )
      ),
      h.div.class("pick-scroll").children(
        all.length === 0
          ? h.p.class("hint").children(`No ${kind === "nam" ? "captures" : "IRs"} yet: add some on the Library tab.`)
          : shown.length === 0
          ? h.p.class("hint").children("Nothing matches.")
          : groupItems(shown).map((g) =>
            h.div.key(g.group).class("grp").children(
              h.div.class("grp-name").children(g.group),
              g.items.map((i) => Row(h, i, p, loaded, iface))
            )
          )
      )
    ),
    Detail(h, rig, p, node, iface)
  )
}
