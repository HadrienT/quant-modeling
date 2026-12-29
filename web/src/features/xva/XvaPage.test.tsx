import { QueryClientProvider } from "@tanstack/react-query";
import {
	RouterProvider,
	createMemoryHistory,
	createRootRoute,
	createRoute,
	createRouter,
} from "@tanstack/react-router";
import { render, screen, waitFor } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { HttpResponse, http } from "msw";
import { expect, it } from "vitest";
import { makeQueryClient } from "@/shared/api";
import { SessionProvider } from "@/shared/session";
import { server } from "@/shared/test/msw-server";
import fixtures from "@/shared/test/xva.fixtures.json";
import { TooltipProvider } from "@/shared/ui";
import XvaPage from "./XvaPage";

const { market } = fixtures.cross_currency;
/** The answer when €STR discounts the euros. */
const underTwoCurves = {
	...fixtures.cross_currency,
	market: {
		...market,
		foreign: { ...market.foreign, discount_curve_label: "EUR €STR, a day." },
	},
};

/** The page at a link, with what its requests asked of the capital and of the
 * euro curves. */
function renderAt(link: string) {
	const asked: unknown[] = [];
	const curves: unknown[] = [];
	server.use(
		http.get("*/api/xva/portfolios", () =>
			HttpResponse.json(fixtures.portfolios),
		),
		http.post("*/api/xva/netting-set", async ({ request }) => {
			const body = (await request.json()) as {
				portfolio: string;
				capital?: unknown;
				euro_two_curves?: boolean;
			};
			asked.push(body.capital);
			curves.push(body.euro_two_curves);
			if (body.portfolio === "fx_forward" && body.euro_two_curves)
				return HttpResponse.json({ detail: "no €STR" }, { status: 503 });
			if (["cross_currency", "fx_forward"].includes(body.portfolio))
				return HttpResponse.json(
					body.euro_two_curves ? underTwoCurves : fixtures.cross_currency,
				);
			return body.portfolio === "scripted_swap" && body.capital
				? HttpResponse.json({ detail: "needs SA-CCR" }, { status: 422 })
				: HttpResponse.json(fixtures.single_swap);
		}),
	);
	const root = createRootRoute();
	const page = createRoute({
		getParentRoute: () => root,
		path: "/xva",
		component: XvaPage,
	});
	const router = createRouter({
		routeTree: root.addChildren([page]),
		history: createMemoryHistory({ initialEntries: [link] }),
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
	return { asked, curves, search: () => router.state.location.search };
}

it("a link that asks for the leverage ratio where it cannot be computed can turn it off", async () => {
	const { asked, search } = renderAt(
		"/xva?portfolio=scripted_swap&leverage=true&tab=capital",
	);
	expect(await screen.findByRole("alert")).toBeInTheDocument();
	await userEvent.click(screen.getByRole("button", { name: /Compute it/ }));
	expect(await screen.findByText("Regulatory capital")).toBeInTheDocument();
	expect(search()).not.toHaveProperty("leverage");
	expect(asked.at(-1)).toBeUndefined();
});

it("the switch is in the link, and another portfolio starts without it", async () => {
	const { asked, search } = renderAt("/xva?tab=capital");
	await userEvent.click(
		await screen.findByRole("button", { name: /Compute it/ }),
	);
	await waitFor(() =>
		expect(asked.at(-1)).toMatchObject({ leverage_ratio: 0.03 }),
	);
	expect(search()).toMatchObject({ leverage: true });
	const [, other] = fixtures.portfolios.portfolios;
	await userEvent.click(screen.getByRole("button", { name: other!.label }));
	await waitFor(() => expect(asked.at(-1)).toBeUndefined());
	expect(search()).not.toHaveProperty("leverage", true);
});

const TWO_CURVES = { name: /Two euro curves/ };

it("offers two euro curves, off, to a netting set with euros only", async () => {
	const { curves, search } = renderAt("/xva?portfolio=cross_currency");
	const chip = await screen.findByRole("button", TWO_CURVES);
	expect(chip).toHaveAttribute("aria-pressed", "false");
	expect(curves).toEqual([undefined]);
	expect(screen.getByText(/^Off: the Euribor curve/)).toBeInTheDocument();
	await userEvent.click(chip);
	await waitFor(() => expect(curves.at(-1)).toBe(true));
	expect(await screen.findByText(/EUR €STR, a day/)).toHaveTextContent(
		"Euros are discounted on €STR",
	);
	expect(search()).toMatchObject({ two_curves: true });
	// Another portfolio starts without it; this one, in dollars, has no switch.
	const [first] = fixtures.portfolios.portfolios;
	await userEvent.click(screen.getByRole("button", { name: first!.label }));
	await waitFor(() => expect(curves.at(-1)).toBeUndefined());
	expect(search()).not.toHaveProperty("two_curves", true);
	await waitFor(() =>
		expect(screen.queryByRole("button", TWO_CURVES)).not.toBeInTheDocument(),
	);
});

it("says that the sensitivities stay under one euro curve", async () => {
	renderAt("/xva?portfolio=cross_currency&two_curves=true&tab=sensitivities");
	const note = /computed under one euro curve/;
	expect(await screen.findByText(note)).toBeInTheDocument();
	await userEvent.click(screen.getByRole("button", TWO_CURVES));
	await waitFor(() => expect(screen.queryByText(note)).not.toBeInTheDocument());
});

it("two euro curves can be turned off where they cannot be computed", async () => {
	const { curves } = renderAt("/xva?portfolio=fx_forward&two_curves=true");
	expect(await screen.findByRole("alert")).toBeInTheDocument();
	await userEvent.click(screen.getByRole("button", TWO_CURVES));
	expect(await screen.findByText(/The second currency/)).toBeInTheDocument();
	expect(curves.at(-1)).toBeUndefined();
});

it("a link with two euro curves on trades in dollars can turn them off", async () => {
	const { curves } = renderAt(
		"/xva?portfolio=single_swap&two_curves=true&tab=sensitivities",
	);
	const chip = await screen.findByRole("button", TWO_CURVES);
	// They change nothing there: the sensitivities are those of the page.
	expect(screen.queryByText(/under one euro curve/)).not.toBeInTheDocument();
	await userEvent.click(chip);
	await waitFor(() => expect(curves.at(-1)).toBeUndefined());
});
