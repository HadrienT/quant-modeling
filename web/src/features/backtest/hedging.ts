import type { BacktestHedgingRequest, BacktestMetric } from "@/shared/api";
import { formatFixed } from "@/shared/format";

/** The hedges the engine knows, in the page's order, with what each is. */
export const HEDGES = [
	{
		id: "black_scholes_fixed",
		label: "Black-Scholes, fixed vol",
		help: "The textbook hedge: the volatility is set on the first day and never changed.",
	},
	{
		id: "black_scholes_implied",
		label: "Black-Scholes, implied vol",
		help: "The same formula with the volatility read again from the option's price at each date. What most desks start from.",
	},
	{
		id: "skew_adjusted",
		label: "Skew-adjusted",
		help: "Corrects the previous one for volatility that tends to rise when prices fall: the vega times the slope of the smile, dσ/dK, is added (Derman, 1999).",
	},
	{
		id: "minimum_variance",
		label: "Minimum variance",
		help: "Learns that correction from past moves instead (Hull and White, 2017), here on other simulated markets than the ones it is judged on.",
	},
	{
		id: "true_model",
		label: "Ideal delta, true model known",
		help: "The hedge of a trader who knows exactly how the simulated market works. Nobody does: it shows the best that trading the underlying alone can do.",
	},
] as const;

export type HedgeId = (typeof HEDGES)[number]["id"];
export const hedgeLabel = (id: string) =>
	HEDGES.find((h) => h.id === id)?.label ?? id;

/** The simulated markets, from the easiest to hedge to the hardest. */
export const WORLDS = [
	{
		id: "black_scholes",
		label: "Constant volatility (Black-Scholes)",
		help: "Prices move smoothly and their volatility never changes. The easiest market to hedge: what is left comes from hedging only so many times.",
	},
	{
		id: "merton",
		label: "Constant volatility with jumps (Merton)",
		help: "Prices also jump, without warning. No trade made after a jump undoes it, so some risk always stays.",
	},
	{
		id: "heston",
		label: "Moving volatility (Heston)",
		help: "The volatility itself goes up and down, most often up when prices fall. Trading the underlying alone does not protect against it.",
	},
	{
		id: "bates",
		label: "Moving volatility with jumps (Bates)",
		help: "Both at once: the volatility moves and prices jump. The hardest market here.",
	},
	{
		id: "ticker",
		label: "Moving volatility, fitted to a ticker",
		help: "The Heston model with the parameters that best match a ticker's stored option prices.",
	},
] as const;

export type WorldKind = (typeof WORLDS)[number]["id"];
export const hasJumps = (w: WorldKind) => w === "merton" || w === "bates";
export const hasHeston = (w: WorldKind) => w === "heston" || w === "bates";

/** The form, as typed: percents as the page shows them. */
export type HedgingForm = {
	world: WorldKind;
	ticker: string;
	spot: string;
	ratePct: string;
	dividendPct: string;
	volPct: string;
	v0: string;
	kappa: string;
	theta: string;
	xi: string;
	rho: string;
	jumpIntensity: string;
	jumpMeanPct: string;
	jumpVolPct: string;
	side: "seller" | "buyer";
	strikePct: string;
	maturity: string;
	isCall: boolean;
	hedges: HedgeId[];
	focus: HedgeId;
	lossPct: string;
	frequencies: boolean;
	vega: boolean;
	vegaStrikePct: string;
	vegaMaturity: string;
	vegaCostPct: string;
	rebalances: string;
	paths: string;
	seed: string;
	costBps: string;
};

