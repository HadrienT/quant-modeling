import type { DeskDay } from "@/shared/api";
import { Card, PanelHeader, cn } from "@/shared/ui";
import { CAUSES, causeOf, money, sessionDay } from "./causes";

/** The day's P&L by cause, each on one scale around zero, the unexplained last. */
export function CausesPanel({ day }: { day: DeskDay }) {
	const causes = CAUSES.map((c) => ({
		...c,
		amount: causeOf(day.terms, c),
		detail: c.terms.length > 1,
	}));
	const scale = Math.max(
		1,
		Math.abs(day.unexplained),
		...causes.map((c) => Math.abs(c.amount)),
	);
	return (
		<Card className="min-w-0 p-0">
			<PanelHeader label="Why, by cause">{sessionDay(day.date)}</PanelHeader>
			<table className="w-full text-sm" aria-label="P&L by cause">
				<tbody>
					{causes.map((c) => (
						<Line key={c.label} label={c.label} amount={c.amount} scale={scale}>
							{c.detail && (
								<details className="text-xs text-ink-secondary">
									<summary className="cursor-pointer py-1 text-ink-muted">
										detail
									</summary>
									<dl className="grid grid-cols-[minmax(0,1fr)_auto] gap-x-4 gap-y-1 pb-1">
										{c.terms.map(([t, name]) => (
											<div key={t} className="contents">
												<dt>{name}</dt>
												<dd className="text-right font-mono">
													{money(day.terms[t])}
												</dd>
											</div>
										))}
									</dl>
								</details>
							)}
						</Line>
					))}
					<Line
						label="Unexplained"
						amount={day.unexplained}
						scale={scale}
						strong
					/>
				</tbody>
				<tfoot className="border-t border-axis font-medium text-ink">
					<tr>
						<th className="px-4 py-2 text-left">P&amp;L of the day</th>
						<td />
						<td className="px-4 py-2 text-right font-mono whitespace-nowrap">
							{money(day.actual)}
						</td>
					</tr>
				</tfoot>
			</table>
		</Card>
	);
}

function Line({
	label,
	amount,
	scale,
	strong = false,
	children,
}: {
	label: string;
	amount: number;
	scale: number;
	strong?: boolean;
	children?: React.ReactNode;
}) {
	const half = (50 * Math.abs(amount)) / scale;
	return (
		<tr
			className={cn(
				"border-t border-hairline align-top first:border-t-0",
				strong && "bg-surface-raised font-medium text-ink",
			)}
		>
			<th className="w-1/2 px-4 py-2 text-left font-[inherit] text-ink">
				{label}
				{children}
			</th>
			<td className="w-1/4 py-2" aria-hidden="true">
				<div className="relative my-1 h-3">
					<div className="absolute inset-y-0 left-1/2 border-l border-axis" />
					<div
						className={cn(
							"absolute inset-y-0",
							strong ? "bg-series-2" : "bg-series-1",
						)}
						style={{
							width: `${half}%`,
							left: amount >= 0 ? "50%" : `${50 - half}%`,
						}}
					/>
				</div>
			</td>
			<td className="px-4 py-2 text-right font-mono whitespace-nowrap text-ink">
				{money(amount)}
			</td>
		</tr>
	);
}
