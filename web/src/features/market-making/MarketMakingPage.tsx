import { useState } from "react";
import { useNavigate, useSearch } from "@tanstack/react-router";
import {
	type MakerStatus,
	useMakerCalibration,
	useMakerDays,
	useMakerFills,
	useMakerMinutes,
	useMakerStatus,
} from "@/shared/api";
import { Button, Disclaimer, Methodology } from "@/shared/ui";
import { ChartSkeleton, ErrorState } from "@/shared/ui/states";
import { ArrivalRateChart } from "@/shared/viz";
import { Assumptions } from "./Assumptions";
import { DayCharts } from "./DayCharts";
import { DaysTable } from "./DaysTable";
import {
	FillsTable,
	MarkoutPanel,
	SpanChoice,
	type Span,
} from "./MarkoutPanel";
import { ResultPanel } from "./ResultPanel";
import { StatusPanel } from "./StatusPanel";
import { utcClock, utcDay } from "./format";

/**
 * Market making: a market maker on paper, run by data-ingest on the order book
 * it records. The page says whether it earns or loses, and on what. The day
 * lives in the URL; without one, the day in progress, read every minute.
 */
export default function MarketMakingPage() {
	const status = useMakerStatus();
	return (
		<div className="mx-auto flex w-full max-w-page flex-col gap-4">
			<div className="flex flex-col gap-1">
				<h1 className="text-xl font-semibold text-ink">Market making</h1>
				<p className="text-sm text-ink-secondary">
					A market maker on paper, on one exchange&apos;s live BTC/USD order
					book: does it earn its spread, and what takes it back?
				</p>
			</div>
			{status.error && !status.data ? (
				<ErrorState error={status.error} onRetry={() => status.refetch()} />
			) : status.data ? (
				<>
					{status.error && <ErrorState compact error={status.error} />}
					<StatusPanel status={status.data} />
					<Results status={status.data} />
					<Methodology
						id="market-making-methodology"
						sections={status.data.methodology}
					/>
					<Disclaimer />
				</>
			) : (
				<ChartSkeleton />
			)}
		</div>
	);
}

function Results({ status }: { status: MakerStatus }) {
	const search = useSearch({ from: "/market-making" });
	const navigate = useNavigate({ from: "/market-making" });
	const [span, setSpan] = useState<Span>(1);
	const started = status.state !== "not_started";
	const today = status.last_minute?.ts.slice(0, 10) ?? "";
	const day = search.day && search.day !== today ? search.day : null;
	const days = useMakerDays(started);
	const minutes = useMakerMinutes(day, started);
	const fills = useMakerFills(day, span, started);
	// The measures its quotes used: on a past day, those of the day before it.
	const used = minutes.data?.parameters.at(-1);
	const calibration = useMakerCalibration(
		day ? (used?.calibration_date ?? null) : (status.calibration_date ?? null),
		!day || used?.calibration_date != null,
	);
	const show = (d: string) =>
		navigate({ search: { day: d === today ? undefined : d } });

	const model = (!day || !used || used.calibration_date) && (
		<ArrivalRateChart
			title="Model against market"
			subtitle={`orders per hour and per side that reach a distance${calibration.data ? ` · ${utcDay(calibration.data.date)}` : ""}`}
			rates={(calibration.data?.rates ?? []).map((r) => ({
				distance: r.distance,
				measured: r.measured ?? null,
				low: r.low ?? null,
				high: r.high ?? null,
				model: r.model ?? null,
			}))}
			decay={calibration.data?.decay ?? null}
			isLoading={calibration.isPending}
			error={calibration.error}
			onRetry={() => calibration.refetch()}
		/>
	);
	if (!started || !status.last_minute || !status.settings) return model;

	const past = day ? days.data?.days.find((d) => d.date === day) : undefined;
	const account = day ? past : status.last_minute;
	return (
		<>
			{day && (
				<div className="flex flex-wrap items-center gap-3 text-sm text-ink-secondary">
					<span>
						Showing <span className="font-mono text-ink">{utcDay(day)}</span>
					</span>
					<Button size="sm" variant="secondary" onClick={() => show(today)}>
						Back to today
					</Button>
				</div>
			)}
			{account && (
				<ResultPanel
					account={account}
					when={
						day
							? past?.complete
								? `${utcDay(day)}, whole day`
								: `${utcDay(day)}, until ${utcClock(account.ts)} only`
							: `since midnight UTC, at ${utcClock(account.ts)}`
					}
				/>
			)}
			{day && days.data && !past && (
				<p className="text-sm text-ink-secondary">
					No result for this day among the last {days.data.days.length}.
				</p>
			)}
			{day && used && !used.quoting && (
				<p className="text-sm text-ink-secondary">
					It sent no order from {utcClock(used.since)} UTC on
					{used.reason ? `: ${used.reason}` : ""}.
				</p>
			)}
			<DayCharts
				data={minutes.data}
				isLoading={minutes.isLoading}
				error={minutes.error}
				onRetry={() => minutes.refetch()}
			/>
			{days.error ? (
				<ErrorState error={days.error} onRetry={() => days.refetch()} />
			) : (
				days.data && (
					<DaysTable
						days={days.data.days}
						selected={day ?? today}
						onSelect={show}
					/>
				)
			)}
			<SpanChoice span={span} onSpan={setSpan} />
			<div className="grid grid-cols-1 items-start gap-4 lg:grid-cols-2">
				<MarkoutPanel data={fills.data} error={fills.error} />
				{model}
			</div>
			<Assumptions settings={status.settings} />
			{fills.data && <FillsTable data={fills.data} />}
		</>
	);
}
