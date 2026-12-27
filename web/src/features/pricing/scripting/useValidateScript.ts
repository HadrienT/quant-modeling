import { useMutation } from "@tanstack/react-query";
import { api, ApiError, signalWithTimeout } from "@/shared/api";
import { LONG_TIMEOUT_MS } from "@/shared/api/client";
import type { DayCount } from "../ScriptingMarketFields";

/**
 * Parse-only companion to pricing a script: POST /price/scripted/validate,
 * no market inputs, no simulation. Meant to run on every "Validate" click —
 * cheap enough that there is no reason to debounce it onto every keystroke.
 */
export function useValidateScript() {
	return useMutation({
		mutationFn: async (body: {
			script: string;
			valuation_date: string;
			day_count: DayCount;
			/** The script's first date is the valuation date, fixed on the
			 * day's spot (issue 514); it is then read as it is, not moved. */
			start_today: boolean;
		}) => {
			const s = signalWithTimeout(undefined, LONG_TIMEOUT_MS);
			try {
				const { data, error } = await api.POST("/price/scripted/validate", {
					// a script typed here runs on its own dates: start_today only
					// when its first date already is the valuation date, so that
					// the server's start_on moves nothing
					body,
					signal: s,
				});
				if (error !== undefined) throw ApiError.from(error);
				return data;
			} finally {
				s.cleanup();
			}
		},
	});
}
