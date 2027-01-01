import { Play } from "lucide-react";
import { Button, Field } from "@/shared/ui";
import type { Period } from "../state";

/**
 * The days a script is run on. A strategy may do well in one market regime
 * and badly in another: once a script has run, changing a date offers to run
 * the same script again, without going back through the assistant.
 */
export function PeriodFields({
	period,
	bounds,
	problem,
	onChange,
	ran,
	running,
	onRunAgain,
}: {
	period: Period;
	bounds: { first: string; last: string };
	problem: string | null;
	onChange: (period: Period) => void;
	/** The period of the run on screen, if there is one. */
	ran: Period | null;
	running: boolean;
	onRunAgain: () => void;
}) {
	const changed =
		ran !== null && (ran.start !== period.start || ran.end !== period.end);
	return (
		<div className="flex flex-col gap-3 rounded-md border border-hairline bg-surface p-4">
			<p className="font-mono text-2xs tracking-wide text-ink-muted uppercase">
				Period of the backtest
			</p>
			<div className="grid grid-cols-2 items-end gap-3 md:grid-cols-4">
				<Field
					label="Start"
					type="date"
					min={bounds.first}
					max={bounds.last}
					value={period.start}
					onChange={(e) => onChange({ ...period, start: e.target.value })}
				/>
				<Field
					label="End"
					type="date"
					min={bounds.first}
					max={bounds.last}
					value={period.end}
					onChange={(e) => onChange({ ...period, end: e.target.value })}
				/>
				{changed && (
					<Button
						className="col-span-2 justify-self-start"
						disabled={problem !== null || running}
						onClick={onRunAgain}
					>
						<Play className="size-3.5" />
						{running ? "Running…" : "Run again on this period"}
					</Button>
				)}
			</div>
			{problem && (
				<p role="alert" className="text-xs text-critical">
					{problem}
				</p>
			)}
		</div>
	);
}
