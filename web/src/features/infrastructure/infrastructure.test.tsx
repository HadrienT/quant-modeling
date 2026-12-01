import { QueryClientProvider } from "@tanstack/react-query";
import { fireEvent, render, screen } from "@testing-library/react";
import { HttpResponse, http } from "msw";
import { describe, expect, it } from "vitest";
import { type InfrastructureResponse, makeQueryClient } from "@/shared/api";
import { server } from "@/shared/test/msw-server";
import { CodeSection } from "./CodeSection";
import { DataGraph } from "./DataGraph";
import { STEPS } from "./journey";
import { JourneyDiagram } from "./JourneyDiagram";
import { LiveFigures } from "./LiveFigures";

/** Issue 404: every figure from a query, "—" when none backs it. */

const dataset = {
	source: "options-chain-iv",
	dag: "ingest_options_chain_iv",
	label: "Implied vols, forwards, discounts",
	provider: "Computed from the chains",
	table: "options.chain_iv",
	cadence: "once its inputs have run",
	consumers: ["Pricing: eSSVI surface"],
	last_date: "2026-11-30",
	rows_estimate: 1_350_925,
	tickers: 11,
};

const live: InfrastructureResponse = {
	datasets: [dataset],
	undescribed: [],
	audited_valuations: null,
	gpus: 2,
	gpu_name: "Tesla V100-PCIE-16GB",
	commit: "abc1234",
	as_of: "2026-12-01T14:41:00Z",
};

describe("Infrastructure page", () => {
	it("shows the live figures, and — where no query backs one", () => {
		render(<LiveFigures data={live} />);
		expect(screen.getByText("11")).toBeInTheDocument(); // option chains
		expect(screen.getByText("≈ 1.4M")).toBeInTheDocument();
		expect(screen.getByText("abc1234")).toBeInTheDocument();
		expect(screen.getByText("—")).toBeInTheDocument(); // audited valuations
	});

	it("shows nothing invented without the API", () => {
		render(<LiveFigures data={undefined} />);
		expect(screen.getAllByText("—")).toHaveLength(6);
	});

	it("draws each dataset with its table and live size", () => {
		render(<DataGraph datasets={[dataset]} />);
		expect(screen.getAllByText("options.chain_iv").length).toBeGreaterThan(0);
		expect(screen.getAllByText(/1\.4M rows/).length).toBeGreaterThan(0);
	});

	it("steps through the journey and opens a component", () => {
		render(<JourneyDiagram />);
		const caption = () => screen.getByRole("status").textContent;
		expect(caption()).toBe(STEPS[0]!.caption);
		fireEvent.click(screen.getByRole("button", { name: "Next step" }));
		expect(caption()).toBe(STEPS[1]!.caption);
		fireEvent.click(screen.getByRole("button", { name: /^FastAPI/ }));
		expect(
			screen.getByRole("complementary", { name: "FastAPI" }),
		).toBeInTheDocument();
	});

	it("says the code figures are missing when the build has none", async () => {
		server.use(
			http.get(
				"*/code-stats.json",
				() => new HttpResponse(null, { status: 404 }),
			),
		);
		render(
			<QueryClientProvider client={makeQueryClient()}>
				<CodeSection />
			</QueryClientProvider>,
		);
		expect(
			await screen.findByText(/counted when the site is deployed/),
		).toBeInTheDocument();
	});
});
