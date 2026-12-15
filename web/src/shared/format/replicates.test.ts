import { describe, expect, it } from "vitest";
import { replicatesNote, replicatesOf, studentT975 } from "./replicates";

describe("replicates (issue 494)", () => {
	it("matches the exact Student t quantiles", () => {
		// exact 97.5 % quantiles (R: qt(0.975, df))
		expect(studentT975(4)).toBeCloseTo(2.776445, 2);
		expect(studentT975(15)).toBeCloseTo(2.13145, 4);
		expect(studentT975(31)).toBeCloseTo(2.039513, 5);
		expect(studentT975(63)).toBeCloseTo(1.998341, 5);
		expect(studentT975(1e9)).toBeCloseTo(1.959964, 6);
	});

	it("reads the replicates from every engine's diagnostics", () => {
		expect(
			replicatesOf("script + Sobol RQMC (16 batches of 4096 points, dim=52)"),
		).toBe(16);
		expect(
			replicatesOf("BS MC European vanilla + stratified sampling (16 batches)"),
		).toBe(16);
		expect(
			replicatesOf("x + Philox + stratified W(T) (16 replicates of 512 units)"),
		).toBe(16);
		expect(
			replicatesOf(
				"multilevel QMC (time step, Sobol digital shift, 32 replicates), levels 0..4",
			),
		).toBe(32);
		expect(
			replicatesOf("simulate_aad (adjoint, batches of 64) + Philox"),
		).toBeNull();
		expect(
			replicatesOf(
				"adjoint from the script's IR on the CPU (batches of 64) + Philox",
			),
		).toBeNull();
		expect(replicatesOf(null)).toBeNull();
	});

	it("says the t interval, and nothing for i.i.d. paths", () => {
		expect(
			replicatesNote("simulate_aad (adjoint) + Sobol RQMC (16 batches)"),
		).toBe(
			"The ± is estimated from 16 randomised-QMC batches, so a 95 % interval is ±2.13 times it, not ±1.96.",
		);
		expect(replicatesNote("+ stratified W(T) (16 replicates of 8)")).toContain(
			"16 stratified replicates",
		);
		expect(replicatesNote("+ Philox")).toBeNull();
	});
});
