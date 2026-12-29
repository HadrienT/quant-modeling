import { QueryClientProvider } from "@tanstack/react-query";
import { fireEvent, render, screen, within } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { HttpResponse, http } from "msw";
import { describe, expect, it, vi } from "vitest";
import {
	type XvaPortfolios,
	type XvaResponse,
	makeQueryClient,
} from "@/shared/api";
import { server } from "@/shared/test/msw-server";
import fixtures from "@/shared/test/xva.fixtures.json";
import { TooltipProvider } from "@/shared/ui";
import {
	AdjustmentsPanel,
	ExposurePanel,
	ForeignMarketPanel,
	MarginCapitalPanel,
	TradesTable,
	amount,
} from "@/shared/xva";
import { CsaTerms } from "./CsaTerms";
import { DEFAULT_VIEW, nettingSetRequest, sensitivitiesRequest } from "./state";
import { XvaControls } from "./XvaControls";
import { XvaSensitivities } from "./XvaSensitivities";

/**
 * The xVA page against answers recorded from the real API
 * (shared/test/xva.fixtures.json): every figure is shown signed as a cash
 * flow with its Monte-Carlo error, each choice the server made comes with its
 * reason, the wrong-way scenarios explain themselves on hover, and a
 * portfolio the sensitivities do not cover says why.
 */

const options = fixtures.portfolios as XvaPortfolios;
const swap = fixtures.single_swap as unknown as XvaResponse;
const book = fixtures.balanced_csa as unknown as XvaResponse;
const ccs = fixtures.cross_currency as unknown as XvaResponse;

function wrap(ui: React.ReactNode) {
	return render(
		<QueryClientProvider client={makeQueryClient()}>
			<TooltipProvider delayDuration={0}>{ui}</TooltipProvider>
		</QueryClientProvider>,
	);
}

describe("controls", () => {
	it("offers the wrong-way scenarios as buttons", () => {
		const onChange = vi.fn();
		wrap(
			<XvaControls options={options} view={DEFAULT_VIEW} onChange={onChange} />,
		);
		const group = screen.getByRole("group", {
			name: "Wrong-way risk scenario",
		});
		const buttons = within(group).getAllByRole("button");
		expect(buttons.map((b) => b.textContent)).toEqual([
			"Independent",
			"Wrong-way",
			"Strong wrong-way",
			"Right-way",
		]);
		expect(buttons[0]).toHaveAttribute("aria-pressed", "true");

		// The explanation of each is a Radix tooltip, which jsdom cannot open
		// (no layout): the text it shows is the API's, checked here; the
		// hover itself is checked in a browser. For the same reason the click
		// is a bare event: a pointer would open the tooltip.
		expect(options.wrong_way_scenarios[1]!.explanation).toMatch(
			/hazard rate rises by 65 %.*A scenario, not an estimate/,
		);

		fireEvent.click(buttons[1]!);
		expect(onChange).toHaveBeenCalledWith({ wwr: 10 });
	});

	it("offers every portfolio but the one that needs scripts of its own", () => {
		wrap(
			<XvaControls options={options} view={DEFAULT_VIEW} onChange={() => {}} />,
		);
		const group = screen.getByRole("group", { name: "Portfolio" });
		const labels = within(group)
			.getAllByRole("button")
			.map((b) => b.textContent);
		expect(labels).toContain("One 10-year payer swap");
		expect(labels).toContain("A swap written as a script");
		expect(labels).not.toContain("Your own scripts");
		// The lesson of each portfolio is its hover text.
		expect(
			within(group).getByRole("button", { name: "One bought swaption" }),
		).toHaveAttribute("title", expect.stringContaining("can only be an asset"));
	});

	it("builds the request the page's view stands for", () => {
		expect(nettingSetRequest(DEFAULT_VIEW)).toMatchObject({
			portfolio: "single_swap",
			counterparty_rating: "BBB",
			csa: null,
			borrowing_spread: 0.005,
			wrong_way_risk: 0,
		});
		const margined = nettingSetRequest({ ...DEFAULT_VIEW, csa: "im", wwr: 10 });
		expect(margined.csa).toMatchObject({
			initial_margin: true,
			margin_period_of_risk_days: 10,
			threshold_counterparty: 0,
		});
		expect(margined.wrong_way_risk).toBe(10);
		// Two euro curves: asked of the adjustments, never of the sensitivities,
		// which refuse them.
		const two = { ...DEFAULT_VIEW, two_curves: true };
		expect(nettingSetRequest(DEFAULT_VIEW)).not.toHaveProperty(
			"euro_two_curves",
		);
		expect(nettingSetRequest(two)).toMatchObject({ euro_two_curves: true });
		expect(sensitivitiesRequest(two)).not.toHaveProperty("euro_two_curves");
		// The sensitivities are asked for the same netting set.
		expect(sensitivitiesRequest({ ...DEFAULT_VIEW, csa: "vm" })).toMatchObject({
			portfolio: "single_swap",
			csa: { initial_margin: false },
		});
	});
});

