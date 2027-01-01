/** How ScriptGreeks names each model parameter's risk, and its unit. */

/** What each model parameter's sensitivity is called, and its unit. */
const NAMES: Record<string, [name: string, unit: string]> = {
	spot: ["Delta", "per 1.00 of spot"],
	vol: ["Vega", "per 1.00 of vol (÷100 for one vol point)"],
	rate: ["Rho", "per 1.00 of rate (÷10,000 for one bp)"],
	div: ["Dividend yield", "per 1.00 of yield (÷10,000 for one bp)"],
	v0: ["Heston v₀", "initial variance"],
	kappa: ["Heston κ", "mean reversion of the variance"],
	theta: ["Heston θ", "long-run variance"],
	xi: ["Heston ξ", "vol of vol"],
	rho: ["Spot / vol correlation ρ", "model parameter, not the rate greek"],
	jump_intensity: ["Jumps a year λ", "per jump a year"],
	jump_mean: ["Mean log jump μ", "per 1.00 of log-return"],
	jump_vol: ["Spread of a log jump δ", "per 1.00 of log-return"],
	jump_prob_up: ["Share of up-jumps p", "per 1.00 of probability"],
	jump_eta_up: ["Kou η₁, up-jumps", "per 1.00 of 1 / mean log size"],
	jump_eta_down: ["Kou η₂, down-jumps", "per 1.00 of 1 / mean log size"],
	eta: ["Rough Bergomi η", "vol of vol"],
	xi0: ["Rough Bergomi ξ₀", "flat forward variance"],
	// Hull-White rates (a rates product of the library)
	rate_vol: ["Hull-White σ", "per 1.00 of short-rate vol (÷10,000 for one bp)"],
	curve_parallel: [
		"Curve, every quote together",
		"per 1.00 of rate (÷10,000 for the DV01)",
	],
	mean_reversion: ["Hull-White a", "per 1.00 of mean reversion"],
	rho_spot_rate: ["Spot / rate correlation", "per 1.00 of correlation"],
	rho_variance_rate: ["Variance / rate correlation", "per 1.00 of correlation"],
	curve_parallel_recal: [
		"Curve, every quote together, a and σ recalibrated",
		"per 1.00 of rate (÷10,000 for the DV01)",
	],
};

/** A stochastic-vol or jump model's own parameters: shown apart from the
 * market greeks, as model-parameter risks (issue 653). */
export const MODEL_PARAMETER = new Set([
	"v0",
	"kappa",
	"theta",
	"xi",
	"rho",
	"eta",
	"xi0",
	"rho_spot_rate",
	"rho_variance_rate",
	"jump_intensity",
	"jump_mean",
	"jump_vol",
	"jump_prob_up",
	"jump_eta_up",
	"jump_eta_down",
]);

/** A curve factor: a par swap rate the curve was built from, or a pillar's
 * zero rate, by its tenor in years. */
const CURVE = /^(swap_rate|swap_rate_recal|zero)\[([\d.]+)\]$/;

/** A quoted swaption normal vol, `swaption_vol[1x5]`: its risk with a and σ
 * refitted to it. */
const SWAPTION_VOL = /^swaption_vol\[([\d.]+)x([\d.]+)\]$/;

export function describe(
	label: string,
	names: string[] = [],
): [string, string] {
	const curve = CURVE.exec(label);
	if (curve)
		return [
			curve[1] === "zero"
				? `Zero rate at ${curve[2]}Y`
				: `SOFR ${curve[2]}Y par swap rate${
						curve[1] === "swap_rate_recal" ? ", a and σ recalibrated" : ""
					}`,
			"per 1.00 of rate (÷10,000 for one bp)",
		];
	const vol = SWAPTION_VOL.exec(label);
	if (vol)
		return [
			`Swaption vol ${vol[1]}Y into ${vol[2]}Y, a and σ recalibrated`,
			"per 1.00 of normal vol (÷10,000 for one bp)",
		];
	const indexed = /^(\w+)\[(\d+)\]$/.exec(label);
	const [name, unit] = NAMES[indexed ? indexed[1]! : label] ?? [label, ""];
	const i = indexed ? Number(indexed[2]) : -1;
	return indexed
		? [`${name} · ${names[i] ?? `spot(${i})`}`, unit]
		: [name, unit];
}
