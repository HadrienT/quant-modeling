import { fireEvent, screen } from "@testing-library/react";
import { HttpResponse, http } from "msw";
import { afterEach, beforeEach, describe, expect, it } from "vitest";
import type { ScriptQuote, ScriptQuoteRequest } from "@/shared/api";
import { encodeParams } from "@/shared/products";
import * as fx from "@/shared/test/fixtures";
import { server } from "@/shared/test/msw-server";
import { renderPortfolioPage } from "./portfolio.test-utils";

/**
 * "Add to portfolio" in the workbench lands on /portfolio?trade=…: the trade
 * form opens on the library product with the workbench's terms (WP 28, lot
 * U2; issue 313, lot b3).
 */
const KEY = "qm_local_portfolios";

/**
 * POST /api/portfolio-valuation/script/quote as the API answers it
 * (portfolio_scripts.py): the library script rendered with the asked terms
 * from the week after the trade date, its label, and its value that day.
 * The setup's MSW server rejects any request without a handler (#727).
 */
function quoteHandler(asked: ScriptQuoteRequest[]) {
	return http.post(
		"*/api/portfolio-valuation/script/quote",
		async ({ request }) => {
			const body = (await request.json()) as ScriptQuoteRequest;
			asked.push(body);
			const { strike, barrier } = body.terms as Record<string, number>;
			const quote: ScriptQuote = {
				spec: {
					kind: "script",
					product: body.product,
					title: "Up-and-out call",
					terms: body.terms,
					script:
						`2026-12-21\n    strike = ${strike}\n    barrier = ${barrier}\n    s0 = spot()\n\n` +
						"schedule(2026-12-22, 2027-12-17, 1D, US, F)\n    knockOutAbove(barrier * s0)\n\n" +
						"2027-12-20\n    knockOutAbove(barrier * s0)\n    pays max(spot() - strike * s0, 0)\n",
					underlying: body.underlying ?? null,
					currency: "USD",
					start: "2026-12-21",
					expiry: "2027-12-20",
					curve: null,
					closed_form: null,
				},
				label: `${body.underlying} Up-and-out call 2027-12-20`,
				value: 27.8412,
				currency: "USD",
			};
			return HttpResponse.json(quote);
		},
	);
}

describe("a trade carried in from the workbench", () => {
	beforeEach(() =>
		localStorage.setItem(KEY, JSON.stringify([fx.portfolio("Long book")])),
	);
	afterEach(() => localStorage.clear());

	it("opens the trade form on the product, with its terms", async () => {
		const asked: ScriptQuoteRequest[] = [];
		server.use(quoteHandler(asked));
		const trade = encodeParams({
			product: "script-up-and-out-call",
			values: { barrier: 123.5, tickers: "SPY" },
		});
		renderPortfolioPage(`/portfolio?trade=${trade}`);
		const type = await screen.findByRole("combobox", {
			name: "Instrument type",
		});
		expect(type).toHaveValue("script");
		expect(await screen.findByDisplayValue("123.5")).toBeInTheDocument();
		expect(
			screen.getByRole("option", { name: /up-and-out/i, selected: true }),
		).toBeInTheDocument();
		// the quote of the carried terms is shown, and is the default price
		expect(
			await screen.findByText(
				/SPY Up-and-out call 2027-12-20: worth 27\.8412 USD/,
			),
		).toBeInTheDocument();
		expect(screen.getByLabelText("Unit price")).toHaveAttribute(
			"placeholder",
			"27.8412",
		);
		expect(asked.at(-1)).toMatchObject({
			product: "up-and-out-call",
			terms: { strike: 1, barrier: 1.235 },
			underlying: "SPY",
		});
	});

	it("waits for a portfolio to be created, then opens the form", async () => {
		localStorage.clear();
		const trade = encodeParams({ product: "script-digital-call", values: {} });
		renderPortfolioPage(`/portfolio?trade=${trade}`);
		expect(
			await screen.findByText(/opens on the product from the workbench/),
		).toBeInTheDocument();
		fireEvent.click(screen.getByRole("button", { name: "Create portfolio" }));
		expect(
			await screen.findByRole("combobox", { name: "Instrument type" }),
		).toHaveValue("script");
	});

	it("leaves the form closed without one", async () => {
		renderPortfolioPage();
		await screen.findByRole("heading", { name: "Long book" });
		expect(
			screen.queryByRole("combobox", { name: "Instrument type" }),
		).toBeNull();
	});
});
