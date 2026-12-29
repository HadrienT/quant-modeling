import type { ReactNode } from "react";
import type { XvaResponse } from "@/shared/api";
import { ProfileChart } from "@/shared/viz";
import { Figure } from "./Explained";
import { amount, pct, plusMinus, signed } from "./format";

/**
 * The same netting set under the leverage ratio, the other capital
 * requirement: a share of the exposure whatever its risk. The bank holds the
 * larger of the two for all its business, so the figures stand side by side
 * and are never added.
 */
export function LeveragePanel({
	leverage: l,
	control,
}: {
	leverage: XvaResponse["capital"]["leverage"];
	control?: ReactNode;
}) {
	if (!l && !control) return null;
	return (
		<section className="flex flex-col gap-3">
			<div className="flex flex-wrap items-center gap-2">
				<h3 className="text-sm font-semibold text-ink">Leverage ratio</h3>
				{control}
			</div>
			{!l ? (
				<p className="text-sm text-ink-secondary">
					Capital also has a floor that ignores risk: Tier 1 of at least 3 % of
					the exposure. Turn it on to compare it with the capital above.
				</p>
			) : (
				<>
					<div className="grid grid-cols-2 gap-2 sm:grid-cols-4">
						<Figure
							label="Leverage exposure"
							value={amount(l.exposure_today)}
							note="value and add-on, × 1.4"
						/>
						<Figure
							label={`Tier 1 at ${pct(l.ratio, 1)}`}
							value={amount(l.tier1_today)}
							note={`${amount(l.risk_based_tier1_today)} risk-based`}
						/>
						<Figure
							label="Cost if leverage binds"
							value={signed(l.cost.value)}
							note={plusMinus(l.cost.error)}
						/>
						<Figure
							label="Cost if risk binds"
							value={signed(l.risk_based_cost.value)}
							note={plusMinus(l.risk_based_cost.error)}
						/>
					</div>
					<p className="text-xs text-ink-muted">
						The two are alternatives, not a sum. Which one binds is decided on
						the whole bank, not on this netting set. The risk-based figures are
						the Tier 1 part, 6/8, of the capital and of the KVA above.
					</p>
					<ProfileChart
						title="Expected leverage exposure"
						times={l.times}
						lines={[{ label: "Exposure", values: l.expected_exposure }]}
						height={240}
					/>
				</>
			)}
		</section>
	);
}
