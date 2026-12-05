// HTTP surface of the control service.
//
//   GET  /api/state            current RigState (JSON)
//   GET  /api/ws               WebSocket: {type:"state"} on change, {type:"telemetry"} ~20 Hz
//   POST /api/rpc              one Rpc command (JSON) -> {ok, result|error}
//   POST /api/library?kind=nam|ir&name=FILE   raw file upload into the library
//   GET  /tone3000/callback    OAuth redirect target
//   GET  /login?token=...      remote clients: exchange the shared token for a cookie
//   GET  /healthz
//   everything else: the built UI (single-page app)
//
// Security (see README "Remote access"):
//   - binds 127.0.0.1 by default; non-loopback binds require a token file
//   - Host header allowlist (defeats DNS rebinding)
//   - state-changing requests need `X-OpenAMP: 1` (forces a CORS preflight that
//     we never grant, so other websites cannot drive the amp) and, if the
//     browser sends Origin, it must match Host
//   - requests from non-loopback peers need the token (cookie or Bearer)
import { ByteSize, Effect, Layer, Option, Schema, Stream, SubscriptionRef } from "effect"
import { HttpIncomingMessage, HttpRouter, HttpServerRequest, HttpServerResponse, HttpStaticServer } from "effect/http"
import { Socket } from "effect/socket"
import { timingSafeEqual } from "node:crypto"
import * as fs from "node:fs"
import { Rpc } from "../shared/protocol.ts"
import { Config, isLoopbackHost, type ServerConfig } from "./config.ts"
import { EngineClient } from "./engine.ts"
import { Rig, RigError } from "./rig.ts"
import { Tone3000 } from "./tone3000.ts"

const COOKIE = "openamp_token"

const hostName = (host: string) => {
  // "[::1]:8484" -> "::1", "localhost:8484" -> "localhost"
  if (host.startsWith("[")) return host.slice(1, host.indexOf("]"))
  const i = host.lastIndexOf(":")
  return (i > 0 ? host.slice(0, i) : host).toLowerCase()
}

// An unknown peer address is treated as remote (token required), never as local.
const isLoopbackPeer = (addr: string | undefined) =>
  addr !== undefined && (addr === "127.0.0.1" || addr === "::1" || addr === "::ffff:127.0.0.1" || addr.startsWith("127."))

const RPC_MAX_BYTES = 4 * 1024 * 1024

const safeEqual = (a: string, b: string) => {
  const x = Buffer.from(a), y = Buffer.from(b)
  return x.length === y.length && timingSafeEqual(x, y)
}

const cookie = (header: string | undefined, name: string) => {
  for (const part of (header ?? "").split(";")) {
    const [k, ...v] = part.trim().split("=")
    if (k === name) return decodeURIComponent(v.join("="))
  }
  return undefined
}

export interface Guard {
  readonly check: (req: {
    method: string
    url: string
    headers: Readonly<Record<string, string | undefined>>
    peer: string | undefined
  }) => { ok: true } | { ok: false; status: number; message: string }
  readonly token: string | null
}

// The request policy, as a pure function so it is unit-testable.
export const makeGuard = (cfg: ServerConfig, token: string | null): Guard => {
  const allowed = new Set(["localhost", "127.0.0.1", "::1", ...cfg.allowHosts.map((h) => h.toLowerCase())])
  if (!isLoopbackHost(cfg.listen) && cfg.listen !== "0.0.0.0" && cfg.listen !== "::") allowed.add(cfg.listen)
  return {
    token,
    check: ({ headers, method, peer, url }) => {
      const host = headers["host"]
      if (!host || !allowed.has(hostName(host)))
        return { ok: false, status: 421, message: `host '${host ?? ""}' not allowed (add it with --allow-host)` }
      const remote = !isLoopbackPeer(peer)
      if (remote) {
        if (!token) return { ok: false, status: 403, message: "remote access is disabled" }
        const presented = cookie(headers["cookie"], COOKIE) ??
          (headers["authorization"]?.startsWith("Bearer ") ? headers["authorization"].slice(7) : undefined)
        const loggingIn = url.startsWith("/login?")
        if (!loggingIn && (!presented || !safeEqual(presented, token)))
          return { ok: false, status: 401, message: "token required: open /login?token=... once on this device" }
      }
      const mutating = method !== "GET" && method !== "HEAD"
      const ws = (headers["upgrade"] ?? "").toLowerCase() === "websocket"
      const origin = headers["origin"]
      if ((mutating || ws) && origin) {
        let originHost = ""
        try {
          originHost = new URL(origin).host
        } catch {
          // invalid origin -> mismatch
        }
        if (originHost.toLowerCase() !== host.toLowerCase())
          return { ok: false, status: 403, message: "cross-origin request refused" }
      }
      if (mutating && headers["x-openamp"] !== "1")
        return { ok: false, status: 403, message: "missing X-OpenAMP header" }
      return { ok: true }
    }
  }
}

