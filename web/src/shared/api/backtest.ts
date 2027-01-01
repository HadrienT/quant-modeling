import {
	keepPreviousData,
	type QueryClient,
	useMutation,
	useQuery,
	useQueryClient,
} from "@tanstack/react-query";
import { api } from "./client";
import type { ApiError } from "./errors";
import { longCall as call } from "./longCall";
import { queryKeys } from "./queryKeys";
import type {
	BacktestHedgingRequest,
	BacktestOptionsRequest,
	BacktestPromotion,
	BacktestRiskModelRequest,
	BacktestScript,
	BacktestScriptRequest,
	BacktestTask,
	BacktestStrategy,
	BacktestStrategyReport,
	BacktestStrategyRequest,
	BacktestUniverse,
	BacktestValidation,
	BacktestValidationRequest,
	OptionHistory,
} from "./types";

/**
 * The backtest page (api/app/routers/backtest.py). A run is a function of its
 * request (the seed of the bootstrap is part of it) on data that changes once
 * a day: a request is its own key, a result stays fresh for the session, and
 * nothing is retried, since a refusal of the engine is an answer.
 *
 * The strategy, script, report, validation and options runs take the research family
 * they are made in (`family`, issue 736; null: outside any family, as a
 * visitor's run), which is part of the key.
 *
 * A run is a trial of the family only when the user asked for it (issue 764).
 * What a page load, a family switch or a tab shows (`useBacktestStrategy`,
 * `useBacktestReport`) goes with `record=false` and writes nothing; what
 * records is `useRunBacktestStrategy`, `useBacktestScript` (its request is
 * set by a click), the `refetch` of `useBacktestValidation` and
 * `useStartOptions`, whose trial is written when its task ends.
 */

/** `?family=` when the run is made in a research family: a trial of it. */
function inFamily(family: string | null) {
	return family ? { family } : {};
}

/** A run shown against a family's ledger without becoming a trial. */
function readFamily(family: string | null) {
	return family ? { family, record: false } : {};
}

/** After a trial in a family, failed ones included: its counts moved, and so
 * did the N of its reports, which are read again (they write nothing). */
function readAgain(client: QueryClient) {
	void client.invalidateQueries({ queryKey: queryKeys.backtest.families() });
	void client.invalidateQueries({ queryKey: queryKeys.backtest.reports() });
}

function useRecorded(family: string | null) {
	const client = useQueryClient();
	return async <T>(run: () => Promise<T>): Promise<T> => {
		try {
			return await run();
		} finally {
			if (family) readAgain(client);
		}
	};
}

/** What can be backtested, and the build of the engine that runs it. */
export function useBacktestUniverse() {
	return useQuery<BacktestUniverse, ApiError>({
		queryKey: queryKeys.backtest.universe(),
		staleTime: Infinity,
		queryFn: ({ signal }) =>
			call<BacktestUniverse>(signal, (s) =>
				api.GET("/api/backtest/universe", { signal: s }),
			),
	});
}

function postStrategy(
	body: BacktestStrategyRequest,
	query: { family?: string; record?: boolean },
	signal?: AbortSignal,
) {
	return call<BacktestStrategy>(signal, (s) =>
		api.POST("/api/backtest/strategy", {
			params: { query },
			body,
			signal: s,
		}),
	);
}

/** A strategy with its comparison points, metrics and intervals (null:
 * the universe, which gives the last day of data, is not loaded yet). Shown,
 * not recorded. */
export function useBacktestStrategy(
	request: BacktestStrategyRequest | null,
	family: string | null = null,
) {
	return useQuery<BacktestStrategy, ApiError>({
		queryKey: queryKeys.backtest.strategy(request, family),
		enabled: request != null,
		staleTime: Infinity,
		retry: false,
		placeholderData: keepPreviousData,
		queryFn: ({ signal }) =>
			postStrategy(
				request as BacktestStrategyRequest,
				readFamily(family),
				signal,
			),
	});
}

