// Stage mode: a screen for playing, not editing. Big scene buttons that say
// what is on, big footswitches, a big TAP and the output level. Nothing here
// opens an editor, so a stray tap can only do what a pedalboard would.
import type { RigState, Telemetry } from "../shared/protocol.ts"
import { dbText, meterPct, sceneLetter } from "./format.ts"
import type { H } from "./model.ts"
import { ab, M } from "./model.ts"
import { blockName, echoMs, liveScenes, sceneColor, sceneSummary, stageSwitches, typeColor } from "./rigInfo.ts"
import { tapNodeOf } from "./rigView.ts"
import { TunerCard } from "./tuner.ts"

// Keyboard (or a USB foot controller that types keys) on the stage screen.
export const STAGE_SWITCH_KEYS = ["1", "2", "3", "4", "5", "6"]
// The stage screen shows (and the keys reach) the first four scenes.
export const STAGE_SCENE_KEYS = ["a", "b", "c", "d"]

export const StageTab = (h: H, rig: RigState, t: Telemetry | null) => {
  const g = rig.graph
  if (!g) return h.p.class("empty").children("Waiting for the engine…")
  const scenes = liveScenes(rig)
  const switches = stageSwitches(g)
  const tap = tapNodeOf(rig)
  const bpm = tap?.params.find((p) => p.id === "bpm")?.value
  const sync = tap?.params.find((p) => p.id === "sync")
  const syncName = sync ? sync.choices?.[Math.round(sync.value ?? 0)] : undefined
  const outs = t?.outputs ?? []
  const outPeak = Math.max(0, ...outs.map((m) => m.peak))
  const over = (t?.output_overs ?? []).some((x) => x > 0)
  return h.div.class("stage").children(
    h.div.class("stage-main").children(
      h.div.class("stage-scenes").attr("role", "group").attr("aria-label", "Scenes").children(
        scenes.slice(0, 4).map((s, i) =>
          h.button.key(`sc${i}`).class(`stage-scene${rig.preset.scene === i ? " on" : ""}`)
            .attr("style", `--c:${sceneColor(i)}`)
            .attr("aria-pressed", ab(rig.preset.scene === i))
            .attr("aria-label", `Scene ${s.name}`)
            .on("click", M.PressedScene({ index: i }))
            .children(
              h.span.class("key").children(sceneLetter(i)),
              h.span.class("stage-scene-name").children(s.name),
              h.ul.children(sceneSummary(s, g, rig).slice(0, 5).map((line, j) => h.li.key(`l${j}`).children(line))),
              h.span.class("bar")
            )
        )
      ),
      h.div.class("stage-switches").attr("role", "group").attr("aria-label", "Footswitches").children(
        switches.map((n, i) =>
          h.button.key(n.id).class(`stage-fs${n.bypass ? "" : " on"}`)
            .attr("style", `--c:${typeColor(n.type)}`)
            .attr("aria-pressed", ab(!n.bypass))
            .attr("aria-label", `${n.bypass ? "Enable" : "Bypass"} ${n.id}`)
            .on("click", M.ToggledBypass({ node: n.id, bypass: !n.bypass }))
            .children(
              h.span.class("key").children(STAGE_SWITCH_KEYS[i] ?? ""),
              h.span.class("led"),
              h.span.class("metal"),
              h.b.children(blockName(n, rig.catalog)),
              h.span.class("fs-id").children(n.id)
            )
        )
      )
    ),
    h.div.class("stage-side").children(
      tap
        ? h.button.class("stage-tap").attr("aria-label", `Tap tempo for ${tap.id}`).on("pointerdown", M.PressedTap({ node: tap.id })).children(
          h.span.class("ring").children(
            h.b.children(bpm !== undefined ? `${Math.round(bpm)}` : "–"),
            h.span.children("TAP · BPM")
          ),
          h.span.class("stage-tap-ms").children(`${syncName && syncName !== "free" ? `${syncName} · ` : ""}${Math.round(echoMs(tap))} ms`)
        )
        : h.div.class("stage-tap none").children(h.span.class("hint").children("No delay or tape echo in this preset")),
      TunerCard(h, t),
      h.div.class(`stage-out${over ? " clip" : ""}`).children(
        h.span.class("stage-out-label").children("OUTPUT"),
        h.span.class("stage-out-track").children(h.b.attr("style", `width:${meterPct(outPeak).toFixed(1)}%`)),
        h.span.class("stage-out-db").children(`${dbText(outPeak)} dBFS${over ? " · OVER" : ""}`),
        t && h.span.class("hint").children(`DSP ${t.load_max_pct.toFixed(0)}% · ${t.xruns} dropout${t.xruns === 1 ? "" : "s"}`)
      ),
      h.p.class("hint stage-keys").children(
        `Keys: ${STAGE_SCENE_KEYS.slice(0, scenes.length).map((k) => k.toUpperCase()).join(" ")} scenes · `,
        `${STAGE_SWITCH_KEYS.slice(0, switches.length).join(" ")} switches · T tap · U tuner · M mute`
      )
    )
  )
}
