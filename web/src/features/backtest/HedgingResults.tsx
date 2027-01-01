import type { BacktestHedging } from "@/shared/api";
import { HedgingDetails } from "./HedgingDetails";
import { HedgingFrequency } from "./HedgingFrequency";
import { HedgingOutcomes } from "./HedgingOutcomes";
import { HedgingVega } from "./HedgingVega";
import { HedgingVerdict } from "./HedgingVerdict";

/**
 * A hedging run, from the decision to the detail: the price to quote, where
 * each method ends up, how often to rebalance, what a second option changes,
 * then every figure behind them.
 */
export function HedgingResults({ data }: { data: BacktestHedging }) {
	return (
		<div className="flex flex-col gap-6">
			<HedgingVerdict data={data} />
			<HedgingOutcomes data={data} />
			<HedgingFrequency data={data} />
			<HedgingVega data={data} />
			<HedgingDetails data={data} />
		</div>
	);
}
