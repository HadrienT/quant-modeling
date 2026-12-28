import type { XvaEquityCorrelation, XvaEquityMarket } from "@/shared/api";
import { pct, signedCorrelation, twoDecimals } from "./format";

type Estimate = XvaEquityMarket["correlation"];

function Interval({ estimate }: { estimate: Estimate }) {
	return (
		<td className="px-2 py-1 text-right font-mono text-xs whitespace-nowrap">
			{signedCorrelation(estimate.value)}{" "}
			<span className="text-ink-muted">
				[{signedCorrelation(estimate.low)}, {signedCorrelation(estimate.high)}]
			</span>
		</td>
	);
}

const HEAD = "px-2 py-1 text-right font-normal";
const CELL = "px-2 py-1 text-right font-mono text-xs whitespace-nowrap";

/**
 * The shares of a netting set with options on several: one row each, then
 * the correlation of every pair, historical estimates with their intervals.
 */
export function EquityMarketsTable({
	markets,
	correlations,
}: {
	markets: XvaEquityMarket[];
	correlations: XvaEquityCorrelation[];
}) {
	const first = markets[0]!;
	// The netting set also holds trades in euros or on the exchange rate.
	const euros = Boolean(first.correlation_fx);
	return (
		<section className="flex min-w-0 flex-col gap-2 rounded-md border border-hairline bg-surface p-3">
			<h2 className="text-sm font-semibold text-ink">
				The shares: {markets.map((m) => m.ticker).join(", ")}
			</h2>
			<div className="overflow-x-auto">
				<table className="w-full text-sm">
					<caption className="sr-only">
						Market and model inputs of each share
					</caption>
					<thead className="text-xs text-ink-muted">
						<tr>
							<th className="sticky left-0 bg-surface px-2 py-1 text-left font-normal">
								Share
							</th>
							<th className={HEAD}>Close</th>
							<th className={HEAD}>Dividend yield</th>
							<th className={HEAD}>Option, strike and years</th>
							<th className={HEAD}>Its volatility</th>
							<th className={HEAD}>In the model</th>
							<th className={HEAD}>Correlation with the rate</th>
							{euros && (
								<>
									<th className={HEAD}>With the euro rate</th>
									<th className={HEAD}>With the euro in dollars</th>
								</>
							)}
						</tr>
					</thead>
					<tbody>
						{markets.map((m) => (
							<tr key={m.ticker} className="border-t border-hairline">
								<th
									scope="row"
									className="sticky left-0 bg-surface px-2 py-1 text-left font-mono text-xs font-normal text-ink"
								>
									{m.ticker}
								</th>
								<td className={CELL}>{twoDecimals(m.spot)}</td>
								<td className={CELL}>
									{pct(m.dividend_yield)}
									{m.dividend_as_of ? "" : " (none stored)"}
								</td>
								<td className={CELL}>
									{twoDecimals(m.calibration_strike)},{" "}
									{twoDecimals(m.calibration_expiry)} y
								</td>
								<td className={CELL}>
									{pct(m.market_volatility, 1)}
									{m.volatility_proxied ? " (proxy)" : ""}
								</td>
								<td className={CELL}>{pct(m.spot_volatility, 1)}</td>
								<Interval estimate={m.correlation} />
								{m.correlation_foreign_rate && m.correlation_fx && (
									<>
										<Interval estimate={m.correlation_foreign_rate} />
										<Interval estimate={m.correlation_fx} />
									</>
								)}
							</tr>
						))}
					</tbody>
				</table>
			</div>
			<div className="overflow-x-auto">
				<table className="text-sm">
					<caption className="sr-only">
						Correlation of each pair of shares
					</caption>
					<thead className="text-xs text-ink-muted">
						<tr>
							<th className="sticky left-0 bg-surface px-2 py-1 text-left font-normal">
								Pair of shares
							</th>
							<th className={HEAD}>Correlation</th>
						</tr>
					</thead>
					<tbody>
						{correlations.map((c) => (
							<tr
								key={`${c.first} ${c.second}`}
								className="border-t border-hairline"
							>
								<th
									scope="row"
									className="sticky left-0 bg-surface px-2 py-1 text-left font-mono text-xs font-normal text-ink"
								>
									{c.first}, {c.second}
								</th>
								<Interval estimate={c.estimate} />
							</tr>
						))}
					</tbody>
				</table>
			</div>
			<p className="text-xs leading-relaxed text-ink-muted">
				Each share is simulated with the interest rate as a lognormal price, its
				volatility in the model set so that the option shown has its market
				volatility. Correlations: historical, with their 95 % interval, on the
				same {first.correlation.weeks} weekly changes of{" "}
				{first.correlation_series[0]} and of the closes, from{" "}
				{first.correlation_start} to {first.correlation_end}.
			</p>
		</section>
	);
}