/** Run a strategy as a trial of the family: the explicit act the ledger
 * counts. The result lands where `useBacktestStrategy` reads it, in flight
 * included, so a page that moves to this request does not run it twice. Its
 * failure is that query's error. */
export function useRunBacktestStrategy(family: string | null) {
	const client = useQueryClient();
	const recorded = useRecorded(family);
	return (request: BacktestStrategyRequest) => {
		const queryKey = queryKeys.backtest.strategy(request, family);
		const run = () =>
			client.fetchQuery<BacktestStrategy, ApiError>({
				queryKey,
				staleTime: 0,
				retry: false,
				// No signal: leaving the page does not take the trial back.
				queryFn: () => recorded(() => postStrategy(request, inFamily(family))),
			});
		// A fetch in flight for this key would be joined, not replaced, and
		// the run would not be recorded.
		const started = client.isFetching({ queryKey, exact: true })
			? client.cancelQueries({ queryKey, exact: true }).then(run)
			: run();
		started.catch(() => {});
	};
}

/** A strategy script the user confirmed, run with the strategy route's
 * comparison points (issue 622; null: not run yet). */
export function useBacktestScript(
	request: BacktestScriptRequest | null,
	family: string | null = null,
) {
	const recorded = useRecorded(family);
	return useQuery<BacktestScript, ApiError>({
		queryKey: queryKeys.backtest.script(request, family),
		enabled: request != null,
		staleTime: Infinity,
		retry: false,
		queryFn: ({ signal }) =>
			recorded(() =>
				call<BacktestScript>(signal, (s) =>
					api.POST("/api/backtest/script", {
						params: { query: inFamily(family) },
						body: request as BacktestScriptRequest,
						signal: s,
					}),
				),
			),
	});
}

/** The strategy report of the same request (quant-backtest B14; null: not
 * asked for), on every trial of the family when the request is one of them.
 * Shown, not recorded. An engine without it answers 501, `report_unavailable`. */
export function useBacktestReport(
	request: BacktestStrategyRequest | null,
	family: string | null = null,
) {
	return useQuery<BacktestStrategyReport, ApiError>({
		queryKey: queryKeys.backtest.report(request, family),
		enabled: request != null,
		staleTime: Infinity,
		retry: false,
		placeholderData: keepPreviousData,
		queryFn: ({ signal }) =>
			call<BacktestStrategyReport>(signal, (s) =>
				api.POST("/api/backtest/report", {
					params: { query: readFamily(family) },
					body: request as BacktestStrategyRequest,
					signal: s,
				}),
			),
	});
}

/** A grid of configurations against overfitting (null: not asked for). In a
 * family every configuration is a trial: it runs on `refetch` only, never by
 * being shown. */
export function useBacktestValidation(
	request: BacktestValidationRequest | null,
	family: string | null = null,
) {
	const recorded = useRecorded(family);
	return useQuery<BacktestValidation, ApiError>({
		queryKey: queryKeys.backtest.validation(request, family),
		enabled: request != null && family == null,
		staleTime: Infinity,
		retry: false,
		// In a family, the last grid of another one would pass for this one's.
		placeholderData: family == null ? keepPreviousData : undefined,
		queryFn: ({ signal }) =>
			recorded(() =>
				call<BacktestValidation>(signal, (s) =>
					api.POST("/api/backtest/validation", {
						params: { query: inFamily(family) },
						body: request as BacktestValidationRequest,
						signal: s,
					}),
				),
			),
	});
}

/** Start a hedging backtest: a task, whose id comes back at once (a Heston
 * world takes minutes). */
export function useStartHedging() {
	return useMutation<BacktestTask, ApiError, BacktestHedgingRequest>({
		mutationFn: (body) =>
			call<BacktestTask>(undefined, (s) =>
				api.POST("/api/backtest/hedging", { body, signal: s }),
			),
	});
}

/** What an option strategy can run on: the roots whose chains are stored, and
 * the days each source has. */
