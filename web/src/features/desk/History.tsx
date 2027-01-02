import { useMemo } from "react";
import type { DeskBook } from "@/shared/api";
import { DailyGapChart, GrowthChart } from "@/shared/viz";

/** Each session's P&L with its unexplained part, and both added up. */
export function History({ book }: { book: DeskBook }) {
	const h = useMemo(() => {
		const at = new Map(book.days.map((d) => [d.date, d]));
		const lost = new Map(book.holes.map((x) => [x.date, x.costs]));
		const dates = [...at.keys(), ...book.holes.map((x) => x.date)].sort();
		const sums = { actual: 0, unexplained: 0, costs: 0 };
		const added = dates.map((d) => {
			const day = at.get(d);
			// The hedge is traded on those sessions too.
			if (!day) sums.costs += lost.get(d) ?? 0;
			if (!day) return null;
			sums.actual += day.actual;
			sums.unexplained += day.unexplained;
			sums.costs += day.costs;
			return { ...sums };
		});
		return {
			dates,
			total: dates.map((d) => at.get(d)?.actual ?? null),
			gap: dates.map((d) => at.get(d)?.unexplained ?? null),
			added,
		};
	}, [book]);
	return (
		<div className="grid grid-cols-1 gap-4 lg:grid-cols-2">
			<DailyGapChart
				title="Each session"
				subtitle="dollars"
				dates={h.dates}
				total={h.total}
				gap={h.gap}
				labels={{ total: "P&L", gap: "Unexplained", missing: "No P&L" }}
				yLabel="dollars"
			/>
			<GrowthChart
				title="Added up"
				subtitle="dollars; on a session without a P&L only the costs count"
				dates={h.dates}
				series={[
					{ label: "P&L", values: h.added.map((a) => a?.actual ?? null) },
					{
						label: "Unexplained",
						values: h.added.map((a) => a?.unexplained ?? null),
					},
					{
						label: "Hedging costs",
						values: h.added.map((a) => (a ? -a.costs : null)),
					},
				]}
				yLabel="dollars"
				height={260}
			/>
		</div>
	);
}
