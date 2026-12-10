import { theta, totalVariance } from "./ssvi";

export type View = "3d" | "smile" | "term";

type Segment = { d: string; level: number };
type Label = { s: string; x: number; y: number; anchor: "start" | "end" };
export type Plot = {
	label: string;
	grid: string[];
	segments: Segment[];
	text: Label[];
	/** The two ends of the colour scale. */
	scale: [string, string];
};

// The wireframe's lines (Gatheral & Jacquier's SSVI, ssvi.ts): log-moneyness
// from -0.4 to 0.3, maturities from 3 months to 2 years.
const KS = Array.from({ length: 15 }, (_, i) => -0.4 + 0.05 * i);
const TS = Array.from({ length: 10 }, (_, j) => 0.25 + j * (1.75 / 9));
const iv = (k: number, t: number) => Math.sqrt(totalVariance(k, theta(t)) / t);

const ALL = TS.flatMap((t) => KS.map((k) => iv(k, t)));
const Z0 = Math.min(...ALL);
const Z1 = Math.max(...ALL);
const norm = (z: number) => (z - Z0) / (Z1 - Z0);
const pct = (z: number) => `${(z * 100).toFixed(0)}%`;
const months = (t: number) =>
	t < 1 ? `${Math.round(t * 12)}m` : `${+t.toFixed(1)}y`;

const P = (x: number, y: number) => `${x.toFixed(1)} ${y.toFixed(1)}`;
const path = (pts: [number, number][]) =>
	pts.map(([x, y], i) => `${i ? "L" : "M"}${P(x, y)}`).join(" ");

/** One path per pair of neighbouring points, so each takes its own colour. */
function segments(
	pts: [number, number][],
	level: (i: number) => number,
): Segment[] {
	return pts.slice(1).map((p, i) => ({
		d: `M${P(...pts[i]!)} L${P(...p)}`,
		level: level(i),
	}));
}

function wireframe(): Plot {
	const at = (k: number, t: number): [number, number] => {
		const u = (k + 0.4) / 0.7;
		const v = (t - 0.25) / 1.75;
		return [320 + (u - v) * 250, 150 + (u + v) * 105 - norm(iv(k, t)) * 130];
	};
	return {
		label:
			"SSVI implied volatility surface as a wireframe, by log-moneyness and maturity",
		grid: KS.map((k) => path(TS.map((t) => at(k, t)))),
		segments: TS.flatMap((t) =>
			segments(
				KS.map((k) => at(k, t)),
				(i) => norm((iv(KS[i]!, t) + iv(KS[i + 1]!, t)) / 2),
			),
		),
		text: [
			{ s: "σ_imp", x: 20, y: 40, anchor: "start" },
			{ s: "log-moneyness →", x: 88, y: 392, anchor: "start" },
			{ s: "← maturity", x: 560, y: 392, anchor: "end" },
		],
		scale: [pct(Z0), pct(Z1)],
	};
}

/** A flat chart: x in [0, 1] across, vol on the y axis with four ticks. */
function flat(
	lines: { pts: [number, number][]; level: number }[],
	xLabel: string,
	label: string,
	scale: [string, string],
): Plot {
	const X = (x: number) => 64 + x * 548;
	const Y = (z: number) => 370 - norm(z) * 320;
	const ticks = [0, 1 / 3, 2 / 3, 1].map((f) => Z0 + f * (Z1 - Z0));
	return {
		label,
		grid: ticks.map((z) =>
			path([
				[X(0), Y(z)],
				[X(1), Y(z)],
			]),
		),
		segments: lines.flatMap((l) =>
			segments(
				l.pts.map(([x, z]) => [X(x), Y(z)]),
				() => l.level,
			),
		),
		text: [
			...ticks.map((z) => ({
				s: pct(z),
				x: 56,
				y: Y(z) + 4,
				anchor: "end" as const,
			})),
			{ s: xLabel, x: X(1), y: 400, anchor: "end" },
		],
		scale,
	};
}

export function surfaceLines(view: View): Plot {
	if (view === "3d") return wireframe();
	if (view === "smile")
		return flat(
			TS.map((t, j) => ({
				pts: KS.map((k) => [(k + 0.4) / 0.7, iv(k, t)]),
				level: j / (TS.length - 1),
			})),
			"log-moneyness k →",
			"Implied volatility smiles, one line per maturity",
			[months(TS[0]!), months(TS[TS.length - 1]!)],
		);
	const ks = KS.filter((_, i) => i % 2 === 0);
	return flat(
		ks.map((k, i) => ({
			pts: TS.map((t) => [(t - 0.25) / 1.75, iv(k, t)]),
			level: i / (ks.length - 1),
		})),
		"maturity, 3m to 2y →",
		"Implied volatility term structures, one line per log-moneyness",
		[`k ${KS[0]!.toFixed(1)}`, `k +${ks[ks.length - 1]!.toFixed(1)}`],
	);
}
