import { Effect, Layer } from "effect"
import { describe, expect, it } from "vitest"
import { Config, parseArgs, type ServerConfig } from "../src/server/config.ts"
import * as NodeHttpServer from "@effect/platform-node/NodeHttpServer"
import { HttpRouter } from "effect/http"
import { makeGuard, staticUi } from "../src/server/http.ts"
import { resolveTemplate, Rig, type RigShape, templateScenes } from "../src/server/rig.ts"
import { makeTone3000, pkcePair } from "../src/server/tone3000.ts"
import { createHash } from "node:crypto"
import * as fs from "node:fs"
import * as os from "node:os"
import * as path from "node:path"

const base = parseArgs(["--state-dir", "/tmp/x", "--engine-socket", "/tmp/e.sock"], {})
const TOKEN = "0123456789abcdef0123"

const req = (over: Partial<Parameters<ReturnType<typeof makeGuard>["check"]>[0]> & { h?: Record<string, string> }) => ({
  method: over.method ?? "GET",
  url: over.url ?? "/api/state",
  peer: "peer" in over ? over.peer : "127.0.0.1",
  headers: { host: "localhost:8484", ...over.h }
})

describe("config", () => {
  it("defaults to loopback only", () => {
    expect(base.listen).toBe("127.0.0.1")
    expect(base.port).toBe(8484)
    expect(base.tokenFile).toBeNull()
  })
  it("refuses a public bind without a token", () => {
    expect(() => parseArgs(["--listen", "0.0.0.0"], {})).toThrow(/token-file/)
    expect(parseArgs(["--listen", "0.0.0.0", "--token-file", "/t"], {}).listen).toBe("0.0.0.0")
  })
  it("looks for SFZ instruments in ~/Music/sfz unless told otherwise", () => {
    expect(base.sfzDirs).toEqual([path.join(os.homedir(), "Music", "sfz")])
    expect(parseArgs(["--sfz-dir", "~/a", "--sfz-dir", "/b"], {}).sfzDirs).toEqual([path.join(os.homedir(), "a"), "/b"])
  })
  it("rejects unknown options", () => {
    expect(() => parseArgs(["--lisen", "x"], {})).toThrow(/unknown option/)
  })
})

describe("request guard", () => {
  const local = makeGuard(base, null)
  const remote = makeGuard({ ...base, listen: "0.0.0.0", allowHosts: ["z16.lan"] }, TOKEN)

  it("allows local reads", () => {
    expect(local.check(req({}))).toEqual({ ok: true })
    expect(local.check(req({ h: { host: "127.0.0.1:8484" } }))).toEqual({ ok: true })
    expect(local.check(req({ h: { host: "[::1]:8484" } }))).toEqual({ ok: true })
  })
  it("blocks DNS rebinding (foreign Host)", () => {
    expect(local.check(req({ h: { host: "attacker.example:8484" } }))).toMatchObject({ ok: false, status: 421 })
  })
  it("requires the custom header on writes (CSRF)", () => {
    expect(local.check(req({ method: "POST", url: "/api/rpc" }))).toMatchObject({ ok: false, status: 403 })
    expect(local.check(req({ method: "POST", url: "/api/rpc", h: { "x-openamp": "1" } }))).toEqual({ ok: true })
  })
  it("rejects cross-origin writes and WebSockets", () => {
    expect(
      local.check(req({ method: "POST", h: { "x-openamp": "1", origin: "http://evil.example" } }))
    ).toMatchObject({ ok: false, status: 403 })
    expect(local.check(req({ h: { upgrade: "websocket", origin: "http://evil.example" } }))).toMatchObject({ ok: false })
    expect(local.check(req({ h: { upgrade: "websocket", origin: "http://localhost:8484" } }))).toEqual({ ok: true })
  })
  it("refuses remote peers when no token is configured", () => {
    expect(local.check(req({ peer: "192.168.1.20" }))).toMatchObject({ ok: false, status: 403 })
  })
  it("treats an unknown peer address as remote", () => {
    expect(local.check(req({ peer: undefined }))).toMatchObject({ ok: false, status: 403 })
    expect(remote.check(req({ peer: undefined, h: { host: "z16.lan:8484" } }))).toMatchObject({ ok: false, status: 401 })
  })
  it("requires the token from remote peers", () => {
    const h = { host: "z16.lan:8484" }
    expect(remote.check(req({ peer: "192.168.1.20", h }))).toMatchObject({ ok: false, status: 401 })
    expect(remote.check(req({ peer: "192.168.1.20", h: { ...h, cookie: `a=b; openamp_token=${TOKEN}` } }))).toEqual({ ok: true })
    expect(remote.check(req({ peer: "192.168.1.20", h: { ...h, authorization: `Bearer ${TOKEN}` } }))).toEqual({ ok: true })
    expect(remote.check(req({ peer: "192.168.1.20", h: { ...h, authorization: "Bearer wrong" } }))).toMatchObject({ ok: false })
    expect(remote.check(req({ peer: "192.168.1.20", url: "/login?token=x", h }))).toEqual({ ok: true })
    // loopback still works without a token
    expect(remote.check(req({}))).toEqual({ ok: true })
  })
})

