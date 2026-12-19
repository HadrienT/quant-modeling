import { QueryClientProvider } from "@tanstack/react-query";
import type * as RouterModule from "@tanstack/react-router";
import { render, screen, waitFor } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { http, HttpResponse } from "msw";
import { type ReactNode, useState } from "react";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { makeQueryClient, setAuthToken } from "@/shared/api";
import { __TOKEN_KEY, SessionProvider } from "@/shared/session";
import report from "@/shared/test/backtest-report.fixture.json";
import fixtures from "@/shared/test/backtest.fixtures.json";
import { server } from "@/shared/test/msw-server";
import { TooltipProvider } from "@/shared/ui";
import BacktestPage from "./BacktestPage";
import { ledger } from "./family/familyApi.test-utils";

/**
 * What the whole page writes to the trial ledger (issue 764): a load, a tab,
 * the Full report and a family switch write no trial; Run backtest and the
 * Overfitting tab's button do, once each.
 */

type Search = Record<string, unknown>;
const router = vi.hoisted(() => ({
	search: {} as Search,
	set: (_: Search) => {},
}));
vi.mock("@tanstack/react-router", async (original) => ({
	...(await original<typeof RouterModule>()),
	Link: ({ children }: { children: ReactNode }) => <span>{children}</span>,
	useSearch: () => router.search,
	useNavigate:
		() =>
		({ search }: { search: (prev: Search) => Search }) =>
			router.set(search(router.search)),
}));

function Router() {
	const [search, setSearch] = useState<Search>(router.search);
	router.search = search;
	router.set = setSearch;
	return <BacktestPage />;
}

beforeEach(() => {
	localStorage.setItem(__TOKEN_KEY, "mock.jwt.token");
	setAuthToken("mock.jwt.token");
});

afterEach(() => {
	server.resetHandlers();
	localStorage.clear();
	setAuthToken(null);
});

function open(tab: string) {
	const api = ledger();
	const grids: (string | null)[] = [];
	const reports: (string | null)[] = [];
	const record = (url: string) => {
		const q = new URL(url).searchParams;
		return `${q.get("family")} ${q.get("record") ?? "true"}`;
	};
	server.use(
		http.get("*/api/backtest/universe", () =>
			HttpResponse.json({ ...fixtures.universe, report_available: true }),
		),
		http.post("*/api/backtest/validation", ({ request }) => {
			grids.push(record(request.url));
			return HttpResponse.json(fixtures.validation);
		}),
		http.post("*/api/backtest/report", ({ request }) => {
			reports.push(record(request.url));
			return HttpResponse.json(report);
		}),
	);
	router.search = { tab };
	render(
		<QueryClientProvider client={makeQueryClient()}>
			<SessionProvider>
				<TooltipProvider delayDuration={0}>
					<Router />
				</TooltipProvider>
			</SessionProvider>
		</QueryClientProvider>,
	);
	return { api, grids, reports };
}

describe("what the backtest page records", () => {
	it("records Run backtest once, and reads the report again after it", async () => {
		const { api, reports } = open("report");
		const user = userEvent.setup();
		expect(
			await screen.findByText(/its report is made outside the family/),
		).toBeInTheDocument();
		expect(reports).toEqual(["f1 false"]);
		expect(api.shown).toEqual(["f1"]);
		expect(api.runs).toEqual([]);

		// Another configuration: the run and the move to its URL are one fetch.
		const cost = screen.getByLabelText("Cost of a trade");
		await user.clear(cost);
		await user.type(cost, "25");
		await user.click(screen.getByRole("button", { name: /run backtest/i }));
		expect(await screen.findByText(/Recorded as trial/)).toBeInTheDocument();
		expect(api.runs).toEqual(["f1"]);
		expect(api.shown).toEqual(["f1"]);
		// The report never records, whenever it is read.
		await waitFor(() => expect(reports.length).toBeGreaterThan(1));
		expect(new Set(reports)).toEqual(new Set(["f1 false"]));
	});

	it("runs the grid on its button, not when the tab opens or the family changes", async () => {
		const { api, grids } = open("validation");
		const user = userEvent.setup();
		const button = await screen.findByRole("button", {
			name: "Run the overfitting tests",
		});
		expect(grids).toEqual([]);
		await user.click(button);
		expect(
			await screen.findByText(/it has no standard error/),
		).toBeInTheDocument();
		expect(grids).toEqual(["f1 true"]);

		await user.click(screen.getByRole("button", { name: "New family" }));
		await user.type(screen.getByLabelText("Name"), "Momentum");
		await user.click(screen.getByRole("button", { name: "Open family" }));
		expect(
			await screen.findByRole("button", { name: "Run the overfitting tests" }),
		).toBeInTheDocument();
		await waitFor(() => expect(api.shown).toEqual(["f1", "f2"]));
		expect(grids).toEqual(["f1 true"]);
		expect(api.runs).toEqual([]);
	});
});
