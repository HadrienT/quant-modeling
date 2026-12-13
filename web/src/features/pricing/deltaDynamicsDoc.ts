/**
 * Why the delta changes with the tab and the model (issue 559): the smile
 * dynamics each one assumes, with its sources. Every claim about markets or
 * models carries a source below; what each engine holds fixed describes
 * this repository's code.
 */
export const DELTA_DYNAMICS_DOC: { title: string; paragraphs: string[] }[] = [
	{
		title: "Why three deltas",
		paragraphs: [
			"A delta moves the spot and reprices. On a smile, that needs a rule for how each implied vol moves when the spot does, and the market gives none: the rule is an assumption of the model. Derman names three regimes: sticky strike (each strike keeps its implied vol), sticky delta or sticky moneyness (each implied vol stays attached to K/S, so the smile moves with the spot) and the sticky implied tree, the local-vol dynamics (Derman 1999).",
			"For a vanilla of strike K, the chain rule gives delta = Black-Scholes delta + vega × (the move of the strike's implied vol per unit of spot). Under sticky strike the second term is zero; under sticky moneyness it is minus the skew dσ/dK times K/S; under local vol it has the skew's own sign (Bergomi 2016, ch. 2). On an equity smile, whose skew is negative, sticky moneyness thus gives the largest call delta and local vol the smallest; their gaps are about vega × skew.",
		],
	},
	{
		title: "What each tab assumes here",
		paragraphs: [
			"Analytic: Black-Scholes at the implied vol of the smile at the option's strike, held when the spot moves: sticky strike. On typed inputs, one flat vol: with no smile, sticky strike and sticky moneyness coincide.",
			"PDE and Monte Carlo under local vol: the local-vol surface σ(S, t) is held fixed in absolute spot, so implied vols move when the spot does. Hagan, Kumar, Lesniewski and Woodward show that this dynamics moves the smile in the direction opposite to the spot, against what the market usually does, and that local-vol hedges are then wrong (Hagan et al. 2002).",
			"Monte Carlo under Heston or rough Bergomi: these models are homogeneous in the spot, so their smile in K/S does not move with it: sticky moneyness (Bergomi 2016, ch. 2). Under SLV the Heston part is homogeneous but the leverage function sits on a grid of absolute spot, so its delta lies between the local-vol and the sticky-moneyness ones; the label says sticky moneyness, which its delta on SPY came closest to.",
			"Gamma is the derivative of that delta and assumes the same dynamics; it is labelled the same way.",
		],
	},
	{
		title: "Which one to use",
		paragraphs: [
			"None of them is the delta. Bergomi measures the regime by the skew stickiness ratio, the move of the at-the-money vol per unit of log-spot divided by the skew: 0 for sticky moneyness, 1 for sticky strike, and about 2 at short maturities for local vol (Bergomi 2016, ch. 2). The market's ratio is an empirical quantity that changes with the regime (Derman 1999); a hedge chooses a dynamics, and the difference between these deltas is the size of that choice.",
		],
	},
	{
		title: "Sources",
		paragraphs: [
			"Derman, “Regimes of Volatility”, Risk 12(4), 55–59, 1999.",
			"Hagan, Kumar, Lesniewski & Woodward, “Managing Smile Risk”, Wilmott Magazine, 84–108, 2002.",
			"Bergomi, Stochastic Volatility Modeling, Chapman & Hall/CRC, 2016, ch. 2 (local volatility; the skew stickiness ratio).",
		],
	},
];
