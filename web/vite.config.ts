import { defineConfig } from "vitest/config";
import react from "@vitejs/plugin-react";
import { viteSingleFile } from "vite-plugin-singlefile";

// The build is one HTML file (scripts and styles inlined) that the C++ program embeds.
// `npm run dev` serves the UI with hot reload and forwards /api to a running `sekimori serve`.
export default defineConfig({
  plugins: [react(), viteSingleFile()],
  build: { outDir: "dist", emptyOutDir: true },
  server: {
    proxy: {
      "/api": { target: process.env.SEKIMORI_URL ?? "http://127.0.0.1:8790", ws: true },
    },
  },
  test: { include: ["src/**/*.test.ts"] },
});
