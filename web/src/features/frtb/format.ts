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

/** Who the stored tables of the API (`FrtbMarketInput.source`) come from. */
export const SOURCE: Record<string, string> = {
	"db:rates.dtcc_swap_rates": "DTCC, reported trades",
	"db:rates.dtcc_swaptions": "DTCC, reported trades",
	"db:macro.fred_series_latest": "FRED, Federal Reserve Bank of St. Louis",
	"db:macro.intl_rates": "European Central Bank",
	"db:fx.ecb_reference_rates": "European Central Bank",
	"db:prices.sp500_daily": "Stored daily closes",
	"db:prices.dividend_yields": "Stored dividend yields",
	"db:options.chain_iv": "Computed from stored option quotes",
	"db:options.chain_snapshot": "Stored option quotes",
};

/** When the text applies, or nothing where it states no date of its own. */
export function inForce(c: FrtbCapital): string {
	if (!c.applies_from) return "";
	const from = `From ${formatDate(c.applies_from)}`;
	return c.applies_to
		? ` ${from} to ${formatDate(c.applies_to)}.`
		: ` ${from}.`;
}
