import type { XvaQuoteRisk } from "@/shared/api";

/** Formatting of the xVA page's figures. Money is in the curve's currency. */

const INT = new Intl.NumberFormat("en-US", { maximumFractionDigits: 0 });
const ONE = new Intl.NumberFormat("en-US", {
	minimumFractionDigits: 1,
	maximumFractionDigits: 1,
});

export const dash = "—";

/**
 * A signed amount under the cash-flow convention: what the bank pays or loses
 * is negative, with its minus sign; what it receives is positive, with a plus.
 */
export function signed(v: number | null | undefined): string {
	if (v == null || Number.isNaN(v)) return dash;
	const body = INT.format(Math.abs(v));
	if (Math.round(v) === 0) return "0";
	return v > 0 ? `+${body}` : `−${body}`;
}

/** An amount without a plus sign: an exposure, a margin, a capital. */
export function amount(v: number | null | undefined): string {
	if (v == null || Number.isNaN(v)) return dash;
	return Math.round(v) === 0 ? "0" : INT.format(v); // never "-0"
}

/** A Monte-Carlo standard error, next to the figure it qualifies; nothing
 * for a figure that is not simulated (an adjustment that is exactly zero). */
export function plusMinus(error: number | null | undefined): string {
	return error ? `± ${INT.format(error)}` : "";
}

/** A sensitivity per basis point of the quote, with one decimal. */
export function perBp(perUnit: number): string {
	const v = perUnit * 1e-4;
	if (Math.abs(v) < 0.05) return "0.0";
	return (v > 0 ? "+" : "−") + ONE.format(Math.abs(v));
}

export function pct(v: number | null | undefined, digits = 2): string {
	return v == null ? dash : `${(v * 100).toFixed(digits)} %`;
}

export function bp(v: number | null | undefined, digits = 0): string {
	return v == null ? dash : `${(v * 1e4).toFixed(digits)} bp`;
}

export const tenorLabel = (years: number) =>
	years < 1
		? `${Math.round(years * 12)}M`
		: `${Math.round(years * 100) / 100}Y`;

/** A correlation, always with its sign. */
export function signedCorrelation(v: number): string {
	return (v < 0 ? "−" : "+") + Math.abs(v).toFixed(2);
}

const TWO = new Intl.NumberFormat("en-US", {
	minimumFractionDigits: 2,
	maximumFractionDigits: 2,
});

/** The price of a share, or a number of years: two decimals. */
export function twoDecimals(v: number): string {
	return TWO.format(v);
}

/** An adjustment whose sensitivities are shown. */
export type RiskKey = "cva" | "dva" | "fca" | "fba" | "mva" | "kva";

/** Null for an MVA without margin, a KVA not covered: never offered then. */
export const riskOf = (r: XvaQuoteRisk, adjustment: RiskKey) =>
	r[adjustment] ?? { value: 0, error: 0 };
