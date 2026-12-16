import type { BacktestReportTable } from "@/shared/api";
import { humanize, unitValue } from "./model";

/** The columns of each unit, in the table's order. */
function byUnit(table: BacktestReportTable): Map<string, string[]> {
	const out = new Map<string, string[]>();
	for (const c of Object.keys(table.values)) {
		const unit = table.units[c] ?? "no unit";
		out.set(unit, [...(out.get(unit) ?? []), c]);
	}
	return out;
}

/**
 * A table of the report, by column as the engine gives it, each cell in its
 * column's unit. An empty cell (NaN or NaT) stays empty: a month before the
 * run started has no return, not a zero one.
 */
export function DataTable({
	name,
	table,
}: {
	name: string;
	table: BacktestReportTable;
}) {
	const columns = Object.keys(table.values);
	const rows = Math.max(0, ...columns.map((c) => table.values[c]!.length));
	return (
		<div className="flex min-w-0 flex-col gap-1.5">
			<div className="flex flex-col">
				<span className="text-sm font-semibold text-ink">{humanize(name)}</span>
				<span className="font-mono text-2xs text-ink-muted">
					{table.convention}
				</span>
			</div>
			<div className="overflow-x-auto">
				<table className="w-full text-right text-xs">
					<thead>
						<tr className="border-b border-hairline text-ink-muted">
							{columns.map((c, i) => (
								<th
									key={c}
									className={`px-2 py-1.5 font-medium whitespace-nowrap ${i === 0 ? "sticky left-0 bg-surface text-left" : ""}`}
									title={table.units[c]}
								>
									{humanize(c)}
								</th>
							))}
						</tr>
					</thead>
					<tbody className="font-mono tabular-nums">
						{Array.from({ length: rows }, (_, r) => (
							<tr key={r} className="border-b border-hairline/60">
								{columns.map((c, i) => (
									<td
										key={c}
										className={`px-2 py-1 whitespace-nowrap ${i === 0 ? "sticky left-0 bg-surface text-left text-ink-secondary" : "text-ink"}`}
									>
										{unitValue(table.units[c] ?? "", table.values[c]![r])}
									</td>
								))}
							</tr>
						))}
					</tbody>
				</table>
			</div>
			<p className="text-2xs text-ink-muted">
				{[...byUnit(table)]
					.map(([unit, cols]) => `In ${unit}: ${cols.map(humanize).join(", ")}`)
					.join(". ")}
				.
			</p>
		</div>
	);
}
