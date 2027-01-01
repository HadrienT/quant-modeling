import { useOptionHistory } from "@/shared/api";
import { ChartSkeleton, ErrorState } from "@/shared/ui/states";
import type { RunFamily } from "../family/useResearchFamily";
import { OptionsControls } from "./OptionsControls";
import { OptionsOutcome } from "./OptionsOutcome";
import type { OptionsRun } from "./useOptionsRun";

/**
 * The options tab (quant-backtest B18): a strategy script over listed options
 * run on the end-of-day chains of one source, as a task on the server; the
 * page follows its progress, can cancel it, and shows the result. Signed in,
 * the run is a trial of the research family picked when Run was pressed.
 */
export function OptionsSection({
	family,
	run,
}: {
	family: RunFamily;
	run: OptionsRun;
}) {
	const histories = useOptionHistory();

	return (
		<div className="flex flex-col gap-4">
			<p className="text-sm text-ink-secondary">
				A strategy on listed options, run on their end-of-day history: each fill
				at the close between the mid and the quoted side. Index options (SPX,
				SPXW) are European and settle in cash, with the collateral in cash. On a
				stock or an ETF, covered calls only: you hold the shares, and deliver
				them when the call is exercised. The forwards and discounts come from
				each day's put-call parity.
			</p>
			{histories.error ? (
				<ErrorState
					error={histories.error}
					onRetry={() => histories.refetch()}
				/>
			) : !histories.data ? (
				<ChartSkeleton />
			) : (
				<OptionsControls
					initial={run.asked}
					histories={histories.data}
					running={run.busy || !family.ready}
					onRun={(form) => run.run(form, family.id)}
				/>
			)}
			<OptionsOutcome run={run} />
		</div>
	);
}
