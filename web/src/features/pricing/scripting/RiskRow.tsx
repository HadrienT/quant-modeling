import type { PricingResult } from "@/shared/api";
import { Badge } from "@/shared/ui";
import { Uncertainty } from "@/shared/ui/density";
import type { SmileDynamics } from "../deltaDynamics";
import { DynamicsBadge } from "../DeltaDynamics";
import { describe } from "./scriptRiskNames";

export type Risk = NonNullable<PricingResult["risks"]>[number];

/** One sensitivity: its name (marked when within two standard errors of
 * zero, noise rather than a greek), its value ± error, and its unit. */
export function RiskRow({
	risk,
	names,
	dynamics,
}: {
	risk: Risk;
	names: string[];
	dynamics?: SmileDynamics | null;
}) {
	const [name, unit] = describe(risk.label, names);
	const noise = Math.abs(risk.value) <= 2 * risk.std_error;
	return (
		<tr className="border-t border-hairline">
			<td className="py-1 pr-2 text-ink">
				{name}
				{/^spot(\[\d+\])?$/.test(risk.label) && (
					<DynamicsBadge dynamics={dynamics} />
				)}
				{noise && (
					<Badge tone="neutral" className="ml-2">
						not significant
					</Badge>
				)}
				<span className="block text-2xs text-ink-muted sm:hidden">{unit}</span>
			</td>
			<td className="px-2 py-1 text-right">
				<Uncertainty
					value={risk.value}
					stdError={risk.std_error}
					magnitude="greek"
				/>
			</td>
			<td className="hidden py-1 pl-2 text-2xs text-ink-secondary sm:table-cell">
				{unit}
			</td>
		</tr>
	);
}

/** The risks to a model's own parameters (issue 653): refitted every day,
 * correlated, not traded, so apart from the market greeks, with what a desk
 * hedges instead. */
export function ModelParameterRisks({
	risks,
	names,
}: {
	risks: Risk[];
	names: string[];
}) {
	if (risks.length === 0) return null;
	return (
		<div className="flex flex-col gap-1 border-t border-hairline pt-3">
			<h3 className="font-mono text-2xs tracking-wide text-ink-muted uppercase">
				Model-parameter risks
			</h3>
			<div className="overflow-x-auto">
				<table className="w-full text-sm">
					<tbody>
						{risks.map((r) => (
							<RiskRow key={r.label} risk={r} names={names} />
						))}
					</tbody>
				</table>
			</div>
			<p className="text-2xs text-ink-muted">
				The model&apos;s parameters are refitted to the market every day and are
				not traded, so they are not hedged as such. The vega by quoted option
				(Diagnostics, Market vega) carries these risks through the calibration
				to the implied vols it was fitted to.
			</p>
		</div>
	);
}
