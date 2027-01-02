import type { ReactNode } from "react";
import { Card, PanelHeader, cn } from "@/shared/ui";

type Row = { key: string; cells: ReactNode[]; selected?: boolean };

/**
 * A panel holding one table: the first `text` columns are words, the others
 * figures, right-aligned in mono. On a phone it scrolls inside its panel with
 * the first column in view.
 */
export function DataTable({
	label,
	summary,
	head,
	rows,
	total,
	text = 1,
	intro,
	note,
}: {
	label: string;
	/** What the table shows, in plain words, above it. */
	intro?: ReactNode;
	summary?: ReactNode;
	head: string[];
	rows: Row[];
	total?: ReactNode[];
	text?: number;
	note?: ReactNode;
}) {
	const align = (i: number) => (i < text ? "text-left" : "text-right");
	const first = (i: number) => i === 0 && "sticky left-0";
	const row = (cells: ReactNode[], fill: string) =>
		cells.map((cell, i) => (
			<td
				key={head[i]}
				className={cn(
					"px-4 py-2 align-top",
					align(i),
					i >= text && "font-mono whitespace-nowrap",
					first(i),
					i === 0 && fill,
				)}
			>
				{cell}
			</td>
		));
	return (
		<Card className="flex min-w-0 flex-col p-0">
			<PanelHeader label={label}>{summary}</PanelHeader>
			{intro && (
				<p className="px-4 pt-3 pb-1 text-sm leading-relaxed text-ink-secondary">
					{intro}
				</p>
			)}
			<div className="overflow-x-auto">
				<table aria-label={label} className="w-full text-sm text-ink">
					<thead className="text-xs text-ink-secondary">
						<tr>
							{head.map((h, i) => (
								<th
									key={h}
									scope="col"
									className={cn(
										"px-4 py-2 font-medium",
										align(i),
										first(i),
										i === 0 && "bg-surface",
									)}
								>
									{h}
								</th>
							))}
						</tr>
					</thead>
					<tbody>
						{rows.map((r) => (
							<tr
								key={r.key}
								aria-current={r.selected || undefined}
								className={cn(
									"border-t border-hairline",
									r.selected && "bg-accent-soft",
								)}
							>
								{row(r.cells, r.selected ? "bg-accent-soft" : "bg-surface")}
							</tr>
						))}
						{total && (
							<tr className="border-t border-axis font-semibold">
								{row(total, "bg-surface")}
							</tr>
						)}
					</tbody>
				</table>
			</div>
			{note && (
				<p className="border-t border-hairline px-4 py-2 text-xs leading-relaxed text-ink-muted">
					{note}
				</p>
			)}
		</Card>
	);
}
