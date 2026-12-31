import { useMemo } from "react";
import type { MakerMinutes } from "@/shared/api";
import { timestampMs } from "@/shared/format";
import { DayLinesChart } from "@/shared/viz";
import { coins, dollarTick, dollars } from "./format";

/**
 * A day minute by minute. Fees are some hundred times the rest: before and
 * after fees are two charts, each on its own scale, so that both can be read.
 */
export function DayCharts({
	data,
	isLoading,
	error,
	onRetry,
}: {
	data: MakerMinutes | undefined;
	isLoading: boolean;
	error: unknown;
	onRetry: () => void;
}) {
	const rows = useMemo(() => data?.minutes ?? [], [data]);
	const time = useMemo(() => rows.map((m) => timestampMs(m.ts)), [rows]);
	const common = {
		start: timestampMs(data?.date),
		time,
		isLoading,
		error,
		onRetry,
	};
	return (
		<div className="grid grid-cols-1 gap-4 lg:grid-cols-2">
			<div className="min-w-0 lg:col-span-2">
				<DayLinesChart
					{...common}
					title="Before fees"
					subtitle="since midnight UTC, dollars"
					format={dollars}
					axisFormat={dollarTick}
					lines={[
						{ label: "Spread", color: 0, y: rows.map((m) => m.spread) },
						{ label: "Inventory", color: 1, y: rows.map((m) => m.inventory) },
						{ label: "Total", color: 2, y: rows.map((m) => m.gross) },
					]}
				/>
			</div>
			<DayLinesChart
				{...common}
				title="After fees"
				subtitle="since midnight UTC, dollars"
				format={dollars}
				axisFormat={dollarTick}
				lines={[{ label: "Net", color: 3, y: rows.map((m) => m.net) }]}
			/>
			<DayLinesChart
				{...common}
				title="Position"
				subtitle="BTC held, negative when short"
				format={coins}
				step
				lines={[{ label: "Held", color: 4, y: rows.map((m) => m.position) }]}
			/>
		</div>
	);
}
