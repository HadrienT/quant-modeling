import { QueryClientProvider } from "@tanstack/react-query";
import { render, screen } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { http, HttpResponse } from "msw";
import { afterEach, describe, expect, it } from "vitest";
import type { BacktestOptionStarts } from "@/shared/api";
import { makeQueryClient } from "@/shared/api";
import { server } from "@/shared/test/msw-server";
import { TooltipProvider } from "@/shared/ui";
import { DEFAULT_FORM, optionsRequest } from "./form";
import { StartDays } from "./StartDays";

/** The first-day comparison: nothing runs until it is asked, then the same
 * request goes to its own route and the range is read back. */

const FOUND: BacktestOptionStarts = {
	starts: ["2024-01-02", "2024-01-03", "2024-01-04"],
	growth: [0.204, 0.294, 0.276],
	measured_from: "2024-01-04",
	measured_to: "2025-12-31",
	cycle: 3,
	lowest: 0.204,
	median: 0.276,
	highest: 0.294,
	data: { root: "SPX", sources: [], fingerprints: { options: "abc" } },
	engine: { version: "0.1.0", git_sha: "04a53db" } as never,
	compute_ms: 10,
};

function api(end: object) {
	const asked: unknown[] = [];
	const task = { id: "s1", kind: "option_starts", step: "", ahead: 0 };
	server.use(
		http.post("*/api/backtest/options/starts", async ({ request }) => {
			asked.push(await request.json());
			return HttpResponse.json(
				{ ...task, status: "queued", progress: 0 },
				{ status: 202 },
			);
		}),
		http.get("*/api/backtest/tasks/s1", () =>
			HttpResponse.json({ ...task, progress: 1, ...end }),
		),
	);
	return asked;
}

const show = () =>
	render(
		<QueryClientProvider client={makeQueryClient()}>
			<TooltipProvider>
				<StartDays form={DEFAULT_FORM} />
			</TooltipProvider>
		</QueryClientProvider>,
	);

afterEach(() => server.resetHandlers());

describe("dependence on the first day", () => {
	it("runs on demand, on the request of the run, and gives the range", async () => {
		const asked = api({ status: "done", option_starts: FOUND });
		show();
		expect(asked).toEqual([]);
		await userEvent.click(
			screen.getByRole("button", { name: "Compare first days" }),
		);
		expect(
			await screen.findByText(/moves the growth by 9.0 points/),
		).toBeInTheDocument();
		expect(asked).toEqual([optionsRequest(DEFAULT_FORM)]);
		expect(screen.getByRole("region")).toHaveTextContent(
			"Lowest20.4%Median27.6%Highest29.4%This run20.4%",
		);
		expect(screen.getByText(/not a confidence interval/)).toBeInTheDocument();
	});

	it("says why it cannot run, and lets one try again", async () => {
		api({ status: "failed", error: "Ask for a longer period." });
		show();
		await userEvent.click(
			screen.getByRole("button", { name: "Compare first days" }),
		);
		expect(
			await screen.findByText("Ask for a longer period."),
		).toBeInTheDocument();
		expect(screen.getByRole("button", { name: "Try again" })).toBeEnabled();
	});
});
