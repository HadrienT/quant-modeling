import type { components } from "@/shared/api/schema.gen";
import { formatDate, formatNumber } from "@/shared/format";
import { NumberCell, SectionLabel } from "@/shared/ui";

type Settlement = components["schemas"]["Settlement"];

/**
 * A library product whose every date is past (blueprint/wp/36, D3): what
 * its fixings paid, flow by flow at its date, not compounded. It is not a
 * price: no error, no greek, no method.
 */
export function SettlementPanel({
	settlement,
	diagnostics,
}: {
	settlement: Settlement;
	diagnostics?: string | null;
}) {
	const fixings = Object.entries(settlement.fixings).sort(([a], [b]) =>
		a.localeCompare(b),
	);
	return (
		<div className="flex flex-col gap-4">
			<div className="rounded-sm border border-hairline bg-surface">
				<div className="flex flex-wrap items-center justify-between gap-2 border-b border-hairline px-4 py-2">
					<SectionLabel>Settled · every date past</SectionLabel>
					<span className="font-mono text-2xs text-ink-muted">
						not a price · no method
					</span>
				</div>
				<div className="flex flex-col gap-3 px-4 py-4">
					<div className="flex flex-col gap-0.5">
						<span className="text-xs text-ink-secondary">
							Paid in all, per unit, not compounded
						</span>
						<NumberCell
							value={settlement.total}
							magnitude="price"
							className="text-xl"
						/>
					</div>
					<div className="overflow-x-auto">
						<table className="w-full text-sm">
							<thead>
								<tr className="border-b border-hairline text-left">
									<th className="py-1 font-mono text-2xs font-normal tracking-wide text-ink-muted uppercase">
										Paid on
									</th>
									<th className="py-1 text-right font-mono text-2xs font-normal tracking-wide text-ink-muted uppercase">
										Amount
									</th>
								</tr>
							</thead>
							<tbody>
								{settlement.flows.map((f) => (
									<tr key={f.date} className="border-b border-hairline">
										<td className="py-1 font-mono">{formatDate(f.date)}</td>
										<td className="py-1 text-right">
											<NumberCell value={f.amount} magnitude="price" />
										</td>
									</tr>
								))}
								{settlement.flows.length === 0 && (
									<tr>
										<td colSpan={2} className="py-2 text-ink-muted">
											Nothing was paid: every event's condition left it at zero.
										</td>
									</tr>
								)}
							</tbody>
						</table>
					</div>
					<details className="text-2xs text-ink-muted">
						<summary className="cursor-pointer select-none">
							Fixings, {fixings.length} stored closes
						</summary>
						<dl className="mt-1 grid grid-cols-[auto_minmax(0,1fr)] gap-x-4 font-mono">
							{fixings.map(([d, v]) => (
								<div key={d} className="contents">
									<dt>{formatDate(d)}</dt>
									<dd className="text-ink">
										{v.map((x) => formatNumber(x, "price")).join(", ")}
									</dd>
								</div>
							))}
						</dl>
						{diagnostics && (
							<p className="mt-1 font-mono break-words">{diagnostics}</p>
						)}
					</details>
				</div>
			</div>
		</div>
	);
}