const errorJson = (status: number, error: string) => HttpServerResponse.jsonUnsafe({ ok: false, error }, { status })

export const routes = (guard: Guard) => {
  const SecurityMiddleware = HttpRouter.middleware(
    (app) =>
      Effect.gen(function*() {
        const req = yield* HttpServerRequest.HttpServerRequest
        const verdict = guard.check({
          method: req.method,
          url: req.url,
          headers: req.headers as Record<string, string | undefined>,
          peer: req.remoteAddress._tag === "Some" ? req.remoteAddress.value : undefined
        })
        if (!verdict.ok) return HttpServerResponse.text(verdict.message + "\n", { status: verdict.status })
        const res = yield* app
        return HttpServerResponse.setHeaders(res, {
          "x-content-type-options": "nosniff",
          "referrer-policy": "no-referrer",
          "x-frame-options": "DENY"
        })
      }),
    { global: true }
  )

  const State = HttpRouter.add(
    "GET",
    "/api/state",
    Effect.gen(function*() {
      const rig = yield* Rig
      return HttpServerResponse.jsonUnsafe(yield* SubscriptionRef.get(rig.state))
    })
  )

  const RpcRoute = HttpRouter.add(
    "POST",
    "/api/rpc",
    Effect.gen(function*() {
      const req = yield* HttpServerRequest.HttpServerRequest
      const rig = yield* Rig
      const tone = yield* Tone3000
      // Enforced while streaming (chunked bodies included), not just via Content-Length.
      const text = yield* req.text.pipe(
        Effect.provideService(HttpIncomingMessage.MaxBodySize, ByteSize.bytes(RPC_MAX_BYTES)),
        Effect.orElseSucceed(() => null)
      )
      if (text === null) return errorJson(413, "request too large or unreadable")
      let body: unknown
      try {
        body = JSON.parse(text)
      } catch {
        return errorJson(400, "invalid JSON")
      }
      const decoded = Schema.decodeUnknownExit(Rpc)(body)
      if (decoded._tag === "Failure") return errorJson(400, "invalid command")
      const cmd = decoded.value
      // Reading arbitrary paths on the laptop is for the person at the laptop:
      // remote (token) clients upload files instead.
      if (cmd._tag === "ImportPath" && !isLoopbackPeer(Option.getOrUndefined(req.remoteAddress)))
        return errorJson(403, "importing from a path is only allowed on the laptop itself; upload the file instead")
      const run: Effect.Effect<unknown, RigError> = cmd._tag === "Tone3000Login"
        ? tone.loginUrl
        : cmd._tag === "Tone3000Logout"
        ? tone.logout
        : cmd._tag === "Tone3000Import"
        ? tone.importTone(cmd.toneId)
        : rig.rpc(cmd)
      return yield* run.pipe(
        Effect.map((result) => HttpServerResponse.jsonUnsafe({ ok: true, result: result ?? null })),
        Effect.catch((e: RigError) => Effect.succeed(errorJson(422, e.message)))
      )
    })
  )

  const Upload = HttpRouter.add(
    "POST",
    "/api/library",
    Effect.gen(function*() {
      const req = yield* HttpServerRequest.HttpServerRequest
      const cfg = yield* Config
      const rig = yield* Rig
      const q = new URL(req.url, "http://x").searchParams
      const kind = q.get("kind")
      const name = q.get("name") ?? "upload"
      if (kind !== "nam" && kind !== "ir") return errorJson(400, "kind must be nam or ir")
      const len = Number(req.headers["content-length"] ?? "0")
      if (len > cfg.maxUploadBytes) return errorJson(413, "file too large")
      const buf = yield* req.arrayBuffer.pipe(
        Effect.provideService(HttpIncomingMessage.MaxBodySize, ByteSize.bytes(cfg.maxUploadBytes)),
        Effect.orElseSucceed(() => null)
      )
      if (buf === null) return errorJson(413, "file too large or upload interrupted")
      return yield* rig.importAsset(kind, name, new Uint8Array(buf), { kind: "upload" }).pipe(
        Effect.map((item) => HttpServerResponse.jsonUnsafe({ ok: true, result: item })),
        Effect.catch((e: RigError) => Effect.succeed(errorJson(422, e.message)))
      )
    })
  )

  const Ws = HttpRouter.add(
    "GET",
    "/api/ws",
    Effect.gen(function*() {
      const req = yield* HttpServerRequest.HttpServerRequest
      const rig = yield* Rig
      const engine = yield* EngineClient
      const socket = yield* req.upgrade
      const writer = yield* socket.writer
      const pull = yield* Socket.readerString(socket)
      // Latest state, at most every 40 ms: a steady stream of changes (a long
      // slider drag from another client) can't starve this client, and bursts
      // of changes collapse into one frame.
      const states = Stream.tick("40 millis").pipe(
        Stream.mapEffect(() => SubscriptionRef.get(rig.state)),
        Stream.changesWith((a, b) => a === b),
        Stream.map((state) => JSON.stringify({ type: "state", state }))
      )
      const telemetry = engine.events.pipe(
        Stream.filter((e) => e.event === "telemetry"),
        Stream.map((e) => JSON.stringify({ type: "telemetry", data: e.data }))
      )
      // Send until the client goes away (the reader fails on close).
      yield* Stream.merge(states, telemetry).pipe(
        Stream.runForEach((frame) => writer.write(frame)),
        Effect.raceFirst(Effect.forever(pull)),
        Effect.ignore
      )
      return HttpServerResponse.empty()
    })
  )

  const Callback = HttpRouter.add(
    "GET",
    "/tone3000/callback",
    Effect.gen(function*() {
      const req = yield* HttpServerRequest.HttpServerRequest
      const tone = yield* Tone3000
      const q = new URL(req.url, "http://x").searchParams
      const page = (title: string, body: string) =>
        HttpServerResponse.html(
          `<!doctype html><meta charset="utf-8"><meta name="viewport" content="width=device-width"><title>${title}</title>` +
            `<body style="font:18px system-ui;background:#111;color:#eee;padding:2em">` +
            `<h1>${title}</h1><p>${body}</p><p><a style="color:#8cf" href="/#library">Back to OpenAmp</a></p>` +
            `<p style="opacity:.6">Powered by <a style="color:#8cf" href="https://www.tone3000.com">TONE3000</a></p>`
        )
      const esc = (s: string) => s.replace(/[&<>"']/g, (c) => `&#${c.charCodeAt(0)};`)
      return yield* tone.callback(q).pipe(
        Effect.map((r) => page("Imported", r.imported.length ? esc(r.imported.join(", ")) : "Connected to TONE3000.")),
        Effect.catch((e: RigError) => Effect.succeed(page("TONE3000 import failed", esc(e.message))))
      )
    })
  )

  const Login = HttpRouter.add(
    "GET",
    "/login",
    Effect.gen(function*() {
      const req = yield* HttpServerRequest.HttpServerRequest
      const t = new URL(req.url, "http://x").searchParams.get("token") ?? ""
      if (!guard.token || !safeEqual(t, guard.token)) return HttpServerResponse.text("bad token\n", { status: 401 })
      return HttpServerResponse.redirect("/", {
        headers: {
          "set-cookie": `${COOKIE}=${encodeURIComponent(t)}; Path=/; HttpOnly; SameSite=Lax; Max-Age=31536000`
        }
      })
    })
  )

  const Health = HttpRouter.add("GET", "/healthz", HttpServerResponse.text("ok\n"))

  return Layer.mergeAll(State, RpcRoute, Upload, Ws, Callback, Login, Health, SecurityMiddleware)
}

// The page itself is always sent fresh (no-store, no validator). The static
// server's ETag is size + mtime, and every file in the Nix store has mtime 1,
// so a rebuilt index.html of the same length looked unchanged: browsers kept
// the old page, which asks for the old build's (now missing) scripts and
// renders blank. The scripts and styles it loads are content-hashed, so the
// static server's revalidation is right for them.
const indexPage = (dir: string) =>
  Effect.sync(() =>
    HttpServerResponse.text(fs.readFileSync(`${dir}/index.html`, "utf8"), {
      contentType: "text/html; charset=utf-8",
      headers: { "cache-control": "no-store" }
    })
  )

export const staticUi = (dir: string) =>
  fs.existsSync(dir)
    ? Layer.mergeAll(
      HttpRouter.add("GET", "/", indexPage(dir)),
      HttpRouter.add("GET", "/index.html", indexPage(dir)),
      HttpStaticServer.layer({ root: dir, spa: true, cacheControl: "no-cache" })
    )
    : HttpRouter.add(
      "GET",
      "/",
      HttpServerResponse.text(`UI not built (expected ${dir}); run 'npm run build' in web/\n`, { status: 503 })
    )

export const readToken = (file: string | null) => {
  if (!file) return null
  const t = fs.readFileSync(file, "utf8").trim()
  if (t.length < 16) throw new Error(`token in ${file} is too short (need >= 16 characters)`)
  return t
}
