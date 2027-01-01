import type { BacktestOptions } from "@/shared/api";
import { formatDate } from "@/shared/format";
import { PanelHeader } from "@/shared/ui";
import { unusableDates } from "./form";

const REASONS: Record<string, string> = {
	no_forward: "No forward",
	no_quote: "No usable quote",
	parity: "Quote off parity",
	forward_off_parity: "Forward off parity",
	no_close: "No close of the underlying",
};

const ACTIONS: Record<string, string> = {
	marked_at_mid: "Marked at the mid, unchecked",
	marked_by_model: "Marked by the model",
	marked_on_index: "Marked by the model, on the underlying's close",
	mark_carried: "Last mark kept",
	opening_postponed: "Opening postponed",
	closing_postponed: "Renewal postponed",
};

/**
 * The days whose data could not be used, one row per day and action: why, and
 * what the run did instead. Always drawn: a run without any says so.
 */
export function UnusableDays({ data }: { data: BacktestOptions }) {
	const days = data.unusable_days;
	const count = unusableDates(data).length;
	const estimated = new Set(
		days.date.filter((_, i) =>
			["marked_by_model", "marked_on_index", "mark_carried"].includes(
				days.action[i]!,
			),
		),
	).size;
	// A sale refused for lack of a quote waits too: the journal holds it.
	const postponed = new Set([
		...days.date.filter((_, i) => days.action[i]!.endsWith("postponed")),
		...data.journal.date.filter(
			(_, i) => data.journal.event[i] === "rejected_no_quote",
		),
	]).size;
	const dispersed = new Set(data.dispersed_forwards.date).size;
	return (
		<div className="rounded-md border border-hairline bg-surface">
			<PanelHeader label="Days without usable data">
				<span className={count ? "text-warning" : undefined}>
					{count} of {data.dates.length}
				</span>
			</PanelHeader>
			<p className="px-4 py-3 text-sm text-ink-secondary">
				{count === 0
					? "None listed by the engine."
					: `The equity is an estimate on ${estimated} of these days, and a trade waited for the next close on ${postponed}. Such days are more frequent in a crisis: read the drawdown and the volatility of this run with them in mind.`}
				{dispersed > 0 &&
					` On ${dispersed} ${dispersed === 1 ? "day" : "days"} the forward comes from quotes that disagree by more than their spread. Put-call parity is checked on the strike held or traded when both its call and its put are quoted.`}
			</p>
			{count > 0 && (
				<div className="max-h-96 overflow-auto">
					<table
						aria-label="Days without usable data"
						className="w-full text-sm"
					>
						<thead className="sticky top-0 bg-surface-raised text-xs text-ink-muted">
							<tr>
								{["Date", "Reason", "What the run did", "Detail"].map(
									(h, k) => (
										<th
											key={h}
											className={`px-3 py-1.5 text-left font-normal whitespace-nowrap ${k === 0 ? "sticky left-0 bg-surface-raised" : ""}`}
										>
											{h}
										</th>
									),
								)}
							</tr>
						</thead>
						<tbody>
							{days.date.map((d, i) => (
								<tr
									key={`${d}-${days.action[i]}`}
									className="border-t border-hairline align-top"
								>
									<td className="sticky left-0 bg-surface px-3 py-1 font-mono whitespace-nowrap text-ink">
										{formatDate(d)}
									</td>
									<td className="px-3 py-1 whitespace-nowrap text-ink-secondary">
										{REASONS[days.reason[i]!] ?? days.reason[i]}
									</td>
									<td className="px-3 py-1 whitespace-nowrap text-ink">
										{ACTIONS[days.action[i]!] ?? days.action[i]}
									</td>
									<td className="min-w-96 px-3 py-1 text-xs text-ink-muted">
										{days.detail[i]}
									</td>
								</tr>
							))}
						</tbody>
					</table>
				</div>
			)}
		</div>
	);
}
