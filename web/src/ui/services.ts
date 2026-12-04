// Browser-side I/O: one WebSocket to the control service (state + telemetry),
// and JSON commands over fetch. Components never touch these directly: they
// watch the stream queries and issue Commands.
import { Context, Effect, Layer, PubSub, Schema, Stream, SubscriptionRef } from "effect"
import { Command, Query } from "effect/ui"
import { AssetKind, LibraryItem, RigState, Rpc, ServerFrame, Telemetry } from "../shared/protocol.ts"

export class RpcError extends Schema.TaggedError<RpcError>()("RpcError", { message: Schema.String }) {}

const headers = { "content-type": "application/json", "x-openamp": "1" }

const parseResponse = (r: Response) =>
  Effect.tryPromise({
    try: async () => {
      const body = (await r.json().catch(() => null)) as { ok?: boolean; result?: unknown; error?: string } | null
      if (!body) throw new Error(`HTTP ${r.status}`)
      if (!body.ok) throw new Error(body.error ?? `HTTP ${r.status}`)
      return body.result
    },
    catch: (e) => new RpcError({ message: (e as Error).message })
  })

export class Api extends Context.Service<Api, {
  readonly rpc: (req: Rpc) => Effect.Effect<unknown, RpcError>
  readonly upload: (kind: AssetKind, file: File) => Effect.Effect<LibraryItem, RpcError>
}>()("openamp/Api") {
  static readonly layerFetch = Layer.succeed(Api, {
    rpc: (req) =>
      Effect.tryPromise({
        try: (signal) => fetch("/api/rpc", { method: "POST", headers, body: JSON.stringify(req), signal }),
        catch: () => new RpcError({ message: "control service unreachable" })
      }).pipe(Effect.flatMap(parseResponse)),
    upload: (kind, file) =>
      Effect.tryPromise({
        try: (signal) =>
          fetch(`/api/library?kind=${kind}&name=${encodeURIComponent(file.name)}`, {
            method: "POST",
            headers: { "x-openamp": "1", "content-type": "application/octet-stream" },
            body: file,
            signal
          }),
        catch: () => new RpcError({ message: "upload failed: control service unreachable" })
      }).pipe(Effect.flatMap(parseResponse), Effect.map((x) => x as LibraryItem))
  })
}

// The one WebSocket. Reconnects with backoff; `connected` drives the banner.
export class Live extends Context.Service<Live, {
  readonly state: Stream.Stream<RigState>
  readonly telemetry: Stream.Stream<Telemetry>
  readonly connected: Stream.Stream<boolean>
}>()("openamp/Live") {
  static readonly layerWebSocket = Layer.effect(
    Live,
    Effect.gen(function*() {
      const latest = yield* SubscriptionRef.make<RigState | null>(null)
      const connected = yield* SubscriptionRef.make(false)
      const telemetry = yield* PubSub.sliding<Telemetry>(4)
      const decode = Schema.decodeUnknownOption(ServerFrame)
      let ws: WebSocket | null = null
      let stopped = false
      let delay = 250
      const open = () => {
        if (stopped) return
        const url = `${location.protocol === "https:" ? "wss" : "ws"}://${location.host}/api/ws`
        ws = new WebSocket(url)
        ws.onopen = () => {
          delay = 250
          Effect.runSync(SubscriptionRef.set(connected, true))
        }
        ws.onmessage = (ev) => {
          let raw: unknown
          try {
            raw = JSON.parse(String(ev.data))
          } catch {
            return
          }
          const frame = decode(raw)
          if (frame._tag === "None") return
          if (frame.value.type === "state") Effect.runSync(SubscriptionRef.set(latest, frame.value.state))
          else PubSub.publishUnsafe(telemetry, frame.value.data)
        }
        ws.onclose = () => {
          Effect.runSync(SubscriptionRef.set(connected, false))
          if (!stopped) setTimeout(open, delay)
          delay = Math.min(delay * 2, 4000)
        }
      }
      open()
      yield* Effect.addFinalizer(() =>
        Effect.sync(() => {
          stopped = true
          ws?.close()
        })
      )
      return Live.of({
        state: SubscriptionRef.changes(latest).pipe(Stream.filter((s): s is RigState => s !== null)),
        telemetry: Stream.fromPubSub(telemetry),
        connected: SubscriptionRef.changes(connected)
      })
    })
  )
}

export class RigQuery extends Query.StreamService<RigQuery>()("openamp/Rig", { args: {}, success: RigState }) {
  static readonly layer = this.toLayer(Effect.gen(function*() {
    const live = yield* Live
    return () => live.state
  }))
}

export class TelemetryQuery extends Query.StreamService<TelemetryQuery>()("openamp/Telemetry", {
  args: {},
  success: Telemetry
}) {
  static readonly layer = this.toLayer(Effect.gen(function*() {
    const live = yield* Live
    return () => live.telemetry
  }))
}

export class ConnectionQuery extends Query.StreamService<ConnectionQuery>()("openamp/Connection", {
  args: {},
  success: Schema.Boolean
}) {
  static readonly layer = this.toLayer(Effect.gen(function*() {
    const live = yield* Live
    return () => live.connected
  }))
}

// Shared by every control: callers map its result with Command.match.
export class SendRpc extends Command.Service<SendRpc>()("openamp/SendRpc", {
  args: { req: Rpc },
  success: Schema.Unknown,
  error: RpcError
}) {
  static readonly layer = this.toLayer(Effect.gen(function*() {
    const api = yield* Api
    return ({ req }) => api.rpc(req)
  }))
}

export class UploadAsset extends Command.Service<UploadAsset>()("openamp/UploadAsset", {
  args: { kind: AssetKind, file: Schema.instanceOf(File) },
  success: LibraryItem,
  error: RpcError
}) {
  static readonly layer = this.toLayer(Effect.gen(function*() {
    const api = yield* Api
    return ({ file, kind }) => api.upload(kind, file)
  }))
}

// Browser-only side effects, as Commands so update stays pure.
export const Navigate = Command.make(
  "openamp/Navigate",
  { args: { url: Schema.String } },
  ({ url }) =>
    Effect.sync(() => {
      location.href = url
    })
)

export const ToggleFullscreen = Command.make("openamp/ToggleFullscreen", { args: {} }, () =>
  Effect.promise(async () => {
    if (document.fullscreenElement) await document.exitFullscreen().catch(() => undefined)
    else await document.documentElement.requestFullscreen({ navigationUI: "hide" }).catch(() => undefined)
  }))

export const LiveLayers = Layer.mergeAll(RigQuery.layer, TelemetryQuery.layer, ConnectionQuery.layer)
export const CommandLayers = Layer.mergeAll(SendRpc.layer, UploadAsset.layer)
