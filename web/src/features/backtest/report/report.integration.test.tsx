import { QueryClientProvider } from "@tanstack/react-query";
import { render, screen, within } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import {
	type BacktestStrategyReport,
	type BacktestStrategyRequest,
	makeQueryClient,
} from "@/shared/api";
import { queryKeys } from "@/shared/api/queryKeys";
import fixture from "@/shared/test/backtest-report.fixture.json";
import { SessionProvider } from "@/shared/session";
import { TooltipProvider } from "@/shared/ui";
import { OUTSIDE_FAMILY } from "../family/useResearchFamily";
import { reportHtml } from "./exportHtml";
import { figureValue, intervalText, sectionTitle, unitValue } from "./model";
import { plots } from "./plots";
import { ReportView } from "./ReportView";

/**
 * The report view against a report recorded from the real API on a B14
 * engine (SPY, TLT and GLD from June 2019 to December 2020, 200 bootstrap
 * replications): every section drawn, every figure with its interval and
 * convention, every omission with its reason, and the export carrying the
 * fingerprint and the engine's build.
 */

const report = fixture as unknown as BacktestStrategyReport;
const request: BacktestStrategyRequest = {
	tickers: ["SPY", "TLT", "GLD"],
	universe: "chosen",
	start: "2019-06-03",
	end: "2020-12-31",
	initial_capital: 1_000_000,
	proportional_cost_bps: 5,
	timing: "next_close",
	method: "minimum_variance",
	lookback: 252,
	rebalance: "monthly",
	max_weight: 0.6,
	bootstrap_replications: 200,
	mean_block_length: 5,
	seed: 42,
	newey_west_lags: 9,
	factor_dataset: "ff3",
};

function renderView(shown: BacktestStrategyReport = report) {
	const client = makeQueryClient();
	client.setQueryData(queryKeys.backtest.report(request), shown);
	return render(
		<QueryClientProvider client={client}>
			<SessionProvider>
				<TooltipProvider delayDuration={0}>
					<ReportView request={request} family={OUTSIDE_FAMILY} />
				</TooltipProvider>
			</SessionProvider>
		</QueryClientProvider>,
	);
}

const section = (name: string) =>
	screen.getByRole("region", { name: sectionTitle(name) });

