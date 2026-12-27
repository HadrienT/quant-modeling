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
	});
});
