import { useCancelBacktestTask } from "@/shared/api";
import { Button } from "@/shared/ui";
import { ErrorState } from "@/shared/ui/states";
import { TrialStatus } from "../family/TrialStatus";
import { OptionsResults } from "./OptionsResults";
import type { OptionsRun } from "./useOptionsRun";

/** Where an option run stands: its refusal, its progress with Cancel, then its
 * result. Shared by the Options and Script sections, which start the same run. */
export function OptionsOutcome({ run }: { run: OptionsRun }) {
	const cancel = useCancelBacktestTask();
	const { start, started, task, busy } = run;
	const status = task.data?.status;
	return (
		<>
			{start.error && <ErrorState error={start.error} />}
			{task.error && <ErrorState error={task.error} />}
			{task.data && busy && (
				<div className="flex flex-col gap-2 rounded-md border border-hairline bg-surface p-3">
					<div className="flex items-center justify-between gap-3 text-sm">
						<span className="text-ink-secondary">
							{status === "queued"
								? `Queued: ${task.data.ahead} backtest(s) ahead`
								: task.data.step || "Running"}
						</span>
						<Button
							variant="secondary"
							size="sm"
							disabled={cancel.isPending}
							onClick={() => started && cancel.mutate(started.id)}
						>
							Cancel
						</Button>
					</div>
					<div
						className="h-1.5 w-full overflow-hidden rounded bg-hairline"
						role="progressbar"
						aria-valuenow={Math.round(task.data.progress * 100)}
						aria-valuemin={0}
						aria-valuemax={100}
					>
						<div
							className="h-full bg-accent transition-[width]"
							style={{ width: `${task.data.progress * 100}%` }}
						/>
					</div>
				</div>
			)}
			{status === "failed" && (
				<ErrorState error={new Error(task.data?.error ?? "The run failed")} />
			)}
			{status === "cancelled" && (
				<p className="text-sm text-ink-muted">Cancelled.</p>
			)}
			{status === "done" && task.data?.options && (
				<>
					<TrialStatus run={task.data.options.family} />
					<OptionsResults data={task.data.options} />
				</>
			)}
		</>
	);
}
