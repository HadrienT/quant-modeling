import { asUtc, formatNumber, formatSigned } from "@/shared/format";

/** Times of this page are the exchange's day: UTC, whatever the browser's zone. */
const CLOCK = new Intl.DateTimeFormat("en-GB", {
	hour: "2-digit",
	minute: "2-digit",
	timeZone: "UTC",
});
const DAY = new Intl.DateTimeFormat("en-GB", {
	day: "2-digit",
	month: "short",
	year: "numeric",
	timeZone: "UTC",
});

export const utcClock = (ts: string) => CLOCK.format(new Date(asUtc(ts)));
export const utcDay = (day: string) => DAY.format(new Date(day));

/** +$1,234.50, −$3.20: a result, or a cost given as a negative number. */
export function dollars(v: number | null | undefined): string {
	if (v == null) return "—";
	const text = formatSigned(v);
	return /^[+−]/.test(text)
		? `${text[0]}$${text.slice(1)}`
		: `$${formatNumber(v)}`;
}

/** The account comes in whole dollars: no cents that are all zeros. */
export const wholeDollars = (v: number | null | undefined) =>
	dollars(v).replace(/\.00$/, "");

export const coins = (v: number) =>
	`${v > 0 ? "+" : v < 0 ? "−" : ""}${Math.abs(+v.toFixed(4))}`;
