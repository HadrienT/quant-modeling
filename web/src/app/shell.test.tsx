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
import { describe, expect, it } from "vitest";
import { makeQueryClient } from "@/shared/api";
import { SessionProvider } from "@/shared/session";
import { expectConsole } from "@/shared/test/console";
import { TooltipProvider } from "@/shared/ui";
import { AppLayout } from "./layout/AppLayout";
import { RouteError } from "./layout/RouteError";

function renderShell(initialPath = "/ok") {
	const root = createRootRoute({
		component: AppLayout,
		errorComponent: RouteError,
	});
	const ok = createRoute({
		getParentRoute: () => root,
		path: "/ok",
		component: () => <p>content ok</p>,
	});
	const boom = createRoute({
		getParentRoute: () => root,
		path: "/boom",
		component: () => {
			throw new Error("simulated page failure");
		},
	});
	const router = createRouter({
		routeTree: root.addChildren([ok, boom]),
		history: createMemoryHistory({ initialEntries: [initialPath] }),
	});
	const qc = makeQueryClient();
	return render(
		<QueryClientProvider client={qc}>
			<SessionProvider>
				<TooltipProvider>
					<RouterProvider router={router as never} />
				</TooltipProvider>
			</SessionProvider>
		</QueryClientProvider>,
	);
}

describe("app shell", () => {
	it("renders nav, page content and the API health footer", async () => {
		renderShell();
		expect(
			await screen.findByRole("link", { name: /quant modeling/i }),
		).toBeInTheDocument();
		expect(await screen.findByText("content ok")).toBeInTheDocument();
		// The header's status light and the footer both say it.
		expect(await screen.findAllByText(/API online/i)).toHaveLength(2);
	});

	it("shows the route error boundary instead of a blank screen", async () => {
		// React reports the error the boundary catches, and the router the
		// failed match: both are the point of this test.
		expectConsole(
			/simulated page failure/,
			/The above error occurred in the <component> component/,
			/Error in route match/,
		);
		renderShell("/boom");
		expect(await screen.findByRole("alert")).toHaveTextContent(
			/simulated page failure/i,
		);
	});

	it("folds the pages into a menu on narrow screens (#78)", async () => {
		renderShell();
		const user = userEvent.setup();
		const button = await screen.findByRole("button", { name: /open menu/i });
		expect(button).toHaveAttribute("aria-expanded", "false");
		expect(screen.queryByRole("navigation", { name: "Pages" })).toBeNull();

		await user.click(button);
		const menu = await screen.findByRole("navigation", { name: "Pages" });
		expect(within(menu).getAllByRole("link").length).toBeGreaterThan(5);
		expect(screen.getByRole("button", { name: /close menu/i })).toHaveAttribute(
			"aria-expanded",
			"true",
		);

		await user.keyboard("{Escape}");
		expect(screen.queryByRole("navigation", { name: "Pages" })).toBeNull();
	});

	it("toggles the theme attribute on <html>", async () => {
		renderShell();
		const user = userEvent.setup();
		const before =
			document.documentElement.getAttribute("data-theme") ?? "dark";
		await user.click(
			await screen.findByRole("button", { name: /switch to .* theme/i }),
		);
		expect(document.documentElement.getAttribute("data-theme")).not.toBe(
			before,
		);
	});
});
