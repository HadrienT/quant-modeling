import type { BacktestHedging } from "@/shared/api";
import { num } from "./hedging";

/**
 * What the hedging page says in words about a result. The figures are the
 * engine's; this only picks and compares them.
 */

export type HedgeResult = BacktestHedging["hedges"][number];
export type FrequencyPoint = NonNullable<
	BacktestHedging["frequency"]
>["points"][number];

/** The result of the method studied in detail. */
export const focusOf = (d: BacktestHedging): HedgeResult =>
	d.hedges.find((h) => h.hedge === d.focus) ?? d.hedges[0]!;

/** "1 time in 20" for 0.05. */
export const oneIn = (p: number) => {
	const n = 1 / p;
	return Math.abs(n - Math.round(n)) < 0.01
		? `1 time in ${Math.round(n)}`
		: `${num(100 * p, 1)}% of the time`;
};

/** Whether the option is traded at the hedger's own fixed volatility. The
 * engine's premium is then that price, not the simulated market's. */
export const atHedgeVolatility = (hedge: HedgeResult["hedge"]) =>
	hedge === "black_scholes_fixed";

/** What the premium of a method is, in words. */
export const premiumName = (hedge: HedgeResult["hedge"]) =>
	atHedgeVolatility(hedge) ? "price at the hedge volatility" : "fair price";

/** The price to quote with a margin, and the volatility it stands for (the
 * margin over the vega, to first order). No volatility when it would move by
 * more than its own level: the vega is too small for a first order to hold. */
export function quote(d: BacktestHedging, h: HedgeResult, margin: number) {
	const sign = d.side === "seller" ? 1 : -1;
	const move = margin / h.inception_vega;
	return {
		price: d.premium + sign * margin,
		volatility:
			h.inception_vega > 0 && Math.abs(move) < h.inception_volatility
				? h.inception_volatility + sign * move
				: null,
	};
}

/**
 * The fewest rebalancings whose margin cannot be told from the lowest one:
 * past it, hedging more often brings nothing the simulation can measure.
 */
export function bestFrequency(points: FrequencyPoint[]): number {
	const margin = (p: FrequencyPoint) => p.margins.loss_probability;
	const lowest = points.reduce((a, b) =>
		(margin(b).value ?? Infinity) < (margin(a).value ?? Infinity) ? b : a,
	);
	const bar = margin(lowest).upper ?? margin(lowest).value ?? Infinity;
	return points.findIndex((p) => (margin(p).value ?? Infinity) <= bar);
}

/**
 * The share of the risk at the second-to-last halving that is still there at
 * the highest frequency: 1/2 for four times the dates when only the dates
 * matter (Derman and Kamal), near 1 when the risk comes from elsewhere.
 */
export function remainingRisk(points: FrequencyPoint[]) {
	const last = points[points.length - 1]!;
	const from = points.find((p) => 4 * p.rebalances === last.rebalances);
	const a = from?.standard_deviation.value;
	const b = last.standard_deviation.value;
	return from && a && b != null ? { from, last, share: b / a } : null;
}

/** Whether two margins differ by more than their intervals. */
export function compareMargins(before: HedgeResult, after: HedgeResult) {
	const a = before.margins.loss_probability;
	const b = after.margins.loss_probability;
	if ((b.upper ?? 0) < (a.lower ?? 0)) return "lower";
	if ((b.lower ?? 0) > (a.upper ?? 0)) return "higher";
	return "same";
}

/** How often that is, in trading days. */
export function everyDays(maturity: number, rebalances: number) {
	const days = (maturity * 252) / rebalances;
	if (days < 0.95) return `${num(1 / days, 1)} times a trading day`;
	if (days < 1.05) return "every trading day";
	return `every ${num(days, 1).replace(".0", "")} trading days`;
}
