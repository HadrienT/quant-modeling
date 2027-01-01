/**
 * Which smile dynamics a delta (and its gamma) assumes: what the pricer holds
 * fixed when it moves the spot (issue 559). The same European call on the
 * same market gives three different deltas on the three tabs, and each is
 * right under its own assumption; the label says which one the row is.
 */
export type SmileDynamics = {
	/** the badge next to the delta and gamma rows */
	label: "sticky strike" | "local vol" | "sticky moneyness";
	/** what stays fixed when the spot moves, one sentence */
	holds: string;
};

const STICKY_STRIKE: SmileDynamics = {
	label: "sticky strike",
	holds:
		"Each strike keeps its implied vol when the spot moves: the Black-Scholes delta at the strike's vol.",
};

/**
 * Flat Black-Scholes (a typed vol, or the model black_scholes on any
 * engine): one vol, which does not move with the spot. With no smile, sticky
 * strike and sticky moneyness coincide, so the delta is Black-Scholes's at
 * that single vol, which is what "sticky strike" names; "local vol" or
 * "sticky moneyness" would suggest a smile that moves, and there is none.
 */
const FLAT: SmileDynamics = {
	label: "sticky strike",
	holds:
		"One flat vol, which does not move with the spot: the Black-Scholes delta at that vol (with no smile, sticky strike and sticky moneyness coincide).",
};

const LOCAL_VOL: SmileDynamics = {
	label: "local vol",
	holds:
		"The local-vol surface stays fixed in spot and time, so the implied smile moves against the spot.",
};

const STICKY_MONEYNESS: SmileDynamics = {
	label: "sticky moneyness",
	holds:
		"The smile moves with the spot: each implied vol stays attached to its moneyness K/S.",
};

/**
 * The dynamics a result's delta assumes, from the engine tab and the model
 * the response says it priced under (`model_choice.model`); null when no
 * equity smile is involved (a rates product, Hull-White) or the model is not
 * known here, rather than a label that could be wrong.
 *
 * - analytic: Black-Scholes at the strike's smile vol, so sticky strike; on
 *   typed inputs, at the one typed vol (see FLAT);
 * - black_scholes on the PDE or Monte Carlo tab: flat vol (see FLAT);
 * - local_vol: the surface is a function of absolute spot and time;
 * - heston, rough_bergomi, bates, merton, kou: homogeneous of degree one in the spot, so the
 *   smile in K/S does not move: sticky moneyness;
 * - slv: the Heston part is homogeneous, but the leverage function is held
 *   on an absolute spot grid, so its dynamics lie between local vol and
 *   sticky moneyness (where depends on the mixing); on SPY its delta measured
 *   next to the model-free sticky-moneyness one (issue 559), hence the label.
 */
export function smileDynamics({
	engine,
	model,
	rates,
	typed,
}: {
	engine: string;
	/** the response's model_choice.model, when it has one */
	model?: string | null;
	/** a rates product: no equity smile */
	rates: boolean;
	/** typed inputs: the analytic tab then prices at one flat vol */
	typed: boolean;
}): SmileDynamics | null {
	if (rates || model === "hull_white") return null;
	if (engine === "analytic") return typed ? FLAT : STICKY_STRIKE;
	switch (model) {
		case "black_scholes":
			return FLAT;
		case "local_vol":
			return LOCAL_VOL;
		case "heston":
		case "slv":
		case "rough_bergomi":
		case "bates":
		case "merton":
		case "kou":
			return STICKY_MONEYNESS;
		default:
			return null;
	}
}

/** The one line under the greeks, whatever the label. */
export const DYNAMICS_NOTE =
	"Delta and gamma depend on how the smile moves with the spot. Sticky strike, local vol and sticky moneyness deltas differ by about vega × skew; none of them is “the” delta.";
