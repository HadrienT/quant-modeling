import {
	type BacktestOptionStarts,
	useBacktestTask,
	useStartOptionStarts,
} from "@/shared/api";
import { formatDate, ratePct } from "@/shared/format";
import { Button, PanelHeader } from "@/shared/ui";
import { ErrorState } from "@/shared/ui/states";
import { type OptionsForm, optionsRequest } from "./form";
import { StartDaysChart } from "./StartDaysChart";
import { TaskProgress } from "./TaskProgress";

/**
 * How much a run owes to its first day: the same strategy started on each close
 * of one of its cycles, on demand since it is some twenty runs. Not a trial of
 * the research family: nothing is chosen among the starts.
 */
export function StartDays({ form }: { form: OptionsForm }) {
	const start = useStartOptionStarts();
	const task = useBacktestTask(start.data?.id ?? null);
	const status = task.data?.status;
	const busy =
		start.isPending ||
		task.isLoading ||
		status === "queued" ||
		status === "running";
	const error =
		start.error ??
		task.error ??
		(status === "failed"
			? new Error(task.data?.error ?? "The runs failed")
			: null);
	const found = status === "done" ? task.data?.option_starts : null;
	return (
		<section
			aria-label="Dependence on the first day"
			className="rounded-md border border-hairline bg-surface"
		>
			<PanelHeader label="Dependence on the first day">
				{found && `${found.starts.length} first days`}
			</PanelHeader>
			<div className="flex flex-col gap-4 p-4">
				{found ? (
					<Found data={found} />
				) : (
					<>
						<p className="text-sm text-ink-secondary">
							Started a few days later, this strategy would have traded other
							strikes and other expiries all along. Run it from each day of one
							cycle to see how much of the result comes from the first day
							alone. It is up to 25 backtests, so it takes longer than the run
							above.
						</p>
						{error && <ErrorState error={error} />}
						{busy ? (
							task.data && <TaskProgress task={task.data} />
						) : (
							<Button
								variant="secondary"
								className="self-start max-sm:h-control-lg max-sm:w-full"
								onClick={() => start.mutate(optionsRequest(form))}
							>
								{error ? "Try again" : "Compare first days"}
							</Button>
						)}
					</>
				)}
			</div>
		</section>
	);
}

function Found({ data }: { data: BacktestOptionStarts }) {
	const figures = [
		["Lowest", data.lowest],
		["Median", data.median],
		["Highest", data.highest],
		["This run", data.growth[0]],
	] as const;
	const spread = ((data.highest - data.lowest) * 100).toFixed(1);
	return (
		<>
			<dl className="grid grid-cols-2 gap-3 sm:grid-cols-4">
				{figures.map(([label, value]) => (
					<div key={label} className="flex flex-col gap-0.5">
						<dt className="text-xs text-ink-secondary">{label}</dt>
						<dd className="font-mono text-lg text-ink">{ratePct(value, 1)}</dd>
					</div>
				))}
			</dl>
			<p className="text-sm text-ink-secondary">
				The first day alone moves the growth by {spread} points. A gap of that
				size between two settings, each run once, may come from the calendar
				only.
			</p>
			<StartDaysChart data={data} />
			<p className="text-xs text-ink-muted">
				Growth of the equity from {formatDate(data.measured_from)}, the last
				first day, to {formatDate(data.measured_to)}: the same closes for every
				run, so this run's figure is not its growth since its own first day. The
				strategy opens an option every {data.cycle} closes in the median, and
				the first days cover one such cycle. The runs share one market and
				overlap: this is not a confidence interval, and it says nothing of
				another period.
			</p>
		</>
	);
}
