import { describe, expect, it } from "vitest";
import { smileDynamics } from "./deltaDynamics";

const label = (
	engine: string,
	model?: string | null,
	{ rates = false, typed = false } = {},
) => smileDynamics({ engine, model, rates, typed })?.label ?? null;

describe("smileDynamics", () => {
	it("labels the analytic tab sticky strike, on the market or typed", () => {
		expect(label("analytic")).toBe("sticky strike");
		expect(label("analytic", null, { typed: true })).toBe("sticky strike");
		// typed: one flat vol, said so in the sentence
		expect(
			smileDynamics({ engine: "analytic", rates: false, typed: true })?.holds,
		).toMatch(/flat vol/);
	});

	it("labels flat Black-Scholes sticky strike on the PDE and MC tabs", () => {
		expect(label("pde", "black_scholes")).toBe("sticky strike");
		expect(label("mc", "black_scholes")).toBe("sticky strike");
	});

	it("labels local vol on the PDE and MC tabs", () => {
		expect(label("pde", "local_vol")).toBe("local vol");
		expect(label("mc", "local_vol")).toBe("local vol");
	});

	it("labels the homogeneous stochastic-vol models sticky moneyness", () => {
		for (const m of [
			"heston",
			"slv",
			"rough_bergomi",
			"bates",
			"merton",
			"kou",
		])
			expect(label("mc", m)).toBe("sticky moneyness");
	});

	it("gives no label without an equity smile or a known model", () => {
		expect(label("analytic", "hull_white")).toBeNull();
		expect(label("mc", "hull_white")).toBeNull();
		expect(label("analytic", null, { rates: true })).toBeNull();
		expect(label("mc", null)).toBeNull();
		expect(label("mc", "some_new_model")).toBeNull();
	});
});
