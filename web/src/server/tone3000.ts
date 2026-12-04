// TONE3000 (https://www.tone3000.com) import, using their public API's OAuth
// "Select" flow with PKCE:
//
//   1. UI asks for a login URL; the user picks a tone on tone3000.com
//   2. TONE3000 redirects to <public-url>/tone3000/callback?code&state&tone_id
//   3. we exchange the code (PKCE verifier, no client secret), then download
//      that tone's models into the library, keeping title/creator/licence.
//
// Nothing is fetched unless the user asks; nothing is cached beyond the files
// they imported. The OAuth client id is the user's own, read from a file
// (never committed); tokens live in <state-dir>/tone3000.json with mode 0600.
import { Context, Effect, Layer, Schema } from "effect"
import { createHash, randomBytes } from "node:crypto"
import * as fs from "node:fs/promises"
import * as path from "node:path"
import { Config } from "./config.ts"
import { Rig, RigError } from "./rig.ts"
import { readJson, writeJson } from "./store.ts"

export const TONE3000_API = "https://www.tone3000.com/api/v1"

const Tokens = Schema.Struct({
  access_token: Schema.String,
  refresh_token: Schema.NullOr(Schema.String),
  expires_at: Schema.Number
})
type Tokens = typeof Tokens.Type

export interface Tone3000Shape {
  readonly loginUrl: Effect.Effect<{ url: string }, RigError>
  readonly logout: Effect.Effect<void>
  readonly callback: (q: URLSearchParams) => Effect.Effect<{ imported: Array<string> }, RigError>
  readonly importTone: (toneId: string) => Effect.Effect<{ imported: Array<string> }, RigError>
}

export class Tone3000 extends Context.Service<Tone3000, Tone3000Shape>()("openamp/Tone3000") {}

const b64url = (b: Buffer) => b.toString("base64url")
export const pkcePair = () => {
  const verifier = b64url(randomBytes(32))
  const challenge = b64url(createHash("sha256").update(verifier).digest())
  return { verifier, challenge }
}

const fail = (message: string) => Effect.fail(new RigError({ message }))

// Pulls a display string out of loosely-typed API JSON.
const str = (v: unknown, ...keys: Array<string>): string => {
  for (const k of keys) {
    const parts = k.split(".")
    let cur: unknown = v
    for (const p of parts) cur = cur && typeof cur === "object" ? (cur as Record<string, unknown>)[p] : undefined
    if (typeof cur === "string" && cur) return cur
    if (typeof cur === "number") return String(cur)
  }
  return ""
}

