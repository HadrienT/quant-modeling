/// <reference types="vitest/config" />
import { resolve } from "node:path";
import { defineConfig, type PluginOption } from "vite";
import react from "@vitejs/plugin-react";
import tailwindcss from "@tailwindcss/vite";
import { visualizer } from "rollup-plugin-visualizer";
import { securityTxtFile } from "./scripts/security-txt";
import { thirdPartyNotices } from "./scripts/third-party-notices";

// VITE_API_KEY is deliberately NOT read here — see blueprint ADR-008.
// The API base URL is resolved at runtime from /config.json (see src/shared/config),
// import.meta.env.VITE_API_BASE is only a dev fallback.

// Tests run in one zone away from UTC on every machine (the CI runs in UTC,
// the server in Paris), so a date read as local instead of UTC fails
// everywhere (#738). Set here, in the main process, before the test workers
// start: a worker thread's own process.env.TZ does not reach Intl.
if (process.env.VITEST) process.env.TZ = "Europe/Paris";

export default defineConfig({
	plugins: [
		react(),
		tailwindcss(),
		thirdPartyNotices(),
		securityTxtFile(),
		visualizer({
			// Beside dist/, which the site serves.
			filename: "bundle-report.html",
			gzipSize: true,
			brotliSize: true,
		}) as PluginOption,
	],
	resolve: {
		alias: {
			"@": resolve(__dirname, "src"),
		},
	},
	server: {
		port: 5173,
		host: true,
		// Vite 6 rejects requests whose Host header isn't localhost/an IP. This
		// dev server is self-hosted and usually reached by hostname or through a
		// reverse proxy — allow it. Narrow with QM_ALLOWED_HOSTS="a.com,b.com".
		allowedHosts: process.env.QM_ALLOWED_HOSTS
			? process.env.QM_ALLOWED_HOSTS.split(",").map((h) => h.trim())
			: true,
		proxy: Object.fromEntries(
			// `^/market/` (not `/market`) so the SPA routes /market and /price are
			// served by Vite while the API's /market/* and /price/* are proxied.
			["/api", "^/market/", "^/price/", "/health", "/openapi.json"].map((p) => [
				p,
				{
					target: process.env.VITE_API_PROXY_TARGET ?? "http://localhost:8000",
					changeOrigin: true,
				},
			]),
		),
	},
	build: {
		// No sourcemaps in the shipped bundle: they expose the full original
		// source on a public site and inflate the image. Opt in with
		// VITE_BUILD_SOURCEMAP=1 for a local debugging build. `vite dev` keeps
		// its own inline maps regardless.
		sourcemap: process.env.VITE_BUILD_SOURCEMAP === "1",
		rollupOptions: {
			output: {
				// The entry under a name of its own: the bundle budget
				// (.size-limit.json) measures what the first page loads, not
				// the lazy chunks Rollup also names index-* after an index.ts.
				entryFileNames: "assets/entry-[hash].js",
				manualChunks: {
					"react-vendor": ["react", "react-dom"],
					"router-vendor": ["@tanstack/react-router", "@tanstack/react-query"],
				},
			},
		},
	},
	test: {
		globals: true,
		environment: "jsdom",
		setupFiles: ["./tests/setup.ts"],
		css: false,
		// Above the 5 s asyncUtilTimeout of tests/setup.ts, so that a test with
		// several waits under machine load does not hit the 5 s default (#627).
		testTimeout: 20000,
		include: [
			"src/**/*.{test,spec}.{ts,tsx}",
			"tests/**/*.{test,spec}.{ts,tsx}",
		],
	},
});
