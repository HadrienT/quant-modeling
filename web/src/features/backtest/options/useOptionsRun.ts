import { useState } from "react";
import { useBacktestTask, useStartOptions } from "@/shared/api";
import { DEFAULT_FORM, type OptionsForm, optionsRequest } from "./form";

/**
 * The option run the page follows: what was asked, its task and the family it
 * was started in. Held by the page, not by the Options section: a run takes
 * minutes, and it is a trial whether or not the section is still open when it
 * ends, so its result stays within reach, under the form that produced it, and
 * the family's counts are read again.
 */
export function useOptionsRun() {
	const start = useStartOptions();
	const [asked, setAsked] = useState<OptionsForm>(DEFAULT_FORM);
	const [started, setStarted] = useState<{
		id: string;
		family: string | null;
	} | null>(null);
	const task = useBacktestTask(started?.id ?? null, started?.family);
	const run = (form: OptionsForm, family: string | null) => {
		setAsked(form);
		start.mutate(
			{ request: optionsRequest(form), family },
			{ onSuccess: (t) => setStarted({ id: t.id, family }) },
		);
	};
	const status = task.data?.status;
	const busy =
		start.isPending ||
		task.isLoading || // accepted, not read yet: a second click is a second trial
		status === "queued" ||
		status === "running";
	const failure =
		start.error?.message ??
		task.error?.message ??
		(status === "failed" ? (task.data?.error ?? "The run failed") : null);
	return { start, asked, started, task, run, busy, failure };
}

export type OptionsRun = ReturnType<typeof useOptionsRun>;
