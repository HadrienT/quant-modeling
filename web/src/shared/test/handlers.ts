import { HttpResponse, http } from "msw";
import * as fx from "./fixtures";
import backtest from "./backtest.fixtures.json";
import rates from "./rates.fixtures.json";
import desk from "./desk.fixtures.json";
import frtb from "./frtb.fixtures.json";
import maker from "./market-making.fixtures.json";
import xva from "./xva.fixtures.json";

/**
 * MSW handlers — serve the SAME fixtures to Vitest, Storybook and offline dev
 * (blueprint WP 02 §4, WP 12 pitfalls). `*` prefix so any base URL matches.
 */

const portfolios = new Map<string, ReturnType<typeof fx.portfolio>>();
const seed = fx.portfolio();
portfolios.set(seed.id, seed);

export const handlers = [
	http.get("*/health", () =>
		HttpResponse.json({ status: "ok", version: "mock" }),
	),

	http.get("*/market/tickers", ({ request }) =>
		HttpResponse.json(
			fx.marketTickers(new URL(request.url).searchParams.get("market")),
		),
	),

	http.get("*/market/fx/overview", ({ request }) => {
		const u = new URL(request.url).searchParams;
		return HttpResponse.json(
			fx.fxOverview(u.get("base") ?? "EUR", u.get("quote") ?? "USD"),
		);
	}),

	http.get("*/market/fx/history", ({ request }) => {
		const u = new URL(request.url).searchParams;
		return HttpResponse.json(
			fx.fxHistory(u.get("base") ?? "EUR", u.get("quote") ?? "USD"),
		);
	}),

	http.get("*/market/fx/correlation", ({ request }) =>
		HttpResponse.json(
			fx.fxCorrelation(new URL(request.url).searchParams.get("ticker") ?? ""),
		),
	),

	http.get("*/market/markets", () =>
		HttpResponse.json({ markets: fx.MARKETS }),
	),

	http.get("*/market/prices/history", ({ request }) => {
		const url = new URL(request.url);
		const ticker = url.searchParams.get("ticker") ?? "AAPL";
		return HttpResponse.json(fx.priceHistory(ticker));
	}),

	http.get("*/api/local-vol/raw-surface", ({ request }) => {
		const url = new URL(request.url);
		return HttpResponse.json(
			fx.rawIvSurface(url.searchParams.get("ticker") ?? "AAPL"),
		);
	}),

	http.get("*/api/local-vol/iv-surface", ({ request }) => {
		const url = new URL(request.url);
		return HttpResponse.json(
			fx.cleanedIvSurface(url.searchParams.get("ticker") ?? "AAPL"),
		);
	}),

	http.get("*/api/local-vol/surface", ({ request }) => {
		const url = new URL(request.url);
		return HttpResponse.json(
			fx.localVolSurface(url.searchParams.get("ticker") ?? "AAPL"),
		);
	}),

	http.get("*/market/rates/overview", ({ request }) => {
		const url = new URL(request.url);
		return HttpResponse.json(
			fx.ratesOverview(url.searchParams.get("currency") ?? "USD"),
		);
	}),

	http.get("*/market/rates/history", ({ request }) => {
		const url = new URL(request.url);
		return HttpResponse.json(
			fx.ratesHistory(
				url.searchParams.get("currency") ?? "USD",
				url.searchParams.get("series_id") ?? "ON",
			),
		);
	}),

	// A CPU-only server by default; tests of the GPU path override it.
	http.get("*/price/devices", () =>
		HttpResponse.json({ cpu: "Test CPU", gpus: [], gpu_compiled: false }),
	),
	http.get("*/api/assistant/status", () =>
		HttpResponse.json({
			state: "up",
			model: "claude-haiku-5-5",
			configured: true,
			detail: "The assistant is online.",
			checked_at: "2026-10-02T10:00:00Z",
		}),
	),

	// Rates: real responses of the API (dumped once), keyed by what the
	// request asks for. Before the catch-all pricing handler.
	http.get("*/api/market-making/status", () => HttpResponse.json(maker.status)),
	http.get("*/api/market-making/days", () => HttpResponse.json(maker.days)),
	http.get("*/api/market-making/minutes", () =>
		HttpResponse.json(maker.minutes),
	),
	http.get("*/api/market-making/fills", () => HttpResponse.json(maker.fills)),
	http.get("*/api/market-making/calibration", () =>
		HttpResponse.json(maker.calibration),
	),
	http.get("*/api/desk/report", () => HttpResponse.json(desk)),
	http.get("*/api/frtb/portfolios", () => HttpResponse.json(frtb.portfolios)),
	http.post("*/api/frtb/capital", async ({ request }) => {
		const body = (await request.json()) as { portfolio?: string };
		return HttpResponse.json(
			body.portfolio === "rates" ? frtb.rates : frtb.desk,
		);
	}),
	http.get("*/api/xva/portfolios", () => HttpResponse.json(xva.portfolios)),
	http.post("*/api/xva/netting-set", async ({ request }) => {
		const body = (await request.json()) as {
			csa?: unknown;
			portfolio?: string;
		};
		if (body.portfolio === "cross_currency")
			return HttpResponse.json(xva.cross_currency);
		return HttpResponse.json(body.csa ? xva.balanced_csa : xva.single_swap);
	}),
	http.post("*/api/xva/portfolio", () =>
		HttpResponse.json({
			...xva.single_swap,
			portfolio: "ledger",
			portfolio_label:
				"Northgate Bank (dealer): ISDA with CSA: variation margin",
			warnings: [
				"Trade 2: an option that is digital is left out of this netting set.",
			],
			market: {
				...xva.single_swap.market,
				equities: [
					{
						ticker: "^FCHI",
						spot: 8100,
						spot_as_of: "2026-10-09",
						dividend_yield: 0.03,
						dividend_as_of: "2026-10-01",
						market_volatility: 0.18,
						volatility_source:
							"SVI surface of the ^FCHI option chain of 2026-10-09",
						volatility_proxied: false,
						calibration_strike: 8200,
						calibration_expiry: 0.44,
						spot_volatility: 0.179,
						correlation: { value: 0.12, low: -0.04, high: 0.27, weeks: 156 },
						correlation_series: ["DGS5", "^FCHI closes"],
						correlation_start: "2023-10-13",
						correlation_end: "2026-10-09",
					},
				],
				equity_correlations: [],
			},
		}),
	),
	http.post("*/api/xva/portfolio/sensitivities", () =>
		HttpResponse.json({
			...xva.sensitivities,
			portfolio: "ledger",
			// A netting set with a share: its own sensitivities, and the equity
			// class of SA-CVA.
			sa_cva: {
				...xva.sensitivities.sa_cva,
				equities: [
					{
						name: "^FCHI",
						bucket: 11,
						bucket_source: "unassigned",
						delta: -20000,
						vega: -30000,
						delta_risk_weight: 0.7,
						vega_risk_weight: 1,
					},
				],
				capital_equity_delta: 14000,
				capital_equity_vega: 30000,
			},
			second_factor: [
				{
					...xva.sensitivities.swap_rates[0],
					label: "price of ^FCHI",
					level: 8100,
					move: 81,
					move_label: "+1 %",
				},
			],
		}),
	),
	http.post("*/api/xva/sensitivities", () =>
		HttpResponse.json(xva.sensitivities),
	),

	http.get("*/api/rates/quotes/:set", ({ params }) =>
		HttpResponse.json(rates.quotes[params.set as keyof typeof rates.quotes]),
	),
	http.post("*/api/rates/curves", async ({ request }) => {
		const body = (await request.json()) as { float_frequency: number };
		return HttpResponse.json(
			rates.curves[
				body.float_frequency === 1 ? "usd-sofr" : "eur-illustrative"
			],
		);
	}),
	http.post("*/price/rates/swap", () => HttpResponse.json(rates.swap)),
	http.post("*/price/rates/swaption", async ({ request }) => {
		const body = (await request.json()) as {
			swaption: { exercise?: "european" | "bermudan" };
		};
		return HttpResponse.json(
			rates.swaption[body.swaption.exercise ?? "european"],
		);
	}),

	http.post("*/price/*/convergence", () =>
		HttpResponse.json(fx.convergenceStudy()),
	),
	http.post("*/price/*", () => HttpResponse.json(fx.pricingResponse())),

	http.get("*/api/portfolios", () =>
		HttpResponse.json(
			[...portfolios.values()].map((p) => ({
				id: p.id,
				name: p.name,
				created_at: p.created_at,
				updated_at: p.updated_at,
				n_positions: p.instruments.length,
				total_value: 0,
			})),
		),
	),

	http.get("*/api/portfolios/:id", ({ params }) => {
		const p = portfolios.get(String(params.id));
		return p
			? HttpResponse.json(p)
			: HttpResponse.json(
					{ code: "not_found", message: "Portfolio not found" },
					{ status: 404 },
				);
	}),

	http.delete("*/api/portfolios/:id", ({ params }) =>
		portfolios.delete(String(params.id))
			? new HttpResponse(null, { status: 204 })
			: HttpResponse.json(
					{ code: "not_found", message: "Portfolio not found" },
					{ status: 404 },
				),
	),

	http.put("*/api/portfolios/:id", async ({ params, request }) => {
		const body = (await request.json()) as ReturnType<typeof fx.portfolio>;
		const saved = { ...body, id: String(params.id) };
		portfolios.set(saved.id, saved);
		return HttpResponse.json(saved);
	}),

	http.post("*/api/portfolio-valuation/rate-fx/quote", () =>
		HttpResponse.json(fx.rateFxQuote()),
	),
	http.get("*/api/portfolio-valuation/counterparty-examples", () =>
		HttpResponse.json(fx.counterpartyExamples()),
	),
	http.get("*/api/portfolio-valuation/demos", () =>
		HttpResponse.json(fx.portfolioDemos()),
	),
	http.post("*/api/portfolio-valuation/snapshot", () =>
		HttpResponse.json(fx.portfolioSnapshot()),
	),
	http.post("*/api/portfolio-valuation/history", () =>
		HttpResponse.json(fx.portfolioHistory()),
	),
	http.get("*/api/portfolio-valuation/close", ({ request }) => {
		const u = new URL(request.url).searchParams;
		return HttpResponse.json({
			ticker: u.get("ticker"),
			date: u.get("date"),
			close: 440,
			currency: "EUR",
		});
	}),

	http.get("*/api/backtest/universe", () =>
		HttpResponse.json(backtest.universe),
	),
	http.post("*/api/backtest/strategy", () =>
		HttpResponse.json(backtest.strategy),
	),
	http.post("*/api/backtest/validation", () =>
		HttpResponse.json(backtest.validation),
	),

	http.post("*/api/auth/login", async ({ request }) => {
		const body = (await request.json()) as { username?: string };
		return HttpResponse.json({
			token: "mock.jwt.token",
			username: body.username ?? "demo",
		});
	}),
	http.post("*/api/auth/register", async ({ request }) => {
		const body = (await request.json()) as { username?: string };
		return HttpResponse.json(
			{ token: "mock.jwt.token", username: body.username ?? "demo" },
			{ status: 201 },
		);
	}),
	// Every page shown, until a test hides some.
	http.get("*/api/site/pages", () => HttpResponse.json({ hidden: [] })),
	// The live figures are optional everywhere they appear: a test that
	// needs them overrides this with server.use.
	http.get("*/api/site/infrastructure", () =>
		HttpResponse.json({ detail: "not in tests" }, { status: 503 }),
	),
	// The code figures are a deployment artefact (web/public/code-stats.json),
	// absent from a dev build: the home page asks for them (issue 727).
	http.get("*/code-stats.json", () => new HttpResponse(null, { status: 404 })),

	http.get("*/api/auth/me", ({ request }) => {
		const auth = request.headers.get("Authorization");
		return auth
			? HttpResponse.json({
					username: "google:1234567890",
					email: "alice@example.com",
					provider: "google",
					created_at: "2026-09-19T10:00:00+00:00",
				})
			: HttpResponse.json(
					{ code: "unauthorized", message: "Invalid token" },
					{ status: 401 },
				);
	}),
];
