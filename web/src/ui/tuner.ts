// The tuner: note, cents needle and Hz while the engine listens to the input
// (the output is muted meanwhile). Shown as a card on the stage screen and as a
// strip under the top bar elsewhere.
import type { Telemetry, TunerReading } from "../shared/protocol.ts"
import type { H } from "./model.ts"
import { M } from "./model.ts"

// Within this many cents a note counts as in tune.
export const IN_TUNE_CENTS = 3

export const tunerState = (t: TunerReading | null | undefined) => {
  if (!t) return { kind: "off" as const }
  if (!(t.hz > 0) || t.note === undefined || t.cents === undefined) return { kind: "listening" as const, level: t.level_db }
  const cents = t.cents
  return {
    kind: "note" as const,
    note: t.note,
    octave: t.octave ?? 0,
    cents,
    hz: t.hz,
    inTune: Math.abs(cents) <= IN_TUNE_CENTS,
    // Needle position 0..100 % across -50..+50 cents.
    needle: Math.max(0, Math.min(100, 50 + cents))
  }
}

// Whole cents, signed; a reading that rounds to 0 shows as "0", never "−0".
const centsText = (cents: number, minus = "−") => {
  const r = Math.round(cents)
  return r === 0 ? "0" : `${r > 0 ? "+" : minus}${Math.abs(r)}`
}

const Needle = (h: H, s: ReturnType<typeof tunerState>) =>
  h.div.class("tuner-scale").attr("role", "img").attr("aria-label", s.kind === "note" ? `${centsText(s.cents, "-")} cents` : "no note").children(
    h.span.class("tuner-zone"),
    [-40, -20, 0, 20, 40].map((c) => h.span.key(`t${c}`).class(`tick${c === 0 ? " zero" : ""}`).attr("style", `left:${50 + c}%`)),
    s.kind === "note" && h.span.class("tuner-needle").attr("style", `left:${s.needle.toFixed(1)}%`)
  )

export const TunerCard = (h: H, t: Telemetry | null) => {
  const s = tunerState(t?.tuner)
  if (s.kind === "off")
    return h.button.class("tuner-card off").on("click", M.PressedTuner({ on: true })).children(
      h.span.class("tuner-title").children("TUNER"),
      h.span.class("tuner-big").children("♮"),
      h.span.class("hint").children("Tap to tune · mutes the output")
    )
  return h.div.class(`tuner-card on${s.kind === "note" && s.inTune ? " in-tune" : ""}`).attr("role", "status").attr("aria-label", "Tuner").children(
    h.div.class("tuner-head").children(
      h.span.class("tuner-title").children("TUNER · OUTPUT MUTED"),
      h.button.class("small").on("click", M.PressedTuner({ on: false })).children("Done")
    ),
    s.kind === "note"
      ? h.div.class("tuner-note").children(s.note.replace("#", "♯"), h.sub.children(String(s.octave)))
      : h.div.class("tuner-note dim").children("–"),
    Needle(h, s),
    h.div.class("tuner-read").children(
      s.kind === "note"
        ? `${centsText(s.cents)} cents · ${s.hz.toFixed(1)} Hz${s.inTune ? " · in tune" : ""}`
        : "Play a single string…"
    )
  )
}

export const TunerStrip = (h: H, t: Telemetry | null) => {
  const s = tunerState(t?.tuner)
  if (s.kind === "off") return null
  return h.div.class(`tuner-strip${s.kind === "note" && s.inTune ? " in-tune" : ""}`).attr("role", "status").attr("aria-label", "Tuner").children(
    h.span.class("tuner-title").children("TUNER"),
    h.span.class("tuner-note").children(s.kind === "note" ? `${s.note.replace("#", "♯")}${s.octave}` : "–"),
    Needle(h, s),
    h.span.class("tuner-read").children(s.kind === "note" ? `${centsText(s.cents)}¢ · ${s.hz.toFixed(1)} Hz` : "play a string…"),
    h.span.class("hint").children("output muted"),
    h.button.class("small").on("click", M.PressedTuner({ on: false })).children("Done")
  )
}
