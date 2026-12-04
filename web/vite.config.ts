import { defineConfig } from "vite"

// `npm run dev:ui` serves the UI with hot reload and proxies the API to a
// control service on :8484 (start it with `npm start -- --port 8484`).
export default defineConfig({
  build: { outDir: "dist", target: "es2022", sourcemap: true },
  server: {
    host: "127.0.0.1",
    proxy: {
      "/api": { target: "http://127.0.0.1:8484", ws: true, headers: { host: "localhost:8484" } },
      "/tone3000": "http://127.0.0.1:8484"
    }
  }
})
