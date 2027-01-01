import { render, screen } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import type { ModelChoice } from "@/shared/api";
import { buildOverrides, scenarioFields } from "./scenario";
import { UnderlyingsUsed } from "./UnderlyingsUsed";

const jumps = (intensity: number) => ({
	parameters: Object.entries({
		v0: 0.04,
		kappa: 2,
		theta: 0.05,
		xi: 0.6,
		rho: -0.6,
		jump_intensity: intensity,
		jump_mean: -0.1,
		jump_vol: 0.12,
	}).map(([name, value]) => ({ name, value })),
	iv_rmse: 0.0044,
	iv_worst: 0.02,
	n_quotes: 80,
	n_maturities: 6,
	heston_iv_rmse: 0.005,
	feller: false,
	horizon: 2,
	profile: [],
});

const choice = {
	requested: "bates",
	model: "bates",
	code: "user",
	reason: "",
	underlyings: ["AAPL", "MSFT"].map((ticker, i) => ({
		ticker,
		spot: 100,
		dividend: 0,
		vol: 0.3,
		vol_source: "Bates",
		drift_adjustment: 0,
		jumps: jumps(i ? 0.5 : 1.25),
	})),
	correlation: [
		[1, 0.6],
		[0.6, 1],
	],
	correlation_source: "historical",
	common_jumps: {
		share: 0.5,
		intensity: 0.25,
		npv_none: 91.2,
		npv_none_std_error: 0.05,
		npv_all: 89.7,
		npv_all_std_error: 0.06,
	},
} as unknown as ModelChoice;

describe("Bates on several underlyings", () => {
	it("shows each fit and the price at both ends of the common jumps", () => {
		render(<UnderlyingsUsed choice={choice} />);
		expect(
			screen.getByRole("row", { name: /jumps a year 1\.25\S* 0\.5/ }),
		).toBeVisible();
		expect(screen.getByText("No common jump")).toBeVisible();
		expect(screen.getByText(/^91\.2000/)).toHaveTextContent("± 0.0500");
		expect(screen.getByText(/^89\.7000/)).toHaveTextContent("± 0.0600");
		expect(screen.getByText(/Correlation of the diffusions/)).toBeVisible();
	});

	it("lets the share of common jumps be edited, as an assumption", () => {
		const fields = scenarioFields(choice);
		const share = fields.find((f) => f.block === "common_jumps")!;
		expect(share).toMatchObject({ calibrated: 0.5, origin: "assumed" });
		expect(buildOverrides(fields, { "common_jumps.share": 1 })).toEqual({
			common_jumps: { share: 1 },
		});
	});
});
