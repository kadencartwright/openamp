/// <reference types="vite/client" />
// Browser entry: provides only platform Layers (the WebSocket and fetch API).
import { Effect, Layer } from "effect"
import { BrowserHost } from "effect/ui/html"
import { App } from "./App.ts"
import { Api, Live } from "./services.ts"
import "./style.css"

export const Main = Layer.suspend(() => BrowserHost.mount(App, {}, document.getElementById("app")!)).pipe(
  Layer.provide(Live.layerWebSocket),
  Layer.provide(Api.layerFetch)
)

Layer.launch(Main).pipe(Effect.runFork)
