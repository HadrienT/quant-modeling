import type { MakerFills } from "@/shared/api";
import { formatNumber } from "@/shared/format";
import { Card, LabelText, PanelHeader, Segmented } from "@/shared/ui";
import { ErrorState } from "@/shared/ui/states";
import { IntervalChart } from "@/shared/viz";
import { dollars, utcClock, utcDay, wholeDollars } from "./format";

const LABELS: Record<number, string> = {
	0: "At the fill",
	1: "After 1 s",
	10: "After 10 s",
	60: "After 60 s",
};
export const SPANS = [1, 7, 14] as const;
export type Span = (typeof SPANS)[number];

/** How many days of fills the mean markouts cover. */
export function SpanChoice({
	span,
	onSpan,
}: {
	span: Span;
	onSpan: (s: Span) => void;
}) {
	return (
		<div className="flex flex-wrap items-center gap-3">
			<LabelText>Fills of</LabelText>
			<Segmented
				label="Markout window"
				options={SPANS.map((s) => ({
					value: s,
					label: s === 1 ? "This day" : `${s} days`,
				}))}
				value={span}
				onChange={onSpan}
			/>
		</div>
	);
}

/** What the fills are worth some seconds later, with the error of the mean. */
export function MarkoutPanel({
	data,
	error,
}: {
	data: MakerFills | undefined;
	error: unknown;
}) {
	const noInterval = data?.markouts.some(
		(m) => m.n > 0 && m.half_width == null,
	);
	return (
		<div className="flex min-w-0 flex-col gap-2">
			{error ? (
				<ErrorState error={error} />
			) : (
				<IntervalChart
					title="What a fill is worth, seconds later"
					subtitle={
						data
							? `${formatNumber(data.total, "integer")} fills, ${data.first === data.last ? utcDay(data.last) : `${utcDay(data.first)} to ${utcDay(data.last)}`} · before fees`
							: undefined
					}
					xLabel="Dollars per BTC, mean and 95 % interval"
					format={(v) => formatNumber(v)}
					rows={(data?.markouts ?? []).map((m) => ({
						label: LABELS[m.seconds] ?? `After ${m.seconds} s`,
						value: m.mean ?? null,
						lower:
							m.mean == null || m.half_width == null
								? null
								: m.mean - m.half_width,
						upper:
							m.mean == null || m.half_width == null
								? null
								: m.mean + m.half_width,
					}))}
				/>
			)}
			{noInterval && (
				<p className="text-xs text-ink-secondary">
					No interval: the fills cover fewer than five hours.
				</p>
			)}
		</div>
	);
}

/** The most recent simulated fills, each by its distance to the mid. */
export function FillsTable({ data }: { data: MakerFills }) {
	const cell = "px-3 py-1.5 text-right whitespace-nowrap text-ink";
	return (
		<Card className="p-0">
			<PanelHeader label="Last fills">
				{data.fills.length} of {formatNumber(data.total, "integer")}
			</PanelHeader>
			<div className="max-h-72 overflow-auto">
				<table className="w-full text-sm" aria-label="Last fills">
					<thead className="sticky top-0 bg-surface-raised text-xs text-ink-secondary">
						<tr>
							<th className="px-3 py-2 text-left font-medium">Time, UTC</th>
							<th className="px-3 py-2 text-left font-medium">Side</th>
							{["BTC", "At the fill, $", "1 s", "10 s", "60 s"].map((h) => (
								<th key={h} className="px-3 py-2 text-right font-medium">
									{h}
								</th>
							))}
						</tr>
					</thead>
					<tbody className="font-mono">
						{data.fills.map((f, i) => (
							<tr key={`${f.ts}-${i}`} className="border-t border-hairline">
								<td className="px-3 py-1.5 whitespace-nowrap text-ink">
									{data.first !== data.last && `${utcDay(f.ts)} `}
									{utcClock(f.ts)}
								</td>
								<td className="px-3 py-1.5 text-ink">{f.side}</td>
								<td className={cell}>{f.quantity}</td>
								<td className={cell}>{dollars(f.edge)}</td>
								<td className={cell}>{wholeDollars(f.markout_1s)}</td>
								<td className={cell}>{wholeDollars(f.markout_10s)}</td>
								<td className={cell}>{wholeDollars(f.markout_60s)}</td>
							</tr>
						))}
					</tbody>
				</table>
			</div>
		</Card>
	);
}
