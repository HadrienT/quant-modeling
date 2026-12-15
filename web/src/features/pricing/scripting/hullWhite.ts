import type { Schemas } from "@/shared/api";

export type HullWhiteInputs = Schemas["HullWhiteInputs"];

export const DEFAULT_HULL_WHITE: HullWhiteInputs = {
	mean_reversion: 0.03,
	sigma: 0.01,
	rho: 0,
	// Heston-Hull-White's form: the equity-rate correlation from its weekly
	// history unless "Typed value" is picked (decided 2026-12-15).
	rho_historical: true,
	rho_variance: 0,
	// Heston-Hull-White's prices at other equity-rates correlations: off,
	// about a minute of computing, beyond the pricing route's 20 s budget.
	rho_spot_rate_risk: false,
	currency: "USD",
	curve: "government",
};

/**
 * The request's hull_white block. Under Heston-Hull-White, `rho_historical`
 * is the form's choice: when set, neither rho nor the switch is sent, so the
 * API takes its default, the two-year weekly history (0 with a warning when
 * the ticker has none); a typed rho is always sent, 0 included. A
 * variance-rate correlation left at 0 is not sent, so the response names it
 * as the default and says why.
 */
export function hullWhiteRequest(
	model: string,
	hw: HullWhiteInputs,
): { hull_white?: Partial<HullWhiteInputs> } {
	if (model === "hull_white") {
		const {
			rho_historical: _h,
			rho_variance: _v,
			rho_spot_rate_risk: _r,
			...rest
		} = hw;
		return { hull_white: rest };
	}
	if (model !== "heston_hull_white") return {};
	const { rho, rho_variance, rho_historical, ...rest } = hw;
	return {
		hull_white: {
			...rest,
			...(rho_historical ? {} : { rho }),
			...(rho_variance ? { rho_variance } : {}),
		},
	};
}
