import { QueryClientProvider } from "@tanstack/react-query";
import { render, screen, waitFor } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { http, HttpResponse } from "msw";
import { afterEach, describe, expect, it } from "vitest";
import { type BacktestStrategy, makeQueryClient } from "@/shared/api";
import { SessionProvider } from "@/shared/session";
import fixtures from "@/shared/test/backtest.fixtures.json";
import { server } from "@/shared/test/msw-server";
import { TooltipProvider } from "@/shared/ui";
import { DEFAULT_VIEW } from "../state";
import { OUTSIDE_FAMILY } from "../family/useResearchFamily";
import { ScriptSection } from "./ScriptSection";

/**
 * The strategy assistant (issue 622): a question is answered with one tap, a
 * script is shown with the engine's read-back, and nothing runs before the
 * user confirms that read-back.
 */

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

function wrap() {
	return render(
		<QueryClientProvider client={makeQueryClient()}>
			<SessionProvider>
				<TooltipProvider delayDuration={0}>
					<ScriptSection
						view={DEFAULT_VIEW}
						last="2026-12-15"
						family={OUTSIDE_FAMILY}
					/>
				</TooltipProvider>
			</SessionProvider>
		</QueryClientProvider>,
	);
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
								question: "Which universe?",
								options: ["The S&P 500 members", "Tickers I choose"],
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
