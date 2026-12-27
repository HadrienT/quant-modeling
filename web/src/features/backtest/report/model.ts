import type { BacktestMetric } from "@/shared/api";

/**
 * Pure helpers of the strategy report (quant-backtest B14, ADR-016). The
 * report is data: the page knows the contract's shape (sections of figures,
 * charts, tables and omissions), not its content, so a section, a figure or a
 * chart the engine adds later is drawn without a change here. Only the
 * section titles are the page's words; a name it does not know is shown as
 * the engine spells it.
 */

/** The page's title and one line for each section of B14 §2. */
export const SECTIONS: Record<string, { title: string; about: string }> = {
	identity: {
		title: "Identity",
		about: "What ran, on which data, with which engine and settings.",
	},
	headline: {
		title: "Headline",
		about: "The run's returns and risk, each with its interval.",
	},
	wealth: {
		title: "Wealth",
		about: "The run against the portfolios that need no estimate.",
	},
	drawdowns: {
		title: "Drawdowns",
		about:
			"Falls from a previous high, against those of a random walk with the same drift and volatility.",
	},
	rolling: { title: "Rolling", about: "The figures over a moving window." },
	calendar: { title: "Calendar", about: "Returns by month and by year." },
	distribution: {
		title: "Distribution",
		about: "The returns against a normal law with their mean and deviation.",
	},
	smoothing: {
		title: "Smoothing",
		about:
			"Autocorrelation of the returns, the mark of smoothed or illiquid prices.",
	},
	manipulation_proof: {
		title: "Manipulation-proof",
		about: "A measure that leverage or options cannot inflate.",
	},
	exposure: {
		title: "Exposure",
		about: "What was held, and how much of the value it was.",
	},
	attribution: {
		title: "Attribution and timing",
		about: "Alpha and loadings, and whether the run timed the market.",
	},
	costs: {
		title: "Costs and capacity",
		about:
			"What trading cost, and how much it could cost before the edge is gone.",
	},
	crises: {
		title: "Crises",
		about: "The run in each named market crisis its window covers.",
	},
	validation: {
		title: "Validation",
		about: "The run among every trial of its research family.",
	},
	data_quality: {
		title: "Data quality",
		about: "What the engine found wrong in the data it read.",
	},
};

/** "max_drawdown" → "Max drawdown"; the engine's other words kept. */
export const humanize = (name: string) =>
	name.replace(/_/g, " ").replace(/^./, (c) => c.toUpperCase());

export const sectionTitle = (name: string) =>
	SECTIONS[name]?.title ?? humanize(name);

const SIG = new Intl.NumberFormat("en-US", { maximumSignificantDigits: 4 });
const INT = new Intl.NumberFormat("en-US", { maximumFractionDigits: 0 });
const PCT = new Intl.NumberFormat("en-US", {
	minimumFractionDigits: 2,
	maximumFractionDigits: 2,
});
const minus = (s: string) => s.replace("-", "−");

/** A figure has no unit in the contract (only charts and tables do): four
 * significant digits, its convention says what it measures. */
export const figureValue = (v: number | null | undefined) =>
	v == null ? "n/a" : minus(SIG.format(v));

/** A value in the unit a chart or a table names. */
export function unitValue(
	unit: string,
	v: number | string | null | undefined,
): string {
	if (v == null) return "";
	if (typeof v === "string") return v;
	if (/^(return|fraction\b)/.test(unit))
		return `${minus(PCT.format(v * 100))}%`;
	if (unit === "year") return String(v);
	if (unit === "count" || unit === "periods") return INT.format(v);
	return minus(SIG.format(v));
}

/** An estimate's interval, or why it has none. */
export function intervalText(m: BacktestMetric): string {
	if (m.lower == null || m.upper == null) return "no interval";
	if (m.lower === m.upper) return "point value, no interval";
	return `[${figureValue(m.lower)}, ${figureValue(m.upper)}]`;
}

export const confidenceText = (m: BacktestMetric) =>
	m.confidence == null ? "" : `${Math.round(m.confidence * 100)}%`;
