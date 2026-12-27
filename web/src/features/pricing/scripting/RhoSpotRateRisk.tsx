import type { Schemas } from "@/shared/api";
import { formatDuration, formatNumber, formatSigned } from "@/shared/format";

type Risk = Schemas["RhoSpotRateRisk"];

/**
 * The price at other equity-rates correlations (model='heston_hull_white'):
 * no traded instrument implies rho_{S,r}, so the price is shown at -/+ 0.2
 * and at the historical estimate's 95 % bounds, each change with its
 * standard error on common random numbers (Bouzoubaa and Osseiran 2010,
 * §20.1.1: "risk-related margins will need to be taken").
 */
export function RhoSpotRateRisk({ risk }: { risk: Risk }) {
	return (
		<div className="flex min-w-0 flex-col gap-1">
			<div className="overflow-x-auto">
				<table className="w-full font-mono text-xs">
					<thead>
						<tr className="text-left text-ink-muted">
							<th className="py-1 pr-3 font-normal">ρ spot / rate</th>
							<th className="hidden py-1 pr-3 text-right font-normal sm:table-cell">
								Price
							</th>
							<th className="py-1 text-right font-normal">Change ± 1σ</th>
						</tr>
					</thead>
					<tbody>
						{risk.scenarios.map((s) => (
							<tr key={s.label} className="border-t border-hairline">
								<td className="py-1 pr-3 align-top">
									{formatNumber(s.rho, "plain")}{" "}
									<span className="block text-ink-muted sm:inline">
										({s.label}
										{s.clamped ? ", clamped" : ""})
									</span>
								</td>
								{s.error ? (
									<td colSpan={2} className="py-1 font-sans text-ink-secondary">
										{s.error}
									</td>
								) : (
									<>
										<td className="hidden py-1 pr-3 text-right align-top sm:table-cell">
											{formatNumber(s.npv, "price")}
										</td>
										<td className="py-1 text-right align-top whitespace-nowrap">
											{formatSigned(s.change, "price")}{" "}
											<span className="block text-ink-muted sm:inline">
												± {formatNumber(s.change_std_error, "price")}
											</span>
										</td>
									</>
								)}
							</tr>
						))}
					</tbody>
				</table>
			</div>
			<span className="text-ink-secondary">
				From ρ = {formatNumber(risk.base_rho, "plain")}: {risk.method}. Two
				independent runs would differ by ±{" "}
				{formatNumber(risk.independent_std_error, "price")}. Computed in{" "}
				{formatDuration(risk.seconds * 1000)}.
			</span>
		</div>
	);
}
