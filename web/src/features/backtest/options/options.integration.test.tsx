import { render, screen, within } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import type { BacktestOptions } from "@/shared/api";
import fixture from "@/shared/test/backtest-options.fixture.json";
import { TooltipProvider } from "@/shared/ui";
import { OptionsResults } from "./OptionsResults";

/**
 * The options view against a run of the real engine on an invented market with
 * three unusable days and one opening that waited: each is listed with what the
 * run did instead (issue #1018).
 */

const run = fixture as unknown as BacktestOptions;

const show = (data: BacktestOptions) =>
	render(
		<TooltipProvider>
			<OptionsResults data={data} />
		</TooltipProvider>,
	);

describe("days without usable data", () => {
	it("lists every day with its reason and what was done", () => {
		show(run);
		const table = screen.getByRole("table", { name: /without usable data/i });
		const rows = within(table).getAllByRole("row").slice(1);
		expect(rows).toHaveLength(run.unusable_days.date.length);
		expect(rows[0]).toHaveTextContent("No forward");
		expect(rows[0]).toHaveTextContent("Opening postponed");
		expect(rows[0]).toHaveTextContent(run.unusable_days.detail[0]!);
		expect(
			within(table).getByText("Marked by the model, on the underlying's close"),
		).toBeInTheDocument();
		expect(within(table).getByText("Quote off parity")).toBeInTheDocument();
		expect(
			screen.getByText(/The equity is an estimate on 3/),
		).toBeInTheDocument();
	});

	it("says so when a run had none", () => {
		show({
			...run,
			unusable_days: {
				date: [],
				expiry: [],
				reason: [],
				action: [],
				detail: [],
			},
		});
		expect(screen.getByText(/None listed by the engine/)).toBeInTheDocument();
		expect(screen.queryByText(/disagree by more than/)).toBeNull();
	});

	it("says how many days leaned on a forward from noisy quotes", () => {
		show({
			...run,
			dispersed_forwards: {
				date: ["2024-01-05", "2024-01-08"],
				expiry: ["2024-02-01", "2024-02-01"],
			},
		});
		expect(
			screen.getByText(/On 2 days the forward comes from quotes that disagree/),
		).toBeInTheDocument();
	});
});

describe("whose quotes a run read", () => {
	const crossing = (mark_change: number | null): BacktestOptions => ({
		...run,
		data: {
			...run.data,
			sources: [
				{
					source: "optionsdx",
					first: "2022-06-01",
					last: "2023-05-31",
					mark_change: null,
				},
				{
					source: "thetadata",
					first: "2023-06-01",
					last: "2024-05-31",
					mark_change,
				},
			],
		},
	});

	it("names the only source and speaks of no change", () => {
		show(run);
		expect(screen.getByText(/ThetaData, quotes at 17:15/)).toBeInTheDocument();
		expect(screen.queryByText(/source of the quotes changes/)).toBeNull();
	});

	it("says what a change of source did to the option held", () => {
		show(crossing(-340));
		expect(screen.getByText(/OptionsDX, quotes at 16:00/)).toBeInTheDocument();
		expect(
			screen.getByText(/this changed the value of the option held by .340 USD/),
		).toBeInTheDocument();
	});

	it("does not pass an effect that is not measured for none", () => {
		show(crossing(null));
		expect(
			screen.getByText(/Its effect on the equity is not measured/),
		).toBeInTheDocument();
	});
});