export function useOptionHistory() {
	return useQuery<OptionHistory[], ApiError>({
		queryKey: queryKeys.backtest.optionHistory(),
		staleTime: 3_600_000,
		retry: false,
		queryFn: ({ signal }) =>
			call<OptionHistory[]>(signal, (s) =>
				api.GET("/api/backtest/options/history", { signal: s }),
			),
	});
}

/** Starts a strategy over listed options on their history (B18): a task, like
 * the hedging tab's. In a family it is a trial, recorded when the task ends
 * (issue 1045): follow it with the same family. */
export function useStartOptions() {
	return useMutation<
		BacktestTask,
		ApiError,
		{ request: BacktestOptionsRequest; family: string | null }
	>({
		mutationFn: ({ request, family }) =>
			call<BacktestTask>(undefined, (s) =>
				api.POST("/api/backtest/options", {
					params: { query: inFamily(family) },
					body: request,
					signal: s,
				}),
			),
	});
}

/** Starts the same option strategy from each day of one of its cycles: a task,
 * and no trial of a family, since nothing is chosen among the starts. */
export function useStartOptionStarts() {
	return useMutation<BacktestTask, ApiError, BacktestOptionsRequest>({
		mutationFn: (body) =>
			call<BacktestTask>(undefined, (s) =>
				api.POST("/api/backtest/options/starts", { body, signal: s }),
			),
	});
}

/** A task's progress, polled every second while it is queued or running,
 * then its result (null: no task). `family`: where its end adds a trial,
 * whose counts are then read again. */
export function useBacktestTask(
	id: string | null,
	family: string | null = null,
) {
	const client = useQueryClient();
	return useQuery<BacktestTask, ApiError>({
		queryKey: queryKeys.backtest.task(id),
		enabled: id != null,
		retry: false,
		refetchInterval: (q) => {
			const status = q.state.data?.status;
			return status === "queued" || status === "running" ? 1000 : false;
		},
		queryFn: async ({ signal }) => {
			const task = await call<BacktestTask>(signal, (s) =>
				api.GET("/api/backtest/tasks/{task_id}", {
					params: { path: { task_id: id as string } },
					signal: s,
				}),
			);
			if (family && !["queued", "running"].includes(task.status))
				readAgain(client);
			return task;
		},
	});
}

/** Cancel a task: a queued one never starts, a running one stops at the
 * engine's next progress report. */
export function useCancelBacktestTask() {
	return useMutation<BacktestTask, ApiError, string>({
		mutationFn: (id) =>
			call<BacktestTask>(undefined, (s) =>
				api.DELETE("/api/backtest/tasks/{task_id}", {
					params: { path: { task_id: id } },
					signal: s,
				}),
			),
	});
}

/** Start the backtest of a portfolio's VaR: a task (its first run revalues
 * the portfolio's derivatives on every day of two years). */
export function useStartRiskModel() {
	return useMutation<BacktestTask, ApiError, BacktestRiskModelRequest>({
		mutationFn: (body) =>
			call<BacktestTask>(undefined, (s) =>
				api.POST("/api/backtest/risk-model", { body, signal: s }),
			),
	});
}

/** Promote a report of a research family to quant-trading (ADR-012): the
 * trial it is the report of and the last ledger row it counted; the server runs the report again on the family's ledger, checks the criteria
 * and returns the package to download, or the checks that refuse it. A
 * mutation: it is asked for, never run on its own. */
export function usePromoteStrategy() {
	return useMutation<
		BacktestPromotion,
		ApiError,
		{ familyId: string; trialId: number; upTo: number }
	>({
		mutationFn: ({ familyId, trialId, upTo }) =>
			call<BacktestPromotion>(undefined, (s) =>
				api.POST(
					"/api/backtest/families/{family_id}/trials/{trial_id}/promotion",
					{
						params: {
							path: { family_id: familyId, trial_id: trialId },
							query: { up_to: upTo },
						},
						signal: s,
					},
				),
			),
	});
}