describe("templates", () => {
  it("expands env vars, resolves relative paths and drops unresolved assets", () => {
    const g = resolveTemplate(
      {
        nodes: [
          { id: "a", type: "nam", asset: { path: "${MODEL}" } },
          { id: "b", type: "nam", asset: { path: "${MISSING}" } },
          { id: "c", type: "ir", asset: { path: "irs/cab.wav", max_ms: 200 } },
          { id: "d", type: "gain" }
        ],
        edges: []
      },
      "/graphs",
      { MODEL: "/m/x.nam" }
    )
    expect(g.nodes.map((n) => n.asset)).toEqual([
      { path: "/m/x.nam" },
      null,
      { path: "/graphs/irs/cab.wav", max_ms: 200 },
      undefined
    ])
  })
})

describe("TONE3000 PKCE", () => {
  it("derives an S256 challenge", () => {
    const { challenge, verifier } = pkcePair()
    expect(verifier).toMatch(/^[A-Za-z0-9_-]{43}$/)
    expect(challenge).toBe(createHash("sha256").update(verifier).digest("base64url"))
  })
})

describe("TONE3000 downloads", () => {
  it("sends the token only to tone3000.com and never downloads over plain http", async () => {
    const stateDir = fs.mkdtempSync(path.join(os.tmpdir(), "oa-t3k-"))
    fs.writeFileSync(
      path.join(stateDir, "tone3000.json"),
      JSON.stringify({ access_token: "secret-token", refresh_token: null, expires_at: Date.now() + 3600e3 })
    )
    const imported: Array<string> = []
    const fakeRig = {
      setTone3000: () => Effect.void,
      notify: () => Effect.void,
      importAsset: (_k: string, name: string) => Effect.sync(() => (imported.push(name), { name }))
    } as unknown as RigShape
    const seen: Array<{ url: string; auth: string | null }> = []
    const fetchImpl = (async (url: string | URL, init?: RequestInit) => {
      seen.push({ url: String(url), auth: new Headers(init?.headers).get("authorization") })
      if (String(url).endsWith("/api/v1/tones/t1")) return Response.json({ title: "T", license: "cc" })
      if (String(url).includes("/api/v1/models?")) {
        return Response.json([
          { id: "m1", name: "a", model_url: "https://cdn.example/a.nam" },
          { id: "m2", name: "b", model_url: "http://insecure.example/b.nam" }
        ])
      }
      return new Response("{}")
    }) as typeof fetch
    const cfg = { ...base, stateDir, tone3000ClientIdFile: null } as ServerConfig
    const result = await Effect.runPromise(
      Effect.gen(function*() {
        const t = yield* makeTone3000(fetchImpl)
        return yield* Effect.result(t.importTone("t1"))
      }).pipe(Effect.provideService(Config, cfg), Effect.provideService(Rig, fakeRig))
    )
    expect(seen.find((s) => s.url.endsWith("/api/v1/tones/t1"))?.auth).toBe("Bearer secret-token")
    expect(seen.find((s) => s.url.startsWith("https://cdn.example"))?.auth).toBeNull()
    expect(seen.some((s) => s.url.startsWith("http://insecure.example"))).toBe(false)
    expect(imported).toEqual(["a.nam"])
    expect(result._tag).toBe("Failure") // the http:// model is refused, not fetched
  })
})

describe("template scenes", () => {
  it("completes partial scenes with the template's own values", () => {
    const scenes = templateScenes({
      meta: {
        scenes: [
          { name: "Clean", params: {}, bypass: { od: true } },
          { name: "Lead", params: { dly: { mix: 0.4 } }, bypass: { od: false } }
        ]
      },
      nodes: [{ id: "od", type: "drive", bypass: true }, { id: "dly", type: "delay", params: { mix: 0.2 } }],
      edges: []
    })
    expect(scenes).toEqual([
      { name: "Clean", params: { dly: { mix: 0.2 } }, bypass: { od: true } },
      { name: "Lead", params: { dly: { mix: 0.4 } }, bypass: { od: false } }
    ])
  })
  it("ignores missing or malformed scenes", () => {
    expect(templateScenes({ nodes: [], edges: [] })).toBeNull()
    expect(templateScenes({ meta: { scenes: [{ nope: 1 }] }, nodes: [], edges: [] })).toBeNull()
  })
})

describe("serving the UI", () => {
  it("always sends the page fresh, even when a rebuild left its size and date unchanged", async () => {
    // Nix store files all have mtime 1, and a rebuilt index.html is often the
    // same length: a size + mtime ETag then matched the old page, the browser
    // kept it, and it asked for the old build's scripts (blank screen).
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), "oa-ui-"))
    fs.mkdirSync(path.join(dir, "assets"))
    fs.writeFileSync(path.join(dir, "index.html"), `<script src="/assets/index-NEWHASH1.js"></script>`)
    fs.writeFileSync(path.join(dir, "assets", "index-NEWHASH1.js"), "console.log(1)")
    const { handler, dispose } = HttpRouter.toWebHandler(
      staticUi(dir).pipe(Layer.provide(NodeHttpServer.layerHttpServices)),
      { disableLogger: true }
    )
    try {
      const first = await handler(new Request("http://localhost/"))
      expect(first.status).toBe(200)
      expect(first.headers.get("cache-control")).toBe("no-store")
      expect(first.headers.get("etag")).toBeNull()
      const again = await handler(new Request("http://localhost/", { headers: { "if-none-match": "\"289-3e8\"" } }))
      expect(again.status).toBe(200)
      expect(await again.text()).toContain("index-NEWHASH1.js")
      const asset = await handler(new Request("http://localhost/assets/index-NEWHASH1.js"))
      expect(asset.status).toBe(200)
    } finally {
      await dispose()
      fs.rmSync(dir, { recursive: true, force: true })
    }
  })
})
