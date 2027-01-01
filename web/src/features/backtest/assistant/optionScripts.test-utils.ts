import { http, HttpResponse } from "msw";
import { server } from "@/shared/test/msw-server";

export const SCRIPT =
	'strategy "MSFT covered call"\nunderlying MSFT\nschedule roll at_expiry\noptions short call(expiry=nearest, days=30, strike=moneyness, value=101%)\nsize covered(100%)\ncosts fill(half_spread=50%)';
/** A valid covered call, as the assistant proposes it. */
export const PROPOSAL = {
	type: "script",
	script: SCRIPT,
	valid: true,
	errors: [],
	read_back: "A call on MSFT, 101% of the forward.",
	fingerprint: "b".repeat(64),
	warm_up: "0 days",
	universe: null,
	underlying: "MSFT",
};

/** An option run that ends at once; the requests made are returned. */
export const runs = (end: object) => {
	const asked: Record<string, unknown>[] = [];
	const task = { id: "t1", kind: "options", step: "", ahead: 0, progress: 1 };
	server.use(
		http.post("*/api/backtest/options", async ({ request }) => {
			asked.push((await request.json()) as Record<string, unknown>);
			return HttpResponse.json({ ...task, status: "queued" }, { status: 202 });
		}),
		http.get("*/api/backtest/tasks/t1", () =>
			HttpResponse.json({ ...task, ...end }),
		),
	);
	return asked;
};
