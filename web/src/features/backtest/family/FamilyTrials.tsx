import { Fragment } from "react";
import { type ResearchFamily, useFamilyTrials } from "@/shared/api";
import { formatDateTime } from "@/shared/format";
import { Skeleton } from "@/shared/ui";
import { ErrorState } from "@/shared/ui/states";

const KINDS: Record<string, string> = {
	strategy: "Strategy",
	report: "Report",
	validation: "Grid",
	script: "Script",
	options: "Options",
};

/**
 * A family's rows of the trial ledger, as recorded: one per run, failed
 * runs included, never edited. The strategy is named by the engine's
 * fingerprint of its script, shortened here (the full value in a title and
 * in the account export); a script does not name the tickers it ran on, so
 * they have their own column (issue 765).
 */
export function FamilyTrials({ family }: { family: ResearchFamily }) {
	const trials = useFamilyTrials(family.id);
	if (trials.error)
		return <ErrorState error={trials.error} onRetry={() => trials.refetch()} />;
	if (!trials.data) return <Skeleton className="h-24 w-full" />;
	const rows = [...trials.data].reverse(); // the latest first

	return (
		<div className="flex min-w-0 flex-col gap-1.5">
			<span className="font-mono text-2xs text-ink-muted">
				{family.name} · {family.trials} trials · {family.failed} failed · latest
				first
			</span>
			{rows.length === 0 ? (
				<p className="text-xs text-ink-secondary">
					No trial yet: the next run from this page is the first.
				</p>
			) : (
				<div className="max-h-80 overflow-auto rounded-sm border border-hairline">
					<table className="w-full text-left text-xs">
						<thead className="sticky top-0 bg-surface-raised">
							<tr className="border-b border-hairline text-ink-muted">
								<th className="sticky left-0 bg-surface-raised px-2 py-1.5 font-medium">
									Row
								</th>
								<th className="px-2 py-1.5 font-medium">Run</th>
								<th className="px-2 py-1.5 font-medium">Status</th>
								<th className="px-2 py-1.5 font-medium">Strategy</th>
								<th className="px-2 py-1.5 font-medium">Assets</th>
								<th className="px-2 py-1.5 font-medium">Window</th>
								<th className="px-2 py-1.5 font-medium">Recorded</th>
							</tr>
						</thead>
						<tbody className="font-mono tabular-nums">
							{rows.map((t) => (
								<Fragment key={t.id}>
									<tr className="border-b border-hairline/60">
										<td className="sticky left-0 bg-surface px-2 py-1 text-ink-secondary">
											{t.id}
										</td>
										<td className="px-2 py-1 text-ink">
											{KINDS[t.kind] ?? t.kind}
										</td>
										<td
											className={`px-2 py-1 ${t.status === "failed" ? "text-critical" : "text-ink"}`}
										>
											{t.status}
										</td>
										<td
											className="px-2 py-1 text-ink"
											title={t.strategy_fingerprint}
										>
											{t.strategy_fingerprint.slice(0, 12)}
										</td>
										<td
											className="min-w-48 px-2 py-1 text-ink"
											title={`Strategy and assets: ${t.trial_fingerprint}`}
										>
											{t.tickers.length > 0
												? t.tickers.join(" ")
												: "S&P 500 members"}
										</td>
										<td className="px-2 py-1 whitespace-nowrap text-ink">
											{t.window_start} → {t.window_end}
										</td>
										<td className="px-2 py-1 whitespace-nowrap text-ink-secondary">
											{formatDateTime(t.created_at)}
										</td>
									</tr>
									{t.error && (
										<tr className="border-b border-hairline/60">
											<td
												colSpan={7}
												className="px-2 py-1 font-sans text-2xs break-words text-ink-secondary"
											>
												Row {t.id} failed: {t.error}
											</td>
										</tr>
									)}
								</Fragment>
							))}
						</tbody>
					</table>
				</div>
			)}
			{rows.some((t) => t.status === "failed") && (
				<p className="text-2xs text-ink-muted">
					A failed run stays in the ledger and is shown with the report's
					counts, but is not in N: no Sharpe ratio was observed, so none could
					be selected.
				</p>
			)}
		</div>
	);
}