export const makeTone3000 = (fetchImpl: typeof fetch = fetch) =>
  Effect.gen(function*() {
    const cfg = yield* Config
    const rig = yield* Rig
    const tokenFile = path.join(cfg.stateDir, "tone3000.json")
    const clientId = cfg.tone3000ClientIdFile
      ? yield* Effect.promise(() => fs.readFile(cfg.tone3000ClientIdFile!, "utf8").then((s) => s.trim()).catch(() => ""))
      : ""
    let tokens: Tokens | null = yield* readJson(tokenFile, Tokens, null as unknown as Tokens)
    const pending = new Map<string, { verifier: string; at: number }>()
    const redirectUri = `${cfg.publicUrl}/tone3000/callback`

    const status = () => rig.setTone3000({ configured: clientId !== "", connected: tokens !== null })
    yield* status()

    const tokenRequest = (body: Record<string, string>) =>
      Effect.tryPromise({
        try: async () => {
          const r = await fetchImpl(`${TONE3000_API}/oauth/token`, {
            method: "POST",
            headers: { "content-type": "application/x-www-form-urlencoded", accept: "application/json" },
            body: new URLSearchParams({ ...body, client_id: clientId }).toString()
          })
          const j = (await r.json().catch(() => ({}))) as Record<string, unknown>
          if (!r.ok || typeof j.access_token !== "string")
            throw new Error(`token request failed (${r.status}): ${str(j, "error_description", "error", "message")}`)
          return {
            access_token: j.access_token,
            refresh_token: typeof j.refresh_token === "string" ? j.refresh_token : null,
            expires_at: Date.now() + 1000 * (typeof j.expires_in === "number" ? j.expires_in : 3600)
          } satisfies Tokens
        },
        catch: (e) => new RigError({ message: `TONE3000: ${(e as Error).message}` })
      }).pipe(
        Effect.tap((t) =>
          Effect.gen(function*() {
            tokens = t
            yield* writeJson(tokenFile, t, 0o600)
            yield* status()
          })
        )
      )

    const accessToken = Effect.gen(function*() {
      if (!tokens) return yield* fail("not connected to TONE3000")
      if (tokens.expires_at - Date.now() < 60_000 && tokens.refresh_token)
        yield* tokenRequest({ grant_type: "refresh_token", refresh_token: tokens.refresh_token })
      return tokens!.access_token
    })

    // The bearer token is only ever sent to TONE3000 itself over https; model
    // files may be served from a CDN / presigned storage URL, which gets no
    // credentials (and must be https too).
    const api = (url: string) =>
      Effect.gen(function*() {
        let target: URL
        try {
          target = new URL(/^https?:\/\//i.test(url) ? url : `${TONE3000_API}${url.startsWith("/") ? "" : "/"}${url}`)
        } catch {
          return yield* fail(`bad URL from TONE3000: ${url}`)
        }
        if (target.protocol !== "https:") return yield* fail(`refusing non-https download: ${target.origin}`)
        const own = target.hostname === "tone3000.com" || target.hostname.endsWith(".tone3000.com")
        const token = own ? yield* accessToken : null
        return yield* Effect.tryPromise({
          try: async () => {
            const r = await fetchImpl(target.href, {
              headers: token ? { authorization: `Bearer ${token}`, accept: "application/json" } : {}
            })
            if (r.status === 429) throw new Error("rate limited by TONE3000 (100 requests/minute); try again shortly")
            if (!r.ok) throw new Error(`${target.pathname}: HTTP ${r.status}`)
            return r
          },
          catch: (e) => new RigError({ message: `TONE3000: ${(e as Error).message}` })
        })
      })

    // Reads a download with a hard size cap (enforced while streaming).
    const readCapped = (r: Response, max: number) =>
      Effect.tryPromise({
        try: async () => {
          const declared = Number(r.headers.get("content-length") ?? "0")
          if (declared > max) throw new Error(`file too large (${declared} bytes)`)
          if (!r.body) return new Uint8Array(await r.arrayBuffer())
          const reader = r.body.getReader()
          const parts: Array<Uint8Array> = []
          let total = 0
          for (;;) {
            const { done, value } = await reader.read()
            if (done) break
            total += value.byteLength
            if (total > max) {
              await reader.cancel()
              throw new Error(`file too large (> ${max} bytes)`)
            }
            parts.push(value)
          }
          const out = new Uint8Array(total)
          let off = 0
          for (const p of parts) {
            out.set(p, off)
            off += p.byteLength
          }
          return out
        },
        catch: (e) => new RigError({ message: `TONE3000 download: ${(e as Error).message}` })
      })

    const json = (url: string) =>
      Effect.flatMap(api(url), (r) =>
        Effect.tryPromise({
          try: () => r.json() as Promise<unknown>,
          catch: () => new RigError({ message: "TONE3000 returned invalid JSON" })
        }))

    const importTone = (toneId: string) =>
      Effect.gen(function*() {
        if (!/^[A-Za-z0-9_-]{1,64}$/.test(toneId)) return yield* fail("bad tone id")
        const tone = yield* json(`/tones/${encodeURIComponent(toneId)}`)
        const listed = yield* json(`/models?tone_id=${encodeURIComponent(toneId)}`)
        const models = (Array.isArray(listed) ? listed : (listed as { data?: unknown }).data) as
          | Array<Record<string, unknown>>
          | undefined
        if (!Array.isArray(models) || models.length === 0) return yield* fail("that tone has no downloadable models")
        const title = str(tone, "title", "name") || `Tone ${toneId}`
        const creator = str(tone, "user.username", "user.name", "creator", "author")
        const license = str(tone, "license") || "unknown"
        const isIr = /ir/i.test(str(tone, "platform", "gear"))
        const imported: Array<string> = []
        for (const m of models.slice(0, 12)) {
          const url = str(m, "model_url", "url")
          if (!url) continue
          const r = yield* api(url)
          const data = yield* readCapped(r, cfg.maxUploadBytes)
          const fileName = str(m, "name") || title
          const kind = isIr || /\.wav$/i.test(url) ? "ir" : "nam"
          const item = yield* rig.importAsset(kind, `${fileName}${kind === "nam" ? ".nam" : ".wav"}`, data, {
            kind: "tone3000",
            toneId,
            modelId: str(m, "id"),
            title: `${title}${str(m, "size") ? ` (${str(m, "size")})` : ""}`,
            creator,
            license,
            url: `https://www.tone3000.com/tones/${toneId}`
          })
          imported.push(item.name)
        }
        yield* rig.notify(`Imported ${imported.length} file(s) from TONE3000: ${title}${creator ? ` by ${creator}` : ""}`)
        return { imported }
      })

    return Tone3000.of({
      loginUrl: Effect.gen(function*() {
        if (!clientId) return yield* fail("TONE3000 is not configured (set a client id file)")
        const { verifier, challenge } = pkcePair()
        const state = b64url(randomBytes(16))
        for (const [k, v] of pending) if (Date.now() - v.at > 600_000) pending.delete(k)
        pending.set(state, { verifier, at: Date.now() })
        const q = new URLSearchParams({
          client_id: clientId,
          redirect_uri: redirectUri,
          response_type: "code",
          code_challenge: challenge,
          code_challenge_method: "S256",
          state,
          prompt: "select_tone"
        })
        return { url: `${TONE3000_API}/oauth/authorize?${q}` }
      }),
      logout: Effect.gen(function*() {
        tokens = null
        yield* Effect.promise(() => fs.rm(tokenFile, { force: true }))
        yield* status()
      }),
      callback: (q) =>
        Effect.gen(function*() {
          const st = q.get("state") ?? ""
          const p = pending.get(st)
          if (!p) return yield* fail("unknown or expired login (state mismatch); start again from OpenAmp")
          pending.delete(st)
          if (q.get("error")) return yield* fail(`TONE3000 login failed: ${q.get("error")}`)
          const code = q.get("code")
          if (!code) return yield* fail("TONE3000 did not return a code")
          yield* tokenRequest({
            grant_type: "authorization_code",
            code,
            code_verifier: p.verifier,
            redirect_uri: redirectUri
          })
          const toneId = q.get("tone_id")
          return toneId ? yield* importTone(toneId) : { imported: [] }
        }),
      importTone
    })
  })

export const Tone3000Live = Layer.effect(Tone3000, makeTone3000())
