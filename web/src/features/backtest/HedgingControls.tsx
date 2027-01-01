import { useState } from "react";
import {
	Button,
	Field,
	LabelText,
	SectionLabel,
	Segmented,
	Select,
	ToggleChip,
} from "@/shared/ui";
import { HedgingWorldFields } from "./HedgingWorldFields";
import {
	DEFAULT_FORM,
	HEDGES,
	type HedgeId,
	type HedgingForm,
	hedgeLabel,
	maxPaths,
	studied,
} from "./hedging";

/**
 * The hedging backtest's inputs, in the order of the question: who holds which
 * option, in what market, hedged how, and what to look at in more detail.
 */
export function HedgingControls({
	running,
	onRun,
}: {
	running: boolean;
	onRun: (form: HedgingForm) => void;
}) {
	const [f, setF] = useState<HedgingForm>(DEFAULT_FORM);
	const patch = (p: Partial<HedgingForm>) =>
		setF((prev) => ({ ...prev, ...p }));
	const toggle = (id: HedgeId) =>
		patch({
			hedges: f.hedges.includes(id)
				? f.hedges.filter((h) => h !== id)
				: [...f.hedges, id],
		});
	const cap = maxPaths(f.world);
	const problem =
		Number(f.paths) > cap
			? `At most ${cap.toLocaleString("en-US")} paths in this market.`
			: f.hedges.length === 0
				? "Tick at least one hedging method."
				: f.vega && Number(f.vegaMaturity) < Number(f.maturity)
					? "The second option must not expire before the first."
					: null;
	const field = (key: keyof HedgingForm, label: string, hint?: string) => (
		<Field
			label={label}
			hint={hint}
			inputMode="decimal"
			value={String(f[key])}
			onChange={(e) => patch({ [key]: e.target.value })}
		/>
	);
	const grid =
		"grid grid-cols-2 items-start gap-3 sm:grid-cols-4 lg:grid-cols-6";

	return (
		<div className="flex flex-col gap-5 rounded-md border border-hairline bg-surface p-4">
			<section className="flex flex-col gap-3">
				<SectionLabel>01 Option</SectionLabel>
				<div className="flex flex-wrap gap-3">
					<Segmented
						label="Your side"
						options={[
							{ value: "seller", label: "I sell it" },
							{ value: "buyer", label: "I buy it" },
						]}
						value={f.side}
						onChange={(side) => patch({ side })}
					/>
					<Segmented
						label="Option type"
						options={[
							{ value: "call", label: "Call" },
							{ value: "put", label: "Put" },
						]}
						value={f.isCall ? "call" : "put"}
						onChange={(v) => patch({ isCall: v === "call" })}
					/>
				</div>
				<div className={grid}>
					{field("strikePct", "Strike, % of spot")}
					{field("maturity", "Maturity, years")}
				</div>
			</section>
			<section className="flex flex-col gap-3">
				<SectionLabel>02 Market</SectionLabel>
				<HedgingWorldFields form={f} onChange={patch} />
			</section>
			<section className="flex flex-col gap-3">
				<SectionLabel>03 Hedge</SectionLabel>
				<fieldset className="flex flex-col gap-1.5">
					<legend className="mb-1 text-xs font-medium text-ink-secondary">
						Methods compared, in the same simulated markets
					</legend>
					<div className="flex flex-wrap gap-x-5 gap-y-1.5">
						{HEDGES.map((h) => (
							<label
								key={h.id}
								className="flex items-center gap-1.5 text-sm text-ink-secondary max-sm:min-h-control-lg"
								title={h.help}
							>
								<input
									type="checkbox"
									checked={f.hedges.includes(h.id)}
									onChange={() => toggle(h.id)}
								/>
								{h.label}
							</label>
						))}
					</div>
				</fieldset>
				<details className="text-xs text-ink-secondary">
					<summary className="cursor-pointer text-ink-muted hover:text-ink">
						What are these methods?
					</summary>
					<dl className="mt-2 flex flex-col gap-1.5">
						{HEDGES.map((h) => (
							<div key={h.id}>
								<dt className="inline font-medium text-ink">{h.label}. </dt>
								<dd className="inline">{h.help}</dd>
							</div>
						))}
					</dl>
				</details>
				<div className={grid}>
					<label className="col-span-2 flex flex-col gap-1">
						<LabelText>Method studied in detail</LabelText>
						<Select
							value={studied(f)}
							onChange={(e) => patch({ focus: e.target.value as HedgeId })}
						>
							{f.hedges.map((id) => (
								<option key={id} value={id}>
									{hedgeLabel(id)}
								</option>
							))}
						</Select>
					</label>
					{field("rebalances", "Rebalancings", "Over the option's life")}
					{field("costBps", "Trading cost, bp", "5 bp is 0.05% of each trade")}
					{field("lossPct", "Accepted chance of loss, %", "Sets the margin")}
				</div>
				<div className="flex flex-wrap gap-2">
					<ToggleChip
						pressed={f.frequencies}
						onChange={(frequencies) => patch({ frequencies })}
					>
						Find the best hedging frequency
					</ToggleChip>
					<ToggleChip pressed={f.vega} onChange={(vega) => patch({ vega })}>
						Add a second option against volatility
					</ToggleChip>
				</div>
				{f.vega && (
					<div className={grid}>
						{field("vegaStrikePct", "Second strike, % of spot")}
						{field("vegaMaturity", "Second maturity, years")}
						{field("vegaCostPct", "Its trading cost, %", "Of its price")}
					</div>
				)}
			</section>
			<section className="flex flex-col gap-3">
				<SectionLabel>04 Simulation</SectionLabel>
				<div className={grid}>
					{field(
						"paths",
						"Simulated markets",
						`At most ${cap.toLocaleString("en-US")}`,
					)}
					{field("seed", "Random seed")}
				</div>
			</section>
			<div className="flex flex-wrap items-center gap-3">
				<Button
					onClick={() => onRun(f)}
					disabled={running || problem != null}
					className="max-sm:w-full"
				>
					{running ? "Running…" : "Run the hedging backtest"}
				</Button>
				<span className="text-xs text-ink-muted">
					{problem ??
						"Every option is priced again in every market at every date, so this can take a minute. You can follow and cancel it."}
				</span>
			</div>
		</div>
	);
}
