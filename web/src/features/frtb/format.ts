import type { FrtbCapital } from "@/shared/api";
import { formatDate, formatNumber } from "@/shared/format";

/** A charge or a value in whole dollars; one that rounds to zero has no sign. */
export function usd(v: number): string {
	const text = formatNumber(Math.abs(v), "integer");
	return v < 0 && text !== "0" ? `−${text}` : text;
}

/** The words of a code of the API: "LOCAL_GOVERNMENT" -> "Local government". */
export function words(code: string): string {
	const text = code.toLowerCase().replaceAll("_", " ");
	return text.charAt(0).toUpperCase() + text.slice(1);
}

export const RISK_CLASS: Record<string, string> = {
	GIRR: "Interest rates",
	CSR_NON_SEC: "Credit spreads",
	EQUITY: "Equities",
	COMMODITY: "Commodities",
	FX: "Foreign exchange",
};

/** When the text applies, or nothing where it states no date of its own. */
export function inForce(c: FrtbCapital): string {
	if (!c.applies_from) return "";
	const from = `From ${formatDate(c.applies_from)}`;
	return c.applies_to
		? ` ${from} to ${formatDate(c.applies_to)}.`
		: ` ${from}.`;
}

/** Who publishes what a table of the database holds. */
const PROVIDERS: Record<string, string> = {
	"db:rates.dtcc_swap_rates": "DTCC, swap trades",
	"db:rates.dtcc_swaptions": "DTCC, swaption trades",
	"db:macro.fred_series_latest": "FRED, St. Louis Fed",
	"db:macro.intl_rates": "ECB",
	"db:fx.ecb_reference_rates": "ECB",
	"db:prices.sp500_daily": "Yahoo Finance",
	"db:prices.dividend_yields": "Yahoo Finance",
	"db:options.chain_snapshot": "Yahoo Finance, option chain",
	"db:options.chain_iv": "Computed from Yahoo Finance option chains",
};

/** The publisher of an input; the table itself where no name is known. */
export function provider(source: string): string {
	return PROVIDERS[source] ?? source.replace(/^db:/, "");
}
