import { describe, expect, it } from "vitest";
import {
	DEFAULT_FORM,
	DEFAULT_SCRIPT,
	optionsRequest,
	planRun,
	rootOf,
	runProblem,
	withRoot,
} from "./form";
import { HISTORIES } from "./optionHistory.test-utils";

const COVERED = `strategy "Covered call"
underlying MSFT  # user: underlying="MSFT"
options short call(expiry=nearest, days=30, strike=moneyness, value=101%)
`;
const plan = (script: string, start: string, end: string) => {
	const run = planRun(script, { start, end }, HISTORIES, 1e6);
	return run && [run.start, run.end];
};

describe("the run of an option script on the page's period", () => {
	it("reads the root in the script, and writes it there", () => {
		expect(rootOf(COVERED)).toBe("MSFT");
		expect(rootOf(withRoot(DEFAULT_SCRIPT, "SPXW"))).toBe("SPXW");
		expect(rootOf("universe all")).toBe("");
	});

	it("keeps the days stored", () => {
		expect(plan(COVERED, "2008-01-02", "2026-12-31")).toEqual([
			"2023-06-01",
			"2026-12-30",
		]);
	});

	it("crosses a change of source, and keeps the last years of a long one", () => {
		expect(plan(DEFAULT_SCRIPT, "2022-06-01", "2024-05-31")).toEqual([
			"2022-06-01",
			"2024-05-31",
		]);
		expect(plan(DEFAULT_SCRIPT, "2010-01-04", "2026-12-30")).toEqual([
			"2024-12-30",
			"2026-12-30",
		]);
	});

	it("is not possible on days or a root that are not stored", () => {
		expect(plan(COVERED, "2015-01-02", "2016-01-04")).toBeNull();
		expect(
			plan(COVERED.replace("MSFT", "TSLA"), "2024-01-02", "2025-01-02"),
		).toBeNull();
	});

	it("reads expiries past the ones the script looks for", () => {
		const far = COVERED.replace("days=30", "days=90");
		const run = planRun(
			far,
			{ start: "2024-01-02", end: "2025-01-02" },
			HISTORIES,
			1e6,
		)!;
		expect(optionsRequest(run)).toMatchObject({
			root: "MSFT",
			max_expiry_days: 135,
		});
	});

	it("says why a run cannot start", () => {
		const problem = (start: string, end: string, script = DEFAULT_SCRIPT) =>
			runProblem({ ...DEFAULT_FORM, script, start, end }, HISTORIES);
		expect(problem("2022-06-01", "2024-05-31")).toBeNull();
		expect(problem("2022-06-01", "2024-07-31")).toMatch(/at most 2 years/);
		expect(problem("2009-06-01", "2010-07-31")).toMatch(
			/stored from 2010-01-04 to 2026-12-30/,
		);
		expect(problem("2024-06-01", "2024-05-31")).toMatch(/before the end date/);
		expect(problem("2024-01-02", "2025-01-02", "underlying TSLA\n")).toMatch(
			/No option history is stored for TSLA/,
		);
	});
});
