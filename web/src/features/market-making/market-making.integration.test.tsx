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
import { makeQueryClient } from "@/shared/api";
import fixtures from "@/shared/test/market-making.fixtures.json";
import { server } from "@/shared/test/msw-server";
import { TooltipProvider } from "@/shared/ui";
import MarketMakingPage from "./MarketMakingPage";
import { coins, dollars, utcDay, wholeDollars } from "./format";

/**
 * The market making page against answers recorded from the API on made-up
 * rows: the result and its parts, the states that are not "running", and a
 * past day opened from the table.
 */

function openAt(url: string) {
	const root = createRootRoute();
	const page = createRoute({
		getParentRoute: () => root,
		path: "/market-making",
		validateSearch: (s: Record<string, unknown>) => s,
		component: MarketMakingPage,
	});
	const router = createRouter({
		routeTree: root.addChildren([page]),
		history: createMemoryHistory({ initialEntries: [url] }),
	});
	render(
		<QueryClientProvider client={makeQueryClient()}>
			<TooltipProvider>
				<RouterProvider router={router as never} />
			</TooltipProvider>
		</QueryClientProvider>,
	);
	return router;
}

const status = (over: object) =>
	server.use(
		http.get("*/api/market-making/status", () =>
			HttpResponse.json({ ...fixtures.status, ...over }),
		),
	);

describe("the market making page", () => {
	it("shows the result before and after fees, and what it assumes", async () => {
		openAt("/market-making");
		expect(await screen.findByRole("status")).toHaveTextContent("Running");
		const last = fixtures.status.last_minute;
		for (const v of [last.net, last.gross, last.spread, last.inventory])
			expect(screen.getAllByText(wholeDollars(v)).length).toBeGreaterThan(0);
		expect(screen.getByText("Net result")).toBeVisible();
		expect(screen.getByText("Nobody reacts to it")).toBeVisible();
	});

	it("says since when the figures are late", async () => {
		status({ state: "late" });
		openAt("/market-making");
		expect(await screen.findByRole("status")).toHaveTextContent("Late");
		expect(screen.getByText(/what happened after is unknown/)).toBeVisible();
	});

	it("says why it does not quote", async () => {
		status({
			state: "not_quoting",
			reason: "no calibration",
			quoted_width: null,
			quoted_sides: 0,
		});
		openAt("/market-making");
		expect(await screen.findByText(/no order: no calibration\./)).toBeVisible();
		expect(screen.getByText("no quote")).toBeVisible();
	});

	it("shows no result, and no empty chart, before the first run", async () => {
		status({ state: "not_started", last_minute: null, settings: null });
		openAt("/market-making");
		expect(await screen.findByText(/has not run yet/)).toBeVisible();
		expect(screen.queryByText("Net result")).toBeNull();
		expect(screen.queryByText("Position")).toBeNull();
	});

	it("opens a past day from the table, and comes back", async () => {
		const router = openAt("/market-making");
		const table = await screen.findByRole("table", { name: "Day by day" });
		const past = fixtures.days.days[1]!;
		await userEvent.click(
			within(table).getByRole("button", { name: utcDay(past.date) }),
		);
		await waitFor(() =>
			expect(router.state.location.search).toEqual({ day: past.date }),
		);
		expect(
			await screen.findByText(`${utcDay(past.date)}, whole day`),
		).toBeVisible();
		await userEvent.click(
			screen.getByRole("button", { name: "Back to today" }),
		);
		await waitFor(() => expect(router.state.location.search).toEqual({}));
	});

	it("draws the law that a past day's quotes used, not that day's own", async () => {
		const past = fixtures.days.days[1]!;
		let asked: string | null = null;
		server.use(
			http.get("*/api/market-making/minutes", () =>
				HttpResponse.json({
					...fixtures.minutes,
					date: past.date,
					parameters: [
						{
							since: `${past.date}T00:00:00Z`,
							quoting: true,
							reason: null,
							calibration_date: "2026-12-29",
						},
					],
				}),
			),
			http.get("*/api/market-making/calibration", ({ request }) => {
				asked = new URL(request.url).searchParams.get("day");
				return HttpResponse.json(fixtures.calibration);
			}),
		);
		openAt(`/market-making?day=${past.date}`);
		await waitFor(() => expect(asked).toBe("2026-12-29"));
	});

	it("says that a day has no result", async () => {
		openAt("/market-making?day=2025-01-01");
		expect(await screen.findByText(/No result for this day/)).toBeVisible();
	});

	it("draws a hole of the recording as a gap", async () => {
		const [a, b, , , c, d] = fixtures.minutes.minutes;
		const at = (m: object, clock: string) => ({
			...m,
			ts: `${fixtures.minutes.date}T${clock}:00Z`,
		});
		server.use(
			http.get("*/api/market-making/minutes", () =>
				HttpResponse.json({
					...fixtures.minutes,
					minutes: [
						at(a!, "01:00"),
						at(b!, "01:01"),
						at(c!, "02:00"),
						at(d!, "02:01"),
					],
				}),
			),
		);
		openAt("/market-making");
		const title = await screen.findByText("After fees");
		// The drawn paths have no role to be found by.
		/* eslint-disable testing-library/no-node-access */
		const chart = title.closest("figure")!;
		await waitFor(() =>
			expect(chart.querySelectorAll("path.visx-linepath")).toHaveLength(2),
		);
		/* eslint-enable testing-library/no-node-access */
	});
});

describe("signs", () => {
	it("puts the sign before the dollar", () => {
		expect([dollars(-3.2), dollars(1234.5), dollars(0)]).toEqual([
			"−$3.20",
			"+$1,234.50",
			"$0.00",
		]);
		expect([coins(-0.02), coins(0)]).toEqual(["−0.02", "0"]);
	});
});
