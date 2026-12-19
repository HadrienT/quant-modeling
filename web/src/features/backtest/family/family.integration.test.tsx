import { QueryClientProvider } from "@tanstack/react-query";
import { render, screen, waitFor, within } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { afterEach, beforeEach, describe, expect, it } from "vitest";
import {
	makeQueryClient,
	setAuthToken,
	useBacktestStrategy,
	useRunBacktestStrategy,
} from "@/shared/api";
import { __TOKEN_KEY, SessionProvider } from "@/shared/session";
import { server } from "@/shared/test/msw-server";
import { TooltipProvider } from "@/shared/ui";
import { DEFAULT_VIEW, strategyRequest } from "../state";
import { ledger } from "./familyApi.test-utils";
import { FamilyPanel } from "./FamilyPanel";
import { TrialStatus } from "./TrialStatus";
import { useResearchFamily } from "./useResearchFamily";

/**
 * The research family of the backtest page (issue 736): a signed-in account
 * runs in its default family, opened by the API, or in one it opened and
 * picked; a closed default is replaced; a visitor runs outside any family.
 * The API is a small in-memory ledger: what is checked is the `?family=` each
 * run carries, that only an explicit run is recorded (issue 764), and what
 * the panel shows.
 */

function Page() {
	const choice = useResearchFamily();
	const request = strategyRequest(DEFAULT_VIEW, "2024-12-31");
	const shown = useBacktestStrategy(choice.ready ? request : null, choice.id);
	const run = useRunBacktestStrategy(choice.id);
	return (
		<>
			<FamilyPanel choice={choice} />
			<TrialStatus run={shown.data?.family} />
			<button type="button" onClick={() => run(request)}>
				Run
			</button>
		</>
	);
}

function wrap() {
	return render(
		<QueryClientProvider client={makeQueryClient()}>
			<SessionProvider>
				<TooltipProvider delayDuration={0}>
					<Page />
				</TooltipProvider>
			</SessionProvider>
		</QueryClientProvider>,
	);
}

afterEach(() => {
	server.resetHandlers();
	localStorage.clear();
	setAuthToken(null);
});

describe("research family, visitor", () => {
	it("runs outside any family and shows no family block", async () => {
		const api = ledger();
		wrap();
		await waitFor(() => expect(api.runs).toEqual([null]));
		expect(api.shown).toEqual([]);
		expect(
			screen.queryByRole("region", { name: "Research family" }),
		).toBeNull();
		expect(api.opened).toBe(0);
	});
});

describe("research family, signed in", () => {
	// The session's provider hands the token to the client in an effect,
	// after this test's queries start: hand it first, as the router's
	// asynchronous first render does in the app.
	beforeEach(() => {
		localStorage.setItem(__TOKEN_KEY, "mock.jwt.token");
		setAuthToken("mock.jwt.token");
	});

	it("records in the default family what is run, not what is shown", async () => {
		const api = ledger();
		const user = userEvent.setup();
		wrap();
		const select = await screen.findByLabelText("Runs are recorded in");
		expect(select).toHaveValue("f1");
		expect(
			within(select).getByRole("option", { name: "Default family (default)" }),
		).toBeInTheDocument();
		// The page load shows the run and writes nothing.
		expect(await screen.findByText(/Not recorded/)).toBeInTheDocument();
		expect(api.shown).toEqual(["f1"]);
		expect(api.runs).toEqual([]);
		expect(screen.getByText("0 trials · 0 failed")).toBeInTheDocument();

		await user.click(screen.getByRole("button", { name: "Run" }));
		await waitFor(() => expect(api.runs).toEqual(["f1"]));
		expect(await screen.findByText(/Recorded as trial/)).toBeInTheDocument();
		expect(api.shown).toEqual(["f1"]); // not fetched again beside the run
		// The run moved the family's count: the panel reads it again.
		expect(await screen.findByText("1 trials · 0 failed")).toBeInTheDocument();
		expect(api.opened).toBe(1);
	});

	it("opens a family, runs in it, and shows its trials", async () => {
		const api = ledger();
		const user = userEvent.setup();
		wrap();
		await screen.findByLabelText("Runs are recorded in");
		await user.click(screen.getByRole("button", { name: "New family" }));
		await user.type(screen.getByLabelText("Name"), "Momentum");
		await user.type(
			screen.getByLabelText("Research question"),
			"Does 12-1 pay?",
		);
		await user.click(screen.getByRole("button", { name: "Open family" }));
		await waitFor(() =>
			expect(screen.getByLabelText("Runs are recorded in")).toHaveValue("f2"),
		);
		// The switch shows the run against the new family, and records nothing.
		await waitFor(() => expect(api.shown).toEqual(["f1", "f2"]));
		expect(api.runs).toEqual([]);
		expect(screen.getByText(/Does 12-1 pay\?/)).toBeInTheDocument();

		await user.click(screen.getByRole("button", { name: "Trials" }));
		expect(
			await screen.findByText("Row 2 failed: No price for ZZZ."),
		).toBeInTheDocument();
		expect(screen.getAllByText("aaaaaaaaaaaa")).toHaveLength(2);
		// The script's fingerprint does not name the assets (issue 765).
		expect(screen.getAllByText("GLD SPY")).toHaveLength(2);
	});

	it("replaces a closed default with a new one, and keeps the closed one", async () => {
		const api = ledger();
		const user = userEvent.setup();
		wrap();
		await screen.findByLabelText("Runs are recorded in");
		await user.click(screen.getByRole("button", { name: "Close" }));
		await user.type(screen.getByLabelText("Reason"), "answered");
		await user.click(screen.getByRole("button", { name: "Close family" }));
		await waitFor(() =>
			expect(screen.getByLabelText("Runs are recorded in")).toHaveValue("f2"),
		);
		// The switch shows the run against the new family, and records nothing.
		await waitFor(() => expect(api.shown).toEqual(["f1", "f2"]));
		expect(api.runs).toEqual([]);
		expect(screen.getByText("Closed families (1)")).toBeInTheDocument();
		expect(screen.getByText(/answered/)).toBeInTheDocument();
	});
});
