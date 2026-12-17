import { describe, expect, it } from "vitest";
import type { DistributionResponse, SmileOut } from "@/shared/api/types";
import {
	binCentres,
	haganGap,
	sabrReferenceSeries,
	lognormalPdf,
	martingaleCheck,
	nearestIndex,
	quantileBands,
} from "./distribution";

describe("simulation diagnostics helpers", () => {
	it("lognormal pdf integrates to one and has the forward as its mean", () => {
		const F = 105,
			sigma = 0.3,
			t = 2;
		let mass = 0,
			mean = 0;
		const dx = 0.05;
		for (let x = dx / 2; x < 1000; x += dx) {
			const p = lognormalPdf(x, F, sigma, t);
			mass += p * dx;
			mean += x * p * dx;
		}
		expect(mass).toBeCloseTo(1, 4);
		expect(mean).toBeCloseTo(F, 2);
		expect(lognormalPdf(-1, F, sigma, t)).toBe(0);
	});

	it("pairs symmetric quantiles outermost first, with the median", () => {
		const levels = [0.05, 0.25, 0.5, 0.75, 0.95];
		const q = levels.map((l) => [l]);
		const { bands, median } = quantileBands(levels, q);
		expect(bands.map((b) => b.label)).toEqual(["5–95%", "25–75%"]);
		expect(bands[0]!.lo).toEqual([0.05]);
		expect(bands[0]!.hi).toEqual([0.95]);
		expect(median).toEqual([0.5]);
	});

	it("finds the worst martingale deviation in standard errors", () => {
		const d = {
			martingale: {
				mean: [100, 99.9, 101.0],
				stderr: [0, 0.1, 0.5],
				exact: [100, 100, 100],
			},
		} as unknown as DistributionResponse;
		expect(martingaleCheck(d)).toEqual({ z: 2, index: 2 });
	});

	it("bins and grid lookups", () => {
		expect(binCentres(0, 10, 5)).toEqual([1, 3, 5, 7, 9]);
		expect(nearestIndex([0, 0.25, 0.5, 0.75, 1], 0.6)).toBe(2);
	});

	it("SABR reference: the PDE then Hagan, and Hagan's largest gap to it", () => {
		const smile = {
			moneyness: [0.8, 1.0, 1.2, 1.4],
			pde_iv: [0.25, 0.2, null, 0.22],
			hagan_iv: [0.252, 0.2001, 0.3, 0.2188],
		} as unknown as SmileOut;
		expect(sabrReferenceSeries(smile).map((s) => s.label)).toEqual([
			"SABR 2D PDE",
			"Hagan 2002",
		]);
		// 1.2 has no PDE vol: it is left out, so the worst is at 0.8 (+20 bp),
		// not at 1.4 (-12 bp).
		const gap = haganGap(smile)!;
		expect(gap.moneyness).toBe(0.8);
		expect(gap.gap).toBeCloseTo(0.002, 12);
		expect(
			sabrReferenceSeries({ moneyness: [1] } as unknown as SmileOut),
		).toEqual([]);
		expect(haganGap({ moneyness: [1] } as unknown as SmileOut)).toBeNull();
	});
});
