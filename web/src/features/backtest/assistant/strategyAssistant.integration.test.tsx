import { QueryClientProvider } from "@tanstack/react-query";
import { fireEvent, render, screen, waitFor } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { http, HttpResponse } from "msw";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { type BacktestStrategy, makeQueryClient } from "@/shared/api";
import { SessionProvider } from "@/shared/session";
import fixtures from "@/shared/test/backtest.fixtures.json";
import { server } from "@/shared/test/msw-server";
import { TooltipProvider } from "@/shared/ui";
import { DEFAULT_VIEW } from "../state";
import { OUTSIDE_FAMILY, type RunFamily } from "../family/useResearchFamily";
import { optionHistory } from "../options/optionHistory.test-utils";
import { useOptionsRun } from "../options/useOptionsRun";
import { ScriptSection } from "./ScriptSection";

/**
 * The strategy assistant (issue 622): a question is answered with one tap, a
 * script is shown with the engine's read-back, and nothing runs before the
 * user confirms that read-back.
 */

beforeEach(() => server.use(optionHistory()));
afterEach(() => server.resetHandlers());

const SCRIPT =
	'strategy "Momentum 12-1"\nuniverse sp500_members\nschedule rebalance monthly';
const READ_BACK =
	'Strategy "Momentum 12-1".\nUniverse: the members of "sp500_members" on each day.';

function sse(events: object[]) {
	const wire = events.map((e) => `data: ${JSON.stringify(e)}\n\n`).join("");
	return new HttpResponse(wire, {
		headers: { "Content-Type": "text/event-stream" },
	});
}

function wrap(first: RunFamily = OUTSIDE_FAMILY) {
	const client = makeQueryClient();
	const onPeriod = vi.fn();
	const Section = ({ family }: { family: RunFamily }) => (
		<ScriptSection
			view={DEFAULT_VIEW}
			first="1993-01-29"
			onPeriod={onPeriod}
			last="2026-12-15"
			family={family}
			options={useOptionsRun()}
		/>
	);
	const page = (family: RunFamily) => (
		<QueryClientProvider client={client}>
			<SessionProvider>
				<TooltipProvider delayDuration={0}>
					<Section family={family} />
				</TooltipProvider>
			</SessionProvider>
		</QueryClientProvider>
	);
	const { rerender } = render(page(first));
	return {
		onPeriod,
		switchTo: (family: RunFamily) => rerender(page(family)),
	};
}

