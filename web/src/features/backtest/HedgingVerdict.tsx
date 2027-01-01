import type { BacktestHedging } from "@/shared/api";
import { Card, PanelHeader } from "@/shared/ui";
import { hedgeLabel, num, withInterval } from "./hedging";
import {
	atHedgeVolatility,
	focusOf,
	oneIn,
	premiumName,
	quote,
} from "./hedgingReading";

/**
 * The answer first: what the hedge leaves on average, how bad it gets, and the
 * price to quote for that risk to be paid. Then the margin under its three
 * definitions, each with its interval.
 */
export function HedgingVerdict({ data }: { data: BacktestHedging }) {
	const h = focusOf(data);
	const seller = data.side === "seller";
	const mean = h.mean.value ?? 0;
	const nearZero = (h.mean.lower ?? 0) <= 0 && (h.mean.upper ?? 0) >= 0;
	const margin = h.margins.loss_probability.value ?? 0;
	const q = quote(data, h, margin);
	const reference = premiumName(h.hedge);
	const possible = q.price > 0;
	const worst = h.quantiles["0.05"];
	const rows = [
		{
			name: "Cover the average loss",
			help: "On average you break even. It pays the trading costs, not the risk.",
			metric: h.margins.break_even,
		},
		{
			name: `Lose money only ${oneIn(data.loss_probability)}`,
			help: "The margin used everywhere on this page.",
			metric: h.margins.loss_probability,
		},
		{
			name: `Break even over the worst ${num(100 * data.loss_probability, 0)}% of cases`,
			help: "The most careful: it also counts how large the rare losses are.",
			metric: h.margins.expected_shortfall,
		},
	];
	return (
		<Card className="p-0">
			<PanelHeader label={seller ? "Price to ask" : "Price to offer"}>
				{hedgeLabel(h.hedge)}
			</PanelHeader>
			<div className="grid gap-6 p-4 lg:grid-cols-[minmax(0,1fr)_minmax(0,1.2fr)]">
				<div className="flex flex-col gap-2">
					<p className="font-mono text-xl font-semibold text-accent">
						{possible ? num(q.price) : "No price"}
					</p>
					<p className="text-sm text-ink-secondary">
						{possible ? (
							<>
								{seller ? "instead of" : "rather than"} the {reference} of{" "}
								<span className="font-mono text-ink">{num(data.premium)}</span>:
								a margin of{" "}
								<span className="font-mono text-ink">{num(margin)}</span>
								{q.volatility != null &&
									`, or about ${num(100 * q.volatility, 1)}% volatility against ${num(100 * h.inception_volatility, 1)}%`}
								.
							</>
						) : (
							<>
								The margin needed, {num(margin)}, is more than the {reference} (
								{num(data.premium)}).
							</>
						)}
					</p>
					{atHedgeVolatility(h.hedge) && (
						<p className="text-xs text-ink-muted">
							This method values the option at your own fixed volatility,{" "}
							{num(100 * h.inception_volatility, 1)}%, which can differ from the
							simulated market's price. The gap is counted in the average result
							and in the margin.
						</p>
					)}
					<ul className="flex list-disc flex-col gap-1 pl-5 text-sm text-ink-secondary">
						<li>
							You {seller ? "sell" : "buy"} this {data.is_call ? "call" : "put"}{" "}
							at the {reference} and hedge it until it expires.{" "}
							{nearZero
								? "On average you end close to zero."
								: `On average you ${mean < 0 ? "lose" : "gain"} ${num(Math.abs(mean))}.`}{" "}
							Trading costs alone are {num(h.costs.value)}.
						</li>
						<li>
							The average hides the risk. 1 time in 20 you{" "}
							{(worst ?? 0) < 0
								? `lose more than ${num(-(worst ?? 0))}`
								: `gain less than ${num(worst)}`}
							.
						</li>
						<li>
							With the margin above, you lose money only{" "}
							{oneIn(data.loss_probability)}.
						</li>
					</ul>
				</div>
				<div className="overflow-x-auto">
					<table className="w-full text-sm">
						<caption className="mb-2 text-left text-xs text-ink-muted">
							{seller
								? `Margin to add to the ${reference}, depending on what you want`
								: `Margin to take off the ${reference}, depending on what you want`}
						</caption>
						<thead className="text-xs text-ink-muted">
							<tr className="border-b border-hairline">
								<th className="py-1.5 text-left font-medium">To…</th>
								<th className="px-2 text-right font-medium">Margin</th>
								<th className="pl-2 text-right font-medium">Price</th>
							</tr>
						</thead>
						<tbody>
							{rows.map((r) => {
								const price = quote(data, h, r.metric.value ?? 0).price;
								return (
									<tr
										key={r.name}
										className="border-b border-hairline/60 align-top"
									>
										<td className="py-2 pr-2 text-ink">
											{r.name}
											<span className="block text-xs text-ink-muted">
												{r.help}
											</span>
										</td>
										<td
											className="px-2 py-2 text-right font-mono whitespace-nowrap"
											title={r.metric.convention}
										>
											{withInterval(r.metric, 2)}
										</td>
										<td className="py-2 pl-2 text-right font-mono">
											{price > 0 ? num(price) : "none"}
										</td>
									</tr>
								);
							})}
						</tbody>
					</table>
				</div>
			</div>
			<p className="border-t border-hairline px-4 py-2 text-xs text-ink-muted">
				For one option hedged alone, in the simulated market chosen. In a book
				of many options part of the risk cancels out, so a desk can charge less.
			</p>
		</Card>
	);
}
