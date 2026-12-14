import { render, screen } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import { ComputeBreakdown } from "./compute-breakdown";

/** The legend entry whose text contains `label`. */
const entry = (label: string) =>
	screen.getAllByRole("listitem").find((li) => li.textContent?.includes(label));

const timings = {
	market_ms: 174,
	calibration_ms: 11.2,
	engine_ms: 23,
	other_ms: 0.7,
};

describe("ComputeBreakdown", () => {
	it("names the Monte-Carlo phase and gives every phase's time", () => {
		render(<ComputeBreakdown timings={timings} engine="mc" />);
		expect(entry("Market data")).toHaveTextContent("174 ms");
		expect(entry("Monte Carlo")).toHaveTextContent("23.0 ms");
		expect(screen.getByRole("img")).toHaveAccessibleName(/Server time 209 ms/);
	});

	it("lists the engine even when it took no measurable time", () => {
		render(
			<ComputeBreakdown
				timings={{ ...timings, calibration_ms: 0, engine_ms: 0.01 }}
				engine="analytic"
			/>,
		);
		expect(screen.getByText("Closed form")).toBeInTheDocument();
		expect(screen.queryByText("Calibration")).not.toBeInTheDocument();
	});

	it("names a kernel compile apart from the engine and says it is a one-off", () => {
		render(
			<ComputeBreakdown
				timings={{ ...timings, engine_ms: 40, compile_ms: 4210 }}
				engine="mc"
				kernels={{
					compiled: 2,
					read_from_cache: 0,
					in_memory: 0,
					compile_ms: 4210,
				}}
			/>,
		);
		expect(entry("Kernel compile")).toHaveTextContent("4.21 s");
		expect(entry("Monte Carlo")).toHaveTextContent("40.0 ms");
		expect(
			screen.getByText(/This run compiled 2 GPU kernels/),
		).toHaveTextContent(
			"a one-off cost, the next runs of this script read them from the cache",
		);
	});

	it("says nothing of kernels read from the cache", () => {
		render(
			<ComputeBreakdown
				timings={timings}
				engine="mc"
				kernels={{
					compiled: 0,
					read_from_cache: 1,
					in_memory: 0,
					compile_ms: 0,
				}}
			/>,
		);
		expect(screen.queryByText("Kernel compile")).not.toBeInTheDocument();
		expect(screen.queryByText(/compiled/)).not.toBeInTheDocument();
	});

	it("shows nothing without timings", () => {
		const { container } = render(<ComputeBreakdown timings={null} />);
		expect(container).toBeEmptyDOMElement();
	});
});
