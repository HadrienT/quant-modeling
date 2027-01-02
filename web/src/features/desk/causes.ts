import type { DeskBook, DeskTerms } from "@/shared/api";
import { formatDate, formatSigned } from "@/shared/format";

type Term = keyof DeskTerms;

/** The causes of a day, in the order of a desk's report, and what each holds. */
export const CAUSES: { label: string; terms: [Term, string][] }[] = [
	{
		label: "Index",
		terms: [
			["delta", "Delta"],
			["gamma", "Gamma"],
		],
	},
	{
		label: "Volatility",
		terms: [
			["vega_roll", "Strikes sliding along the smile"],
			["vega_level", "Level"],
			["vega_skew", "Slope"],
			["vega_curvature", "Rest of the shape"],
			["vanna", "Cross with the index"],
			["volga", "Second order"],
		],
	},
	{ label: "Time", terms: [["theta", "Theta"]] },
	{
		label: "Rates and dividends",
		terms: [
			["rate", "Rates"],
			["dividend", "Dividends"],
		],
	},
	{ label: "Observation dates", terms: [["event", "Notes observed"]] },
];

export const causeOf = (terms: DeskTerms, cause: (typeof CAUSES)[number]) =>
	cause.terms.reduce((sum, [t]) => sum + terms[t], 0);

export const HEDGES = {
	vega: {
		label: "Forward and option",
		title: "The index by a forward, the vega by one option a note",
	},
	spot: { label: "Forward alone", title: "The index by a forward" },
} as const;

export const REASONS: Record<DeskBook["holes"][number]["reason"], string> = {
	no_quotes: "no usable option quotes",
	model_refused: "the model could not be fitted",
	poor_fit: "the model misses the quotes by more than 1 point of vol",
	unstable_fit: "the value of every note jumps with the fit",
};

/** +$1,234: whole dollars, signed. */
export function money(v: number): string {
	const text = formatSigned(v, "integer");
	return v === 0 ? "$0" : `${text[0]}$${text.slice(1)}`;
}

/** A session's date, read at noon so that no time zone moves it. */
export const sessionDay = (d: string) => formatDate(`${d}T12:00:00Z`);

/** The unexplained as a share of the P&L; on a small P&L it means nothing. */
export function gapShare(actual: number, unexplained: number): string | null {
	if (actual === 0) return null;
	const share = Math.abs(unexplained / actual);
	return share > 9.99
		? "over 10 times the P&L"
		: `${Math.round(100 * share)} % of the P&L`;
}
