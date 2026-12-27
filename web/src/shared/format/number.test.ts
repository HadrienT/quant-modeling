import { describe, expect, it } from "vitest";
import {
	formatDuration,
	formatFixed,
	formatNumber,
	formatSigned,
} from "./number";

describe("formatNumber", () => {
	it("renders a dash for missing values", () => {
		expect(formatNumber(null)).toBe("—");
		expect(formatNumber(undefined)).toBe("—");
		expect(formatNumber(NaN)).toBe("—");
	});

	it("prices to 4 decimals", () => {
		expect(formatNumber(12.3, "price")).toBe("12.3000");
	});

	it("shows vol and rate as percentages", () => {
		expect(formatNumber(0.2, "vol")).toBe("20.00%");
		expect(formatNumber(0.045, "rate")).toBe("4.50%");
	});

	it("uses scientific notation for tiny greeks", () => {
		expect(formatNumber(0.00001234, "greek")).toBe("1.23e-5");
	});
});

describe("formatSigned", () => {
	it("prepends an explicit plus for positives", () => {
		expect(formatSigned(3.5)).toBe("+3.50");
	});
	it("uses a real minus sign for negatives", () => {
		expect(formatSigned(-3.5)).toBe("−3.50");
	});
	it("leaves zero unsigned", () => {
		expect(formatSigned(0)).toBe("0.00");
	});
});

describe("formatDuration", () => {
	it("keeps three significant figures and switches to seconds past 1 s", () => {
		expect(formatDuration(0.4213)).toBe("0.42 ms");
		expect(formatDuration(12.345)).toBe("12.3 ms");
		expect(formatDuration(1843)).toBe("1.84 s");
		expect(formatDuration(null)).toBe("—");
	});
});

describe("formatFixed", () => {
	it("keeps exactly the decimals asked, without grouping", () => {
		expect(formatFixed(4.3, 2)).toBe("4.30");
		expect(formatFixed(1234.5, 0)).toBe("1235");
		expect(formatFixed(null, 2)).toBe("—");
	});
});
