import { render, screen } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import type { PositionMark } from "@/shared/api";
import * as fx from "@/shared/test/fixtures";
import { TooltipProvider } from "@/shared/ui";
import { HoldingsTable } from "./HoldingsTable";

/** A day P&L bridged over unmarked days says which mark it runs from (#173). */
const [equity, option] = fx.portfolioSnapshot().positions as PositionMark[];

const table = (positions: PositionMark[]) =>
	render(
		<TooltipProvider>
			<HoldingsTable
				positions={positions}
				base="EUR"
				readOnly
				onTrade={() => {}}
				onDelete={() => {}}
			/>
		</TooltipProvider>,
	);

describe("HoldingsTable", () => {
	it("dates a day P&L measured from an earlier mark", () => {
		table([{ ...equity!, day_pnl_since: "2026-07-02" }, option!]);
		expect(screen.getByText("since 2026-07-02")).toBeInTheDocument();
	});

	it("adds nothing when the previous business day was marked", () => {
		table([equity!, option!]);
		expect(screen.queryByText(/^since /)).not.toBeInTheDocument();
	});
});
