/** Axis / value formatters per magnitude — blueprint WP 06 §3. */
import { scaleLinear } from "@visx/scale";

export const fmt = {
	price: (v: number) => v.toFixed(2),
	pct: (v: number) => `${(v * 100).toFixed(1)}%`,
	volPts: (v: number) => `${(v * 100).toFixed(1)}`,
	signedPct: (v: number) =>
		`${v >= 0 ? "+" : "−"}${Math.abs(v * 100).toFixed(1)}%`,
	compact: (v: number) =>
		new Intl.NumberFormat("en-US", {
			notation: "compact",
			maximumFractionDigits: 1,
		}).format(v),
	years: (v: number) => (v < 1 ? `${Math.round(v * 12)}m` : `${v}y`),
	index100: (v: number) => v.toFixed(1),
} as const;

/** "Nice" domain with a little headroom, keeping zero when the sign matters.
 *
 * `clipOutliers` swaps the true min/max for the 5th/95th percentile before
 * padding -- for a handful of quantities (risk reversal / butterfly across
 * maturities) a single degenerate point (an illiquid near-zero-DTE slice
 * whose delta-bucket solve barely converges) can be an order of magnitude
 * outside the rest of the series, and a plain min/max domain then crushes
 * every legitimate value flat against the zero line, same failure mode
 * `robustZExtent` fixed for the 3D surface. Off by default: most callers
 * (a smile, a Greek profile) want the true extent, where "the line touches
 * the edge" is itself informative. Needs at least 5 points to be meaningful;
 * below that it falls back to the plain extent. */
export function niceDomain(
	values: number[],
	{
		includeZero = false,
		clipOutliers = false,
	}: { includeZero?: boolean; clipOutliers?: boolean } = {},
): [number, number] {
	let min: number;
	let max: number;
	if (clipOutliers && values.length >= 5) {
		const sorted = [...values].sort((a, b) => a - b);
		const at = (q: number) =>
			sorted[
				Math.min(
					sorted.length - 1,
					Math.max(0, Math.round(q * (sorted.length - 1))),
				)
			]!;
		min = at(0.05);
		max = at(0.95);
		if (min === max) {
			min = Math.min(...values);
			max = Math.max(...values);
		}
	} else {
		min = Math.min(...values);
		max = Math.max(...values);
	}
	if (includeZero) {
		min = Math.min(min, 0);
		max = Math.max(max, 0);
	}
	if (min === max) {
		const pad = Math.abs(min) || 1;
		return [min - pad, max + pad];
	}
	const pad = (max - min) * 0.06;
	return [min - pad, max + pad];
}

const MONTHS = "Jan Feb Mar Apr May Jun Jul Aug Sep Oct Nov Dec".split(" ");

/** An ISO date as a year with a fraction, so that ticks fall on years. */
export function yearFraction(iso: string): number {
	const year = Number(iso.slice(0, 4));
	const start = Date.UTC(year, 0, 1);
	const end = Date.UTC(year + 1, 0, 1);
	return year + (Date.parse(iso) - start) / (end - start);
}

const DAY_MS = 86_400_000;

/** Steps between date ticks, from a day up to a century: in days, then in
 * months. Weeks and fortnights count from the window's first day. */
const DAY_STEPS = [1, 2, 7, 14];
const MONTH_STEPS = [1, 3, 6, 12, 24, 60, 120, 240, 600, 1200];

/**
 * Ticks of a calendar axis whose scale is `yearFraction`: whole days ("17
 * Dec") on a short window, first days of months ("Oct 2026", "Nov") or of
 * years ("2026") on a longer one, at most `max` of them. Each label is the tick's
 * own date (issue 812: a linear scale's ticks fall between the days, and two
 * days of December 2026 all read "2027").
 */
export function dateTicks(
	first: string,
	last: string,
	max = 6,
): { values: number[]; format: (v: number) => string } {
	const labels = new Map<number, string>();
	const lo = Date.parse(first);
	const hi = Date.parse(last);
	const done = () => ({
		values: [...labels.keys()],
		format: (v: number) => labels.get(v) ?? "",
	});
	const add = (ms: number, label: (d: Date) => string) => {
		const d = new Date(ms);
		labels.set(yearFraction(d.toISOString().slice(0, 10)), label(d));
	};
	if (!(hi >= lo)) return done();

	const days = Math.round((hi - lo) / DAY_MS);
	const dayStep = DAY_STEPS.find((n) => Math.floor(days / n) + 1 <= max);
	if (dayStep) {
		for (let k = 0; k <= days; k += dayStep)
			add(
				lo + k * DAY_MS,
				(d) => `${d.getUTCDate()} ${MONTHS[d.getUTCMonth()]}`,
			);
		return done();
	}

	// Months counted from year 0, so that a step of 3 falls on quarters.
	const start = new Date(lo);
	const end = new Date(hi);
	const from =
		start.getUTCFullYear() * 12 +
		start.getUTCMonth() +
		(start.getUTCDate() > 1 ? 1 : 0);
	const to = end.getUTCFullYear() * 12 + end.getUTCMonth();
	const count = (n: number) => Math.floor(to / n) - Math.ceil(from / n) + 1;
	const step = MONTH_STEPS.find((n) => count(n) <= max) ?? 1200;
	const origin = Math.ceil(from / step) * step;
	for (let m = origin; m <= to; m += step)
		add(Date.UTC(Math.floor(m / 12), m % 12, 1), (d) => {
			const year = String(d.getUTCFullYear());
			if (d.getUTCMonth() === 0) return year;
			const month = MONTHS[d.getUTCMonth()]!;
			// Months apart by one or a quarter: the year once, then at each
			// January, or the labels run into each other on a phone.
			return m === origin || step > 3 ? `${month} ${year}` : month;
		});
	return done();
}

