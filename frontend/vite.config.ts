import { defineConfig } from "vite";
import react from "@vitejs/plugin-react";

// During `npm run dev`, proxy API + WebSocket traffic to the FastAPI backend
// (started with `RASPIMANAGER_DEV=1 uvicorn ... --port 8080`).
const BACKEND = process.env.RASPIMANAGER_BACKEND ?? "http://127.0.0.1:8080";

export default defineConfig({
  plugins: [react()],
  build: {
    outDir: "dist",
    // Single set of hashed assets under /assets — matches main.py's mount.
    assetsDir: "assets",
  },
  server: {
    proxy: {
      "/api": {
        target: BACKEND,
        changeOrigin: true,
        ws: true,
      },
    },
  },
});