export const DEFAULT_FORM: HedgingForm = {
	world: "heston",
	ticker: "SPY",
	spot: "100",
	ratePct: "4",
	dividendPct: "0",
	volPct: "20",
	v0: "0.04",
	kappa: "2",
	theta: "0.04",
	xi: "0.5",
	rho: "-0.7",
	jumpIntensity: "1",
	jumpMeanPct: "-10",
	jumpVolPct: "10",
	side: "seller",
	strikePct: "100",
	maturity: "0.5",
	isCall: true,
	hedges: ["black_scholes_implied", "skew_adjusted", "true_model"],
	focus: "black_scholes_implied",
	lossPct: "5",
	frequencies: true,
	vega: false,
	vegaStrikePct: "100",
	vegaMaturity: "1",
	vegaCostPct: "1",
	rebalances: "50",
	paths: "5000",
	seed: "1",
	costBps: "5",
};

/** Paths at most per world (the API's bound: a Heston world prices the option
 * on every path at every date). */
export const maxPaths = (world: WorldKind) =>
	world === "black_scholes" ? 50_000 : 10_000;

/** The method studied in detail: the one chosen while it is ticked. */
export const studied = (f: HedgingForm): HedgeId =>
	f.hedges.includes(f.focus) ? f.focus : (f.hedges[0] ?? f.focus);

export function hedgingRequest(f: HedgingForm): BacktestHedgingRequest {
	const n = Number;
	const heston = {
		v0: n(f.v0),
		kappa: n(f.kappa),
		theta: n(f.theta),
		xi: n(f.xi),
		rho: n(f.rho),
	};
	const common = {
		spot: n(f.spot),
		rate: n(f.ratePct) / 100,
		dividend_yield: n(f.dividendPct) / 100,
		volatility: n(f.volPct) / 100,
		...heston,
		jump_intensity: n(f.jumpIntensity),
		jump_mean: n(f.jumpMeanPct) / 100,
		jump_vol: n(f.jumpVolPct) / 100,
	};
	return {
		world:
			f.world === "ticker"
				? { ...common, model: "heston", ticker: f.ticker.trim().toUpperCase() }
				: { ...common, model: f.world, ticker: null },
		strike: n(f.strikePct) / 100,
		maturity: n(f.maturity),
		is_call: f.isCall,
		hedges: f.hedges,
		hedge_volatility: null,
		rebalances: n(f.rebalances),
		paths: n(f.paths),
		seed: n(f.seed),
		cost_rate: n(f.costBps) / 10_000,
		confidence: 0.95,
		side: f.side,
		loss_probability: n(f.lossPct) / 100,
		focus: studied(f),
		frequency_study: f.frequencies,
		vega_hedge: f.vega
			? {
					strike: n(f.vegaStrikePct) / 100,
					maturity: n(f.vegaMaturity),
					cost_rate: n(f.vegaCostPct) / 100,
				}
			: null,
	};
}

/** A figure of the page, with a true minus sign. */
export const num = (v: number | null | undefined, digits = 2) =>
	v == null ? "n/a" : formatFixed(v, digits).replace("-", "−");

/** "value ± half-width" of a metric's interval, in currency. */
export function withInterval(m: BacktestMetric | null | undefined, digits = 3) {
	if (!m || m.value == null) return "n/a";
	const v = num(m.value, digits);
	if (m.lower == null || m.upper == null) return v;
	return `${v} ± ${num((m.upper - m.lower) / 2, digits)}`;
}

export const SOURCES = {
	leland:
		"Leland, H. (1985). Option pricing and replication with transactions costs. Journal of Finance 40(5).",
	merton:
		"Merton, R. (1976). Option pricing when underlying stock returns are discontinuous. Journal of Financial Economics 3.",
	bates:
		"Bates, D. (1996). Jumps and stochastic volatility. Review of Financial Studies 9(1).",
	dermanKamal:
		"Derman, E. & Kamal, M. (1999). When you cannot hedge continuously: the corrections of Black-Scholes. Risk 12(1).",
	derman: "Derman, E. (1999). Regimes of volatility. Risk 12(4).",
	hullWhite:
		"Hull, J. & White, A. (2017). Optimal delta hedging for options. Journal of Banking & Finance 82.",
	heston:
		"Heston, S. (1993). A closed-form solution for options with stochastic volatility. Review of Financial Studies 6(2).",
} as const;
