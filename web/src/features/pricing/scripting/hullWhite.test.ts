import { describe, expect, it } from "vitest";
import { DEFAULT_HULL_WHITE, hullWhiteRequest } from "./hullWhite";

describe("hullWhiteRequest", () => {
	it("sends Hull-White's fields only, under Hull-White", () => {
		const { hull_white } = hullWhiteRequest("hull_white", DEFAULT_HULL_WHITE);
		expect(hull_white).toMatchObject({ rho: 0, sigma: 0.01 });
		expect(hull_white).not.toHaveProperty("rho_variance");
		expect(hull_white).not.toHaveProperty("rho_historical");
		expect(hull_white).not.toHaveProperty("rho_spot_rate_risk");
	});

	it("leaves default correlations out: the history for rho, 0 for rho_variance", () => {
		const { hull_white } = hullWhiteRequest(
			"heston_hull_white",
			DEFAULT_HULL_WHITE,
		);
		expect(hull_white).not.toHaveProperty("rho");
		expect(hull_white).not.toHaveProperty("rho_variance");
		expect(hull_white).toMatchObject({ mean_reversion: 0.03, currency: "USD" });
	});

	it("sends a typed rho, 0 included, and leaves the history to the API", () => {
		const zero = { ...DEFAULT_HULL_WHITE, rho_historical: false, rho: 0 };
		expect(
			hullWhiteRequest("heston_hull_white", zero).hull_white,
		).toMatchObject({ rho: 0 });
		const typed = {
			...DEFAULT_HULL_WHITE,
			rho_historical: false,
			rho: -0.2,
			rho_variance: 0.3,
		};
		expect(
			hullWhiteRequest("heston_hull_white", typed).hull_white,
		).toMatchObject({
			rho: -0.2,
			rho_variance: 0.3,
		});
		const hist = { ...typed, rho_historical: true };
		const { hull_white } = hullWhiteRequest("heston_hull_white", hist);
		expect(hull_white).toMatchObject({ rho_variance: 0.3 });
		expect(hull_white).not.toHaveProperty("rho");
		expect(hull_white).not.toHaveProperty("rho_historical");
	});

	it("sends nothing for the other models", () => {
		expect(hullWhiteRequest("heston", DEFAULT_HULL_WHITE)).toEqual({});
	});
});
