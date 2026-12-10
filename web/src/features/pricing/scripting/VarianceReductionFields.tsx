import { LabelText, Segmented, ToggleChip } from "@/shared/ui";
import { SAMPLER_LABELS } from "./samplerLabels";

export type Sampler = "pseudo" | "sobol" | "stratified";

/** How a script's Monte-Carlo reduces its variance (blueprint WP 19 §2.5). */
export type VarianceReduction = {
	sampler: Sampler;
	controlVariate: boolean;
	antithetic: boolean;
	importance: boolean;
};

export const DEFAULT_VARIANCE_REDUCTION: VarianceReduction = {
	sampler: "sobol",
	controlVariate: false,
	antithetic: true,
	importance: false,
};

/** The request fields of these choices. */
export function varianceReductionRequest(v: VarianceReduction) {
	return {
		sampler: v.sampler,
		control_variate: v.controlVariate,
		antithetic: v.antithetic,
		importance_sampling: v.importance,
	};
}

const CHECKS: {
	key: "controlVariate" | "antithetic" | "importance";
	label: string;
	title: string;
}[] = [
	{
		key: "controlVariate",
		label: "Control variate",
		title:
			"Regresses the discounted spot at up to 8 event dates (known means) out of the payoff; the diagnostics give the variance removed.",
	},
	{
		key: "antithetic",
		label: "Antithetic",
		title:
			"Pairs each path with its mirror. The pairs already cancel what is linear in the spot: the control variates do most without them.",
	},
	{
		key: "importance",
		label: "Importance",
		title:
			"Drifts the paths toward where the payoff pays (rare events: a deep out-of-the-money digital) and weights them back; kept only when a pilot shows the variance falls.",
	},
];

/** Sampler and variance-reduction choices of the scripting page: the
 * sampler as joined segments, the reductions as toggle chips (skill §6.3). */
export function VarianceReductionFields({
	value,
	onChange,
}: {
	value: VarianceReduction;
	onChange: (v: VarianceReduction) => void;
}) {
	return (
		<>
			<div className="flex flex-col gap-1">
				<LabelText>Sampler</LabelText>
				<Segmented
					label="Sampler"
					fill
					value={value.sampler}
					onChange={(sampler) => onChange({ ...value, sampler })}
					options={(Object.keys(SAMPLER_LABELS) as Sampler[]).map((k) => ({
						value: k,
						label: SAMPLER_LABELS[k],
						title:
							k === "sobol"
								? "Sobol randomised quasi-Monte Carlo with a Brownian bridge"
								: k === "stratified"
									? "Stratified on the terminal Brownian value"
									: undefined,
					}))}
				/>
			</div>
			<div className="flex flex-col gap-1">
				<LabelText>Variance reduction</LabelText>
				<div className="flex flex-wrap gap-2">
					{CHECKS.map((c) => (
						<ToggleChip
							key={c.key}
							pressed={value[c.key]}
							title={c.title}
							onChange={(on) => onChange({ ...value, [c.key]: on })}
						>
							{c.label}
						</ToggleChip>
					))}
				</div>
			</div>
		</>
	);
}
