import { QueryClientProvider } from "@tanstack/react-query";
import { render, screen, waitFor, within } from "@testing-library/react";
import { HttpResponse, http } from "msw";
import { describe, expect, it, vi } from "vitest";
import { makeQueryClient } from "@/shared/api";
import { server } from "@/shared/test/msw-server";
import type * as SharedUi from "@/shared/ui";
import { TickerSelect } from "./TickerSelect";

// The searchable popover is Radix + cmdk, which jsdom cannot open: render
// the options it is given as a plain list instead.
vi.mock("@/shared/ui", async (importOriginal) => ({
	...(await importOriginal<typeof SharedUi>()),
	Combobox: ({ options }: { options: { value: string }[] }) => (
		<ul aria-label="Tickers">
			{options.map((o) => (
				<li key={o.value}>{o.value}</li>
			))}
		</ul>
	),
}));

/**
 * Issue 401: in `optionsOnly` mode (the Pricing page) the picker asks the
 * API for the tickers with an option chain and hides the markets that have
 * none; elsewhere it keeps every member.
 */

const markets = [
	{
		id: "SP500",
		name: "S&P 500",
		currency: "USD",
		members: 500,
		has_options: true,
	},
	{
		id: "CAC40",
		name: "CAC 40",
		currency: "EUR",
		members: 40,
		has_options: false,
	},
];
const member = (ticker: string) => ({
	ticker,
	kind: "equity",
	currency: "USD",
});

function setup(optionsOnly: boolean, value = "") {
	const queries: string[] = [];
	server.use(
		http.get("*/market/markets", () => HttpResponse.json({ markets })),
		http.get("*/market/tickers", ({ request }) => {
			const q = new URL(request.url).searchParams;
			queries.push(q.toString());
			const list =
				q.get("with_options") === "true"
					? ["SPY", "AAPL"]
					: ["SPY", "AAPL", "DIA", "XOM"];
			return HttpResponse.json({ tickers: list, members: list.map(member) });
		}),
	);
	render(
		<QueryClientProvider client={makeQueryClient()}>
			<TickerSelect
				value={value}
				onChange={() => {}}
				optionsOnly={optionsOnly}
			/>
		</QueryClientProvider>,
	);
	return queries;
}

async function listed(expected: number): Promise<string[]> {
	const list = screen.getByRole("list", { name: "Tickers" });
	await waitFor(() =>
		expect(within(list).getAllByRole("listitem")).toHaveLength(expected),
	);
	return within(list)
		.getAllByRole("listitem")
		.map((o) => o.textContent ?? "");
}

describe("TickerSelect", () => {
	it("offers only the tickers with an option chain in optionsOnly mode", async () => {
		const queries = setup(true);
		await waitFor(() =>
			expect(queries).toContain("market=SP500&with_options=true"),
		);
		expect(await listed(2)).toEqual(["SPY", "AAPL"]);
	});

	it("hides the markets without option data in optionsOnly mode", async () => {
		setup(true);
		await waitFor(() =>
			expect(
				screen.getByRole("combobox", { name: "Market" }),
			).toHaveTextContent("S&P 500"),
		);
		const market = screen.getByRole("combobox", { name: "Market" });
		expect(within(market).queryByText("CAC 40")).toBeNull();
	});

	it("keeps every member and market otherwise", async () => {
		const queries = setup(false);
		await waitFor(() => expect(queries).toContain("market=SP500"));
		await screen.findByRole("option", { name: "CAC 40" });
		expect(await listed(4)).toEqual(["SPY", "AAPL", "DIA", "XOM"]);
	});

	it("still shows a selected ticker that has no chain (an old link)", async () => {
		const queries = setup(true, "XOM");
		await waitFor(() => expect(queries.length).toBeGreaterThan(0));
		expect(await listed(3)).toEqual(["XOM", "SPY", "AAPL"]);
	});
});
