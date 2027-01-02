import { useQuery } from "@tanstack/react-query";
import { api } from "./client";
import { ApiError } from "./errors";
import { queryKeys } from "./queryKeys";
import type { components } from "./schema.gen";

export type DeskReport = components["schemas"]["DeskReportResponse"];
export type DeskBook = components["schemas"]["DeskBook"];
export type DeskDay = components["schemas"]["DeskDay"];
export type DeskTerms = components["schemas"]["DeskTerms"];
export type DeskTest = components["schemas"]["DeskTest"];

/** The exotic desk's evening report (`api/app/desk.py`), written once a session. */
export function useDeskReport() {
	return useQuery<DeskReport, ApiError>({
		queryKey: queryKeys.site.desk(),
		queryFn: async ({ signal }) => {
			const { data, error } = await api.GET("/api/desk/report", { signal });
			if (error !== undefined) throw ApiError.from(error);
			return data as DeskReport;
		},
		staleTime: 10 * 60_000,
		retry: false,
	});
}
