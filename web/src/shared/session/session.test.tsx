import { QueryClientProvider, useQuery } from "@tanstack/react-query";
import { render, screen } from "@testing-library/react";
import { HttpResponse, http } from "msw";
import { afterEach, beforeEach, describe, expect, it } from "vitest";
import { api, makeQueryClient, setAuthToken } from "@/shared/api";
import { SessionProvider, __TOKEN_KEY } from "@/shared/session";
import { server } from "@/shared/test/msw-server";

/** A query of the first render, as the backtest page's family list is. */
function Probe() {
	const q = useQuery({
		queryKey: ["probe"],
		queryFn: async () => (await api.GET("/api/auth/me", {})).data ?? null,
		retry: false,
	});
	return <p>{q.isSuccess ? "loaded" : "pending"}</p>;
}

describe("SessionProvider", () => {
	beforeEach(() => {
		setAuthToken(null);
		localStorage.setItem(__TOKEN_KEY, "stored.jwt.token");
	});
	afterEach(() => {
		setAuthToken(null);
		localStorage.clear();
	});

	it("gives the first render's queries the stored token", async () => {
		const sent: (string | null)[] = [];
		server.use(
			http.get("*/api/auth/me", ({ request }) => {
				sent.push(request.headers.get("Authorization"));
				return HttpResponse.json({ username: "alice" });
			}),
		);
		render(
			<QueryClientProvider client={makeQueryClient()}>
				<SessionProvider>
					<Probe />
				</SessionProvider>
			</QueryClientProvider>,
		);
		await screen.findByText("loaded");
		expect(sent).toEqual(["Bearer stored.jwt.token"]);
	});
});
