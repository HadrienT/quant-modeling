import type { ScriptedProduct, StartCase } from "./types";

type Method = keyof ScriptedProduct["methods"];

const NAMES: Record<Method, string> = {
	analytic: "Analytic",
	pde: "PDE",
	mc: "Monte Carlo",
};

/** Today in the browser's calendar, as YYYY-MM-DD. */
function today(): string {
	const d = new Date();
	const pad = (n: number) => String(n).padStart(2, "0");
	return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}`;
}

/** The form's start date against today (method_coverage.start_case). */
export function startCase(start: unknown, now: string = today()): StartCase {
	const s = typeof start === "string" ? start.trim() : "";
	if (!s || s === now) return "now";
	return s > now ? "later" : "already";
}

/**
 * Why `method` does not price the product on the form's values, or null:
 * the catalog's declaration for the start case and the market inputs, then
 * the models it prices under. The API answers a request outside it with the
 * same reason; the page never prices with another method in its place.
 */
export function methodRefusal(
	p: ScriptedProduct,
	method: Method,
	values: Record<string, unknown>,
): string | null {
	const cov = p.methods[method];
	const why =
		cov[startCase(values.start)][
			values.source === "typed" ? "typed" : "market"
		];
	if (why) return why;
	const model = values.model;
	if (cov.models && typeof model === "string" && !cov.models.includes(model))
		return `${NAMES[method]}: prices under local vol or Black-Scholes`;
	return null;
}
