import { ErrorState } from "@/shared/ui/states";
import { TrialStatus } from "../family/TrialStatus";
import { OptionsResults } from "./OptionsResults";
import { StartDays } from "./StartDays";
import { TaskProgress } from "./TaskProgress";
import type { OptionsRun } from "./useOptionsRun";

/** Where an option run stands: its refusal, its progress with Cancel, then its
 * result. Shared by the Options and Script sections, which start the same run. */
export function OptionsOutcome({ run }: { run: OptionsRun }) {
	const { start, asked, started, task, busy } = run;
	const status = task.data?.status;
	return (
		<>
			{start.error && <ErrorState error={start.error} />}
			{task.error && <ErrorState error={task.error} />}
			{task.data && busy && (
				<TaskProgress task={task.data} />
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
					<OptionsResults data={task.data.options}>
						<StartDays key={started?.id} form={asked} />
					</OptionsResults>
				</>
			)}
		</>
	);
}
