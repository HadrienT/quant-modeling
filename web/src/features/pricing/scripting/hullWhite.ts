import type { Schemas } from "@/shared/api";

export type HullWhiteInputs = Schemas["HullWhiteInputs"];

export const DEFAULT_HULL_WHITE: HullWhiteInputs = {
	mean_reversion: 0.03,
	sigma: 0.01,
	rho: 0,
	rho_historical: false,
	rho_variance: 0,
	currency: "USD",
	curve: "government",
};

/**
 * The request's hull_white block. Under Heston-Hull-White a correlation left
 * at its default 0 is not sent, so the response names it as the default
 * and says why rather than "typed"; the historical estimate replaces the
 * typed equity-rate one.
 */
export function hullWhiteRequest(
	model: string,
	hw: HullWhiteInputs,
): { hull_white?: Partial<HullWhiteInputs> } {
	if (model === "hull_white") {
		const { rho_historical: _h, rho_variance: _v, ...rest } = hw;
		return { hull_white: rest };
	}
	if (model !== "heston_hull_white") return {};
	const { rho, rho_variance, rho_historical, ...rest } = hw;
	return {
		hull_white: {
			...rest,
			...(rho_historical ? { rho_historical } : rho ? { rho } : {}),
			...(rho_variance ? { rho_variance } : {}),
		},
	};
}
