import { useMutation, useQuery, useQueryClient } from "@tanstack/react-query";
import { api } from "./client";
import type { ApiError } from "./errors";
import { longCall as call } from "./longCall";
import { queryKeys } from "./queryKeys";
import type { LedgerTrial, ResearchFamily } from "./types";

/**
 * The research families of the trial ledger (api/app/routers/backtest.py,
 * issues 623 and 736). A family belongs to an account: every hook here is for
 * a signed-in user. The counts move with every run made in a family, so the
 * backtest runs refresh these queries (`useRecorded` in backtest.ts).
 */

/** The account's families, open and closed, oldest first. */
export function useResearchFamilies(enabled: boolean) {
	return useQuery<ResearchFamily[], ApiError>({
		queryKey: queryKeys.backtest.families(),
		enabled,
		retry: false,
		queryFn: ({ signal }) =>
			call<ResearchFamily[]>(signal, (s) =>
				api.GET("/api/backtest/families", { signal: s }),
			),
	});
}

/** The account's default family: opened by the API on the first call and
 * again after the user closed it, the same one otherwise (a POST that is
 * idempotent while the family is open). Keyed by the user, so a new sign-in
 * asks again. */
export function useDefaultFamily(user: string | null) {
	return useQuery<ResearchFamily, ApiError>({
		queryKey: queryKeys.backtest.defaultFamily(user),
		enabled: user != null,
		retry: false,
		queryFn: ({ signal }) =>
			call<ResearchFamily>(signal, (s) =>
				api.POST("/api/backtest/families/default", { signal: s }),
			),
	});
}

/** A family's rows of the trial ledger, in the order they were recorded
 * (null: none shown). */
export function useFamilyTrials(id: string | null) {
	return useQuery<LedgerTrial[], ApiError>({
		queryKey: queryKeys.backtest.familyTrials(id),
		enabled: id != null,
		retry: false,
		queryFn: ({ signal }) =>
			call<LedgerTrial[]>(signal, (s) =>
				api.GET("/api/backtest/families/{family_id}/trials", {
					params: { path: { family_id: id as string } },
					signal: s,
				}),
			),
	});
}

/** Open a family for a new research question. */
export function useOpenFamily() {
	const client = useQueryClient();
	return useMutation<
		ResearchFamily,
		ApiError,
		{ name: string; question: string }
	>({
		mutationFn: (body) =>
			call<ResearchFamily>(undefined, (s) =>
				api.POST("/api/backtest/families", { body, signal: s }),
			),
		onSuccess: () =>
			client.invalidateQueries({ queryKey: queryKeys.backtest.families() }),
	});
}

/** Close a family: it takes no new trial, and its trials keep counting. */
export function useCloseFamily() {
	const client = useQueryClient();
	return useMutation<ResearchFamily, ApiError, { id: string; reason: string }>({
		mutationFn: ({ id, reason }) =>
			call<ResearchFamily>(undefined, (s) =>
				api.POST("/api/backtest/families/{family_id}/close", {
					params: { path: { family_id: id } },
					body: { reason },
					signal: s,
				}),
			),
		onSuccess: () =>
			client.invalidateQueries({ queryKey: queryKeys.backtest.families() }),
	});
}
