import { useState } from "react";
import {
	type BacktestScriptRequest,
	useBacktestScript,
	useOptionHistory,
} from "@/shared/api";
import { ChartSkeleton, ErrorState } from "@/shared/ui/states";
import type { RunFamily } from "../family/useResearchFamily";
import { planRun, SOURCES } from "../options/form";
import { OptionsOutcome } from "../options/OptionsOutcome";
import type { OptionsRun } from "../options/useOptionsRun";
import {
	type BacktestView,
	INITIAL_CAPITAL,
	type Period,
	periodProblem,
} from "../state";
import { PeriodFields } from "./PeriodFields";
import { ScriptResults } from "./ScriptResults";
import { StrategyChat } from "./StrategyChat";
import type { ProposedScript } from "./useStrategyChat";

/** What was run last: over assets, or over options as a task. */
type Asked = { period: Period; family: string | null } & (
	| { kind: "assets"; request: BacktestScriptRequest }
	| { kind: "options"; script: string }
);

/**
 * The Script section: a sentence becomes a strategy script (the assistant),
 * the user confirms the engine's read-back, and the script runs with the
 * strategy section's comparison points. The period is chosen here, in its two
 * fields or by asking the assistant, and shared with the Strategy section
 * through the URL. The tickers of a script on `universe all` and the bootstrap
 * settings are the Strategy section's, stated here so that nothing is assumed
 * silently. A script over options (an `underlying` line) runs as the Options
 * section's does, on the days of the period its option history covers.
 */
export function ScriptSection({
	view,
	first,
	last,
	family,
	options,
	onPeriod,
}: {
	view: BacktestView;
	/** First and last day the database has prices for. */
	first: string;
	last: string;
	family: RunFamily;
	/** The option run the page follows, shared with the Options section. */
	options: OptionsRun;
	/** A new period that can be run. */
	onPeriod: (period: Period) => void;
}) {
	// The family of the run is the one picked when Run was pressed: picking
	// another afterwards does not run the script again in it (issue 764).
	const [asked, setAsked] = useState<Asked | null>(null);
	const result = useBacktestScript(
		asked?.kind === "assets" ? asked.request : null,
		asked?.family ?? null,
	);
	const histories = useOptionHistory();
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
	const busy = result.isFetching || options.busy || !family.ready;
	const plan = (script: string) =>
		planRun(script, period, histories.data ?? [], INITIAL_CAPITAL);
	const runOptions = (script: string) => {
		const form = plan(script);
		if (!form) return;
		options.run(form, family.id);
		setAsked({ kind: "options", script, period, family: family.id });
	};
	const run = (proposal: ProposedScript) =>
		proposal.underlying
			? runOptions(proposal.script)
			: setAsked({
					kind: "assets",
					period,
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
	const runAgain = () => {
		if (asked?.kind === "options") runOptions(asked.script);
		else if (asked)
			setAsked({
				...asked,
				period,
				family: family.id,
				request: { ...asked.request, ...period },
			});
	};
	/** The days an option script runs on: those its history has. */
	const runsOn = ({ script, underlying }: ProposedScript) => {
		if (!underlying) return null;
		const form = plan(script);
		if (form)
			return {
				blocked: false,
				text: `Runs from ${form.start} to ${form.end}, on the ${underlying} options of ${SOURCES[form.source].label}.`,
			};
		return {
			blocked: true,
			text: histories.isLoading
				? "Reading which option days are stored…"
				: (histories.error?.message ??
					`No ${underlying} option is stored between ${period.start} and ${period.end}.`),
		};
	};
	const data = result.data;

	return (
		<div className="flex flex-col gap-4">
			<p className="text-2xs text-ink-secondary">
				On <span className="font-mono">universe all</span> a script holds the
				Strategy section's tickers (
				<span className="font-mono">{view.tickers.join(" ")}</span>), on{" "}
				<span className="font-mono">universe sp500_members</span> the S&amp;P
				500 members of each day. The tickers and the bootstrap settings are set
				in the Strategy section. With an{" "}
				<span className="font-mono">underlying</span> line in place of the
				universe, a script trades listed options, on the days their history
				covers.
			</p>
			<PeriodFields
				period={period}
				bounds={bounds}
				problem={problem}
				onChange={changePeriod}
				ran={asked?.period ?? null}
				running={busy}
				onRunAgain={runAgain}
			/>
			<StrategyChat
				onRun={run}
				runsOn={runsOn}
				running={busy}
				blocked={problem !== null}
				period={period}
				bounds={bounds}
				failure={
					(asked?.kind === "options"
						? options.failure
						: result.error?.message) ?? null
				}
				onPeriod={changePeriod}
			/>
			{asked?.kind === "options" ? (
				<OptionsOutcome run={options} />
			) : result.error ? (
				<ErrorState error={result.error} onRetry={() => result.refetch()} />
			) : result.isFetching && !data ? (
				<ChartSkeleton />
			) : (
				data && asked && <ScriptResults data={data} period={asked.period} />
			)}
		</div>
	);
}
