import { useState } from "react";
import { type BacktestScriptRequest, useBacktestScript } from "@/shared/api";
import { Tabs, TabsContent, TabsList, TabsTrigger } from "@/shared/ui";
import { ChartSkeleton, ErrorState } from "@/shared/ui/states";
import { CostPanel } from "../CostPanel";
import { DataPanel } from "../DataPanel";
import { InferencePanel } from "../InferencePanel";
import { PerformancePanel } from "../PerformancePanel";
import { TrialStatus } from "../family/TrialStatus";
import type { RunFamily } from "../family/useResearchFamily";
import {
	type BacktestView,
	INITIAL_CAPITAL,
	type Period,
	periodProblem,
} from "../state";
import { PeriodFields } from "./PeriodFields";
import { StrategyChat } from "./StrategyChat";
import type { ProposedScript } from "./useStrategyChat";

/**
 * The Script section: a sentence becomes a strategy script (the assistant),
 * the user confirms the engine's read-back, and the script runs with the
 * strategy section's comparison points. The period is chosen here, in its two
 * fields or by asking the assistant, and shared with the Strategy section
 * through the URL. The tickers of a script on `universe all` and the bootstrap
 * settings are the Strategy section's, stated here so that nothing is assumed
 * silently.
 */
export function ScriptSection({
	view,
	first,
	last,
	family,
	onPeriod,
}: {
	view: BacktestView;
	/** First and last day the database has prices for. */
	first: string;
	last: string;
	family: RunFamily;
	/** A new period that can be run. */
	onPeriod: (period: Period) => void;
}) {
	// The family of the run is the one picked when Run was pressed: picking
	// another afterwards does not run the script again in it (issue 764).
	const [asked, setAsked] = useState<{
		request: BacktestScriptRequest;
		family: string | null;
	} | null>(null);
	const result = useBacktestScript(
		asked?.request ?? null,
		asked?.family ?? null,
	);
	// Kept here too: a date half typed is not a period, and stays out of the URL.
	const [period, setPeriod] = useState<Period>({
		start: view.start,
		end: view.end || last,
	});
	const bounds = { first, last };
	const problem = periodProblem(period, bounds);
	const changePeriod = (next: Period) => {
		setPeriod(next);
		if (!periodProblem(next, bounds)) onPeriod(next);
	};
	const busy = result.isFetching || !family.ready;
	const run = (proposal: ProposedScript) =>
		setAsked({
			family: family.id,
			request: {
				script: proposal.script,
				tickers: proposal.universe === "all" ? view.tickers : [],
				...period,
				initial_capital: INITIAL_CAPITAL,
				bootstrap_replications: view.replications,
				mean_block_length: view.blockLength,
				seed: view.seed,
				newey_west_lags: view.lags,
				factor_dataset: view.factors,
			},
		});
	const data = result.data;

	return (
		<div className="flex flex-col gap-4">
			<p className="text-2xs text-ink-secondary">
				On <span className="font-mono">universe all</span> a script holds the
				Strategy section's tickers (
				<span className="font-mono">{view.tickers.join(" ")}</span>), on{" "}
				<span className="font-mono">universe sp500_members</span> the S&amp;P
				500 members of each day. The tickers and the bootstrap settings are set
				in the Strategy section.
			</p>
			<PeriodFields
				period={period}
				bounds={bounds}
				problem={problem}
				onChange={changePeriod}
				ran={asked && { start: asked.request.start, end: asked.request.end }}
				running={busy}
				onRunAgain={() =>
					asked &&
					setAsked({
						family: family.id,
						request: { ...asked.request, ...period },
					})
				}
			/>
			<StrategyChat
				onRun={run}
				running={busy}
				blocked={problem !== null}
				period={period}
				bounds={bounds}
				onPeriod={changePeriod}
			/>
			{result.error ? (
				<ErrorState error={result.error} onRetry={() => result.refetch()} />
			) : result.isFetching && !data ? (
				<ChartSkeleton />
			) : (
				data && (
					<div className="flex flex-col gap-2">
						<p className="font-mono text-2xs tracking-wide text-ink-muted uppercase">
							Run of the script{" "}
							<span className="normal-case">
								· {asked?.request.start} → {asked?.request.end} · fingerprint{" "}
								{data.fingerprint.slice(0, 12)} · warm-up {data.warm_up}
							</span>
						</p>
						<TrialStatus run={data.family} />
						<Tabs defaultValue="performance">
							<TabsList>
								<TabsTrigger value="performance">Performance</TabsTrigger>
								<TabsTrigger value="costs">Costs</TabsTrigger>
								<TabsTrigger value="inference">Significance</TabsTrigger>
								<TabsTrigger value="data">Data and conventions</TabsTrigger>
							</TabsList>
							<TabsContent value="performance">
								<PerformancePanel data={data} />
							</TabsContent>
							<TabsContent value="costs">
								<CostPanel data={data} />
							</TabsContent>
							<TabsContent value="inference">
								<InferencePanel data={data} />
							</TabsContent>
							<TabsContent value="data">
								<DataPanel data={data} />
							</TabsContent>
						</Tabs>
					</div>
				)
			)}
		</div>
	);
}
