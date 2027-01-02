import { Bar } from "@visx/shape";
import { formatSigned } from "@/shared/format";
import { Cartesian } from "../Cartesian";
import { ChartFrame } from "../ChartFrame";
import { CursorReadout } from "../CursorReadout";
import { compactTick, dateTicks, niceDomain, yearFraction } from "../format";
import { useChartTheme } from "../theme";

/**
 * One amount a day and the part of it that is not explained, as two bars from
 * zero on the same scale, the part narrower and in front. A day without an
 * amount is a tick on the axis, not a zero.
 */
export function DailyGapChart({
	dates,
	total,
	gap,
	labels,
	title,
	subtitle,
	yLabel,
	height = 260,
}: {
	dates: string[];
	total: (number | null)[];
	gap: (number | null)[];
	labels: { total: string; gap: string; missing: string };
	title: string;
	subtitle?: string;
	yLabel?: string;
	height?: number;
}) {
	const t = useChartTheme();
	const [wide, narrow] = [t.series[0]!, t.series[1]!];
	const x = dates.map(yearFraction);
	const ticks = dateTicks(dates[0] ?? "", dates[dates.length - 1] ?? "");
	const all = [0, ...total, ...gap].filter((v): v is number => v != null);
	const missing = total.some((v) => v == null);
	return (
		<ChartFrame
			title={title}
			subtitle={subtitle}
			isEmpty={!dates.length}
			height={height}
			legend={[
				{ label: labels.total, color: wide },
				{ label: labels.gap, color: narrow },
				...(missing ? [{ label: labels.missing, color: t.inkMuted }] : []),
			]}
			table={{
				columns: ["Date", labels.total, labels.gap],
				rows: dates.map((d, i) => [d, total[i] ?? "—", gap[i] ?? "—"]),
			}}
		>
			<Cartesian
				height={height}
				margin={{ top: 12, right: 16, bottom: 28, left: 56 }}
				xDomain={[(x[0] ?? 0) - 1 / 365, (x[x.length - 1] ?? 1) + 1 / 365]}
				yDomain={niceDomain(all)}
				yLabel={yLabel}
				xTickValues={ticks.values}
				xFormat={ticks.format}
				yFormat={compactTick}
				zeroLine
			>
				{({ xScale, yScale, innerWidth, innerHeight }) => {
					const slot = innerWidth / Math.max(dates.length, 1);
					const bar = (v: number | null, i: number, width: number) =>
						v == null ? null : (
							<Bar
								x={xScale(x[i]!) - width / 2}
								y={Math.min(yScale(v), yScale(0))}
								width={width}
								height={Math.abs(yScale(v) - yScale(0))}
								fill={width === fat ? wide : narrow}
							/>
						);
					const fat = Math.max(1, 0.7 * slot);
					return (
						<>
							{dates.map((d, i) => (
								<g key={d}>
									{total[i] == null && (
										<line
											x1={xScale(x[i]!)}
											x2={xScale(x[i]!)}
											y1={innerHeight - 6}
											y2={innerHeight}
											stroke={t.inkMuted}
										/>
									)}
									{bar(total[i] ?? null, i, fat)}
									{bar(gap[i] ?? null, i, 0.5 * fat)}
								</g>
							))}
							<CursorReadout
								x={x}
								heading={(i) => dates[i]!}
								rows={[
									{ label: labels.total, color: wide, values: total },
									{ label: labels.gap, color: narrow, values: gap },
								]}
								format={(v) => formatSigned(v, "integer")}
								xScale={xScale}
								yScale={yScale}
								innerWidth={innerWidth}
								innerHeight={innerHeight}
							/>
						</>
					);
				}}
			</Cartesian>
		</ChartFrame>
	);
}
