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

export type Source = BacktestOptionsRequest["source"];

/** The sources, the preferred first: on a tie, the tighter quotes. */
export const SOURCES: Record<Source, { label: string; title: string }> = {
	thetadata: { label: "ThetaData", title: "The 17:15 New York report" },
	optionsdx: { label: "OptionsDX", title: "Quotes at 16:00 New York" },
	"github-mirror": {
		label: "GitHub mirror",
		title: "Chains of the large ETFs",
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
	source: Source;
	start: string;
	end: string;
	equity: string;
	maxExpiryDays: string;
	bandPct: string;
};

export const DEFAULT_FORM: OptionsForm = {
	script: DEFAULT_SCRIPT,
	source: "thetadata",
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
		source: f.source,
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

/**
 * The run of a script the assistant wrote, on the page's period: the source
 * that covers most of it, and the days of it this source has, the last ones
 * when the longest run is shorter. Null when no source has any. The expiries
 * read reach past the ones the script looks for.
 */
export function planRun(
	script: string,
	period: Period,
	histories: OptionHistory[],
	equity: number,
): OptionsForm | null {
	const order = Object.keys(SOURCES);
	const windows = histories
		.filter((h) => h.root === rootOf(script))
		.map((h) => {
			const end = period.end < h.last ? period.end : h.last;
			const start = [period.start, h.first, yearsBefore(end, h.max_years)]
				.sort()
				.at(-1)!;
			return { source: h.source as Source, start, end };
		})
		.filter((w) => w.start < w.end)
		.sort(
			(a, b) =>
				Date.parse(b.end) -
					Date.parse(b.start) -
					(Date.parse(a.end) - Date.parse(a.start)) ||
				order.indexOf(a.source) - order.indexOf(b.source),
		);
	const best = windows[0];
	if (!best) return null;
	const days = Number(/\bdays\s*=\s*(\d+)/.exec(script)?.[1] ?? 0);
	return {
		...DEFAULT_FORM,
		...best,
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
