import { keepPreviousData, useQuery } from "@tanstack/react-query";
import { api } from "./client";
import type { ApiError } from "./errors";
import { longCall as call } from "./longCall";
import { STALE } from "./queryClient";
import { queryKeys } from "./queryKeys";
import type { FrtbPortfolios, FrtbRequest, FrtbResponse } from "./types";

/**
 * The FRTB page (api/app/routers/frtb.py): the market risk capital of a trial
 * portfolio under every rule set, on stored market data. Every run is
 * recorded in the audit trail, so a failed one is not retried by itself.
 */

/** The trial portfolios the page offers. */
export function useFrtbPortfolios() {
	return useQuery<FrtbPortfolios, ApiError>({
		queryKey: queryKeys.frtb.portfolios(),
		staleTime: Infinity,
		queryFn: ({ signal }) =>
			call<FrtbPortfolios>(signal, (s) =>
				api.GET("/api/frtb/portfolios", { signal: s }),
			),
	});
}

/** The capital of a portfolio, one entry per rule set. */
export function useFrtbCapital(request: FrtbRequest) {
	return useQuery<FrtbResponse, ApiError>({
		queryKey: queryKeys.frtb.capital(request),
		staleTime: STALE.rates,
		retry: false,
		placeholderData: keepPreviousData,
		queryFn: ({ signal }) =>
			call<FrtbResponse>(signal, (s) =>
				api.POST("/api/frtb/capital", { body: request, signal: s }),
			),
	});
}
