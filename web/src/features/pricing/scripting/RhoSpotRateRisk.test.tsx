import { render, screen } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import type { Schemas } from "@/shared/api";
import { RhoSpotRateRisk } from "./RhoSpotRateRisk";

const risk: Schemas["RhoSpotRateRisk"] = {
	base_rho: 0.28,
	method: "common random numbers, Heston re-fitted by H1-HW",
	replicates: 8,
	independent_std_error: 0.05,
	seconds: 12.5,
	scenarios: [
		{
			label: "-0.2",
			rho: 0.08,
			clamped: false,
			npv: 20.1,
			change: -0.41,
			change_std_error: 0.004,
		},
		{
			label: "+0.2",
			rho: 0.48,
			clamped: false,
			npv: 20.9,
			change: 0.39,
			change_std_error: 0.004,
		},
		{
			label: "95 % high",
			rho: 0.99,
			clamped: true,
			error: "the Heston fit failed at rho_S,r = 0.99: no fit",
		},
	],
};

describe("RhoSpotRateRisk", () => {
	it("shows each price with its signed change and error", () => {
		render(<RhoSpotRateRisk risk={risk} />);
		expect(screen.getByText("(-0.2)")).toBeTruthy();
		expect(screen.getByText(/−0\.41/)).toBeTruthy();
		expect(screen.getByText(/\+0\.39/)).toBeTruthy();
	});

	it("says why a scenario failed and that a bump was clamped", () => {
		render(<RhoSpotRateRisk risk={risk} />);
		expect(screen.getByText(/the Heston fit failed/)).toBeTruthy();
		expect(screen.getByText("(95 % high, clamped)")).toBeTruthy();
	});
});
