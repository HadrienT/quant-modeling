import type { ReactNode } from "react";
import type { DeskReport } from "@/shared/api";
import { formatFixed, formatNumber } from "@/shared/format";
import { Card, PanelHeader } from "@/shared/ui";
import { money, sessionDay } from "./causes";

/** The notes alive, and the cash left by those that ended. */
export function NotesPanels({ data }: { data: DeskReport }) {
	const each = `$${formatNumber(data.note_notional, "integer")} each`;
	return (
		<div className="grid grid-cols-1 items-start gap-4 lg:grid-cols-2">
			<Panel
				label="Notes alive"
				summary={`${data.notes.length} notes, ${each}`}
				empty="No note is alive."
				head={[
					"Sold",
					"Index, % of issue",
					"Coupon, % per half-year",
					"Next date",
					"Dates left",
				]}
				rows={data.notes.map((n) => [
					sessionDay(n.issued),
					formatFixed(n.level, 1),
					formatFixed(n.coupon, 2),
					sessionDay(n.next_observation),
					String(n.observations_left),
				])}
				foot={`Recalled at a date where the index is at 100 % of its level at issue or above; repaid in full at the end at ${formatFixed(data.protection, 0)} % or above. Months without a note since the start, for want of a coupon: ${data.not_sold}.`}
			/>
			<Panel
				label="Notes that ended"
				summary={`${data.ended.length} over the sessions shown`}
				empty="No note ended over the sessions shown."
				head={[
					"Ended",
					"Sold",
					"Paid, % of notional",
					"Cash left, forward and option",
					"Cash left, forward alone",
				]}
				rows={[...data.ended]
					.reverse()
					.map((n) => [
						sessionDay(n.ended),
						sessionDay(n.issued),
						`${formatFixed(n.paid, 2)}${n.recalled ? ", recalled" : ""}`,
						money(n.final_cash.vega ?? 0),
						money(n.final_cash.spot ?? 0),
					])}
				foot="What the desk is left with once the note is paid and its hedge sold, costs included. No model price is left in it."
			/>
		</div>
	);
}

function Panel({
	label,
	summary,
	empty,
	head,
	rows,
	foot,
}: {
	label: string;
	summary: ReactNode;
	empty: string;
	head: string[];
	rows: string[][];
	foot: string;
}) {
	return (
		<Card className="min-w-0 p-0">
			<PanelHeader label={label}>{summary}</PanelHeader>
			{rows.length === 0 ? (
				<p className="p-4 text-sm text-ink-secondary">{empty}</p>
			) : (
				<div className="max-h-96 overflow-auto">
					<table className="w-full text-sm" aria-label={label}>
						<thead className="sticky top-0 bg-surface-raised text-xs text-ink-secondary">
							<tr>
								{head.map((h, i) => (
									<th
										key={h}
										className={`px-3 py-2 align-bottom font-medium ${i ? "text-right" : "text-left"}`}
									>
										{h}
									</th>
								))}
							</tr>
						</thead>
						<tbody className="font-mono text-ink">
							{rows.map((r) => (
								<tr key={r.join()} className="border-t border-hairline">
									{r.map((c, i) => (
										<td
											key={head[i]}
											className={`px-3 py-1.5 whitespace-nowrap ${i ? "text-right" : ""}`}
										>
											{c}
										</td>
									))}
								</tr>
							))}
						</tbody>
					</table>
				</div>
			)}
			<p className="border-t border-hairline px-4 py-2 text-xs text-ink-secondary">
				{foot}
			</p>
		</Card>
	);
}
