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

/** The page at a link, with what its requests asked of the capital. */
function renderAt(link: string) {
	const asked: unknown[] = [];
	server.use(
		http.get("*/api/xva/portfolios", () =>
			HttpResponse.json(fixtures.portfolios),
		),
		http.post("*/api/xva/netting-set", async ({ request }) => {
			const body = (await request.json()) as {
				portfolio: string;
				capital?: unknown;
			};
			asked.push(body.capital);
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
	return { asked, search: () => router.state.location.search };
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
