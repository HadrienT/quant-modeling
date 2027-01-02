import type { DeskDay } from "@/shared/api";
import { Metric, MetricRow } from "@/shared/ui";
import { gapShare, money, sessionDay } from "./causes";

/** The day in four figures, the unexplained among them, and what they leave out. */
export function DayHeadline({ day }: { day: DeskDay }) {
	const out = [
		day.notes_left_out > 0 &&
			`${day.notes_left_out} of ${day.notes} notes, which the model cannot mark that day`,
		day.hedge_lines_left_out > 0 &&
			`${day.hedge_lines_left_out} hedge ${day.hedge_lines_left_out === 1 ? "line" : "lines"} without a quote at both closes`,
	].filter(Boolean);
	return (
		<div className="flex flex-col gap-2">
			<MetricRow className="grid-cols-2 lg:grid-cols-4 xl:grid-cols-4">
				<Metric
					label="P&L of the day"
					value={<span className="text-accent">{money(day.actual)}</span>}
					footnote={
						day.one_session
							? `since the close of ${sessionDay(day.since)}`
							: `since ${sessionDay(day.since)}: closes are missing in between`
					}
				/>
				<Metric
					label="Explained"
					value={money(day.explained)}
					footnote="by the causes below"
				/>
				<Metric
					label="Unexplained"
					value={money(day.unexplained)}
					footnote={gapShare(day.actual, day.unexplained)}
				/>
				<Metric
					label="Hedging costs"
					value={money(-day.costs)}
					footnote="not in the P&L"
				/>
			</MetricRow>
			{out.length > 0 && (
				<p className="text-xs text-warning">
					Left out of these figures: {out.join("; ")}.
				</p>
			)}
		</div>
	);
}
