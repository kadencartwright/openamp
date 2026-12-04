// Client for the engine's control socket (NDJSON over a Unix socket).
//
// Requests carry an id and get exactly one response; the engine also pushes
// events (telemetry, graph changes, MIDI). The client reconnects forever, so
// the control service and UI keep working across engine restarts.
import { Context, Deferred, Effect, Layer, PubSub, Schema, Stream, SubscriptionRef } from "effect"
import * as net from "node:net"
import { Config } from "./config.ts"

export class EngineError extends Schema.TaggedError<EngineError>()("EngineError", {
  message: Schema.String
}) {}

export interface EngineEvent {
  readonly event: string
  readonly data: unknown
}

export interface EngineLink {
  readonly connected: boolean
  readonly error: string | null
}

export interface EngineClientShape {
  readonly call: (cmd: string, args?: Record<string, unknown>) => Effect.Effect<unknown, EngineError>
  // Every event the engine pushes, plus {event: "connected"} after each (re)connect.
  readonly events: Stream.Stream<EngineEvent>
  readonly link: SubscriptionRef.SubscriptionRef<EngineLink>
}

export class EngineClient extends Context.Service<EngineClient, EngineClientShape>()("openamp/EngineClient") {}

const REQUEST_TIMEOUT_MS = 30_000 // model/IR loads run on the engine's worker

export const makeEngineClient = (socketPath: string, telemetryHz: number) =>
  Effect.gen(function*() {
    const events = yield* PubSub.unbounded<EngineEvent>()
    const link = yield* SubscriptionRef.make<EngineLink>({ connected: false, error: "connecting" })
    let sock: net.Socket | null = null
    let nextId = 1
    const pending = new Map<number, (r: { ok: boolean; result?: unknown; error?: string }) => void>()

    const failAll = (why: string) => {
      for (const resolve of pending.values()) resolve({ ok: false, error: why })
      pending.clear()
    }

    const send = (s: net.Socket, msg: unknown) => s.write(JSON.stringify(msg) + "\n")

    const call = (cmd: string, args: Record<string, unknown> = {}) =>
      Effect.callback<unknown, EngineError>((resume) => {
        const s = sock
        if (!s) {
          resume(Effect.fail(new EngineError({ message: "engine not connected" })))
          return
        }
        const id = nextId++
        const timer = setTimeout(() => {
          pending.delete(id)
          resume(Effect.fail(new EngineError({ message: `engine did not answer '${cmd}'` })))
        }, REQUEST_TIMEOUT_MS)
        pending.set(id, (r) => {
          clearTimeout(timer)
          pending.delete(id)
          resume(r.ok ? Effect.succeed(r.result) : Effect.fail(new EngineError({ message: r.error ?? "engine error" })))
        })
        send(s, { ...args, id, cmd })
        return Effect.sync(() => {
          clearTimeout(timer)
          pending.delete(id)
        })
      })

    // One connection attempt; resolves when the connection closes.
    const session = Effect.gen(function*() {
      const closed = yield* Deferred.make<string>()
      const s = yield* Effect.callback<net.Socket, EngineError>((resume) => {
        const c = net.createConnection(socketPath)
        const onError = (e: Error) => resume(Effect.fail(new EngineError({ message: e.message })))
        c.once("error", onError)
        c.once("connect", () => {
          c.off("error", onError)
          resume(Effect.succeed(c))
        })
      })
      let buf = ""
      s.setEncoding("utf8")
      s.on("data", (chunk: string) => {
        buf += chunk
        let nl: number
        while ((nl = buf.indexOf("\n")) >= 0) {
          const line = buf.slice(0, nl)
          buf = buf.slice(nl + 1)
          if (!line.trim()) continue
          let msg: any
          try {
            msg = JSON.parse(line)
          } catch {
            continue
          }
          if (typeof msg.event === "string") PubSub.publishUnsafe(events, { event: msg.event, data: msg.data })
          else if (typeof msg.id === "number") pending.get(msg.id)?.(msg)
        }
      })
      s.on("error", (e) => Deferred.doneUnsafe(closed, Effect.succeed(e.message)))
      s.on("close", () => Deferred.doneUnsafe(closed, Effect.succeed("engine closed the connection")))
      sock = s
      send(s, { id: 0, cmd: "subscribe", telemetry_hz: telemetryHz, midi: true })
      yield* SubscriptionRef.set(link, { connected: true, error: null })
      yield* PubSub.publish(events, { event: "connected", data: null })
      yield* Effect.logInfo(`connected to engine at ${socketPath}`)
      const why = yield* Deferred.await(closed)
      sock = null
      s.destroy()
      failAll(why)
      yield* SubscriptionRef.set(link, { connected: false, error: why })
      yield* PubSub.publish(events, { event: "disconnected", data: why })
      yield* Effect.logWarning(`engine connection lost: ${why}`)
    })

    yield* session.pipe(
      Effect.catch((e: EngineError) => SubscriptionRef.set(link, { connected: false, error: e.message })),
      Effect.andThen(Effect.sleep("1 second")),
      Effect.forever,
      Effect.forkScoped
    )
    yield* Effect.addFinalizer(() =>
      Effect.sync(() => {
        sock?.destroy()
        failAll("shutting down")
      })
    )

    return EngineClient.of({ call, events: Stream.fromPubSub(events), link })
  })

export const EngineClientLive = Layer.effect(
  EngineClient,
  Effect.gen(function*() {
    const cfg = yield* Config
    return yield* makeEngineClient(cfg.engineSocket, cfg.telemetryHz)
  })
)
