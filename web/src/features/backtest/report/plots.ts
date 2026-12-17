import type { BacktestReportChart, BacktestReportSection } from "@/shared/api";
import { humanize, unitValue } from "./model";

/**
 * The charts of the report, grouped into plots for the eye (B14 returns
 * each chart alone, as series): which ones share axes, what convention a
 * plot carries, how its ticks read.
 */

const minus = (s: string) => s.replace("-", "−");

export type PlotSeries = {
	name: string;
	label: string;
	chart: BacktestReportChart;
};
export type Plot = {
	key: string;
	title: string;
	unit: string;
	xUnit: string;
	series: PlotSeries[];
};

/** A date as epoch milliseconds, any other abscissa as itself. */
export const xNumber = (x: number | string | null) =>
	x == null ? null : typeof x === "string" ? Date.parse(x) : x;

function range(c: BacktestReportChart): [number, number] {
	const xs = c.x.map(xNumber).filter((v): v is number => v != null);
	return [Math.min(...xs), Math.max(...xs)];
}

/**
 * The charts of a section, overlaid when they can share axes: the same unit
 * on the same abscissa, the same prefix ("weight SPY" and "weight TLT"), and
 * abscissas that overlap (the crisis windows stay apart). A grouping for the
 * eye; every series is drawn as the engine gave it.
 */
export function plots(charts: BacktestReportSection["charts"]): Plot[] {
	const out: (Plot & { span: [number, number]; prefix: string })[] = [];
	for (const [name, chart] of Object.entries(charts)) {
		const space = name.indexOf(" ");
		const prefix = space > 0 ? name.slice(0, space) : "";
		const label = humanize(space > 0 ? name.slice(space + 1) : name);
		const span = range(chart);
		const home = out.find(
			(p) =>
				p.unit === chart.unit &&
				p.xUnit === chart.x_unit &&
				p.prefix === prefix &&
				p.span[0] < span[1] &&
				span[0] < p.span[1],
		);
		if (home) {
			home.series.push({ name, label, chart });
			home.span = [
				Math.min(home.span[0], span[0]),
				Math.max(home.span[1], span[1]),
			];
			continue;
		}
		out.push({
			key: name,
			title: prefix ? humanize(prefix) : label,
			unit: chart.unit,
			xUnit: chart.x_unit,
			series: [{ name, label, chart }],
			span,
			prefix,
		});
	}
	return out.map(({ span: _span, prefix, ...p }) => ({
		...p,
		// Several series without a common prefix: the unit says what they share.
		title: p.series.length > 1 && !prefix ? humanize(p.unit) : p.title,
	}));
}

/** The conventions of a plot's series, each once. */
export function plotConvention(p: Plot): string {
	const all = p.series.map((s) => s.chart.convention);
	const distinct = [...new Set(all)];
	if (distinct.length === 1) return `In ${p.unit}. ${distinct[0]}`;
	// The same sentence about each series ("exposure of SPY over the value"):
	// written once, for each series.
	const name = (s: PlotSeries) => s.name.slice(s.name.indexOf(" ") + 1);
	const generic = p.series.map((s, i) =>
		all[i]!.split(name(s)).join("each series"),
	);
	if (new Set(generic).size === 1) return `In ${p.unit}. ${generic[0]}`;
	// Different sentences: their common ending once, and each head with the
	// series it describes.
	const parts = all.map((c) => c.split("; "));
	let tail = 0;
	while (
		tail < parts[0]!.length - 1 &&
		parts.every(
			(q) =>
				q.length - tail > 1 &&
				q[q.length - 1 - tail] === parts[0]![parts[0]!.length - 1 - tail],
		)
	)
		tail++;
	const heads = new Map<string, string[]>();
	parts.forEach((q, i) => {
		const head = q.slice(0, q.length - tail).join("; ");
		heads.set(head, [...(heads.get(head) ?? []), p.series[i]!.label]);
	});
	const ending = parts[0]!.slice(parts[0]!.length - tail).join("; ");
	return `In ${p.unit}. ${[...heads]
		.map(([head, labels]) => `${labels.join(", ")}: ${head}`)
		.join(" · ")}${ending ? `; ${ending}` : ""}`;
}

const AXIS_PCT = new Intl.NumberFormat("en-US", { maximumFractionDigits: 1 });

/** A tick label: as `unitValue`, with fewer decimals. */
export const axisValue = (unit: string, v: number) =>
	/^(return|fraction\b)/.test(unit)
		? `${minus(AXIS_PCT.format(v * 100))}%`
		: unitValue(unit, v);
