import { describe, expect, it } from "vitest";
import {
	compactTick,
	dateTicks,
	logTicks,
	niceDomain,
	percentTick,
	stepFormat,
	tickStep,
	yearFraction,
} from "./format";

describe("niceDomain", () => {
	it("adds headroom without touching zero by default", () => {
		const [min, max] = niceDomain([10, 20, 30]);
		expect(min).toBeLessThan(10);
		expect(max).toBeGreaterThan(30);
		expect(min).toBeGreaterThan(0);
	});

	it("includes zero when the sign matters (P&L, greeks)", () => {
		const [min, max] = niceDomain([5, 12, 20], { includeZero: true });
		expect(min).toBeLessThanOrEqual(0);
		expect(max).toBeGreaterThan(20);
	});

	it("handles a degenerate single-value range", () => {
		const [min, max] = niceDomain([7, 7]);
		expect(min).toBeLessThan(7);
		expect(max).toBeGreaterThan(7);
	});

	// A risk-reversal/butterfly term structure: ~20 maturities clustered
	// within a few percent, plus one degenerate near-zero-DTE slice whose
	// delta solve barely converged to a much larger value (the AAPL bug
	// that motivated clipOutliers).
	const cluster = Array.from({ length: 19 }, (_, i) => -0.05 + i * 0.005);
	const withOutlier = [...cluster, 4.9];

	it("without clipOutliers, one huge value stretches the whole domain", () => {
		const [, max] = niceDomain(withOutlier);
		expect(max).toBeGreaterThan(4);
	});

	it("clipOutliers keeps the domain tight around the bulk of the series", () => {
		const [min, max] = niceDomain(withOutlier, { clipOutliers: true });
		expect(max).toBeLessThan(1);
		expect(min).toBeGreaterThan(-1);
	});

	it("clipOutliers falls back to the plain extent below 5 points", () => {
		const values = [-0.01, 0.0, 4.9];
		const [, max] = niceDomain(values, { clipOutliers: true });
		expect(max).toBeGreaterThan(4);
	});
});

describe("stepFormat", () => {
	it("gives every tick the decimals of the step, so no two ticks share a label", () => {
		const f = stepFormat([0, 0.02], 4);
		const labels = [0, 0.005, 0.01, 0.015, 0.02].map(f);
		expect(labels).toEqual(["0.000", "0.005", "0.010", "0.015", "0.020"]);
	});

	it("drops decimals a coarse step does not need", () => {
		expect(stepFormat([0, 40], 4)(30)).toBe("30");
	});

	it("never writes zero in exponent notation or with a minus sign", () => {
		expect(stepFormat([-6, 0], 4)(-1e-17)).toBe("0");
	});
});

describe("percentTick", () => {
	// issue 720: Market's ATM term structure read "28%, 28%, 27%, 27%".
	it("keeps the labels of ticks 0.5 % apart distinct", () => {
		const step = tickStep([0.265, 0.28], 3);
		expect(step).toBeCloseTo(0.005, 12);
		const labels = [0.265, 0.27, 0.275, 0.28].map((v) => percentTick(v, step));
		expect(labels).toEqual(["26.5%", "27.0%", "27.5%", "28.0%"]);
	});

	it("writes whole percents for a whole-percent step", () => {
		expect(percentTick(0.3, 0.05)).toBe("30%");
		expect(percentTick(-1e-17, 0.02)).toBe("0%");
	});
});

describe("logTicks", () => {
	it("puts 1, 2 and 5 times each power of ten inside a narrow domain", () => {
		expect(logTicks([7e-4, 1.1e-2])).toEqual([1e-3, 2e-3, 5e-3, 1e-2]);
	});

	it("thins to one tick per decade over many decades", () => {
		expect(logTicks([1e3, 1e7])).toEqual([1e3, 1e4, 1e5, 1e6, 1e7]);
	});

	it("labels the two ends of a domain narrower than one step", () => {
		expect(logTicks([3e-3, 4e-3])).toEqual([3e-3, 4e-3]);
	});
});

describe("dateTicks", () => {
	const labels = (first: string, last: string) => {
		const { values, format } = dateTicks(first, last);
		return values.map(format);
	};

	// issue 812: every tick of this window read "2027".
	it("puts whole days on a window of days, each one once", () => {
		expect(labels("2026-12-17", "2026-12-18")).toEqual(["17 Dec", "18 Dec"]);
		expect(labels("2026-12-30", "2027-01-02")).toEqual([
			"30 Dec",
			"31 Dec",
			"1 Jan",
			"2 Jan",
		]);
	});

	it("puts first days of months, then of years, on longer windows", () => {
		expect(labels("2026-07-10", "2026-12-18")).toEqual([
			"Aug 2026",
			"Sep",
			"Oct",
			"Nov",
			"Dec",
		]);
		expect(labels("2024-01-02", "2025-12-31")).toEqual([
			"Jul 2024",
			"2025",
			"Jul 2025",
		]);
		expect(labels("2008-01-02", "2026-12-18")).toEqual([
			"2010",
			"2015",
			"2020",
			"2025",
		]);
	});

	it("keeps two to six distinct ticks inside any window", () => {
		const first = "2026-02-27";
		for (let days = 1; days < 12_000; days += 7) {
			const last = new Date(Date.parse(first) + days * 86_400_000)
				.toISOString()
				.slice(0, 10);
			const { values, format } = dateTicks(first, last);
			expect(values.length, last).toBeGreaterThanOrEqual(2);
			expect(values.length, last).toBeLessThanOrEqual(6);
			const shown = values.map(format);
			expect(shown[0], last).toMatch(/^\d+ [A-Z][a-z]{2}$|\d{4}$/);
			for (let i = 1; i < shown.length; i++)
				expect(shown[i], last).not.toBe(shown[i - 1]);
			expect(values[0]!).toBeGreaterThanOrEqual(yearFraction(first));
			expect(values[values.length - 1]!).toBeLessThanOrEqual(
				yearFraction(last),
			);
		}
	});

	it("has no tick without dates", () => {
		expect(dateTicks("", "").values).toEqual([]);
	});
});

describe("compactTick", () => {
	it("tells apart ticks 2,000 apart around a million (issue 812)", () => {
		const labels = [998_000, 1_000_000, 1_002_000, 1_004_000].map((v) =>
			compactTick(v, 2000),
		);
		expect(labels).toEqual(["998K", "1.000M", "1.002M", "1.004M"]);
	});

	it("keeps a coarse axis short", () => {
		expect(compactTick(1_500_000, 500_000)).toBe("1.5M");
		expect(compactTick(0, 500_000)).toBe("0");
	});
});
