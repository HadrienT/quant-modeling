import { useState } from "react";
import type { OptionHistory } from "@/shared/api";
import { Button, Field, Label, Segmented } from "@/shared/ui";
import {
	type OptionsForm,
	ROOT_TITLES,
	rootOf,
	runProblem,
	withRoot,
} from "./form";

/**
 * The option strategy's inputs: the script (quant-backtest B18's grammar),
 * then the chain it runs on: the root, which is the script's own `underlying`
 * line, the window, and the filter of the chain read, which the engine prints
 * in its conventions. Whose chains are read is not asked: the server joins the
 * sources into one history, and the result says which.
 */
export function OptionsControls({
	initial,
	histories,
	running,
	onRun,
}: {
	initial: OptionsForm;
	/** The roots stored, with their days. */
	histories: OptionHistory[];
	running: boolean;
	onRun: (form: OptionsForm) => void;
}) {
	const [f, setF] = useState<OptionsForm>(initial);
	const set = (key: keyof OptionsForm) => (e: { target: { value: string } }) =>
		setF((prev) => ({ ...prev, [key]: e.target.value }));
	const root = rootOf(f.script);
	const held = histories.find((h) => h.root === root);
	const problem = runProblem(f, histories);

	return (
		<div className="flex flex-col gap-4 rounded-md border border-hairline bg-surface p-4">
			<div className="flex flex-col gap-1">
				<Label htmlFor="options-script">Strategy script</Label>
				<textarea
					id="options-script"
					spellCheck={false}
					className="min-h-36 rounded-sm border border-control-border bg-surface-raised px-3 py-2 font-mono text-sm text-ink max-sm:text-base"
					value={f.script}
					onChange={set("script")}
				/>
				<span className="text-2xs text-ink-muted">
					underlying, schedule, options, size, costs: the fill has no default
					share of the half-spread.
				</span>
			</div>
			<div className="flex flex-wrap items-end gap-3">
				<Segmented
					label="Root"
					options={histories.map(({ root: r }) => ({
						value: r,
						label: r,
						title: ROOT_TITLES[r] ?? "Covered calls only",
					}))}
					value={root}
					onChange={(r) =>
						setF((p) => ({ ...p, script: withRoot(p.script, r) }))
					}
				/>
				{held && (
					<span className="text-xs text-ink-muted">
						Stored from{" "}
						<span className="font-mono">
							{held.first} to {held.last}
						</span>
					</span>
				)}
			</div>
			<div className="grid grid-cols-2 gap-3 sm:grid-cols-5">
				<Field
					label="Start"
					type="date"
					value={f.start}
					onChange={set("start")}
				/>
				<Field label="End" type="date" value={f.end} onChange={set("end")} />
				<Field
					label="Initial equity, USD"
					inputMode="decimal"
					value={f.equity}
					onChange={set("equity")}
				/>
				<Field
					label="Expiries read, days"
					inputMode="numeric"
					value={f.maxExpiryDays}
					onChange={set("maxExpiryDays")}
				/>
				<Field
					label="Strikes read, |ln K/F| %"
					inputMode="decimal"
					value={f.bandPct}
					onChange={set("bandPct")}
				/>
			</div>
			<div className="flex flex-wrap items-center gap-3 max-sm:sticky max-sm:bottom-0 max-sm:bg-surface max-sm:py-2">
				<Button
					size="lg"
					className="max-sm:w-full"
					onClick={() => onRun(f)}
					disabled={running || problem !== null}
				>
					{running ? "Running…" : "Run the option strategy"}
				</Button>
				<span className="text-xs text-ink-muted">
					{problem ??
						"End-of-day chains: fills and marks at the close, held to expiry or rolled as the script says."}
				</span>
			</div>
		</div>
	);
}