/**
 * An amount in compact notation (1.25M) with the decimals its tick step
 * needs, at least up to the usual two: ticks 2,000 apart around a million
 * read 1.000M, 1.002M (issue 812).
 */
export function compactTick(v: number, step: number): string {
	const size = Math.abs(v);
	const unit =
		size >= 1e12
			? 1e12
			: size >= 1e9
				? 1e9
				: size >= 1e6
					? 1e6
					: size >= 1e3
						? 1e3
						: 1;
	const needed =
		step > 0 ? Math.max(0, Math.ceil(-Math.log10(step / unit) - 1e-9)) : 2;
	const digits = Math.min(12, needed);
	return new Intl.NumberFormat("en-US", {
		notation: "compact",
		minimumFractionDigits: digits > 2 ? digits : 0,
		maximumFractionDigits: Math.max(2, digits),
	}).format(size < step / 2 ? 0 : v);
}

/**
 * A tick formatter for a linear axis: every label gets the decimals its tick
 * step needs, no more, no fewer -- so a gamma axis reads 0.000, 0.005, 0.010
 * instead of 0e+0, 5e-3, 0.01, 0.01 (two ticks rounded to one label).
 * `numTicks` must be the count the axis asks its scale for.
 */
export function stepFormat(
	domain: [number, number],
	numTicks: number,
): (v: number) => string {
	const step = tickStep(domain, numTicks);
	return (v) => stepFixed(v, step);
}

/** The step between a linear scale's ticks, 0 with fewer than two ticks. */
export function tickStep(domain: [number, number], numTicks: number): number {
	const ticks = scaleLinear({ domain }).ticks(numTicks);
	return ticks.length > 1 ? Math.abs(ticks[1]! - ticks[0]!) : 0;
}

/** `v` with the decimals a tick step of `step` needs (2 without a step),
 * and a zero that is never "-0" or "1e-17": a Cartesian `yFormat`. */
export function stepFixed(v: number, step: number): string {
	const decimals =
		step > 0
			? Math.min(12, Math.max(0, Math.ceil(-Math.log10(step) - 1e-9)))
			: 2;
	return (Math.abs(v) < step / 2 ? 0 : v).toFixed(decimals);
}

/**
 * A fraction as a percent tick label, with the decimals its tick step needs
 * (issue 720): a fixed 0 decimals gave "21%, 21%, 20%, 20%" for a 0.25 %
 * step. Cartesian passes the step as the formatter's second argument.
 */
export function percentTick(v: number, step: number): string {
	return `${stepFixed(v * 100, step * 100)}%`;
}

/**
 * Ticks for a log axis at 1, 2 and 5 times each power of ten inside the
 * domain, thinned to 1 and 10 per decade when the domain spans many decades:
 * a log scale's own ticks put nine labels per decade on top of each other.
 */
export function logTicks([lo, hi]: [number, number]): number[] {
	if (!(lo > 0) || !(hi > lo)) return [];
	const decades = Math.log10(hi / lo);
	const mantissas = decades > 3 ? [1] : decades > 1.5 ? [1, 3] : [1, 2, 5];
	const out: number[] = [];
	for (let e = Math.floor(Math.log10(lo)); e <= Math.ceil(Math.log10(hi)); e++)
		for (const m of mantissas) {
			const v = m * 10 ** e;
			if (v >= lo * (1 - 1e-9) && v <= hi * (1 + 1e-9)) out.push(v);
		}
	// A domain narrower than one 1-2-5 step: label its two ends instead.
	return out.length >= 2 ? out : [lo, hi];
}

/** The index of the point of an ascending `x` nearest to `v`. */
export function nearestIndex(x: number[], v: number): number {
	let lo = 0;
	let hi = x.length - 1;
	while (hi - lo > 1) {
		const mid = (lo + hi) >> 1;
		if (x[mid]! <= v) lo = mid;
		else hi = mid;
	}
	return hi > lo && x[hi]! - v < v - x[lo]! ? hi : lo;
}
