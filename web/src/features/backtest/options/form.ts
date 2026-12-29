import type { BacktestOptions, BacktestOptionsRequest } from "@/shared/api";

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

export type Root = "SPX" | "SPXW";
export type Source = "thetadata" | "optionsdx";

/** Where each source's end-of-day SPX chains start and end (data-ingest #51). */
export const SOURCES: { value: Source; label: string; title: string }[] = [
	{
		value: "thetadata",
		label: "ThetaData",
		title: "From 2023-06, the 17:15 New York report",
	},
	{
		value: "optionsdx",
		label: "OptionsDX",
		title: "2010 to 2023, quotes at 16:00 New York",
	},
];

export const ROOTS: { value: Root; label: string; title: string }[] = [
	{ value: "SPX", label: "SPX", title: "Monthlies, settled at the open (AM)" },
	{
		value: "SPXW",
		label: "SPXW",
		title: "Weeklies, settled at the close (PM)",
	},
];

export type OptionsForm = {
	script: string;
	root: Root;
	source: Source;
	start: string;
	end: string;
	equity: string;
	maxExpiryDays: string;
	bandPct: string;
};

export const DEFAULT_FORM: OptionsForm = {
	script: DEFAULT_SCRIPT,
	root: "SPX",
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
		root: f.root,
		source: f.source,
		start: f.start,
		end: f.end,
		initial_equity: Number(f.equity),
		max_expiry_days: Number(f.maxExpiryDays),
		max_abs_log_moneyness: Number(f.bandPct) / 100,
	};
}

/** The P&L parts, in the order they add up to the equity's change. */
export const PNL_PARTS = [
	["premiums", "Premiums", "Received minus paid, at the fill price"],
	["settlements", "Settlements", "Paid or received at expiry"],
	["interest", "Interest on cash", "At the 3-month Treasury rate"],
	["open_value", "Open positions", "Their mark on the last day"],
	["costs", "Costs", "The share of the half-spread paid on each fill"],
] as const;

/** The distinct dates of the days whose data the engine could not use. */
export function unusableDates(data: BacktestOptions): string[] {
	return [...new Set(data.unusable_days.date)];
}
