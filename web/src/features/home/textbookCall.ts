import { useQuery } from "@tanstack/react-query";
import { api } from "@/shared/api";

/**
 * The home page's headline price: the textbook at-the-money call, on typed
 * inputs only, so no vendor data is shown as decoration (WP 35 D3). It runs
 * through the same route as the Pricing page: Monte Carlo on the GPU when the
 * server has one, checked against the Black-Scholes closed form.
 */
export const TEXTBOOK = {
	spot: 100,
	strike: 100,
	maturity: 1,
	rate: 0.04,
	dividend: 0,
	vol: 0.2,
	is_call: true,
} as const;

export const TEXTBOOK_PATHS = 1_000_000;

async function price(engine: "mc" | "analytic") {
	const { data, error } = await api.POST("/price/option/vanilla", {
		body: {
			...TEXTBOOK,
			engine,
			device: "auto",
			n_paths: TEXTBOOK_PATHS,
			seed: 1,
			// The route's defaults, which the generated type requires.
			is_american: false,
			mc_epsilon: 0,
			tree_steps: 100,
			pde_space_steps: 100,
			pde_time_steps: 100,
			rng: "pcg32",
		},
	});
	if (error || !data) throw new Error("pricing unavailable");
	return data;
}

/** Both prices, kept for the visit: the inputs never change. */
export function useTextbookCall() {
	return useQuery({
		queryKey: ["home", "textbook-call"] as const,
		queryFn: async () => {
			const [mc, closedForm] = await Promise.all([
				price("mc"),
				price("analytic"),
			]);
			return { mc, closedForm };
		},
		staleTime: Infinity,
		retry: false,
	});
}
