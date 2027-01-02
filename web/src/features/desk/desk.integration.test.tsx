import {
	RouterProvider,
	createMemoryHistory,
	createRootRoute,
	createRoute,
	createRouter,
} from "@tanstack/react-router";
import { QueryClientProvider } from "@tanstack/react-query";
import { render, screen, within } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { HttpResponse, http } from "msw";
import { describe, expect, it } from "vitest";
import { type DeskReport, makeQueryClient } from "@/shared/api";
import fixture from "@/shared/test/desk.fixtures.json";
import { server } from "@/shared/test/msw-server";
import { TooltipProvider } from "@/shared/ui";
import DeskPage from "./DeskPage";
import { CAUSES, causeOf, gapShare, money, sessionDay } from "./causes";

/**
 * The exotic desk's report on made-up figures: the day's P&L with its
 * unexplained part, what is left out of it, the sessions without a P&L, and
 * the states that are not "here is last evening's report".
 */

const report = fixture as unknown as DeskReport;
const [vega, spot] = report.books as [
	DeskReport["books"][number],
	DeskReport["books"][number],
];
const last = vega.days.at(-1)!;

function openAt(url: string) {
	const root = createRootRoute();
	const page = createRoute({
		getParentRoute: () => root,
		path: "/desk",
		validateSearch: (s: Record<string, unknown>) => s,
		component: DeskPage,
	});
	const terms = createRoute({ getParentRoute: () => root, path: "/terms" });
	const router = createRouter({
		routeTree: root.addChildren([page, terms]),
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

const causes = () => screen.findByRole("table", { name: "P&L by cause" });

describe("the exotic desk page", () => {
	it("shows the last close, the unexplained and what is left out", async () => {
		openAt("/desk");
		const table = await causes();
		expect(
			within(table).getByRole("row", { name: /^Unexplained/ }),
		).toHaveTextContent(money(last.unexplained));
		expect(
			within(table).getByRole("row", { name: /^P&L of the day/ }),
		).toHaveTextContent(money(last.actual));
		expect(
			screen.getByText(/2 of 17 notes.*1 hedge line without a quote/),
		).toBeVisible();
		expect(screen.getByText("24 %")).toBeVisible();
		expect(screen.queryByText(/has not run/)).toBeNull();
	});

	it("adds the causes and the unexplained up to the P&L", () => {
		for (const d of [...vega.days, ...spot.days]) {
			const sum = CAUSES.reduce((s, c) => s + causeOf(d.terms, c), 0);
			expect(sum + d.unexplained).toBe(d.actual);
		}
	});

	it("opens another session from the table, and comes back", async () => {
		const router = openAt("/desk");
		await causes();
		const day = vega.days[2]!;
		await userEvent.click(
			screen.getByRole("button", { name: sessionDay(day.date) }),
		);
		expect(
			within(await causes()).getByRole("row", { name: /^P&L of the day/ }),
		).toHaveTextContent(money(day.actual));
		expect(router.state.location.search).toEqual({ day: day.date });
		await userEvent.click(
			screen.getByRole("button", { name: "Back to the last close" }),
		);
		expect(router.state.location.search).toEqual({});
	});

	it("says why a session has no P&L instead of showing a zero", async () => {
		openAt(`/desk?day=${vega.holes[0]!.date}`);
		expect(await screen.findByText(/^No P&L on/)).toBeVisible();
		expect(screen.getByText(/Nothing is put in its place/)).toBeVisible();
		expect(screen.queryByRole("table", { name: "P&L by cause" })).toBeNull();
	});

	it("switches the hedge", async () => {
		const router = openAt("/desk");
		await causes();
		await userEvent.click(
			screen.getByRole("button", { name: "Forward alone" }),
		);
		expect(
			within(await causes()).getByRole("row", { name: /^P&L of the day/ }),
		).toHaveTextContent(money(spot.days.at(-1)!.actual));
		expect(router.state.location.search).toEqual({ hedge: "spot" });
	});

	it("says when the report is late, or not written yet", async () => {
		server.use(
			http.get("*/api/desk/report", () =>
				HttpResponse.json({ ...report, late: "The computation has not run." }),
			),
		);
		openAt("/desk");
		expect(
			await screen.findByText(/has not run. The last close/),
		).toBeVisible();
	});

	it("shows the API's reason when there is no report", async () => {
		server.use(
			http.get("*/api/desk/report", () =>
				HttpResponse.json(
					{
						code: "error",
						message: "The first report is not written yet.",
					},
					{ status: 503 },
				),
			),
		);
		openAt("/desk");
		expect(await screen.findByRole("alert")).toHaveTextContent(
			"The first report is not written yet.",
		);
	});
});

it("compares the unexplained with the P&L", () => {
	expect(gapShare(-200, 50)).toBe("25 % of the P&L");
	expect(gapShare(1, 500)).toBe("over 10 times the P&L");
	expect(gapShare(0, 500)).toBeNull();
});
