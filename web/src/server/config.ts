// Command-line / environment configuration of the control service.
import { Context } from "effect"
import * as os from "node:os"
import * as path from "node:path"
import { fileURLToPath } from "node:url"

export interface ServerConfig {
  readonly engineSocket: string
  readonly listen: string
  readonly port: number
  readonly stateDir: string
  readonly uiDir: string
  readonly graphsDir: string
  // Where SFZ instruments (sampled pianos etc. for the sfizz plugin) are looked for.
  readonly sfzDirs: ReadonlyArray<string>
  readonly allowHosts: ReadonlyArray<string>
  readonly tokenFile: string | null // required for any non-loopback access
  readonly tone3000ClientIdFile: string | null
  readonly publicUrl: string // used for the TONE3000 OAuth redirect
  readonly maxUploadBytes: number
  readonly telemetryHz: number
}

export class Config extends Context.Service<Config, ServerConfig>()("openamp/Config") {}

const here = path.dirname(fileURLToPath(import.meta.url))

export const isLoopbackHost = (h: string) =>
  h === "127.0.0.1" || h === "::1" || h === "localhost" || h.startsWith("127.")

const usage = `openamp-control [options]

  --engine-socket PATH   engine control socket   ($OPENAMP_ENGINE_SOCKET,
                         default $XDG_RUNTIME_DIR/openamp/engine.sock)
  --listen ADDR          HTTP bind address        (default 127.0.0.1)
  --port N               HTTP port                (default 8484)
  --state-dir DIR        presets, library, MIDI map, tokens
                         ($OPENAMP_STATE_DIR, default $XDG_STATE_HOME/openamp)
  --ui-dir DIR           built web UI             ($OPENAMP_UI_DIR)
  --graphs-dir DIR       rig templates            ($OPENAMP_GRAPHS_DIR)
  --sfz-dir DIR          where SFZ instruments are (repeatable; default
                         ~/Music/sfz). Searched 4 folders deep.
  --allow-host NAME      extra accepted Host header (repeatable; e.g. the
                         laptop's LAN name when remote access is enabled)
  --token-file FILE      shared secret for remote clients. Required when
                         --listen is not a loopback address.
  --tone3000-client-id-file FILE
                         enables TONE3000 import (your own OAuth client id)
  --public-url URL       URL the browser uses (OAuth redirect base)
  --max-upload-mb N      upload limit (default 200)
`

export const parseArgs = (argv: ReadonlyArray<string>, env: NodeJS.ProcessEnv = process.env): ServerConfig => {
  const opts = new Map<string, Array<string>>()
  for (let i = 0; i < argv.length; ++i) {
    const a = argv[i]!
    if (a === "--help" || a === "-h") {
      process.stdout.write(usage)
      process.exit(0)
    }
    if (!a.startsWith("--")) throw new Error(`unexpected argument '${a}'\n\n${usage}`)
    const eq = a.indexOf("=")
    const [k, v] = eq > 0 ? [a.slice(2, eq), a.slice(eq + 1)] : [a.slice(2), argv[++i]]
    if (v === undefined) throw new Error(`--${k} needs a value`)
    opts.set(k, [...(opts.get(k) ?? []), v])
  }
  const known = new Set([
    "engine-socket",
    "listen",
    "port",
    "state-dir",
    "ui-dir",
    "graphs-dir",
    "sfz-dir",
    "allow-host",
    "token-file",
    "tone3000-client-id-file",
    "public-url",
    "max-upload-mb",
    "telemetry-hz"
  ])
  for (const k of opts.keys()) if (!known.has(k)) throw new Error(`unknown option --${k}\n\n${usage}`)
  const one = (k: string) => opts.get(k)?.at(-1)

  const runtime = env.XDG_RUNTIME_DIR ?? path.join(os.tmpdir(), `openamp-${process.getuid?.() ?? 0}`)
  const engineSocket = one("engine-socket") ?? env.OPENAMP_ENGINE_SOCKET ??
    (env.XDG_RUNTIME_DIR
      ? path.join(env.XDG_RUNTIME_DIR, "openamp", "engine.sock")
      : path.join(runtime, "engine.sock"))
  const stateDir = one("state-dir") ?? env.OPENAMP_STATE_DIR ??
    path.join(env.XDG_STATE_HOME ?? path.join(os.homedir(), ".local", "state"), "openamp")
  const listen = one("listen") ?? "127.0.0.1"
  const port = Number(one("port") ?? env.OPENAMP_PORT ?? 8484)
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error("--port must be 1..65535")
  const tokenFile = one("token-file") ?? env.OPENAMP_TOKEN_FILE ?? null
  if (!isLoopbackHost(listen) && !tokenFile)
    throw new Error(`refusing to listen on ${listen} without --token-file (remote access needs a shared secret)`)
  return {
    engineSocket,
    listen,
    port,
    stateDir,
    uiDir: one("ui-dir") ?? env.OPENAMP_UI_DIR ?? path.resolve(here, "../../dist"),
    graphsDir: one("graphs-dir") ?? env.OPENAMP_GRAPHS_DIR ?? path.resolve(here, "../../../engine/graphs"),
    sfzDirs: (opts.get("sfz-dir") ?? ["~/Music/sfz"]).map((d) =>
      d === "~" ? os.homedir() : d.startsWith("~/") ? path.join(os.homedir(), d.slice(2)) : path.resolve(d)
    ),
    allowHosts: opts.get("allow-host") ?? [],
    tokenFile,
    tone3000ClientIdFile: one("tone3000-client-id-file") ?? env.OPENAMP_TONE3000_CLIENT_ID_FILE ?? null,
    publicUrl: (one("public-url") ?? `http://localhost:${port}`).replace(/\/$/, ""),
    maxUploadBytes: Number(one("max-upload-mb") ?? 200) * 1024 * 1024,
    telemetryHz: Number(one("telemetry-hz") ?? 20)
  }
}