describe("adjustments", () => {
	it("signs every adjustment as a cash flow, with its Monte-Carlo error", () => {
		wrap(<AdjustmentsPanel data={swap} />);
		const cva = screen.getByRole("row", { name: /^CVA/ });
		// A cost: negative, with a true minus sign; the error next to it.
		expect(cva).toHaveTextContent("−24,632");
		expect(cva).toHaveTextContent("± 680");
		expect(screen.getByRole("row", { name: /^DVA/ })).toHaveTextContent(
			"+16,838",
		);
		// Every simulated adjustment carries its error: the funding ones (the
		// error of the sum, smaller than the sum of the two) and the capital.
		const fva = screen.getByRole("row", { name: /^FVA/ });
		expect(fva).toHaveTextContent("−92");
		expect(fva).toHaveTextContent("± 538");
		const kva = screen.getByRole("row", { name: /^KVA/ });
		expect(kva).toHaveTextContent("−76,087");
		expect(kva).toHaveTextContent("± 1,738");
		// No collateral, no margin: nothing simulated, no error to show.
		expect(screen.getByRole("row", { name: /^ColVA/ })).not.toHaveTextContent(
			"±",
		);
		// No collateral: one column, and the convention is stated.
		expect(screen.queryByText("Without collateral")).not.toBeInTheDocument();
		expect(
			screen.getByText(/a cost to the bank is negative/),
		).toBeInTheDocument();
		// Each adjustment is explained, with its source.
		expect(
			screen.getByRole("heading", {
				name: "CVA — Credit valuation adjustment",
			}),
		).toBeInTheDocument();
		expect(
			screen.getAllByText(/Gregory, The xVA Challenge/).length,
		).toBeGreaterThan(3);
	});

	it("puts the same netting set without its collateral next to the CSA", () => {
		wrap(<AdjustmentsPanel data={book} />);
		expect(screen.getByText("Under the CSA")).toBeInTheDocument();
		expect(screen.getByText("Without collateral")).toBeInTheDocument();
		const cells = within(
			screen.getByRole("row", { name: /^CVA/ }),
		).getAllByRole("cell");
		const amount = (text: string | null) =>
			Number((text ?? "").replace(/[^0-9]/g, "").slice(0, 9));
		// The CSA leaves a fraction of the CVA.
		expect(amount(cells[1]!.textContent?.split("±")[0] ?? "")).toBeLessThan(
			amount(cells[2]!.textContent),
		);
	});

	it("gives each trade its three shares of the CVA", () => {
		wrap(<TradesTable data={swap} />);
		const row = screen.getByRole("row", { name: /Payer swap 10Y at par/ });
		// Alone, the three are the same number: the CVA of the set.
		expect(within(row).getAllByText("−24,632").length).toBe(3);
	});
});

