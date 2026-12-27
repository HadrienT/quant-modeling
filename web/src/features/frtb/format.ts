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

/** When the text applies: what a reader must know before comparing two. */
export function inForce(c: FrtbCapital): string {
	if (!c.applies_from) return "No date of its own";
	const from = `From ${formatDate(c.applies_from)}`;
	return c.applies_to ? `${from} to ${formatDate(c.applies_to)}` : from;
}
