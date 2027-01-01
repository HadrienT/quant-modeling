import { fireEvent, render, screen } from "@testing-library/react";
import { describe, expect, it, vi } from "vitest";
import type { ModelChoice } from "@/shared/api";
import { ScenarioEditor } from "./ScenarioEditor";
import {
	buildOverrides,
	currentValues,
	scenarioFields,
	splitOverrides,
	withOverrides,
} from "./scenario";

/** Issue 402: the calibrated parameters, editable; a badge while the
 * price is a scenario; a reset back to the calibration. */

const heston = {
	v0: 0.04,
	kappa: 2,
	theta: 0.05,
	xi: 0.6,
	rho: -0.7,
	iv_rmse: 0.003,
	iv_worst: 0.01,
	n_quotes: 40,
	n_maturities: 5,
	feller: false,
};

const calibrated: ModelChoice = {
	requested: "heston",
	model: "heston",
	code: "user",
	reason: "Chosen by hand.",
	calibration: { ticker: "SPY", snapshot: "2026-11-30", heston, seconds: 1 },
};

const bates: ModelChoice = {
	...calibrated,
	requested: "bates",
	model: "bates",
	calibration: {
		ticker: "SPY",
		snapshot: "2026-11-30",
		seconds: 1,
		jumps: {
			parameters: [
				{ name: "v0", value: 0.03835912345 },
				{ name: "kappa", value: 1.469051234 },
				{ name: "theta", value: 0.05444541234 },
				{ name: "xi", value: 0.5906201234 },
				{ name: "rho", value: -0.2749141234 },
				{ name: "jump_intensity", value: 0.5896171234 },
				{ name: "jump_mean", value: -0.05673971234 },
				{ name: "jump_vol", value: 0.05937271234 },
			],
			iv_rmse: 0.0016,
			iv_worst: 0.0037,
			n_quotes: 48,
			n_maturities: 6,
			heston_iv_rmse: 0.0027,
			feller: false,
			profile: [],
		},
	},
};

const scenario: ModelChoice = {
	...calibrated,
	scenario: {
		parameters: [
			{ model: "heston", name: "v0", calibrated: 0.04, value: 0.09 },
		],
		fit: {
			unit: "vol",
			calibrated_rmse: 0.003,
			calibrated_worst: 0.01,
			scenario_rmse: 0.041,
			scenario_worst: 0.08,
			n_quotes: 40,
			quotes: "40 implied vols",
		},
		feller: false,
	},
};

describe("ScenarioEditor", () => {
	it("shows the calibrated parameters, badged as the market's", () => {
		render(
			<ScenarioEditor
				choice={calibrated}
				overrides={null}
				onChange={() => {}}
			/>,
		);
		expect(screen.getByText("calibrated to the market")).toBeInTheDocument();
		expect(screen.getByLabelText("κ mean reversion")).toHaveValue("2");
		expect(
			screen.getByRole("button", { name: "Reprice scenario" }),
		).toBeDisabled();
	});

	it("does not take a calibrated value shown rounded for an edit", () => {
		render(
			<ScenarioEditor choice={bates} overrides={null} onChange={() => {}} />,
		);
		expect(screen.getByLabelText("λ jumps a year")).toHaveValue("0.589617");
		expect(screen.queryByText(/calibrated 0/)).not.toBeInTheDocument();
		expect(
			screen.getByRole("button", { name: "Reprice scenario" }),
		).toBeDisabled();
	});

	it("edits a model with jumps in a block of its own", () => {
		const onChange = vi.fn();
		render(
			<ScenarioEditor choice={bates} overrides={null} onChange={onChange} />,
		);
		fireEvent.change(screen.getByLabelText("λ jumps a year"), {
			target: { value: "2" },
		});
		fireEvent.click(screen.getByRole("button", { name: "Reprice scenario" }));
		expect(onChange).toHaveBeenCalledWith({ bates: { jump_intensity: 2 } });
	});

	it("sends only the parameter that was edited", () => {
		const onChange = vi.fn();
		render(
			<ScenarioEditor
				choice={calibrated}
				overrides={null}
				onChange={onChange}
			/>,
		);
		fireEvent.change(screen.getByLabelText("v₀ initial variance"), {
			target: { value: "0.09" },
		});
		expect(screen.getByText("calibrated 0.04")).toBeInTheDocument();
		fireEvent.click(screen.getByRole("button", { name: "Reprice scenario" }));
		expect(onChange).toHaveBeenCalledWith({ heston: { v0: 0.09 } });
	});

	it("refuses a value outside the parameter's range", () => {
		render(
			<ScenarioEditor
				choice={calibrated}
				overrides={null}
				onChange={() => {}}
			/>,
		);
		fireEvent.change(screen.getByLabelText("ρ spot / vol correlation"), {
			target: { value: "1.5" },
		});
		expect(
			screen.getByRole("button", { name: "Reprice scenario" }),
		).toBeDisabled();
	});

	it("badges a scenario, shows its cost, and resets to the calibration", () => {
		const onChange = vi.fn();
		render(
			<ScenarioEditor
				choice={scenario}
				overrides={{ heston: { v0: 0.09 } }}
				onChange={onChange}
			/>,
		);
		expect(
			screen.getByText("Scenario — not market-consistent"),
		).toBeInTheDocument();
		expect(screen.getByLabelText("v₀ initial variance")).toHaveValue("0.09");
		expect(
			screen.getByText(/0\.30 vol pts → 4\.10 vol pts/),
		).toBeInTheDocument();
		expect(screen.getByText(/Feller .* does not hold/)).toBeInTheDocument();
		fireEvent.click(
			screen.getByRole("button", { name: "Reset to calibrated" }),
		);
		expect(onChange).toHaveBeenCalledWith(null);
	});

	it("offers nothing for local vol (a surface, not parameters)", () => {
		const { container } = render(
			<ScenarioEditor
				choice={{ ...calibrated, model: "local_vol", calibration: null }}
				overrides={null}
				onChange={() => {}}
			/>,
		);
		expect(container).toBeEmptyDOMElement();
	});
});

describe("scenario overrides", () => {
	it("an edit back to the calibrated value is no edit", () => {
		const fields = scenarioFields(calibrated);
		expect(buildOverrides(fields, currentValues(fields, null))).toBeNull();
	});

	it("a correlation is sent whole, from the historical one", () => {
		const choice: ModelChoice = {
			...calibrated,
			model: "black_scholes",
			calibration: null,
			underlyings: [
				{
					ticker: "AAPL",
					spot: 1,
					dividend: 0,
					vol: 0.2,
					vol_source: "x",
					drift_adjustment: 0,
				},
				{
					ticker: "MSFT",
					spot: 1,
					dividend: 0,
					vol: 0.2,
					vol_source: "x",
					drift_adjustment: 0,
				},
			],
			correlation: [
				[1, 0.4],
				[0.4, 1],
			],
			correlation_source: "historical",
		};
		const fields = scenarioFields(choice);
		expect(fields.map((f) => f.name)).toEqual(["rho(0,1)"]);
		expect(buildOverrides(fields, { "correlation.rho(0,1)": 0.8 })).toEqual({
			correlation: [
				[1, 0.8],
				[0.8, 1],
			],
		});
	});

	it("rides in the form values and comes back out", () => {
		const values = { ticker: "SPY" };
		expect(withOverrides(values, null)).toBe(values);
		const joined = withOverrides(values, { flat_vol: 0.3 });
		expect(splitOverrides(joined)).toEqual({
			form: values,
			overrides: { flat_vol: 0.3 },
		});
	});
});
