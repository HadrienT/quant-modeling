import { useState } from "react";
import { useBacktestTask } from "@/shared/api";

/**
 * The option run the page follows: its task and the family it was started in.
 * Held by the page, not by the Options section: a run takes minutes, and it
 * is a trial whether or not the section is still open when it ends, so its
 * result stays within reach and the family's counts are read again.
 */
export function useOptionsRun() {
	const [started, setStarted] = useState<{
		id: string;
		family: string | null;
	} | null>(null);
	const task = useBacktestTask(started?.id ?? null, started?.family);
	return { started, setStarted, task };
}

export type OptionsRun = ReturnType<typeof useOptionsRun>;
