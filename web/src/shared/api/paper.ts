import { useQuery } from "@tanstack/react-query";
import { api } from "./client";
import { ApiError } from "./errors";
import { queryKeys } from "./queryKeys";
import type { components } from "./schema.gen";

export type PaperPortfolios = components["schemas"]["PaperPortfolios"];
export type PaperPortfolio = components["schemas"]["PaperPortfolio"];

/** quant-trading's paper portfolios (`api/app/paper.py`), administrators only.
 * Its watch rewrites them every five minutes. */
export function usePaperPortfolios(enabled: boolean) {
	return useQuery<PaperPortfolios, ApiError>({
		queryKey: queryKeys.site.paper(),
		queryFn: async ({ signal }) => {
			const { data, error } = await api.GET("/api/admin/paper", { signal });
			if (error !== undefined) throw ApiError.from(error);
			return data as PaperPortfolios;
		},
		enabled,
		refetchInterval: 60_000,
		retry: false,
	});
}
