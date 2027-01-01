import { render, screen } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import type { ModelChoice } from "@/shared/api";
import { ModelDecision } from "./ModelDecision";

const slv: ModelChoice = {
	requested: "auto",
	model: "slv",
	code: "path_dependent",
	reason: "The payoff carries state across dates.",
	calibration: {
		ticker: "SPY",
		snapshot: "2026-09-24",
		seconds: 3.7,
		heston: {
			v0: 0.0179,
			kappa: 0.0592,
			theta: 0.4675,
			xi: 0.6307,
			rho: -0.6255,
			iv_rmse: 0.0182,
			iv_worst: 0.0774,
			n_quotes: 160,
			n_maturities: 20,
			feller: false,
		},
		leverage: {
			min: 0.06,
			max: 5,
			clamped_share: 0.0016,
			method: "fokker_planck_pde",
			steps_per_year: 200,
		},
	},
};

describe("ModelDecision", () => {
	it("announces an automatic choice with its reason", () => {
		render(<ModelDecision choice={slv} />);
		expect(
			screen.getByText("Stochastic-local vol (calibrated)"),
		).toBeInTheDocument();
		expect(screen.getByText("AUTO")).toHaveAttribute(
			"title",
			"chosen automatically",
		);
		expect(
			screen.getByText("The payoff carries state across dates."),
		).toBeInTheDocument();
	});

	it("shows the calibrated parameters and the fit error in vol points", () => {
		render(<ModelDecision choice={slv} />);
		expect(screen.getByText(/RMSE 1\.82%, worst 7\.74%/)).toBeInTheDocument();
		expect(screen.getByText(/13\.38% vol/)).toBeInTheDocument(); // sqrt(v0)
		expect(screen.getByText(/does not hold/)).toBeInTheDocument();
		expect(screen.getByText(/0\.16% of the grid/)).toBeInTheDocument();
	});

	it("says a hand-picked model was chosen by hand, without a reason", () => {
		render(
			<ModelDecision
				choice={{
					requested: "black_scholes",
					model: "black_scholes",
					code: "user",
					reason: "Chosen by hand.",
				}}
			/>,
		);
		expect(screen.getByText("BY HAND")).toBeInTheDocument();
		expect(screen.queryByText("Chosen by hand.")).not.toBeInTheDocument();
	});

	it("shows each Heston-Hull-White parameter with its source and the fit", () => {
		const heston =
			"fitted to the SPY surface of 2026-09-24 under these rates (H1-HW)";
		render(
			<ModelDecision
				choice={{
					requested: "heston_hull_white",
					model: "heston_hull_white",
					code: "user",
					reason: "Chosen by hand. Heston fitted under Hull-White rates.",
					calibration: {
						ticker: "SPY",
						snapshot: "2026-09-24",
						seconds: 1.2,
						rates_curve: "USD government curve of 2026-09-24",
						heston_hull_white: {
							iv_rmse: 0.0121,
							iv_worst: 0.0402,
							n_quotes: 150,
							n_maturities: 12,
							feller: false,
							rho_bounds: [-0.999, 0.999],
							parameters: [
								{ name: "v0", value: 0.04, source: heston },
								{ name: "sigma_r", value: 0.01, source: "default" },
								{
									name: "rho_variance_rate",
									value: 0,
									source: "default 0 (no stored history of the variance)",
								},
							],
						},
					},
				}}
			/>,
		);
		expect(
			screen.getByText("Heston + Hull-White rates (calibrated)"),
		).toBeInTheDocument();
		expect(
			screen.getByText(/Heston fitted under Hull-White rates/),
		).toBeInTheDocument();
		expect(screen.getByText(heston)).toBeInTheDocument();
		expect(screen.getByText(/20\.00% vol/)).toBeInTheDocument(); // sqrt(v0)
		expect(screen.getByText("σ rate vol")).toBeInTheDocument();
		expect(
			screen.getByText(/no stored history of the variance/),
		).toBeInTheDocument();
		expect(screen.getByText(/RMSE 1\.21%, worst 4\.02%/)).toBeInTheDocument();
		// The points the RMSE covers, not the quotes without a model price.
		expect(
			screen.getByText(/over 150 points on 12 maturities/),
		).toBeInTheDocument();
		expect(
			screen.getByText("USD government curve of 2026-09-24"),
		).toBeInTheDocument();
	});

	it("shows a Kou fit: its parameters, its error and its profile", () => {
		const at = (intensity: number, down: number) => [
			{ name: "sigma", value: 0.19 },
			{ name: "jump_intensity", value: intensity },
			{ name: "jump_prob_up", value: 0.25 },
			{ name: "jump_eta_up", value: 20 },
			{ name: "jump_eta_down", value: down },
		];
		render(
			<ModelDecision
				choice={{
					requested: "kou",
					model: "kou",
					code: "user",
					reason: "Chosen by hand.",
					calibration: {
						ticker: "SPY",
						snapshot: "2026-09-24",
						seconds: 0.6,
						jumps: {
							parameters: at(0.7, 5),
							iv_rmse: 0.0169,
							iv_worst: 0.05,
							n_quotes: 107,
							n_maturities: 14,
							profile: [
								{ parameters: at(0.1, 3), iv_rmse: 0.018 },
								{ parameters: at(3, 9), iv_rmse: 0.0171 },
							],
						},
					},
				}}
			/>,
		);
		expect(screen.getByText("σ vol between jumps")).toBeInTheDocument();
		expect(screen.getByText(/mean −20\.00%/)).toBeInTheDocument();
		expect(screen.getByText(/RMSE 1\.69%, worst 5\.00%/)).toBeInTheDocument();
		expect(screen.queryByText(/Feller/)).not.toBeInTheDocument();
		expect(screen.getAllByRole("row")).toHaveLength(3);
	});
});
