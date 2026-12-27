/** One sentence under the button: what the computation is for. */
export const MARKET_VEGA_LEAD =
	"Breaks the product's vega down by quoted option: for each implied vol the model was calibrated to, how much the price moves if that one quote rises by 1 vol point and the model is refitted. It shows which options carry the product's volatility risk, hence which ones would hedge it.";

/** How to read a local-vol result, under it. */
export const LOCAL_VOL_READING =
	"Each number is the price change for +1 vol point on that one quote. Moving a quote refits its whole smile, so neighbouring quotes can carry opposite signs; the maturity totals and the parallel vega are the robust figures. Short maturities may show offsetting values the discretised Dupire grid does not cancel exactly (issue #82).";

/** How to read a Heston result, under it. */
export const HESTON_READING =
	"Each number is the price change for +1 vol point on that one implied vol, Heston refitted to the whole surface. Its five parameters are shared by every maturity, so a quote far from the product still moves its price, and neighbouring quotes can carry opposite signs; the maturity totals and the parallel vega are the robust figures.";

/** The explanation of the vega by quoted option, opened on demand. */
export const MARKET_VEGA_DOC: { title: string; paragraphs: string[] }[] = [
	{
		title: "What it answers",
		paragraphs: [
			"The Vega of the results panel is one number: the price change when every volatility moves up together. A real volatility surface never moves that way; short and long maturities, low and high strikes move separately.",
			"This computation gives one vega per listed option instead. Each number is the price change for +1 vol point (0.20 to 0.21) on that single quote, the rest of the chain unchanged. Their sum is the parallel vega shown at the top of the result.",
		],
	},
	{
		title: "How to read the surface",
		paragraphs: [
			"One axis is the maturity of the listed option, the other its strike as log-moneyness ln(K/F), 0 being at the forward. The height and colour of a cell are the summed vegas of the quotes that fall in it; a cell with no listed option is left empty.",
			"A mostly flat surface is the expected result, not a failure: a product depends on a small part of the chain. A one-year call only reacts to the quotes near its strike on the listed maturities around its expiry, and to nothing that expires later. A barrier adds a second zone near the barrier level. The few cells that stand out are the answer; the flat part says the product is indifferent to those options.",
			"A positive value means the product gains when that option's implied vol rises, a negative one that it loses.",
		],
	},
	{
		title: "How it is computed",
		paragraphs: [
			"The product is priced by Monte-Carlo under a local volatility calibrated on the stored chain: an SVI smile is fitted to each listed maturity, and the Dupire formula turns these smiles into the local volatility grid.",
			"AAD (adjoint algorithmic differentiation) then runs the computation backwards once and returns the sensitivity of the price to every point of that grid, where bumping each point would take one full re-pricing per point. The same backward pass continues through the Dupire formula and through each SVI fit, down to the quoted implied vols.",
		],
	},
	{
		title: "Under Heston",
		paragraphs: [
			"Heston's five parameters (initial and long-run variance, mean reversion, vol of vol, correlation) are refitted to the surface every day, move together and are not traded: a desk does not hedge them as such. The Pricing page still shows them, under Model-parameter risks.",
			"This computation takes them to the quotes. The price's risk to each parameter comes from the same Monte-Carlo run as the Pricing page (the adjoint, or common-random-number bumps where the Feller condition fails), and how each parameter moves with each quoted vol comes from the calibration itself: at its optimum the gradient of its least squares is zero, so the implicit function theorem gives the move of the fit without fitting again. The product of the two is the vega by quoted option.",
			"The quotes are the implied vols Heston is fitted to: the stored surface's smiles read at fixed moneynesses per maturity, not the listed options one by one.",
		],
	},
	{
		title: "What to trust",
		paragraphs: [
			"The ± is the Monte-Carlo standard error, measured on 8 independent batches. The parallel vega and the totals by maturity are the robust figures. A single quote is more fragile: moving it refits the whole smile of its maturity (under Heston, the whole surface), so two neighbouring quotes can show opposite signs that cancel in the total.",
		],
	},
	{
		title: "Sources",
		paragraphs: [
			"Savine, Modern Computational Finance: AAD and Parallel Simulations, Wiley, 2018, ch. 13 (check-pointing and calibration; the Dupire superbucket).",
			"Dupire, “Pricing with a Smile”, Risk 7(1), 18–20, 1994.",
			"Gatheral & Jacquier, “Arbitrage-free SVI volatility surfaces”, Quantitative Finance 14(1), 59–71, 2014.",
			"Heston, “A Closed-Form Solution for Options with Stochastic Volatility with Applications to Bond and Currency Options”, Review of Financial Studies 6(2), 327–343, 1993.",
			"Bergomi, Stochastic Volatility Modeling, CRC Press, 2016, ch. 1–2 (what a desk hedges: vanillas, not model parameters).",
		],
	},
];
