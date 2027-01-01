import { QueryClientProvider } from "@tanstack/react-query";
import { render, screen, waitFor, within } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { http, HttpResponse } from "msw";
import { afterEach, describe, expect, it } from "vitest";
import { makeQueryClient } from "@/shared/api";
import { SessionProvider } from "@/shared/session";
import fixture from "@/shared/test/backtest-options.fixture.json";
import { server } from "@/shared/test/msw-server";
import { TooltipProvider } from "@/shared/ui";
import { OUTSIDE_FAMILY } from "../family/useResearchFamily";
import { HISTORIES, optionHistory } from "../options/optionHistory.test-utils";
import { useOptionsRun } from "../options/useOptionsRun";
import { DEFAULT_VIEW } from "../state";
import { PROPOSAL, runs, SCRIPT } from "./optionScripts.test-utils";
import { ScriptSection } from "./ScriptSection";

/**
 * A script over options in the Script section (issue 1079): several questions
 * answered in one message, a run on the days stored, and a refusal or a
 * failure the assistant is told of.
 */

afterEach(() => server.resetHandlers());

function Page() {
	return (
		<ScriptSection
			view={DEFAULT_VIEW}
			first="1993-01-29"
			last="2026-12-15"
			family={OUTSIDE_FAMILY}
			options={useOptionsRun()}
			onPeriod={() => {}}
		/>
	);
}

/** The assistant's replies in turn; what it was sent is returned. */
function assistant(...replies: object[][]) {
	const sent: { role: string; content: string }[][] = [];
	server.use(
		http.post("*/api/assistant/strategy/chat", async ({ request }) => {
			const body = (await request.json()) as { messages: (typeof sent)[0] };
			sent.push(body.messages);
			const events = [...replies[sent.length - 1]!, { type: "done" }];
			return new HttpResponse(
				events.map((e) => `data: ${JSON.stringify(e)}\n\n`).join(""),
				{ headers: { "Content-Type": "text/event-stream" } },
			);
		}),
	);
	render(
		<QueryClientProvider client={makeQueryClient()}>
			<SessionProvider>
				<TooltipProvider delayDuration={0}>
					<Page />
				</TooltipProvider>
			</SessionProvider>
		</QueryClientProvider>,
	);
	const box = screen.getByLabelText("Message to the strategy assistant");
	return { sent, say: (text: string) => userEvent.type(box, `${text}{Enter}`) };
}

describe("a script over options", () => {
	it("asks everything at once, then runs on the days stored", async () => {
		server.use(optionHistory());
		const asked = runs({ status: "done", options: fixture });
		const { sent, say } = assistant(
			[
				{
					type: "question",
					questions: [
						{
							question: "Which strike?",
							options: ["At the money", "1% above"],
						},
						{ question: "Which fill?", options: ["The middle", "The bid"] },
					],
				},
			],
			[PROPOSAL],
		);
		await say("A covered call on MSFT");
		const strike = await screen.findByRole("group", { name: "Which strike?" });
		const send = screen.getByRole("button", { name: "Send the answers" });
		expect(send).toBeDisabled();
		await userEvent.click(within(strike).getByText("1% above"));
		const fill = screen.getByRole("group", { name: "Which fill?" });
		await userEvent.click(within(fill).getByText("You choose"));
		await userEvent.click(send);
		expect(sent[1]!.at(-1)!.content).toBe("1. 1% above\n2. You choose");

		// The page's period starts in 2008, the MSFT chains in June 2023.
		expect(
			await screen.findByText(/Runs from 2023-06-01 to 2026-12-15/),
		).toBeInTheDocument();
		await userEvent.click(
			screen.getByLabelText("The read-back says what I mean"),
		);
		await userEvent.click(screen.getByRole("button", { name: "Run" }));
		expect(await screen.findByText(/Final equity/)).toBeInTheDocument();
		expect(asked).toHaveLength(1);
		expect(asked[0]).toMatchObject({
			script: SCRIPT,
			root: "MSFT",
			source: "thetadata",
			start: "2023-06-01",
			end: "2026-12-15",
		});
	});

	it("cannot run on a root that is not stored, and says so", async () => {
		server.use(optionHistory(HISTORIES.filter((h) => h.root !== "MSFT")));
		const { say } = assistant([PROPOSAL]);
		await say("A covered call on MSFT");
		expect(
			await screen.findByText(/No MSFT option is stored/),
		).toBeInTheDocument();
		await userEvent.click(
			screen.getByLabelText("The read-back says what I mean"),
		);
		expect(screen.getByRole("button", { name: "Run" })).toBeDisabled();
	});

	it("tells the assistant why a draft was refused, then why a run failed", async () => {
		server.use(optionHistory());
		runs({ status: "failed", error: "No MSFT close on 2024-01-02." });
		const refused = {
			...PROPOSAL,
			valid: false,
			read_back: null,
			errors: [{ line: 2, column: 1, message: "MSFT has no history" }],
		};
		const { sent, say } = assistant(
			[{ type: "delta", text: "A draft." }, refused],
			[{ type: "delta", text: "Another." }, PROPOSAL],
			[{ type: "delta", text: "It failed for lack of a close." }],
		);
		await say("A covered call on MSFT");
		await screen.findByText(/MSFT has no history/);
		await say("Why?");
		await waitFor(() => expect(sent).toHaveLength(2));
		expect(sent[1]![1]!.content).toBe(
			"A draft.\n[The page refused this draft]\nline 2, column 1: MSFT has no history",
		);
		await userEvent.click(
			await screen.findByLabelText("The read-back says what I mean"),
		);
		await waitFor(() =>
			expect(screen.getByRole("button", { name: "Run" })).toBeEnabled(),
		);
		await userEvent.click(screen.getByRole("button", { name: "Run" }));
		await screen.findByText("No MSFT close on 2024-01-02.");
		await say("Sum up what went wrong");
		await screen.findByText("It failed for lack of a close.");
		expect(sent[2]!.at(-2)!.content).toBe(
			"Another.\n[The run of this script failed]\nNo MSFT close on 2024-01-02.",
		);
	});
});