describe("margin and capital", () => {
	it("says which method measured the capital, and why", () => {
		wrap(<MarginCapitalPanel data={swap} />);
		expect(
			screen.getByText("Standardised approach (SA-CCR)"),
		).toBeInTheDocument();
		expect(screen.getByText(swap.capital.method_reason)).toBeInTheDocument();
		// The probability of default is the historical rate of the rating.
		expect(
			screen.getByText(/Average one-year default rate of S&P's BBB/),
		).toBeInTheDocument();
		expect(screen.getByText(/No initial margin/)).toBeInTheDocument();
	});

	it("shows the initial margin with its model and its reason", () => {
		wrap(<MarginCapitalPanel data={book} />);
		expect(screen.getByText("ISDA SIMM")).toBeInTheDocument();
		expect(screen.getByText(book.initial_margin!.reason)).toBeInTheDocument();
		expect(screen.getByText("Expected initial margin")).toBeInTheDocument();
		expect(screen.getByText(/without collateral/)).toBeInTheDocument();
	});

	it("shows the margin received and the margin posted apart when they differ", () => {
		const im = book.initial_margin!;
		// The book is long an option: the bank receives more than it posts.
		expect(im.posted_today).toBeLessThan(im.today);
		const { container, unmount } = wrap(<MarginCapitalPanel data={book} />);
		for (const [label, value] of [
			["Margin received today", im.today],
			["Margin posted today", im.posted_today],
		] as const) {
			expect(container).toHaveTextContent(`${label}${amount(value)}`);
		}
		expect(screen.queryByText("Margin today")).not.toBeInTheDocument();
		// Each curve carries its own amounts: read in the table of the
		// first chart, the initial margin's.
		fireEvent.click(
			screen.getAllByRole("button", { name: "Toggle data table" })[0]!,
		);
		const [head, ...rows] = screen.getAllByRole("row");
		const cells = (row: HTMLElement) =>
			within(row)
				.getAllByRole(row === head ? "columnheader" : "cell")
				.map((c) => c.textContent?.replace(/[^\w]/g, ""));
		expect(cells(head!)).toEqual(["Date", "Received", "Posted"]);
		expect(rows.map((row) => cells(row).slice(1))).toEqual(
			im.expected.map((received, i) => [
				String(Math.round(received)),
				String(Math.round(im.expected_posted[i]!)),
			]),
		);
		unmount();

		// Swaps alone: one amount both ways, and one figure.
		const one = {
			...book,
			initial_margin: {
				...im,
				posted_today: im.today,
				expected_posted: im.expected,
			},
		};
		wrap(<MarginCapitalPanel data={one} />);
		expect(screen.getByText("Margin today")).toBeInTheDocument();
		expect(screen.getByText("received and posted")).toBeInTheDocument();
		expect(screen.queryByText("Margin posted today")).not.toBeInTheDocument();
	});
});

describe("leverage ratio", () => {
	const leverage = {
		ratio: 0.03,
		exposure_today: 210_000,
		tier1_today: 6_300,
		risk_based_tier1_today: 25_000,
		times: [0, 1],
		expected_exposure: [210_000, 260_000],
		expected_exposure_error: [0, 1_500],
		cost: { value: -17_633, error: 120 },
		risk_based_cost: { value: -76_971, error: 480 },
	};
	const control = <button type="button">Compute it</button>;

	it("is asked for only when the view turns it on", () => {
		expect(nettingSetRequest(DEFAULT_VIEW).capital).toBeUndefined();
		expect(
			nettingSetRequest({ ...DEFAULT_VIEW, leverage: true }).capital,
		).toMatchObject({ leverage_ratio: 0.03 });
	});

	it("stands next to the risk-based capital, not added to it", () => {
		wrap(
			<MarginCapitalPanel
				data={{ ...swap, capital: { ...swap.capital, leverage } }}
				leverageControl={control}
			/>,
		);
		expect(screen.getByText("Tier 1 at 3.0 %")).toBeInTheDocument();
		expect(screen.getByText("−17,633")).toBeInTheDocument();
		expect(screen.getByText("−76,971")).toBeInTheDocument();
		expect(screen.getByText(/alternatives, not a sum/)).toBeInTheDocument();
	});

	it("is offered only where SA-CCR measured the exposure", () => {
		const { unmount } = wrap(
			<MarginCapitalPanel data={swap} leverageControl={control} />,
		);
		expect(
			screen.getByRole("button", { name: "Compute it" }),
		).toBeInTheDocument();
		unmount();
		wrap(
			<MarginCapitalPanel
				data={{
					...swap,
					capital: { ...swap.capital, method: "internal_model" },
				}}
				leverageControl={control}
			/>,
		);
		expect(screen.queryByText("Leverage ratio")).not.toBeInTheDocument();
	});
});

describe("exposure", () => {
	it("shows the profile under the pricing measure, and the real-world one on demand", async () => {
		wrap(<ExposurePanel data={swap} />);
		expect(screen.getByText("Exposure profile")).toBeInTheDocument();
		const fan = "1–99 %, 5–95 % and 20–80 % of the value";
		expect(screen.getByText(fan)).toBeInTheDocument();
		expect(screen.getByText(amount(swap.exposure.epe))).toBeInTheDocument();
		// EPE, Effective EPE and the peak PFE with their errors.
		expect(screen.getByText("± 9,161")).toBeInTheDocument();
		expect(screen.getByText("± 6,623")).toBeInTheDocument();
		const peak = swap.exposure.pfe.indexOf(Math.max(...swap.exposure.pfe));
		expect(
			screen.getByText(`± ${amount(swap.exposure.pfe_error[peak])}`),
		).toBeInTheDocument();
		// The distribution behind the profiles, scenario by date (jsdom has no
		// WebGL: the surface degrades to its heatmap, the title stays).
		const surface = /Value of the netting set: scenario × time/;
		expect(screen.getAllByText(surface).length).toBeGreaterThan(0);
		await userEvent.click(
			screen.getByRole("button", { name: "Real-world measure" }),
		);
		// Other scenarios, another exposure, with its own fan (#154 P2).
		expect(swap.risk!.epe).not.toBe(swap.exposure.epe);
		expect(screen.getByText(amount(swap.risk!.epe))).toBeInTheDocument();
		expect(
			screen.getByText(`± ${amount(swap.risk!.epe_error)}`),
		).toBeInTheDocument();
		expect(screen.getByText(fan)).toBeInTheDocument();
		expect(screen.getAllByText(surface).length).toBeGreaterThan(0);
	});
});

describe("two currencies", () => {
	it("offers the portfolios in two currencies with the others", () => {
		wrap(
			<XvaControls options={options} view={DEFAULT_VIEW} onChange={() => {}} />,
		);
		const group = screen.getByRole("group", { name: "Portfolio" });
		expect(
			within(group).getByRole("button", {
				name: "One 10-year cross-currency swap",
			}),
		).toHaveAttribute(
			"title",
			expect.stringContaining("exchanged back at maturity"),
		);
		expect(
			within(group).getByRole("button", { name: "A book in two currencies" }),
		).toBeInTheDocument();
	});

	it("shows what the second currency rests on, estimates as estimates", () => {
		const foreign = ccs.market.foreign!;
		wrap(<ForeignMarketPanel market={foreign} domestic="USD" />);
		expect(
			screen.getByRole("heading", { name: "The second currency: EUR" }),
		).toBeInTheDocument();
		expect(screen.getByText(/EUR\/USD 1\.1225/)).toBeInTheDocument();
		// The volatility traded and the model's, expiry by expiry: equal at the
		// calibrated one, and the page shows where they are not.
		const vols = screen.getByRole("table", {
			name: "Volatility of EUR/USD, at the money",
		});
		const year = within(vols).getByRole("row", { name: /^1Y/ });
		expect(year).toHaveTextContent("calibrated");
		expect(year).toHaveTextContent("73");
		expect(within(year).getAllByText("6.8 %").length).toBe(2);
		const quarter = within(vols).getByRole("row", { name: /^3M/ });
		expect(quarter).toHaveTextContent("5.9 %");
		expect(quarter).toHaveTextContent("6.9 %");
		// Each correlation with its interval, and what an interval through
		// zero means.
		const correlations = screen.getByRole("table", {
			name: "Correlations, estimated on history",
		});
		const rates = within(correlations).getByRole("row", {
			name: /^USD rates with EUR rates/,
		});
		expect(rates).toHaveTextContent("+0.72");
		expect(rates).toHaveTextContent("+0.64 to +0.79");
		expect(
			within(correlations).getByRole("row", {
				name: /^USD rates with EUR\/USD/,
			}),
		).toHaveTextContent("−0.29 to +0.02");
		expect(
			screen.getByText(/the data do not tell the sign/),
		).toBeInTheDocument();
	});

	it("has the real-world measure too, with what it was drawn from", async () => {
		wrap(<ExposurePanel data={ccs} />);
		await userEvent.click(
			screen.getByRole("button", { name: "Real-world measure" }),
		);
		expect(screen.getByText(amount(ccs.risk!.epe))).toBeInTheDocument();
		// The fan and the surface are those of this measure.
		expect(
			screen.getByText("1–99 %, 5–95 % and 20–80 % of the value"),
		).toBeInTheDocument();
		expect(
			screen.getAllByText(/Value of the netting set: scenario × time/).length,
		).toBeGreaterThan(0);
		const table = screen.getByRole("table", {
			name: "What the real-world scenarios are drawn from",
		});
		const h = ccs.market.historical_currencies!;
		expect(
			within(table).getByRole("row", { name: /^EUR 3-month rate/ }),
		).toHaveTextContent(
			`${h.foreign.mean_reversion.toFixed(2)} ± ${h.foreign.mean_reversion_std_error!.toFixed(2)}`,
		);
		expect(
			within(table).getByRole("row", { name: /^EUR\/USD/ }),
		).toHaveTextContent("today's");
		expect(screen.queryByText(/None seen/)).not.toBeInTheDocument();
		// Why its correlations are not those shown with the second currency.
		expect(
			screen.getByText(
				new RegExp(
					`the 5-year ones from ${ccs.market.foreign!.correlation_start} to`,
				),
			),
		).toBeInTheDocument();
	});

	it("says which parameters were set, and which the history does not show", async () => {
		const h = ccs.market.historical_currencies!;
		wrap(
			<ExposurePanel
				data={{
					...ccs,
					market: {
						...ccs.market,
						historical_currencies: {
							...h,
							foreign: { ...h.foreign, mean_reversion: 0, long_run_rate: null },
							fx_drift: 0.02,
							overridden: ["fx_drift", "sigma"],
						},
					},
				}}
			/>,
		);
		await userEvent.click(
			screen.getByRole("button", { name: "Real-world measure" }),
		);
		const row = (name: RegExp) => screen.getByRole("row", { name });
		expect(row(/^EUR 3-month rate/)).toHaveTextContent("none seen");
		expect(
			screen.getByText(/“None seen” does not mean there is none/),
		).toBeInTheDocument();
		// The dollar rate shows one here: nothing to say of its longer history.
		expect(screen.queryByText(/reads a longer history/)).toBeNull();
		expect(row(/^USD 3-month rate/)).toHaveTextContent(/bp set/);
		expect(row(/^EUR\/USD/)).toHaveTextContent("2.0 % a year");
	});

	it("says that the dollar rate alone is read on a longer history", async () => {
		const h = ccs.market.historical_currencies!;
		wrap(
			<ExposurePanel
				data={{
					...ccs,
					market: {
						...ccs.market,
						historical_currencies: {
							...h,
							domestic: {
								...h.domestic,
								mean_reversion: 0,
								long_run_rate: null,
							},
						},
					},
				}}
			/>,
		);
		await userEvent.click(
			screen.getByRole("button", { name: "Real-world measure" }),
		);
		expect(screen.getByText(/reads a longer history/)).toBeInTheDocument();
	});

	it("has the pricing measure only without a usable history, and says why", () => {
		const reason = "The real-world measure could not be estimated.";
		wrap(
			<ExposurePanel data={{ ...ccs, risk: null, risk_unavailable: reason }} />,
		);
		expect(
			screen.queryByRole("button", { name: "Real-world measure" }),
		).not.toBeInTheDocument();
		expect(screen.getByText(reason)).toBeInTheDocument();
		// The exposure rises to the final exchange: its peak is at the end.
		const { ee, times } = ccs.exposure;
		const peak = times[ee.indexOf(Math.max(...ee))]!;
		expect(peak).toBeGreaterThan(9);
		expect(ccs.exposure.epe).toBeGreaterThan(2 * swap.exposure.epe);
	});

	it("values the trade in dollars and signs its CVA as a cost", () => {
		wrap(<TradesTable data={ccs} />);
		const row = screen.getByRole("row", { name: /Cross-currency swap 10Y/ });
		expect(row).toHaveTextContent("receives euros, pays dollars");
		expect(within(row).getAllByText("−68,302").length).toBe(3);
	});
});

describe("sensitivities", () => {
	const request = sensitivitiesRequest(DEFAULT_VIEW);

	it("are computed on demand, each with its error, with what they cost", async () => {
		wrap(<XvaSensitivities request={request} />);
		// Nothing is asked before the button.
		expect(screen.queryByText("Par swap rates")).not.toBeInTheDocument();
		await userEvent.click(
			screen.getByRole("button", { name: "Compute the sensitivities" }),
		);
		expect(await screen.findByText("Par swap rates")).toBeInTheDocument();
		expect(screen.getByText("7.8 valuations")).toBeInTheDocument();
		expect(
			screen.getByText(`${fixtures.sensitivities.bump_valuations} valuations`),
		).toBeInTheDocument();
		// One row per quote, per basis point, with ±.
		const rates = screen.getByRole("table", { name: /Par swap rates/ });
		const ten = within(rates).getByRole("row", { name: /^10Y/ });
		expect(ten).toHaveTextContent(/−\d/);
		expect(ten).toHaveTextContent("±");
		// SA-CVA from these sensitivities, and how they are computed.
		expect(screen.getByText("SA-CVA capital")).toBeInTheDocument();
		expect(
			screen.getByRole("heading", { name: "Adjoint differentiation" }),
		).toBeInTheDocument();
	});

	it("show the SA-CVA capital with every sensitivity hedged", async () => {
		const sa = fixtures.sensitivities.sa_cva;
		const hedged = {
			...Object.fromEntries(
				Object.entries(sa).filter(([k]) => k.startsWith("capital")),
			),
			capital: 1_234,
			market_risk_if_ineligible: 5_678,
		};
		server.use(
			http.post("*/api/xva/sensitivities", async ({ request: sent }) => {
				expect(await sent.json()).toMatchObject({
					cva_hedges: { interest_rate_delta: 1, credit_spread: 1 },
				});
				return HttpResponse.json({
					...fixtures.sensitivities,
					sa_cva: { ...sa, hedged },
				});
			}),
		);
		wrap(<XvaSensitivities request={request} />);
		await userEvent.click(
			screen.getByRole("button", { name: "Compute the sensitivities" }),
		);
		expect(
			await screen.findByRole("columnheader", { name: "Fully hedged" }),
		).toBeInTheDocument();
		expect(screen.getByText("1,234")).toBeInTheDocument();
		expect(screen.getByText(/they would add 5,678/)).toBeInTheDocument();
	});

	it("are to the quotes of both currencies, each volatility with its trades", async () => {
		const { swap_rates, swaption_vols, model_risks } = fixtures.sensitivities;
		server.use(
			http.post("*/api/xva/sensitivities", () =>
				HttpResponse.json({
					...fixtures.sensitivities,
					// The dollar side's labels beside a second factor.
					model_risks: model_risks.map((r) => ({
						...r,
						label: r.label.replace("Hull-White", "domestic Hull-White"),
					})),
					foreign_swap_rates: swap_rates.slice(0, 3),
					foreign_swaption_vols: swaption_vols
						.slice(0, 2)
						.map((r, k) => ({ ...r, trades: 7 + k })),
				}),
			),
		);
		wrap(<XvaSensitivities request={request} />);
		await userEvent.click(
			screen.getByRole("button", { name: "Compute the sensitivities" }),
		);
		const rates = await screen.findByRole("table", {
			name: /Par swap rates, EUR/,
		});
		expect(within(rates).getAllByRole("row")).toHaveLength(3);
		const vols = screen.getByRole("table", {
			name: /Swaption volatilities, EUR/,
		});
		expect(
			within(vols).getByRole("row", { name: /3M into 5Y\s*7 trades/ }),
		).toHaveTextContent("±");
		expect(
			screen.getByRole("table", { name: /Par swap rates, USD/ }),
		).toBeInTheDocument();
		const model = screen.getByRole("table", { name: /Model inputs, USD/ });
		expect(within(model).getAllByRole("row")).toHaveLength(2);
	});

	it("cover the MVA and the KVA when the answer has them", async () => {
		const { adjustments, swap_rates, others } = fixtures.sensitivities;
		const mva = { value: -4321, error: 12 };
		const zero = { value: 0, error: 0 };
		server.use(
			http.post("*/api/xva/sensitivities", () =>
				HttpResponse.json({
					...fixtures.sensitivities,
					adjustments: { ...adjustments, mva, kva: null },
					swap_rates: swap_rates.map((r) => ({
						...r,
						mva: { value: 123_000, error: 1000 },
					})),
					others: [
						...others.map((r) => ({ ...r, mva: zero })),
						{
							...others[0]!,
							label: "initial margin spread",
							level: 0.005,
							mva: { value: -864_200, error: 2400 },
						},
					],
				}),
			),
		);
		wrap(<XvaSensitivities request={request} />);
		await userEvent.click(
			screen.getByRole("button", { name: "Compute the sensitivities" }),
		);
		const group = await screen.findByRole("group", { name: "Adjustment" });
		// The KVA is not in this answer: it is not offered.
		expect(
			within(group)
				.getAllByRole("button")
				.map((b) => b.textContent),
		).toEqual(["CVA", "DVA", "FCA", "FBA", "MVA"]);
		await userEvent.click(within(group).getByRole("button", { name: "MVA" }));
		expect(screen.getByText("−4,321")).toBeInTheDocument();
		const rates = screen.getByRole("table", { name: /Par swap rates/ });
		expect(within(rates).getByRole("row", { name: /^10Y/ })).toHaveTextContent(
			"+12.3",
		);
		// Of the other inputs, only the one the MVA depends on; per basis point.
		const inputs = screen.getByRole("table", { name: /^Other inputs/ });
		expect(within(inputs).getAllByRole("row")).toHaveLength(2);
		expect(
			within(inputs).getByRole("row", { name: /^initial margin spread/ }),
		).toHaveTextContent("−86");
	});

	it("are asked for with the margin model of the page and its capital", async () => {
		const view = { ...DEFAULT_VIEW, csa: "im", margin: "regression" } as const;
		for (const asked of [nettingSetRequest(view), sensitivitiesRequest(view)])
			expect(asked.csa).toMatchObject({ initial_margin_model: "regression" });
		expect(sensitivitiesRequest(DEFAULT_VIEW).capital).toEqual({});
		// And under the wrong-way scenario of the valuation beside them.
		expect(sensitivitiesRequest({ ...view, wwr: 10 }).wrong_way_risk).toBe(10);
		// The choice shows with an initial margin only.
		const onChange = vi.fn();
		const { rerender } = wrap(
			<CsaTerms view={{ ...DEFAULT_VIEW, csa: "vm" }} onChange={onChange} />,
		);
		expect(screen.queryByText("Margin model")).not.toBeInTheDocument();
		rerender(
			<CsaTerms view={{ ...view, margin: "auto" }} onChange={onChange} />,
		);
		await userEvent.click(screen.getByRole("button", { name: "Regression" }));
		expect(onChange).toHaveBeenCalledWith({ margin: "regression" });
	});

	it("say why when the portfolio is not covered", async () => {
		server.use(
			http.post("*/api/xva/sensitivities", () =>
				HttpResponse.json(
					{
						code: "unprocessable",
						message:
							"This portfolio is made of scripts, which is not differentiated.",
						detail: null,
					},
					{ status: 422 },
				),
			),
		);
		wrap(<XvaSensitivities request={request} />);
		await userEvent.click(
			screen.getByRole("button", { name: "Compute the sensitivities" }),
		);
		// The message, and again in the technical detail under it.
		expect(
			(
				await screen.findAllByText(
					/made of scripts, which is not differentiated/,
				)
			).length,
		).toBeGreaterThan(0);
		expect(screen.queryByText("Par swap rates")).not.toBeInTheDocument();
	});
});