describe("strategy report view", () => {
	it("draws one panel per section, in the engine's order", () => {
		renderView();
		const ids = screen
			.getAllByRole("region")
			.map((r) => r.getAttribute("aria-label"));
		expect(ids).toEqual([
			"Promotion to quant-trading",
			...report.sections.map((s) => sectionTitle(s.name)),
			"Omitted metrics",
		]);
		expect(ids).toHaveLength(17);
	});

	it("shows every figure with its interval and its convention", () => {
		renderView();
		for (const s of report.sections)
			for (const m of Object.values(s.figures)) {
				const panel = within(section(s.name));
				expect(panel.getAllByText(m.convention).length).toBeGreaterThan(0);
				expect(panel.getAllByText(intervalText(m)).length).toBeGreaterThan(0);
			}
	});

	it("shows every omission with its reason, never blank", () => {
		renderView();
		for (const s of report.sections)
			for (const why of Object.values(s.omitted))
				expect(
					within(section(s.name)).getAllByText(why, { exact: false }),
				).not.toHaveLength(0);
		expect(Object.keys(report.omitted)).toHaveLength(10);
	});

	it("says the validation section has one trial", () => {
		renderView();
		expect(
			within(section("validation")).getByText(/would look corrected/),
		).toBeTruthy();
	});

	it("shows the data fingerprint and the engine's build", () => {
		renderView();
		expect(
			screen.getAllByText(report.data_fingerprint, { exact: false }).length,
		).toBeGreaterThan(0);
		expect(
			screen.getAllByText(report.engine.git_sha, { exact: false }).length,
		).toBeGreaterThan(0);
	});

	it("states what it counted of its research family (issue 736)", () => {
		renderView({
			...report,
			family: {
				family_id: "f1",
				family_name: "Default family",
				trial_ids: [7],
				recorded: 7,
				failed: 1,
				columns: 1,
				chosen_trial: 0,
				not_aligned: 2,
				other_trials: 1,
				duplicates: 3,
				up_to: 7,
				added: false,
				note: "Research family “Default family”: 7 run(s) recorded.",
			},
		});
		const panel = within(section("validation"));
		const counts = Object.fromEntries(
			panel
				.getAllByRole("term")
				.map((dt) => [dt.textContent, dt.nextElementSibling?.textContent]),
		);
		expect(counts).toEqual({
			Recorded: "7",
			Failed: "1",
			"Not aligned": "2",
			"Other windows": "1",
			Duplicates: "3",
			Columns: "1",
		});
		expect(panel.getByText(/7 run\(s\) recorded/)).toBeInTheDocument();
		expect(
			panel.getByText(/holds no other distinct trial on this run's periods/),
		).toBeInTheDocument();
	});

	it("says a visitor's run was made outside any family", () => {
		renderView();
		expect(
			within(section("validation")).getByText(/outside a research family/),
		).toBeInTheDocument();
	});
});

describe("the strategy of a report (issue 768)", () => {
	const named: BacktestStrategyReport = {
		...report,
		identity: {
			...report.identity,
			script: {
				text: 'strategy "minimum_variance 252d"\nuniverse all',
				fingerprint: "c".repeat(64),
				read_back: "Universe: every asset of the data.",
			},
		},
	};

	it("is shown as a script, with its fingerprint and read-back", () => {
		renderView(named);
		const panel = within(section("identity"));
		expect(panel.getByText(/universe all/)).toBeInTheDocument();
		expect(panel.getByText("c".repeat(64))).toBeInTheDocument();
		expect(panel.getByText(/every asset of the data/)).toBeInTheDocument();
	});

	it("is in the export", () => {
		const html = reportHtml(named, request, ["red"], new Date(0));
		expect(html).toContain("c".repeat(64));
		expect(html).toContain("universe all");
	});
});

describe("report model", () => {
	it("overlays what shares axes and keeps the crisis windows apart", () => {
		const by = Object.fromEntries(report.sections.map((s) => [s.name, s]));
		const wealth = plots(by.wealth!.charts);
		expect(wealth).toHaveLength(1);
		expect(wealth[0]!.series.map((s) => s.name)).toEqual(
			Object.keys(by.wealth!.charts),
		);
		const exposure = plots(by.exposure!.charts).map((p) => p.title);
		expect(exposure).toEqual(["Fraction of the value", "Positions", "Weight"]);
		expect(plots(by.crises!.charts)).toHaveLength(
			Object.keys(by.crises!.charts).length,
		);
	});

	it("formats a value in its unit, an empty cell as empty", () => {
		expect(unitValue("return", -0.0123)).toBe("−1.23%");
		expect(unitValue("count", 1234.4)).toBe("1,234");
		expect(unitValue("year", 2020)).toBe("2020");
		expect(unitValue("return", null)).toBe("");
		expect(unitValue("date", "2020-03-23")).toBe("2020-03-23");
		expect(figureValue(-0.239012)).toBe("−0.239");
	});
});

describe("HTML export", () => {
	const html = reportHtml(report, request, ["red", "blue"], new Date(0));

	it("is self-contained and names what matches it to its audit event", () => {
		expect(html.startsWith("<!doctype html>")).toBe(true);
		expect(html).not.toMatch(/<script|<link|src=|https?:\/\/(?!www\.w3)/);
		expect(html).toContain(report.data_fingerprint);
		expect(html).toContain(report.engine.git_sha);
		expect(html).toContain(report.engine.quantmodeling_sha);
		expect(html).toContain("&quot;seed&quot;: 42");
	});

	it("holds every section, every figure and every omission", () => {
		for (const s of report.sections) {
			for (const m of Object.values(s.figures))
				expect(html).toContain(figureValue(m.value));
			for (const why of Object.values(s.omitted))
				expect(html).toContain(why.replace(/&/g, "&amp;"));
		}
		const svgs = html.match(/<svg /g) ?? [];
		const expected = report.sections.reduce(
			(n, s) => n + plots(s.charts).length,
			0,
		);
		expect(svgs).toHaveLength(expected);
	});
});
