import { describe, expect, it } from "vitest";
import {
	DEFAULT_SCRIPT,
	optionsRequest,
	planRun,
	rootOf,
	withRoot,
} from "./form";
import { HISTORIES } from "./optionHistory.test-utils";

const COVERED = `strategy "Covered call"
underlying MSFT  # user: underlying="MSFT"
options short call(expiry=nearest, days=30, strike=moneyness, value=101%)
`;
const plan = (script: string, start: string, end: string) => {
	const run = planRun(script, { start, end }, HISTORIES, 1e6);
	return run && [run.source, run.start, run.end];
};

describe("the run of an option script on the page's period", () => {
	it("reads the root in the script, and writes it there", () => {
		expect(rootOf(COVERED)).toBe("MSFT");
		expect(rootOf(withRoot(DEFAULT_SCRIPT, "SPXW"))).toBe("SPXW");
		expect(rootOf("universe all")).toBe("");
	});

	it("keeps the days stored", () => {
		expect(plan(COVERED, "2008-01-02", "2026-12-31")).toEqual([
			"thetadata",
			"2023-06-01",
			"2026-12-30",
		]);
	});

	it("takes the source that covers most of it, the last years of a long one", () => {
		expect(plan(DEFAULT_SCRIPT, "2012-01-02", "2013-01-02")?.[0]).toBe(
			"optionsdx",
		);
		expect(plan(DEFAULT_SCRIPT, "2010-01-04", "2026-12-30")).toEqual([
			"thetadata",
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
});
