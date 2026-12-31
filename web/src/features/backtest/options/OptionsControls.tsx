import { useState } from "react";
import { Button, Field, Label, Segmented } from "@/shared/ui";
import {
	type OptionsForm,
	ROOTS,
	type Root,
	type Source,
	SOURCES,
} from "./form";

/**
 * The option strategy's inputs: the script (quant-backtest B18's grammar),
 * then the chain it runs on: the root, the source, the window, and the
 * filter of the chain read, which the engine prints in its conventions.
 */
export function OptionsControls({
	initial,
	running,
	onRun,
}: {
	initial: OptionsForm;
	running: boolean;
	onRun: (form: OptionsForm) => void;
}) {
	const [f, setF] = useState<OptionsForm>(initial);
	const set = (key: keyof OptionsForm) => (e: { target: { value: string } }) =>
		setF((prev) => ({ ...prev, [key]: e.target.value }));
	const years =
		(Date.parse(f.end) - Date.parse(f.start)) / (365.25 * 86_400_000);
	const tooLong = years > 2;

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
					options={ROOTS}
					value={f.root}
					onChange={(v: Root) => setF((p) => ({ ...p, root: v }))}
				/>
				<Segmented
					label="Source"
					options={SOURCES}
					value={f.source}
					onChange={(v: Source) => setF((p) => ({ ...p, source: v }))}
				/>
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
					disabled={running || tooLong || !(years > 0)}
				>
					{running ? "Running…" : "Run the option strategy"}
				</Button>
				<span className="text-xs text-ink-muted">
					{tooLong
						? "A run covers at most 2 years."
						: "End-of-day chains: fills and marks at the close, cash settlement at expiry."}
				</span>
			</div>
		</div>
	);
}
