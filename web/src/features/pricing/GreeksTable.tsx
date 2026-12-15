import { NumberCell } from "@/shared/ui";
import type { SmileDynamics } from "./deltaDynamics";
import { DynamicsBadge } from "./DeltaDynamics";

const GREEKS = [
	"delta",
	"gamma",
	"vega",
	"theta",
	"rho",
	"vanna",
	"volga",
] as const;

/** Each greek's name and unit, as the adjoint table gives them. */
const GREEK_UNITS: Record<(typeof GREEKS)[number], [string, string]> = {
	delta: ["Delta", "per 1.00 of spot"],
	gamma: ["Gamma", "per 1.00 of spot, squared"],
	vega: ["Vega", "per 1.00 of vol (÷100 for one vol point)"],
	theta: ["Theta", "per year (÷365 for one day)"],
	rho: ["Rho", "per 1.00 of rate (÷10,000 for one bp)"],
	// the analytic and PDE engines' (issue 549), in the Monte Carlo's units
	vanna: ["Vanna", "d delta / d vol, per 1.00 of vol (÷100 for one vol point)"],
	volga: ["Volga", "d vega / d vol, per 1.00 of vol (÷100 for one vol point)"],
};

/** A rates product's: the rate is the underlying, sigma the short rate's. */
const RATES_GREEK_UNITS: Record<(typeof GREEKS)[number], [string, string]> = {
	...GREEK_UNITS,
	gamma: ["Gamma", "per 1.00 of rate, squared (÷10⁸ per bp²)"],
	vega: ["Vega", "per 1.00 of the short rate's σ (÷10,000 for one bp)"],
	rho: ["Rho (DV01 × 10,000)", "per 1.00 of rate (÷10,000 for one bp)"],
};

/**
 * The first-order greeks with their standard errors and units; on a phone
 * the unit moves under the greek's name. Bumped greeks are named under the
 * table, with how they were computed.
 */
export function GreeksTable({
	greeks,
	rates,
	bumped,
	sameDraws,
	dynamics,
	intervalNote,
}: {
	greeks: Record<string, number | null | undefined>;
	rates: boolean;
	bumped: string[];
	sameDraws: boolean;
	/** the smile dynamics delta and gamma assume (issue 559) */
	dynamics?: SmileDynamics | null;
	/** what a std error means when it comes from replicates (issue 494) */
	intervalNote?: string | null;
}) {
	if (!GREEKS.some((n) => greeks[n] != null)) return null;
	const units = rates ? RATES_GREEK_UNITS : GREEK_UNITS;
	const se = (name: string) => greeks[`${name}_std_error`];
	return (
		<table className="w-full border border-hairline bg-surface text-sm">
			<thead>
				<tr className="font-mono text-2xs tracking-wide text-ink-muted uppercase">
					<th className="px-3 py-2 text-left font-normal">Greek</th>
					<th className="px-3 py-2 text-right font-normal">Value</th>
					<th className="px-3 py-2 text-right font-normal">Std error</th>
					<th className="hidden px-3 py-2 text-left font-normal sm:table-cell">
						Unit
					</th>
				</tr>
			</thead>
			<tbody className="font-mono tabular-nums">
				{GREEKS.map((name) => {
					const v = greeks[name];
					if (v == null) return null;
					return (
						<tr key={name} className="border-t border-hairline">
							<td className="px-3 py-2 text-left font-sans text-ink">
								{units[name][0]}
								{(name === "delta" || name === "gamma") && (
									<DynamicsBadge dynamics={dynamics} />
								)}
								<span className="block text-2xs text-ink-muted sm:hidden">
									{units[name][1]}
								</span>
							</td>
							<td className="px-3 py-2 text-right">
								<NumberCell value={v} magnitude="greek" />
							</td>
							<td className="px-3 py-2 text-right text-ink-muted">
								{se(name) != null ? (
									<NumberCell value={se(name)} magnitude="greek" />
								) : (
									"—"
								)}
							</td>
							<td className="hidden px-3 py-2 text-left font-sans text-2xs text-ink-secondary sm:table-cell">
								{units[name][1]}
							</td>
						</tr>
					);
				})}
			</tbody>
			{(bumped.length > 0 || intervalNote) && (
				<caption className="caption-bottom px-3 py-2 text-left text-2xs text-ink-muted">
					{bumped.length > 0 && (
						<>
							{bumped.join(", ")}: not given by this engine, computed by bumping
							the input and revaluing
							{sameDraws ? " on the same random draws" : ""} (finite
							differences, no standard error). Per unit of spot, volatility,
							rate; theta per year.{" "}
						</>
					)}
					{intervalNote}
				</caption>
			)}
		</table>
	);
}
