const ISO = /\b\d{4}-\d{2}-\d{2}\b/g;
const DAY = 86_400_000;

const toMs = (iso: string) => Date.parse(`${iso}T00:00:00Z`);
const toIso = (ms: number) => new Date(ms).toISOString().slice(0, 10);

const firstDate = (script: string) => {
	const dates = script.match(ISO)?.map(toMs).filter(Number.isFinite) ?? [];
	return dates.length === 0 ? null : Math.min(...dates);
};

const shiftBy = (script: string, ms: number) =>
	ms === 0 ? script : script.replace(ISO, (iso) => toIso(toMs(iso) + ms));

/**
 * Moves every date of a library script by the same whole number of weeks so
 * that its first date falls `leadDays` to `leadDays + 6` days after the
 * valuation date: a product from the library always starts "now", however
 * old the file is. Whole weeks keep each date on its weekday, so a literal
 * business day stays one and a schedule keeps its shape. Dates in comments
 * move too, so the explanations stay true. For a rates product, whose
 * discount factors cannot be read on a date already fixed.
 */
export function alignToValuationDate(
	script: string,
	valuationDate: string,
	leadDays = 7,
): string {
	const first = firstDate(script);
	const valuation = toMs(valuationDate);
	if (first === null || !Number.isFinite(valuation)) return script;
	const weeks = Math.ceil((valuation + leadDays * DAY - first) / (7 * DAY));
	return shiftBy(script, weeks * 7 * DAY);
}

/**
 * Moves every date of a library script by the same number of days so that
 * its first date is the valuation date, as the Pricing page prices it
 * (product_templates.start_on, issue #514): the levels struck there are
 * fixed on today's spot, so a European call is a European, not a forward
 * start. A schedule() still adjusts its own dates.
 */
export function startOnValuationDate(
	script: string,
	valuationDate: string,
): string {
	const first = firstDate(script);
	const valuation = toMs(valuationDate);
	if (first === null || !Number.isFinite(valuation)) return script;
	return shiftBy(script, valuation - first);
}

/**
 * Whether the script's first date is the valuation date: its events there
 * are then fixed on the day's spot, the server told so by the request.
 */
export function startsOnValuationDate(
	script: string,
	valuationDate: string,
): boolean {
	const first = firstDate(script);
	return first !== null && first === toMs(valuationDate);
}

/** A library product dated for the page: started today, but a rates one. */
export function dateLibraryScript(
	product: { script: string; market?: string },
	valuationDate: string,
): string {
	return product.market === "rates"
		? alignToValuationDate(product.script, valuationDate)
		: startOnValuationDate(product.script, valuationDate);
}
