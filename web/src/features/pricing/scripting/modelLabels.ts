import type { ScriptModel } from "@/shared/api";

/** How each scripting model is named on the page. */
export const MODEL_LABELS: Record<ScriptModel, string> = {
	auto: "Auto — the model this script needs",
	black_scholes: "Black-Scholes (flat vol)",
	local_vol: "Local vol (market surface)",
	heston: "Heston (calibrated)",
	slv: "Stochastic-local vol (calibrated)",
	bates: "Bates: Heston + jumps (calibrated)",
	merton: "Merton: flat vol + jumps (calibrated)",
	kou: "Kou: flat vol + two-sided jumps (calibrated)",
	rough_bergomi: "Rough Bergomi (calibrated)",
	hull_white: "Hull-White rates + flat equity vol",
	heston_hull_white: "Heston + Hull-White rates (calibrated)",
};
