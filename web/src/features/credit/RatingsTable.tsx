import { Link } from "@tanstack/react-router";
import type { CreditSpreadsResponse } from "@/shared/api";
import { useNavPages } from "@/shared/session";
import { Badge, cn } from "@/shared/ui";
import { bp, pct } from "./format";

/**
 * Spreads by rating, each turned into a flat hazard rate (5-year CDS
 * bootstrap) and the default probabilities it implies — plus the aggregate
 * indices and Moody's yields for reference.
 */
/** The ratings the xVA page takes as a counterparty, by spread label. */
const XVA_RATING = {
	AAA: "AAA",
	AA: "AA",
	A: "A",
	BBB: "BBB",
	BB: "BB",
	B: "B",
	"CCC and lower": "CCC",
} as const;

/** On a phone the table keeps rating, spread, one horizon and the link
 * (issue 509); the hazard and the other horizons come back from `sm`. */
const PHONE_HORIZON = 5;

export function RatingsTable({ data }: { data: CreditSpreadsResponse }) {
	const toXva = useNavPages().isShown("/xva");
	const horizons = data.ratings[0]?.pd_horizons ?? [];
	return (
		<section className="flex flex-col gap-3">
			<div className="flex flex-wrap items-baseline justify-between gap-2">
				<h2 className="text-base font-semibold text-ink">By rating</h2>
				<span className="text-xs text-ink-muted">
					as of {data.ratings_as_of ?? "—"} · flat hazard, recovery{" "}
					{pct(data.recovery, 0)}
				</span>
			</div>
			<div className="overflow-x-auto rounded-sm border border-hairline">
				<table className="w-full text-sm">
					<thead className="bg-surface-raised text-left font-mono text-2xs tracking-wide text-ink-muted uppercase">
						<tr>
							<th className="px-3 py-2 font-normal">Rating</th>
							<th className="px-3 py-2 text-right font-normal">OAS</th>
							<th className="hidden px-3 py-2 text-right font-normal normal-case sm:table-cell">
								HAZARD λ
							</th>
							{horizons.map((h) => (
								<th
									key={h}
									className={cn(
										"px-3 py-2 text-right font-normal whitespace-nowrap",
										h !== PHONE_HORIZON && "hidden sm:table-cell",
									)}
								>
									PD {h}Y
								</th>
							))}
							{toXva && (
								<th className="px-3 py-2 text-right font-normal normal-case">
									xVA
								</th>
							)}
						</tr>
					</thead>
					<tbody>
						{data.ratings.map((r) => (
							<tr key={r.series_id} className="border-t border-hairline">
								<td className="px-3 py-2 text-ink">
									<span className="flex items-center gap-2">
										{r.label}
										<Badge tone={r.group === "IG" ? "accent" : "warning"}>
											{r.group}
										</Badge>
									</span>
								</td>
								<td className="px-3 py-2 text-right font-mono whitespace-nowrap tabular-nums">
									{bp(r.spread, 0)}
								</td>
								<td className="hidden px-3 py-2 text-right font-mono whitespace-nowrap tabular-nums sm:table-cell">
									{pct(r.hazard)}
								</td>
								{r.default_probabilities.map((p, i) => (
									<td
										key={i}
										className={cn(
											"px-3 py-2 text-right font-mono whitespace-nowrap tabular-nums",
											horizons[i] !== PHONE_HORIZON && "hidden sm:table-cell",
										)}
									>
										{pct(p)}
									</td>
								))}
								{toXva && (
									<td className="px-3 py-2 text-right whitespace-nowrap">
										{r.label in XVA_RATING && (
											<Link
												to="/xva"
												search={{
													cpty: XVA_RATING[r.label as keyof typeof XVA_RATING],
												}}
												className="text-accent hover:underline"
												aria-label={`Use ${r.label} as the xVA counterparty`}
											>
												<span className="sm:hidden">Use</span>
												<span className="hidden sm:inline">
													As counterparty
												</span>
											</Link>
										)}
									</td>
								)}
							</tr>
						))}
					</tbody>
				</table>
			</div>
			<dl className="grid gap-x-6 gap-y-1 text-xs sm:grid-cols-2">
				{[
					...data.aggregates.map((s) => ({ ...s, text: bp(s.value, 0) })),
					...data.reference_yields.map((s) => ({ ...s, text: pct(s.value) })),
				].map((s) => (
					<div key={s.series_id} className="flex justify-between gap-2">
						<dt className="text-ink-secondary">{s.label}</dt>
						<dd className="text-ink tabular-nums">
							{s.text}{" "}
							<span className="text-ink-muted">({s.as_of ?? "—"})</span>
						</dd>
					</div>
				))}
			</dl>
		</section>
	);
}
