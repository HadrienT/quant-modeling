import { useEffect, useSyncExternalStore } from "react";
import {
	type ThemeTokens,
	onThemeTokensChange,
	readThemeTokens,
} from "@/shared/styles/tokens";

/**
 * Chart theme — blueprint WP 06 §3. Both engines read the SAME tokens as the 3D
 * renderer, so a series blue is the same blue everywhere. lightweight-charts has
 * its own theme system and must be PUSHED these values on every theme change.
 */

let snapshot = typeof document !== "undefined" ? readThemeTokens() : fallback();
let started = false;
const listeners = new Set<() => void>();

function fallback(): ThemeTokens {
	return {
		canvas: "#0b0d10",
		surface: "#111418",
		surfaceRaised: "#171b21",
		ink: "#e6e8eb",
		inkSecondary: "#a8b0bc",
		inkMuted: "#8a94a3",
		hairline: "#222831",
		axis: "#2c333d",
		accent: "#f2a93b",
		series: [
			"#f2a93b",
			"#d95926",
			"#199e70",
			"#c98500",
			"#d55181",
			"#008300",
			"#9085e9",
			"#e66767",
		],
		sequential: ["#6b4a16", "#a8711f", "#f2a93b", "#f9c879", "#ffe2a8"],
		divergent: ["#2a78d6", "#d03b3b"],
		diverneutral: "#7d8899",
		status: {
			good: "#0ca30c",
			warning: "#fab219",
			serious: "#ec835a",
			critical: "#d03b3b",
		},
		pnl: { up: "#0ca30c", down: "#d03b3b" },
	};
}

function refresh() {
	if (typeof document === "undefined") return;
	const next = readThemeTokens();
	if (
		next.series[0] !== snapshot.series[0] ||
		next.canvas !== snapshot.canvas
	) {
		snapshot = next;
		listeners.forEach((l) => l());
	}
}

function ensureStarted() {
	if (started || typeof document === "undefined") return;
	started = true;
	onThemeTokensChange((tokens) => {
		snapshot = tokens;
		listeners.forEach((l) => l());
	});
}

export function useChartTheme(): ThemeTokens {
	ensureStarted();
	// The module-load snapshot can be taken before the stylesheet is applied;
	// re-read once the component is mounted.
	useEffect(refresh, []);
	return useSyncExternalStore(
		(cb) => {
			listeners.add(cb);
			return () => listeners.delete(cb);
		},
		() => snapshot,
		() => fallback(),
	);
}

/** Non-hook read (imperative canvas code). */
export function chartTheme(): ThemeTokens {
	return typeof document !== "undefined" ? readThemeTokens() : fallback();
}
