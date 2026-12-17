import { render, screen } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import type { Trade } from "@/shared/api";
import * as fx from "@/shared/test/fixtures";
import { TransactionsTable } from "./TransactionsTable";

/**
 * Trades of one day, booked less than a second apart and stamped in the
 * three stored formats (#738): newest first by instant, not by text (as
 * text, `...05Z` would sort before `...05.4` in a descending sort).
 */
const pf = fx.portfolio();
const base = pf.transactions[0]!;
const trade = (note: string, created_at: string): Trade => ({
	...base,
	id: note,
	trade_date: "2026-09-01",
	note,
	created_at,
});

describe("TransactionsTable", () => {
	it("lists trades of the same day newest first, by instant", () => {
		const trades = [
			trade("first", "2026-09-01T10:00:05Z"),
			trade("third", "2026-09-01T10:00:05.400000"),
			trade("second", "2026-09-01T10:00:05.2+00:00"),
			{
				...trade("older day", "2026-09-02T00:00:00Z"),
				trade_date: "2026-08-31",
			},
		];
		render(
			<TransactionsTable
				trades={trades}
				instruments={pf.instruments}
				currencies={{}}
				onDelete={() => {}}
				readOnly
			/>,
		);
		const notes = screen
			.getAllByRole("row")
			.slice(1)
			.map((r) => r.lastElementChild?.previousElementSibling?.textContent);
		expect(notes).toEqual(["third", "second", "first", "older day"]);
	});
});
