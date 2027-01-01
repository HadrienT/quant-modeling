import { QueryClientProvider } from "@tanstack/react-query";
import {
	fireEvent,
	render,
	screen,
	waitFor,
	within,
} from "@testing-library/react";
import { HttpResponse, http } from "msw";
import { describe, expect, it } from "vitest";
import { makeQueryClient } from "@/shared/api";
import { pricingResponse } from "@/shared/test/fixtures";
import { SessionProvider } from "@/shared/session";
import { server } from "@/shared/test/msw-server";
import { TooltipProvider } from "@/shared/ui";
import ScriptingPreview from "./ScriptingPreview";

/**
 * The scripting page: a price comes with its greeks (asked for by default,
 * each with its standard error, noise marked as such), and the assistant
 * says whether it can answer before anyone types to it.
 */

const RISKS = [
	{ label: "spot", value: 0.5987, std_error: 0.0001 },
	{ label: "vol", value: 38.66, std_error: 0.02 },
	// Within two standard errors of zero: noise.
	{ label: "kappa", value: 3.1, std_error: 2.4 },
	// Exactly zero: a parameter that does not enter the price.
	{ label: "jump_vol", value: 0, std_error: 0 },
	{ label: "lvol[0,0]", value: 0.01, std_error: 0.001 },
	{ label: "lvol[0,1]", value: 0.02, std_error: 0.001 },
];

function mount(status?: Record<string, unknown>) {
	const bodies: { greeks_method?: string; second_order?: boolean }[] = [];
	server.use(
		http.post("*/price/scripted", async ({ request }) => {
			const body = (await request.json()) as {
				greeks_method?: string;
				second_order?: boolean;
			};
			bodies.push(body);
			const second = body.second_order
				? {
						greeks: {
							...pricingResponse().greeks,
							gamma: 0.01547,
							gamma_std_error: 0.00002,
							vanna: 0.0699,
							vanna_std_error: 0.0001,
							volga: -1.405,
							volga_std_error: 0.021,
						},
						second_order_method:
							"bump on the adjoint: central differences of the GPU's first-order risks",
					}
				: {};
			return HttpResponse.json(
				pricingResponse({
					risks: body.greeks_method === "aad" ? RISKS : null,
					warnings: [],
					...second,
				}),
			);
		}),
	);
	if (status)
		server.use(
			http.get("*/api/assistant/status", () =>
				HttpResponse.json({
					model: "claude-haiku-5-5",
					configured: true,
					checked_at: "2026-10-02T10:00:00Z",
					...status,
				}),
			),
		);
	render(
		<QueryClientProvider client={makeQueryClient()}>
			<SessionProvider>
				<TooltipProvider>
					<ScriptingPreview />
				</TooltipProvider>
			</SessionProvider>
		</QueryClientProvider>,
	);
	return bodies;
}

const price = () =>
	fireEvent.click(screen.getByRole("button", { name: "Price" }));

describe("scripting page — greeks", () => {
	it("asks for the greeks by default and shows them with their errors", async () => {
		const bodies = mount();
		price();
		const greeks = await screen.findByRole("region", { name: "Greeks" });
		expect(bodies[0]!.greeks_method).toBe("aad");
		expect(
			within(greeks).getByRole("row", { name: /^Delta/ }),
		).toHaveTextContent("0.5987");
		expect(
			within(greeks).getByRole("row", { name: /^Vega/ }),
		).toHaveTextContent("±");
		// Noise is called noise; an exact zero is named, not tabulated.
		expect(
			within(greeks).getByRole("row", { name: /Heston κ/ }),
		).toHaveTextContent("not significant");
		expect(
			within(greeks).queryByRole("row", { name: /log jump/ }),
		).not.toBeInTheDocument();
		expect(within(greeks).getByText(/Exactly zero/)).toHaveTextContent(
			"Spread of a log jump δ",
		);
		// the grid's nodes summed as the vega to a parallel shift of the surface
		expect(
			within(greeks).getByRole("row", {
				name: /surface, parallel shift.*2 nodes/,
			}),
		).toBeInTheDocument();
	});

	it("asks for the second order when ticked and shows it with its method", async () => {
		const bodies = mount();
		fireEvent.click(screen.getByLabelText(/second order/));
		price();
		const greeks = await screen.findByRole("region", { name: "Greeks" });
		// One table: the second order is a row group under the first order.
		const second = within(greeks).getByRole("rowgroup", {
			name: "Second-order greeks",
		});
		expect(bodies[0]!.greeks_method).toBe("aad");
		expect(bodies[0]!.second_order).toBe(true);
		expect(
			within(second).getByRole("row", { name: /^Gamma/ }),
		).toHaveTextContent("±");
		expect(
			within(second).getByRole("row", { name: /^Volga/ }),
		).toHaveTextContent("1.405");
		expect(
			within(greeks).getByText(/central differences of the GPU/),
		).toHaveTextContent("bias");
	});

	it("does not ask for the second order by default", async () => {
		const bodies = mount();
		price();
		await screen.findByRole("region", { name: "Greeks" });
		expect(bodies[0]!.second_order).toBeUndefined();
		expect(
			screen.queryByRole("rowgroup", { name: "Second-order greeks" }),
		).not.toBeInTheDocument();
	});

	it("prices without greeks when they are switched off", async () => {
		const bodies = mount();
		fireEvent.click(screen.getByLabelText("Greeks (adjoint)"));
		price();
		await waitFor(() => expect(bodies).toHaveLength(1));
		expect(bodies[0]!.greeks_method).toBe("none");
		await screen.findByText(/Present value/);
		expect(
			screen.queryByRole("region", { name: "Greeks" }),
		).not.toBeInTheDocument();
	});

	it("says why when the second order was asked for and not given", async () => {
		mount();
		server.use(
			http.post("*/price/scripted", () =>
				HttpResponse.json(
					pricingResponse({
						risks: RISKS,
						warnings: [],
						diagnostics:
							"simulate_aad | no second-order risks (early exercise is not covered by the second order)",
					}),
				),
			),
		);
		fireEvent.click(screen.getByLabelText(/second order/));
		price();
		expect(
			await screen.findByText(/No second-order greeks for this request/),
		).toHaveTextContent("early exercise is not covered by the second order");
	});
});

describe("scripting page — assistant status", () => {
	it("says the assistant is online", async () => {
		mount();
		expect(
			await screen.findByRole("status", { name: "Assistant status: Online" }),
		).toBeInTheDocument();
		expect(screen.queryByRole("alert")).not.toBeInTheDocument();
	});

	it("says it is an AI before the first message", async () => {
		mount();
		expect(
			await screen.findByText(/You are talking to an AI/),
		).toHaveTextContent("does not give investment advice");
	});

	it("says the assistant is offline, in words and not only in colour", async () => {
		mount({
			state: "down",
			detail:
				"The model provider could not be reached. The assistant is offline.",
		});
		expect(
			await screen.findByRole("status", { name: "Assistant status: Offline" }),
		).toBeInTheDocument();
		expect(screen.getByRole("alert")).toHaveTextContent("could not be reached");
	});

	it("says when the server has no API key", async () => {
		mount({
			state: "down",
			configured: false,
			detail: "The assistant is not configured on this server (no API key).",
		});
		expect(
			await screen.findByRole("status", {
				name: "Assistant status: Not configured",
			}),
		).toBeInTheDocument();
		expect(screen.getByRole("alert")).toHaveTextContent("not configured");
	});
});
