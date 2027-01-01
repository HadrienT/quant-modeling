import type { BacktestHedging } from "@/shared/api";
import { DensityChart, useChartTheme } from "@/shared/viz";
import { hedgeLabel, num, withInterval } from "./hedging";
import { atHedgeVolatility, focusOf } from "./hedgingReading";

/** Where each method ends up: the chart, how to read it, and its figures. */
export function HedgingOutcomes({ data }: { data: BacktestHedging }) {
	const t = useChartTheme();
	const lo = data.bins[0]!;
	const hi = data.bins[data.bins.length - 1]!;
	const focus = focusOf(data);
	const worst = focus.quantiles["0.05"];
	const curves = [
		...data.hedges.map((h) => ({ label: hedgeLabel(h.hedge), result: h })),
		...(data.vega_hedge
			? [
					{
						label: `${hedgeLabel(data.focus)}, with a second option`,
						result: data.vega_hedge.result,
					},
				]
			: []),
	];
	const fixed = data.hedges.find((h) => atHedgeVolatility(h.hedge));
	const inside = (h: number[]) => h.reduce((a, b) => a + b, 0);
	return (
		<section className="flex flex-col gap-3">
			<DensityChart
				title="What you end up with"
				subtitle={`Gain or loss once the option has expired, per method, in currency, after ${data.side === "seller" ? "selling" : "buying"} it at ${fixed ? "the price its method gives" : "its fair price"}`}
				histograms={curves.map((c, i) => ({
					label: c.label,
					lo,
					hi,
					counts: c.result.histogram,
					total: inside(c.result.histogram),
					color: t.series[i % t.series.length],
					outline: true,
				}))}
				markers={[
					{ label: "Zero", x: 0 },
					...(worst != null && worst < 0 && worst > lo
						? [{ label: "Worse 1 time in 20", x: worst }]
						: []),
				]}
				labelMarkers
				xLabel="Loss on the left, gain on the right"
				xFormat={(v) => v.toFixed(hi - lo > 5 ? 0 : 1)}
				height={300}
			/>
			<div className="rounded-md border border-hairline bg-surface p-4">
				<h3 className="mb-2 text-sm font-semibold text-ink">
					How to read this chart
				</h3>
				<ul className="flex list-disc flex-col gap-1 pl-5 text-sm text-ink-secondary">
					<li>
						Each curve is one hedging method, tried on the same simulated
						markets.
					</li>
					<li>
						Left of the zero line you lost money, right of it you gained. The
						higher the curve, the more often that result came up.
					</li>
					<li>
						<strong className="font-semibold text-ink">
							Look at the width.
						</strong>{" "}
						A perfect hedge would be a single spike at zero. The narrower the
						curve, the better the hedge.
					</li>
					<li>
						A long tail on the left means rare but large losses. That is what
						the margin is for.
					</li>
				</ul>
			</div>
			<div className="overflow-x-auto rounded-md border border-hairline bg-surface p-4">
				<table className="w-full text-sm">
					<caption className="mb-2 text-left text-xs text-ink-muted">
						The methods compared. A difference smaller than the ± is not a
						difference.
					</caption>
					<thead className="text-xs text-ink-muted">
						<tr className="border-b border-hairline text-right">
							<th className="py-1.5 pr-3 text-left font-medium">Method</th>
							<th className="px-2 font-medium">Average result</th>
							<th className="px-2 font-medium">Risk left</th>
							<th className="px-2 font-medium">Trading costs</th>
							<th className="pl-2 font-medium">Margin needed</th>
						</tr>
					</thead>
					<tbody className="text-right font-mono whitespace-nowrap">
						{curves.map(({ label, result: h }) => (
							<tr key={label} className="border-b border-hairline/60">
								<td className="min-w-36 py-1.5 pr-3 text-left font-sans whitespace-normal text-ink-secondary">
									{label}
								</td>
								<td className="px-2" title={h.mean.convention}>
									{withInterval(h.mean, 2)}
								</td>
								<td className="px-2" title={h.standard_deviation.convention}>
									{withInterval(h.standard_deviation, 2)}
								</td>
								<td className="px-2" title={h.costs.convention}>
									{withInterval(h.costs, 2)}
								</td>
								<td
									className="pl-2"
									title={h.margins.loss_probability.convention}
								>
									{withInterval(h.margins.loss_probability, 2)}
								</td>
							</tr>
						))}
					</tbody>
				</table>
				<p className="mt-2 text-xs text-ink-muted">
					Risk left is the standard deviation of the result: the usual distance
					between what you get and the average.
				</p>
				{fixed && (
					<p className="mt-2 text-xs text-ink-muted">
						{hedgeLabel(fixed.hedge)} starts from the price at its own
						volatility, {num(100 * fixed.inception_volatility, 1)}%; the other
						methods start from the simulated market's price. When the two prices
						differ, its average result and its margin contain the gap: compare
						the risk left, not those two columns.
					</p>
				)}
			</div>
		</section>
	);
}
