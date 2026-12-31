import { useState } from "react";
import {
	useBacktestTask,
	useCancelBacktestTask,
	useStartOptions,
} from "@/shared/api";
import { Button } from "@/shared/ui";
import { ErrorState } from "@/shared/ui/states";
import { TrialStatus } from "../family/TrialStatus";
import type { RunFamily } from "../family/useResearchFamily";
import { OptionsControls } from "./OptionsControls";
import { OptionsResults } from "./OptionsResults";
import { optionsRequest } from "./form";

/**
 * The options tab (quant-backtest B18): a strategy script over SPX options
 * run on the end-of-day chains of one source, as a task on the server; the
 * page follows its progress, can cancel it, and shows the result. Signed in,
 * the run is a trial of the research family picked when Run was pressed.
 */
export function OptionsSection({ family }: { family: RunFamily }) {
	const start = useStartOptions();
	const cancel = useCancelBacktestTask();
	const [started, setStarted] = useState<{
		id: string;
		family: string | null;
	} | null>(null);
	const task = useBacktestTask(started?.id ?? null, started?.family);
	const status = task.data?.status;
	const busy = start.isPending || status === "queued" || status === "running";

	return (
		<div className="flex flex-col gap-4">
			<p className="text-sm text-ink-secondary">
				A strategy on listed SPX options, run on their end-of-day history: each
				fill at the close between the mid and the quoted side, cash settlement
				at expiry, collateral in cash. European, cash-settled index options
				only; the forwards and discounts come from each day's put-call parity.
			</p>
			<OptionsControls
				running={busy || !family.ready}
				onRun={(form) =>
					start.mutate(
						{ request: optionsRequest(form), family: family.id },
						{
							onSuccess: (t, asked) =>
								setStarted({ id: t.id, family: asked.family }),
						},
					)
				}
			/>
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
		</div>
	);
}
