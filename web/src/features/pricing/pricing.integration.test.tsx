import {
	RouterProvider,
	createMemoryHistory,
	createRootRoute,
	createRoute,
	createRouter,
} from "@tanstack/react-router";
import { QueryClientProvider } from "@tanstack/react-query";
import { fireEvent, render, screen, within } from "@testing-library/react";
import { HttpResponse, http } from "msw";
import { describe, expect, it } from "vitest";
import { makeQueryClient } from "@/shared/api";
import { TooltipProvider } from "@/shared/ui";
import { pricingResponse } from "@/shared/test/fixtures";
import { server } from "@/shared/test/msw-server";
import PricingPage from "./PricingPage";

/**
 * Feature integration (WP 12 §1): the workbench prices against the MSW fixtures
 * and shows the standard error next to a Monte-Carlo price.
 */
function renderWorkbench(search = "?product=script-european-call&engine=mc") {
	const root = createRootRoute();
	const price = createRoute({
		getParentRoute: () => root,
		path: "/price",
		validateSearch: (s: Record<string, unknown>) => s,
		component: PricingPage,
	});
	const router = createRouter({
		routeTree: root.addChildren([price]),
		history: createMemoryHistory({ initialEntries: [`/price${search}`] }),
	});
	return render(
		<QueryClientProvider client={makeQueryClient()}>
			<TooltipProvider>
				<RouterProvider router={router as never} />
			</TooltipProvider>
		</QueryClientProvider>,
	);
}

/** The Diagnostics tabs are closed by default (WP 28, lot U3). */
async function openDiagnostics(tab = "Convergence") {
	fireEvent.click(await screen.findByRole("tab", { name: tab }));
}

describe("pricing workbench", () => {
	it("shows a Monte-Carlo price with its standard error (± …)", async () => {
		renderWorkbench();
		expect(
			await screen.findByRole("heading", { name: /european call/i }),
		).toBeInTheDocument();
		// the price's own "± <std error>", not the convergence chart's slope
		// (the error budget under it repeats it, on its bar)
		expect((await screen.findAllByText(/^± \d/)).length).toBeGreaterThan(0);
	});

	it("shows the measured convergence, not a curve drawn from the result", async () => {
		// The fixture's five halvings and the pricing's own 128 000 paths lie
		// on one 1/√N line: the slope is fitted with the pricing as last point.
		renderWorkbench();
		await openDiagnostics();
		expect(
			await screen.findByText(/slope −0\.500 ± 0\.000 · consistent with 1\/√N/),
		).toBeInTheDocument();
	});

	it("keeps the diagnostics closed until asked, and a link reopens them", async () => {
		const { unmount } = renderWorkbench();
		await screen.findByText(/computed in 3\.42 ms/);
		const tab = screen.getByRole("tab", { name: "Convergence" });
		expect(tab).toHaveAttribute("aria-selected", "false");
		expect(screen.queryByText(/consistent with 1\/√N/)).toBeNull();
		unmount();
		renderWorkbench("?product=script-european-call&engine=mc&diag=true");
		expect(
			await screen.findByText(/consistent with 1\/√N/),
		).toBeInTheDocument();
	});

	it("offers no diagnostics to a closed form on a CPU-only server", async () => {
		renderWorkbench("?product=script-european-call&engine=analytic");
		// a closed form runs on no device: the picker is not shown
		await screen.findByText("Delta");
		expect(screen.queryByText(/no GPU on this server/)).toBeNull();
		expect(screen.queryByRole("tablist", { name: "Diagnostics" })).toBeNull();
	});

	it("says how long the pricing took on the server", async () => {
		renderWorkbench();
		expect(await screen.findByText(/computed in 3\.42 ms/)).toBeInTheDocument();
	});

	it("greys the GPU out, with no race, on a CPU-only server", async () => {
		renderWorkbench();
		expect(
			await screen.findByText(/no GPU on this server/),
		).toBeInTheDocument();
		expect(screen.getByRole("button", { name: /^GPU/ })).toBeDisabled();
		expect(screen.queryByText("CPU vs GPU")).not.toBeInTheDocument();
	});

	it("races the same pricing on CPU and GPU and reports the speed-up", async () => {
		server.use(
			http.get("*/price/devices", () =>
				HttpResponse.json({ cpu: "Xeon", gpus: ["V100"], gpu_compiled: true }),
			),
			http.post("*/price/scripted-product", async ({ request }) => {
				const body = (await request.json()) as { device?: string };
				const gpu = body.device === "gpu";
				return HttpResponse.json(
					pricingResponse({
						device: gpu ? "gpu" : "cpu",
						compute_ms: gpu ? 5 : 1500,
					}),
				);
			}),
		);
		renderWorkbench(
			"?product=script-european-call&engine=mc&p=eyJuX3BhdGhzIjoyMDAwMDAwMH0",
		);
		await openDiagnostics("CPU / GPU race");
		fireEvent.click(await screen.findByRole("button", { name: /^Race/i }));
		expect(await screen.findByText("300×")).toBeInTheDocument();
		expect(screen.getByText(/price gap/)).toBeInTheDocument();
	});

	it("renders the greeks table from the response", async () => {
		renderWorkbench();
		expect(await screen.findByText("Delta")).toBeInTheDocument();
		expect(await screen.findByText("Vega")).toBeInTheDocument();
	});

	it("shows the adjoint greeks of a scripted product, and why its delta is zero", async () => {
		const bodies: { greeks_method?: string }[] = [];
		server.use(
			http.post("*/price/scripted-product", async ({ request }) => {
				bodies.push((await request.json()) as { greeks_method?: string });
				return HttpResponse.json(
					pricingResponse({
						risks: [
							{ label: "spot", value: 0, std_error: 0 },
							{ label: "vol", value: -812.4, std_error: 3.1 },
							{ label: "rate", value: -1719.2, std_error: 4.0 },
						],
						warnings: [],
					}),
				);
			}),
		);
		renderWorkbench("?product=script-athena-autocall&engine=mc");
		const greeks = await screen.findByRole("region", { name: "Greeks" });
		expect(bodies[0]!.greeks_method).toBe("aad");
		expect(
			within(greeks).getByRole("row", { name: /^Vega/ }),
		).toHaveTextContent("±");
		// a zero risk is named apart (the product starts today: no
		// forward-start note any more)
		expect(within(greeks).getByText(/Exactly zero/)).toHaveTextContent(/Delta/);
	});
});
