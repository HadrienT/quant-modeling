import { QueryClientProvider } from "@tanstack/react-query";
import { render, screen, within } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { HttpResponse, http } from "msw";
import { describe, expect, it } from "vitest";
import { type BacktestTask, makeQueryClient } from "@/shared/api";
import fixture from "@/shared/test/hedging.fixture.json";
import { server } from "@/shared/test/msw-server";
import { HedgingSection } from "./HedgingSection";
import { DEFAULT_FORM, hedgingRequest, withInterval } from "./hedging";
import {
	bestFrequency,
	type FrequencyPoint,
	focusOf,
	oneIn,
	quote,
} from "./hedgingReading";
import { HedgingVerdict } from "./HedgingVerdict";

/**
 * The hedging tab against an answer recorded from the real API
 * (shared/test/hedging.fixture.json, a Black-Scholes world): the task is
 * started, followed, and its result shown, every mean and standard
 * deviation with its interval.
 */

const done = fixture as unknown as BacktestTask;

function wrap(ui: React.ReactNode) {
	return render(
		<QueryClientProvider client={makeQueryClient()}>{ui}</QueryClientProvider>,
	);
}

describe("the price a margin is added to", () => {
	const data = done.hedging!;
	const h = focusOf(data);

	it("is named after the hedge volatility for the fixed volatility method", () => {
		const fixed = { ...h, hedge: "black_scholes_fixed" as const };
		const { unmount } = render(
			<HedgingVerdict
				data={{ ...data, focus: fixed.hedge, hedges: [fixed] }}
			/>,
		);
		expect(document.body.textContent).toContain(
			"price at the hedge volatility",
		);
		expect(document.body.textContent).not.toContain("fair price");
		unmount();
		const implied = { ...h, hedge: "black_scholes_implied" as const };
		render(
			<HedgingVerdict
				data={{ ...data, focus: implied.hedge, hedges: [implied] }}
			/>,
		);
		expect(document.body.textContent).toContain("fair price");
		expect(document.body.textContent).not.toContain("hedge volatility");
	});

	it("gives no volatility when the vega is too small to convert the margin", () => {
		const margin = 0.5;
		const normal = { ...h, inception_volatility: 0.2, inception_vega: 20 };
		expect(quote(data, normal, margin).volatility).toBeCloseTo(0.225);
		for (const inception_vega of [0, 1e-6])
			expect(
				quote(data, { ...normal, inception_vega }, margin).volatility,
			).toBeNull();
	});
});

describe("hedging request", () => {
	it("sends fractions, the world's model and its ticker only when calibrated", () => {
		const r = hedgingRequest(DEFAULT_FORM);
		expect(r.world!.model).toBe("heston");
		expect(r.world!.ticker).toBeNull();
		expect(r.strike).toBeCloseTo(1);
		expect(r.world!.rate).toBeCloseTo(0.04);
		const onTicker = hedgingRequest({
			...DEFAULT_FORM,
			world: "ticker",
			ticker: " spy ",
		});
		expect(onTicker.world).toMatchObject({ model: "heston", ticker: "SPY" });
		const bs = hedgingRequest({
			...DEFAULT_FORM,
			world: "black_scholes",
			costBps: "5",
		});
		expect(bs.world!.model).toBe("black_scholes");
		expect(bs.cost_rate).toBeCloseTo(0.0005);
	});

	it("sends the side, the jumps, the second option and a method that is ticked", () => {
		const r = hedgingRequest({
			...DEFAULT_FORM,
			world: "bates",
			hedges: ["true_model"],
			vega: true,
		});
		expect(r.side).toBe("seller");
		expect(r.world).toMatchObject({
			model: "bates",
			jump_intensity: 1,
			jump_mean: -0.1,
			jump_vol: 0.1,
		});
		expect(r.focus).toBe("true_model");
		expect(r.loss_probability).toBeCloseTo(0.05);
		expect(r.vega_hedge).toEqual({ strike: 1, maturity: 1, cost_rate: 0.01 });
		expect(hedgingRequest(DEFAULT_FORM).vega_hedge).toBeNull();
	});

	it("stops at the fewest rebalancings as good as the best", () => {
		const point = (rebalances: number, value: number) =>
			({
				rebalances,
				margins: {
					loss_probability: { value, lower: value - 0.1, upper: value + 0.1 },
				},
			}) as unknown as FrequencyPoint;
		const at = (values: number[]) =>
			bestFrequency(values.map((v, i) => point(10 * (i + 1), v)));
		expect(at([3, 2.05, 2, 2.3])).toBe(1); // within the lowest's interval
		expect(at([3, 2.5, 2])).toBe(2);
		expect(oneIn(0.05)).toBe("1 time in 20");
		expect(oneIn(0.03)).toBe("3.0% of the time");
	});

	it("writes a metric as its value and its half-width", () => {
		const m = {
			value: -0.5,
			lower: -0.6,
			upper: -0.4,
			standard_error: 0.05,
			confidence: 0.95,
			method: "",
			convention: "",
		};
		expect(withInterval(m)).toBe("−0.500 ± 0.100");
		expect(withInterval(null)).toBe("n/a");
	});
});

describe("hedging section", () => {
	it("starts a task, follows it and shows every hedge with its intervals", async () => {
		const bodies: unknown[] = [];
		server.use(
			http.post("*/api/backtest/hedging", async ({ request }) => {
				bodies.push(await request.json());
				return HttpResponse.json(
					{ ...done, status: "queued", progress: 0, hedging: null },
					{ status: 202 },
				);
			}),
			http.get("*/api/backtest/tasks/t1", () => HttpResponse.json(done)),
		);
		wrap(<HedgingSection />);
		await userEvent.click(
			screen.getByRole("button", { name: /run the hedging backtest/i }),
		);
		await screen.findByText("Derman-Kamal floor");
		const table = screen
			.getAllByRole("table")
			.find((t) => t.textContent?.includes("Derman-Kamal floor"))!;
		expect(bodies).toHaveLength(1);
		for (const h of done.hedging!.hedges) {
			const row = within(table)
				.getAllByRole("row")
				.find((r) => r.textContent?.includes(withInterval(h.mean)));
			expect(row, h.hedge).toBeTruthy();
			expect(row!.textContent).toContain(withInterval(h.standard_deviation));
		}
		expect(screen.getByText(/fitted on another seed/)).toBeInTheDocument();
		// The answer first: the price to ask is the fair price plus the margin.
		const focus = done.hedging!.hedges.find(
			(h) => h.hedge === done.hedging!.focus,
		)!;
		const ask = done.hedging!.premium + focus.margins.loss_probability.value!;
		expect(screen.getByText("Price to ask")).toBeInTheDocument();
		expect(screen.getAllByText(ask.toFixed(2)).length).toBeGreaterThan(0);
		expect(screen.getByText("How to read this chart")).toBeInTheDocument();
		expect(
			screen.getByText("How often to rebalance the hedge"),
		).toBeInTheDocument();
		expect(screen.getByText("Adding a second option")).toBeInTheDocument();
	});
});
