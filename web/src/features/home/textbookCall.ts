import { useQuery } from "@tanstack/react-query";
import { api } from "@/shared/api";

/**
 * The home page's headline price: the textbook at-the-money call, on typed
 * inputs only, so no vendor data is shown as decoration (WP 35 D3). It runs
 * through the same route as the Pricing page, the library's European call
 * term sheet (WP 36): Monte Carlo on the GPU when the server has one, its
 * greeks by AAD (gamma by the second-order bump, on the GPU only), checked
 * against the Black-Scholes closed form.
 */
export const TEXTBOOK = {
	spot: 100,
	strike: 100,
	maturity: 1,
	rate: 0.04,
	dividend: 0,
	vol: 0.2,
} as const;

export const TEXTBOOK_PATHS = 1_000_000;

async function price(engine: "mc" | "analytic") {
	const { spot, strike, maturity, rate, dividend, vol } = TEXTBOOK;
	const body = {
		product: "european-call",
		terms: { strike: strike / spot },
		maturity,
		model: "black_scholes",
		spot,
		rate,
		dividend,
		vol,
		engine,
		...(engine === "mc"
			? {
					device: "auto",
					n_paths: TEXTBOOK_PATHS,
					seed: 1,
					greeks_method: "aad",
					second_order: true,
				}
			: {}),
	};
	const { data, error } = await api.POST("/price/scripted-product", {
		// The route's defaults fill the rest (the generated type lists them).
		body: body as never,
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
