import type { BacktestStrategyReport } from "@/shared/api";

/**
 * What the report counted of its research family (issue 623): every run
 * recorded, and why some of them are not columns of the table the
 * corrections for the search are computed on. Counts read from the API's
 * response, none computed here.
 */
export function FamilyCounts({ report }: { report: BacktestStrategyReport }) {
	const f = report.family;
	if (!f) return null;
	const rows: [string, number, string][] = [
		["Recorded", f.recorded, "every run of the family, failed ones included"],
		[
			"Failed",
			f.failed,
			"shown, not in N: no Sharpe ratio was observed, so none could be selected",
		],
		[
			"Not aligned",
			f.not_aligned,
			"a window that does not cover this run's periods",
		],
		[
			"Other windows",
			f.other_trials,
			"distinct trials run on another window: in N, not in V",
		],
		["Duplicates", f.duplicates, "equal to the bit to another column"],
		["Columns", f.columns, "distinct trials the corrections use"],
	];
	return (
		<div className="flex min-w-0 flex-col gap-1.5">
			<span className="font-mono text-2xs tracking-wide text-ink-muted uppercase">
				Research family <span className="normal-case">· {f.family_name}</span>
			</span>
			<dl className="grid grid-cols-[minmax(0,7rem)_3.5rem_minmax(0,1fr)] gap-x-3 gap-y-1 text-xs">
				{rows.map(([label, n, why]) => (
					<div key={label} className="contents">
						<dt className="text-ink-muted">{label}</dt>
						<dd className="text-right font-mono text-ink tabular-nums">{n}</dd>
						<dd className="text-ink-secondary">{why}</dd>
					</div>
				))}
			</dl>
			<p className="text-2xs text-ink-muted">
				{f.note} Ledger read up to row{" "}
				<span className="font-mono">{f.up_to}</span>; this run is column{" "}
				<span className="font-mono">{f.chosen_trial + 1}</span> of{" "}
				<span className="font-mono">{f.columns}</span>.
			</p>
		</div>
	);
}
