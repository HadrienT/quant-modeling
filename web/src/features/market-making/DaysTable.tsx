import type { MakerDay } from "@/shared/api";
import { formatNumber } from "@/shared/format";
import { Badge, Card, PanelHeader, cn } from "@/shared/ui";
import { wholeDollars, utcDay } from "./format";

const HEAD = ["Net", "Before fees", "Spread", "Inventory", "Fees", "Fills"];

/** The result of each day; choosing one shows it minute by minute. */
export function DaysTable({
	days,
	selected,
	onSelect,
}: {
	days: MakerDay[];
	selected: string;
	onSelect: (day: string) => void;
}) {
	const sum = (f: (d: MakerDay) => number) =>
		days.reduce((total, d) => total + f(d), 0);
	const holes = days.filter((d) => d.holes > 0);
	const cells = (f: (g: (d: MakerDay) => number) => number) => [
		wholeDollars(f((d) => d.net)),
		wholeDollars(f((d) => d.gross)),
		wholeDollars(f((d) => d.spread)),
		wholeDollars(f((d) => d.inventory)),
		wholeDollars(-f((d) => d.fees)),
		formatNumber(
			f((d) => d.fills),
			"integer",
		),
	];
	return (
		<Card className="p-0">
			<PanelHeader label="Day by day">
				{days.length} {days.length === 1 ? "day" : "days"}
			</PanelHeader>
			<div className="max-h-96 overflow-auto">
				<table className="w-full text-sm" aria-label="Day by day">
					<thead className="sticky top-0 bg-surface-raised text-xs text-ink-secondary">
						<tr>
							<th className="px-3 py-2 text-left font-medium">Day, UTC</th>
							{HEAD.map((h) => (
								<th key={h} className="px-3 py-2 text-right font-medium">
									{h}
								</th>
							))}
						</tr>
					</thead>
					<tbody className="font-mono">
						{days.map((d) => (
							<tr
								key={d.date}
								aria-current={d.date === selected || undefined}
								className={cn(
									"border-t border-hairline",
									d.date === selected && "bg-accent-soft",
								)}
							>
								<th className="px-3 py-1 text-left font-normal whitespace-nowrap">
									<button
										type="button"
										onClick={() => onSelect(d.date)}
										className="py-1 text-accent hover:underline max-sm:min-h-control-lg"
									>
										{utcDay(d.date)}
									</button>
									{!d.complete && (
										<Badge className="ml-2 font-sans">partial</Badge>
									)}
								</th>
								{cells((g) => g(d)).map((c, i) => (
									<td
										key={HEAD[i]}
										className="px-3 py-1 text-right whitespace-nowrap text-ink"
									>
										{c}
									</td>
								))}
							</tr>
						))}
					</tbody>
					<tfoot className="sticky bottom-0 bg-surface-raised font-mono">
						<tr className="border-t border-axis font-medium text-ink">
							<th className="px-3 py-2 text-left font-sans">Total</th>
							{cells(sum).map((c, i) => (
								<td
									key={HEAD[i]}
									className="px-3 py-2 text-right whitespace-nowrap"
								>
									{c}
								</td>
							))}
						</tr>
					</tfoot>
				</table>
			</div>
			{holes.length > 0 && (
				<p className="border-t border-hairline px-4 py-2 text-xs text-ink-secondary">
					The recording was interrupted on{" "}
					{holes
						.map(
							(d) =>
								`${utcDay(d.date)} (${formatNumber(d.unknown_seconds, "integer")} s)`,
						)
						.join(", ")}
					: its orders stay as they were meanwhile, and what they would have met
					is unknown.
				</p>
			)}
		</Card>
	);
}
