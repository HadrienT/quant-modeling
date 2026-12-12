import { describe, expect, it } from "vitest";
import { SCRIPTED_CATALOG } from "./scripted";
import { parseDates, scheduleRequest } from "./scheduleFields";

/** WP 36 lot 1: a term sheet's dates, from the form to the API body. */

const descriptor = (slug: string) =>
	SCRIPTED_CATALOG.find((d) => d.scripted?.slug === slug)!;

describe("schedule fields", () => {
	it("are offered by what the product's dates are made of", () => {
		const asian = descriptor("asian-call");
		const european = descriptor("european-call");
		const athena = descriptor("athena-autocall");
		const swap = descriptor("interest-rate-swap");
		expect(asian.fields?.observations?.optionLabels?.product).toBe("Monthly");
		expect(asian.fields?.observation_dates).toBeDefined();
		expect(european.fields?.observations).toBeUndefined();
		expect(european.fields?.end).toBeDefined();
		expect(athena.fields?.event_dates?.hint).toMatch(/^2 dates/);
		// a rates product writes its own coupon dates
		expect(swap.fields?.length_mode).toBeUndefined();
	});

	it("keep the product's dates unless the form changes them", () => {
		const asian = descriptor("asian-call");
		const body = asian.toRequest(
			asian.defaults as Record<string, unknown>,
			"mc",
		) as Record<string, unknown>;
		expect(body.maturity).toBeCloseTo(1, 2);
		for (const k of [
			"end",
			"observation_frequency",
			"observation_dates",
			"event_dates",
		])
			expect(body).not.toHaveProperty(k);
	});

	it("send an end date in place of the maturity", () => {
		const asian = descriptor("asian-call");
		const body = asian.toRequest(
			{
				...asian.defaults,
				length_mode: "end",
				end: "2028-06-30",
				observations: "interval",
				observation_frequency: "1W",
			},
			"mc",
		) as Record<string, unknown>;
		expect(body).not.toHaveProperty("maturity");
		expect(body.end).toBe("2028-06-30");
		expect(body.observation_frequency).toBe("1W");
	});

	it("send written-out dates as a list", () => {
		expect(
			scheduleRequest({
				observations: "dates",
				observation_dates: "2027-04-01, 2027-07-01;2027-10-01",
				event_dates: "2027-06-30 2028-06-30",
			}),
		).toEqual({
			observation_dates: ["2027-04-01", "2027-07-01", "2027-10-01"],
			event_dates: ["2027-06-30", "2028-06-30"],
		});
		expect(parseDates("  ")).toEqual([]);
	});

	it("send the start only when one is given (WP 36 lot 2)", () => {
		expect(scheduleRequest({ start: "" })).toEqual({});
		expect(
			scheduleRequest({
				start: "2025-03-03",
				length_mode: "end",
				end: "2026-03-02",
			}),
		).toEqual({ start: "2025-03-03", end: "2026-03-02" });
		const asian = descriptor("asian-call");
		expect(asian.defaults.start).toBe("");
	});

	it("refuse a malformed date list before it reaches the API", () => {
		const schema = descriptor("asian-call").schema;
		const ok = schema.safeParse({
			...descriptor("asian-call").defaults,
			observation_dates: "2027-04-01",
		});
		const bad = schema.safeParse({
			...descriptor("asian-call").defaults,
			observation_dates: "April 1st",
		});
		expect(ok.success).toBe(true);
		expect(bad.success).toBe(false);
	});
});
