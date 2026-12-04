// Small JSON persistence helpers: atomic writes (tmp + rename) so a power cut
// mid-save never leaves a truncated preset, and Schema-validated reads.
import { Effect, Schema } from "effect"
import { randomBytes } from "node:crypto"
import * as fs from "node:fs/promises"
import * as path from "node:path"

export const writeFileAtomic = (file: string, data: string | Uint8Array, mode = 0o644) =>
  Effect.promise(async () => {
    await fs.mkdir(path.dirname(file), { recursive: true, mode: 0o700 })
    const tmp = `${file}.${randomBytes(4).toString("hex")}.tmp`
    const fh = await fs.open(tmp, "w", mode)
    try {
      await fh.writeFile(data)
      await fh.sync()
    } finally {
      await fh.close()
    }
    await fs.rename(tmp, file)
  })

export const writeJson = (file: string, value: unknown, mode = 0o644) =>
  writeFileAtomic(file, JSON.stringify(value, null, 2) + "\n", mode)

// Reads and validates a JSON file; a missing or invalid file yields `fallback`
// (an invalid one is logged, never silently overwritten: it is renamed aside).
export const readJson = <S extends Schema.Top & { readonly DecodingServices: never }>(
  file: string,
  schema: S,
  fallback: S["Type"]
): Effect.Effect<S["Type"]> =>
  Effect.gen(function*() {
    const text = yield* Effect.promise(() => fs.readFile(file, "utf8").catch(() => null))
    if (text === null) return fallback
    const decoded = yield* Effect.try(() => Schema.decodeUnknownSync(schema)(JSON.parse(text))).pipe(
      Effect.catch((e) =>
        Effect.gen(function*() {
          yield* Effect.logWarning(`ignoring invalid ${file}: ${String(e)}`)
          yield* Effect.promise(() => fs.rename(file, `${file}.invalid-${Date.now()}`).catch(() => undefined))
          return fallback
        })
      )
    )
    return decoded
  })

export const safeName = (s: string) =>
  s.normalize("NFKD").replace(/[^A-Za-z0-9._ -]/g, "").replace(/\s+/g, "_").replace(/^\.+/, "").slice(0, 80) || "file"

export const newId = () => `${Date.now().toString(36)}${randomBytes(3).toString("hex")}`
