import { LinePath } from "@visx/shape";
import { curveLinear } from "@visx/curve";
import { formatNumber } from "@/shared/format";
import { Cartesian } from "../Cartesian";
import { ChartFrame } from "../ChartFrame";
import { CursorReadout } from "../CursorReadout";
import { compactTick, dateTicks, niceDomain, yearFraction } from "../format";
import { useChartTheme } from "../theme";

export type GrowthSeries = {
	label: string;
	/** One value per date; null where the series does not exist. */
	values: (number | null)[];
	/** A reference drawn dashed: a comparison point, not the subject. */
	dashed?: boolean;
};

/**
 * Values through calendar time on common dates: the subject and its
 * comparison points, on a linear scale. `marks` are dates drawn as a rug
 * under the curves (the days a decision was taken). The table lists the
 * values at the marks when there are any, otherwise at every date;
 * `tableAtMarks={false}` lists every date whatever the marks. A bar follows
 * the pointer and every series is read at its date in a corner of the plot.
 */
export function GrowthChart({
	dates,
	series,
	marks,
	marksLabel,
	tableAtMarks = true,
	title,
	subtitle,
	yLabel,
	height = 340,
}: {
	dates: string[];
	series: GrowthSeries[];
	marks?: string[];
	marksLabel?: string;
	tableAtMarks?: boolean;
	title?: string;
	subtitle?: string;
	yLabel?: string;
	height?: number;
}) {
	const t = useChartTheme();
	const x = dates.map(yearFraction);
	const ticks = dateTicks(dates[0] ?? "", dates[dates.length - 1] ?? "");
	const all = series.flatMap((s) =>
		s.values.filter((v): v is number => v != null),
	);
	const rowOf = new Map(dates.map((d, i) => [d, i]));
	const listed =
		tableAtMarks && marks?.length
			? marks.map((d) => rowOf.get(d)).filter((i): i is number => i != null)
			: dates.map((_, i) => i);

	return (
		<ChartFrame
			title={title}
			subtitle={subtitle}
			isEmpty={dates.length === 0 || all.length === 0}
			height={height}
			legend={[
				...series.map((s, i) => ({
					label: s.label,
					color: t.series[i % t.series.length]!,
				})),
				...(marks?.length && marksLabel
					? [{ label: marksLabel, color: t.inkMuted }]
					: []),
			]}
			table={{
				columns: ["Date", ...series.map((s) => s.label)],
				rows: listed.map((i) => [
					dates[i]!,
					...series.map((s) =>
						s.values[i] == null ? "" : Math.round(s.values[i]!),
					),
				]),
			}}
		>
			<Cartesian
				height={height}
				margin={{ top: 12, right: 16, bottom: 28, left: 56 }}
				xDomain={[x[0] ?? 0, x[x.length - 1] ?? 1]}
				yDomain={niceDomain(all)}
				yLabel={yLabel}
				xTickValues={ticks.values}
				xFormat={ticks.format}
				yFormat={compactTick}
			>
				{({ xScale, yScale, innerWidth, innerHeight }) => (
					<>
						{marks?.map((d) => (
							<line
								key={d}
								x1={xScale(yearFraction(d))}
								x2={xScale(yearFraction(d))}
								y1={innerHeight - 6}
								y2={innerHeight}
								stroke={t.inkMuted}
								strokeWidth={1}
							/>
						))}
						{series.map((s, k) => (
							<LinePath
								key={s.label}
								data={x.map((_, i) => i).filter((i) => s.values[i] != null)}
								x={(i) => xScale(x[i]!)}
								y={(i) => yScale(s.values[i]!)}
								stroke={t.series[k % t.series.length]}
								strokeWidth={s.dashed ? 1.25 : 2}
								strokeDasharray={s.dashed ? "5 4" : undefined}
								curve={curveLinear}
							/>
						))}
						<CursorReadout
							x={x}
							heading={(i) => dates[i]!}
							rows={series.map((s, k) => ({
								...s,
								color: t.series[k % t.series.length]!,
							}))}
							format={(v) => formatNumber(v, "integer")}
							xScale={xScale}
							yScale={yScale}
							innerWidth={innerWidth}
							innerHeight={innerHeight}
						/>
					</>
				)}
			</Cartesian>
		</ChartFrame>
	);
}
