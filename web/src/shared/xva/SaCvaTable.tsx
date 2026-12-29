import type { XvaSensitivities } from "@/shared/api";
import { amount, pct, tenorLabel } from "./format";

/**
 * SA-CVA: the capital for CVA risk computed from sensitivities (Basel
 * framework, MAR50) — each sensitivity, its supervisory risk weight, and the
 * capital of each risk class, FX and equity ones when the netting set has them,
 * with and without hedges when the request asks for them.
 */
export function SaCvaTable({ sa }: { sa: XvaSensitivities["sa_cva"] }) {
	const hedged = sa.hedged;
	const abroad = sa.currencies.map((c) => c.currency).join(", ");
	const alsoAbroad = abroad ? ` · USD and ${abroad}` : "";
	const rows: {
		name: string;
		detail: string;
		capital: number;
		after: number | undefined;
	}[] = [
		{
			name: "Interest-rate delta",
			detail:
				sa.interest_rate_tenors
					.map(
						(t, i) =>
							`${tenorLabel(t)} ${pct(sa.interest_rate_risk_weights[i], 2)}`,
					)
					.join(" · ") + alsoAbroad,
			capital: sa.capital_interest_rate_delta,
			after: hedged?.capital_interest_rate_delta,
		},
		{
			name: "Interest-rate vega",
			detail: `All volatilities moved by the same percentage · 100 %${alsoAbroad}`,
			capital: sa.capital_interest_rate_vega,
			after: hedged?.capital_interest_rate_vega,
		},
		{
			name: "Counterparty credit spread delta",
			detail: `${sa.credit_spread_tenors.map(tenorLabel).join(" · ")} · ${pct(
				sa.credit_spread_risk_weight,
				1,
			)} (${sa.sector.replaceAll("_", " ")}, ${
				sa.investment_grade ? "investment grade" : "high yield"
			})`,
			capital: sa.capital_credit_spread_delta,
			after: hedged?.capital_credit_spread_delta,
		},
	];
	if (sa.currencies.length > 0)
		rows.push(
			{
				name: "FX delta",
				detail: sa.currencies
					.map((c) => `${c.currency}/USD ${pct(c.fx_delta_risk_weight, 0)}`)
					.join(" · "),
				capital: sa.capital_fx_delta,
				after: hedged?.capital_fx_delta,
			},
			{
				name: "FX vega",
				detail: sa.currencies
					.map((c) => `${c.currency}/USD ${pct(c.fx_vega_risk_weight, 0)}`)
					.join(" · "),
				capital: sa.capital_fx_vega,
				after: hedged?.capital_fx_vega,
			},
		);
	if (sa.equities.length > 0)
		rows.push(
			{
				name: "Equity delta",
				detail: sa.equities
					.map(
						(e) =>
							`${e.name} bucket ${e.bucket}${
								e.bucket_source === "unassigned" ? " (sector not known)" : ""
							}, ${pct(e.delta_risk_weight, 0)}`,
					)
					.join(" · "),
				capital: sa.capital_equity_delta,
				after: hedged?.capital_equity_delta,
			},
			{
				name: "Equity vega",
				detail: sa.equities
					.map((e) => `${e.name} ${pct(e.vega_risk_weight, 0)}`)
					.join(" · "),
				capital: sa.capital_equity_vega,
				after: hedged?.capital_equity_vega,
			},
		);
	return (
		<section className="flex flex-col gap-2">
			<h4 className="text-xs font-semibold tracking-wide text-ink-secondary uppercase">
				SA-CVA capital from these sensitivities
			</h4>
			<div className="overflow-x-auto rounded-sm border border-hairline">
				<table className="w-full text-sm">
					<thead className="bg-surface-raised text-left text-xs text-ink-secondary">
						<tr>
							<th className="px-3 py-2 font-medium">Risk class</th>
							<th className="px-3 py-2 font-medium">
								Risk factors and risk weights
							</th>
							<th className="px-3 py-2 text-right font-medium">Capital</th>
							{hedged && (
								<th className="px-3 py-2 text-right font-medium">
									Fully hedged
								</th>
							)}
						</tr>
					</thead>
					<tbody>
						{rows.map((r) => (
							<tr key={r.name} className="border-t border-hairline">
								<td className="px-3 py-2 text-ink">{r.name}</td>
								<td className="px-3 py-2 text-xs text-ink-secondary">
									{r.detail}
								</td>
								<td className="px-3 py-2 text-right tabular-nums">
									{amount(r.capital)}
								</td>
								{hedged && (
									<td className="px-3 py-2 text-right tabular-nums">
										{amount(r.after)}
									</td>
								)}
							</tr>
						))}
						<tr className="border-t border-hairline bg-surface-raised font-medium">
							<td className="px-3 py-2 text-ink" colSpan={2}>
								SA-CVA capital
							</td>
							<td className="px-3 py-2 text-right tabular-nums">
								{amount(sa.capital)}
							</td>
							{hedged && (
								<td className="px-3 py-2 text-right tabular-nums">
									{amount(hedged.capital)}
								</td>
							)}
						</tr>
					</tbody>
				</table>
			</div>
			<p className="text-xs text-ink-muted">
				Computed on the unilateral CVA, as the rule asks: the bank&apos;s own
				default is left out. The classes add up; within a class the weighted
				sensitivities are aggregated with supervisory correlations.
			</p>
			{hedged && (
				<p className="text-xs text-ink-muted">
					Fully hedged: every sensitivity offset, tenor by tenor, with
					protection bought on the counterparty itself. What is left is what the
					rule never lets a hedge remove (MAR50.53). A bank under the basic
					approach (BA-CVA) gets no credit for the hedges of rates, currency and
					shares: in a trading book that holds nothing else, they would add{" "}
					{amount(hedged.market_risk_if_ineligible)} of market-risk capital.
				</p>
			)}
		</section>
	);
}
