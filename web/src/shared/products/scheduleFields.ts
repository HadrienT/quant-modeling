import { z } from "zod";
import type { FieldOverride, ScriptedProduct } from "./types";

/**
 * A library product's dates on the term sheet (blueprint/wp/36, lots 1 and
 * 2): its start (today, later for a forward start, or earlier for a product
 * already started, its past fixed on the stored closes), its
 * length as a maturity in years or as an end date, its observations at the
 * product's own frequency, on another regular interval or on dates written
 * out, and its own dated events (an autocall's call dates) one for one.
 * The API checks every date against the product (term_schedule.py) and
 * answers 422 with the reason, which the form shows under the field.
 */

export const TENORS = ["1D", "1W", "2W", "1M", "3M", "6M", "1Y"] as const;

const TENOR_LABELS: Record<string, string> = {
	"1D": "Daily",
	"1W": "Weekly",
	"2W": "Every two weeks",
	"1M": "Monthly",
	"3M": "Quarterly",
	"6M": "Half-yearly",
	"1Y": "Yearly",
};

const ISO = /^\d{4}-\d{2}-\d{2}$/;

/** The dates of a free-text list: commas, semicolons or spaces between. */
export function parseDates(text: unknown): string[] {
	return String(text ?? "")
		.split(/[\s,;]+/)
		.map((d) => d.trim())
		.filter(Boolean);
}

const validDate = (d: string) => ISO.test(d) && !Number.isNaN(Date.parse(d));

const dateList = (optional: boolean) =>
	z
		.string()
		.refine(
			(t) =>
				(optional && parseDates(t).length === 0) ||
				(parseDates(t).length > 0 && parseDates(t).every(validDate)),
			"Dates as YYYY-MM-DD, separated by commas or spaces",
		);

type Shape = Record<string, z.ZodTypeAny>;

/** The schedule's fields, added to an equity product's form. */
export function addScheduleFields(
	p: ScriptedProduct,
	shape: Shape,
	defaults: Record<string, unknown>,
	fields: Record<string, FieldOverride>,
) {
	const s = p.schedule;
	if (!s) return;
	// the choice first, then the field it shows: the form follows the
	// schema's key order, so the maturity is put back after the choice
	const maturity = shape.maturity;
	delete shape.maturity;
	shape.start = z.string().refine((t) => t === "" || validDate(t), "A date");
	defaults.start = "";
	fields.start = {
		label: "Start date",
		widget: "date",
		hint: "Empty: today. Later: a forward start. Earlier: started, its past dates fixed on the stored closes; all past, its settlement.",
	};
	shape.length_mode = z.enum(["maturity", "end"]);
	defaults.length_mode = "maturity";
	if (maturity) shape.maturity = maturity;
	fields.length_mode = {
		label: "Length",
		optionLabels: { maturity: "Maturity", end: "End date" },
	};
	fields.maturity = {
		...fields.maturity,
		when: (v) => v.length_mode !== "end",
	};
	shape.end = z.string().refine((t) => t === "" || validDate(t), "A date");
	defaults.end = "";
	fields.end = {
		label: "End date",
		widget: "date",
		hint: "The last date; the dates in between stretch with it.",
		when: (v) => v.length_mode === "end",
	};
	if (s.observation_schedules > 0) {
		const modes = ["product"];
		if (s.observation_frequency) modes.push("interval");
		if (s.observation_schedules === 1) modes.push("dates");
		if (modes.length > 1) {
			shape.observations = z.enum(modes as [string, ...string[]]);
			defaults.observations = "product";
			fields.observations = {
				label: "Observations",
				optionLabels: {
					product: s.observation_frequency
						? (TENOR_LABELS[s.observation_frequency] ?? "Product's")
						: "Product's",
					interval: "Interval",
					dates: "Dates",
				},
			};
		}
		if (s.observation_frequency) {
			shape.observation_frequency = z.enum(TENORS);
			defaults.observation_frequency = s.observation_frequency;
			fields.observation_frequency = {
				label: "Frequency",
				optionLabels: TENOR_LABELS,
				when: (v) => v.observations === "interval",
			};
		}
		if (s.observation_schedules === 1) {
			shape.observation_dates = dateList(true);
			defaults.observation_dates = "";
			fields.observation_dates = {
				label: "Observation dates",
				widget: "dates",
				hint: "YYYY-MM-DD, separated by commas, strictly between the start and the end.",
				when: (v) => v.observations === "dates",
			};
		}
	}
	if (s.event_dates > 0) {
		shape.event_dates = dateList(true);
		defaults.event_dates = "";
		fields.event_dates = {
			label: s.event_dates === 1 ? "Event date" : "Event dates",
			widget: "dates",
			hint: `${s.event_dates} date${s.event_dates === 1 ? "" : "s"}, in order, strictly between the start and the end; empty keeps the product's.`,
		};
	}
}

/** The schedule part of the API body (empty when the form keeps the
 * product's dates). */
export function scheduleRequest(
	v: Record<string, unknown>,
): Record<string, unknown> {
	const out: Record<string, unknown> = {};
	if (v.start) out.start = String(v.start);
	if (v.length_mode === "end" && v.end) out.end = String(v.end);
	if (v.observations === "interval" && v.observation_frequency)
		out.observation_frequency = String(v.observation_frequency);
	if (v.observations === "dates") {
		const ds = parseDates(v.observation_dates);
		if (ds.length) out.observation_dates = ds;
	}
	const events = parseDates(v.event_dates);
	if (events.length) out.event_dates = events;
	return out;
}

/** The length part of the API body: the maturity, unless an end date
 * replaces it. */
export function usesEndDate(v: Record<string, unknown>): boolean {
	return v.length_mode === "end" && Boolean(v.end);
}
