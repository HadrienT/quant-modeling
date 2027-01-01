import { screen, waitFor, within } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { http, HttpResponse } from "msw";
import { afterEach, beforeEach, describe, expect, it } from "vitest";
import type { Counterparty, Portfolio } from "@/shared/api";
import * as fx from "@/shared/test/fixtures";
import { server } from "@/shared/test/msw-server";
import { renderPortfolioPage } from "./portfolio.test-utils";

/**
 * The Counterparties tab of a portfolio kept in this browser: the examples
 * are copied in, a counterparty is created with its netting set, a
 * derivative is traded under one — and a counterparty still faced stays.
 */
const KEY = "qm_local_portfolios";
const stored = () =>
	(JSON.parse(localStorage.getItem(KEY) ?? "[]") as Portfolio[])[0]!;

async function openTab() {
	const user = userEvent.setup();
	renderPortfolioPage();
	await user.click(await screen.findByRole("tab", { name: /Counterparties/ }));
	return user;
}

describe("counterparties of a portfolio", () => {
	beforeEach(() => {
		localStorage.setItem(KEY, JSON.stringify([fx.portfolio("OTC book")]));
	});
	afterEach(() => localStorage.clear());

	it("copies the examples in, once", async () => {
		const user = await openTab();
		expect(screen.getByText("No counterparty yet.")).toBeInTheDocument();
		const add = screen.getByRole("button", {
			name: "Add example counterparties",
		});
		await waitFor(() => expect(add).toBeEnabled());
		await user.click(add);

		const dealer = await screen.findByRole("article", {
			name: "Northgate Bank (dealer)",
		});
		expect(within(dealer).getByText(/minimum transfer 500,000/)).toBeVisible();
		expect(
			within(
				screen.getByRole("article", {
					name: "Meridian Industries (corporate)",
				}),
			).getByText("Uncollateralised"),
		).toBeVisible();
		expect(stored().counterparties).toHaveLength(2);
		expect(add).toBeDisabled();
	});

	it("creates a counterparty with a collateralised netting set", async () => {
		const user = await openTab();
		await user.click(screen.getByRole("button", { name: "New counterparty" }));
		const save = screen.getByRole("button", { name: "Save counterparty" });
		expect(save).toBeDisabled(); // no name yet
		await user.type(screen.getByLabelText("Name"), "Acme Corp");
		await user.selectOptions(screen.getByLabelText("Rating"), "BB");
		await user.selectOptions(
			screen.getByLabelText("Agreement"),
			"ISDA with CSA: variation margin",
		);
		await user.click(save);

		const [c] = stored().counterparties!;
		expect(c).toMatchObject({ name: "Acme Corp", rating: "BB", recovery: 0.4 });
		// The choice sets the label and the collateral together.
		expect(c!.netting_sets![0]!.name).toBe("ISDA with CSA: variation margin");
		expect(c!.netting_sets![0]!.csa).toMatchObject({
			minimum_transfer_amount: 500_000,
			margin_period_of_risk_days: 10,
		});
	});

	it("chooses the initial margin model once there is an initial margin", async () => {
		const user = await openTab();
		await user.click(screen.getByRole("button", { name: "New counterparty" }));
		await user.type(screen.getByLabelText("Name"), "Acme Corp");
		await user.selectOptions(screen.getByLabelText("Agreement"), "other");
		// Another agreement needs a name.
		expect(
			screen.getByRole("button", { name: "Save counterparty" }),
		).toBeDisabled();
		await user.type(screen.getByLabelText("Agreement name"), "House CSA");
		await user.click(screen.getByLabelText("Collateralised (CSA)"));
		expect(screen.queryByLabelText("Margin model")).not.toBeInTheDocument();
		await user.click(screen.getByLabelText("Initial margin, both ways"));
		expect(screen.getByLabelText("Margin model")).toHaveValue("auto");
		await user.selectOptions(
			screen.getByLabelText("Margin model"),
			"regression",
		);
		await user.click(screen.getByRole("button", { name: "Save counterparty" }));
		await screen.findByRole("article", { name: "Acme Corp" });
		expect(stored().counterparties![0]!.netting_sets![0]!.csa).toMatchObject({
			initial_margin: true,
			initial_margin_model: "regression",
		});
	});

	it("keeps a saved agreement of one's own, and one its collateral contradicts", async () => {
		const [dealer] = fx.counterpartyExamples() as Counterparty[];
		const set = dealer!.netting_sets![0]!;
		const saved = [
			{ ...set, id: "own", name: "GMRA 2011" },
			// Saved before the menu: the default name, then the box ticked.
			{ ...set, id: "odd", name: "ISDA, uncollateralised" },
		];
		localStorage.setItem(
			KEY,
			JSON.stringify([
				{
					...fx.portfolio("OTC book"),
					counterparties: [{ ...dealer, netting_sets: saved }],
				},
			]),
		);
		const user = await openTab();
		await user.click(screen.getByRole("button", { name: /Edit/ }));
		expect(
			screen
				.getAllByLabelText("Agreement name")
				.map((e) => (e as HTMLInputElement).value),
		).toEqual(["GMRA 2011", "ISDA, uncollateralised"]);
		await user.click(screen.getByRole("button", { name: "Save counterparty" }));
		expect(stored().counterparties![0]!.netting_sets).toEqual(saved);
	});

	it("trades a derivative under a netting set, which then keeps its counterparty", async () => {
		const user = await openTab();
		const add = screen.getByRole("button", {
			name: "Add example counterparties",
		});
		await waitFor(() => expect(add).toBeEnabled());
		await user.click(add);
		await screen.findByRole("article", { name: "Northgate Bank (dealer)" });

		await user.selectOptions(
			screen.getByLabelText(/^Netting set of/),
			"example-dealer-vm",
		);
		await waitFor(() =>
			expect(
				stored().instruments!.find((i) => i.id === "cac-call")!.netting_set_id,
			).toBe("example-dealer-vm"),
		);
		const dealer = screen.getByRole("article", {
			name: "Northgate Bank (dealer)",
		});
		expect(within(dealer).getByText(/^1 trade:/)).toBeVisible();
		expect(
			within(dealer).getByRole("button", { name: /Delete/ }),
		).toBeDisabled();
		expect(
			within(
				screen.getByRole("article", {
					name: "Meridian Industries (corporate)",
				}),
			).getByRole("button", { name: /Delete/ }),
		).toBeEnabled();
	});

	it("books a swap as one contract, at what it is worth, under a netting set", async () => {
		const seeded = {
			...fx.portfolio("OTC book"),
			counterparties: fx.counterpartyExamples(),
		};
		localStorage.setItem(KEY, JSON.stringify([seeded]));
		const user = userEvent.setup();
		renderPortfolioPage();
		await user.click(await screen.findByRole("button", { name: /New trade/ }));
		await user.selectOptions(
			screen.getByLabelText("Instrument type"),
			"rate_fx",
		);
		expect(
			await screen.findByText(/Payer swap USD 10M at 3.650%/),
		).toBeVisible();
		await user.selectOptions(
			screen.getByLabelText("Counterparty and netting set"),
			"example-corporate-isda",
		);
		await user.click(screen.getByRole("button", { name: "Book purchase" }));

		await waitFor(() => expect(stored().transactions).toHaveLength(4));
		const swap = stored().instruments!.find((i) => i.spec.kind === "rate_fx")!;
		expect(swap.netting_set_id).toBe("example-corporate-isda");
		expect(swap.spec).toMatchObject({ product: "swap", fixed_rate: 0.0365 });
		expect(stored().transactions!.at(-1)).toMatchObject({
			instrument_id: swap.id,
			quantity: 1,
			price: 0,
		});
	});

	it("computes the xVA of a netting set on demand, with what was left out", async () => {
		const pf = fx.portfolio("OTC book");
		const instruments = pf.instruments.map((i) =>
			i.id === "cac-call" ? { ...i, netting_set_id: "example-dealer-vm" } : i,
		);
		localStorage.setItem(
			KEY,
			JSON.stringify([
				{ ...pf, instruments, counterparties: fx.counterpartyExamples() },
			]),
		);
		const user = userEvent.setup();
		renderPortfolioPage();
		await user.click(await screen.findByRole("tab", { name: "xVA" }));
		expect(screen.getByLabelText("Netting set")).toHaveTextContent(
			"Northgate Bank (dealer) (A): ISDA with CSA: variation margin — 1 trade",
		);
		// Nothing is simulated before it is asked for.
		expect(screen.queryByRole("tab", { name: "Exposure" })).toBeNull();
		await user.click(screen.getByRole("button", { name: "Compute xVA" }));
		expect(
			await screen.findByRole("tab", { name: "Exposure" }),
		).toBeInTheDocument();
		expect(screen.getByText(/is left out of this netting set/)).toBeVisible();
		// The share its options are on, and what its model rests on.
		expect(
			screen.getByRole("heading", { name: "The share: ^FCHI" }),
		).toBeVisible();
		expect(
			screen.getByText(/\+0\.12 \(95 % interval −0\.04 to \+0\.27\)/),
		).toBeVisible();
		expect(
			screen.getByRole("heading", {
				name: "Northgate Bank (dealer): ISDA with CSA: variation margin",
			}),
		).toBeVisible();
		// The sensitivities are another simulation, asked for from their tab.
		await user.click(screen.getByRole("tab", { name: "Sensitivities" }));
		await user.click(
			screen.getByRole("button", { name: "Compute the sensitivities" }),
		);
		expect(await screen.findByText("Par swap rates")).toBeVisible();
		// With a share: its own sensitivities, for a move that means something.
		expect(
			screen.getByRole("rowheader", { name: "price of ^FCHI" }),
		).toBeVisible();
		expect(screen.getByText("+1 %")).toBeVisible();
		// SA-CVA counts the share, whose sector is not known.
		expect(screen.getByRole("cell", { name: "Equity delta" })).toBeVisible();
		expect(
			screen.getByText("^FCHI bucket 11 (sector not known), 70 %"),
		).toBeVisible();
	});

	it("says what is missing when no trade is under a netting set, and opens the tab to fix it", async () => {
		const user = userEvent.setup();
		renderPortfolioPage();
		await user.click(await screen.findByRole("tab", { name: "xVA" }));
		expect(
			screen.getByText(/holds 1 open derivative, but none faces/),
		).toBeVisible();
		await user.click(
			screen.getByRole("button", { name: "Open Counterparties" }),
		);
		expect(screen.getByText("No counterparty yet.")).toBeVisible();
	});

	it("says that shares alone have no xVA", async () => {
		const pf = fx.portfolio("Shares");
		localStorage.setItem(
			KEY,
			JSON.stringify([
				{
					...pf,
					instruments: pf.instruments.filter((i) => i.spec.kind === "equity"),
					transactions: pf.transactions.filter(
						(t) => t.instrument_id !== "cac-call",
					),
				},
			]),
		);
		const user = userEvent.setup();
		renderPortfolioPage();
		await user.click(await screen.findByRole("tab", { name: "xVA" }));
		expect(screen.getByText(/this portfolio holds none/)).toBeVisible();
	});

	it("computes the xVA of a demo without copying it", async () => {
		const [demo] = fx.portfolioDemos();
		server.use(
			http.get("*/api/portfolio-valuation/demos", () =>
				HttpResponse.json([
					{
						...demo,
						portfolio: {
							...demo!.portfolio,
							instruments: demo!.portfolio.instruments.map((i) =>
								i.id === "cac-call"
									? { ...i, netting_set_id: "example-dealer-vm" }
									: i,
							),
							counterparties: fx.counterpartyExamples(),
						},
					},
				]),
			),
		);
		const user = userEvent.setup();
		renderPortfolioPage();
		await user.click(await screen.findByRole("tab", { name: "Demos" }));
		await user.click(
			await screen.findByRole("button", { name: /Euro blue chips/ }),
		);
		await screen.findByText(/Demo portfolio · read-only/);
		await user.click(await screen.findByRole("tab", { name: "xVA" }));
		await user.click(screen.getByRole("button", { name: "Compute xVA" }));
		expect(
			await screen.findByRole("tab", { name: "Exposure" }),
		).toBeInTheDocument();
		// Nothing was copied into the visitor's own portfolios.
		expect(JSON.parse(localStorage.getItem(KEY)!)).toHaveLength(1);
	});
});
