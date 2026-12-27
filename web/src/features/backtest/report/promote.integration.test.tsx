import { createHash } from "node:crypto";
import { QueryClientProvider } from "@tanstack/react-query";
import { render, screen, within } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { http, HttpResponse } from "msw";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import {
	type BacktestPromotion,
	type BacktestStrategyReport,
	makeQueryClient,
} from "@/shared/api";
import { __TOKEN_KEY, SessionProvider } from "@/shared/session";
import promotionFixture from "@/shared/test/backtest-promotion.fixture.json";
import fixture from "@/shared/test/backtest-report.fixture.json";
import { server } from "@/shared/test/msw-server";
import { PromotePanel } from "./PromotePanel";

/**
 * The Promote action of the strategy report (issue 625, ADR-012): offered
 * on a report of a research family to a signed-in account, it shows every
 * check, passed or failed, and downloads the package only when all pass.
 */

// jsdom has no object URLs: the download is observed through these.
const create = vi.fn((_file: Blob) => "blob:package");
beforeEach(() => {
	create.mockClear();
	URL.createObjectURL = create;
	URL.revokeObjectURL = vi.fn();
});

afterEach(() => {
	server.resetHandlers();
	localStorage.removeItem(__TOKEN_KEY);
	vi.restoreAllMocks();
});

const base = fixture as unknown as BacktestStrategyReport;
const inFamily: BacktestStrategyReport = {
	...base,
	trials: 5,
	family: {
		family_id: "f1",
		family_name: "Allocation methods",
		trial_ids: [7],
		recorded: 7,
		failed: 0,
		columns: 5,
		chosen_trial: 4,
		not_aligned: 0,
		other_trials: 0,
		duplicates: 2,
		up_to: 9,
		added: false,
		note: "",
	},
};

const check = (key: string, label: string, passed: boolean, detail: string) =>
	({ key, kind: "criterion", label, passed, detail, source: null }) as const;

const refused: BacktestPromotion = {
	promotable: false,
	checks: [
		check("deflated_sharpe_ratio", "Deflated Sharpe ratio", true, "0.9959"),
		check(
			"probability_of_backtest_overfitting",
			"Probability of backtest overfitting",
			false,
			"0.5808 over 5 trial(s), must not exceed 0.05",
		),
	],
	refusal: "Not promoted: probability of backtest overfitting, 0.5808",
	package: null,
	package_json: null,
	package_sha256: null,
	filename: null,
};

const sha256 = (data: Buffer) =>
	createHash("sha256").update(data).digest("hex");

/** The bytes of a file the page saved (jsdom's Blob has no arrayBuffer). */
function bytes(file: Blob): Promise<Buffer> {
	return new Promise((resolve, reject) => {
		const reader = new FileReader();
		reader.onload = () => resolve(Buffer.from(reader.result as ArrayBuffer));
		reader.onerror = () => reject(reader.error);
		reader.readAsArrayBuffer(file);
	});
}

function wrap(report: BacktestStrategyReport) {
	return render(
		<QueryClientProvider client={makeQueryClient()}>
			<SessionProvider>
				<PromotePanel report={report} />
			</SessionProvider>
		</QueryClientProvider>,
	);
}

function signIn() {
	localStorage.setItem(__TOKEN_KEY, "mock.jwt.token");
	server.use(
		http.get("*/api/auth/me", () => HttpResponse.json({ username: "alice" })),
	);
}

describe("promotion to quant-trading", () => {
	it("is not offered on a report outside a research family", () => {
		wrap(base);
		const panel = screen.getByRole("region", {
			name: "Promotion to quant-trading",
		});
		expect(within(panel).queryByRole("button")).toBeNull();
		expect(panel).toHaveTextContent(/run in a research family/);
	});

	it("asks a visitor to sign in", async () => {
		wrap(inFamily);
		expect(
			await screen.findByRole("button", { name: "Sign in to promote" }),
		).toBeInTheDocument();
	});

	it("names the criterion that failed and downloads nothing", async () => {
		signIn();
		let asked = "";
		server.use(
			http.post(
				"*/api/backtest/families/:f/trials/:t/promotion",
				({ params, request }) => {
					const upTo = new URL(request.url).searchParams.get("up_to");
					asked = `${params.f}/${params.t} up to ${upTo}`;
					return HttpResponse.json(refused);
				},
			),
		);
		wrap(inFamily);
		await userEvent.click(
			await screen.findByRole("button", { name: /Check and promote/ }),
		);
		expect(await screen.findByText(refused.refusal ?? "")).toBeInTheDocument();
		expect(asked).toBe("f1/7 up to 9");
		expect(screen.getAllByLabelText("Passed")).toHaveLength(1);
		expect(screen.getAllByLabelText("Failed")).toHaveLength(1);
		expect(create).not.toHaveBeenCalled();
	});

	it("saves the package byte for byte, with both of its digests", async () => {
		signIn();
		// A promotion of the real route (issue 836), checked against the server's
		// own code by api/tests/test_backtest_promotion.py.
		const promoted = promotionFixture as unknown as BacktestPromotion;
		server.use(
			http.post("*/api/backtest/families/:f/trials/:t/promotion", () =>
				HttpResponse.json(promoted),
			),
		);
		const click = vi
			.spyOn(HTMLAnchorElement.prototype, "click")
			.mockImplementation(() => {});
		wrap(inFamily);
		await userEvent.click(
			await screen.findByRole("button", { name: /Check and promote/ }),
		);
		expect(
			await screen.findByText(/the package was downloaded/),
		).toBeInTheDocument();
		expect(create).toHaveBeenCalledTimes(1);
		expect(click).toHaveBeenCalledTimes(1);
		expect(
			screen.getByText(`package sha256 ${promoted.package_sha256}`),
		).toBeInTheDocument();

		const file = await bytes(create.mock.calls[0]?.[0] as Blob);
		expect(sha256(file)).toBe(promoted.package_sha256);
		// The report's digest, over the bytes of its field: nothing is parsed,
		// so no number is rewritten. Keys are sorted: `report_sha256` follows.
		const start = file.indexOf(',"report":') + ',"report":'.length;
		const end = file.lastIndexOf(',"report_sha256":');
		const report = file.subarray(start, end);
		expect(sha256(report)).toBe(promoted.package?.report_sha256);
		expect(report.includes(":0.0,")).toBe(true);
	});
});
