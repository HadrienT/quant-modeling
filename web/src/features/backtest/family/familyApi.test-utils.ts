import { http, HttpResponse } from "msw";
import type { LedgerTrial, ResearchFamily } from "@/shared/api";
import fixtures from "@/shared/test/backtest.fixtures.json";
import { server } from "@/shared/test/msw-server";

/**
 * A small in-memory trial ledger behind MSW for the research family tests
 * (issue 736): families, the default pointer the API keeps per account, and
 * the `?family=` of every strategy run, recorded (`runs`) or only shown with
 * `record=false` (`shown`, issue 764).
 */

function family(id: string, name: string, extra: Partial<ResearchFamily> = {}) {
	return {
		id,
		name,
		question: "",
		created_at: "2026-12-17T10:00:00+00:00",
		closed: false,
		closed_at: null,
		close_reason: null,
		trials: 0,
		failed: 0,
		default: false,
		...extra,
	} satisfies ResearchFamily;
}

/** The API's ledger: families, the default pointer, the runs' `?family=`. */
export function ledger() {
	const state = {
		families: [] as ResearchFamily[],
		defaultId: null as string | null,
		runs: [] as (string | null)[],
		shown: [] as (string | null)[],
		opened: 0,
	};
	const mark = (f: ResearchFamily) => ({
		...f,
		default: f.id === state.defaultId,
	});
	const open = (name: string, question = "") => {
		state.opened += 1;
		const f = family(`f${state.opened}`, name, { question });
		state.families.push(f);
		return f;
	};
	server.use(
		http.post("*/api/backtest/families/default", () => {
			const current = state.families.find((f) => f.id === state.defaultId);
			if (!current || current.closed)
				state.defaultId = open("Default family").id;
			return HttpResponse.json(
				mark(state.families.find((f) => f.id === state.defaultId)!),
			);
		}),
		http.get("*/api/backtest/families", () =>
			HttpResponse.json(state.families.map(mark)),
		),
		http.post("*/api/backtest/families", async ({ request }) => {
			const body = (await request.json()) as { name: string; question: string };
			return HttpResponse.json(mark(open(body.name, body.question)), {
				status: 201,
			});
		}),
		http.post(
			"*/api/backtest/families/:id/close",
			async ({ params, request }) => {
				const body = (await request.json()) as { reason: string };
				const f = state.families.find((x) => x.id === params.id)!;
				Object.assign(f, {
					closed: true,
					closed_at: "2026-12-17T11:00:00+00:00",
					close_reason: body.reason,
				});
				return HttpResponse.json(mark(f));
			},
		),
		http.get("*/api/backtest/families/:id/trials", () =>
			HttpResponse.json([
				{
					id: 1,
					kind: "strategy",
					status: "completed",
					strategy_fingerprint: "a".repeat(64),
					tickers: ["GLD", "SPY"],
					trial_fingerprint: "b".repeat(64),
					script: "",
					request_hash: "h".repeat(64),
					window_start: "2020-01-02",
					window_end: "2024-12-31",
					series_digest: "d".repeat(64),
					error: null,
					created_at: "2026-12-17T10:01:00+00:00",
					row_hash: "r".repeat(64),
				},
				{
					id: 2,
					kind: "strategy",
					status: "failed",
					strategy_fingerprint: "a".repeat(64),
					tickers: ["GLD", "SPY"],
					trial_fingerprint: "b".repeat(64),
					script: "",
					request_hash: "g".repeat(64),
					window_start: "2020-01-02",
					window_end: "2024-12-31",
					series_digest: null,
					error: "No price for ZZZ.",
					created_at: "2026-12-17T10:02:00+00:00",
					row_hash: "s".repeat(64),
				},
			] satisfies LedgerTrial[]),
		),
		http.post("*/api/backtest/strategy", ({ request }) => {
			const query = new URL(request.url).searchParams;
			const id = query.get("family");
			const added = query.get("record") !== "false";
			(added ? state.runs : state.shown).push(id);
			const f = state.families.find((x) => x.id === id);
			if (f && added) f.trials += 1;
			return HttpResponse.json({
				...fixtures.strategy,
				family: f && {
					family_id: f.id,
					family_name: f.name,
					trial_ids: added ? [f.trials] : [],
					recorded: f.trials,
					failed: f.failed,
					added,
				},
			});
		}),
	);
	return state;
}
