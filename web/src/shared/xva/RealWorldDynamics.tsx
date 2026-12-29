import type { XvaMarket } from "@/shared/api";
import { bp, pct, signedCorrelation, twoDecimals } from "./format";

/** One figure of a factor: what was used, and the error of the estimate it is
 * when the request did not set it. */
interface Cell {
	value: string;
	note: string;
}

interface Row {
	factor: string;
	reversion: Cell;
	level: Cell;
	volatility: Cell;
}

const cell = (value: string, error: string, given: boolean): Cell => ({
	value,
	note: given ? "set" : error && `± ${error}`,
});

/** A short rate, dr = a(θ − r)dt + σ dW. */
interface Rate {
	mean_reversion: number;
	long_run_rate: number | null;
	sigma: number;
	mean_reversion_std_error: number | null;
	long_run_rate_std_error: number | null;
	sigma_std_error?: number;
}

function rateRow(
	factor: string,
	r: Rate,
	overridden: string[],
	prefix = "",
): Row {
	const given = (name: string) => overridden.includes(prefix + name);
	const walk = r.mean_reversion === 0;
	const error = (v: number | null, show: (v: number) => string) =>
		v == null ? "" : show(v);
	return {
		factor,
		reversion: walk
			? { value: "none seen", note: "" }
			: cell(
					twoDecimals(r.mean_reversion),
					error(r.mean_reversion_std_error, twoDecimals),
					given("mean_reversion"),
				),
		level: walk
			? { value: "today's", note: "" }
			: cell(
					pct(r.long_run_rate),
					error(r.long_run_rate_std_error, pct),
					given("long_run_rate"),
				),
		volatility: cell(
			bp(r.sigma),
			r.sigma_std_error == null ? "" : bp(r.sigma_std_error),
			given("sigma"),
		),
	};
}

const NONE_SEEN =
	" “None seen” does not mean there is none: over these weeks the reversion is " +
	"smaller than its own error.";

/** The two-currency history starts with the euro rate's, in 2004; the dollar
 * rate of a single-currency netting set is read since 1990. */
const LONGER_ALONE =
	" A netting set in dollars alone reads a longer history, over which the same " +
	"USD rate can show one.";

function noneSeen(two: NonNullable<XvaMarket["historical_currencies"]>) {
	if (two.domestic.mean_reversion === 0) return NONE_SEEN + LONGER_ALONE;
	return two.foreign.mean_reversion === 0 ? NONE_SEEN : "";
}

/** The page shows the pricing model's correlations too, and they differ. */
const otherCorrelations = (f: NonNullable<XvaMarket["foreign"]>) =>
	`The pricing measure has its own, shown with the second currency, on other rates over another ` +
	`period, the 5-year ones from ${f.correlation_start} to ${f.correlation_end}. A 3-month rate ` +
	`follows its own central bank, a 5-year one usually moves more with the other market's. `;

/**
 * The dynamics the real-world scenarios were drawn from, each figure with the
 * error of its estimate: volatilities are known, speeds and long-run levels
 * hardly, and the risk measures depend on them.
 */
export function RealWorldDynamics({ market }: { market: XvaMarket }) {
	const one = market.historical;
	const two = market.historical_currencies;
	if (!one && !two) return null;
	const rows: Row[] = [];
	if (two) {
		rows.push(
			rateRow(
				`${two.domestic.currency} 3-month rate`,
				two.domestic,
				two.overridden,
			),
			rateRow(
				`${two.foreign.currency} 3-month rate`,
				two.foreign,
				two.overridden,
				"foreign_",
			),
			{
				factor: `${two.foreign.currency}/${two.domestic.currency}`,
				reversion: { value: "none", note: "" },
				level: {
					value: two.fx_drift === 0 ? "today's" : "drifts",
					note: two.fx_drift === 0 ? "" : `${pct(two.fx_drift, 1)} a year`,
				},
				volatility: cell(
					pct(two.fx_volatility, 1),
					pct(two.fx_volatility_std_error, 1),
					two.overridden.includes("fx_volatility"),
				),
			},
		);
	} else if (one) {
		rows.push(rateRow(`${market.currency} 3-month rate`, one, one.overridden));
	}
	const sample = two
		? `Estimated together on ${two.observations} weeks from ${two.since} to ${two.until}.`
		: `Estimated on ${one!.observations} days since ${one!.since}.`;
	return (
		<section className="flex flex-col gap-1 rounded-md border border-hairline bg-surface p-3">
			<div className="overflow-x-auto">
				<table className="w-full text-sm">
					<caption className="pb-1 text-left text-xs font-medium text-ink-secondary">
						What the real-world scenarios are drawn from
					</caption>
					<thead className="text-left text-xs text-ink-muted">
						<tr>
							<th className="py-1 font-normal">Factor</th>
							<th className="py-1 text-right font-normal">
								Reversion, per year
							</th>
							<th className="py-1 text-right font-normal">Long-run level</th>
							<th className="py-1 text-right font-normal">Volatility</th>
						</tr>
					</thead>
					<tbody>
						{rows.map((r) => (
							<tr key={r.factor} className="border-t border-hairline">
								<th
									scope="row"
									className="py-1 pr-3 text-left font-normal text-ink-secondary"
								>
									{r.factor}
								</th>
								{[r.reversion, r.level, r.volatility].map((c, i) => (
									<td key={i} className="py-1 pl-3 text-right font-mono">
										{c.value}{" "}
										{c.note && (
											<span className="text-xs whitespace-nowrap text-ink-muted">
												{c.note}
											</span>
										)}
									</td>
								))}
							</tr>
						))}
					</tbody>
				</table>
			</div>
			<p className="text-2xs leading-relaxed text-ink-muted">
				{sample}{" "}
				{two &&
					`Correlations: ${signedCorrelation(two.correlation_rates)} between the rates, ` +
						`${signedCorrelation(two.correlation_domestic_fx)} and ${signedCorrelation(two.correlation_foreign_fx)} ` +
						`of the ${two.domestic.currency} and ${two.foreign.currency} rates with the exchange rate. `}
				{two && market.foreign && otherCorrelations(market.foreign)}
				Volatilities are well determined; the speed of reversion and the
				long-run level are not, and the profiles above depend on them.
				{two && noneSeen(two)}
			</p>
		</section>
	);
}
