/** Date / relative-time formatting — blueprint WP 01 §6 (Freshness primitive). */

const DATE = new Intl.DateTimeFormat("en-GB", {
	day: "2-digit",
	month: "2-digit",
	year: "numeric",
});

const DATETIME = new Intl.DateTimeFormat("en-GB", {
	day: "2-digit",
	month: "2-digit",
	year: "numeric",
	hour: "2-digit",
	minute: "2-digit",
});

const RELATIVE = new Intl.RelativeTimeFormat("en", { numeric: "auto" });

type Stamp = string | number | Date | null | undefined;

/** A date-time with no `Z` and no `±hh:mm` offset (a date alone is not one). */
const NAIVE_DATETIME = /^\d{4}-\d\d-\d\dT\d\d:\d\d(:\d\d(\.\d+)?)?$/;

/**
 * Stored stamps come in three formats (issue 738): naive UTC from the API
 * before issue 724 (`2026-09-01T10:00:05.400000`), `toISOString()` from the
 * browser (`...05.000Z`) and `+00:00` from the API since issue 724 and the demos.
 * The browser reads an offset-less date-time as LOCAL time, so a naive one
 * gets the `Z` it implies; the other two, and plain dates (which the spec
 * already reads as UTC), are returned unchanged.
 */
export function asUtc(s: string): string {
	return NAIVE_DATETIME.test(s) ? `${s}Z` : s;
}

function toDate(value: Stamp): Date | null {
	if (value == null) return null;
	const d =
		value instanceof Date
			? value
			: new Date(typeof value === "string" ? asUtc(value) : value);
	return Number.isNaN(d.getTime()) ? null : d;
}

/**
 * The instant of a stored stamp, in ms since the epoch (NaN when absent or
 * unreadable). Compare stamps through this, never as strings: `...05Z`
 * sorts after `...05.4` as text though it is 0.4 s earlier.
 */
export function timestampMs(value: Stamp): number {
	return toDate(value)?.getTime() ?? Number.NaN;
}

/**
 * Ascending comparator of stamps by instant, for `Array.sort`; a missing or
 * unreadable stamp sorts first, as the empty string did.
 */
export function compareTimestamps(a: Stamp, b: Stamp): number {
	const x = timestampMs(a);
	const y = timestampMs(b);
	const xs = Number.isNaN(x) ? -Infinity : x;
	const ys = Number.isNaN(y) ? -Infinity : y;
	return xs === ys ? 0 : xs < ys ? -1 : 1;
}

export function formatDate(value: Stamp) {
	const d = toDate(value);
	if (!d) return "—";
	return DATE.format(d);
}

export function formatDateTime(value: Stamp) {
	const d = toDate(value);
	if (!d) return "—";
	return DATETIME.format(d);
}

const STEPS: [Intl.RelativeTimeFormatUnit, number][] = [
	["year", 365 * 24 * 3600],
	["month", 30 * 24 * 3600],
	["day", 24 * 3600],
	["hour", 3600],
	["minute", 60],
	["second", 1],
];

/** "calculated 4 min ago" style phrasing. `now` is injectable for tests. */
export function formatRelative(value: Stamp, now: number = Date.now()): string {
	const d = toDate(value);
	if (!d) return "—";
	const deltaSec = (d.getTime() - now) / 1000;
	const abs = Math.abs(deltaSec);
	for (const [unit, secs] of STEPS) {
		if (abs >= secs || unit === "second") {
			return RELATIVE.format(Math.round(deltaSec / secs), unit);
		}
	}
	return RELATIVE.format(0, "second");
}

export function ageSeconds(
	value: Stamp,
	now: number = Date.now(),
): number | null {
	const d = toDate(value);
	if (!d) return null;
	return (now - d.getTime()) / 1000;
}
