import { Field, LabelText, Select } from "@/shared/ui";

const DAY_COUNTS = ["ACT/365F", "ACT/360", "30/360", "ACT/ACT"] as const;
export type DayCount = (typeof DAY_COUNTS)[number];

/** The scripting page's market inputs (section 01): the valuation date, the
 * flat Black-Scholes inputs when no market model reads them, the rate and
 * the day count. The Monte Carlo settings are the engine panel's. */
export function ScriptingMarketFields(props: {
	/** Market models (every one but flat Black-Scholes): spot, dividend and vol come from the stored market. */
	marketDriven?: boolean;
	/** One ticker on a market model: an empty rate is the market's (WP 31 L6). */
	rateFromMarket?: boolean;
	valuationDate: string;
	onValuationDate: (v: string) => void;
	spot: string;
	onSpot: (v: string) => void;
	ratePct: string;
	onRatePct: (v: string) => void;
	divPct: string;
	onDivPct: (v: string) => void;
	volPct: string;
	onVolPct: (v: string) => void;
	dayCount: DayCount;
	onDayCount: (v: DayCount) => void;
}) {
	return (
		<div className="grid grid-cols-2 gap-4">
			<Field
				label="Valuation date"
				type="date"
				value={props.valuationDate}
				onChange={(e) => props.onValuationDate(e.target.value)}
			/>
			{!props.marketDriven && (
				<Field
					label="Spot"
					inputMode="decimal"
					value={props.spot}
					onChange={(e) => props.onSpot(e.target.value)}
				/>
			)}
			<Field
				label={props.rateFromMarket ? "Rate override, %" : "Rate, %"}
				title={
					props.rateFromMarket
						? "Empty: discounted on the market's rate. A typed rate replaces the discount only; the forward stays the market's."
						: undefined
				}
				placeholder={props.rateFromMarket ? "market" : undefined}
				inputMode="decimal"
				value={props.ratePct}
				onChange={(e) => props.onRatePct(e.target.value)}
			/>
			{!props.marketDriven && (
				<Field
					label="Dividend, %"
					inputMode="decimal"
					value={props.divPct}
					onChange={(e) => props.onDivPct(e.target.value)}
				/>
			)}
			{!props.marketDriven && (
				<Field
					label="Vol, %"
					inputMode="decimal"
					value={props.volPct}
					onChange={(e) => props.onVolPct(e.target.value)}
				/>
			)}
			<label className="flex flex-col gap-1 text-sm">
				<LabelText>Day count</LabelText>
				<Select
					className="w-full"
					value={props.dayCount}
					onChange={(e) => props.onDayCount(e.target.value as DayCount)}
				>
					{DAY_COUNTS.map((d) => (
						<option key={d} value={d}>
							{d}
						</option>
					))}
				</Select>
			</label>
		</div>
	);
}
