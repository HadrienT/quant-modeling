import {
	RouterProvider,
	createMemoryHistory,
	createRootRoute,
	createRoute,
	createRouter,
} from "@tanstack/react-router";
import { QueryClientProvider } from "@tanstack/react-query";
import { render, screen, within } from "@testing-library/react";
import { HttpResponse, http } from "msw";
import { afterEach, describe, expect, it } from "vitest";
import { type PaperPortfolios, makeQueryClient } from "@/shared/api";
import { SessionProvider, __TOKEN_KEY } from "@/shared/session";
import { server } from "@/shared/test/msw-server";
import { TooltipProvider } from "@/shared/ui";
import PaperPage from "./PaperPage";

const DATA: PaperPortfolios = {
	format: "quant-trading.portfolios.v1",
	written_at: "2027-01-06T14:55:00Z",
	marked_at: "2027-01-06T14:55:00Z",
	currency: "USD",
	trading_stopped: false,
	gaps: [],
	by_hand: {},
	portfolios: [
		{
			name: "trend",
			capital: 100_000,
			value: 100_500,
			day_start: 100_700,
			peak: 100_900,
			max_daily_loss: 1000,
			max_drawdown: 3000,
			positions: [{ contract: "FUT:MES", quantity: 2, mark: 6000.25 }],
			suspended: null,
			backtest: { checked_on: "2027-01-06", gap: "none", detail: "no gap" },
			closes: [
				{ date: "2027-01-04", value: 100_100 },
				{ date: "2027-01-05", value: 100_700 },
			],
		},
		{
			name: "carry",
			capital: 50_000,
			value: null,
			day_start: 50_000,
			peak: null,
			max_daily_loss: 500,
			max_drawdown: 1500,
			positions: [{ contract: "FUT:MES", quantity: -1, mark: null }],
			suspended: "carry is suspended: loss limit",
			backtest: null,
			closes: [{ date: "2027-01-05", value: 50_000 }],
		},
	],
};

function renderPage() {
	const root = createRootRoute();
	const page = createRoute({
		getParentRoute: () => root,
		path: "/paper",
		component: PaperPage,
	});
	const router = createRouter({
		routeTree: root.addChildren([page]),
		history: createMemoryHistory({ initialEntries: ["/paper"] }),
	});
	render(
		<QueryClientProvider client={makeQueryClient()}>
			<SessionProvider>
				<TooltipProvider>
					<RouterProvider router={router as never} />
				</TooltipProvider>
			</SessionProvider>
		</QueryClientProvider>,
	);
}

function serve(isAdmin: boolean, body: PaperPortfolios | null = DATA) {
	localStorage.setItem(__TOKEN_KEY, "mock.jwt.token");
	const asked = { paper: 0 };
	server.use(
		http.get("*/api/auth/me", () =>
			HttpResponse.json({ username: "boss", is_admin: isAdmin }),
		),
		http.get("*/api/admin/paper", () => {
			asked.paper += 1;
			return body
				? HttpResponse.json(body)
				: HttpResponse.json(
						{ detail: "quant-trading has written no portfolio yet" },
						{ status: 503 },
					);
		}),
	);
	return asked;
}

describe("paper trading page", () => {
	afterEach(() => localStorage.clear());

	it("shows each strategy, its profit and its state", async () => {
		serve(true);
		renderPage();
		expect(await screen.findByText("+500.00")).toBeInTheDocument();
		expect(screen.getByText("+0.50 %")).toBeInTheDocument();
		expect(screen.getByText("trading")).toBeInTheDocument();
		expect(screen.getByText("stopped")).toBeInTheDocument();
		expect(screen.getByText("same positions")).toBeInTheDocument();
		const [first] = screen.getAllByRole("table", { name: "Positions" });
		expect(within(first!).getByText("+2")).toBeInTheDocument();
	});

	it("never shows a figure for a position without a price", async () => {
		serve(true);
		renderPage();
		expect(
			await screen.findByText("a position has no price"),
		).toBeInTheDocument();
	});

	it("says that nothing trades when the parts do not add up", async () => {
		serve(true, {
			...DATA,
			trading_stopped: true,
			gaps: ["FUT:MES: account 2"],
		});
		renderPage();
		const alerts = await screen.findAllByRole("alert");
		expect(alerts.map((a) => a.textContent).join(" ")).toMatch(
			/kill switch.*do not add up/,
		);
	});

	it("says why there is nothing to show", async () => {
		serve(true, null);
		renderPage();
		expect(
			await screen.findByText(/has written no portfolio yet/),
		).toBeInTheDocument();
	});

	it("asks nothing for an account that is not an administrator", async () => {
		const asked = serve(false);
		renderPage();
		expect(await screen.findByText("Administrators only")).toBeInTheDocument();
		expect(asked.paper).toBe(0);
	});
});
