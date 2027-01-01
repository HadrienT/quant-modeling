import { TickerSelect } from "@/shared/market";
import { Field, LabelText, Select } from "@/shared/ui";
import {
	hasHeston,
	hasJumps,
	type HedgingForm,
	WORLDS,
	type WorldKind,
} from "./hedging";

type Row = [key: keyof HedgingForm, label: string, hint?: string];

const HESTON: Row[] = [
	["v0", "v0, variance today", "0.04 is 20% volatility"],
	["theta", "theta, long-run variance"],
	["kappa", "kappa, speed of return"],
	["xi", "xi, how much vol moves"],
	["rho", "rho, spot / vol correlation"],
];
const JUMPS: Row[] = [
	["jumpIntensity", "Jumps per year"],
	["jumpMeanPct", "Average jump, %", "Of the log price"],
	["jumpVolPct", "Jump spread, %", "Standard deviation"],
];

/** The market the simulation follows: its kind, in words, and its parameters. */
export function HedgingWorldFields({
	form: f,
	onChange,
}: {
	form: HedgingForm;
	onChange: (patch: Partial<HedgingForm>) => void;
}) {
	const row = ([key, label, hint]: Row) => (
		<Field
			key={key}
			label={label}
			hint={hint}
			inputMode="decimal"
			value={String(f[key])}
			onChange={(e) => onChange({ [key]: e.target.value })}
		/>
	);
	return (
		<div className="flex flex-col gap-3">
			<div className="grid grid-cols-1 items-end gap-3 sm:grid-cols-2 lg:grid-cols-4">
				<label className="flex flex-col gap-1">
					<LabelText>Simulated market</LabelText>
					<Select
						value={f.world}
						onChange={(e) => onChange({ world: e.target.value as WorldKind })}
					>
						{WORLDS.map((w) => (
							<option key={w.id} value={w.id}>
								{w.label}
							</option>
						))}
					</Select>
				</label>
				{f.world === "ticker" && (
					<div className="flex min-w-0 flex-col gap-1">
						<LabelText>Ticker</LabelText>
						<TickerSelect
							value={f.ticker}
							onChange={(ticker) => onChange({ ticker })}
						/>
					</div>
				)}
			</div>
			<p className="text-xs text-ink-muted">
				{WORLDS.find((w) => w.id === f.world)!.help}
			</p>
			<div className="grid grid-cols-2 items-start gap-3 sm:grid-cols-4 lg:grid-cols-6">
				{f.world !== "ticker" && row(["spot", "Spot"])}
				{row(["ratePct", "Interest rate, %"])}
				{f.world !== "ticker" && row(["dividendPct", "Dividend yield, %"])}
				{(f.world === "black_scholes" || f.world === "merton") &&
					row([
						"volPct",
						"Volatility, %",
						f.world === "merton" ? "Between jumps" : undefined,
					])}
				{hasHeston(f.world) && HESTON.map(row)}
				{hasJumps(f.world) && JUMPS.map(row)}
			</div>
		</div>
	);
}
