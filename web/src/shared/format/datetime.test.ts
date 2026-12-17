import { afterAll, beforeAll, describe, expect, it } from "vitest";
import {
	asUtc,
	compareTimestamps,
	formatDateTime,
	timestampMs,
} from "./datetime";

/**
 * Stored stamps in their three formats (#738): naive UTC from the API before
 * #724, `toISOString()` from the browser, `+00:00` from the API since #724.
 * Run in a zone away from UTC, where reading a naive stamp as local time
 * would shift it by two hours.
 */
const savedTz = process.env.TZ;
beforeAll(() => {
	process.env.TZ = "Europe/Paris";
});
afterAll(() => {
	process.env.TZ = savedTz;
});

const INSTANT = Date.UTC(2026, 8, 1, 10, 0, 5, 400);

describe("timestampMs", () => {
	it("runs in a zone where local time is not UTC", () => {
		// Guards the tests below: the naive case is only meaningful off UTC.
		expect(new Date(INSTANT).getTimezoneOffset()).toBe(-120);
	});

	it("reads the three stored formats as the same UTC instant", () => {
		expect(timestampMs("2026-09-01T10:00:05.400000")).toBe(INSTANT);
		expect(timestampMs("2026-09-01T10:00:05.400Z")).toBe(INSTANT);
		expect(timestampMs("2026-09-01T10:00:05.4+00:00")).toBe(INSTANT);
		expect(timestampMs("2026-09-01T12:00:05.400+02:00")).toBe(INSTANT);
	});

	it("reads a naive stamp without fraction or seconds as UTC", () => {
		expect(timestampMs("2026-09-01T10:00:05")).toBe(INSTANT - 400);
		expect(timestampMs("2026-09-01T10:00")).toBe(INSTANT - 5400);
	});

	it("keeps a plain date at UTC midnight and passes numbers and Dates", () => {
		expect(timestampMs("2026-09-01")).toBe(Date.UTC(2026, 8, 1));
		expect(timestampMs(INSTANT)).toBe(INSTANT);
		expect(timestampMs(new Date(INSTANT))).toBe(INSTANT);
	});

	it("is NaN for a missing or unreadable stamp", () => {
		expect(timestampMs(null)).toBeNaN();
		expect(timestampMs(undefined)).toBeNaN();
		expect(timestampMs("")).toBeNaN();
		expect(timestampMs("not a date")).toBeNaN();
	});

	it("appends Z to naive date-times only", () => {
		expect(asUtc("2026-09-01T10:00:05.400000")).toBe(
			"2026-09-01T10:00:05.400000Z",
		);
		for (const s of [
			"2026-09-01",
			"2026-09-01T10:00:05Z",
			"2026-09-01T10:00:05+00:00",
			"2026-09-01T10:00:05-05:00",
		])
			expect(asUtc(s)).toBe(s);
	});
});

describe("compareTimestamps", () => {
	// Within one second: 05.0 (Z), 05.2 (+00:00), 05.4 (naive). As text they
	// sort 05.2+…, 05.4, 05Z, the first one last.
	const z = "2026-09-01T10:00:05Z";
	const offset = "2026-09-01T10:00:05.2+00:00";
	const naive = "2026-09-01T10:00:05.400000";

	it("orders by instant where a string sort is wrong", () => {
		expect([z, offset, naive].sort()).toEqual([offset, naive, z]);
		expect([naive, z, offset].sort(compareTimestamps)).toEqual([
			z,
			offset,
			naive,
		]);
	});

	it("puts a missing stamp first, and ties at 0", () => {
		// (Array.sort moves `undefined` to the end itself; `null` reaches the comparator.)
		expect([naive, null, z].sort(compareTimestamps)).toEqual([null, z, naive]);
		expect(compareTimestamps(naive, "2026-09-01T10:00:05.4Z")).toBe(0);
	});
});

describe("formatters", () => {
	it("display a naive stamp as UTC, converted to local time", () => {
		// 10:00 UTC is 12:00 in Paris; read as local it would show 10:00.
		expect(formatDateTime("2026-09-01T10:00:05.400000")).toBe(
			formatDateTime("2026-09-01T10:00:05.400Z"),
		);
		expect(formatDateTime("2026-09-01T10:00:05.400000")).toContain("12:00");
	});
});
