import type { BacktestStrategy } from "@/shared/api";

type FamilyRun = NonNullable<BacktestStrategy["family"]>;

/**
 * Whether what the page shows is a trial of the research family (issue 764).
 * A page load, a link or a family switch shows a run and records nothing;
 * only an explicit run is a trial, and the page says which of the two this is.
 */
export function TrialStatus({ run }: { run: FamilyRun | null | undefined }) {
	if (!run) return null;
	const [row] = run.trial_ids;
	if (row == null)
		return (
			<p className="rounded-sm border border-hairline bg-surface-raised p-2 text-xs text-ink-secondary">
				Not recorded: this run is shown, but is not a trial of{" "}
				<span className="text-ink">{run.family_name}</span>. Press Run backtest
				to record it.
			</p>
		);
	return (
		<p className="text-xs text-ink-secondary">
			Recorded as trial <span className="font-mono text-ink">#{row}</span> of{" "}
			<span className="text-ink">{run.family_name}</span>.
		</p>
	);
}
