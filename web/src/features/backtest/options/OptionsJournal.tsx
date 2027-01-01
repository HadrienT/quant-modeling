import type { BacktestOptions } from "@/shared/api";
import { formatDate, formatNumber, formatSigned } from "@/shared/format";
import { PanelHeader } from "@/shared/ui";

const EVENTS: Record<string, string> = {
	opened: "Opened",
	closed: "Closed",
	settled: "Settled",
	assigned: "Exercised at expiry",
	assigned_early: "Exercised before a dividend",
	underlying_traded: "Shares traded",
	rejected_no_quote: "No quote",
};

/** A stock's strikes are not whole numbers, unlike the index's. */
const strike = (k: number) =>
	formatNumber(k, Number.isInteger(k) ? "integer" : "plain");

/** The engine's journal, one row per fill, settlement or refusal. */
export function OptionsJournal({
	journal,
}: {
	journal: BacktestOptions["journal"];
}) {
	const rows = journal.date.map((_, i) => i);
	return (
		<div className="rounded-md border border-hairline bg-surface">
			<PanelHeader label="Journal">
				{rows.length} {rows.length === 1 ? "line" : "lines"}
			</PanelHeader>
			<div className="max-h-96 overflow-auto">
				<table className="w-full text-sm">
					<thead className="sticky top-0 bg-surface-raised text-xs text-ink-muted">
						<tr>
							{[
								"Date",
								"Event",
								"Contract",
								"Quantity",
								"Price",
								"Mid",
								"Cost",
							].map((h, k) => (
								<th
									key={h}
									className={`px-3 py-1.5 font-normal whitespace-nowrap ${k > 2 ? "text-right" : "text-left"} ${k === 0 ? "sticky left-0 bg-surface-raised" : ""}`}
								>
									{h}
								</th>
							))}
						</tr>
					</thead>
					<tbody className="font-mono">
						{rows.map((i) => (
							<tr key={i} className="border-t border-hairline">
								<td className="sticky left-0 bg-surface px-3 py-1 whitespace-nowrap text-ink">
									{formatDate(journal.date[i]!)}
								</td>
								<td className="px-3 py-1 font-sans whitespace-nowrap text-ink-secondary">
									{EVENTS[journal.event[i]!] ?? journal.event[i]}
								</td>
								<td className="px-3 py-1 whitespace-nowrap text-ink">
									{journal.expiry[i] && journal.strike[i] != null
										? `${journal.type[i]} ${strike(journal.strike[i]!)} · ${formatDate(journal.expiry[i]!)}`
										: "shares"}
								</td>
								<td className="px-3 py-1 text-right text-ink">
									{formatSigned(journal.quantity[i]!, "integer")}
								</td>
								<td className="px-3 py-1 text-right text-ink">
									{formatNumber(journal.price[i], "price")}
								</td>
								<td className="px-3 py-1 text-right text-ink-muted">
									{formatNumber(journal.mid[i], "price")}
								</td>
								<td className="px-3 py-1 text-right text-ink-muted">
									{formatNumber(journal.cost[i]!, "price")}
								</td>
							</tr>
						))}
					</tbody>
				</table>
			</div>
		</div>
	);
}
