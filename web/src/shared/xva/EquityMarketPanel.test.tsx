import { render, screen, within } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import type { XvaEquityMarket } from "@/shared/api";
import { EquityMarketPanel } from "./EquityMarketPanel";

const share = (
	ticker: string,
	more: Partial<XvaEquityMarket> = {},
): XvaEquityMarket => ({
	ticker,
	spot: 100,
	spot_as_of: "2026-09-30",
	dividend_yield: 0.015,
	dividend_as_of: "2026-09-25",
	market_volatility: 0.25,
	volatility_source: `SVI surface of the ${ticker} option chain`,
	volatility_proxied: false,
	calibration_strike: 105,
	calibration_expiry: 2,
	spot_volatility: 0.248,
	correlation: { value: 0.12, low: -0.04, high: 0.27, weeks: 150 },
	correlation_series: ["DGS5", `${ticker} closes`],
	correlation_start: "2023-10-13",
	correlation_end: "2026-09-30",
	...more,
});

describe("EquityMarketPanel", () => {
	it("shows nothing without a share", () => {
		const { container } = render(
			<EquityMarketPanel markets={[]} correlations={[]} />,
		);
		expect(container).toBeEmptyDOMElement();
	});

	it("describes one share in a sentence", () => {
		render(<EquityMarketPanel markets={[share("AAA")]} correlations={[]} />);
		expect(
			screen.getByRole("heading", { name: "The share: AAA" }),
		).toBeInTheDocument();
		expect(screen.queryByRole("table")).toBeNull();
	});

	it("gives several shares a row each, and their correlation", () => {
		render(
			<EquityMarketPanel
				markets={[share("AAA"), share("BBB", { volatility_proxied: true })]}
				correlations={[
					{
						first: "AAA",
						second: "BBB",
						estimate: { value: 0.61, low: 0.5, high: 0.7, weeks: 150 },
					},
				]}
			/>,
		);
		expect(
			screen.getByRole("heading", { name: "The shares: AAA, BBB" }),
		).toBeInTheDocument();
		const bbb = screen.getByRole("row", { name: /^BBB/ });
		expect(within(bbb).getByText("25.0 % (proxy)")).toBeInTheDocument();
		const pair = screen.getByRole("row", { name: /^AAA, BBB/ });
		expect(pair).toHaveTextContent("+0.61 [+0.50, +0.70]");
		expect(screen.queryByText("With the euro rate")).toBeNull();
	});

	it("says how the shares move with the euro when there are trades in it", () => {
		const euro = {
			correlation_foreign_rate: {
				value: 0.21,
				low: 0.05,
				high: 0.35,
				weeks: 150,
			},
			correlation_fx: { value: -0.33, low: -0.46, high: -0.18, weeks: 150 },
		};
		const { rerender } = render(
			<EquityMarketPanel markets={[share("AAA", euro)]} correlations={[]} />,
		);
		expect(
			screen.getByText(/euro rate \+0\.21 \[\+0\.05, \+0\.35\]/),
		).toHaveTextContent("in dollars −0.33 [−0.46, −0.18]");
		rerender(
			<EquityMarketPanel
				markets={[share("AAA", euro), share("BBB", euro)]}
				correlations={[]}
			/>,
		);
		expect(
			screen.getByRole("columnheader", { name: "With the euro in dollars" }),
		).toBeInTheDocument();
		expect(screen.getByRole("row", { name: /^BBB/ })).toHaveTextContent(
			"−0.33 [−0.46, −0.18]",
		);
	});
});
