import type {
	BacktestOptions,
	BacktestOptionsRequest,
	OptionHistory,
} from "@/shared/api";
import type { Period } from "../state";

/** A put-write in the language of quant-backtest B18: sell the first put
 * below the money of the next expiry, collateralised in full, and hold it to
 * its settlement. */
export const DEFAULT_SCRIPT = `strategy "Put-write"
underlying SPX
schedule roll at_expiry
options short put(expiry=first_after, days=25, strike=atm_below)
size collateral(100%)
costs fill(half_spread=50%)
`;

type SourceSpan = BacktestOptions["data"]["sources"][number];

/** What the page says of a source: the run picks it, never the user. */
export const SOURCES: Record<
	SourceSpan["source"],
	{ label: string; quotes: string }
> = {
	thetadata: { label: "ThetaData", quotes: "at 17:15 New York" },
	optionsdx: { label: "OptionsDX", quotes: "at 16:00 New York" },
	"github-mirror": {
		label: "a public archive of ETF chains",
		quotes: "at the close",
	},
};

export const ROOT_TITLES: Record<string, string> = {
	SPX: "S&P 500 monthlies, settled at the open (AM)",
	SPXW: "S&P 500 weeklies, settled at the close (PM)",
};

/** The root a script names on its `underlying` line, which is the run's. */
const UNDERLYING = /^([ \t]*underlying[ \t]+)([A-Za-z.]+)/m;
export const rootOf = (script: string) => UNDERLYING.exec(script)?.[2] ?? "";
export const withRoot = (script: string, root: string) =>
	script.replace(UNDERLYING, `$1${root}`);

export type OptionsForm = {
	script: string;
	start: string;
	end: string;
	equity: string;
	maxExpiryDays: string;
	bandPct: string;
};

export const DEFAULT_FORM: OptionsForm = {
	script: DEFAULT_SCRIPT,
	start: "2024-01-02",
	end: "2025-12-31",
	equity: "1000000",
	maxExpiryDays: "70",
	bandPct: "25",
};

export function optionsRequest(f: OptionsForm): BacktestOptionsRequest {
	return {
		script: f.script,
		root: rootOf(f.script),
		start: f.start,
		end: f.end,
		initial_equity: Number(f.equity),
		max_expiry_days: Number(f.maxExpiryDays),
		max_abs_log_moneyness: Number(f.bandPct) / 100,
	};
}

/** The last day less `years`, as the API counts them. */
function yearsBefore(day: string, years: number): string {
	const d = new Date(`${day}T00:00:00Z`);
	d.setUTCFullYear(d.getUTCFullYear() - years);
	return d.toISOString().slice(0, 10);
}

/** Why a run cannot start, null when it can. */
export function runProblem(
	f: OptionsForm,
	histories: OptionHistory[],
): string | null {
	const root = rootOf(f.script);
	if (!root) return "The script names no underlying.";
	const held = histories.find((h) => h.root === root);
	if (!held) return `No option history is stored for ${root}.`;
	const years =
		(Date.parse(f.end) - Date.parse(f.start)) / (365.25 * 86_400_000);
	if (!(years > 0)) return "The start date must be before the end date.";
	if (f.start < held.first || f.start >= held.last)
		return `The ${root} options are stored from ${held.first} to ${held.last}: start within these days.`;
	if (years > held.max_years + 0.01)
		return `A run on ${root} covers at most ${held.max_years} years.`;
	return null;
}

/**
 * The run of a script the assistant wrote, on the page's period: the days of it
 * that are stored, the last ones when the longest run is shorter. Null when
 * there is none. The expiries read reach past the ones the script looks for.
 */
export function planRun(
	script: string,
	period: Period,
	histories: OptionHistory[],
	equity: number,
): OptionsForm | null {
	const held = histories.find((h) => h.root === rootOf(script));
	if (!held) return null;
	const end = period.end < held.last ? period.end : held.last;
	const start = [period.start, held.first, yearsBefore(end, held.max_years)]
		.sort()
		.at(-1)!;
	if (start >= end) return null;
	const days = Number(/\bdays\s*=\s*(\d+)/.exec(script)?.[1] ?? 0);
	return {
		...DEFAULT_FORM,
		start,
		end,
		script,
		equity: String(equity),
		maxExpiryDays: String(Math.min(400, Math.max(70, days + 45))),
	};
}

/** The P&L parts, in the order they add up to the equity's change; those of
 * the shares only when the run held some. */
export const PNL_PARTS = [
	["premiums", "Premiums", "Received minus paid, at the fill price"],
	["settlements", "Settlements", "Paid or received at expiry"],
	["underlying_moves", "Shares", "The change in value of the shares held"],
	["dividends", "Dividends", "Received on the shares held"],
	["interest", "Interest on cash", "At the 3-month Treasury rate"],
	["open_value", "Open options", "Their mark on the last day"],
	["costs", "Costs", "The share of the half-spread paid on each fill"],
] as const;

/** The distinct dates of the days whose data the engine could not use. */
export function unusableDates(data: BacktestOptions): string[] {
	return [...new Set(data.unusable_days.date)];
}
