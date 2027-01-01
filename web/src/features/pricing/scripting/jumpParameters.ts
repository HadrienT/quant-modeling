/** A model parameter as the page edits it: name, label, smallest and largest
 * value the API takes (ModelOverrides). */
export type ParameterRow = [
	name: string,
	label: string,
	min: number,
	max: number,
];

export const HESTON_ROWS: ParameterRow[] = [
	["v0", "v₀ initial variance", 1e-6, 4],
	["kappa", "κ mean reversion", 1e-4, 50],
	["theta", "θ long-run variance", 1e-6, 4],
	["xi", "ξ vol of vol", 1e-4, 10],
	["rho", "ρ spot / vol correlation", -0.999, 0.999],
];

const INTENSITY: ParameterRow = ["jump_intensity", "λ jumps a year", 0, 50];
const DIFFUSION: ParameterRow = ["sigma", "σ vol between jumps", 1e-4, 5];
const LOGNORMAL: ParameterRow[] = [
	INTENSITY,
	["jump_mean", "μ mean log jump", -1.5, 1.5],
	["jump_vol", "δ spread of a log jump", 0, 1.5],
];

/** The models with jumps and their parameters, in the API's order. */
export const JUMP_ROWS = {
	bates: [...HESTON_ROWS, ...LOGNORMAL],
	merton: [DIFFUSION, ...LOGNORMAL],
	kou: [
		DIFFUSION,
		INTENSITY,
		["jump_prob_up", "p share of up-jumps", 0, 1],
		["jump_eta_up", "η₁ up-jumps, 1 / mean log size", 1.0001, 1000],
		["jump_eta_down", "η₂ down-jumps, 1 / mean log size", 1e-4, 1000],
	],
} satisfies Record<string, ParameterRow[]>;

export type JumpModel = keyof typeof JUMP_ROWS;

export const isJumpModel = (m: string): m is JumpModel => m in JUMP_ROWS;
