import type { DeskBook, DeskDay } from "@/shared/api";
import { Card, PanelHeader, cn } from "@/shared/ui";
import { CAUSES, REASONS, causeOf, money, sessionDay } from "./causes";

const HEAD = ["P&L", "Unexplained", ...CAUSES.map((c) => c.label), "Costs"];

const cells = (d: DeskDay) => [
	money(d.actual),
	money(d.unexplained),
	...CAUSES.map((c) => money(causeOf(d.terms, c))),
	money(-d.costs),
];

/** Every session, the last first; choosing one shows it above. */
export function SessionsTable({
	book,
	selected,
	onSelect,
}: {
	book: DeskBook;
	selected: string;
	onSelect: (day: string) => void;
}) {
	const rows = [
		...book.days.map((day) => ({ date: day.date, day, why: "" })),
		...book.holes.map((h) => ({
			date: h.date,
			day: null,
			why: REASONS[h.reason],
		})),
	].sort((a, b) => b.date.localeCompare(a.date));
	return (
		<Card className="min-w-0 p-0">
			<PanelHeader label="Session by session">
				{rows.length} sessions, dollars
			</PanelHeader>
			<div className="max-h-96 overflow-auto">
				<table className="w-full text-sm" aria-label="Session by session">
					<thead className="sticky top-0 z-10 bg-surface-raised text-xs text-ink-secondary">
						<tr>
							<th className="sticky left-0 bg-surface-raised px-3 py-2 text-left font-medium">
								Close of
							</th>
							{HEAD.map((h) => (
								<th
									key={h}
									className="px-3 py-2 text-right font-medium whitespace-nowrap"
								>
									{h}
								</th>
							))}
						</tr>
					</thead>
					<tbody className="font-mono">
						{rows.map(({ date, day, why }) => {
							const on = date === selected;
							return (
								<tr
									key={date}
									aria-current={on || undefined}
									className={cn(
										"border-t border-hairline",
										on && "bg-accent-soft",
									)}
								>
									<th
										className={cn(
											"sticky left-0 px-3 py-1 text-left font-normal whitespace-nowrap",
											on ? "bg-accent-soft" : "bg-surface",
										)}
									>
										<button
											type="button"
											onClick={() => onSelect(date)}
											className="py-1 text-accent hover:underline max-sm:min-h-control-lg"
										>
											{sessionDay(date)}
										</button>
										{day && day.notes_left_out > 0 && (
											<span className="ml-2 text-2xs text-warning">
												{day.notes - day.notes_left_out}/{day.notes} notes
											</span>
										)}
									</th>
									{day ? (
										cells(day).map((c, i) => (
											<td
												key={HEAD[i]}
												className="px-3 py-1 text-right whitespace-nowrap text-ink"
											>
												{c}
											</td>
										))
									) : (
										<td
											colSpan={HEAD.length}
											className="px-3 py-1 font-sans text-xs whitespace-nowrap text-ink-secondary"
										>
											No P&amp;L: {why}
										</td>
									)}
								</tr>
							);
						})}
					</tbody>
				</table>
			</div>
		</Card>
	);
}
