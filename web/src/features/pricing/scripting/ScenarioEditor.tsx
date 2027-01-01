import { useEffect, useMemo, useState } from "react";
import type { ModelChoice } from "@/shared/api";
import { formatNumber } from "@/shared/format";
import { Badge, Button, SectionLabel } from "@/shared/ui";
import {
	type ModelOverrides,
	type ScenarioField,
	buildOverrides,
	currentValues,
	fieldKey,
	scenarioFields,
} from "./scenario";

/** Enough digits to show a calibrated value without rounding it away. */
const show = (v: number) => String(Number(v.toPrecision(6)));

function FitLine({
	fit,
}: {
	fit: NonNullable<ModelChoice["scenario"]>["fit"];
}) {
	if (!fit)
		return (
			<p className="text-2xs text-ink-muted">
				Correlations are historical: no market quote prices them, so there is no
				repricing error to show.
			</p>
		);
	const fmt = (v: number | null | undefined) =>
		v == null
			? "—"
			: fit.unit === "bp"
				? `${formatNumber(v, "plain")} bp`
				: `${formatNumber(v * 100, "plain")} vol pts`;
	return (
		<p className="text-2xs text-ink-secondary">
			{fit.unit === "bp" ? "Swaption normal-vol RMSE" : "IV RMSE"} vs quotes:{" "}
			<span className="font-mono text-ink">
				{fmt(fit.calibrated_rmse)} → {fmt(fit.scenario_rmse)}
			</span>{" "}
			(worst {fmt(fit.calibrated_worst)} → {fmt(fit.scenario_worst)};{" "}
			{fit.quotes})
		</p>
	);
}

function FieldInput({
	field,
	value,
	onChange,
}: {
	field: ScenarioField;
	value: string;
	onChange: (v: string) => void;
}) {
	const n = Number(value);
	const edited =
		value !== "" && Number.isFinite(n) && value !== show(field.calibrated);
	const invalid = !Number.isFinite(n) || n < field.min || n > field.max;
	return (
		<label className="flex flex-col gap-0.5 text-2xs">
			<span className="text-ink-muted">{field.label}</span>
			<input
				inputMode="decimal"
				aria-label={field.label}
				aria-invalid={invalid || undefined}
				className={
					"h-8 rounded-sm border bg-surface px-2 font-mono text-xs text-ink " +
					(invalid
						? "border-critical"
						: edited
							? "border-warning"
							: "border-hairline")
				}
				value={value}
				onChange={(e) => onChange(e.target.value)}
			/>
			<span className="text-ink-muted">
				{edited
					? `${field.origin ?? "calibrated"} ${show(field.calibrated)}`
					: " "}
			</span>
		</label>
	);
}

/**
 * A model scenario (issue 402): the calibrated parameters, editable, and a
 * reprice under the edited ones. While one differs, the price is badged as
 * not market-consistent and the repricing error of the market quotes,
 * before -> after, says what the departure costs.
 */
export function ScenarioEditor({
	choice,
	overrides,
	onChange,
}: {
	choice: ModelChoice;
	overrides: ModelOverrides | null;
	onChange: (next: ModelOverrides | null) => void;
}) {
	const fields = useMemo(() => scenarioFields(choice), [choice]);
	const applied = useMemo(
		() => currentValues(fields, overrides),
		[fields, overrides],
	);
	const [draft, setDraft] = useState<Record<string, string>>({});
	useEffect(() => {
		setDraft(
			Object.fromEntries(Object.entries(applied).map(([k, v]) => [k, show(v)])),
		);
	}, [applied]);
	if (!fields.length) return null;

	const numbers = Object.fromEntries(
		fields.map((f) => {
			// a value as first shown, rounded, is the value it stands for
			const text = draft[fieldKey(f)] ?? show(f.calibrated);
			const same = [f.calibrated, applied[fieldKey(f)]!].find(
				(v) => show(v) === text,
			);
			return [fieldKey(f), same ?? Number(text)];
		}),
	);
	const invalid = fields.some((f) => {
		const v = numbers[fieldKey(f)]!;
		return !Number.isFinite(v) || v < f.min || v > f.max;
	});
	const next = buildOverrides(fields, numbers);
	const dirty = JSON.stringify(next) !== JSON.stringify(overrides);
	const scenario = choice.scenario;

	return (
		<section
			aria-label="Model scenario"
			className="flex flex-col gap-3 rounded-md border border-hairline bg-surface p-4"
		>
			<div className="flex flex-wrap items-center gap-2">
				<SectionLabel>Model parameters</SectionLabel>
				{scenario ? (
					<Badge tone="warning">Scenario — not market-consistent</Badge>
				) : (
					<Badge tone="good">calibrated to the market</Badge>
				)}
			</div>
			<p className="text-2xs text-ink-muted">
				Edit a parameter to price a model scenario: the quotes barely pin some
				down (a correlation, κ against θ), and an exotic&apos;s price can move
				with them while the vanillas hardly do.
			</p>
			<div className="grid grid-cols-2 gap-x-3 gap-y-2 sm:grid-cols-3">
				{fields.map((f) => (
					<FieldInput
						key={fieldKey(f)}
						field={f}
						value={draft[fieldKey(f)] ?? ""}
						onChange={(v) => setDraft({ ...draft, [fieldKey(f)]: v })}
					/>
				))}
			</div>
			{scenario && <FitLine fit={scenario.fit} />}
			{scenario?.feller === false && (
				<p className="text-2xs text-warning">
					Feller (2κθ &gt; ξ²) does not hold under the scenario: the variance
					can reach 0.
				</p>
			)}
			<div className="flex gap-2">
				<Button
					size="sm"
					disabled={!dirty || invalid}
					onClick={() => onChange(next)}
				>
					Reprice scenario
				</Button>
				<Button
					size="sm"
					variant="ghost"
					disabled={!overrides && !Object.keys(next ?? {}).length}
					onClick={() => onChange(null)}
				>
					Reset to calibrated
				</Button>
			</div>
		</section>
	);
}
