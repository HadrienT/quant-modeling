import { type BacktestTask, useCancelBacktestTask } from "@/shared/api";
import { Button } from "@/shared/ui";

/** A task waiting or running: its step, how far it is, and Cancel. */
export function TaskProgress({ task }: { task: BacktestTask }) {
	const cancel = useCancelBacktestTask();
	const percent = task.progress * 100;
	return (
		<div className="flex flex-col gap-2 rounded-md border border-hairline bg-surface p-3">
			<div className="flex items-center justify-between gap-3 text-sm">
				<span className="text-ink-secondary">
					{task.status === "queued"
						? `Queued: ${task.ahead} backtest(s) ahead`
						: task.step || "Running"}
				</span>
				<Button
					variant="secondary"
					size="sm"
					disabled={cancel.isPending}
					onClick={() => cancel.mutate(task.id)}
				>
					Cancel
				</Button>
			</div>
			<div
				className="h-1.5 w-full overflow-hidden rounded bg-hairline"
				role="progressbar"
				aria-valuenow={Math.round(percent)}
				aria-valuemin={0}
				aria-valuemax={100}
			>
				<div
					className="h-full bg-accent transition-[width]"
					style={{ width: `${percent}%` }}
				/>
			</div>
		</div>
	);
}