describe("strategy assistant", () => {
	it("asks, then shows the read-back, and runs only once it is confirmed", async () => {
		const sent: { messages: { content: string }[] }[] = [];
		let runBody: Record<string, unknown> | null = null;
		server.use(
			http.post("*/api/assistant/strategy/chat", async ({ request }) => {
				sent.push((await request.json()) as (typeof sent)[number]);
				return sent.length === 1
					? sse([
							{ type: "delta", text: "```question\nWhich universe?\n```" },
							{
								type: "question",
								questions: [
									{
										question: "Which universe?",
										options: ["The S&P 500 members", "Tickers I choose"],
									},
								],
							},
							{ type: "done" },
						])
					: sse([
							{ type: "delta", text: "Done." },
							{
								type: "script",
								script: SCRIPT,
								valid: true,
								errors: [],
								read_back: READ_BACK,
								fingerprint: "a".repeat(64),
								warm_up: "12 months",
								universe: "sp500_members",
							},
							{ type: "done" },
						]);
			}),
			http.post("*/api/backtest/script", async ({ request }) => {
				runBody = (await request.json()) as Record<string, unknown>;
				const strategy = fixtures.strategy as unknown as BacktestStrategy;
				return HttpResponse.json({
					...strategy,
					script: SCRIPT,
					fingerprint: "a".repeat(64),
					canonical: "{}",
					read_back: READ_BACK,
					warm_up: "12 months",
					first_decision: null,
				});
			}),
		);
		const user = userEvent.setup();
		wrap();
		await user.type(
			screen.getByLabelText("Message to the strategy assistant"),
			"Buy momentum stocks{Enter}",
		);
		await user.click(
			await screen.findByRole("button", { name: "The S&P 500 members" }),
		);
		expect(sent[1]!.messages.at(-1)!.content).toBe("The S&P 500 members");

		expect(await screen.findByText(/members of "sp500_members"/)).toBeTruthy();
		// Said during the conversation too, not only on the empty panel.
		expect(screen.getByText(/You are talking to an AI/)).toBeTruthy();
		const run = screen.getByRole("button", { name: "Run" });
		expect(run).toHaveProperty("disabled", true);
		expect(runBody).toBeNull();

		await user.click(screen.getByLabelText("The read-back says what I mean"));
		await user.click(run);
		await waitFor(() => expect(runBody).not.toBeNull());
		expect(runBody!.script).toBe(SCRIPT);
		// On the S&P 500 the script takes no tickers; the window is the page's.
		expect(runBody!.tickers).toEqual([]);
		expect(runBody!.end).toBe("2026-12-15");
		expect(await screen.findByText(/Run of the script/)).toBeTruthy();
	});

	it("does not run the script again when the family changes (issue 764)", async () => {
		const runs: (string | null)[] = [];
		server.use(
			http.post("*/api/assistant/strategy/chat", () =>
				sse([
					{
						type: "script",
						script: SCRIPT,
						valid: true,
						errors: [],
						read_back: READ_BACK,
						fingerprint: "a".repeat(64),
						warm_up: "12 months",
						universe: "sp500_members",
					},
					{ type: "done" },
				]),
			),
			http.post("*/api/backtest/script", ({ request }) => {
				runs.push(new URL(request.url).searchParams.get("family"));
				return HttpResponse.json({
					...fixtures.strategy,
					script: SCRIPT,
					fingerprint: "a".repeat(64),
					canonical: "{}",
					read_back: READ_BACK,
					warm_up: "12 months",
					first_decision: null,
					family: {
						family_id: "f1",
						family_name: "Momentum",
						trial_ids: [3],
						recorded: 3,
						failed: 0,
						added: true,
					},
				});
			}),
		);
		const user = userEvent.setup();
		const { switchTo } = wrap({ id: "f1", ready: true });
		await user.type(
			screen.getByLabelText("Message to the strategy assistant"),
			"Buy momentum stocks{Enter}",
		);
		await user.click(
			await screen.findByLabelText("The read-back says what I mean"),
		);
		await user.click(screen.getByRole("button", { name: "Run" }));
		expect(await screen.findByText(/Recorded as trial/)).toBeInTheDocument();

		switchTo({ id: "f2", ready: true });
		// Still the run made in the first family, and said so.
		expect(screen.getByText(/Recorded as trial/)).toHaveTextContent("Momentum");
		expect(runs).toEqual(["f1"]);
	});

	it("runs the same script again on another period, typed or asked for", async () => {
		const runs: { start: string; end: string }[] = [];
		const chats: { period: unknown }[] = [];
		server.use(
			http.post("*/api/assistant/strategy/chat", async ({ request }) => {
				chats.push((await request.json()) as (typeof chats)[number]);
				return chats.length === 1
					? sse([
							{
								type: "script",
								script: SCRIPT,
								valid: true,
								errors: [],
								read_back: READ_BACK,
								fingerprint: "a".repeat(64),
								warm_up: "12 months",
								universe: "sp500_members",
							},
							{ type: "done" },
						])
					: sse([
							{ type: "period", start: "2020-01-01", end: null },
							{ type: "done" },
						]);
			}),
			http.post("*/api/backtest/script", async ({ request }) => {
				runs.push((await request.json()) as (typeof runs)[number]);
				return HttpResponse.json({
					...fixtures.strategy,
					script: SCRIPT,
					fingerprint: "a".repeat(64),
					canonical: "{}",
					read_back: READ_BACK,
					warm_up: "12 months",
					first_decision: null,
				});
			}),
		);
		const user = userEvent.setup();
		const { onPeriod } = wrap();
		const box = screen.getByLabelText("Message to the strategy assistant");
		await user.type(box, "Buy momentum stocks{Enter}");
		await user.click(
			await screen.findByLabelText("The read-back says what I mean"),
		);

		// A period that cannot be run blocks the run and is not kept.
		const start = screen.getByLabelText("Start");
		fireEvent.change(start, { target: { value: "1980-01-01" } });
		expect(screen.getByRole("alert")).toHaveTextContent("1993-01-29");
		expect(screen.getByRole("button", { name: "Run" })).toBeDisabled();
		expect(onPeriod).not.toHaveBeenCalled();

		fireEvent.change(start, { target: { value: "2015-01-02" } });
		await user.click(screen.getByRole("button", { name: "Run" }));
		expect(await screen.findByText(/2015-01-02 → 2026-12-15/)).toBeTruthy();
		expect(screen.queryByRole("button", { name: /Run again/ })).toBeNull();

		await user.type(box, "Only since 2020{Enter}");
		expect(await screen.findByText("2020-01-01 → 2026-12-15")).toBeTruthy();
		expect(start).toHaveValue("2020-01-01");
		expect(chats[1]!.period).toEqual({
			start: "2015-01-02",
			end: "2026-12-15",
			first: "1993-01-29",
			last: "2026-12-15",
		});
		// Nothing runs by itself: the run on screen is still the first one.
		expect(runs).toHaveLength(1);
		await user.click(screen.getByRole("button", { name: /Run again/ }));
		await waitFor(() => expect(runs).toHaveLength(2));
		expect(runs.map((r) => r.start)).toEqual(["2015-01-02", "2020-01-01"]);
		expect(onPeriod).toHaveBeenLastCalledWith({
			start: "2020-01-01",
			end: "2026-12-15",
		});
	});

	it("shows an invalid last draft with its located errors and no Run", async () => {
		server.use(
			http.post("*/api/assistant/strategy/chat", () =>
				sse([
					{
						type: "script",
						script: SCRIPT,
						valid: false,
						errors: [{ line: 3, column: 20, message: "no calendar montly" }],
						read_back: null,
						fingerprint: null,
						warm_up: null,
						universe: null,
					},
					{ type: "done" },
				]),
			),
		);
		const user = userEvent.setup();
		wrap();
		await user.type(
			screen.getByLabelText("Message to the strategy assistant"),
			"Something{Enter}",
		);
		expect(await screen.findByText("line 3, column 20")).toBeTruthy();
		expect(screen.queryByRole("button", { name: "Run" })).toBeNull();
	});
});
