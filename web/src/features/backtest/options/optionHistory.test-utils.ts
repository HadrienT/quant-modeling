import { http, HttpResponse } from "msw";
import type { OptionHistory } from "@/shared/api";

type Spans = OptionHistory["sources"];

const held = (root: string, sources: Spans): OptionHistory => ({
	root,
	first: sources[0]!.first,
	last: sources.at(-1)!.last,
	sources,
	european: root.startsWith("SPX"),
	max_years: root.startsWith("SPX") ? 2 : 5,
});

const THETADATA: Spans[number] = {
	source: "thetadata",
	first: "2023-06-01",
	last: "2026-12-30",
};
const INDEX: Spans = [
	{ source: "optionsdx", first: "2010-01-04", last: "2023-05-31" },
	THETADATA,
];

/** What `GET /api/backtest/options/history` lists in the tests. */
export const HISTORIES: OptionHistory[] = [
	held("SPX", INDEX),
	held("SPXW", INDEX),
	held("MSFT", [THETADATA]),
];

export const optionHistory = (histories = HISTORIES) =>
	http.get("*/api/backtest/options/history", () =>
		HttpResponse.json(histories),
	);
