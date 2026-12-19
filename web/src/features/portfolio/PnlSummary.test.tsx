import { render, screen } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import type { PortfolioSnapshot } from "@/shared/api";
import * as fx from "@/shared/test/fixtures";
import { PnlSummary } from "./PnlSummary";

const snapshot = () => fx.portfolioSnapshot() as PortfolioSnapshot;

/** The portfolio's day P&L says when it covers more than a day (#173). */
describe("PnlSummary", () => {
	it("dates a day P&L that a position carries from an earlier mark", () => {
		const snap = snapshot();
		const [first, second] = snap.positions;
		render(
			<PnlSummary
				snap={{
					...snap,
					positions: [
						{ ...first!, day_pnl_since: "2026-07-03" },
						{ ...second!, day_pnl_since: "2026-07-02" },
					],
				}}
			/>,
		);
		expect(
			screen.getByText("covers several days: some positions since 2026-07-02"),
		).toBeInTheDocument();
		expect(
			screen.queryByText("since the previous business day's close"),
		).not.toBeInTheDocument();
	});

	it("is the move since the previous close when every position was marked", () => {
		render(<PnlSummary snap={snapshot()} />);
		expect(
			screen.getByText("since the previous business day's close"),
		).toBeInTheDocument();
	});
});
