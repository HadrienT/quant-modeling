import {
	RouterProvider,
	createMemoryHistory,
	createRootRoute,
	createRoute,
	createRouter,
} from "@tanstack/react-router";
import { QueryClientProvider } from "@tanstack/react-query";
import { render, screen, waitFor, within } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { HttpResponse, http } from "msw";
import { describe, expect, it } from "vitest";
import { type FrtbResponse, makeQueryClient } from "@/shared/api";
import { SessionProvider } from "@/shared/session";
import fixtures from "@/shared/test/frtb.fixtures.json";
import { server } from "@/shared/test/msw-server";
import { TooltipProvider } from "@/shared/ui";
import { usd } from "./format";
import FrtbPage from "./FrtbPage";

/**
 * The FRTB page against answers recorded from the API on the store of
 * api/tests/test_frtb_page.py (its market is made up): the total and its
 * three charges under each text, the texts side by side, and the figures that
 * change with the text alone.
 */

const desk = fixtures.desk as unknown as FrtbResponse;
const under = (rules: string) => desk.capital.find((c) => c.rules === rules)!;

function openAt(url: string) {
	const root = createRootRoute();
	const page = createRoute({
		getParentRoute: () => root,
		path: "/frtb",
		validateSearch: (s: Record<string, unknown>) => s,
		component: FrtbPage,
	});
	const router = createRouter({
		routeTree: root.addChildren([page]),
		history: createMemoryHistory({ initialEntries: [url] }),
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
	return router;
}

const row = (table: string, name: string) =>
	within(screen.getByRole("table", { name: table }))
		.getAllByRole("row")
		.find((r) => within(r).queryByText(name))!;

describe("the FRTB page", () => {
	it("shows the capital under each text, Basel first", async () => {
		openAt("/frtb");
		await screen.findByRole("table", { name: "Five rule sets" });
		const total = usd(under("BASEL").total);
		expect(screen.getAllByText(total)).toHaveLength(2); // headline and table
		for (const c of desk.capital)
			expect(row("Five rule sets", c.label)).toHaveTextContent(usd(c.total));
		expect(row("Five rule sets", "Basel")).toHaveAttribute("aria-current");
		expect(row("Five rule sets", "EU, relief")).toHaveTextContent("−8.7%");
	});

	it("changes the text without a new run, and keeps it in the link", async () => {
		const user = userEvent.setup();
		let runs = 0;
		server.use(
			http.post("*/api/frtb/capital", () => {
				runs += 1;
				return HttpResponse.json(desk);
			}),
		);
		const router = openAt("/frtb");
		const group = await screen.findByRole("group", { name: "Rule set" });
		await user.click(within(group).getByRole("button", { name: "US" }));
		expect(
			await screen.findByText(/were not compared with the figures of banks/),
		).toBeInTheDocument();
		expect(await screen.findByText(/From 01\/01\/2028/)).toBeInTheDocument();
		expect(row("Default risk", "Corporate")).toHaveTextContent(
			usd(under("US").default_risk),
		);
		expect(router.state.location.search).toEqual({ rules: "US" });
		expect(runs).toBe(1);
	});

	it("says which text was compared with banks", async () => {
		openAt("/frtb?rules=EU");
		expect(
			await screen.findByText(/were compared with the figures of real banks/),
		).toBeInTheDocument();
		// The panel says the same of every comparison with banks.
		const withBanks = fixtures.portfolios.checks.filter(
			(c) =>
				c.against.toLowerCase().includes("banks,") ||
				c.against.startsWith("The banks"),
		);
		expect(withBanks.map((c) => c.covers)).toEqual(
			Array(3).fill("EU, without the relief"),
		);
	});

	it("says the relief's multiplier where it applies", async () => {
		openAt("/frtb?rules=EU_RELIEF");
		expect(
			await screen.findByText("after a multiplier of 0.9"),
		).toBeInTheDocument();
		expect(screen.getByText(/then multiplies it by 0.9/)).toBeInTheDocument();
	});

	it("shows a portfolio without an issuer, and zero without a sign", async () => {
		openAt("/frtb?portfolio=rates");
		await screen.findByText("No issuer");
		expect(
			within(row("Trades", "10-year swap, fixed rate paid")).getByRole("cell", {
				name: "0",
			}),
		).toBeInTheDocument();
	});

	it("says how far its figures were checked, and by whom they are published", async () => {
		openAt("/frtb");
		const trust = await screen.findByRole("region", {
			name: "How far to trust these figures",
		});
		for (const c of fixtures.portfolios.checks) {
			expect(within(trust).getByText(c.result)).toBeInTheDocument();
			expect(within(trust).getByText(c.limit)).toBeInTheDocument();
		}
		expect(within(trust).getAllByRole("link")).toHaveLength(
			fixtures.portfolios.sources.length,
		);
		await screen.findByRole("table", { name: "Market data read" });
		for (const m of desk.market)
			expect(row("Market data read", m.label)).not.toHaveTextContent(
				m.source.replace("db:", ""),
			);
		expect(row("Market data read", "MSFT, close")).toHaveTextContent("Yahoo");
	});

	it("says why a capital cannot be computed", async () => {
		server.use(
			http.post("*/api/frtb/capital", () =>
				HttpResponse.json(
					{ detail: "No SOFR swap curve in the store" },
					{ status: 503 },
				),
			),
		);
		openAt("/frtb");
		expect(await screen.findByRole("alert")).toBeInTheDocument();
		expect(screen.queryByRole("table")).toBeNull();
		expect(screen.getByText(fixtures.portfolios.verdict)).toBeVisible();
		// The others may work: the choice of portfolio stays.
		expect(screen.getByRole("group", { name: "Portfolio" })).toBeVisible();
	});

	it("never shows a portfolio's figures under another's name", async () => {
		const user = userEvent.setup();
		let answer = () => {};
		const pending = new Promise<void>((resolve) => (answer = resolve));
		server.use(
			http.post("*/api/frtb/capital", async ({ request }) => {
				const body = (await request.json()) as { portfolio: string };
				if (body.portfolio === "desk") return HttpResponse.json(desk);
				await pending;
				return HttpResponse.json(fixtures.rates);
			}),
		);
		openAt("/frtb");
		await screen.findByText("MSFT shares, bought");
		await user.click(screen.getByRole("button", { name: "Rates" }));
		await waitFor(() => expect(screen.queryByRole("table")).toBeNull());
		answer();
		expect(await screen.findByText("No issuer")).toBeInTheDocument();
	});

	it("says it when the portfolios cannot be listed", async () => {
		server.use(
			http.get("*/api/frtb/portfolios", () =>
				HttpResponse.json({ detail: "down" }, { status: 422 }),
			),
		);
		openAt("/frtb");
		expect(await screen.findByRole("alert")).toBeInTheDocument();
	});
});
