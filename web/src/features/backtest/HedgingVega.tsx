import type { BacktestHedging } from "@/shared/api";
import { num, withInterval } from "./hedging";
import { compareMargins, focusOf } from "./hedgingReading";

/** What a second option, held against the vega of the first, changes. */
export function HedgingVega({ data }: { data: BacktestHedging }) {
	if (!data.vega_hedge) return null;
	const { option, result } = data.vega_hedge;
	const before = focusOf(data);
	const change = compareMargins(before, result);
	const a = before.margins.loss_probability.value;
	const b = result.margins.loss_probability.value;
	const verdict = {
		lower: `It pays: the margin needed falls from ${num(a)} to ${num(b)}.`,
		higher: `It does not pay here: the margin needed rises from ${num(a)} to ${num(b)}.`,
		same: "It makes no difference the simulation can measure to the margin needed.",
	}[change];
	const rows = [
		["Risk left", before.standard_deviation, result.standard_deviation],
		["Trading costs", before.costs, result.costs],
		[
			"Margin needed",
			before.margins.loss_probability,
			result.margins.loss_probability,
		],
	] as const;
	return (
		<section className="grid gap-4 rounded-md border border-hairline bg-surface p-4 lg:grid-cols-2">
			<div className="flex flex-col gap-2 text-sm text-ink-secondary">
				<h3 className="text-sm font-semibold text-ink">
					Adding a second option
				</h3>
				<p>
					<strong className="font-semibold text-ink">{verdict}</strong>
				</p>
				<p>
					An option gains or loses value when volatility moves, and the
					underlying does not. Only another option can offset that. At each date
					the hedge holds just enough of it for a small move of volatility to
					change nothing.
				</p>
				<p>
					At the start you {option.initial_quantity > 0 ? "buy" : "sell"}{" "}
					<span className="font-mono text-ink">
						{num(Math.abs(option.initial_quantity))}
					</span>{" "}
					of a {data.is_call ? "call" : "put"} struck at {num(option.strike)},{" "}
					{num(option.maturity)} years, priced {num(option.initial_price)}.
				</p>
				{option.kept_fraction > 0.01 && (
					<p>
						On {num(100 * option.kept_fraction, 1)}% of the dates it would have
						taken more than 10 of them: the quantity was left as it was.
					</p>
				)}
			</div>
			<div className="overflow-x-auto">
				<table className="w-full text-right text-sm">
					<thead className="text-xs text-ink-muted">
						<tr className="border-b border-hairline">
							<th className="py-1.5 text-left font-medium">
								<span className="sr-only">Figure</span>
							</th>
							<th className="px-2 font-medium">Underlying only</th>
							<th className="pl-2 font-medium">With the option</th>
						</tr>
					</thead>
					<tbody className="font-mono whitespace-nowrap">
						{rows.map(([name, x, y]) => (
							<tr key={name} className="border-b border-hairline/60">
								<td className="py-1.5 text-left font-sans text-ink-secondary">
									{name}
								</td>
								<td className="px-2">{withInterval(x, 2)}</td>
								<td className="pl-2">{withInterval(y, 2)}</td>
							</tr>
						))}
					</tbody>
				</table>
			</div>
		</section>
	);
}
