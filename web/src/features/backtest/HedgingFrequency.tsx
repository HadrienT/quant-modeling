import type { BacktestHedging } from "@/shared/api";
import { PointLinesChart } from "@/shared/viz";
import { num } from "./hedging";
import { bestFrequency, everyDays, remainingRisk } from "./hedgingReading";

/**
 * Risk against costs by number of rebalancings, for the method studied: the
 * risk falls, the costs rise, and the margin that counts both says where to
 * stop.
 */
export function HedgingFrequency({ data }: { data: BacktestHedging }) {
	const points = data.frequency?.points;
	if (!points?.length) return null;
	const best = bestFrequency(points);
	const n = points[best]!.rebalances;
	const atEnd = best === points.length - 1;
	const rest = remainingRisk(points);
	const free = points.every((p) => !p.costs.value);
	return (
		<section className="flex flex-col gap-3">
			<PointLinesChart
				title="How often to rebalance the hedge"
				subtitle="Hedging more often lowers the risk and raises the costs. The margin needed counts both. In currency."
				settings={points.map((p) => String(p.rebalances))}
				settingLabel="Rebalancings"
				lines={[
					{
						label: "Risk left",
						points: points.map((p) => p.standard_deviation),
					},
					{ label: "Trading costs", points: points.map((p) => p.costs) },
					{
						label: "Margin needed",
						points: points.map((p) => p.margins.loss_probability),
					},
				]}
				mark={{ index: best, label: `Enough: ${n}` }}
				xLabel="Number of rebalancings over the option's life"
			/>
			<div className="flex flex-col gap-2 rounded-md border border-hairline bg-surface p-4 text-sm text-ink-secondary">
				<p>
					<strong className="font-semibold text-ink">
						{atEnd
							? `The margin is still falling at ${n} rebalancings, the most tested here.`
							: `About ${n} rebalancings are enough, ${everyDays(data.maturity, n)}.`}
					</strong>{" "}
					{atEnd
						? "With these costs, hedge as often as you can."
						: "Beyond that, the margin no longer falls by more than the simulation can measure."}
					{free &&
						" You entered no trading cost, so hedging more often costs nothing here: enter yours for a useful answer."}
				</p>
				{rest && rest.share > 0.7 && (
					<p>
						Going from {rest.from.rebalances} to {rest.last.rebalances}{" "}
						rebalancings leaves {num(100 * rest.share, 0)}% of the risk. If the
						dates were the only problem, half of it would remain. The rest comes
						from volatility that moves or prices that jump, and trading the
						underlying more often cannot remove it.
						{!data.vega_hedge &&
							" Against moving volatility, try adding a second option."}
					</p>
				)}
			</div>
		</section>
	);
}
