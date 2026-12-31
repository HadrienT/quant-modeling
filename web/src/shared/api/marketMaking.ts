import { keepPreviousData, useQuery } from "@tanstack/react-query";
import { api, signalWithTimeout } from "./client";
import { ApiError } from "./errors";
import { queryKeys } from "./queryKeys";
import type {
	MakerCalibration,
	MakerDays,
	MakerFills,
	MakerMinutes,
	MakerStatus,
} from "./types";

/**
 * The paper market maker (api/app/routers/market_making.py). The service
 * writes once a minute, so the day in progress is read once a minute; a past
 * day does not change. A hidden tab reads nothing.
 */
const MINUTE = 60_000;

async function read<T>(
	signal: AbortSignal,
	run: (s: AbortSignal) => Promise<{ data?: unknown; error?: unknown }>,
): Promise<T> {
	const s = signalWithTimeout(signal);
	try {
		const { data, error } = await run(s);
		if (error !== undefined) throw ApiError.from(error);
		return data as T;
	} finally {
		s.cleanup();
	}
}

export function useMakerStatus() {
	return useQuery<MakerStatus, ApiError>({
		queryKey: queryKeys.marketMaking.status(),
		staleTime: MINUTE / 2,
		refetchInterval: MINUTE / 2,
		queryFn: ({ signal }) =>
			read(signal, (s) => api.GET("/api/market-making/status", { signal: s })),
	});
}

export function useMakerDays(enabled: boolean) {
	return useQuery<MakerDays, ApiError>({
		queryKey: queryKeys.marketMaking.days(),
		enabled,
		staleTime: MINUTE,
		refetchInterval: MINUTE,
		queryFn: ({ signal }) =>
			read(signal, (s) =>
				api.GET("/api/market-making/days", {
					params: { query: { count: 30 } },
					signal: s,
				}),
			),
	});
}

/** A day minute by minute; `null` is the day in progress. */
export function useMakerMinutes(day: string | null, enabled: boolean) {
	return useQuery<MakerMinutes, ApiError>({
		queryKey: queryKeys.marketMaking.minutes(day),
		enabled,
		staleTime: MINUTE,
		refetchInterval: day === null && MINUTE,
		queryFn: ({ signal }) =>
			read(signal, (s) =>
				api.GET("/api/market-making/minutes", {
					params: { query: day ? { day } : {} },
					signal: s,
				}),
			),
	});
}

/** The fills of `days` days up to `day`, and their mean markouts. */
export function useMakerFills(
	day: string | null,
	days: number,
	enabled: boolean,
) {
	return useQuery<MakerFills, ApiError>({
		queryKey: queryKeys.marketMaking.fills(day, days),
		enabled,
		staleTime: MINUTE,
		refetchInterval: day === null && MINUTE,
		placeholderData: keepPreviousData,
		queryFn: ({ signal }) =>
			read(signal, (s) =>
				api.GET("/api/market-making/fills", {
					params: { query: day ? { day, days } : { days } },
					signal: s,
				}),
			),
	});
}

/** The measures of a day, or of the latest one before it. */
export function useMakerCalibration(day: string | null, enabled: boolean) {
	return useQuery<MakerCalibration, ApiError>({
		queryKey: queryKeys.marketMaking.calibration(day),
		enabled,
		staleTime: 10 * MINUTE,
		queryFn: ({ signal }) =>
			read(signal, (s) =>
				api.GET("/api/market-making/calibration", {
					params: { query: day ? { day } : {} },
					signal: s,
				}),
			),
	});
}
