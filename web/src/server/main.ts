// openamp-control: the Effect control service between the engine and the UI.
import * as NodeHttpServer from "@effect/platform-node/NodeHttpServer"
import * as NodeRuntime from "@effect/platform-node/NodeRuntime"
import { Effect, Layer } from "effect"
import { HttpRouter } from "effect/http"
import { createServer } from "node:http"
import { Config, parseArgs } from "./config.ts"
import { EngineClientLive } from "./engine.ts"
import { makeGuard, readToken, routes, staticUi } from "./http.ts"
import { RigLive } from "./rig.ts"
import { Tone3000Live } from "./tone3000.ts"

const cfg = (() => {
  try {
    return parseArgs(process.argv.slice(2))
  } catch (e) {
    process.stderr.write(`openamp-control: ${(e as Error).message}\n`)
    process.exit(2)
  }
})()
const token = readToken(cfg.tokenFile)

const Services = Tone3000Live.pipe(
  Layer.provideMerge(RigLive),
  Layer.provideMerge(EngineClientLive),
  Layer.provideMerge(Layer.succeed(Config, cfg))
)

const App = Layer.mergeAll(routes(makeGuard(cfg, token)), staticUi(cfg.uiDir))

const Server = HttpRouter.serve(App, { disableLogger: true }).pipe(
  Layer.provide(Services),
  Layer.provide(NodeHttpServer.layer(createServer, { port: cfg.port, host: cfg.listen }))
)

const program = Effect.logInfo(
  `OpenAmp control on http://${cfg.listen.includes(":") ? `[${cfg.listen}]` : cfg.listen}:${cfg.port} ` +
    `(engine ${cfg.engineSocket}, state ${cfg.stateDir}${token ? ", remote token enabled" : ", local only"})`
).pipe(Effect.andThen(Layer.launch(Server)))

NodeRuntime.runMain(program)
