import type { ModelChoice, Schemas } from "@/shared/api";
import {
	HESTON_ROWS,
	JUMP_ROWS,
	type JumpModel,
	isJumpModel,
} from "./jumpParameters";

/**
 * A model scenario (issue 402): calibrated parameters edited by hand. The
 * page keeps the edits in the URL (`?ov=`) and hands them to the pricing
 * panels inside the form values under OVERRIDES_KEY, which pricingBody
 * turns into the request's `model_overrides`. Only the parameters that
 * differ from the calibrated value are sent: an edit back to it is no edit.
 */

export type ModelOverrides = Schemas["ModelOverrides"];
export type ModelScenario = Schemas["ModelScenario"];

export const OVERRIDES_KEY = "__model_overrides";

type Block =
	| "heston"
	| JumpModel
	| "rough_bergomi"
	| "hull_white"
	| "flat_vol"
	| "correlation"
	| "common_jumps";

export type ScenarioField = {
	block: Block;
	/** the parameter's name in the block ("rho(0,1)" for a correlation) */
	name: string;
	label: string;
	calibrated: number;
	/** what `calibrated` is when no quote gives it ("assumed") */
	origin?: string;
	min: number;
	max: number;
};

/** jump_models.COMMON_SHARE: the share of common jumps when none is given. */
const COMMON_SHARE = 0.5;

const ROUGH: [string, string, number, number][] = [
	["H", "H Hurst exponent", 0.001, 0.499],
	["eta", "η vol of vol", 1e-4, 10],
	["rho", "ρ spot / vol correlation", -0.999, 0.999],
];

/** The historical correlation a scenario replaced, or the one priced. */
function baseCorrelation(choice: ModelChoice): number[][] | null {
	const c = choice.correlation;
	if (!c || !choice.underlyings || choice.underlyings.length < 2) return null;
	if (choice.correlation_source === "typed") return null;
	const out = c.map((row) => [...row]);
	for (const p of choice.scenario?.parameters ?? []) {
		const m = /^rho\((\d+),(\d+)\)$/.exec(p.name);
		if (p.model === "correlation" && m && p.calibrated != null) {
			out[+m[1]!]![+m[2]!] = out[+m[2]!]![+m[1]!] = p.calibrated;
		}
	}
	return out;
}

/** The parameters of the model priced that a scenario may edit, with their
 * calibrated values; empty for local vol and SLV (surfaces, not a handful
 * of numbers) and for typed inputs. */
export function scenarioFields(choice: ModelChoice): ScenarioField[] {
	const cal = choice.calibration;
	const out: ScenarioField[] = [];
	const add = (
		block: Block,
		rows: [string, string, number, number][],
		src: object,
	) =>
		rows.forEach(([name, label, min, max]) =>
			out.push({
				block,
				name,
				label,
				calibrated: (src as Record<string, number>)[name]!,
				min,
				max,
			}),
		);
	if (choice.model === "heston" && cal?.heston)
		add("heston", HESTON_ROWS, cal.heston);
	if (isJumpModel(choice.model) && cal?.jumps)
		add(
			choice.model,
			JUMP_ROWS[choice.model],
			Object.fromEntries(cal.jumps.parameters.map((p) => [p.name, p.value])),
		);
	if (choice.model === "rough_bergomi" && cal?.rough_bergomi)
		add("rough_bergomi", ROUGH, cal.rough_bergomi);
	const rates = choice.rates_calibration;
	if (choice.model === "hull_white" && rates?.calibrated)
		add(
			"hull_white",
			[
				["mean_reversion", "a mean reversion", 1e-4, 1],
				["sigma", "σ short-rate vol", 1e-5, 0.2],
			],
			rates,
		);
	if (
		(choice.model === "black_scholes" || choice.model === "hull_white") &&
		cal?.flat_vol != null
	)
		out.push({
			block: "flat_vol",
			name: "vol",
			label: "σ flat vol",
			calibrated: cal.flat_vol,
			min: 1e-4,
			max: 5,
		});
	const corr = baseCorrelation(choice);
	corr?.forEach((row, i) =>
		row.forEach((c, j) => {
			if (j > i)
				out.push({
					block: "correlation",
					name: `rho(${i},${j})`,
					label: `ρ spot(${i}) / spot(${j})`,
					calibrated: c,
					min: -1,
					max: 1,
				});
		}),
	);
	if (choice.common_jumps)
		out.push({
			block: "common_jumps",
			name: "share",
			label: "Share of common jumps",
			calibrated: COMMON_SHARE,
			origin: "assumed",
			min: 0,
			max: 1,
		});
	return out;
}

const key = (f: ScenarioField) => `${f.block}.${f.name}`;

/** The value each field has under the current overrides. */
export function currentValues(
	fields: ScenarioField[],
	overrides: ModelOverrides | null,
): Record<string, number> {
	const out: Record<string, number> = {};
	for (const f of fields) {
		let v: number | null | undefined = f.calibrated;
		if (f.block === "flat_vol") v = overrides?.flat_vol ?? v;
		else if (f.block === "correlation") {
			const [i, j] = f.name.slice(4, -1).split(",").map(Number);
			v = overrides?.correlation?.[i!]?.[j!] ?? v;
		} else {
			const b = overrides?.[f.block] as Record<string, number | null> | null;
			v = b?.[f.name] ?? v;
		}
		out[key(f)] = v;
	}
	return out;
}

/** The overrides that turn the calibrated values into `values`: only what
 * differs, null when nothing does. A correlation is sent whole (the API
 * checks the matrix, not pairs). */
export function buildOverrides(
	fields: ScenarioField[],
	values: Record<string, number>,
): ModelOverrides | null {
	const out: Record<string, unknown> = {};
	let corr: number[][] | null = null;
	let corrChanged = false;
	const pairs = fields.filter((f) => f.block === "correlation");
	if (pairs.length) {
		const n = Math.round((1 + Math.sqrt(1 + 8 * pairs.length)) / 2);
		corr = Array.from({ length: n }, (_, i) =>
			Array.from({ length: n }, (_, j) => (i === j ? 1 : 0)),
		);
	}
	for (const f of fields) {
		const v = values[key(f)] ?? f.calibrated;
		const changed = Number.isFinite(v) && v !== f.calibrated;
		if (f.block === "correlation") {
			const [i, j] = f.name.slice(4, -1).split(",").map(Number);
			corr![i!]![j!] = corr![j!]![i!] = v;
			corrChanged ||= changed;
		} else if (changed && f.block === "flat_vol") out.flat_vol = v;
		else if (changed)
			out[f.block] = { ...((out[f.block] as object) ?? {}), [f.name]: v };
	}
	if (corrChanged) out.correlation = corr;
	return Object.keys(out).length ? (out as ModelOverrides) : null;
}

export function fieldKey(f: ScenarioField): string {
	return key(f);
}

/** The form values with the overrides the pricing panels should send. */
export function withOverrides(
	values: Record<string, unknown>,
	overrides: ModelOverrides | null,
): Record<string, unknown> {
	return overrides ? { ...values, [OVERRIDES_KEY]: overrides } : values;
}

/** Split what withOverrides joined. */
export function splitOverrides(values: Record<string, unknown>): {
	form: Record<string, unknown>;
	overrides: ModelOverrides | null;
} {
	if (!(OVERRIDES_KEY in values)) return { form: values, overrides: null };
	const { [OVERRIDES_KEY]: overrides, ...form } = values;
	return { form, overrides: (overrides as ModelOverrides) ?? null };
}
