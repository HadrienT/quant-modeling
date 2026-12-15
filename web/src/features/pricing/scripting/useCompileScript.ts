import { useMutation } from "@tanstack/react-query";
import { api, ApiError, signalWithTimeout } from "@/shared/api";
import { LONG_TIMEOUT_MS } from "@/shared/api/client";

/**
 * POST /price/scripted/compile: the GPU kernels Price would run for the
 * form as it stands (the model, the sampler, the greeks), compiled without
 * pricing (issue 626). The body is Price's own.
 */
export function useCompileScript() {
	return useMutation({
		mutationFn: async (body: Record<string, unknown>) => {
			const s = signalWithTimeout(undefined, LONG_TIMEOUT_MS);
			try {
				const { data, error } = await api.POST("/price/scripted/compile", {
					// the same request as Price's, typed by the form
					body: body as never,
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
