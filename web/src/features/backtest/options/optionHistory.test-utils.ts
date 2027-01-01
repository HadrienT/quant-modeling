import { http, HttpResponse } from "msw";
import type { OptionHistory } from "@/shared/api";

const held = (
	root: string,
	source: string,
	first: string,
	last: string,
): OptionHistory => ({
	root,
	source,
	first,
	last,
	european: root.startsWith("SPX"),
	max_years: root.startsWith("SPX") ? 2 : 5,
});

/** What `GET /api/backtest/options/history` lists in the tests. */
export const HISTORIES: OptionHistory[] = [
	held("SPX", "thetadata", "2023-06-01", "2026-12-30"),
	held("SPX", "optionsdx", "2010-01-04", "2023-12-29"),
	held("SPXW", "thetadata", "2023-06-01", "2026-12-30"),
	held("MSFT", "thetadata", "2023-06-01", "2026-12-30"),
];

export const optionHistory = (histories = HISTORIES) =>
	http.get("*/api/backtest/options/history", () =>
		HttpResponse.json(histories),
	);
