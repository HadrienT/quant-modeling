import { QueryClientProvider } from "@tanstack/react-query";
import { render, screen, waitFor } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { http, HttpResponse } from "msw";
import { useState } from "react";
import { afterEach, describe, expect, it } from "vitest";
import { makeQueryClient, queryKeys, setAuthToken } from "@/shared/api";
import { __TOKEN_KEY, SessionProvider } from "@/shared/session";
import fixture from "@/shared/test/backtest-options.fixture.json";
import { server } from "@/shared/test/msw-server";
import { TooltipProvider } from "@/shared/ui";
import { FamilyPanel } from "../family/FamilyPanel";
import { ledger } from "../family/familyApi.test-utils";
import { useResearchFamily } from "../family/useResearchFamily";
import { optionHistory } from "./optionHistory.test-utils";
import { OptionsSection } from "./OptionsSection";
import { useOptionsRun } from "./useOptionsRun";

/**
 * The Options section in a research family (issue 1045): a signed-in run
 * carries `?family=`, the page says which trial it is, and the family's count
 * is read again when the task ends, a failed one included.
 */

function Page() {
	const family = useResearchFamily();
	const run = useOptionsRun();
	const [open, setOpen] = useState(true);
	return (
		<>
			<FamilyPanel choice={family} />
			<button type="button" onClick={() => setOpen(!open)}>
				Switch section
			</button>
			{open && <OptionsSection family={family} run={run} />}
		</>
	);
}

const show = (client = makeQueryClient()) =>
	render(
		<QueryClientProvider client={client}>
			<SessionProvider>
				<TooltipProvider delayDuration={0}>
					<Page />
				</TooltipProvider>
			</SessionProvider>
		</QueryClientProvider>,
	);

/** The options task on top of the in-memory ledger: its row is written when
 * the task ends. */
function optionsApi(end: "done" | "failed", runningPolls = 0) {
	let polls = 0;
	const state = ledger();
	const asked: (string | null)[] = [];
	const task = { id: "t1", kind: "options", step: "", ahead: 0 };
	server.use(
		optionHistory(),
		http.post("*/api/backtest/options", ({ request }) => {
			asked.push(new URL(request.url).searchParams.get("family"));
			return HttpResponse.json(
				{ ...task, status: "queued", progress: 0 },
				{ status: 202 },
			);
		}),
		http.get("*/api/backtest/tasks/t1", () => {
			if (polls++ < runningPolls)
				return HttpResponse.json({ ...task, status: "running", progress: 0.5 });
			const f = state.families.find((x) => x.id === asked[0]);
			if (f) Object.assign(f, { trials: 1, failed: end === "failed" ? 1 : 0 });
			return HttpResponse.json({
				...task,
				status: end,
				progress: 1,
				error: end === "failed" ? "No SPX forwards." : null,
				options: end === "done" && {
					...fixture,
					family: f && {
						family_id: f.id,
						family_name: f.name,
						trial_ids: [1],
						recorded: 1,
						failed: 0,
						added: true,
					},
				},
			});
		}),
	);
	return asked;
}

function signIn() {
	localStorage.setItem(__TOKEN_KEY, "token");
	setAuthToken("token");
	server.use(
		http.get("*/auth/me", () => HttpResponse.json({ username: "alice" })),
	);
}

const run = async () => {
	const button = await screen.findByRole("button", {
		name: "Run the option strategy",
	});
	await waitFor(() => expect(button).toBeEnabled());
	await userEvent.click(button);
};

afterEach(() => {
	server.resetHandlers();
	localStorage.clear();
	setAuthToken(null);
});

describe("options in a research family", () => {
	it("records a signed-in run and says which trial it is", async () => {
		signIn();
		const asked = optionsApi("done");
		// A report read before the run: its N is no longer the family's.
		const client = makeQueryClient();
		const report = [...queryKeys.backtest.reports(), "read before"];
		client.setQueryData(report, {});
		show(client);
		await run();
		expect(await screen.findByText(/Recorded as trial/)).toHaveTextContent(
			"#1 of Default family",
		);
		expect(client.getQueryState(report)?.isInvalidated).toBe(true);
		expect(asked).toEqual(["f1"]);
		expect(await screen.findByText("1 trials · 0 failed")).toBeInTheDocument();
	});

	it("counts a failed run too", async () => {
		signIn();
		optionsApi("failed");
		show();
		await run();
		expect(await screen.findByText("No SPX forwards.")).toBeInTheDocument();
		expect(await screen.findByText("1 trials · 1 failed")).toBeInTheDocument();
	});

	it("follows the run when another section is opened", async () => {
		signIn();
		optionsApi("done", 1);
		show();
		await run();
		await screen.findByRole("progressbar");
		const other = screen.getByRole("button", { name: "Switch section" });
		await userEvent.click(other);
		expect(
			await screen.findByText("1 trials · 0 failed", {}, { timeout: 4000 }),
		).toBeInTheDocument();
		await userEvent.click(other);
		expect(await screen.findByText(/Recorded as trial/)).toBeInTheDocument();
	});

	it("follows a run whose section is left before the server answers", async () => {
		signIn();
		optionsApi("done");
		let answer = () => {};
		const held = new Promise<void>((resolve) => (answer = resolve));
		server.use(
			http.post("*/api/backtest/options", async () => {
				await held; // then the handler of optionsApi answers
			}),
		);
		show();
		const script = await screen.findByLabelText("Strategy script");
		await userEvent.type(script, "# mine");
		await run();
		const other = screen.getByRole("button", { name: "Switch section" });
		await userEvent.click(other);
		answer();
		expect(await screen.findByText("1 trials · 0 failed")).toBeInTheDocument();
		await userEvent.click(other);
		expect(await screen.findByText(/Recorded as trial/)).toBeInTheDocument();
		// Under the form that produced it, not the default one.
		expect(
			(screen.getByLabelText("Strategy script") as HTMLTextAreaElement).value,
		).toContain("# mine");
	});

	it("waits for the family before it lets a signed-in run start", async () => {
		signIn();
		const asked = optionsApi("done");
		let answer = () => {};
		const held = new Promise<void>((resolve) => (answer = resolve));
		server.use(
			http.post("*/api/backtest/families/default", async () => {
				await held; // then the ledger's own handler answers
			}),
		);
		show();
		const button = await screen.findByRole("button", { name: "Running…" });
		expect(button).toBeDisabled();
		answer();
		await run();
		await screen.findByText(/Recorded as trial/);
		expect(asked).toEqual(["f1"]);
	});

	it("runs outside any family for a visitor", async () => {
		const asked = optionsApi("done");
		show();
		await run();
		expect(await screen.findByText(/Final equity/)).toBeInTheDocument();
		expect(asked).toEqual([null]);
		expect(screen.queryByText(/Recorded as trial/)).toBeNull();
	});
});
